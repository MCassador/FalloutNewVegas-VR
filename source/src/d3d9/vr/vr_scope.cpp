#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <unordered_map>

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_options.h"
#include "vr_scope.h"
#include "vr_weapon_tables.h"
#include "vr_module_path.h"
#include "vr_thermal_heat.h"
#include <limits>

namespace dxvk {

  namespace {

    // The square of the world kept around where the barrel points (pixels)
    constexpr UINT     CaptureSize   = 1024;
    // Sighting: the eye at most this far from the eyepiece (m), within this of the barrel's line (the cosine of the
    // angle), further once sighting
    // (27/10, user: only with the gun raised close to the face: the eye's distance to it, 18 cm, 24 to stay; it was
    // 40 and 55 cm behind it)
    constexpr float    SightStart    = 0.18f;
    constexpr float    SightKeep     = 0.24f;
    // 27/10: behind it at least this (m), at most this off the eyepiece's line along the barrel (m, further once in),
    // looking down the barrel within the cosine
    constexpr float    SightNear     = 0.005f;  // 27/10: the eyepiece brought right up to the eye
    // (27/10: the All American's short ACOG: the eye came 3.5-6 cm off it at best, its ring right on the eyepiece)
    // (27/10, again: the eyes stayed about 6 cm off it, flickering in and out at the old limits)
    constexpr float    OffStart      = 0.080f;
    constexpr float    OffKeep       = 0.110f;
    constexpr float    LookStart     = 0.70f;
    constexpr float    LookKeep      = 0.60f;
    // 27/10 (user: depending on the gun's angle the sight is gone): the eyes stayed some 7.5 cm off the ACOG's line
    // however far, looking into it from above: sighted while the eyepiece's glass faces the eye, within this angle of
    // its line (the cosine; further once in), however near or far
    constexpr float    FaceStart     = 0.766f;  // 40 degrees
    constexpr float    FaceKeep      = 0.643f;  // 50 degrees
    // The picture over the whole eyepiece's glass, its tube's rim over the glass's edge (the fitted ring is its inside)
    constexpr float    GlassCover    = 1.08f;   // 27/10: 1.25 drew it past the ACOG's eyepiece
    // The circle at most this much of the picture's height, no smaller than this (pixels)
    constexpr float    MaxRadiusShare = 0.45f;  // 27/10: right at the eye the eyepiece fills more of the view
    // 27/10: a scope in the gun's own mesh: the eye this far over the barrel (m, further once sighting), at most this
    // far to its side, from this far behind the grip to this far ahead of it, looking down it within the cosine; the
    // eyepiece this far in front of the eye
    constexpr float    CheekLow      = 0.02f;
    constexpr float    CheekHigh     = 0.15f;
    constexpr float    CheekHighKeep = 0.18f;
    constexpr float    CheekSide     = 0.04f;
    constexpr float    CheekSideKeep = 0.06f;
    constexpr float    CheekBehind   = 0.45f;
    constexpr float    CheekAhead    = 0.10f;
    constexpr float    CheekLook     = 0.97f;
    constexpr float    CheekLookKeep = 0.94f;
    constexpr float    CheekRelief   = 0.09f;
    constexpr float    MinRadius     = 12.0f;
    constexpr uint32_t Segments      = 48;
    // 27/10 (user: the gun's green glass faded away, the view in it, as True Scopes; only when pulled to the face):
    // while one eye sights through it, shown on the glass to the other too where the glass faces it within this (the
    // cosine); faded in over this (s)
    constexpr float    ShowFace      = 0.5f;    // 60 degrees
    constexpr float    ShowFadeIn    = 0.2f;

    constexpr DWORD TexturedFormat = D3DFVF_XYZRHW | D3DFVF_TEX1;
    constexpr DWORD ColouredFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;

    struct TexturedVertex { float x, y, z, rhw, u, v; };
    struct ColouredVertex { float x, y, z, rhw; D3DCOLOR colour; };

    bool              g_enabled = true;
    bool              g_debug   = false;

    // 27/10: d3d9.vrScopeDebug, on the left eye: where the eyepiece and the muzzle are
    struct DebugView {
      bool  valid = false;
      Com<IDirect3DSurface9> target;
      UINT  width = 0, height = 0;
      float ex = 0.0f, ey = 0.0f, er = 0.0f;
      bool  hasMuzzle = false;
      float mx = 0.0f, my = 0.0f;
    } g_debugView;
    float             g_maxZoom = 4.0f;
    IDirect3DDevice9* g_device  = nullptr;
    VrScopeSight      g_sight;
    bool              g_sighting[2] = { };
    bool              g_sightSeen = false;
    // 27/10: the zoom chosen with the right stick, a multiple of the gun's own, per gun; this fast (per second, at
    // the stick's end) past a dead zone
    std::unordered_map<const void*, float> g_zoomScale;
    constexpr float   ZoomRate     = 1.2f;
    constexpr float   ZoomDeadZone = 0.35f;
    bool              g_zooming    = false;
    // The last frame's sighting (the controls are read before this frame's eyes find the scope)
    bool              g_wasSighting = false;
    VrScopeSight      g_lastSight;

    // 27/10: the scope's own view, drawn for the next frame (its middle square at most this many pixels), shown while
    // it is at most this many frames old and for the gun it was drawn for
    bool              g_viewEnabled = true;
    // 28/10: no scope view before this (a reload's equipment change)
    std::chrono::steady_clock::time_point g_viewPausedUntil = { };
    bool              g_viewDrawing = false;
    constexpr UINT    ViewSizeOld   = 768;
    constexpr uint32_t ViewMaxAge   = 3;

    struct OwnView {
      Com<IDirect3DTexture9> texture;
      D3DFORMAT   format   = D3DFMT_UNKNOWN;
      UINT        size     = 0;
      bool        valid    = false;
      float       tanField = 0.1f;
      const void* gun      = nullptr;
      uint32_t    age      = 0;
      RECT        source   = { };   // 05/12: the target's square it was kept from (vrScopeOwnViewSource)
    } g_ownView;

    float       g_pendingTan    = 0.1f;
    const void* g_pendingGun    = nullptr;
    // The eyepiece's half width as the eye last saw it (a tangent), the eye's up and its picture's shape
    float       g_lastTanCircle = 0.0f;
    VrVector3   g_lastEyeUp     = { 0.0f, 0.0f, 1.0f };
    float       g_lastAspect    = 4.0f / 3.0f;
    bool        g_viewFailed    = false;
    uint32_t    g_viewLogs      = 0;
    // 27/10: drawn into the target's middle square of this many pixels (0: the whole target); the port refused
    uint32_t    g_viewSquare       = 0;
    bool        g_viewPortRejected = false;

    // 16/11 (user: "replace our scope with MODWVR's, exactly"; modwvr-exato-luneta.md): d3d9.vrScopeModwvr
    bool              g_modwvr = true;
    // 17/11: a pistol's scope: sighting only this near the lens (m)
    bool              g_handgun = false;
    constexpr float   HandgunRelief = 0.30f;
    // MODWVR's zoom: 2x, 4x, 8x (0x10aac2a4), per gun, the level 1 (4x) until changed
    constexpr float   ModwvrZoom[3]     = { 2.0f, 4.0f, 8.0f };
    std::unordered_map<const void*, int> g_zoomLevel;
    bool              g_zoomLatched = false;
    // MODWVR's cone (fViewCone 14 degrees): the eye within it shows the picture, fading out from 66% of it (0x10aac490, 0x10aac48c)
    constexpr float   ModwvrCone        = 14.0f * 0.0174532925f;
    constexpr float   ModwvrFadeFrom    = 0.66f;
    constexpr float   ModwvrFadeSpan    = 0.34f;
    constexpr float   ModwvrMinAxial    = 0.02f;   // m (0x108e1738)
    // The picture's side (iResolution 512, in multiples of 4: 0x1044e00e..)
    constexpr UINT    ModwvrViewSize    = 512;
    float             g_coneAlpha[2]   = { };
    float             g_coneAngle[2]   = { };   // 19/11: diagnostic (degrees, to the glass's nearest edge)
    // The frustum from the eye that has the most of the cone this frame (MODWVR: the eye with the greatest alpha), as a tangent
    float             g_bestAlpha      = 0.0f;
    float             g_modwvrTan       = 0.0f;
    bool              g_nightNow       = false;

    float zoomOf(const VrScopeSight& sight) {
      if (g_modwvr && !sight.binocular) {
        auto level = g_zoomLevel.find(sight.gun);
        return ModwvrZoom[level != g_zoomLevel.end() ? level->second : 1];
      }

      auto found = g_zoomScale.find(sight.gun);
      float scale = found != g_zoomScale.end() ? found->second : 1.0f;
      return std::clamp(sight.zoom * scale, 1.0f, g_maxZoom);
    }
    bool              g_failed  = false;
    uint32_t          g_logs    = 0;

    Com<IDirect3DTexture9>    g_capture;
    D3DFORMAT                 g_captureFormat = D3DFMT_UNKNOWN;
    UINT                      g_captureSize   = 0;
    Com<IDirect3DStateBlock9> g_state;

    // What the next draw needs, found before the pass
    struct View {
      Com<IDirect3DSurface9> target;
      UINT  width = 0, height = 0;
      float cx = 0.0f, cy = 0.0f, radius = 0.0f;
      float sx = 0.0f, sy = 0.0f;
      float ox = 0.0f, oy = 0.0f;
      float zoom = 1.0f;
      /// 27/10: the eyepiece's half width as this eye sees it (a tangent)
      float tanCircle = 0.0f;
      /// The gun's up on the picture (unit), the crosshair turned with it
      float upx = 0.0f, upy = -1.0f;
      /// 27/10: the eyepiece's glass on the eye's picture: its rim and the tube's (a little wider), each rim point's
      /// place across and up on the glass (-1 to 1), the crosshair's ends (across, up; out to the rim, then in to
      /// where it thickens), and how far it has faded in
      float rimX[Segments + 1] = { }, rimY[Segments + 1] = { };
      float tubeX[Segments + 1] = { }, tubeY[Segments + 1] = { };
      float rimA[Segments + 1] = { }, rimB[Segments + 1] = { };
      float hairX[8] = { }, hairY[8] = { };
      /// 27/10: each rim point's place across and up the gun on the glass (the reticle turned with it)
      float rimGA[Segments + 1] = { }, rimGB[Segments + 1] = { };
      uint32_t reticle = 0;
      /// 05/12 (weapons.d scopereticle=): the weapon's own reticle (a path under Data), else nothing
      const char* reticlePath = nullptr;
      bool  own   = false;
      float alpha = 1.0f;
      /// 01/12 (MODWVR 1.2 plain): no reticle, no crosshair
      bool  plain = false;
    } g_view;

    // 27/10: New Vegas True Scopes' reticles (Data\Textures\fnvvr\scopes), read once; the picture's colour (the
    // options page's Scope view) and the pixel shader giving it: the picture's brightness times a colour, plus one
    const char* const ReticleFiles[VrScopeReticleCount] = {
      "Data\\Textures\\fnvvr\\scopes\\mildot.dds", "Data\\Textures\\fnvvr\\scopes\\german.dds",
      "Data\\Textures\\fnvvr\\scopes\\laser.dds", "Data\\Textures\\fnvvr\\scopes\\military.dds" };
    // The reticles with the eyepiece's ring reach its rim at this much of their half width
    constexpr float ReticleRim = 0.97f;
    Com<IDirect3DTexture9> g_reticles[VrScopeReticleCount];
    bool g_reticleRead[VrScopeReticleCount] = { };
    uint32_t g_tint = 0;
    Com<IDirect3DPixelShader9> g_tintShader;
    bool g_tintFailed = false;
    // ps_2_0: def c0 (the brightness's weights); dcl t0.xy; dcl_2d s0; texld r0, t0, s0; dp3 r1, r0, c0;
    // mad r1, r1, c1, c2; mov oC0, r1
    const DWORD TintShader[] = {
      0xFFFF0200,
      0x05000051, 0xA00F0000, 0x3E991687 /* 0.299 */, 0x3F1645A2 /* 0.587 */, 0x3DE978D5 /* 0.114 */, 0x00000000,
      0x0200001F, 0x80000000, 0xB0030000,
      0x0200001F, 0x90000000, 0xA00F0800,
      0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800,
      0x03000008, 0x800F0001, 0x80E40000, 0xA0E40000,
      0x04000004, 0x800F0001, 0x80E40001, 0xA0E40001, 0xA0E40002,
      // 02/11 (user: the scope gives off a glow): min r1, r1, c3 (no colour over ScopeBrightest, the game's bloom
      // leaves it alone)
      0x0300000A, 0x800F0001, 0x80E40001, 0xA0E40003,
      0x02000001, 0x800F0800, 0x80E40001,
      0x0000FFFF,
    };
    // Per view: the colour the brightness gives (gain), what is added
    const float TintColour[4][3] = { { 1.0f, 1.0f, 1.0f }, { 0.35f, 2.6f, 0.45f }, { 0.45f, 0.85f, 1.9f }, { 2.0f, 1.25f, 0.4f } };
    const float TintLift[4][3]   = { { 0.0f, 0.0f, 0.0f }, { 0.01f, 0.05f, 0.02f }, { 0.0f, 0.02f, 0.06f }, { 0.04f, 0.02f, 0.0f } };

