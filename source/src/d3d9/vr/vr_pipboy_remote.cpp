#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_menu_capture.h"
#include "vr_pipboy_remote.h"

namespace dxvk {

  namespace {

    using Clock            = std::chrono::steady_clock;
    using AssignFn         = void* (__thiscall*)(void* pointer, void* object);
    using GetPropertyFn    = uint8_t* (__thiscall*)(void* object, uint32_t type);
    using TextureManagerFn = void* (__cdecl*)();
    using BorrowFn         = void* (__thiscall*)(void* manager, void* renderer, uint32_t type,
      uint32_t a, uint32_t b, uint32_t c);

    // The picture on the wire: 192x144, 4-bit brightness, bands of 4 rows (a band's code never passes 4 x 192 bytes)
    constexpr uint32_t Width       = 192;
    constexpr uint32_t Height      = 144;
    constexpr uint32_t BandRows    = 4;
    constexpr uint32_t Bands       = Height / BandRows;
    constexpr uint32_t PacketMost  = 1000;
    constexpr uint8_t  Version     = 1;
    constexpr uint8_t  FlagOpen    = 0x01;
    constexpr uint8_t  FlagKey     = 0x02;

    // Four pictures a second, every band again each 2 s; the first 0.35 s after it opens left out (its menus fade in)
    constexpr double   CaptureEvery = 0.25;
    constexpr double   KeyEvery     = 2.0;
    constexpr double   OpenSettle   = 0.35;

    // His picture shown while heard within 1.5 s; faded out in 0.6 s
    constexpr double   StreamLost   = 1.5;
    constexpr float    FadeTime     = 0.6f;

    // Under his character's root
    constexpr uint32_t SearchDepth  = 40;

    // BSRenderedTexture's NiTexture; BSShaderProperty: its type, alpha, last pass state; BSShaderNoLightingProperty: its
    // base map; NiMaterialProperty: its alpha and revision (as JIP LN's netimmerse.h)
    constexpr uintptr_t RenderedTextureTexture = 0x30;
    constexpr uintptr_t ShaderType             = 0x1C;
    constexpr uint32_t  ShaderTypeNoLighting   = 0x15;
    constexpr uintptr_t ShaderAlpha            = 0x28;
    constexpr uintptr_t ShaderLastPassState    = 0x38;
    constexpr uintptr_t NoLightingBaseMap      = 0x60;
    constexpr uint32_t  MaterialPropertyType   = 2;
    constexpr uintptr_t MaterialAlpha          = 0x3C;
    constexpr uintptr_t MaterialRevision       = 0x44;
    constexpr uintptr_t RefRenderState         = 0x64;
    constexpr uintptr_t RenderStateRoot        = 0x14;

#pragma pack(push, 1)
    struct Header {
      uint32_t magic;
      uint8_t  version;
      uint8_t  flags;
      uint16_t frame;
      uint8_t  width;
      uint8_t  height;
      uint8_t  bandRows;
      uint8_t  bands;
      uint8_t  tint[3];
      uint8_t  reserved;
    };
#pragma pack(pop)
    static_assert(sizeof(Header) == 16, "the screen packet's header");

    double now() {
      static const Clock::time_point start = Clock::now();
      return std::chrono::duration<double>(Clock::now() - start).count();
    }

    template<typename T>
    T& field(void* object, uintptr_t offset) {
      return *reinterpret_cast<T*>(static_cast<uint8_t*>(object) + offset);
    }

    template<typename Fn>
    Fn game(uintptr_t address) {
      return reinterpret_cast<Fn>(address);
    }

    bool readable(const void* object, uintptr_t offset, size_t size = sizeof(uintptr_t)) {
      return object && VrGameMemory::readable(reinterpret_cast<uintptr_t>(object) + offset, size);
    }

    uint8_t* interfaceManager() {
      return VrGameMemory::readable(VrGame::InterfaceManager, sizeof(uintptr_t))
        ? *reinterpret_cast<uint8_t* const*>(VrGame::InterfaceManager) : nullptr;
    }

    uint32_t ownPipBoyState() {
      uint8_t* manager = interfaceManager();
      return readable(manager, VrGame::InterfacePipBoyState, 4) ? field<uint32_t>(manager, VrGame::InterfacePipBoyState) : 0;
    }

    void* niTextureOf(void* rendered) {
      return readable(rendered, RenderedTextureTexture) ? field<void*>(rendered, RenderedTextureTexture) : nullptr;
    }

    IDirect3DTexture9* d3dOf(void* rendered) {
      void* texture = niTextureOf(rendered);
      void* data    = readable(texture, VrGame::TextureRendererData) ? field<void*>(texture, VrGame::TextureRendererData) : nullptr;
      return readable(data, VrGame::TextureDataD3DTexture) ? field<IDirect3DTexture9*>(data, VrGame::TextureDataD3DTexture) : nullptr;
    }

