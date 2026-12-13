#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "vr_wounds.h"
#include "vr_game_images.h"

#include "../../util/util_likely.h"
#include "../../util/util_error.h"
#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_nodes.h"
#include "vr_game_memory.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  struct WoundShaderBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  namespace {

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, WoundShaderBlob** code, WoundShaderBlob** errors);
    using Get3DFn = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);

    // The world to the eye's clip space (c0-c3, rows), the hollow's own coordinates passed on
    const char VertexSource[] = R"(
      float4 row[4] : register(c0);
      struct Out { float4 pos : POSITION; float3 local : TEXCOORD0; };
      Out main(float3 p : POSITION, float3 local : TEXCOORD0) {
        Out o;
        float4 w = float4(p, 1.0);
        o.pos = float4(dot(row[0], w), dot(row[1], w), dot(row[2], w), dot(row[3], w));
        o.local = local;
        return o;
      }
    )";

    // Flesh, wet at the mouth and dark at the bottom, mottled; c0: the light it is seen in
    const char FleshSource[] = R"(
      float4 light : register(c0);
      float noise(float2 p) { return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453); }
      float4 main(float3 l : TEXCOORD0) : COLOR {
        float depth = saturate(l.z);
        float edge  = saturate(length(l.xy));
        float n = noise(floor(l.xy * 9.0)) * 0.6 + noise(l.xy * 31.0) * 0.4;
        float3 meat = lerp(float3(0.42, 0.05, 0.04), float3(0.62, 0.16, 0.12), n);
        float3 dark = float3(0.05, 0.0, 0.0);
        float3 c = lerp(meat, dark, depth * depth);
        c += float3(0.25, 0.04, 0.03) * pow(edge, 6.0) * (1.0 - depth);
        return float4(c * light.x, 1.0);
      }
    )";

    // 03/11: a bruise, multiplying the skin seen through its mouth (c1.x how dark): purple in the middle, red at its
    // rim, mottled, fading out to its edge
    const char BruiseSource[] = R"(
      float4 dark : register(c1);
      float noise(float2 p) { return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453); }
      float4 main(float3 l : TEXCOORD0) : COLOR {
        float r = saturate(length(l.xy));
        float n = noise(floor(l.xy * 7.0)) * 0.5 + noise(l.xy * 23.0) * 0.5;
        float a = dark.x * (1.0 - smoothstep(0.25, 1.0, r)) * (0.75 + 0.25 * n);
        float3 tint = lerp(float3(0.42, 0.20, 0.36), float3(0.70, 0.30, 0.30), smoothstep(0.2, 0.9, r));
        return float4(lerp(float3(1.0, 1.0, 1.0), tint, saturate(a)), 1.0);
      }
    )";

    // The mouth only marks the stencil
    const char MouthSource[] = R"(
      float4 main(float3 l : TEXCOORD0) : COLOR { return float4(0.0, 1.0, 0.0, 1.0); }
    )";

    // 01/11: the markers' colour (c0), a ring or a dot (local.z 1) on a square facing the eye
    const char MarkerSource[] = R"(
      float4 colour : register(c0);
      float4 main(float3 l : TEXCOORD0) : COLOR {
        float r = length(l.xy);
        float ring = saturate(1.0 - abs(r - 0.8) * 7.0);
        float dot_ = l.z * saturate((1.0 - r) * 6.0);
        float a = max(ring, dot_);
        clip(a - 0.05);
        return float4(colour.rgb, a * colour.a);
      }
    )";

    struct Vertex {
      float pos[3];
      float local[3];
    };

    std::vector<std::pair<VrVector3, uint32_t>> g_markers;
    std::vector<VrLimbGlow> g_glows;

    // 01/11: a limb's glow as V.A.T.S.'s: local.x across in radii, local.y along in radii (0 to local.z the
    // segment, round ends), filled faintly, its edge bright, scan lines, pulsing (c1.x: the time)
    // 02/11 (user: the glow looked like boxes, "as V.A.T.S.'s"): a shell around the limb's piece, its normal in
    // local, the view's way in c2: bright at its outline, faint across it, V.A.T.S.'s scan lines, pulsing (c1.x the time)
    const char GlowSource[] = R"(
      float4 colour : register(c0);
      float4 pulse : register(c1);
      float4 view : register(c2);
      float4 mode : register(c3);
      float4 main(float3 l : TEXCOORD0, float2 vpos : VPOS) : COLOR {
        if (l.z > 2.0)
          clip(1.0 - dot(l.xy, l.xy));
        float scan = 0.45 + 0.55 * step(0.5, frac(vpos.y * 0.2));
        float beat = 0.8 + 0.2 * sin(pulse.x * 7.0);
        float a = mode.x > 0.5 ? 0.95 : 0.42 * scan;
        return float4(colour.rgb, a * lerp(1.0, beat, colour.a));
      }
    )";

    struct Wound {
      uintptr_t root   = 0;
      uintptr_t bone   = 0;
      VrVector3 point  = { };   // in the bone's axes (its scale left out)
      VrVector3 into   = { };
      VrVector3 along  = { };
      float     radius  = 0.0f;  // game units
      float     stretch = 1.0f;
      float     bruise  = 0.0f;  // 03/11: a bruise this dark (0: a wound)
      uint32_t  hits    = 0;     // 03/11: the holes this place has taken
    };

    // 31/10 (user: the bullet holes too): 128
    constexpr uint32_t MaxWounds  = 128;
    constexpr uint32_t Segments   = 20;
    constexpr uint32_t Rings      = 5;
    // The mouth this far out of the skin (m), the hollow this many times its half width deep
    constexpr float    MouthLift  = 0.03f;  // 28/10: 1.5 cm, the skin out of the capsule hid it
    constexpr float    Depth      = 1.6f;
    constexpr DWORD    StencilBit = 0x80;

    bool g_enabled = true;
    // 03/11 (user, prints: shot many times, flat red ovals over the clothes): the holes and cuts no longer drawn
    // (their flesh a fixed colour, not lit); kept to count the shots in one place, the bruises still drawn
    bool g_drawHoles = false;
    bool g_debug   = false;
    bool g_failed  = false;
    uint32_t g_logs = 0;

    std::vector<Wound> g_wounds;
    uint32_t g_next = 0;

    IDirect3DDevice9*                g_device = nullptr;
    IDirect3DDevice9*                g_madeFor = nullptr;
    Com<IDirect3DVertexShader9>      g_vertex;
    Com<IDirect3DPixelShader9>       g_flesh;
    Com<IDirect3DPixelShader9>       g_mouth;
    Com<IDirect3DPixelShader9>       g_marker;
    Com<IDirect3DPixelShader9>       g_glow;
    Com<IDirect3DPixelShader9>       g_bruise;
    Com<IDirect3DVertexDeclaration9> g_declaration;
    Com<IDirect3DStateBlock9>        g_state;

    template<typename T>
    T read(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    // 22/11 (MODWVR 1.1.7's gore on our own body): the player's wounds on his third-person model (the body drawn under the
    // headset), whatever his Get3D gives in the first person
    uintptr_t rootOf(uintptr_t actor) {
      uintptr_t player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;

      if (actor && actor == player && VrGameMemory::readable(actor + 0x64, 4)) {
        uintptr_t state = read<uintptr_t>(actor, 0x64);
        uintptr_t root  = state && VrGameMemory::readable(state + 0x14, 4) ? read<uintptr_t>(state, 0x14) : 0;

        if (root)
          return root;
      }

      return reinterpret_cast<Get3DFn>(read<uintptr_t>(read<uintptr_t>(actor, 0), VrGame::RefGet3DSlot))(actor, nullptr);
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) {
      float length = vrLength(v);
      return length > 1e-5f ? v * (1.0f / length) : fallback;
    }

    // The model's NiRefObject count: held while a wound is on it; let go, it is never deleted from here (at worst
    // a model the game was done with stays in memory)
    void hold(uintptr_t object) {
      InterlockedIncrement(reinterpret_cast<volatile LONG*>(object + 4));
    }

    void letGo(uintptr_t object) {
      InterlockedDecrement(reinterpret_cast<volatile LONG*>(object + 4));
    }

    void drop(Wound& wound) {
      if (wound.root) {
        uintptr_t root = wound.root;
        wound = Wound();

        // The model given back once no other wound holds it
        bool held = false;

        for (const Wound& other : g_wounds)
          held |= other.root == root;

        if (!held)
          letGo(root);
      }
    }

    bool compile(const char* source, const char* target, Com<WoundShaderBlob>& code) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      }();

      if (!compileFn)
        return false;

      WoundShaderBlob* blob = nullptr;
      WoundShaderBlob* errors = nullptr;
      HRESULT hr = compileFn(source, std::strlen(source), "vr_wounds", nullptr, nullptr, "main", target,
        1u << 15, 0, &blob, &errors);

      if (errors) {
        if (FAILED(hr))
          Logger::warn(str::format("VR: Wounds: ", target, " shader: ", static_cast<const char*>(errors->GetBufferPointer())));

        errors->Release();
      }

      if (FAILED(hr) || !blob)
        return false;

      code = blob;
      blob->Release();
      return true;
    }

    bool prepare() {
      if (g_failed || !g_device)
        return false;

      if (g_madeFor == g_device && g_flesh != nullptr)
        return true;

      g_madeFor = g_device;
      Com<WoundShaderBlob> vs, flesh, mouth;

      Com<WoundShaderBlob> marker;
      Com<WoundShaderBlob> glow;
      Com<WoundShaderBlob> bruise;

      if (!compile(VertexSource, "vs_3_0", vs) || !compile(FleshSource, "ps_3_0", flesh) || !compile(MouthSource, "ps_3_0", mouth)
       || !compile(MarkerSource, "ps_3_0", marker) || !compile(GlowSource, "ps_3_0", glow)
       || !compile(BruiseSource, "ps_3_0", bruise)) {
        g_failed = true;
        Logger::warn("VR: Wounds: the shaders could not be compiled, no wounds are drawn");
        return false;
      }

      const D3DVERTEXELEMENT9 elements[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END()
      };

      if (FAILED(g_device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_vertex))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(flesh->GetBufferPointer()), &g_flesh))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(mouth->GetBufferPointer()), &g_mouth))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(marker->GetBufferPointer()), &g_marker))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(glow->GetBufferPointer()), &g_glow))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(bruise->GetBufferPointer()), &g_bruise))
       || FAILED(g_device->CreateVertexDeclaration(elements, &g_declaration))
       || FAILED(g_device->CreateStateBlock(D3DSBT_ALL, &g_state))) {
        g_failed = true;
        Logger::warn("VR: Wounds: the device objects could not be made, no wounds are drawn");
        return false;
      }

      Logger::info("VR: Wounds: drawn as openings into the bodies (a stencil portal after the world)");
      return true;
    }

    // The mouth (a fan) and the hollow (rings down to the bottom), in the world
    void build(const VrVector3& at, const VrVector3& out, const VrVector3& along, float radius, float stretch,
        std::vector<Vertex>& mouth, std::vector<Vertex>& hollow) {
      VrVector3 side = cross(out, along);
      const float u = VrGameUnitsPerMetre;
      VrVector3 lifted = at + out * (MouthLift * u);
      auto place = [&] (const VrVector3& base, float x, float y, float down) {
        return base + along * (x * radius * stretch) + side * (y * radius) - out * down;
      };
      auto put = [] (std::vector<Vertex>& list, const VrVector3& p, float x, float y, float z) {
        list.push_back({ { p.x, p.y, p.z }, { x, y, z } });
      };

      // The mouth a little wider than the hollow, so its rim is never seen past it
      for (uint32_t s = 0; s < Segments; s++) {
        float a0 = 6.2831853f * float(s) / float(Segments);
        float a1 = 6.2831853f * float(s + 1) / float(Segments);
        put(mouth, lifted, 0.0f, 0.0f, 0.0f);
        put(mouth, place(lifted, 1.08f * std::cos(a0), 1.08f * std::sin(a0), 0.0f), 0.0f, 0.0f, 0.0f);
        put(mouth, place(lifted, 1.08f * std::cos(a1), 1.08f * std::sin(a1), 0.0f), 0.0f, 0.0f, 0.0f);
      }

      // The hollow: from its rim at the skin down to its bottom, deepest in the middle
      for (uint32_t r = 0; r < Rings; r++) {
        float k0 = 1.0f - float(r) / float(Rings);
        float k1 = 1.0f - float(r + 1) / float(Rings);
        float d0 = (1.0f - k0 * k0) * Depth * radius;
        float d1 = (1.0f - k1 * k1) * Depth * radius;

        for (uint32_t s = 0; s < Segments; s++) {
          float a0 = 6.2831853f * float(s) / float(Segments);
          float a1 = 6.2831853f * float(s + 1) / float(Segments);
          float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
          VrVector3 p00 = place(at, k0 * c0, k0 * s0, d0), p01 = place(at, k0 * c1, k0 * s1, d0);
          VrVector3 p10 = place(at, k1 * c0, k1 * s0, d1), p11 = place(at, k1 * c1, k1 * s1, d1);
          float z0 = d0 / (Depth * radius), z1 = d1 / (Depth * radius);
          put(hollow, p00, k0 * c0, k0 * s0, z0); put(hollow, p01, k0 * c1, k0 * s1, z0); put(hollow, p10, k1 * c0, k1 * s0, z1);
          put(hollow, p10, k1 * c0, k1 * s0, z1); put(hollow, p01, k0 * c1, k0 * s1, z0); put(hollow, p11, k1 * c1, k1 * s1, z1);
        }
      }
    }

  }


  // 05/12 (user: "quando tava fazendo um mod de hematomas nos npcs quero que remova, ficou bem zoado"): the bruises drawn on
  // the people hit are off unless d3d9.vrNpcBruises asks for them
  static bool g_bruisesOn = false;

  void vrWoundsBruises(bool on) {
    g_bruisesOn = on;
    Logger::info(on ? "VR: Wounds: bruises on the people hit drawn (d3d9.vrNpcBruises True)"
                    : "VR: Wounds: bruises on the people hit NOT drawn (d3d9.vrNpcBruises False: removed at the user's word)");
  }


  void vrWoundsConfigure(bool enabled) {
    // 03/11: always kept (shots counted); the holes drawn only with d3d9.vrWounds; 05/12: the bruises by d3d9.vrNpcBruises
    g_enabled   = true;
    g_drawHoles = enabled;
    Logger::info(enabled ? "VR: Wounds: holes and cuts drawn (d3d9.vrWounds)"
                         : "VR: Wounds: holes and cuts not drawn (the game's own marks), shots counted (d3d9.vrWounds)");
  }


  void vrWoundsDebug(bool debug) {
    g_debug = debug;
  }


  uint32_t vrWoundsLive() {
    uint32_t live = 0;

    for (const Wound& w : g_wounds)
      live += w.root ? 1 : 0;

    return live;
  }


  void vrWoundsSetDevice(IDirect3DDevice9* device) {
    g_device = device;
  }


  uint32_t vrWoundAdd(uintptr_t actor, uintptr_t bone, const VrVector3& point, const VrVector3& into,
      const VrVector3& along, float radius, float stretch) {
    if (!g_enabled || !actor || !bone)
      return 0;

    uintptr_t root = rootOf(actor);

    if (!root)
      return 0;

    // 03/11 (user: shooting one place again tears the flesh away piece by piece): a hole where one is: that one
    // wider (a third each time, at most 7 cm across... 14 wide) and so deeper, moved a little towards the new one
    if (stretch <= 1.0f) {
      VrGameRotation br = read<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
      VrVector3 bt = read<VrVector3>(bone, VrGame::ObjectWorldTranslation);
      VrVector3 local = vrTranspose(br) * (point - bt);

      for (Wound& w : g_wounds) {
        if (w.root != root || w.bone != bone || w.bruise > 0.0f || w.stretch > 1.0f)
          continue;

        if (vrLength(w.point - local) > std::max(w.radius * 1.6f, 0.03f * VrGameUnitsPerMetre))
          continue;

        w.hits++;
        w.radius = std::min(w.radius * 1.35f, 0.07f * VrGameUnitsPerMetre);
        w.point  = w.point + (local - w.point) * 0.35f;

        if (g_logs++ < 60)
          Logger::info(str::format("VR: Wounds: the same place hit again (", w.hits, " times): ",
            w.radius / VrGameUnitsPerMetre * 200.0f, " cm wide now"));

        return w.hits;
      }
    }

    if (g_wounds.size() < MaxWounds)
      g_wounds.resize(g_wounds.size() + 1);
    else
      drop(g_wounds[g_next++ % MaxWounds]);

    Wound* slot = nullptr;

    for (Wound& w : g_wounds) {
      if (!w.root) {
        slot = &w;
        break;
      }
    }

    if (!slot)
      return 0;

    VrGameRotation r = read<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
    VrVector3 t = read<VrVector3>(bone, VrGame::ObjectWorldTranslation);
    VrVector3 in = unit(into, { 0.0f, 0.0f, -1.0f });
    VrVector3 cut = unit(along - in * vrDot(along, in), unit(cross(in, { 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f }));

    bool held = false;

    for (const Wound& other : g_wounds)
      held |= other.root == root;

    if (!held)
      hold(root);

    slot->root    = root;
    slot->bone    = bone;
    slot->point   = vrTranspose(r) * (point - t);
    slot->into    = vrTranspose(r) * in;
    slot->along   = vrTranspose(r) * cut;
    slot->radius  = std::clamp(radius, 0.004f, 0.08f) * VrGameUnitsPerMetre;
    slot->stretch = std::clamp(stretch, 1.0f, 5.0f);
    slot->bruise  = 0.0f;
    slot->hits    = 1;

    if (g_logs++ < 30)
      Logger::info(str::format("VR: Wounds: a wound ", radius * 200.0f, " cm wide (", stretch, "x long) in a bone of an actor"));

    return 1;
  }


  void vrBruiseAdd(uintptr_t actor, uintptr_t bone, const VrVector3& point, const VrVector3& into, float radius,
      float strength) {
    if (!g_bruisesOn || !g_enabled || !actor || !bone || !(strength > 0.0f))
      return;

    uintptr_t root = rootOf(actor);

    if (!root)
      return;

    VrGameRotation r = read<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
    VrVector3 t = read<VrVector3>(bone, VrGame::ObjectWorldTranslation);
    VrVector3 local = vrTranspose(r) * (point - t);

    // One already there: darker, a little wider, moved towards this blow
    for (Wound& w : g_wounds) {
      if (w.root == root && w.bone == bone && w.bruise > 0.0f && vrLength(w.point - local) < w.radius * 1.2f) {
        w.bruise = std::min(w.bruise + strength * 0.6f, 1.0f);
        w.radius = std::min(w.radius * 1.12f, 0.07f * VrGameUnitsPerMetre);
        w.point  = w.point + (local - w.point) * 0.3f;

        static uint32_t darkerLogs = 0;

        if (darkerLogs++ < 30)
          Logger::info(str::format("VR: Wounds: a bruise darker (", w.bruise, "), ", w.radius / VrGameUnitsPerMetre * 200.0f, " cm wide"));
        return;
      }
    }

    // A bruise's own slot (stretch just past 1: never merged into a hole), set to 1 after
    vrWoundAdd(actor, bone, point, into, into, radius, 1.001f);

    // The slot it took: the newest of that root and bone at that point
    for (Wound& w : g_wounds) {
      if (w.root == root && w.bone == bone && w.bruise == 0.0f && vrLength(w.point - local) < 1e-3f * VrGameUnitsPerMetre) {
        w.bruise = std::clamp(strength, 0.05f, 1.0f);
        w.stretch = 1.0f;

        static uint32_t bruiseLogs = 0;

        if (bruiseLogs++ < 30)
          Logger::info(str::format("VR: Wounds: a bruise (", w.bruise, "), ", radius * 200.0f, " cm wide"));
        return;
      }
    }
  }


  void vrWoundsSetMarkers(const VrVector3* points, const uint32_t* kinds, uint32_t count) {
    g_markers.clear();

    for (uint32_t i = 0; i < count; i++)
      g_markers.push_back({ points[i], kinds[i] });
  }


  void vrWoundsSetLimbGlows(const VrLimbGlow* glows, uint32_t count) {
    g_glows.assign(glows, glows + count);
  }


  void vrWoundsDraw(const float rotation[9], const float translation[3], const float frustum[6]) {
    // 01/11: the markers drawn with the wounds off too (d3d9.vrWounds)
    // 02/11 (user: the first shot hitched): the shaders made before anything is to be drawn, not at the first hit
    if (!prepare() || ((!g_enabled || g_wounds.empty()) && g_markers.empty() && g_glows.empty()))
      return;

    // The eye's view and projection, as NiDX9Renderer::SetCameraData makes them: x right, y up, z forward
    VrVector3 forward = { rotation[0], rotation[3], rotation[6] };
    VrVector3 up      = { rotation[1], rotation[4], rotation[7] };
    VrVector3 right   = { rotation[2], rotation[5], rotation[8] };
    VrVector3 eye     = { translation[0], translation[1], translation[2] };
    float l = frustum[0], r = frustum[1], t = frustum[2], b = frustum[3], n = frustum[4], f = frustum[5];

    if (!(r - l > 1e-5f) || !(t - b > 1e-5f) || !(f - n > 1e-3f))
      return;

    float view[3][4] = {
      { right.x,   right.y,   right.z,   -vrDot(right, eye) },
      { up.x,      up.y,      up.z,      -vrDot(up, eye) },
      { forward.x, forward.y, forward.z, -vrDot(forward, eye) },
    };

    float clip[4][4] = { };

    for (uint32_t k = 0; k < 4; k++) {
      // x: (2 vx - (r + l) vz) / (r - l); y: (2 vy - (t + b) vz) / (t - b); z: f/(f-n) vz - n f/(f-n); w: vz
      float vx = view[0][k], vy = view[1][k], vz = view[2][k];
      clip[0][k] = (2.0f * vx - (r + l) * vz) / (r - l);
      clip[1][k] = (2.0f * vy - (t + b) * vz) / (t - b);
      clip[2][k] = (f / (f - n)) * vz - (k == 3 ? n * f / (f - n) : 0.0f);
      clip[3][k] = vz;
    }

    // Wounds whose model is gone from the world are dropped; the others placed on their bones now
    std::vector<Vertex> mouth, hollow;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;  // per wound: its mouth's and its hollow's first vertex
    std::vector<float> bruises;                         // 03/11: per wound, how dark a bruise (0 a wound)

    for (Wound& w : g_wounds) {
      if (!g_enabled)
        break;

      if (!w.root)
        continue;

      if (!read<uintptr_t>(w.root, VrGame::ObjectParent)) {
        drop(w);
        continue;
      }

      if (w.bruise <= 0.0f && !g_drawHoles)
        continue;

      VrGameRotation br = read<VrGameRotation>(w.bone, VrGame::ObjectWorldRotation);
      VrVector3 bt = read<VrVector3>(w.bone, VrGame::ObjectWorldTranslation);
      VrVector3 at = bt + br * w.point;

      // Out of sight behind the eye, or too far to see (25 m)
      VrVector3 toWound = at - eye;

      if (vrDot(toWound, forward) < 0.0f || vrLength(toWound) > 25.0f * VrGameUnitsPerMetre)
        continue;

      ranges.push_back({ uint32_t(mouth.size()), uint32_t(hollow.size()) });
      bruises.push_back(w.bruise);
      build(at, unit(br * w.into, { 0.0f, 0.0f, 1.0f }) * -1.0f, unit(br * w.along, { 1.0f, 0.0f, 0.0f }),
        w.radius, w.stretch, mouth, hollow);
    }

    // 01/11: the markers, squares facing the eye, a little bigger far away
    std::vector<Vertex> marks[2];

    for (const auto& m : g_markers) {
      VrVector3 to = m.first - eye;
      float along = vrDot(to, forward);

      if (along < 0.2f * VrGameUnitsPerMetre)
        continue;

      float size = (0.05f + 0.012f * along / VrGameUnitsPerMetre) * VrGameUnitsPerMetre * (m.second ? 0.7f : 1.0f);
      VrVector3 rx = right * size, ry = up * size;
      VrVector3 c = m.first - forward * (0.02f * VrGameUnitsPerMetre);
      float z = m.second ? 1.0f : 0.0f;
      const float corners[6][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 } };

      for (const auto& k : corners) {
        VrVector3 p = c + rx * k[0] + ry * k[1];
        marks[m.second ? 1 : 0].push_back({ { p.x, p.y, p.z }, { k[0], k[1], z } });
      }
    }

    // 01/11: the limbs' glows; 02/11 each piece a capsule around it (a tube, round ends), its normals for the shader
    // 02/11 (user: drawn as V.A.T.S.'s, prints of it): the limb's silhouette, the pieces' union filled once and
    // outlined once (the stencil keeps each pixel to one layer: no seams, no rings), the outline a band outside it
    std::vector<Vertex> glows[2], outlines[2];
    constexpr uint32_t Around = 16, Cap = 4;

    for (const VrLimbGlow& g : g_glows) {
      VrVector3 mid = (g.a + g.b) * 0.5f;

      // 02/11: a point of a limb's skin (radius negative): a disc facing the eye, and a bigger one for the outline
      if (g.radius < 0.0f) {
        if (vrDot(g.a - eye, forward) < 0.2f * VrGameUnitsPerMetre)
          continue;

        float distance = vrLength(g.a - eye) / VrGameUnitsPerMetre;
        float band = (0.004f + 0.0015f * distance) * VrGameUnitsPerMetre;

        for (uint32_t layer = 0; layer < 2; layer++) {
          float r = -g.radius + (layer ? band : 0.0f);
          auto& out = layer ? outlines[g.kind ? 1 : 0] : glows[g.kind ? 1 : 0];
          const float cx[6] = { -1, 1, 1, -1, 1, -1 }, cy[6] = { -1, -1, 1, -1, 1, 1 };

          for (uint32_t q = 0; q < 6; q++) {
            VrVector3 p = g.a + right * (cx[q] * r) + up * (cy[q] * r);
            out.push_back({ { p.x, p.y, p.z }, { cx[q], cy[q], 5.0f } });
          }
        }

        continue;
      }

      if (vrDot(mid - eye, forward) < 0.2f * VrGameUnitsPerMetre || !(g.radius > 0.0f))
        continue;

      VrVector3 along = g.b - g.a;
      float length = vrLength(along);
      VrVector3 dir = length > 1e-3f ? along * (1.0f / length) : up;
      VrVector3 u = unit(cross(dir, std::fabs(dir.z) < 0.9f ? VrVector3 { 0.0f, 0.0f, 1.0f } : VrVector3 { 1.0f, 0.0f, 0.0f }), right);
      VrVector3 v = cross(dir, u);
      float distance = vrLength(mid - eye) / VrGameUnitsPerMetre;
      float band = (0.006f + 0.0025f * distance) * VrGameUnitsPerMetre;

      for (uint32_t layer = 0; layer < 2; layer++) {
      float r = g.radius + (layer ? band : 0.0f);

      // Rings from the first end's tip to the second's: the cap's latitudes, the tube's two, the other cap's
      std::vector<std::pair<VrVector3, VrVector3>> ringCentreAndScale;   // (centre, (cos, sin, 0) of the latitude)
      std::vector<float> ringAlong, ringSize;

      for (uint32_t k = 0; k <= Cap; k++) {
        float lat = -1.5707963f + 1.5707963f * float(k) / float(Cap);
        ringAlong.push_back(std::sin(lat) * r);
        ringSize.push_back(std::cos(lat));
      }

      for (uint32_t k = 0; k <= Cap; k++) {
        float lat = 1.5707963f * float(k) / float(Cap);
        ringAlong.push_back(length + std::sin(lat) * r);
        ringSize.push_back(std::cos(lat));
      }

      auto point = [&] (uint32_t ring, uint32_t k, VrVector3& normal) {
        float t = 6.2831853f * float(k) / float(Around);
        VrVector3 radial = u * std::cos(t) + v * std::sin(t);
        float along2 = ringAlong[ring];
        float size = ringSize[ring];
        // The normal: across at the tube, towards the tip at the caps
        float axial = ring <= Cap ? -std::sqrt(std::max(1.0f - size * size, 0.0f)) : std::sqrt(std::max(1.0f - size * size, 0.0f));
        normal = radial * size + dir * axial;
        return g.a + dir * along2 + radial * (r * size);
      };

      auto& out = layer ? outlines[g.kind ? 1 : 0] : glows[g.kind ? 1 : 0];

      for (uint32_t ring = 0; ring + 1 < ringAlong.size(); ring++) {
        for (uint32_t k = 0; k < Around; k++) {
          VrVector3 n00, n01, n10, n11;
          VrVector3 p00 = point(ring, k, n00), p01 = point(ring, (k + 1) % Around, n01);
          VrVector3 p10 = point(ring + 1, k, n10), p11 = point(ring + 1, (k + 1) % Around, n11);
          const VrVector3 ps[6] = { p00, p01, p11, p00, p11, p10 };
          const VrVector3 ns[6] = { n00, n01, n11, n00, n11, n10 };

          for (uint32_t q = 0; q < 6; q++)
            out.push_back({ { ps[q].x, ps[q].y, ps[q].z }, { ns[q].x, ns[q].y, ns[q].z } });
        }
      }
      }
    }

    if (ranges.empty() && marks[0].empty() && marks[1].empty() && glows[0].empty() && glows[1].empty())
      return;

    IDirect3DDevice9* device = g_device;
    g_state->Capture();

    if (!marks[0].empty() || !marks[1].empty()) {
      device->SetVertexShader(g_vertex.ptr());
      device->SetVertexDeclaration(g_declaration.ptr());
      device->SetVertexShaderConstantF(0, &clip[0][0], 4);
      device->SetPixelShader(g_marker.ptr());
      device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
      device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      device->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
      device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
      device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      device->SetRenderState(D3DRS_FOGENABLE, FALSE);
      device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
      device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
      device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
      device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
      // The aimed one orange (V.A.T.S.'s colour), the marked ones red
      const float colours[2][4] = { { 1.0f, 0.62f, 0.12f, 0.95f }, { 1.0f, 0.15f, 0.08f, 0.95f } };

      for (uint32_t k = 0; k < 2; k++) {
        if (marks[k].empty())
          continue;

        device->SetPixelShaderConstantF(0, colours[k], 1);
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, uint32_t(marks[k].size() / 3), marks[k].data(), sizeof(Vertex));
      }

      device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    }

    if (!glows[0].empty() || !glows[1].empty()) {
      device->SetVertexShader(g_vertex.ptr());
      device->SetVertexDeclaration(g_declaration.ptr());
      device->SetVertexShaderConstantF(0, &clip[0][0], 4);
      device->SetPixelShader(g_glow.ptr());
      device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
      device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      device->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
      device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      device->SetRenderState(D3DRS_STENCILENABLE, TRUE);
      device->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, FALSE);
      device->SetRenderState(D3DRS_STENCILMASK, StencilBit);
      device->SetRenderState(D3DRS_STENCILWRITEMASK, StencilBit);
      device->SetRenderState(D3DRS_STENCILREF, StencilBit);
      device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
      device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
      device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      device->SetRenderState(D3DRS_FOGENABLE, FALSE);
      device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
      device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
      device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
      const float time[4] = { float(GetTickCount64() % 100000) / 1000.0f, 0.0f, 0.0f, 0.0f };
      device->SetPixelShaderConstantF(1, time, 1);
      const float view[4] = { forward.x, forward.y, forward.z, 0.0f };
      device->SetPixelShaderConstantF(2, view, 1);
      // 02/11: in the HUD's colour as V.A.T.S. highlights a limb: the limb aimed at pulsing, the marked ones steady
      // 02/11 (user: the aimed limb blue as V.A.T.S.'s, the marked ones orange)
      const float colours[2][4] = { { 0.45f, 0.85f, 1.0f, 1.0f }, { 1.0f, 0.55f, 0.12f, 0.0f } };

      for (uint32_t k = 0; k < 2; k++) {
        if (glows[k].empty())
          continue;

        device->SetPixelShaderConstantF(0, colours[k], 1);
        const DWORD rgb = D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE;

        // 02/11 (user: it blinks now and then): the stencil's bit cleared first where the outline goes (the game may
        // have left it set there: the fill then failed in those pixels)
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
        device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
        device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_ZERO);
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, uint32_t(outlines[k].size() / 3), outlines[k].data(), sizeof(Vertex));

        // The fill, each pixel once
        const float fill[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        device->SetPixelShaderConstantF(3, fill, 1);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, rgb);
        device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_NOTEQUAL);
        device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, uint32_t(glows[k].size() / 3), glows[k].data(), sizeof(Vertex));

        // The outline: the fatter shell where the fill is not, each pixel once
        const float edge[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        device->SetPixelShaderConstantF(3, edge, 1);
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, uint32_t(outlines[k].size() / 3), outlines[k].data(), sizeof(Vertex));

        // The stencil's bit put back as it was (clear) where both were
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
        device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
        device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_ZERO);
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, uint32_t(outlines[k].size() / 3), outlines[k].data(), sizeof(Vertex));
      }

      device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
      device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
      device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    }

    device->SetVertexShader(g_vertex.ptr());
    device->SetVertexDeclaration(g_declaration.ptr());
    device->SetVertexShaderConstantF(0, &clip[0][0], 4);
    const float light[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    device->SetPixelShaderConstantF(0, light, 1);

    device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, TRUE);
    device->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, FALSE);
    device->SetRenderState(D3DRS_STENCILMASK, StencilBit);
    device->SetRenderState(D3DRS_STENCILWRITEMASK, StencilBit);
    device->SetRenderState(D3DRS_STENCILREF, StencilBit);
    device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
    device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
    device->SetRenderState(D3DRS_DEPTHBIAS, 0);
    device->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);

    const uint32_t mouthCount  = Segments * 3;
    const uint32_t hollowCount = Segments * Rings * 6;

    for (size_t i = 0; i < ranges.size(); i++) {
      const auto& range = ranges[i];
      // 28/10: debugging, the mouth green over everything
      if (g_debug) {
        device->SetPixelShader(g_mouth.ptr());
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
        device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
        device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, mouthCount / 3, &mouth[range.first], sizeof(Vertex));
        continue;
      }

      // The mouth, where nothing is in front of it, marks the bit
      device->SetPixelShader(g_mouth.ptr());
      device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
      device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
      device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
      device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
      device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, mouthCount / 3, &mouth[range.first], sizeof(Vertex));

      // The hollow, inside the mouth and behind the skin; 03/11: a bruise's multiplies the skin there instead
      bool bruise = bruises[i] > 0.0f;

      if (bruise) {
        const float dark[4] = { bruises[i], 0.0f, 0.0f, 0.0f };
        device->SetPixelShader(g_bruise.ptr());
        device->SetPixelShaderConstantF(1, dark, 1);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
        device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
      } else {
        device->SetPixelShader(g_flesh.ptr());
      }

      device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
      device->SetRenderState(D3DRS_ZFUNC, D3DCMP_GREATER);
      device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
      // 03/11: a bruise's each pixel once (the hollow's rings overlap as seen): the bit cleared as it is drawn
      device->SetRenderState(D3DRS_STENCILPASS, bruise ? D3DSTENCILOP_ZERO : D3DSTENCILOP_KEEP);
      device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, hollowCount / 3, &hollow[range.second], sizeof(Vertex));

      if (bruise)
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

      // The bit cleared again under the whole mouth
      device->SetPixelShader(g_mouth.ptr());
      device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
      device->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
      device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
      device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_ZERO);
      device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, mouthCount / 3, &mouth[range.first], sizeof(Vertex));
    }

    g_state->Apply();
  }

}