    // A DDS (DXT1, DXT3 or DXT5, with its mip maps), or nothing
    Com<IDirect3DTexture9> readDds(const char* path) {
      Com<IDirect3DTexture9> texture;
      FILE* file = std::fopen(path, "rb");

      if (!file)
        return texture;

      std::vector<uint8_t> data;

      if (std::fseek(file, 0, SEEK_END) == 0) {
        long size = std::ftell(file);

        if (size > 128 && size < (64l << 20) && std::fseek(file, 0, SEEK_SET) == 0) {
          data.resize(size_t(size));

          if (std::fread(data.data(), 1, data.size(), file) != data.size())
            data.clear();
        }
      }

      std::fclose(file);

      if (data.size() <= 128 || std::memcmp(data.data(), "DDS ", 4) != 0)
        return texture;

      uint32_t height, width, mips, flags, fourCC;
      std::memcpy(&height, &data[12], 4);
      std::memcpy(&width,  &data[16], 4);
      std::memcpy(&mips,   &data[28], 4);
      std::memcpy(&flags,  &data[80], 4);
      std::memcpy(&fourCC, &data[84], 4);

      D3DFORMAT format = D3DFMT_UNKNOWN;
      uint32_t blockBytes = 16;

      if (flags & 4) {
        if (fourCC == MAKEFOURCC('D', 'X', 'T', '1')) { format = D3DFMT_DXT1; blockBytes = 8; }
        else if (fourCC == MAKEFOURCC('D', 'X', 'T', '3')) format = D3DFMT_DXT3;
        else if (fourCC == MAKEFOURCC('D', 'X', 'T', '5')) format = D3DFMT_DXT5;
      }

      if (format == D3DFMT_UNKNOWN || !width || !height || width > 4096 || height > 4096)
        return texture;

      mips = std::clamp(mips, 1u, 13u);
      uint32_t levels = 0;
      size_t offset = 128;

      // Only the levels that are all there
      for (uint32_t level = 0; level < mips; level++) {
        uint32_t w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        size_t bytes = size_t(std::max(1u, (h + 3) / 4)) * std::max(1u, (w + 3) / 4) * blockBytes;

        if (offset + bytes > data.size())
          break;

        offset += bytes;
        levels++;
      }

      if (!levels || FAILED(g_device->CreateTexture(width, height, levels, 0, format, D3DPOOL_MANAGED, &texture, nullptr)))
        return Com<IDirect3DTexture9>();

      offset = 128;

      for (uint32_t level = 0; level < levels; level++) {
        uint32_t w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        uint32_t rows = std::max(1u, (h + 3) / 4), rowBytes = std::max(1u, (w + 3) / 4) * blockBytes;
        D3DLOCKED_RECT locked = { };

        if (FAILED(texture->LockRect(level, &locked, nullptr, 0)))
          return Com<IDirect3DTexture9>();

        for (uint32_t r = 0; r < rows; r++)
          std::memcpy(static_cast<uint8_t*>(locked.pBits) + size_t(r) * locked.Pitch, &data[offset + size_t(r) * rowBytes], rowBytes);

        texture->UnlockRect(level);
        offset += size_t(rows) * rowBytes;
      }

      return texture;
    }

    IDirect3DTexture9* reticleTexture(uint32_t reticle) {
      if (reticle >= VrScopeReticleCount || !g_device)
        return nullptr;

      if (!g_reticleRead[reticle]) {
        g_reticleRead[reticle] = true;
        g_reticles[reticle] = readDds(ReticleFiles[reticle]);
        Logger::info(str::format("VR: Scopes: the reticle ", ReticleFiles[reticle], g_reticles[reticle] != nullptr ? " read" : " not there, the crosshair is drawn"));
      }

      return g_reticles[reticle].ptr();
    }

    // 05/12 (weapons.d scopereticle=, d3d9.vrScopeTableReticle): the weapon's own reticle when its table gives one and it reads, else True
    // Scopes' (\p own: the table's was taken)
    IDirect3DTexture9* viewReticle(const char* path, uint32_t reticle, bool* own = nullptr) {
      if (own)
        *own = false;

      if (path && g_device) {
        if (IDirect3DTexture9* texture = vrWeaponTablesReticle(g_device, path)) {
          if (own)
            *own = true;

          return texture;
        }
      }

      return reticleTexture(reticle);
    }

    // 27/10: whether each eye has the picture shown on the glass, since when; whether either had it last frame
    bool g_shown[2] = { };

    // 27/10: the last frames' sights (while one was sighted), the one from just before the trigger was pressed
    constexpr float    TriggerLead   = 0.02f;   // s before the press (27/10: the frame on screen; it was 50 ms)
    constexpr float    TriggerEarly  = 0.06f;   // s before it, for the log
    constexpr float    TriggerShot   = 0.6f;    // s after it, the game's shot still the press's
    struct PastSight {
      std::chrono::steady_clock::time_point at;
      VrScopeSight sight;
      float curl = -1.0f;   // 27/10: the right index finger's curl then (-1 unknown)
    };
    // 27/10: the pull looked for at most this long before the press (s)
    constexpr float PullWindow = 0.2f;
    float g_pressCurl = -1.0f, g_startCurl = -1.0f, g_pressAge = 0.0f;
    PastSight g_past[16];
    uint32_t  g_pastNext = 0;
    bool      g_triggerHeld = false;
    bool      g_pressValid  = false;
    std::chrono::steady_clock::time_point g_pressAt;
    VrScopeSight g_pressSight;
    VrScopeSight g_earlySight;
    bool      g_earlyValid  = false;
    uint32_t  g_pressLogs = 0;
    std::chrono::steady_clock::time_point g_shownSince[2];
    bool g_wasShown = false;

    float dot(const VrVector3& a, const VrVector3& b) {
      return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    // A point of the world on the eye's picture (pixels), false behind the eye
    bool project(const VrGameCameraPose& camera, const float frustum[6], UINT width, UINT height,
        const VrVector3& point, float& x, float& y) {
      VrVector3 q = point - camera.position;
      float z = dot(q, camera.forward);

      if (z < 0.1f)
        return false;

      float l = frustum[0], r = frustum[1], t = frustum[2], b = frustum[3];
      x = (dot(q, camera.right) / z - l) / (r - l) * float(width);
      y = (t - dot(q, camera.up) / z) / (t - b) * float(height);
      return std::isfinite(x) && std::isfinite(y);
    }

    void setStates(UINT width, UINT height) {
      D3DVIEWPORT9 viewport = { 0, 0, width, height, 0.0f, 1.0f };
      g_device->SetViewport(&viewport);
      g_device->SetVertexShader(nullptr);
      g_device->SetPixelShader(nullptr);

      g_device->SetRenderState(D3DRS_ZENABLE,            D3DZB_FALSE);
      g_device->SetRenderState(D3DRS_ZWRITEENABLE,       FALSE);
      g_device->SetRenderState(D3DRS_STENCILENABLE,      FALSE);
      g_device->SetRenderState(D3DRS_ALPHATESTENABLE,    FALSE);
      g_device->SetRenderState(D3DRS_ALPHABLENDENABLE,   FALSE);
      g_device->SetRenderState(D3DRS_SCISSORTESTENABLE,  FALSE);
      g_device->SetRenderState(D3DRS_FOGENABLE,          FALSE);
      g_device->SetRenderState(D3DRS_LIGHTING,           FALSE);
      g_device->SetRenderState(D3DRS_SPECULARENABLE,     FALSE);
      g_device->SetRenderState(D3DRS_CULLMODE,           D3DCULL_NONE);
      g_device->SetRenderState(D3DRS_FILLMODE,           D3DFILL_SOLID);
      g_device->SetRenderState(D3DRS_SHADEMODE,          D3DSHADE_GOURAUD);
      g_device->SetRenderState(D3DRS_CLIPPLANEENABLE,    0);
      g_device->SetRenderState(D3DRS_SRGBWRITEENABLE,    FALSE);
      g_device->SetRenderState(D3DRS_COLORWRITEENABLE,
        D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);

      g_device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      g_device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      g_device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      g_device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      g_device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      g_device->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
      g_device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
      g_device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

      g_device->SetSamplerState(0, D3DSAMP_ADDRESSU,    D3DTADDRESS_CLAMP);
      g_device->SetSamplerState(0, D3DSAMP_ADDRESSV,    D3DTADDRESS_CLAMP);
      g_device->SetSamplerState(0, D3DSAMP_MINFILTER,   D3DTEXF_LINEAR);
      g_device->SetSamplerState(0, D3DSAMP_MAGFILTER,   D3DTEXF_LINEAR);
      g_device->SetSamplerState(0, D3DSAMP_MIPFILTER,   D3DTEXF_NONE);
      g_device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
      g_device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    // A bar of a colour along a way (unit) from the centre, from one distance to another, this half wide, as two
    // triangles (moved by half a pixel)
    void bar(ColouredVertex* v, float cx, float cy, float ax, float ay, float from, float to, float half, D3DCOLOR colour) {
      float px = -ay * half - 0.5f, py = ax * half - 0.5f, qx = ay * half - 0.5f, qy = -ax * half - 0.5f;
      float x0 = cx + ax * from, y0 = cy + ay * from, x1 = cx + ax * to, y1 = cy + ay * to;
      const ColouredVertex quad[6] = {
        { x0 + px, y0 + py, 0.0f, 1.0f, colour }, { x1 + px, y1 + py, 0.0f, 1.0f, colour }, { x0 + qx, y0 + qy, 0.0f, 1.0f, colour },
        { x1 + px, y1 + py, 0.0f, 1.0f, colour }, { x1 + qx, y1 + qy, 0.0f, 1.0f, colour }, { x0 + qx, y0 + qy, 0.0f, 1.0f, colour },
      };
      std::copy(std::begin(quad), std::end(quad), v);
    }

  }


  void vrScopeSetEnabled(bool enabled, float maxZoom, bool debug) {
    g_enabled = enabled;
    g_debug   = debug;

    if (debug)
      Logger::info("VR: Scopes: the eyepiece (red ring) and the muzzle (green dot) are marked on the left eye (d3d9.vrScopeDebug)");

    g_maxZoom = std::clamp(maxZoom, 1.0f, 10.0f);
    Logger::info(enabled
      ? str::format("VR: Scopes: a scoped gun's eyepiece held to the eye shows the world magnified (up to ", g_maxZoom, "x, d3d9.vrScopes)")
      : std::string("VR: Scopes: not seen through (d3d9.vrScopes = False)"));
  }


  bool vrScopeModwvrOn() {
    return g_modwvr;
  }


  namespace {
    bool g_modwvr12 = true;
    // 01/12 (MODWVR 1.2 fn 0x10420590, the binoculars): each eye's last place, to pair the eyes with the two eyepieces
    VrVector3 g_twinEye[2] = { };
    bool      g_twinEyeKnown[2] = { };
    int32_t   g_twinPairLogged = -1;
  }

  void vrScopeSetModwvr12(bool on, const char* by) {
    g_modwvr12 = on;
    Logger::info(str::format("VR: Scopes: MODWVR 1.2's scope fixes ", on ? "on (his 1.2 lens rows: the laser rifles' and the Red Glare's rectangular glass, the binoculars' two eyepieces, no reticle where his row says plain)"
      : "off (his 1.1.6 rows as before; the binoculars show no picture)", " (", by, ")"));
  }

  bool vrScopeModwvr12On() {
    return g_modwvr12;
  }


  namespace {
    bool g_ownRows = true;
  }

  void vrScopeSetOwnRows(bool on) {
    g_ownRows = on;
    Logger::info(on ? "VR: Scopes: FNVVR's own lens rows on (vr_scope_table.h OwnScopeLenses: Another Millenia's Hello Kitty, Hitman's Heatmaker, Heilong, Million Knives' Hand, Marine Marksman Rifle / Red Eye, Makeshift AMR's scope, Bitter Memory; Der Bullenwelpe without a scope) (d3d9.vrScopeOwnRows)"
                    : "VR: Scopes: FNVVR's own lens rows off: the eyepiece found as before (d3d9.vrScopeOwnRows)");
  }

  bool vrScopeOwnRowsOn() {
    return g_ownRows;
  }


  void vrScopeSetModwvr(bool on) {
    g_modwvr = on;
    Logger::info(on
      ? "VR: Scopes: MODWVR's scope (modwvr-exato-luneta.md): the cone of 14 degrees, the zoom 2x / 4x / 8x, the picture 512 px, the game's night vision refused on the screen (d3d9.vrScopeModwvr)"
      : "VR: Scopes: the FNVVR scope as before (d3d9.vrScopeModwvr = False)");
  }


  namespace {

    // 16/11 (MODWVR hook 0x10228050): PlayerCharacter::Update (0x93E860) triggers the NightScopeISFX (0x0008CD8C) on the whole screen
    // when a scoped gun is aimed at night; the call (0x0093F10C, returning to 0x0093F111) is refused: the latch stays, the night
    // vision is shown on the scope's glass only
    uint32_t g_nightRefused = 0;

    void* __cdecl nightVisionRefused(void* effect, float strength, uint32_t flag) {
      g_nightRefused++;

      if (g_nightRefused <= 10 || g_nightRefused % 200 == 0)
        Logger::info(str::format("VR: Scopes: the game's full-screen night vision refused (image space modifier ", std::hex,
          effect ? *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(effect) + 0xC) : 0u, std::dec, ", strength ", strength, "; ",
          g_nightRefused, " so far) - it is shown in the scope's picture only (d3d9.vrScopeModwvr)"));

      return nullptr;
    }

  }


  void vrScopeInstallGameHooks() {
    static bool done = false;

    if (done || !g_modwvr)
      return;

    done = true;

    if (VrGameMemory::redirectCall(0x0093F10C, 0x005299A0, reinterpret_cast<const void*>(&nightVisionRefused)))
      Logger::info("VR: Scopes: the game's full-screen night vision for scoped guns is refused (the call at 0x0093F10C)");
    else
      Logger::warn("VR: Scopes: the night vision call at 0x0093F10C was not found: the game's full-screen night vision stays");

    // MODWVR's bSuppressVanillaScope: the HUD's scope mode (23) is left out (22, the iron sights', stays)
    static const uint8_t expected[] = { 0xC7, 0x45, 0xFC, 0x17, 0x00, 0x00, 0x00 };
    static const uint8_t patched[]  = { 0xC7, 0x45, 0xFC, 0x16, 0x00, 0x00, 0x00 };

    if (VrGameMemory::replaceBytes(0x007718E1, expected, patched, sizeof(expected)))
      Logger::info("VR: Scopes: the game's own scope HUD is left out (0x007718E1, as MODWVR's bSuppressVanillaScope)");
    else
      Logger::warn("VR: Scopes: the scope HUD's constant at 0x007718E1 was not found: the game's scope HUD stays");
  }


  void vrScopeSetDevice(IDirect3DDevice9* device) {
    g_device = device;
  }


  void vrScopeSetTint(uint32_t tint) {
    static const char* const Names[VrScopeTintCount] = { "normal", "night vision", "blue", "amber" };
    g_tint = std::min(tint, VrScopeTintCount - 1);
    Logger::info(str::format("VR: Scopes: the view through them is ", Names[g_tint], " (the VR options page's Scope view)"));
  }


  void vrScopeSetHandgun(bool handgun) {
    if (g_handgun != handgun) {
      g_handgun = handgun;
      Logger::info(handgun ? "VR: Scopes: a pistol: its scope sights only with the eye within 30 cm of the lens (held braced at arm's length, no scope view)"
                           : "VR: Scopes: a long gun: its scope sights as before");
    }
  }

  namespace {
    bool         g_panel = false;
    VrScopeSight g_panelSight;
    VrVector3    g_panelFrom = { };
    constexpr float PanelOuter = 5.0f;   // the black around the panel's glass: this many times its radius
    // 18/11 (test of edd6: "the zoom distorted, bad in the eyes"; the log: "4x of the picture around 2174, 1044" = each eye's own picture
    // magnified around a different point until the scope's own view came): the panel shows only its own view (one picture for both eyes,
    // the glass a circle in front of the head that each eye sees in its own perspective), never an eye's picture; that view square and as
    // wide as the glass seen from the eyes over the zoom, laid on the glass rim to rim
    float g_panelTanHalf = 0.0f;
    uint32_t g_panelBlank = 0, g_panelOwn = 0;