    bool gameCallsOk() {
      static int ok = -1;

      if (ok < 0) {
        ok = VrGameMemory::matches(VrGame::GetTextureManager, VrGame::GetTextureManagerBytes, sizeof(VrGame::GetTextureManagerBytes))
          && VrGameMemory::matches(VrGame::BorrowRenderedTexture, VrGame::BorrowRenderedTexturePrologue, sizeof(VrGame::BorrowRenderedTexturePrologue))
          && VrGameMemory::matches(VrGame::NiPointerAssign, VrGame::NiPointerAssignPrologue, sizeof(VrGame::NiPointerAssignPrologue))
          && VrGameMemory::matches(VrGame::ObjectGetProperty, VrGame::ObjectGetPropertyPrologue, sizeof(VrGame::ObjectGetPropertyPrologue))
          && VrGameMemory::readable(VrGame::Renderer, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? 1 : 0;

        if (!ok)
          Logger::warn("VR: Pip-Boy: the game's texture and property functions were not found: the other players' Pip-Boy screens and glows stay the game's");
      }

      return ok == 1;
    }

    uint8_t* propertyOf(uintptr_t geometry, uint32_t type) {
      if (!geometry || vrGameAsNode(geometry))
        return nullptr;

      return game<GetPropertyFn>(VrGame::ObjectGetProperty)(reinterpret_cast<void*>(geometry), type);
    }

    /// The geometry of a screen's or glow's object: itself, or its node's first child
    uintptr_t geometryOf(uintptr_t object) {
      uintptr_t node = object ? vrGameAsNode(object) : 0;

      if (!node)
        return object;

      auto children = *reinterpret_cast<const uintptr_t* const*>(node + VrGame::NodeChildren);
      auto count    = *reinterpret_cast<const uint16_t*>(node + VrGame::NodeChildCount);
      uintptr_t first = children && count ? children[0] : 0;
      return first && !vrGameAsNode(first) ? first : 0;
    }

    // ---- 4-bit run lengths: a byte (value << 4 | n), n < 15 a run of n + 1, n = 15 a run of 16 + the next byte

    void encodeBand(const uint8_t* pixels, uint32_t count, std::vector<uint8_t>& out) {
      uint32_t i = 0;

      while (i < count) {
        uint8_t  v   = pixels[i];
        uint32_t run = 1;

        while (i + run < count && pixels[i + run] == v && run < 271)
          run++;

        if (run <= 15) {
          out.push_back(uint8_t((v << 4) | (run - 1)));
        } else {
          out.push_back(uint8_t((v << 4) | 15));
          out.push_back(uint8_t(run - 16));
        }

        i += run;
      }
    }

    bool decodeBand(const uint8_t* code, uint32_t size, uint8_t* pixels, uint32_t count) {
      uint32_t at = 0, i = 0;

      while (at < size && i < count) {
        uint8_t  b   = code[at++];
        uint32_t run = (b & 15) + 1;

        if ((b & 15) == 15) {
          if (at >= size)
            return false;

          run = 16 + code[at++];
        }

        if (i + run > count)
          return false;

        std::memset(pixels + i, b >> 4, run);
        i += run;
      }

      return i == count && at == size;
    }

    // ---- Sender

    struct Sender {
      bool               callbackSet = false;
      bool               wanted      = false;
      bool               failed      = false;
      bool               open        = false;
      double             openedAt    = 0.0;
      double             nextCapture = 0.0;
      double             nextKey     = 0.0;
      IDirect3DSurface9* steps[3]    = { };
      IDirect3DSurface9* readback    = nullptr;
      bool               pending     = false;
      uint16_t           frame       = 0;
      bool               hasLast     = false;
      uint8_t            last[Width * Height] = { };
      uint8_t            tint[3]     = { 26, 255, 96 };
      uint32_t           closing     = 0;
      double             nextClosing = 0.0;
      std::vector<std::vector<uint8_t>> outgoing;

      // The log's, over 5 s
      double             sayAt       = 0.0;
      uint32_t           pictures    = 0;
      uint32_t           keys        = 0;
      uint32_t           packets     = 0;
      uint32_t           bytes       = 0;
      uint32_t           bandsSent   = 0;
      uint32_t           sentTo      = 0;
      uint32_t           sentBytes   = 0;
      uint32_t           tooFar      = 0;
      uint32_t           noOneNear   = 0;
    };

    Sender s;

    void releaseSurfaces() {
      for (IDirect3DSurface9*& step : s.steps) {
        if (step)
          step->Release();

        step = nullptr;
      }

      if (s.readback)
        s.readback->Release();

      s.readback = nullptr;
      s.pending  = false;
    }

    bool makeSurfaces(IDirect3DDevice9* device) {
      if (s.readback)
        return true;

      static const UINT sizes[3][2] = { { 640, 480 }, { 320, 240 }, { Width, Height } };

      for (uint32_t i = 0; i < 3; i++) {
        if (FAILED(device->CreateRenderTarget(sizes[i][0], sizes[i][1], D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s.steps[i], nullptr))) {
          releaseSurfaces();
          return false;
        }
      }

      if (FAILED(device->CreateOffscreenPlainSurface(Width, Height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &s.readback, nullptr))) {
        releaseSurfaces();
        return false;
      }

      return true;
    }

    std::vector<uint8_t> newPacket(uint8_t flags) {
      std::vector<uint8_t> packet(sizeof(Header));
      Header header = { };
      header.magic    = VrPipScreenMagic;
      header.version  = Version;
      header.flags    = flags;
      header.frame    = s.frame;
      header.width    = uint8_t(Width);
      header.height   = uint8_t(Height);
      header.bandRows = uint8_t(BandRows);
      header.bands    = 0;
      std::memcpy(header.tint, s.tint, 3);
      std::memcpy(packet.data(), &header, sizeof(header));
      packet.reserve(PacketMost);
      return packet;
    }

    void addBand(std::vector<uint8_t>& packet) {
      packet[offsetof(Header, bands)]++;
    }

    /// The picture read back last time: brightness, colour, the bands that changed
    void sendPicture() {
      D3DLOCKED_RECT locked = { };

      if (!s.readback || FAILED(s.readback->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
        return;

      uint8_t  pixels[Width * Height];
      uint64_t sum[3] = { };
      uint64_t weight = 0;

      for (uint32_t y = 0; y < Height; y++) {
        const uint8_t* row = static_cast<const uint8_t*>(locked.pBits) + y * locked.Pitch;

        for (uint32_t x = 0; x < Width; x++) {
          // A8R8G8B8 in memory: B G R A
          uint32_t b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
          uint32_t m = std::max(r, std::max(g, b));
          pixels[y * Width + x] = uint8_t((m * 15 + 127) / 255);

          if (m >= 96) {
            sum[0] += r * m;
            sum[1] += g * m;
            sum[2] += b * m;
            weight += m;
          }
        }
      }

      s.readback->UnlockRect();

      // The HUD's colour as drawn, at full brightness
      if (weight) {
        uint64_t most = std::max(sum[0], std::max(sum[1], sum[2]));

        for (uint32_t c = 0; c < 3 && most; c++)
          s.tint[c] = uint8_t(std::min<uint64_t>(255, sum[c] * 255 / most));
      }

      double t = now();
      bool key = !s.hasLast || t >= s.nextKey;

      if (key)
        s.nextKey = t + KeyEvery;

      s.frame++;
      s.pictures++;
      s.keys += key ? 1 : 0;

      std::vector<uint8_t> packet = newPacket(uint8_t(FlagOpen | (key ? FlagKey : 0)));
      std::vector<uint8_t> code;
      uint32_t changed = 0;

      for (uint32_t band = 0; band < Bands; band++) {
        const uint8_t* cur = pixels + band * BandRows * Width;
        const uint8_t* was = s.last + band * BandRows * Width;

        if (!key && std::memcmp(cur, was, BandRows * Width) == 0)
          continue;

        code.clear();
        encodeBand(cur, BandRows * Width, code);

        if (packet.size() + 3 + code.size() > PacketMost) {
          s.outgoing.push_back(std::move(packet));
          packet = newPacket(uint8_t(FlagOpen | (key ? FlagKey : 0)));
        }

        packet.push_back(uint8_t(band));
        packet.push_back(uint8_t(code.size() & 0xFF));
        packet.push_back(uint8_t(code.size() >> 8));
        packet.insert(packet.end(), code.begin(), code.end());
        addBand(packet);
        changed++;
      }

      // Nothing changed: one packet without bands (he knows it is still open)
      s.outgoing.push_back(std::move(packet));
      s.bandsSent += changed;
      std::memcpy(s.last, pixels, sizeof(pixels));
      s.hasLast = true;
    }

    /// VrMenuCapture's: the rendered menu just drawn
    void capture(IDirect3DSurface9* menu, const RECT& drawn) {
      if (!s.wanted || s.failed || !menu || !s.open || ownPipBoyState() != 3)
        return;

      double t = now();

      if (t - s.openedAt < OpenSettle || t < s.nextCapture)
        return;

      s.nextCapture = t + CaptureEvery;

      IDirect3DDevice9* device = nullptr;

      if (FAILED(menu->GetDevice(&device)) || !device)
        return;

      if (!makeSurfaces(device)) {
        s.failed = true;
        Logger::warn("VR: Pip-Boy: our screen for the others: its small targets could not be made, not sent");
        device->Release();
        return;
      }

      // Last capture's picture (its copy done by now: no wait for the GPU)
      if (s.pending) {
        s.pending = false;
        sendPicture();
      }

      bool ok = SUCCEEDED(device->StretchRect(menu, &drawn, s.steps[0], nullptr, D3DTEXF_LINEAR))
             && SUCCEEDED(device->StretchRect(s.steps[0], nullptr, s.steps[1], nullptr, D3DTEXF_LINEAR))
             && SUCCEEDED(device->StretchRect(s.steps[1], nullptr, s.steps[2], nullptr, D3DTEXF_LINEAR))
             && SUCCEEDED(device->GetRenderTargetData(s.steps[2], s.readback));

      device->Release();

      if (!ok) {
        s.failed = true;
        Logger::warn(str::format("VR: Pip-Boy: our screen for the others: the menu's image (", drawn.right - drawn.left, "x",
          drawn.bottom - drawn.top, ") could not be scaled down or read back, not sent"));
        return;
      }

      s.pending = true;
    }

    // ---- Receiver

    struct Stream {
      uint64_t peer      = 0;
      uint8_t  pixels[Width * Height] = { };
      uint8_t  tint[3]   = { 26, 255, 96 };
      bool     open      = false;
      bool     hasPicture = false;
      double   heard     = -100.0;
      uint16_t frame     = 0;
      bool     changed   = false;

      // The log's, over 5 s
      uint32_t packets   = 0;
      uint32_t bytes     = 0;
      uint32_t bands     = 0;
      uint32_t frames    = 0;
      uint32_t bad       = 0;
    };

    std::vector<Stream> g_streams;

    Stream* stream(uint64_t peer, bool make) {
      for (Stream& known : g_streams) {
        if (known.peer == peer)
          return &known;
      }

      if (!make)
        return nullptr;

      g_streams.emplace_back();
      g_streams.back().peer = peer;
      return &g_streams.back();
    }

    struct Mark {
      uint64_t  peer    = 0;
      uintptr_t actor   = 0;
      bool      open    = false;
      bool      light   = false;
      float     apart   = 1e9f;
      uintptr_t screen  = 0;
      uintptr_t glow    = 0;
    };

    std::vector<Mark> g_marks;
    std::vector<Mark> g_lastMarks;

    // What each player's Pip-Boy was said as (the log, on a change)
    struct Said {
      uint64_t peer   = 0;
      int      state  = -1;
      int      model  = -1;
    };

    std::vector<Said> g_said;

    Said& said(uint64_t peer) {
      for (Said& known : g_said) {
        if (known.peer == peer)
          return known;
      }

      g_said.push_back(Said());
      g_said.back().peer = peer;
      return g_said.back();
    }

    // The one picture shown (the property is the model's, shared by its copies): its texture borrowed from the game
    struct Show {
      void*              texture  = nullptr;
      IDirect3DSurface9* upload   = nullptr;
      bool               failed   = false;
      uint64_t           peer     = 0;
      float              level    = 0.0f;
      float              uploaded = -1.0f;
      double             lastFrame = -1.0;
      uint32_t           uploads  = 0;
      uint32_t           applied  = 0;
      uint32_t           noScreen = 0;
      double             sayAt    = 0.0;
    };

    Show g_show;

    bool borrow() {
      if (g_show.texture)
        return true;

      void* renderer = *reinterpret_cast<void* const*>(VrGame::Renderer);
      void* textures = game<TextureManagerFn>(VrGame::GetTextureManager)();
      void* borrowed = textures && renderer ? game<BorrowFn>(VrGame::BorrowRenderedTexture)(textures, renderer,
        VrGame::InterfaceFxTextureType, 0, 0, 0) : nullptr;

      if (!borrowed || !d3dOf(borrowed)) {
        g_show.failed = true;
        Logger::warn("VR: Pip-Boy: no texture could be borrowed from the game for the other player's screen: his Pip-Boy shows the game's");
        return false;
      }

      game<AssignFn>(VrGame::NiPointerAssign)(&g_show.texture, borrowed);
      return true;
    }

    /// His picture, at the fade's level, into the borrowed texture
    bool upload(const Stream& from, float level) {
      IDirect3DTexture9* target = d3dOf(g_show.texture);
      IDirect3DDevice9*  device = nullptr;

      if (!target || FAILED(target->GetDevice(&device)) || !device)
        return false;

      if (!g_show.upload && FAILED(device->CreateOffscreenPlainSurface(Width, Height, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_show.upload, nullptr))) {
        g_show.upload = nullptr;
        device->Release();
        return false;
      }

      D3DLOCKED_RECT locked = { };
      bool ok = SUCCEEDED(g_show.upload->LockRect(&locked, nullptr, 0));

      if (ok) {
        uint32_t lut[16];

        for (uint32_t v = 0; v < 16; v++) {
          float k = level * float(v) / 15.0f;
          uint32_t r = uint32_t(std::lround(from.tint[0] * k));
          uint32_t g = uint32_t(std::lround(from.tint[1] * k));
          uint32_t b = uint32_t(std::lround(from.tint[2] * k));
          lut[v] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }

        for (uint32_t y = 0; y < Height; y++) {
          uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(locked.pBits) + y * locked.Pitch);

          for (uint32_t x = 0; x < Width; x++)
            row[x] = lut[from.pixels[y * Width + x] & 15];
        }

        g_show.upload->UnlockRect();

        IDirect3DSurface9* surface = nullptr;
        ok = SUCCEEDED(target->GetSurfaceLevel(0, &surface)) && surface
          && SUCCEEDED(device->StretchRect(g_show.upload, nullptr, surface, nullptr, D3DTEXF_LINEAR));

        if (surface)
          surface->Release();
      }

      device->Release();
      return ok;
    }

    /// Our own first-person screen's property (the log: is his the same object?)
    uint8_t* ownScreenProperty() {
      uint8_t* player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);
      uint8_t* root   = readable(player, VrGame::PlayerFirstPersonRoot) ? field<uint8_t*>(player, VrGame::PlayerFirstPersonRoot) : nullptr;
      uintptr_t screen = root ? vrFindGameObject(reinterpret_cast<uintptr_t>(root), VrGame::PipBoyScreenNodeName, 32) : 0;

      if (!screen && root)
        screen = vrFindGameObject(reinterpret_cast<uintptr_t>(root), VrGame::PipBoyScreenNodeAltName, 32);

      return propertyOf(geometryOf(screen), VrGame::ShadePropertyType);
    }

    // What the scene pass changed, put back after it
    struct Saved {
      enum class Kind { Flags, MaterialAlpha, ShaderAlpha, BaseMap } kind;
      uint8_t* at    = nullptr;
      uint32_t flags = 0;
      float    alpha = 0.0f;
      void*    map   = nullptr;
    };

    std::vector<Saved> g_saved;
    bool               g_inScene = false;

  }


  void vrPipScreenSendTick(bool anyPeer, bool anyoneNear) {
    s.wanted = anyoneNear;
    bool open = ownPipBoyState() == 3;
    double t = now();

    // Nobody near: a picture read back earlier is not sent later, out of date
    if (!anyoneNear)
      s.pending = false;

    // The menu's image only taken while it can go to someone
    bool want = anyoneNear && !s.failed;

    if (want != s.callbackSet) {
      VrMenuCapture::setNetCopy(want ? VrMenuCapture::CopyFn(&capture) : VrMenuCapture::CopyFn());
      s.callbackSet = want;
    }

    if (open && !s.open) {
      s.open        = true;
      s.openedAt    = t;
      s.nextCapture = 0.0;
      s.hasLast     = false;
      s.pending     = false;
      s.closing     = 0;
      s.sayAt       = t + 5.0;

      if (anyPeer)
        Logger::info(anyoneNear ? "VR: Pip-Boy: ours opened: its screen goes to the players within 15 m (4 pictures a second, 192x144)"
                                : "VR: Pip-Boy: ours opened: nobody within 15 m, its screen not sent (until one comes near)");
    } else if (!open && s.open) {
      s.open    = false;
      s.pending = false;
      // Said closed three times, over half a second (a packet may be lost)
      s.closing     = anyoneNear ? 3 : 0;
      s.nextClosing = t;

      if (anyPeer)
        Logger::info(str::format("VR: Pip-Boy: ours closed: ", s.pictures, " picture(s) of its screen sent since the last count; ",
          s.closing ? "said closed to the others" : "nobody near to tell"));
    }

    if (s.closing && t >= s.nextClosing) {
      s.closing--;
      s.nextClosing = t + 0.2;
      s.outgoing.push_back(newPacket(0));
    }

    if (s.open && t >= s.sayAt) {
      s.sayAt = t + 5.0;

      if (anyPeer)
        Logger::info(str::format("VR: Pip-Boy: our screen to the others in 5 s: ", s.pictures, " picture(s) (", s.pictures / 5.0f, " a second, ",
        s.keys, " whole), ", s.bandsSent, " band(s) changed, ", s.packets, " packet(s), ", s.bytes, " bytes (", s.bytes / 5, " bytes/s); sent ",
        s.sentTo, " time(s) to players within 15 m (", s.sentBytes / 5, " bytes/s in all), ", s.tooFar, " time(s) to one farther, ",
        s.noOneNear, " frame(s) with nobody near", s.failed ? "; FAILED (see above)" : ""));
      s.pictures = s.keys = s.packets = s.bytes = s.bandsSent = s.sentTo = s.sentBytes = s.tooFar = s.noOneNear = 0;
    }

    if (s.open && !anyoneNear)
      s.noOneNear++;
  }