    // 05/12 (user: "the binoculars ... should open so I can see what's ahead"): the panel's two owners, the power armour's third-person scope
    // first, then the binoculars (d3d9.vrBinocularsPanel); the binoculars' glass is two overlapping circles
    bool         g_paPanel = false, g_binoPanel = false, g_binoEnabled = true;
    VrScopeSight g_paSight, g_binoSight;
    VrVector3    g_paFrom = { }, g_binoFrom = { };
    bool         g_panelBinocular = false;
    constexpr float BinoCentre = 0.38f, BinoRadius = 0.62f;   // shares of the glass's radius: the two circles' centres (across) and radius

    void applyPanels() {
      bool on = g_paPanel || (g_binoPanel && g_binoEnabled);
      g_panel = on;
      g_panelBinocular = on && !g_paPanel;

      if (on) {
        g_panelSight = g_paPanel ? g_paSight : g_binoSight;
        g_panelSight.valid = true;
        g_panelFrom = g_paPanel ? g_paFrom : g_binoFrom;
        g_sight = g_panelSight;
        g_sightSeen = true;
      }
    }

    // the binoculars' outline: from the glass's middle along (gx, gy) (a unit way across / up), the farther of the two circles' edges
    float binoReach(float gx, float gy) {
      float best = 0.0f;

      for (float s : { -1.0f, 1.0f }) {
        float uc = s * BinoCentre * gx;
        float under = BinoRadius * BinoRadius - BinoCentre * BinoCentre + uc * uc;

        if (under >= 0.0f)
          best = std::max(best, uc + std::sqrt(under));
      }

      return best;
    }
  }


  void vrScopeSetPanel(bool on, const VrScopeSight& sight, const VrVector3& viewFrom) {
    if (on != g_paPanel)
      Logger::info(on ? "VR: Scopes: the power armour's third-person scope panel ON (its glass in front of the eyes, black around, its view from past the character)"
                      : "VR: Scopes: the power armour's third-person scope panel off");

    g_paPanel = on;

    if (on) {
      g_paSight = sight;
      g_paFrom = viewFrom;
    }

    applyPanels();
  }


  void vrScopeSetBinocularPanelEnabled(bool on) {
    g_binoEnabled = on;
    Logger::info(on ? "VR: Binoculars: d3d9.vrBinocularsPanel on: raised to the eyes (the right hand within 22 cm of the head) or with the left trigger held, "
                      "a binocular-shaped glass in front of the eyes shows what is ahead magnified (the binoculars' sight FOV)"
                    : "VR: Binoculars: d3d9.vrBinocularsPanel off: the binoculars as a scope with two eyepieces only (as before 05/12)");
  }


  bool vrScopeBinocularPanelEnabled() {
    return g_binoEnabled;
  }


  void vrScopeSetBinocularPanel(bool on, const VrScopeSight& sight, const VrVector3& viewFrom) {
    on = on && g_binoEnabled;

    if (on != g_binoPanel)
      Logger::info(on ? str::format("VR: Binoculars: their glass UP (", zoomOf(sight), "x, ", g_paPanel ? "the power armour's panel first" : "in front of the eyes", ")")
                      : std::string("VR: Binoculars: their glass down"));

    g_binoPanel = on;

    if (on) {
      g_binoSight = sight;
      g_binoFrom = viewFrom;
    }

    applyPanels();
  }


  bool vrScopeBinocularActive() {
    return g_panel && g_panelBinocular && g_enabled && !g_failed && g_device;
  }


  bool vrScopePanelActive() {
    return g_panel && g_enabled && !g_failed && g_device;
  }


  void vrScopeSetSight(const VrScopeSight& sight) {
    // 18/11: the power armour's third-person panel owns the scope while on
    if (g_panel)
      return;

    // 02/12 (user: "the binoculars don't work"; no line of them in any log since the 1.2 rows): the sighting lines' budget (g_logs, 16 / 24 / 40 a
    // session) given again for each new gun, so the guns drawn later in a session (the binoculars) still log how the eye met their eyepiece
    if (sight.valid && sight.gun != g_sight.gun) {
      if (g_logs > 0)
        Logger::info(str::format("VR: Scopes: a new gun with a sight: the sighting lines' budget given again (", g_logs, " spent on the last one)"));
      g_logs = 0;
    }

    g_sight = sight;

    if (sight.valid)
      g_sightSeen = true;
    else
      g_sighting[0] = g_sighting[1] = g_shown[0] = g_shown[1] = false;
  }


  namespace {
    // 20/11: d3d9.vrScopeHealPass
    bool g_healPass        = false;
    bool g_healing         = false;
    bool g_healedThisFrame = false;
  }


  void vrScopeNewFrame() {
    g_healedThisFrame = false;
    {
      uint8_t* player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<uint8_t* const*>(VrGame::Player) : nullptr;
      g_nightNow = player && VrGameMemory::readable(reinterpret_cast<uintptr_t>(player) + 0xE08, 1) && player[0xE08] != 0;
    }

    g_wasSighting = g_sight.valid && (g_sighting[0] || g_sighting[1]);
    g_wasShown    = g_sight.valid && (g_shown[0] || g_shown[1]);

    // 27/10: kept for the trigger's press
    PastSight& past = g_past[g_pastNext++ % 16];
    past.at    = std::chrono::steady_clock::now();
    past.sight = g_sight;
    past.sight.valid = g_wasSighting || g_wasShown;
    past.curl = -1.0f;
    g_lastSight   = g_sight;

    if (g_ownView.valid && ++g_ownView.age > ViewMaxAge)
      g_ownView.valid = false;

    // No scope found by the last frame's eyes: nothing is sighted any more
    if (!g_sightSeen)
      g_sighting[0] = g_sighting[1] = g_shown[0] = g_shown[1] = false;

    g_sightSeen   = false;
    g_sight.valid = false;
    g_bestAlpha   = 0.0f;
    g_coneAlpha[0] = g_coneAlpha[1] = 0.0f;

    if (g_panel) {
      g_sight = g_panelSight;
      g_sightSeen = true;
    }
  }


  bool vrScopeSighting() {
    return g_wasSighting;
  }


  // 01/11: holding breath with the left controller trigger locks scope trembling for sniper shots (10s max)
  static bool  g_holdBreath      = false;
  static float g_holdBreathTimer = 0.0f;
  constexpr float ScopeMaxHoldBreath = 10.0f;

  void vrScopeHoldBreath(bool hold, float dt) {
    if (hold) {
      g_holdBreathTimer += dt;
      g_holdBreath = g_holdBreathTimer <= ScopeMaxHoldBreath;
    } else {
      g_holdBreathTimer = 0.0f;
      g_holdBreath = false;
    }
  }


  bool vrScopeIsHoldingBreath() {
    return g_holdBreath;
  }


  bool vrScopeLastSight(VrScopeSight& sight) {
    if (!(g_wasSighting || g_wasShown) || !g_lastSight.valid)
      return false;

    sight = g_lastSight;
    return true;
  }


  bool vrScopePressSight(VrScopeSight& sight) {
    if (!g_pressValid)
      return false;

    sight = g_pressSight;
    return true;
  }


  float vrScopeZoomNow() {
    return g_wasSighting && g_lastSight.valid ? zoomOf(g_lastSight) : 1.0f;
  }


  bool vrScopeNoteTrigger(bool pressed, float indexCurl) {
    bool was = g_triggerHeld;
    g_triggerHeld = pressed;

    // 27/10: the finger's curl kept with this frame's sight
    g_past[(g_pastNext + 15) % 16].curl = indexCurl;

    if (!pressed || was)
      return false;

    // Pressed: the line just before it (the hand turns as the trigger is pulled), the newest that is that old
    auto now = std::chrono::steady_clock::now();
    const PastSight* best = nullptr;
    const PastSight* early = nullptr;

    for (const PastSight& past : g_past) {
      float age = std::chrono::duration<float>(now - past.at).count();

      if (past.sight.valid && age >= TriggerLead && age < 0.3f && (!best || past.at > best->at))
        best = &past;

      if (past.sight.valid && age >= TriggerEarly && age < 0.3f && (!early || past.at > early->at))
        early = &past;
    }

    g_pressValid = best != nullptr;
    g_earlyValid = early != nullptr;
    g_pressAt    = now;

    // 27/10: the trigger's pull begun before it clicked (the line turning with it): back from the press while the
    // finger's curl fell, the line from where it began, if older than the frame on screen
    const PastSight* pull = nullptr;
    g_pressCurl = indexCurl;
    g_startCurl = -1.0f;

    if (indexCurl >= 0.0f) {
      const PastSight* order[16];
      uint32_t count = 0;

      for (const PastSight& past : g_past) {
        float age = std::chrono::duration<float>(now - past.at).count();

        if (past.sight.valid && past.curl >= 0.0f && age >= 0.0f && age < PullWindow)
          order[count++] = &past;
      }

      std::sort(order, order + count, [] (const PastSight* a, const PastSight* b) { return a->at > b->at; });
      float last = indexCurl;
      uint32_t flat = 0;

      for (uint32_t i = 0; i < count; i++) {
        float curl = order[i]->curl;

        if (curl < last - 0.01f) {
          pull = order[i];
          last = curl;
          flat = 0;
        } else if (curl <= last + 0.01f) {
          if (++flat >= 2)
            break;
        } else {
          break;
        }
      }

      if (pull)
        g_startCurl = pull->curl;
    }

    if (pull && (!best || pull->at < best->at))
      best = pull;

    g_pressValid = best != nullptr;
    g_pressAge   = best ? std::chrono::duration<float>(now - best->at).count() : 0.0f;

    if (best)
      g_pressSight = best->sight;

    if (early)
      g_earlySight = early->sight;

    return g_pressValid;
  }


  bool vrScopeShotSight(VrScopeSight& sight, bool* atPress) {
    VrScopeSight last;

    if (atPress)
      *atPress = false;

    if (!vrScopeLastSight(last))
      return false;

    sight = last;
    float since = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_pressAt).count();

    if (!g_pressValid || since > TriggerShot || g_pressSight.gun != last.gun)
      return true;

    // The first shot after the press: along the line from just before it
    g_pressValid = false;
    sight = g_pressSight;

    if (atPress)
      *atPress = true;

    if (g_pressLogs < 16) {
      g_pressLogs++;

      // How far a line turned from another: up and aside of it (degrees)
      auto turn = [] (const VrScopeSight& from, const VrScopeSight& to) {
        VrVector3 side = cross(from.forward, from.up);
        float up    = std::asin(std::clamp(dot(to.forward, from.up), -1.0f, 1.0f)) * 57.29578f;
        float aside = std::asin(std::clamp(dot(to.forward, side), -1.0f, 1.0f)) * 57.29578f;
        return str::format(up, " up, ", aside, " aside");
      };

      Logger::info(str::format("VR: Scopes: the shot ", int(since * 1000.0f), " ms after the trigger's press, along the scope's line ",
        int(g_pressAge * 1000.0f), " ms before it (the finger's curl ", g_pressCurl, " at the press, ", g_startCurl >= 0.0f ? str::format(g_startCurl, " where the pull began")
          : std::string("no pull found"), "); the line turned (degrees) ", g_earlyValid ? turn(g_earlySight, g_pressSight) : std::string("-"),
        " before, ", turn(g_pressSight, last), " from then to the shot"));
    }

    return true;
  }


  void vrScopeSetViewEnabled(bool enabled) {
    g_viewEnabled = enabled;
    Logger::info(enabled ? "VR: Scopes: a scope sighted through shows its own view of the world (d3d9.vrScopeView)"
                         : "VR: Scopes: a scope shows the eye's picture magnified (d3d9.vrScopeView = False)");
  }


  void vrScopeViewPause(float seconds) {
    g_viewPausedUntil = std::chrono::steady_clock::now()
      + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float>(seconds));
  }


  namespace {
    // 19/11: d3d9.vrScopeDumpImage's one frame without the own view (see the dump below)
    bool        g_dumpSkipView  = false;
    bool        g_dumpEyeB      = false;
    uint32_t    g_dumpEye       = 0;
    bool        g_diagWindow    = false;
    // 19/11 (user, after b6a8: "it bugs only the LEFT eye"; the dumps 3-6 were the right eye's): the LEFT eye's whole picture (half size)
    // after its image space, A = after a scope pass, B = after the scope pass left out one frame, C = after a scope pass again
    uint32_t    g_leftStage     = 0;
    bool        g_scopePassRan  = false;
    // 20/11 (the left eye dark after a scope pass; culling, lights in view, rooms DISPROVEN; vrScopeView=False clean): which part of the
    // scope pass does it. Six left eyes in a row, each after one kind of scope pass (the kind set for the frame before it):
    // 1 full, 2 none, 3 culling only (its scene not drawn), 4 with the first-person pass run, 5 with the game's image space run, 6 full
    // 20/11: 5 = like an eye: its first-person pass run with the first-person model culled, and the game's image space run
    enum ScopeVariant : uint32_t { VariantFull = 0, VariantNone = 1, VariantCullOnly = 2, VariantFirstPerson = 3, VariantImageSpace = 4, VariantEyeLike = 5 };
    // 20/11 (the three tests: L4 and L5 never ran, the sight lost after the dumps' hitch): the sight held for the whole sequence
    VrScopeSight g_seqSight;
    uint32_t    g_variantNext   = VariantFull;   // for the coming scope pass
    uint32_t    g_variantNow    = VariantFull;   // the running scope pass's
    uint32_t    g_variantRan    = VariantNone;   // the last frame's (VariantNone: no scope pass)
    constexpr uint32_t LeftStages = 7;
    const char* const VariantNames[6] = { "a FULL scope pass", "NO scope pass", "a scope pass with its scene NOT drawn (culling only)",
      "a scope pass WITH the first-person pass run", "a scope pass WITH the game's image space run" ,
      "a scope pass LIKE AN EYE (first-person pass run with its model culled, image space run)" };
    struct LeftLaid {
      bool  laid = false, own = false, reticle = false;
      float cx = 0.0f, cy = 0.0f, radius = 0.0f, alpha = 0.0f, cone = 0.0f;
    } g_leftLaid;
  }


  namespace {
    bool      g_ownCameraKnown = false;
    VrVector3 g_ownCameraAt    = { };
    VrVector3 g_ownCameraWay   = { };
  }


  float vrScopeOwnViewTan() {
    return g_pendingTan;
  }


  bool vrScopeOwnViewCamera(VrVector3& at, VrVector3& forward) {
    at      = g_ownCameraAt;
    forward = g_ownCameraWay;
    return g_ownCameraKnown;
  }


  bool vrScopeViewWanted(VrGameCameraPose& pose, VrGameFrustum& frustum) {
    // 19/11: d3d9.vrScopeDumpImage: the own view left out one frame, once (the eye after no scope pass, dumps 5 and 6)
    if (g_dumpSkipView || g_variantNext == VariantNone) {
      g_dumpSkipView = false;
      g_variantNext  = VariantFull;
      Logger::info("VR: Scopes: dump: the scope's own view left out THIS frame only (diagnostic): the next frame's eye is drawn after no scope pass");
      return false;
    }

    // 27/10 (user: the shot not where aimed): drawn after the eyes, from the sight they found this frame (it was the
    // last frame's, two frames behind the gun when shown); the next frame's shots are zeroed at it
    // (27/10: whenever the picture is on the glass, sighted or not: the eye's picture is seen from the eye, off the
    // scope's line)
    bool now = g_sight.valid && (g_sighting[0] || g_sighting[1] || g_shown[0] || g_shown[1]);
    // 20/11: d3d9.vrScopeDumpImage: during the left eye's sequence the scope pass runs even with the sight lost
    bool hold = !now && g_leftStage != 0 && g_seqSight.valid;
    const VrScopeSight& sight = now ? g_sight : (g_wasSighting || g_wasShown || !hold) ? g_lastSight : g_seqSight;

    if (!g_viewEnabled || g_viewFailed || !g_device || !(now || g_wasSighting || g_wasShown || hold) || !sight.valid || sight.cheek
     || g_lastTanCircle <= 0.0f || std::chrono::steady_clock::now() < g_viewPausedUntil)
      return false;

    // From the eyepiece along the barrel, the eye's up kept (a scope's picture stands as the world does)
    VrVector3 f  = sight.forward;
    VrVector3 up = g_lastEyeUp - f * dot(g_lastEyeUp, f);
    float length = vrLength(up);

    if (length < 0.1f || !std::isfinite(length))
      return false;

    up = up * (1.0f / length);
    pose.forward  = f;
    pose.up       = up;
    pose.right    = cross(f, up);
    // 18/11: the power armour's third-person panel: from past the character on the aim's line (the glass is at the eyes, behind it)
    pose.position = g_panel ? g_panelFrom : sight.lens;

    // As narrow as the zoom: the eyepiece's half width divided by it, the eye's picture's shape
    float t = g_lastTanCircle / zoomOf(sight);
    frustum.left   = -t * g_lastAspect;
    frustum.right  =  t * g_lastAspect;
    frustum.top    =  t;
    frustum.bottom = -t;

    // 18/11: the panel: square, the glass's own half width over the zoom
    if (g_panel && g_panelTanHalf > 0.0f) {
      t = g_panelTanHalf / zoomOf(sight);
      frustum.left = -t;
      frustum.right = t;
      frustum.top = t;
      frustum.bottom = -t;
    }

    g_pendingTan = t;
    g_pendingGun = sight.gun;
    g_ownCameraKnown = true;
    g_ownCameraAt    = pose.position;
    g_ownCameraWay   = pose.forward;
    return true;
  }


  bool g_vrScopeWatchViewports = false;

  namespace {
    uint32_t g_squareSeen = 0;
    D3DVIEWPORT9 g_seenViewports[6] = { };
    uint32_t g_seenCount = 0;
  }


  void vrScopeNoteViewport(const D3DVIEWPORT9* viewport) {
    if (!viewport || !g_viewSquare)
      return;

    if (viewport->Width == g_viewSquare && viewport->Height == g_viewSquare)
      g_squareSeen++;

    for (uint32_t i = 0; i < g_seenCount; i++) {
      const D3DVIEWPORT9& s = g_seenViewports[i];

      if (s.X == viewport->X && s.Y == viewport->Y && s.Width == viewport->Width && s.Height == viewport->Height)
        return;
    }

    if (g_seenCount < 6)
      g_seenViewports[g_seenCount++] = *viewport;
  }


  namespace {
    uint32_t g_targetWidth = 0, g_targetHeight = 0;
    uint32_t g_clamped = 0;
  }


  void vrScopeViewTarget(uint32_t width, uint32_t height) {
    g_targetWidth  = width;
    g_targetHeight = height;
  }


  bool vrScopeClampViewport(D3DVIEWPORT9& viewport) {
    if (!g_viewDrawing || !g_viewSquare || !g_targetWidth || !g_targetHeight)
      return false;

    if (viewport.X != 0 || viewport.Y != 0 || viewport.Width != g_targetWidth || viewport.Height != g_targetHeight)
      return false;

    viewport.X      = (g_targetWidth - g_viewSquare) / 2;
    viewport.Y      = (g_targetHeight - g_viewSquare) / 2;
    viewport.Width  = g_viewSquare;
    viewport.Height = g_viewSquare;

    if (g_clamped++ == 0)
      Logger::info(str::format("VR: Scopes: the scope's own view kept to the middle ", g_viewSquare, " px of the ",
        g_targetWidth, "x", g_targetHeight, " picture (the game's whole-picture viewports made that square)"));

    return true;
  }



  // 19/11 (user, Bozar: the scope's picture smeared, a black shadow; the coordinator: "we need to SEE it"): d3d9.vrScopeDumpImage, once a
  // session on the 3rd kept own view: PNGs in <game>\fnvvr\scope-dump\ (1-own-view-square = the square as the game drew it, 2-own-view-copy =
  // the copy laid on the glass, 3-eye-before / 4-eye-after = the eye's picture around the glass before and after it is laid), each logged
  // with its format and its numbers (smallest, largest, mean, NaN, infinite, below 0, over 1, near black)
  namespace {
    bool        g_dumpWanted  = false;
    bool        g_dumpDone    = false;
    uint32_t    g_dumpTakes   = 0;
    bool        g_dumpEyeNext = false;
    // 19/11 (user: "not inside the scope, it is the light the scope gives off outwards"; the coordinator: diagnostic only, no guess):
    // after the dumps of a frame that followed a scope pass (3, 4), the scope's own view is left out ONE frame, and the next frame's eye
    // is dumped the same way (5, 6): the eye drawn after a scope pass against the eye drawn after none; the lights logged in between
    // (g_dumpSkipView, g_dumpEyeB, g_dumpEye, g_diagWindow: above vrScopeViewWanted)
    std::string g_dumpWhere   = "?";

    float halfToFloat(uint16_t h) {
      uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
      float value;

      if (exponent == 0)
        value = std::ldexp(float(mantissa), -24);
      else if (exponent == 31)
        value = mantissa ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
      else
        value = std::ldexp(float(mantissa | 0x400), int(exponent) - 25);

      return sign ? -value : value;
    }

    uint32_t crcOf(const uint8_t* data, size_t size) {
      static uint32_t table[256];
      static bool made = false;

      if (!made) {
        for (uint32_t n = 0; n < 256; n++) {
          uint32_t c = n;

          for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);

          table[n] = c;
        }

        made = true;
      }

      uint32_t crc = 0xFFFFFFFFu;

      for (size_t i = 0; i < size; i++)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);

      return ~crc;
    }

    void putBig(std::vector<uint8_t>& out, uint32_t v) {
      out.push_back(uint8_t(v >> 24));
      out.push_back(uint8_t(v >> 16));
      out.push_back(uint8_t(v >> 8));
      out.push_back(uint8_t(v));
    }

    // An RGB PNG, its deflate stream in stored blocks (no compression)
    bool writePng(const std::wstring& path, const std::vector<uint8_t>& rgb, uint32_t width, uint32_t height) {
      std::vector<uint8_t> raw;
      raw.reserve(size_t(height) * (width * 3 + 1));

      for (uint32_t y = 0; y < height; y++) {
        raw.push_back(0);
        raw.insert(raw.end(), rgb.begin() + size_t(y) * width * 3, rgb.begin() + size_t(y + 1) * width * 3);
      }

      std::vector<uint8_t> z = { 0x78, 0x01 };
      uint32_t a1 = 1, a2 = 0;

      for (uint8_t byte : raw) {
        a1 = (a1 + byte) % 65521;
        a2 = (a2 + a1) % 65521;
      }

      size_t at = 0;

      do {
        size_t n = std::min<size_t>(65535, raw.size() - at);
        bool last = at + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(uint8_t(n & 0xFF));
        z.push_back(uint8_t((n >> 8) & 0xFF));
        z.push_back(uint8_t(~n & 0xFF));
        z.push_back(uint8_t((~n >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + at, raw.begin() + at + n);
        at += n;
      } while (at < raw.size());

      putBig(z, (a2 << 16) | a1);

      std::vector<uint8_t> out = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };

      auto chunk = [&out] (const char* type, const std::vector<uint8_t>& data) {
        putBig(out, uint32_t(data.size()));
        size_t start = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        putBig(out, crcOf(out.data() + start, out.size() - start));
      };

      std::vector<uint8_t> header;
      putBig(header, width);
      putBig(header, height);
      header.insert(header.end(), { 8, 2, 0, 0, 0 });
      chunk("IHDR", header);
      chunk("IDAT", z);
      chunk("IEND", std::vector<uint8_t>());

      FILE* file = _wfopen(path.c_str(), L"wb");

      if (!file)
        return false;

      bool ok = std::fwrite(out.data(), 1, out.size(), file) == out.size();
      std::fclose(file);
      return ok;
    }

    std::wstring dumpFolder() {
      std::wstring base = vrModuleDirectory();

      if (base.empty())
        return base;

      CreateDirectoryW((base + L"fnvvr").c_str(), nullptr);
      CreateDirectoryW((base + L"fnvvr\\scope-dump").c_str(), nullptr);
      return base + L"fnvvr\\scope-dump\\";
    }

    // A part of a surface (a render target or a texture's level) read back and written as a PNG, its numbers logged
    void dumpSurface(IDirect3DSurface9* source, const RECT* rect, const wchar_t* file, const char* what,
        float ringX = -1.0f, float ringY = -1.0f, float ringR = 0.0f, uint32_t shrink = 1) {
      if (!g_device || !source)
        return;

      D3DSURFACE_DESC desc = { };
      source->GetDesc(&desc);
      RECT r = rect ? *rect : RECT { 0, 0, LONG(desc.Width), LONG(desc.Height) };
      r.left   = std::clamp<LONG>(r.left,   0, LONG(desc.Width));
      r.right  = std::clamp<LONG>(r.right,  0, LONG(desc.Width));
      r.top    = std::clamp<LONG>(r.top,    0, LONG(desc.Height));
      r.bottom = std::clamp<LONG>(r.bottom, 0, LONG(desc.Height));
      UINT w = UINT(std::max<LONG>(r.right - r.left, 0)) / std::max(shrink, 1u), h = UINT(std::max<LONG>(r.bottom - r.top, 0)) / std::max(shrink, 1u);
      std::string name;

      for (const wchar_t* c = file; *c; c++)
        name += char(*c);

      std::string head = str::format("VR: Scopes: dump ", what, " (format ", uint32_t(desc.Format), ", multisample ", uint32_t(desc.MultiSampleType),
        ", ", desc.Width, "x", desc.Height, ", region ", r.left, ",", r.top, " ", w, "x", h, ")");

      Com<IDirect3DSurface9> plain, memory;

      if (!w || !h
       || FAILED(g_device->CreateRenderTarget(w, h, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &plain, nullptr))
       || FAILED(g_device->StretchRect(source, &r, plain.ptr(), nullptr, shrink > 1 ? D3DTEXF_LINEAR : D3DTEXF_NONE))
       || FAILED(g_device->CreateOffscreenPlainSurface(w, h, desc.Format, D3DPOOL_SYSTEMMEM, &memory, nullptr))
       || FAILED(g_device->GetRenderTargetData(plain.ptr(), memory.ptr()))) {
        Logger::warn(head + ": not read back");
        return;
      }

      D3DLOCKED_RECT locked = { };

      if (FAILED(memory->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
        Logger::warn(head + ": not locked");
        return;
      }

      std::vector<uint8_t> rgb(size_t(w) * h * 3);
      double sum[3] = { };
      // 19/11: the brightness (0.299 0.587 0.114) inside the glass (< 0.9 of its radius), around it (1.15 to 1.6) and further out
      double zoneSum[3] = { };
      uint64_t zoneCount[3] = { };
      float least = 1e30f, most = -1e30f;
      uint64_t nans = 0, infinite = 0, negative = 0, over = 0, black = 0;
      bool known = true;

      for (UINT y = 0; y < h && known; y++) {
        const uint8_t* row = static_cast<const uint8_t*>(locked.pBits) + size_t(y) * locked.Pitch;

        for (UINT x = 0; x < w && known; x++) {
          float c[3] = { };

          switch (desc.Format) {
            case D3DFMT_A8R8G8B8:
            case D3DFMT_X8R8G8B8:
              c[0] = row[x * 4 + 2] / 255.0f;
              c[1] = row[x * 4 + 1] / 255.0f;
              c[2] = row[x * 4] / 255.0f;
              break;
            case D3DFMT_A16B16G16R16F: {
              const uint16_t* q = reinterpret_cast<const uint16_t*>(row) + x * 4;
              c[0] = halfToFloat(q[0]);
              c[1] = halfToFloat(q[1]);
              c[2] = halfToFloat(q[2]);
              break;
            }
            case D3DFMT_A32B32G32R32F: {
              const float* q = reinterpret_cast<const float*>(row) + x * 4;
              c[0] = q[0];
              c[1] = q[1];
              c[2] = q[2];
              break;
            }
            case D3DFMT_A2R10G10B10: {
              uint32_t v = reinterpret_cast<const uint32_t*>(row)[x];
              c[0] = ((v >> 20) & 0x3FF) / 1023.0f;
              c[1] = ((v >> 10) & 0x3FF) / 1023.0f;
              c[2] = (v & 0x3FF) / 1023.0f;
              break;
            }
            case D3DFMT_A2B10G10R10: {
              uint32_t v = reinterpret_cast<const uint32_t*>(row)[x];
              c[0] = (v & 0x3FF) / 1023.0f;
              c[1] = ((v >> 10) & 0x3FF) / 1023.0f;
              c[2] = ((v >> 20) & 0x3FF) / 1023.0f;
              break;
            }
            default:
              known = false;
              break;
          }

          bool dark = true;

          for (int k = 0; k < 3; k++) {
            float v = c[k];

            if (std::isnan(v)) {
              nans++;
              v = 0.0f;
            } else if (std::isinf(v)) {
              infinite++;
              v = v > 0.0f ? 1.0f : 0.0f;
            }

            if (v < 0.0f)
              negative++;

            if (v > 1.0f)
              over++;

            if (v > 0.02f)
              dark = false;

            least = std::min(least, v);
            most  = std::max(most, v);
            sum[k] += v;
            rgb[(size_t(y) * w + x) * 3 + k] = uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
          }

          black += dark ? 1 : 0;

          if (ringR > 0.0f) {
            float px = float(r.left + LONG(x * shrink)) + 0.5f - ringX, py = float(r.top + LONG(y * shrink)) + 0.5f - ringY;
            float at = std::sqrt(px * px + py * py) / ringR;
            int zone = at < 0.9f ? 0 : (at >= 1.15f && at < 1.6f) ? 1 : at >= 1.6f ? 2 : -1;
            float cr = std::isfinite(c[0]) ? c[0] : 0.0f, cg = std::isfinite(c[1]) ? c[1] : 0.0f, cb = std::isfinite(c[2]) ? c[2] : 0.0f;

            if (zone >= 0) {
              zoneSum[zone] += 0.299 * cr + 0.587 * cg + 0.114 * cb;
              zoneCount[zone]++;
            }
          }
        }
      }

      memory->UnlockRect();

      if (!known) {
        Logger::warn(head + ": a format this dump does not read");
        return;
      }

      std::wstring folder = dumpFolder();
      bool written = !folder.empty() && writePng(folder + file, rgb, w, h);
      double n = double(w) * double(h);
      Logger::info(str::format(head, ": ", written ? "written to <game>\\fnvvr\\scope-dump\\" : "NOT written: ", name,
        "; values ", least, " to ", most, ", mean ", sum[0] / n, " ", sum[1] / n, " ", sum[2] / n, "; NaN ", nans, ", infinite ", infinite,
        ", below 0 ", negative, ", over 1 ", over, ", near black ", int(double(black) / n * 100.0), "% of its pixels (the PNG has the values as they are, clamped 0..1)",
        ringR > 0.0f ? str::format("; brightness inside the glass ", zoneCount[0] ? zoneSum[0] / double(zoneCount[0]) : -1.0,
          ", around it (1.15-1.6 radii) ", zoneCount[1] ? zoneSum[1] / double(zoneCount[1]) : -1.0,
          ", further out ", zoneCount[2] ? zoneSum[2] / double(zoneCount[2]) : -1.0) : std::string()));
    }
  }


  bool vrScopeDumpOn() {
    return g_dumpWanted;
  }


  uint32_t vrScopeLeftStage() {
    return g_leftStage;
  }


  bool vrScopeDiagWindow() {
    return g_diagWindow || g_leftStage != 0;
  }


  uint32_t vrScopeDiagVariant() {
    return g_viewDrawing ? g_variantNow : VariantFull;
  }


  void vrScopeLeftEyeDiag(bool after) {
    if (!g_leftStage || !g_device)
      return;

    uint32_t k = g_leftStage - 1;

    if (after) {
      // The variant of THIS frame's scope pass, for the next left eye: 2 none, 3 culling only, 4 with first person, 5 with image space, 6 full
      static const uint32_t Next[LeftStages] = { VariantNone, VariantCullOnly, VariantFirstPerson, VariantImageSpace, VariantFull, VariantEyeLike, VariantFull };
      g_variantNext = Next[k];
      g_leftLaid    = LeftLaid();

      if (++g_leftStage > LeftStages) {
        g_leftStage   = 0;
        g_diagWindow  = false;
        g_variantNext = VariantFull;
        g_seqSight = VrScopeSight();
        Logger::info("VR: Scopes: dump: the left eye after each kind of scope pass done (L1 full, L2 none, L3 culling only, L4 with first person, L5 with image space, L6 full, L7 like an eye; compare their brightness)");
      }

      return;
    }

    Com<IDirect3DSurface9> picture;

    if (FAILED(g_device->GetRenderTarget(0, &picture)) || picture == nullptr)
      return;

    static const wchar_t* const Files[LeftStages] = { L"L1-left-after-full-scope-pass.png", L"L2-left-after-NO-scope-pass.png",
      L"L3-left-after-scope-pass-cull-only.png", L"L4-left-after-scope-pass-with-first-person.png", L"L5-left-after-scope-pass-with-image-space.png",
      L"L6-left-after-full-scope-pass-again.png", L"L7-left-after-scope-pass-like-an-eye.png" };
    static const char* const Whats[LeftStages] = { "L1: the LEFT eye (half size) after its image space", "L2: the LEFT eye (half size) after its image space",
      "L3: the LEFT eye (half size) after its image space", "L4: the LEFT eye (half size) after its image space", "L5: the LEFT eye (half size) after its image space",
      "L6: the LEFT eye (half size) after its image space", "L7: the LEFT eye (half size) after its image space" };
    uint32_t ran = g_scopePassRan ? g_variantRan : uint32_t(VariantNone);
    Logger::info(str::format("VR: Scopes: dump L", k + 1, ": the left eye, ", g_healedThisFrame ? "AFTER the healing pass, " : "no healing pass, ",
      "the frame before it had ", VariantNames[ran],
      "; the scope sighted by the ", g_sighting[0] ? (g_sighting[1] ? "both eyes" : "left eye") : (g_sighting[1] ? "right eye" : "neither eye")));
    dumpSurface(picture.ptr(), nullptr, Files[k], Whats[k], -1.0f, -1.0f, 0.0f, 2);
    g_scopePassRan = false;
  }


  namespace {
    bool g_cleanPass = true;
  }


  void vrScopeSetCleanPass(bool on) {
    g_cleanPass = on;
    Logger::info(on ? "VR: Scopes: d3d9.vrScopeCleanPass = True: the scope's own view drawn as a pass of its own after both eyes (MODWVR's way)"
                    : "VR: Scopes: d3d9.vrScopeCleanPass = False: the scope's own view drawn as a second right eye, as before 20/11");
  }


  bool vrScopeCleanPass() {
    return g_cleanPass;
  }


  namespace {
    bool g_scopeFirst = true;
  }


  void vrScopeSetFirst(bool on) {
    g_scopeFirst = on;
    Logger::info(on ? "VR: Scopes: d3d9.vrScopeFirst = True: the scope's own view drawn first in the frame, before the left eye"
                    : "VR: Scopes: d3d9.vrScopeFirst = False: the scope's own view drawn after both eyes");
  }


  bool vrScopeFirst() {
    return g_scopeFirst;
  }


  void vrScopeSetDumpImage(bool on) {
    g_dumpWanted = on;

    if (on)
      Logger::info("VR: Scopes: d3d9.vrScopeDumpImage: the 3rd own view of the session dumped to <game>\\fnvvr\\scope-dump\\ (1-own-view-square.png, 2-own-view-copy.png, 3-eye-before.png, 4-eye-after.png, then the LEFT eye's whole picture at half size after each kind of scope pass: L1 full, L2 none, L3 culling only, L4 with the first-person pass, L5 with the image space, L6 full again; the game's memory the scope pass leaves to the left eye's draw, start to end)");
  }


  namespace {
    bool g_viewTaken = false;
  }


  bool vrScopeViewTaken() {
    return g_viewTaken;
  }


  void vrScopeNoteOwnTaken(bool kept, const char* where) {
    static uint32_t keptCount = 0, missed = 0, logs = 0;
    static auto since = std::chrono::steady_clock::now();
    static const char* lastWhere = "";
    (kept ? keptCount : missed)++;
    lastWhere = where;
    g_dumpWhere = where ? where : "?";
    auto now = std::chrono::steady_clock::now();

    if (now - since >= std::chrono::seconds(1)) {
      if (g_panel && logs < 400 && ++logs)
        Logger::info(str::format("VR: Scopes: own view drawn ", keptCount, " time(s) in the last ", std::chrono::duration<float>(now - since).count(),
          " s for the third-person panel (kept at ", lastWhere, "), ", missed, " not kept"));
      keptCount = missed = 0;
      since = now;
    }
  }


  void vrScopeViewBegin(uint32_t square) {
    g_scopePassRan = true;
    g_variantNow   = g_variantNext;
    g_variantRan   = g_variantNow;
    g_variantNext  = VariantFull;

    if (g_variantNow != VariantFull)
      Logger::info(str::format("VR: Scopes: dump: THIS frame's scope pass is ", VariantNames[g_variantNow], " (diagnostic, one frame)"));

    g_viewDrawing = true;
    g_viewTaken   = false;
    g_viewSquare  = square;
    g_squareSeen  = 0;
    g_seenCount   = 0;
    g_vrScopeWatchViewports = square != 0;
  }


  bool vrScopeViewPortUsable() {
    return !g_viewPortRejected;
  }


  void vrScopeSetHealPass(bool on) {
    g_healPass = on;
    Logger::info(on ? "VR: Scopes: d3d9.vrScopeHealPass = True: after the scope's own view, a culling-only pass from the left eye's camera"
                    : "VR: Scopes: d3d9.vrScopeHealPass = False: no healing pass after the scope's own view");
  }


  bool vrScopeHealPass() {
    return g_healPass;
  }


  bool vrScopeHealing() {
    return g_healing;
  }


  namespace {
    bool g_runFirstPerson = false;   // 20/11: off (it duplicated the hand, NPCs differed between the eyes); vrScopeLightReset instead
    bool g_lightReset     = true;
  }


  void vrScopeSetRunFirstPerson(bool on) {
    g_runFirstPerson = on;
    Logger::info(on ? "VR: Scopes: d3d9.vrScopeRunFirstPerson = True: the scope's own view runs the first-person pass, its model culled"
                    : "VR: Scopes: d3d9.vrScopeRunFirstPerson = False: the scope's own view skips the first-person pass (the next eye goes dark)");
  }


  bool vrScopeRunFirstPerson() {
    return g_runFirstPerson;
  }


  void vrScopeSetLightReset(bool on) {
    g_lightReset = on;
    Logger::info(on ? "VR: Scopes: d3d9.vrScopeLightReset = True: where the scope pass skips the first-person pass, the world's eye position and lighting offset put back as its end does"
                    : "VR: Scopes: d3d9.vrScopeLightReset = False");
  }


  bool vrScopeLightReset() {
    return g_lightReset;
  }


  namespace {
    bool g_closeFrame = false;   // 20/11: nothing to close in the test of 9157544fcf1e (frame state never 1)
    bool g_skinKey    = true;
  }


  void vrScopeSetCloseFrame(bool on) {
    g_closeFrame = on;
    Logger::info(on ? "VR: Scopes: d3d9.vrScopeCloseFrame = True: the renderer's open frame closed before the scope pass and the first eye after it (as MODWVR)"
                    : "VR: Scopes: d3d9.vrScopeCloseFrame = False");
  }


  bool vrScopeCloseFrame() {
    return g_closeFrame;
  }


  void vrScopeSetSkinKey(bool on) {
    g_skinKey = on;
    Logger::info(on ? "VR: Scopes: d3d9.vrScopeSkinKey = True: the skin matrices' key raised right before and after the scope pass (the eyes no longer reuse its bone matrices)"
                    : "VR: Scopes: d3d9.vrScopeSkinKey = False");
  }


  bool vrScopeSkinKey() {
    return g_skinKey;
  }


  // As the dump's culling-only scope pass (L3): the first-person pass, the image space and the scene's draw left out, nothing kept
  void vrScopeHealBegin() {
    g_healing         = true;
    g_healedThisFrame = true;
    g_viewDrawing     = true;
    g_viewSquare      = 0;
    g_viewTaken       = true;
    g_variantNow      = VariantCullOnly;
  }


  void vrScopeHealEnd() {
    g_healing     = false;
    g_viewDrawing = false;
    g_variantNow  = VariantFull;
  }


  void vrScopeViewEnd() {
    g_variantNow  = VariantFull;
    g_viewDrawing = false;
    g_vrScopeWatchViewports = false;
  }


  bool vrScopeViewDrawing() {
    return g_viewDrawing;
  }


  bool vrScopeOwnViewSource(RECT& source) {
    if (!g_ownView.valid || g_ownView.age != 0 || !g_viewTaken || g_healing)
      return false;

    source = g_ownView.source;
    return true;
  }


  void vrScopeViewTake() {
    // 20/11: the healing pass keeps no picture
    if (!g_device || g_viewFailed || g_healing)
      return;

    Com<IDirect3DSurface9> target;

    if (FAILED(g_device->GetRenderTarget(0, &target)) || target == nullptr)
      return;

    D3DSURFACE_DESC desc = { };
    target->GetDesc(&desc);
    UINT square = std::min(desc.Width, desc.Height);

    if (square < 64)
      return;

    // 27/10: drawn into the middle square only: kept if the game's viewport is that square, else the port is not used
    // again (this frame has no picture)
    if (g_viewSquare) {
      D3DVIEWPORT9 viewport = { };
      g_device->GetViewport(&viewport);
      bool drawn = (viewport.Width == g_viewSquare && viewport.Height == g_viewSquare
        && viewport.X == (desc.Width - g_viewSquare) / 2 && viewport.Y == (desc.Height - g_viewSquare) / 2) || g_squareSeen > 0;

      if (!drawn) {
        // 02/11: no longer given up (the device keeps the square, vrScopeClampViewport): this frame's picture only
        std::string seen;

        for (uint32_t i = 0; i < g_seenCount; i++)
          seen += str::format(i ? ", " : "", g_seenViewports[i].X, ",", g_seenViewports[i].Y, " ", g_seenViewports[i].Width, "x", g_seenViewports[i].Height);

        Logger::warn(str::format("VR: Scopes: the scope's own view was drawn into ", viewport.X, ",", viewport.Y, " ", viewport.Width, "x",
          viewport.Height, ", not the middle ", g_viewSquare, " px (the game's viewports in its pass: ", seen.empty() ? std::string("none set") : seen,
          "): the whole picture is drawn again"));
        return;
      }

      static uint32_t squareLogs = 0;

      if (squareLogs < 2) {
        squareLogs++;
        Logger::info(str::format("VR: Scopes: the scope's own view was drawn into the middle ", g_viewSquare, " px (", g_squareSeen,
          " times set while it drew)"));
      }

      square = g_viewSquare;
    }

    // Its middle square, made smaller if the picture is not multisampled (else at its own size)
    bool stretch = desc.MultiSampleType == D3DMULTISAMPLE_NONE;
    // 18/11 (user: "the third-person scope's zoom looks awful"): the power armour's panel fills most of the view: its picture at the whole
    // square drawn (up to 1536 px), not MODWVR's 512 px copy blown up
    UINT size = stretch && !g_panel ? std::min(g_modwvr ? ModwvrViewSize : ViewSizeOld, square) : square;

    if (g_ownView.texture == nullptr || g_ownView.format != desc.Format || g_ownView.size != size) {
      g_ownView.texture = nullptr;
      g_ownView.valid   = false;

      if (FAILED(g_device->CreateTexture(size, size, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &g_ownView.texture, nullptr))) {
        g_ownView.texture = nullptr;
        g_viewFailed = true;
        Logger::warn("VR: Scopes: no texture for the scope's own view, the eye's picture is magnified");
        return;
      }

      g_ownView.format = desc.Format;
      g_ownView.size   = size;
    }

    RECT source = { LONG((desc.Width - square) / 2), LONG((desc.Height - square) / 2), 0, 0 };
    source.right  = source.left + LONG(square);
    source.bottom = source.top + LONG(square);
    Com<IDirect3DSurface9> kept;

    if (FAILED(g_ownView.texture->GetSurfaceLevel(0, &kept))
     || FAILED(g_device->StretchRect(target.ptr(), &source, kept.ptr(), nullptr, stretch ? D3DTEXF_LINEAR : D3DTEXF_NONE))) {
      g_viewFailed = true;
      Logger::warn("VR: Scopes: the scope's own view could not be kept, the eye's picture is magnified");
      return;
    }

    if (g_dumpWanted && !g_dumpDone && ++g_dumpTakes == 3) {
      g_dumpDone    = true;
      g_dumpEyeNext = true;
      g_diagWindow  = true;
      g_leftStage   = 1;
      g_seqSight    = g_sight.valid ? g_sight : g_lastSight;
      dumpSurface(target.ptr(), &source, L"1-own-view-square.png", "1: the own view's square as the game drew it");
      dumpSurface(kept.ptr(), nullptr, L"2-own-view-copy.png", "2: the copy laid on the glass");
    }

    g_ownView.valid    = true;
    g_viewTaken        = true;
    g_ownView.source   = source;
    g_ownView.tanField = g_pendingTan;
    g_ownView.gun      = g_pendingGun;
    g_ownView.age      = 0;

    if (g_viewLogs < 3) {
      g_viewLogs++;
      Logger::info(str::format("VR: Scopes: the scope's own view drawn, ", std::atan(g_pendingTan) * 2.0f * 57.29578f,
        " degrees across, its middle ", square, " px kept at ", size, " px (the picture's format ", uint32_t(desc.Format), ", multisample ",
        uint32_t(desc.MultiSampleType), "; kept at the first-person pass, before the game's image space)"));
    }
  }


  void vrScopeAdjustZoom(float stick, float dt) {
    const VrScopeSight& sight = g_lastSight;

    // 16/11 (MODWVR's 2x / 4x / 8x, one level a push of the right stick; MODWVR cycles them with a tap of the left grip)
    if (g_modwvr) {
      if (!g_wasSighting || !sight.gun) {
        g_zoomLatched = false;
        return;
      }

      if (std::abs(stick) < ZoomDeadZone || !std::isfinite(stick)) {
        g_zoomLatched = false;
        return;
      }

      if (g_zoomLatched || std::abs(stick) < 0.6f)
        return;

      g_zoomLatched = true;
      int& level = g_zoomLevel.try_emplace(sight.gun, 1).first->second;
      int was = level;
      level = std::clamp(level + (stick > 0.0f ? 1 : -1), 0, 2);

      if (level != was)
        Logger::info(str::format("VR: Scopes: zoom ", ModwvrZoom[level], "x (MODWVR's levels 2x / 4x / 8x, the right stick)"));

      return;
    }

    if (!g_wasSighting || !sight.gun || sight.zoom <= 0.0f) {
      g_zooming = false;
      return;
    }

    if (std::abs(stick) < ZoomDeadZone || !std::isfinite(stick)) {
      if (g_zooming)
        Logger::info(str::format("VR: Scopes: zoom ", zoomOf(sight), "x (the right stick)"));

      g_zooming = false;
      return;
    }

    g_zooming = true;
    float& scale = g_zoomScale.try_emplace(sight.gun, 1.0f).first->second;
    float strength = (std::abs(stick) - ZoomDeadZone) / (1.0f - ZoomDeadZone) * (stick > 0.0f ? 1.0f : -1.0f);
    scale *= std::exp(strength * ZoomRate * std::clamp(dt, 0.0f, 0.1f));
    scale = std::clamp(scale, 1.0f / sight.zoom, g_maxZoom / sight.zoom);
  }


  bool vrScopeWanted() {
    return g_enabled && !g_failed && g_device && g_sight.valid;
  }


  namespace {
    constexpr float ScopeNearEye = 0.35f;   // m
    bool g_nearEye = false;
  }


  bool vrScopeNearEye() {
    // 19/11 (user, Bozar's scope: "a black stain on my view, the places and the lighting bugged"; the log 449a: the hold on from the
    // gun's draw, 'the measure replaced by what it was'): MODWVR does nothing to the eye's adaptation (modwvr-exato-luneta.md 2), so
    // with d3d9.vrScopeModwvr the game's adaptation is no longer held with a scope at the eye (the hold froze the exposure the
    // whole time the gun was shouldered and put its measure back on the next draw's sampler 1)
    return g_nearEye && !g_modwvr;
  }


  bool vrScopeBeforeFirstPerson(uint32_t eye, const VrGameCameraPose& camera, const float frustum[6]) {
    g_view.target = nullptr;
    g_debugView.valid  = false;
    g_debugView.target = nullptr;
    g_nearEye = false;

    if (!g_enabled || g_failed || !g_device || !g_sight.valid || eye > 1)
      return false;

    // 01/12 (MODWVR 1.2 fn 0x10420590, the binoculars' twin row): the eyes paired with the two eyepieces by the smaller sum of distances
    // (each eye's last place); this eye's eyepiece stands in for the lens for the rest of this call, put back when it returns
    struct TwinLens {
      VrVector3 saved = { };
      bool      on    = false;
      ~TwinLens() {
        if (on)
          g_sight.lens = saved;
      }
    } twinLens;

    if (g_sight.twin && !g_sight.cheek && !g_panel) {
      g_twinEye[eye] = camera.position;
      g_twinEyeKnown[eye] = true;
      const VrVector3& e0 = g_twinEyeKnown[0] ? g_twinEye[0] : camera.position;
      const VrVector3& e1 = g_twinEyeKnown[1] ? g_twinEye[1] : camera.position;
      bool straight = vrLength(e0 - g_sight.lens) + vrLength(e1 - g_sight.lens2) <= vrLength(e0 - g_sight.lens2) + vrLength(e1 - g_sight.lens);
      twinLens.saved = g_sight.lens;
      twinLens.on    = true;

      if ((eye == 0) != straight)
        g_sight.lens = g_sight.lens2;

      if (int32_t(straight) != g_twinPairLogged) {
        g_twinPairLogged = int32_t(straight);
        Logger::info(str::format("VR: Scopes: binoculars: the left eye looks through eyepiece ", straight ? 1 : 2, " and the right eye through eyepiece ",
          straight ? 2 : 1, " (the pair with the smaller sum of distances, MODWVR 1.2); eyepieces ",
          vrLength(twinLens.saved - g_sight.lens2) / VrGameUnitsPerMetre * 100.0f, " cm apart"));
      }
    }

    {
      VrVector3 at = g_sight.cheek ? g_sight.grip : g_sight.lens;
      g_nearEye = vrLength(at - camera.position) < ScopeNearEye * VrGameUnitsPerMetre;
      static bool told = false;

      if (g_nearEye && !told) {
        told = true;
        Logger::info(g_modwvr ? "VR: Scopes: with one at the eye, the eye's adaptation is left to the game (as MODWVR: nothing held, d3d9.vrScopeModwvr)"
                             : "VR: Scopes: with one at the eye, the eye's adaptation is held");
      }
    }

    // 27/10: the debug marks, on the left eye (the preview)
    if (g_debug && eye == 0) {
      Com<IDirect3DSurface9> target;

      if (SUCCEEDED(g_device->GetRenderTarget(0, &target)) && target != nullptr) {
        D3DSURFACE_DESC desc = { };
        target->GetDesc(&desc);
        DebugView& d = g_debugView;
        VrVector3 eyepiece = g_sight.cheek ? camera.position + g_sight.forward * (CheekRelief * VrGameUnitsPerMetre) : g_sight.lens;
        float depth = std::max(dot(eyepiece - camera.position, camera.forward), 1.0f);

        if (project(camera, frustum, desc.Width, desc.Height, eyepiece, d.ex, d.ey)) {
          d.valid  = true;
          d.target = target;
          d.width  = desc.Width;
          d.height = desc.Height;
          d.er     = std::clamp(g_sight.radius / depth * float(desc.Width) / (frustum[1] - frustum[0]), 3.0f, float(desc.Height) * 0.3f);
          d.hasMuzzle = g_sight.hasMuzzle && project(camera, frustum, desc.Width, desc.Height, g_sight.muzzle, d.mx, d.my);
        }
      }
    }

    // Sighting: the eye close behind the eyepiece, looking down the barrel; with no eyepiece in the model, the eye at
    // the stock over the barrel (a cheek weld), the eyepiece just in front of it
    const float u = VrGameUnitsPerMetre;
    bool was = g_sighting[eye];
    bool sighting = false;
    bool showing  = false;
    VrVector3 eyepiece = g_sight.lens;
    std::string where;

    if (g_panel) {
      // 18/11: the power armour's third-person panel: always seen through, from any eye
      sighting = true;
      showing  = true;
      g_coneAlpha[eye] = 1.0f;
      float axial = std::max(vrLength(g_sight.lens - camera.position), 1.0f);

      if (g_modwvr && 1.0f >= g_bestAlpha) {
        g_bestAlpha = 1.0f;
        g_modwvrTan  = std::clamp(g_sight.radius / axial, 0.0001f, 3.0f);
      }

      where = g_panelBinocular ? "the binoculars' glass" : "the power armour's third-person panel";
    } else if (g_sight.cheek) {
      VrVector3 side = cross(g_sight.forward, g_sight.up);
      VrVector3 e = camera.position - g_sight.grip;
      float along  = dot(e, g_sight.forward) / u;
      float height = dot(e, g_sight.up) / u;
      float aside  = std::abs(dot(e, side)) / u;
      float look   = dot(camera.forward, g_sight.forward);
      sighting = along > -CheekBehind && along < CheekAhead && height > CheekLow && height < (was ? CheekHighKeep : CheekHigh)
        && aside < (was ? CheekSideKeep : CheekSide) && look > (was ? CheekLookKeep : CheekLook);
      eyepiece = camera.position + g_sight.forward * (CheekRelief * u);
      showing  = sighting;
      where = str::format("at the stock, ", int(height * 100.0f), " cm over the barrel and ", int(aside * 100.0f),
        " cm aside, looking ", std::acos(std::clamp(look, -1.0f, 1.0f)) * 57.29578f, " degrees off it");
    } else {
      VrVector3 toLens = g_sight.lens - camera.position;
      float behind = dot(toLens, g_sight.forward);
      float off    = vrLength(toLens - g_sight.forward * behind);
      float look   = dot(camera.forward, g_sight.forward);
      float distance = vrLength(toLens);
      float facing = distance > 1e-3f ? behind / distance : 0.0f;
      sighting = behind > SightNear * u && distance < (was ? SightKeep : SightStart) * u
        && facing > (was ? FaceKeep : FaceStart) && look > (was ? LookKeep : LookStart);
      (void)OffStart;
      (void)OffKeep;
      showing = sighting || (g_sighting[eye ^ 1] && behind > SightNear * u && distance < SightKeep * u && facing > ShowFace);

      // 16/11 (MODWVR, fn 0x103c8680): the eye behind the lens (along the lens axis), within the cone of 14 degrees of that line, any
      // distance; the picture fades out from 66% of the cone; the eye with the most of it gives the frustum
      std::string modwvrWhere;
      // 17/11: a pistol's scope seen at arm's length is no sighting (the braced two-hand hold kept as without the scope)
      const bool handgunFar = g_handgun && behind > HandgunRelief * u;

      if (g_modwvr) {
        VrVector3 d = camera.position - g_sight.lens;
        float len   = vrLength(d);
        float axial = -dot(d, g_sight.forward);
        float alpha = 0.0f;
        float ang   = 3.14f;
        // 05/12 (weapons.d scopecone=): the gun's own cone, else MODWVR's
        const float cone = g_sight.cone > 0.0f ? std::clamp(g_sight.cone, 0.0175f, 1.55f) : ModwvrCone;

        if (len > 1e-4f * u && axial > 0.0f) {
          ang = std::acos(std::clamp(-dot(d, g_sight.forward) / len, -1.0f, 1.0f));

          // 16/11 (user: "one scope takes a while to focus"; the log: the eye 3 to 4 cm off the lens' middle at 15 cm behind it, 14 to
          // 16 degrees, right at the cone's edge, so the picture was faint or gone until the eye was dead on): MODWVR's lens nodes
          // are exact, the eyepiece measured on a mesh is not, and the glass has a size: the angle is taken to the glass's NEAREST
          // edge (less the glass's own angular half width), the cone and its fade as MODWVR's
          ang = std::max(0.0f, ang - std::atan(g_sight.radius / len));

          if (ang < cone)
            alpha = 1.0f - std::clamp((ang - ModwvrFadeFrom * cone) / (ModwvrFadeSpan * cone), 0.0f, 1.0f);
        }

        sighting = alpha > 0.01f && !handgunFar;
        showing  = sighting;
        g_coneAlpha[eye] = sighting ? alpha : 0.0f;
        g_coneAngle[eye] = ang * 57.29578f;
        modwvrWhere = str::format(axial / u * 100.0f, " cm behind the lens on its axis, ", ang * 57.29578f, " degrees off its edge (the cone ",
          cone * 57.29578f, g_sight.cone > 0.0f ? " from weapons.d" : "", ", picture ", int(alpha * 100.0f), "%)");

        if (sighting && alpha >= g_bestAlpha) {
          g_bestAlpha = alpha;
          g_modwvrTan  = std::clamp(g_sight.radius / std::max(axial, ModwvrMinAxial * u), 0.0001f, 3.0f);
        }
      }

      where = str::format(int(behind / u * 100.0f), " cm behind the eyepiece, ", off / u * 100.0f, " cm off its line, looking ",
        int(std::acos(std::clamp(look, -1.0f, 1.0f)) * 57.29578f), " degrees off the barrel");

      if (g_modwvr && !modwvrWhere.empty())
        where = modwvrWhere;

      // How near the eye came while it was not in (every few seconds)
      static float nearest = 1e9f;
      static std::string nearestWhere;
      static uint32_t frames = 0;

      if (!sighting && behind > 0.0f && behind < SightKeep * u && off < nearest) {
        nearest      = off;
        nearestWhere = where;
      }

      if (++frames >= 400) {
        frames = 0;

        if (nearest < 1e8f && g_logs < 40) {
          g_logs++;
          Logger::info(str::format("VR: Scopes: the nearest the eye came, not sighting: ", nearestWhere));
        }

        nearest = 1e9f;
      }
    }

    g_sighting[eye] = sighting;

    if (sighting != was && g_logs < 16) {
      g_logs++;
      Logger::info(str::format("VR: Scopes: the ", eye ? "right" : "left", " eye ", sighting ? "sights through" : "leaves",
        " the scope (", where, ")"));
    }

    // 27/10: shown on the glass from when it comes up, faded in
    if (showing && !g_shown[eye]) {
      g_shownSince[eye] = std::chrono::steady_clock::now();

      if (!sighting && g_logs < 24) {
        g_logs++;
        Logger::info(str::format("VR: Scopes: shown on the glass to the ", eye ? "right" : "left", " eye (", where, ")"));
      }
    }

    g_shown[eye] = showing;

    if (!showing)
      return g_debugView.valid;

    Com<IDirect3DSurface9> target;

    if (FAILED(g_device->GetRenderTarget(0, &target)) || target == nullptr)
      return false;

    D3DSURFACE_DESC desc = { };
    target->GetDesc(&desc);

    if (desc.Width < 64 || desc.Height < 64)
      return false;

    VrVector3 toLens = eyepiece - camera.position;
    // 18/11 (user: "turning aside the scope goes off"): the power armour's panel is head-locked: its glass faces the eye (its picture inside
    // is still the aim's own view, its middle the aim)
    VrVector3 f = g_sight.forward;

    if (g_panel) {
      float tl = vrLength(toLens);

      if (tl > 1e-3f)
        f = toLens * (1.0f / tl);
    }

    // The eyepiece's middle, and where the barrel points, on the eye's picture
    float cx, cy, sx = 0.0f, sy = 0.0f;
    bool own   = g_ownView.valid && g_ownView.gun == g_sight.gun && g_ownView.tanField > 0.0f;

    // 18/11: the panel: its glass's half width as the eyes see it (the own view's width); not drawn from an eye's picture
    if (g_panel) {
      float axial = std::max(vrLength(eyepiece - camera.position), 1.0f);
      g_panelTanHalf = g_sight.radius / axial;
      g_lastTanCircle = g_panelTanHalf;
      g_lastEyeUp = camera.up;
      g_lastAspect = 1.0f;

      if (!own) {
        if (g_panelBlank++ < 6)
          Logger::info("VR: Scopes: the third-person panel waits for its own view (never an eye's picture magnified)");
        return false;
      }

      if (g_panelOwn++ % 600 == 0)
        Logger::info(str::format("VR: Scopes: ", g_panelBinocular ? "the binoculars' glass" : "the third-person panel", " shows its own view (", g_panelOwn, " eyes so far): one picture for both eyes, ",
          zoomOf(g_sight), "x, the glass ", std::atan(g_panelTanHalf) * 57.29578f, " deg each way"));
    }
    bool aimed = project(camera, frustum, desc.Width, desc.Height, camera.position + f * (300.0f * u), sx, sy);

    if (!project(camera, frustum, desc.Width, desc.Height, eyepiece, cx, cy) || (!aimed && !own))
      return false;

    float depth = std::max(dot(toLens, camera.forward), 1.0f);
    float glass = g_sight.radius * (g_modwvr && !g_sight.cheek ? 1.0f : GlassCover);
    float radius = glass / depth * float(desc.Width) / (frustum[1] - frustum[0]);

    if (!std::isfinite(radius) || radius < MinRadius)
      return false;

    // 27/10: the glass's plane, square to the barrel: across and up as the scope's own view has them (the eye's up),
    // the crosshair turned with the gun
    VrVector3 viewUp = camera.up - f * dot(camera.up, f);
    float upLength = vrLength(viewUp);
    viewUp = upLength > 0.1f ? viewUp * (1.0f / upLength) : g_sight.up;
    VrVector3 viewAcross = cross(f, viewUp);
    VrVector3 gunUp = g_sight.up - f * dot(g_sight.up, f);
    float gunLength = vrLength(gunUp);
    gunUp = gunLength > 0.1f ? gunUp * (1.0f / gunLength) : viewUp;
    VrVector3 gunAcross = cross(f, gunUp);
    View& v = g_view;

    // 01/12 (MODWVR 1.2's rect rows: the laser rifles' scope, the Red Glare's eyeglass): the glass a rounded rectangle across the gun's right and up
    // (half sides rectX, rectY and corners rectCorner, shares of the glass's radius); each rim point where its way meets that outline
    const bool rect = g_modwvr12 && g_sight.rect && !g_sight.cheek && !g_panel;
    const float hx = rect ? g_sight.rectX : 1.0f, hy = rect ? g_sight.rectY : 1.0f;

    auto rectReach = [&] (float gx, float gy) {
      if (!rect)
        return 1.0f;

      float c = std::clamp(g_sight.rectCorner, 0.0f, std::min(hx, hy));
      float lo = 0.0f, hi = 2.0f;

      for (uint32_t k = 0; k < 24; k++) {
        float m  = 0.5f * (lo + hi);
        float qx = std::abs(gx) * m - (hx - c), qy = std::abs(gy) * m - (hy - c);
        float d  = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - c;
        (d > 0.0f ? hi : lo) = m;
      }

      return lo;
    };

    for (uint32_t i = 0; i <= Segments; i++) {
      float a = 6.2831853f * float(i) / float(Segments);
      VrVector3 way = viewAcross * std::cos(a) + viewUp * std::sin(a);
      float k = rectReach(dot(way, gunAcross), dot(way, gunUp));

      // 05/12: the binoculars' glass, two overlapping circles side by side
      if (g_panel && g_panelBinocular)
        k = binoReach(std::cos(a), std::sin(a));

      if (!project(camera, frustum, desc.Width, desc.Height, eyepiece + way * (glass * k), v.rimX[i], v.rimY[i])
       || !project(camera, frustum, desc.Width, desc.Height, eyepiece + way * (glass * (k + (g_panel ? PanelOuter - 1.0f : 0.05f))), v.tubeX[i], v.tubeY[i]))
        return false;

      v.rimA[i] = std::cos(a) * k;
      v.rimB[i] = std::sin(a) * k;
      v.rimGA[i] = dot(way, gunAcross) * k;
      v.rimGB[i] = dot(way, gunUp) * k;
    }

    {
      static bool rectLogged = false;

      if (rect != rectLogged) {
        rectLogged = rect;
        Logger::info(rect ? str::format("VR: Scopes: the glass drawn as a rounded rectangle (MODWVR 1.2 rect row): ", hx * 2.0f * glass / VrGameUnitsPerMetre * 100.0f, " x ",
          hy * 2.0f * glass / VrGameUnitsPerMetre * 100.0f, " cm, corners ", g_sight.rectCorner * glass / VrGameUnitsPerMetre * 100.0f, " cm")
          : std::string("VR: Scopes: the glass drawn round again"));
      }
    }

    const VrVector3 hairs[8] = { gunAcross * (-glass * hx), gunAcross * (glass * hx), gunUp * (-glass * hy), gunUp * (glass * hy),
      gunAcross * (-0.55f * glass * hx), gunAcross * (0.55f * glass * hx), gunUp * (-0.55f * glass * hy), gunUp * (0.55f * glass * hy) };

    for (uint32_t i = 0; i < 8; i++) {
      if (!project(camera, frustum, desc.Width, desc.Height, eyepiece + hairs[i], v.hairX[i], v.hairY[i]))
        return false;
    }

    // For the scope's own view, the next frame: the eyepiece's half width as this eye sees it, its up and shape
    float tanCircle = std::min(radius, float(desc.Height) * MaxRadiusShare) / (float(desc.Width) / (frustum[1] - frustum[0]));
    g_lastTanCircle = tanCircle;

    // 16/11 (MODWVR, fn 0x103c8210): the scope's own view as wide as the glass seen from the best eye's axial distance, over the zoom
    if (g_modwvr && !g_sight.cheek && g_modwvrTan > 0.0f)
      g_lastTanCircle = g_modwvrTan;

    g_lastEyeUp     = camera.up;
    g_lastAspect    = float(desc.Width) / float(desc.Height);

    // The kept square of the eye's picture around the aim point (the world without the gun), when the scope's own
    // view is not there
    UINT size = std::min({ CaptureSize, desc.Width, desc.Height });
    float ox = 0.0f, oy = 0.0f;

    if (!own) {
      if (g_capture == nullptr || g_captureFormat != desc.Format || g_captureSize != size) {
        g_capture = nullptr;

        if (FAILED(g_device->CreateTexture(size, size, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &g_capture, nullptr))) {
          g_capture = nullptr;
          g_failed  = true;
          Logger::warn(str::format("VR: Scopes: no texture of the picture's format ", uint32_t(desc.Format), ", scopes are not seen through"));
          return false;
        }

        g_captureFormat = desc.Format;
        g_captureSize   = size;
      }

      ox = std::clamp(std::floor(sx) - float(size / 2), 0.0f, float(desc.Width - size));
      oy = std::clamp(std::floor(sy) - float(size / 2), 0.0f, float(desc.Height - size));
      RECT source = { LONG(ox), LONG(oy), LONG(ox) + LONG(size), LONG(oy) + LONG(size) };
      Com<IDirect3DSurface9> kept;

      if (FAILED(g_capture->GetSurfaceLevel(0, &kept)) || FAILED(g_device->StretchRect(target.ptr(), &source, kept.ptr(), nullptr, D3DTEXF_NONE))) {
        g_failed = true;
        Logger::warn("VR: Scopes: the picture could not be copied, scopes are not seen through");
        return false;
      }
    }

    float age = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_shownSince[eye]).count();

    v.target = target;
    v.width  = desc.Width;
    v.height = desc.Height;
    v.cx     = cx;
    v.cy     = cy;
    v.radius = radius;
    v.sx     = sx;
    v.sy     = sy;
    v.ox     = ox;
    v.oy     = oy;
    v.zoom   = zoomOf(g_sight);
    v.tanCircle = tanCircle;
    v.own    = own;
    v.alpha  = g_modwvr && !g_sight.cheek ? g_coneAlpha[eye] : std::clamp(age / ShowFadeIn, 0.0f, 1.0f);
    v.reticle = g_sight.reticle;
    v.reticlePath = g_sight.reticlePath;
    // 05/12: weapons.d scopereticle=none = clean glass as a 1.2 plain row
    v.plain  = (g_modwvr12 && g_sight.plain) || g_sight.reticleNone;
    return true;
  }

  namespace {

    void drawDebug() {
      DebugView& d = g_debugView;

      if (!d.valid || !g_device || (g_state == nullptr && FAILED(g_device->CreateStateBlock(D3DSBT_ALL, &g_state))))
        return;

      g_state->Capture();
      Com<IDirect3DSurface9> target, depth;
      g_device->GetRenderTarget(0, &target);
      g_device->GetDepthStencilSurface(&depth);
      g_device->SetRenderTarget(0, d.target.ptr());
      g_device->SetDepthStencilSurface(nullptr);
      setStates(d.width, d.height);
      g_device->SetTexture(0, nullptr);
      g_device->SetFVF(ColouredFormat);
      g_device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
      g_device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);

      // The eyepiece: a thin red ring and a cross; the muzzle: a green square
      ColouredVertex v[Segments * 6 + 3 * 6];
      uint32_t n = 0;
      D3DCOLOR red = D3DCOLOR_ARGB(255, 255, 0, 0), green = D3DCOLOR_ARGB(255, 0, 255, 0);
      float w = std::max(1.5f, d.er * 0.05f);

      for (uint32_t i = 0; i < Segments; i++) {
        float a0 = 6.2831853f * float(i) / float(Segments), a1 = 6.2831853f * float(i + 1) / float(Segments);
        float r0 = d.er - w, r1 = d.er + w;
        ColouredVertex quad[6] = {
          { d.ex + r0 * std::cos(a0), d.ey + r0 * std::sin(a0), 0.0f, 1.0f, red }, { d.ex + r1 * std::cos(a0), d.ey + r1 * std::sin(a0), 0.0f, 1.0f, red },
          { d.ex + r0 * std::cos(a1), d.ey + r0 * std::sin(a1), 0.0f, 1.0f, red }, { d.ex + r1 * std::cos(a0), d.ey + r1 * std::sin(a0), 0.0f, 1.0f, red },
          { d.ex + r1 * std::cos(a1), d.ey + r1 * std::sin(a1), 0.0f, 1.0f, red }, { d.ex + r0 * std::cos(a1), d.ey + r0 * std::sin(a1), 0.0f, 1.0f, red },
        };
        std::copy(std::begin(quad), std::end(quad), &v[n]);
        n += 6;
      }

      bar(&v[n], d.ex, d.ey, 1.0f, 0.0f, -d.er * 0.4f, d.er * 0.4f, w * 0.6f, red);
      n += 6;
      bar(&v[n], d.ex, d.ey, 0.0f, 1.0f, -d.er * 0.4f, d.er * 0.4f, w * 0.6f, red);
      n += 6;

      if (d.hasMuzzle) {
        bar(&v[n], d.mx, d.my, 1.0f, 0.0f, -6.0f, 6.0f, 6.0f, green);
        n += 6;
      }

      g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, n / 3, v, sizeof(v[0]));
      g_device->SetRenderTarget(0, target.ptr());
      g_device->SetDepthStencilSurface(depth.ptr());
      g_state->Apply();

      static uint32_t logs = 0;

      if (logs < 3) {
        logs++;
        Logger::info(str::format("VR: Scopes: debug marks on the left eye: eyepiece at ", int(d.ex), ", ", int(d.ey), " radius ", int(d.er),
          d.hasMuzzle ? str::format(" px, muzzle at ", int(d.mx), ", ", int(d.my)) : std::string(" px, no muzzle"), " (picture ", d.width, "x", d.height, ")"));
      }

      d.valid  = false;
      d.target = nullptr;
    }

  }


  void vrScopeAfterImageSpace(uint32_t eye) {
    if (g_view.target == nullptr || !g_device)
      return vrScopeAfterFirstPerson(eye);

    Com<IDirect3DSurface9> now;
    D3DSURFACE_DESC desc = { };

    if (SUCCEEDED(g_device->GetRenderTarget(0, &now)) && now != nullptr && SUCCEEDED(now->GetDesc(&desc))
     && desc.Width == g_view.width && desc.Height == g_view.height) {
      static uint32_t logs = 0;

      if (logs++ < 2)
        Logger::info(str::format("VR: Scopes: drawn after the game's image space (", desc.Width, "x", desc.Height,
          "): its exposure and bloom no longer take the scope's picture"));

      g_view.target = now;
    }

    vrScopeAfterFirstPerson(eye);
  }


  void vrScopeAfterFirstPerson(uint32_t eye) {
    drawDebug();

    if (g_view.target == nullptr || !g_device)
      return;

    if (g_state == nullptr && FAILED(g_device->CreateStateBlock(D3DSBT_ALL, &g_state))) {
      g_failed = true;
      g_view.target = nullptr;
      Logger::warn("VR: Scopes: no state block, scopes are not seen through");
      return;
    }

    // 19/11: d3d9.vrScopeDumpImage: the eye's picture around the glass, before it is laid
    bool dumpEye = g_dumpEyeNext;
    bool dumpB   = !dumpEye && g_dumpEyeB && eye == g_dumpEye;
    RECT eyeRegion = { };

    if (dumpB) {
      g_dumpEyeB = false;
      const View& d = g_view;
      LONG half = LONG(d.radius * 1.6f) + 8;
      eyeRegion = { LONG(d.cx) - half, LONG(d.cy) - half, LONG(d.cx) + half, LONG(d.cy) + half };
      Logger::info(str::format("VR: Scopes: dump B: the glass laid on the ", eye ? "right" : "left", " eye at ", int(d.cx), ", ", int(d.cy), " radius ",
        int(d.radius), " px, ", d.own ? "its own view (one frame older)" : "the eye's picture magnified", ", picture ", int(d.alpha * 100.0f), "%"));
      dumpSurface(g_view.target.ptr(), &eyeRegion, L"5-eye-before-no-scope-pass.png", "5: the eye's picture around the glass, before it is laid, the frame after NO scope pass",
        d.cx, d.cy, d.radius);
    }

    if (dumpEye) {
      g_dumpEyeNext = false;
      g_dumpEye     = eye;
      const View& d = g_view;
      LONG half = LONG(d.radius * 1.6f) + 8;
      eyeRegion = { LONG(d.cx) - half, LONG(d.cy) - half, LONG(d.cx) + half, LONG(d.cy) + half };
      Logger::info(str::format("VR: Scopes: dump: the glass laid on the ", eye ? "right" : "left", " eye at ", int(d.cx), ", ", int(d.cy), " radius ", int(d.radius),
        " px, ", d.own ? "its own view" : "the eye's picture magnified", " (kept at ", g_dumpWhere, "), picture ", int(d.alpha * 100.0f),
        "%; the reticle ", d.reticle, " laid with its texture's colour, alpha = its alpha x the picture's (blend source alpha / 1 - source alpha)"));
      dumpSurface(g_view.target.ptr(), &eyeRegion, L"3-eye-before.png", "3: the eye's picture around the glass, before it is laid, the frame after a scope pass",
        d.cx, d.cy, d.radius);

      if (IDirect3DTexture9* reticle = reticleTexture(d.reticle)) {
        D3DSURFACE_DESC rd = { };
        reticle->GetLevelDesc(0, &rd);
        Logger::info(str::format("VR: Scopes: dump: the reticle's texture ", rd.Width, "x", rd.Height, ", format ", uint32_t(rd.Format), ", pool ", uint32_t(rd.Pool),
          ", ", reticle->GetLevelCount(), " levels"));
      }
    }

    g_state->Capture();

    Com<IDirect3DSurface9> target, depth;
    g_device->GetRenderTarget(0, &target);
    g_device->GetDepthStencilSurface(&depth);
    g_device->SetRenderTarget(0, g_view.target.ptr());
    g_device->SetDepthStencilSurface(nullptr);
    setStates(g_view.width, g_view.height);

    const View& v = g_view;
    const float size = float(g_captureSize);
    const DWORD fade = DWORD(std::clamp(v.alpha, 0.0f, 1.0f) * 255.0f + 0.5f);

    // 27/10: faded in, the gun's glass fading out under it
    if (fade < 255) {
      g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      g_device->SetRenderState(D3DRS_SRCBLEND,         D3DBLEND_SRCALPHA);
      g_device->SetRenderState(D3DRS_DESTBLEND,        D3DBLEND_INVSRCALPHA);
      g_device->SetRenderState(D3DRS_BLENDOP,          D3DBLENDOP_ADD);
    }

    g_device->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_ARGB(fade, 255, 255, 255));
    D3DCOLOR black = D3DCOLOR_ARGB(fade, 0, 0, 0);

    // The tube's dark rim, around the glass
    ColouredVertex rim[Segments * 6];

    for (uint32_t i = 0; i < Segments; i++) {
      const ColouredVertex quad[6] = {
        { v.rimX[i] - 0.5f,      v.rimY[i] - 0.5f,      0.0f, 1.0f, black }, { v.tubeX[i] - 0.5f,     v.tubeY[i] - 0.5f,     0.0f, 1.0f, black },
        { v.rimX[i + 1] - 0.5f,  v.rimY[i + 1] - 0.5f,  0.0f, 1.0f, black }, { v.tubeX[i] - 0.5f,     v.tubeY[i] - 0.5f,     0.0f, 1.0f, black },
        { v.tubeX[i + 1] - 0.5f, v.tubeY[i + 1] - 0.5f, 0.0f, 1.0f, black }, { v.rimX[i + 1] - 0.5f,  v.rimY[i + 1] - 0.5f,  0.0f, 1.0f, black },
      };
      std::copy(std::begin(quad), std::end(quad), &rim[i * 6]);
    }

    g_device->SetTexture(0, nullptr);
    g_device->SetFVF(ColouredFormat);
    g_device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    g_device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, Segments * 2, rim, sizeof(rim[0]));

    // The magnified world on the glass: the scope's own view laid on it (its middle the barrel's line, its rim the
    // view's field at the zoom), else the eye's picture zoom times nearer the aim point
    TexturedVertex disc[Segments + 2];
    float ownScale = v.own ? (v.tanCircle / v.zoom) / (2.0f * g_ownView.tanField) : 0.0f;

    // 18/11: the panel's own view laid rim to rim on its glass (its width is the glass's over the zoom)
    if (g_panel && v.own)
      ownScale = 0.5f;

    auto texel = [&v, size, ownScale] (float x, float y, float a, float b, TexturedVertex& out) {
      if (v.own) {
        out = { x - 0.5f, y - 0.5f, 0.0f, 1.0f, 0.5f + a * ownScale, 0.5f - b * ownScale };
        return;
      }

      float px = v.sx + (x - v.cx) / v.zoom;
      float py = v.sy + (y - v.cy) / v.zoom;
      out = { x - 0.5f, y - 0.5f, 0.0f, 1.0f, (px - v.ox) / size, (py - v.oy) / size };
    };

    texel(v.cx, v.cy, 0.0f, 0.0f, disc[0]);

    for (uint32_t i = 0; i <= Segments; i++)
      texel(v.rimX[i], v.rimY[i], v.rimA[i], v.rimB[i], disc[i + 1]);

    g_device->SetTexture(0, v.own ? g_ownView.texture.ptr() : g_capture.ptr());
    g_device->SetFVF(TexturedFormat);
    g_device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    g_device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
    g_device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);

    // 27/10: in the options page's colour: the picture's brightness in it (night vision brightened)
    bool tinted = false;
    // 16/11 (MODWVR bNightVision): the game's own night vision (refused on the screen) shown on the glass: its latch, player+0xE08
    uint32_t tint = g_tint;

    if (g_modwvr && tint == 0 && g_nightNow)
      tint = 1;

    // 05/12 (user: "can the night-vision marking be an option for SNIPER scopes?"; the VR menu's 'Luneta: marcação'): the marking's shader
    // in place of the tint (vr_thermal_heat.cpp: the green marks or thermal, the scope's own view's mask on s1)
    bool marked = vrThermalScopeBegin(v.own, v.alpha);

    if (!marked && tint > 0 && tint < VrScopeTintCount && !g_tintFailed) {
      if (g_tintShader == nullptr && FAILED(g_device->CreatePixelShader(TintShader, &g_tintShader))) {
        g_tintFailed = true;
        g_tintShader = nullptr;
        Logger::warn("VR: Scopes: the coloured view's shader was not made, the picture keeps its colours");
      }

      if (g_tintShader != nullptr) {
        const float colour[4] = { TintColour[tint][0], TintColour[tint][1], TintColour[tint][2], 0.0f };
        const float lift[4]   = { TintLift[tint][0], TintLift[tint][1], TintLift[tint][2], v.alpha };
        g_device->SetPixelShader(g_tintShader.ptr());
        g_device->SetPixelShaderConstantF(1, colour, 1);
        g_device->SetPixelShaderConstantF(2, lift, 1);
        constexpr float ScopeBrightest = 0.85f;
        const float brightest[4] = { ScopeBrightest, ScopeBrightest, ScopeBrightest, 1.0f };
        g_device->SetPixelShaderConstantF(3, brightest, 1);
        tinted = true;
      }
    }

    g_device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, Segments, disc, sizeof(disc[0]));
    g_device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);

    if (tinted)
      g_device->SetPixelShader(nullptr);

    if (marked)
      vrThermalScopeEnd();

    // 27/10: True Scopes' reticle on the glass, turned with the gun (its ring the eyepiece's), over the picture
    bool tableReticle = false;

    if (IDirect3DTexture9* reticle = v.plain ? nullptr : viewReticle(v.reticlePath, v.reticle, &tableReticle)) {
      // 05/12: a weapons.d reticle covers the whole glass (its centre the aim point), as the Extender lays it over the whole scope picture
      float fill = tableReticle || v.reticle == VrScopeReticleLaser ? 0.5f : 0.5f * ReticleRim;
      TexturedVertex marks[Segments + 2];
      marks[0] = { v.cx - 0.5f, v.cy - 0.5f, 0.0f, 1.0f, 0.5f, 0.5f };

      for (uint32_t i = 0; i <= Segments; i++)
        marks[i + 1] = { v.rimX[i] - 0.5f, v.rimY[i] - 0.5f, 0.0f, 1.0f, 0.5f + v.rimGA[i] * fill, 0.5f - v.rimGB[i] * fill };

      g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      g_device->SetRenderState(D3DRS_SRCBLEND,         D3DBLEND_SRCALPHA);
      g_device->SetRenderState(D3DRS_DESTBLEND,        D3DBLEND_INVSRCALPHA);
      g_device->SetRenderState(D3DRS_BLENDOP,          D3DBLENDOP_ADD);
      g_device->SetSamplerState(0, D3DSAMP_MIPFILTER,  D3DTEXF_LINEAR);
      g_device->SetTexture(0, reticle);
      g_device->SetTextureStageState(0, D3DTSS_COLOROP,   D3DTOP_SELECTARG1);
      g_device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
      g_device->SetTextureStageState(0, D3DTSS_ALPHAOP,   D3DTOP_MODULATE);
      g_device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, Segments, marks, sizeof(marks[0]));
      g_device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      g_device->SetSamplerState(0, D3DSAMP_MIPFILTER,  D3DTEXF_NONE);

      if (fade >= 255)
        g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    } else {

    // The crosshair on the glass: thin dark lines through the middle, thicker towards the rim, turned with the gun
    auto segment = [] (ColouredVertex* out, float x0, float y0, float x1, float y1, float half, D3DCOLOR colour) {
      float dx = x1 - x0, dy = y1 - y0;
      float length = std::hypot(dx, dy);

      if (length < 1e-3f) {
        dx = 1.0f;
        dy = 0.0f;
        length = 1.0f;
      }

      bar(out, x0, y0, dx / length, dy / length, 0.0f, length, half, colour);
    };

    float thin  = std::max(1.0f, v.radius * 0.006f);
    float thick = std::max(2.0f, v.radius * 0.03f);
    ColouredVertex cross[7 * 6];
    segment(&cross[0],  v.hairX[0], v.hairY[0], v.hairX[1], v.hairY[1], thin, black);
    segment(&cross[6],  v.hairX[2], v.hairY[2], v.hairX[3], v.hairY[3], thin, black);
    segment(&cross[12], v.hairX[0], v.hairY[0], v.hairX[4], v.hairY[4], thick, black);
    segment(&cross[18], v.hairX[5], v.hairY[5], v.hairX[1], v.hairY[1], thick, black);
    segment(&cross[24], v.hairX[2], v.hairY[2], v.hairX[6], v.hairY[6], thick, black);
    segment(&cross[30], v.hairX[7], v.hairY[7], v.hairX[3], v.hairY[3], thick, black);

    {
      float dx = v.hairX[1] - v.hairX[0], dy = v.hairY[1] - v.hairY[0];
      float length = std::max(std::hypot(dx, dy), 1e-3f);
      bar(&cross[36], v.cx, v.cy, dx / length, dy / length, -thin * 3.0f, thin * 3.0f, thin * 3.0f, black);
    }

    g_device->SetTexture(0, nullptr);
    g_device->SetFVF(ColouredFormat);
    g_device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    g_device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    // 01/12 (MODWVR 1.2 plain: the binoculars): no crosshair either
    if (!v.plain)
      g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 7 * 2, cross, sizeof(cross[0]));
    }

    g_device->SetRenderTarget(0, target.ptr());
    g_device->SetDepthStencilSurface(depth.ptr());
    g_state->Apply();

    if (eye == 0 && g_leftStage) {
      g_leftLaid.laid    = true;
      g_leftLaid.own     = v.own;
      g_leftLaid.reticle = viewReticle(v.reticlePath, v.reticle) != nullptr;
      g_leftLaid.cx      = v.cx;
      g_leftLaid.cy      = v.cy;
      g_leftLaid.radius  = v.radius;
      g_leftLaid.alpha   = v.alpha;
      g_leftLaid.cone    = g_coneAngle[0];
    }

    if (dumpEye) {
      dumpSurface(g_view.target.ptr(), &eyeRegion, L"4-eye-after.png", "4: the eye's picture around the glass, after it is laid (reticle in)",
        g_view.cx, g_view.cy, g_view.radius);
    }

    if (dumpB) {
      dumpSurface(g_view.target.ptr(), &eyeRegion, L"6-eye-after-no-scope-pass.png", "6: the eye's picture around the glass, after it is laid, the frame after NO scope pass",
        g_view.cx, g_view.cy, g_view.radius);
      g_diagWindow = false;
      Logger::info("VR: Scopes: dump: done (5 and 6: the right eye after no scope pass)");
    }

    static uint32_t drawnLogs = 0;

    if (drawnLogs < 3) {
      drawnLogs++;
      Logger::info(str::format("VR: Scopes: drawn for the ", eye ? "right" : "left", " eye at ", int(v.cx), ", ", int(v.cy),
        " radius ", int(v.radius), " px, ", v.zoom, "x of the picture around ", int(v.sx), ", ", int(v.sy), " (picture ",
        v.width, "x", v.height, ")"));
    }

    g_view.target = nullptr;
  }

}