  void vrPipScreenTakeOutgoing(std::vector<std::vector<uint8_t>>& out) {
    for (auto& packet : s.outgoing) {
      s.packets++;
      s.bytes += uint32_t(packet.size());
      out.push_back(std::move(packet));
    }

    s.outgoing.clear();
  }


  void vrPipScreenSentTo(uint32_t players, uint32_t bytes, uint32_t distant) {
    s.sentTo    += players;
    s.sentBytes += bytes;
    s.tooFar    += distant;
  }


  void vrPipScreenHeard(uint64_t peer, const uint8_t* data, uint32_t size) {
    Header header;

    if (!data || size < sizeof(header))
      return;

    std::memcpy(&header, data, sizeof(header));

    if (header.magic != VrPipScreenMagic)
      return;

    Stream* st = stream(peer, true);
    st->packets++;
    st->bytes += size;

    if (header.version != Version || header.width != Width || header.height != Height || header.bandRows != BandRows) {
      if (st->bad++ == 0)
        Logger::warn(str::format("VR: Pip-Boy: the other player's screen came in another form (version ", uint32_t(header.version), ", ",
          uint32_t(header.width), "x", uint32_t(header.height), ", bands of ", uint32_t(header.bandRows), "): left out (another FNVVR)"));
      return;
    }

    bool wasOpen = st->open;
    st->heard = now();
    st->open  = (header.flags & FlagOpen) != 0;
    std::memcpy(st->tint, header.tint, 3);

    if (st->open != wasOpen) {
      Logger::info(str::format("VR: Pip-Boy: the other player's screen ", st->open ? "comes (his Pip-Boy open)" : "stops (his Pip-Boy closed)",
        ", his HUD's colour ", uint32_t(header.tint[0]), " ", uint32_t(header.tint[1]), " ", uint32_t(header.tint[2])));
    }

    uint32_t at = sizeof(header);
    uint32_t got = 0;

    for (uint32_t i = 0; i < header.bands; i++) {
      if (at + 3 > size) {
        st->bad++;
        break;
      }

      uint32_t band = data[at];
      uint32_t length = uint32_t(data[at + 1]) | (uint32_t(data[at + 2]) << 8);
      at += 3;

      if (band >= Bands || at + length > size) {
        st->bad++;
        break;
      }

      // Decoded aside, so a broken band leaves the last good one
      uint8_t rows[BandRows * Width];

      if (decodeBand(data + at, length, rows, BandRows * Width)) {
        std::memcpy(st->pixels + band * BandRows * Width, rows, sizeof(rows));
        got++;
      } else {
        st->bad++;
      }

      at += length;
    }

    if (got) {
      st->bands += got;
      st->changed = true;
      st->hasPicture = st->hasPicture || (header.flags & FlagKey) != 0;
    }

    if (header.frame != st->frame) {
      st->frame = header.frame;

      if (st->open)
        st->frames++;
    }
  }


  void vrPipScreenForget(uint64_t peer) {
    for (size_t i = 0; i < g_streams.size(); i++) {
      if (g_streams[i].peer == peer) {
        g_streams.erase(g_streams.begin() + i);
        break;
      }
    }

    if (g_show.peer == peer)
      g_show.peer = 0;
  }


  void vrPipRemoteNewFrame() {
    double t = now();
    float dt = g_show.lastFrame < 0.0 ? 0.0f : float(std::min(t - g_show.lastFrame, 0.1));
    g_show.lastFrame = t;

    g_lastMarks.swap(g_marks);
    g_marks.clear();

    if (g_inScene)
      vrPipRemoteSceneEnd();

    // The nearest player drawn whose screen comes (open, heard lately, a whole picture had)
    const Stream* best = nullptr;
    float bestApart = 1e9f;

    for (const Mark& mark : g_lastMarks) {
      const Stream* st = stream(mark.peer, false);

      if (st && st->open && st->hasPicture && t - st->heard < StreamLost && mark.apart < bestApart) {
        best = st;
        bestApart = mark.apart;
      }
    }

    if (best && best->peer != g_show.peer) {
      g_show.peer = best->peer;
      g_show.level = 0.0f;
      g_show.uploaded = -1.0f;
    }

    float target = best ? 1.0f : 0.0f;
    g_show.level = target > g_show.level ? std::min(target, g_show.level + dt / FadeTime) : std::max(target, g_show.level - dt / FadeTime);

    Stream* shown = g_show.peer ? stream(g_show.peer, false) : nullptr;

    if (!shown)
      g_show.level = 0.0f;

    if (shown && g_show.level > 0.0f && !g_show.failed && gameCallsOk()
     && (shown->changed || g_show.level != g_show.uploaded) && borrow()) {
      if (upload(*shown, g_show.level)) {
        g_show.uploads++;
        g_show.uploaded = g_show.level;
        shown->changed = false;
      } else if (!g_show.failed) {
        g_show.failed = true;
        Logger::warn("VR: Pip-Boy: the other player's picture could not be put into the borrowed texture: his Pip-Boy shows the game's");
      }
    }

    if (g_show.level <= 0.0f)
      g_show.uploaded = -1.0f;

    // Each 5 s while a screen is heard
    if (t >= g_show.sayAt) {
      g_show.sayAt = t + 5.0;

      for (Stream& st : g_streams) {
        if (!st.packets && !st.bad)
          continue;

        bool drawn = false, screen = false;

        for (const Mark& mark : g_lastMarks) {
          if (mark.peer == st.peer) {
            drawn  = true;
            screen = mark.screen != 0;
          }
        }

        Logger::info(str::format("VR: Pip-Boy: the other player's screen in 5 s: ", st.packets, " packet(s), ", st.bytes, " bytes (", st.bytes / 5,
          " bytes/s), ", st.bands, " band(s), ", st.frames, " picture(s) rebuilt, ", st.bad, " bad; his Pip-Boy ", st.open ? "open" : "closed",
          "; his character drawn here ", drawn ? "yes" : "no", ", its screen node ", screen ? "found" : "not found",
          "; shown on it ", g_show.peer == st.peer ? str::format("at ", int(g_show.level * 100.0f), "% (", g_show.uploads, " upload(s), ",
          g_show.applied, " eye pass(es) set, ", g_show.noScreen, " without the screen)") : std::string("no"),
          g_show.failed ? " (FAILED, see above)" : ""));
        st.packets = st.bytes = st.bands = st.frames = st.bad = 0;
      }

      g_show.uploads = g_show.applied = g_show.noScreen = 0;
    }
  }


  void vrPipRemoteMark(uint64_t peer, uintptr_t actor, bool open, bool light) {
    if (!actor || !gameCallsOk() || !VrGameMemory::readable(actor + RefRenderState, sizeof(uintptr_t)))
      return;

    uintptr_t state = *reinterpret_cast<const uintptr_t*>(actor + RefRenderState);
    uintptr_t root  = state && VrGameMemory::readable(state + RenderStateRoot, sizeof(uintptr_t))
      ? *reinterpret_cast<const uintptr_t*>(state + RenderStateRoot) : 0;

    Mark mark;
    mark.peer  = peer;
    mark.actor = actor;
    mark.open  = open;
    mark.light = light;

    // How far from us (the nearest one's screen shown)
    uintptr_t player = *reinterpret_cast<const uintptr_t*>(VrGame::Player);

    if (player && VrGameMemory::readable(player + VrGame::RefLocation, 12) && VrGameMemory::readable(actor + VrGame::RefLocation, 12)) {
      const float* a = reinterpret_cast<const float*>(player + VrGame::RefLocation);
      const float* b = reinterpret_cast<const float*>(actor + VrGame::RefLocation);
      mark.apart = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
    }

    // His Pip-Boy's screen and glow, found again every frame (his model may be made again)
    if (root && VrGameMemory::readable(root + VrGame::ObjectFlags, 4)) {
      uintptr_t screen = 0, screenAlt = 0, glow = 0, glowAlt = 0;

      vrVisitGameObjects(root, SearchDepth, [&] (uintptr_t object, uint32_t) {
        const char* name = *reinterpret_cast<const char* const*>(object + VrGame::ObjectName);

        if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4))
          return;

        if (!screen && !std::strcmp(name, VrGame::PipBoyScreenNodeName))
          screen = object;
        else if (!screenAlt && !std::strcmp(name, VrGame::PipBoyScreenNodeAltName))
          screenAlt = object;
        else if (!glow && !std::strcmp(name, "PipboyLightEffect"))
          glow = object;
        else if (!glowAlt && !std::strcmp(name, "PipboyLightEffect:0"))
          glowAlt = object;
      });

      mark.screen = geometryOf(screen);

      if (!mark.screen)
        mark.screen = geometryOf(screenAlt);

      mark.glow = glow ? glow : glowAlt;
    }

    // Said when his Pip-Boy or what we found of it changes
    Said& was = said(peer);
    int stateNow = (open ? 1 : 0) | (light ? 2 : 0);
    int model = (mark.screen ? 1 : 0) | (mark.glow ? 2 : 0) | (root ? 4 : 0);

    if (stateNow != was.state || model != was.model) {
      was.state = stateNow;
      was.model = model;

      std::string screenSaid = "not found";

      if (mark.screen) {
        uint8_t* property = propertyOf(mark.screen, VrGame::ShadePropertyType);
        uint8_t* ours = ownScreenProperty();
        void* menuTexture = VrGameMemory::readable(VrGame::InterfaceFxTexture, sizeof(uintptr_t))
          ? niTextureOf(*reinterpret_cast<void* const*>(VrGame::InterfaceFxTexture)) : nullptr;
        bool noLighting = readable(property, ShaderType, 4) && field<uint32_t>(property, ShaderType) == ShaderTypeNoLighting;
        void* map = noLighting && readable(property, NoLightingBaseMap) ? field<void*>(property, NoLightingBaseMap) : nullptr;
        screenSaid = str::format("found (", noLighting ? "no-lighting shader" : "another shader: not changed", ", the same object as our own first-person screen's: ",
          property && property == ours ? "yes" : "no", ", its image now ", !map ? "none" : map == menuTexture ? "OUR menu's texture" :
          map == niTextureOf(g_show.texture) ? "his picture" : "the game's own", ")");
      }

      std::string glowSaid = "not found";

      if (mark.glow) {
        uintptr_t geometry = geometryOf(mark.glow);
        uint8_t* material = propertyOf(geometry, MaterialPropertyType);
        uint8_t* shader = propertyOf(geometry, VrGame::ShadePropertyType);
        glowSaid = str::format("found (", (*reinterpret_cast<const uint32_t*>(mark.glow + VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? "hidden" : "shown",
          " by the game, its alpha ", readable(material, MaterialAlpha, 4) ? str::format(field<float>(material, MaterialAlpha), " (material)")
          : readable(shader, ShaderAlpha, 4) ? str::format(field<float>(shader, ShaderAlpha), " (shader)") : std::string("unknown"), ")");
      }

      Logger::info(str::format("VR: Pip-Boy: the other player's Pip-Boy heard ", open ? "open" : "closed", ", his light ", light ? "on" : "off",
        "; his character ", root ? "drawn here" : "without 3D here", ", its screen ", screenSaid, ", its glow ", glowSaid,
        "; the glow ", open || light ? "lit" : "kept dark", " for him alone during the world's pass"));
    }

    g_marks.push_back(mark);
  }


  void vrPipRemoteSceneBegin() {
    if (g_inScene || g_marks.empty() || !gameCallsOk())
      return;

    g_inScene = true;

    // His glow: shown only by his own light or his open Pip-Boy (the node is his; its alpha is the model's: full while any
    // drawn player's is lit, nought otherwise)
    bool anyLit = false;

    for (const Mark& mark : g_marks)
      anyLit = anyLit || (mark.glow && (mark.open || mark.light));

    std::vector<uint8_t*> alphaDone;

    for (const Mark& mark : g_marks) {
      if (!mark.glow || !VrGameMemory::readable(mark.glow + VrGame::ObjectFlags, 4))
        continue;

      bool lit = mark.open || mark.light;
      uint8_t* node = reinterpret_cast<uint8_t*>(mark.glow);
      Saved flags = { Saved::Kind::Flags, node };
      flags.flags = field<uint32_t>(node, VrGame::ObjectFlags);
      g_saved.push_back(flags);
      field<uint32_t>(node, VrGame::ObjectFlags) = lit ? (flags.flags & ~VrGame::ObjectFlagAppCulled) : (flags.flags | VrGame::ObjectFlagAppCulled);

      uintptr_t geometry = geometryOf(mark.glow);
      uint8_t* material = propertyOf(geometry, MaterialPropertyType);
      uint8_t* shader   = material ? nullptr : propertyOf(geometry, VrGame::ShadePropertyType);
      uint8_t* property = material ? material : shader;

      if (!property || std::find(alphaDone.begin(), alphaDone.end(), property) != alphaDone.end())
        continue;

      uintptr_t offset = material ? MaterialAlpha : ShaderAlpha;

      if (!readable(property, offset, 4))
        continue;

      alphaDone.push_back(property);
      Saved alpha = { material ? Saved::Kind::MaterialAlpha : Saved::Kind::ShaderAlpha, property };
      alpha.alpha = field<float>(property, offset);
      g_saved.push_back(alpha);
      field<float>(property, offset) = anyLit ? 1.0f : 0.0f;

      if (material && readable(material, MaterialRevision, 4))
        field<uint32_t>(material, MaterialRevision)++;
    }

    // His screen: his picture while it comes (or fades)
    if (g_show.level > 0.0f && g_show.texture && g_show.uploaded >= 0.0f) {
      void* image = niTextureOf(g_show.texture);

      for (const Mark& mark : g_marks) {
        if (mark.peer != g_show.peer)
          continue;

        uint8_t* property = propertyOf(mark.screen, VrGame::ShadePropertyType);

        if (!image || !readable(property, NoLightingBaseMap) || !readable(property, ShaderType, 4)
         || field<uint32_t>(property, ShaderType) != ShaderTypeNoLighting) {
          g_show.noScreen++;
          continue;
        }

        Saved map = { Saved::Kind::BaseMap, property };
        void*& baseMap = field<void*>(property, NoLightingBaseMap);
        game<AssignFn>(VrGame::NiPointerAssign)(&map.map, baseMap);
        game<AssignFn>(VrGame::NiPointerAssign)(&baseMap, image);
        field<int32_t>(property, ShaderLastPassState) = 0;
        g_saved.push_back(map);
        g_show.applied++;
        break;
      }
    }
  }


  void vrPipRemoteSceneEnd() {
    if (!g_inScene)
      return;

    g_inScene = false;

    for (size_t i = g_saved.size(); i-- > 0;) {
      Saved& saved = g_saved[i];

      switch (saved.kind) {
        case Saved::Kind::Flags:
          field<uint32_t>(saved.at, VrGame::ObjectFlags) = saved.flags;
          break;
        case Saved::Kind::MaterialAlpha:
          field<float>(saved.at, MaterialAlpha) = saved.alpha;
          field<uint32_t>(saved.at, MaterialRevision)++;
          break;
        case Saved::Kind::ShaderAlpha:
          field<float>(saved.at, ShaderAlpha) = saved.alpha;
          break;
        case Saved::Kind::BaseMap:
          game<AssignFn>(VrGame::NiPointerAssign)(&field<void*>(saved.at, NoLightingBaseMap), saved.map);
          field<int32_t>(saved.at, ShaderLastPassState) = 0;
          game<AssignFn>(VrGame::NiPointerAssign)(&saved.map, nullptr);
          break;
      }
    }

    g_saved.clear();
  }

}
