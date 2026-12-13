#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "vr_thermal_heat.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_module_path.h"
#include "vr_scope.h"

namespace dxvk {

  // 05/12: the loaded plugins' indices (vr_stereo_renderer.cpp) and our own cars' 3D roots (vr_own_car.cpp; confirmed in the last 0.25 s)
  int32_t vrLoadedPluginIndex(const char* file);
  uint32_t vrOwnCarPickHide(uintptr_t* roots, uint32_t most);

  // d3dcompiler_47's blob (as vr_fsr.cpp's, outside the anonymous namespace for GCC)
  struct ThermalHeatBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  namespace {

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ThermalHeatBlob** code, ThermalHeatBlob** errors);
    using Get3DFn = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    // TESObjectCELL::CellRefLockEnter / Leave (thiscall: the cell in ecx), as New Vegas Drivables' ScanCellHeat takes them
    using CellLockFn = void (__fastcall*)(uintptr_t cell, void* unused);

    // The vertices come in clip space (made on the CPU from the eye's camera, as vr_body_map.cpp's rows); x = along the capsule in
    // radius units, y = across (-1..1), z = its heat, w = its core's half length in radius units
    const char VsSource[] = R"(
      struct In  { float4 pos : POSITION; float4 t : TEXCOORD0; };
      struct Out { float4 pos : POSITION; float4 t : TEXCOORD0; };
      Out main(In i) { Out o; o.pos = i.pos; o.t = i.t; return o; }
    )";

    const char PsSource[] = R"(
      float4 main(float4 t : TEXCOORD0) : COLOR {
        float du = max(abs(t.x) - t.w, 0.0);
        float a = saturate(1.0 - (du * du + t.y * t.y));
        a = a * t.z;
        return float4(a, a, a, 1.0);
      }
    )";

    // 05/12 (user: the mod's green marking as an option for sniper scopes): the scope's glass with its marking, in place of vr_scope.cpp's tint
    // (ps_2_0: the glass is drawn with the fixed-function vertices). s0 the scope's picture, s1 its mask (vrThermalScopePass, the same square);
    // c0.x the mode (1 green marks, 2 thermal white hot), c0.y the marks' pulse (0..1), c0.z the picture's fade, c0.w 1 with a mask; c1.xy the
    // glow's step on the mask, c1.z the brightest (the scope's clamp: the game's bloom leaves the glass alone); c2 the marks' colour.
    // Mode 2's sensor curve and ThermalLevel (white hot) are New Vegas Drivables' Thermal.fx / ThermalPalette.hlsl (GPL-3; LICENCA-FNVVR.md);
    // mode 1 is the look its thermal view has when its Thermal.fx is not made ('post pass palette fallback', the user's game): its image
    // space modifier DrvThermalIS (no colour, a cool tint) over the game's V.A.T.S. highlight, painted in the HUD's colour
    const char ScopePsSource[] = R"(
      sampler2D scene : register(s0);
      sampler2D mask : register(s1);
      float4 p : register(c0);
      float4 q : register(c1);
      float4 g : register(c2);
      float4 main(float2 uv : TEXCOORD0) : COLOR {
        float3 c = tex2D(scene, uv).rgb;
        float lum = dot(c, float3(0.299, 0.587, 0.114));
        float body = saturate(tex2D(mask, uv).r * 3.0) * p.w;
        float glow = tex2D(mask, uv + float2(-q.x, -q.y)).r + tex2D(mask, uv + float2(0.0, -q.y)).r + tex2D(mask, uv + float2(q.x, -q.y)).r
                   + tex2D(mask, uv + float2(-q.x, 0.0)).r + tex2D(mask, uv + float2(q.x, 0.0)).r
                   + tex2D(mask, uv + float2(-q.x, q.y)).r + tex2D(mask, uv + float2(0.0, q.y)).r + tex2D(mask, uv + float2(q.x, q.y)).r;
        glow = saturate(glow * 0.1875) * p.w;
        float3 col;
        if (p.x > 1.5) {
          float v = saturate((lum - 0.04) / 0.62);
          v = pow(v, 1.3);
          float background = max(v, glow * 0.75);
          v = background + (1.0 - background) * body;
          col = v * float3(0.93, 0.97, 1.0);
        } else {
          float n = saturate(lum * 1.35);
          float3 base = n * float3(0.86, 0.92, 1.0);
          float mark = body * (0.8 + 0.2 * p.y);
          float halo = saturate(glow - body);
          col = lerp(base, g.rgb * (0.65 + 0.35 * n), mark * 0.85) + g.rgb * halo * 0.3;
        }
        return float4(min(col, q.zzz), p.z);
      }
    )";

    // the marks' colour: the game's HUD main colour of the user's game (FalloutPrefs.ini iSystemColorHUDMain 26 255 128, in the
    // Documents\My Games\FalloutNV and MO2 'Online' profile copies), the one the V.A.T.S. highlight is painted in (FOVATSEffectManager::
    // PrepareHighlightEffect: SystemColorManager colour 1)
    constexpr float MarkColour[4] = { 26.0f / 255.0f, 1.0f, 128.0f / 255.0f, 0.0f };

    struct Vertex { float x, y, z, w; float u, v, heat, core; };

    // 05/12 (user: "sometimes a GREEN CONE appears" in the scope): what each capsule is (the scope's left-out ones logged with it)
    enum SegmentKind : uint8_t { KindBone, KindHead, KindBound, KindVehicle, KindFire };

    struct Segment { VrVector3 a, b; float radius, heat; uint8_t kind = KindBone; uint32_t formId = 0; };

    struct Bone { uintptr_t node, parent; float base; bool head; };

    struct Body {
      uintptr_t root = 0;
      std::vector<Bone> bones;
      float     scanAt = 0.0f;       // seconds (our clock) of its last bone scan
      float     deadSince = -1.0f;   // seconds its death was first seen (-1 alive)
      float     seenAt = 0.0f;
    };

    // 05/12: a vehicle or a fire of the loaded cells (ref), or one of our own cars (own, by its 3D root)
    struct Warm {
      uintptr_t ref = 0, base = 0, root = 0;
      uint32_t  formId = 0;
      bool      fire = false, own = false;
      float     seenAt = 0.0f;           // last found (the cells' scan; our own cars every frame)
      // this frame's (refreshWarm)
      bool      valid = false;
      VrVector3 centre = { };
      float     radius = 0.0f, heat = 0.0f;
      bool      playerIn = false;
      // its motion: hot while moving, cooling once stopped
      VrVector3 lastPos = { };
      float     lastAt = -1.0f, movedAt = -1000.0f;
      // its shape (its nodes' spread in its own frame): one capsule along the longest axis, else the bound's ball
      uintptr_t shapeRoot = 0;
      float     shapeAt = -100.0f;
      bool      alongY = false;
      float     half = 0.0f, across = 0.0f;   // units
    };

    // the camera's view (the scope's): what is outside it is not drawn
    struct Cone { VrVector3 at, forward, right, up; float l, r, t, b; };

    struct Counts {
      uint32_t actors = 0, hot = 0, cooling = 0, cold = 0, withBones = 0, withBound = 0;
      uint32_t vehicles = 0, vehiclesHot = 0, vehiclesCooling = 0, vehiclesCold = 0, ownRide = 0, fires = 0, outOfView = 0, player = 0;
      uint32_t notActors = 0;   // 06/12: the process array's other moving objects (projectiles: the user's "green bullet")
    };

    bool      g_enabled = true;      // d3d9.vrVertibirdThermalBodies
    float     g_coolSeconds = 45.0f; // d3d9.vrVertibirdThermalCoolSeconds
    bool      g_vehiclesOn = true;   // 05/12 d3d9.vrThermalVehicles
    bool      g_firesOn = true;      // 05/12 d3d9.vrThermalFires
    IDirect3DDevice9* g_device = nullptr;
    bool      g_on = false;
    float     g_clock = 0.0f;
    std::chrono::steady_clock::time_point g_clockWas = std::chrono::steady_clock::now();
    uint64_t  g_frame = 0, g_gathered = ~0ull, g_warmFrame = ~0ull;
    float     g_offFor = 0.0f;
    bool      g_failed = false;

    std::unordered_map<uintptr_t, Body> g_bodies;
    std::vector<Segment> g_segments;
    Counts    g_counts;              // the eyes' last gathering

    // 05/12: the warm things (vehicles, fires) and the cells' scan
    std::unordered_map<uintptr_t, Warm> g_warm;
    std::unordered_set<uint32_t> g_vehicleForms;
    bool      g_formsRead = false;
    uint32_t  g_formsMissing = 0;
    float     g_scanAt = -100.0f;
    uint32_t  g_scanCells = 0, g_scanRefs = 0, g_scanVehicles = 0, g_scanFires = 0, g_scans = 0;
    uint32_t  g_scanFiresSpawned = 0;   // 06/12: fire names on refs made in the game (FF ids): left out
    uint32_t  g_notActorSaid = 0, g_scaleSaid = 0, g_noSkeletonSaid = 0;
    double    g_scanMs = 0.0, g_scanMsMost = 0.0;
    int       g_lockOk = -1;

    // 05/12: the scope's marking
    uint32_t  g_scopeMode = 0;
    uint32_t  g_binoMode = 0;   // 05/12: the binoculars' (their glass: vr_scope.cpp's binocular panel)

    // the glass shown now: the binoculars' marking while theirs is up, else the scopes'
    uint32_t glassMode() {
      return vrScopeBinocularActive() ? g_binoMode : g_scopeMode;
    }
    float     g_scopeUsedAt = -100.0f;   // our clock: its last pass
    float     g_scopeMaskAt = -100.0f;   // our clock: its mask's last making
    float     g_scopeSaidIn = 5.0f;
    std::vector<Segment> g_scopeSegments;
    Counts    g_scopeCounts;
    uint32_t  g_scopePasses = 0, g_scopeFails = 0, g_scopeGlassMasked = 0, g_scopeGlassPlain = 0, g_scopeDrawnSegments = 0;
    uint32_t  g_scopeCameraSaid = 0;
    std::string g_scopeLastFail;
    // 05/12 (user: "sometimes a GREEN CONE appears"): the scope's capsules left out (why), the largest drawn one on its view (5 s)
    enum ScopeReject : uint32_t { RejectNear, RejectBehind, RejectCount };
    constexpr float ScopeInsideMetres = 0.0f;  // 06/12: the camera inside it (its axis nearer than its radius)
    constexpr float ScopeFrontMetres  = 0.3f;  // any of it nearer in depth than this (or behind the camera): it would cross the near plane
    uint32_t  g_scopeRejected[RejectCount] = { };
    float     g_scopeRejectSaidAt = -100.0f;
    float     g_scopeLargest = 0.0f;
    std::string g_scopeLargestText;
    Com<IDirect3DTexture9>    g_scopeMask;           // the kept square of the scope's mask
    RECT                      g_scopeMaskRect = { }; // 05/12: where the kept square is in its full mask (g_mask[2])
    constexpr UINT            ScopeMaskSize = 256;
    Com<IDirect3DPixelShader9> g_scopePs;
    bool      g_scopePsFailed = false;

    Com<IDirect3DVertexShader9>       g_vs;
    Com<IDirect3DPixelShader9>        g_ps;
    Com<IDirect3DVertexDeclaration9>  g_decl;
    Com<IDirect3DStateBlock9>         g_state;
    // [0] the eyes', [1] the scope's: a multisampled target matching a multisampled depth
    Com<IDirect3DSurface9>            g_msTarget[2];
    D3DSURFACE_DESC                   g_msDesc[2] = { };
    // [0] [1] the eyes' masks, [2] the scope's (its target's size)
    Com<IDirect3DTexture9>            g_mask[3];
    D3DSURFACE_DESC                   g_maskDesc[3] = { };
    uint64_t                          g_maskFrame[2] = { ~0ull, ~0ull };
    std::vector<Vertex>               g_vertices;

    // the GPU's time of the passes: timestamp pairs in a ring, read a few frames later (vr_fsr.cpp's SMAA way); [0] the eyes', [1] the scope's
    constexpr uint32_t Queries = 6;
    Com<IDirect3DQuery9> g_qStart[Queries], g_qEnd[Queries], g_qFreq;
    bool     g_qPending[Queries] = { };
    uint32_t g_qTag[Queries] = { };
    uint32_t g_qNext = 0;
    uint64_t g_qTicks = 0;
    double   g_gpuMs[2] = { };
    uint32_t g_gpuCount[2] = { }, g_passes = 0, g_passFails = 0;
    uint32_t g_drawnSegments = 0;
    std::string g_lastFail;

    template<typename T>
    T readField(uintptr_t base, uintptr_t offset) {
      T value = { };
      if (base && VrGameMemory::readable(base + offset, sizeof(T)))
        std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    // a field of an object already checked readable over [base, base + size)
    template<typename T>
    T rawField(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-5f ? v * (1.0f / l) : fallback;
    }

    // a node's name (NiFixedString: a char pointer at +0x08), copied safely; empty when unreadable
    std::string nodeName(uintptr_t node) {
      auto text = readField<const char*>(node, VrGame::ObjectName);
      std::string name;

      for (uint32_t i = 0; text && i < 96; i++) {
        uintptr_t at = reinterpret_cast<uintptr_t>(text + i);

        // one check per page (a name crossing into the next page checked again there)
        if ((i == 0 || (at & 0xFFF) == 0) && !VrGameMemory::readable(at, 1))
          break;

        char c = text[i];

        if (!c)
          break;

        name.push_back(c);
      }

      return name;
    }

    bool has(const std::string& s, const char* part) {
      return s.find(part) != std::string::npos;
    }

    CompileFn compiler() {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      }();
      return compileFn;
    }

    bool compile(const char* source, const char* target, Com<ThermalHeatBlob>& code) {
      ThermalHeatBlob* blob = nullptr;
      ThermalHeatBlob* errors = nullptr;
      CompileFn compileFn = compiler();

      if (!compileFn)
        return false;

      HRESULT hr = compileFn(source, std::strlen(source), "vr_thermal_heat", nullptr, nullptr, "main", target, 1u << 15, 0, &blob, &errors);

      if (errors) {
        if (FAILED(hr))
          Logger::warn(str::format("VR: Thermal heat: ", target, " shader: ", static_cast<const char*>(errors->GetBufferPointer())));

        errors->Release();
      }

      if (FAILED(hr) || !blob)
        return false;

      code = blob;
      blob->Release();
      return true;
    }

    // its 'Bip01' bones (the body, not the fingers, toes, twists, nubs or the root motion), their base radius in metres by the name
    void scanBones(Body& body) {
      body.bones.clear();
      std::vector<uintptr_t> nodes;
      std::vector<std::string> names;

      vrVisitGameObjects(body.root, 40, [&] (uintptr_t node, uint32_t) {
        if (nodes.size() >= 96)
          return;

        std::string name = nodeName(node);

        if (name.rfind("Bip01", 0) == 0) {
          nodes.push_back(node);
          names.push_back(name);
        }
      });

      for (size_t i = 0; i < nodes.size(); i++) {
        const std::string& name = names[i];

        if (has(name, "Finger") || has(name, "Toe") || has(name, "Thumb") || has(name, "Nub") || has(name, "Twist") || has(name, "NonAccum")
         || has(name, "Weapon") || has(name, "Ponytail") || has(name, "Tail1") || name == "Bip01")
          continue;

        uintptr_t parent = readField<uintptr_t>(nodes[i], VrGame::ObjectParent);
        auto at = std::find(nodes.begin(), nodes.end(), parent);
        bool parentIsBone = at != nodes.end() && names[at - nodes.begin()] != "Bip01" && !has(names[at - nodes.begin()], "NonAccum");
        bool head = has(name, "Head");
        float base = head ? 0.09f : (has(name, "Spine") || has(name, "Pelvis")) ? 0.15f : (has(name, "Thigh") || has(name, "Calf")) ? 0.08f
                   : (has(name, "UpperArm") || has(name, "Forearm") || has(name, "Clavicle")) ? 0.06f : (has(name, "Hand") || has(name, "Foot")) ? 0.05f : 0.07f;

        if (parentIsBone || head)
          body.bones.push_back({ nodes[i], parentIsBone ? parent : 0, base, head });
      }
    }

    bool alive(uint32_t lifeState) {
      // 0 alive, 3 unconscious, 5 restrained, 6 essential down: warm; 1 dying, 2 dead: cooling
      return lifeState == 0 || lifeState == 3 || lifeState == 5 || lifeState == 6;
    }

    // inside the camera's view (its tangents), \p margin units around it; no cone = everywhere
    bool inside(const Cone* cone, const VrVector3& point, float margin) {
      if (!cone)
        return true;

      VrVector3 rel = point - cone->at;
      float z = vrDot(rel, cone->forward);

      if (z < -margin)
        return false;

      float zz = std::max(z, 0.0f);
      float x = vrDot(rel, cone->right), y = vrDot(rel, cone->up);
      return x >= cone->l * zz - margin && x <= cone->r * zz + margin && y >= cone->b * zz - margin && y <= cone->t * zz + margin;
    }

    // The actors' capsules (once a frame for both eyes; again for the scope's view, only those inside it)
    void gatherActors(const VrVector3& eye, const Cone* cone, float maxDist, std::vector<Segment>& out, Counts& n) {
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      const float u = VrGameUnitsPerMetre;

      for (uint32_t i = 0; actors && end <= 4096 && i < end && n.actors < 96; i++) {   // 06/12: 48 -> 96 (the Vertibird's line: 48, the cap, every time)
        uintptr_t actor = actors[i];

        if (!actor || !VrGameMemory::readable(actor + VrGame::ActorLifeState, 4))
          continue;

        // 05/12: the scope's: never the player
        if (cone && actor == readField<uintptr_t>(0x011DEA3C, 0)) {
          n.player++;
          continue;
        }

        const uint32_t actorId = readField<uint32_t>(actor, VrGame::FormId);

        // 06/12 (user: "when I fire while aiming, the BULLET shows up in GREEN"): the process array holds every moving object
        // (MobileObjectProcessArray: projectiles too, fnv-decomp ProcessLists.h +0x04); only characters (ACHR 59) and creatures
        // (ACRE 60) are actors. A projectile had no 'Bip01', so its world bound was drawn as one capsule: the green bullet
        const uint8_t formType = readField<uint8_t>(actor, VrGame::FormType);

        if (formType != 59 && formType != 60) {
          n.notActors++;

          if (g_notActorSaid < 12) {
            g_notActorSaid++;
            uintptr_t vt = readField<uintptr_t>(actor, 0);
            uintptr_t g3 = vt ? readField<uintptr_t>(vt, VrGame::RefGet3DSlot) : 0;
            uintptr_t rt = g3 ? reinterpret_cast<Get3DFn>(g3)(actor, nullptr) : 0;
            uintptr_t bd = rt ? readField<uintptr_t>(rt, VrGame::ObjectWorldBound) : 0;
            Logger::info(str::format("VR: Thermal heat: not an actor in the process array, left out of the marks: id ", std::hex, actorId, std::dec,
              ", form type ", int(formType), formType == 61 ? " (PMIS: a missile projectile, a bullet)" : formType == 62 ? " (PGRE: a grenade)"
              : formType == 63 ? " (PBEA: a beam)" : formType == 64 ? " (PFLA: a flame)" : formType == 58 ? " (REFR: an object, an explosion)" : "",
              ", '", rt ? nodeName(rt) : std::string(), "', its bound radius ", bd ? readField<float>(bd, 12) / VrGameUnitsPerMetre : 0.0f,
              " m, ", vrLength(readField<VrVector3>(actor, VrGame::RefLocation) - eye) / VrGameUnitsPerMetre, " m from the camera (until 06/12 drawn as an actor's bound: the green bullet)"));
          }

          continue;
        }

        VrVector3 at = readField<VrVector3>(actor, VrGame::RefLocation);

        if (vrLength(at - eye) > maxDist)
          continue;

        // 05/12: the scope's: only those inside its view (3 m around it: their feet are their place)
        if (!inside(cone, at, 3.0f * u)) {
          n.outOfView++;
          continue;
        }

        uintptr_t vtable = readField<uintptr_t>(actor, 0);
        uintptr_t get3D = vtable ? readField<uintptr_t>(vtable, VrGame::RefGet3DSlot) : 0;
        uintptr_t root = get3D ? reinterpret_cast<Get3DFn>(get3D)(actor, nullptr) : 0;

        if (!root)
          continue;

        n.actors++;
        Body& body = g_bodies[actor];
        body.seenAt = g_clock;

        if (body.root != root || g_clock - body.scanAt > 3.0f) {
          body.root = root;
          body.scanAt = g_clock;
          scanBones(body);
        }

        float heat = 1.0f;

        if (alive(readField<uint32_t>(actor, VrGame::ActorLifeState))) {
          body.deadSince = -1.0f;
          n.hot++;
        } else {
          // first seen dead now: it cools from now; a body already cold when it came into the list stays cold (it was seen first as dead
          // more than a frame after the scan began only if it died now)
          if (body.deadSince < 0.0f)
            body.deadSince = g_clock;

          heat = std::clamp(1.0f - (g_clock - body.deadSince) / std::max(g_coolSeconds, 1.0f), 0.0f, 1.0f);

          if (heat <= 0.0f) {
            n.cold++;
            continue;
          }

          n.cooling++;
        }

        // 06/12: its own scale (TESObjectREFR +0x3C); the 3D root's world scale can be the model's (16176b's 0.1: its bones all
        // refused as too long, the head alone 1.2 cm: "skeletons 0", one capsule)
        float rootScale = readField<float>(root, VrGame::ObjectWorldScale);
        float scale = readField<float>(actor, 0x3C);
        scale = scale > 0.05f && scale < 20.0f ? scale : 1.0f;

        if (g_scaleSaid < 6 && rootScale > 0.0f && std::fabs(rootScale - scale) > 0.2f * scale) {
          g_scaleSaid++;
          Logger::info(str::format("VR: Thermal heat: actor ", std::hex, actorId, std::dec, ": its 3D root's world scale ", rootScale, ", its own scale ", scale,
            ": its own used for its capsules (until 06/12 the root's)"));
        }

        uint32_t made = 0;

        for (const Bone& bone : body.bones) {
          if (!VrGameMemory::readable(bone.node + VrGame::ObjectWorldTranslation, 12))
            continue;

          VrVector3 b = readField<VrVector3>(bone.node, VrGame::ObjectWorldTranslation);

          if (bone.head) {
            out.push_back({ b, b, 0.12f * scale * u, heat, KindHead, actorId });
            made++;
          }

          if (bone.parent && VrGameMemory::readable(bone.parent + VrGame::ObjectWorldTranslation, 12)) {
            VrVector3 a = readField<VrVector3>(bone.parent, VrGame::ObjectWorldTranslation);
            float length = vrLength(b - a);

            if (length < 0.02f * u || length > 4.0f * u * std::max(scale, 1.0f))
              continue;

            // 06/12: big creatures' limbs as thick as their bones are long (a quarter), up to 30% of it
            float radius = std::clamp(std::max(bone.base * scale * u, 0.25f * length), 0.03f * u, std::max(0.45f * u * scale, 0.3f * length));
            out.push_back({ a, b, radius, heat, KindBone, actorId });
            made++;
          }
        }

        if (made >= 3) {
          n.withBones++;
        } else {
          // no 'Bip01' skeleton: its world bound (NiBound: centre, radius) as one upright capsule
          uintptr_t bound = readField<uintptr_t>(root, VrGame::ObjectWorldBound);
          VrVector3 c = readField<VrVector3>(bound, 0);
          float r = readField<float>(bound, 12);

          if (bound && r > 0.1f * u && r < 15.0f * u) {
            out.push_back({ c - VrVector3 { 0.0f, 0.0f, r * 0.5f }, c + VrVector3 { 0.0f, 0.0f, r * 0.5f }, r * 0.45f, heat, KindBound, actorId });
            n.withBound++;
          }

          // 06/12: why an actor had no skeleton's capsules (the Vertibird's line: 48 actors, 27 with skeletons, 0 bounds)
          if (g_noSkeletonSaid < 8) {
            g_noSkeletonSaid++;
            Logger::info(str::format("VR: Thermal heat: actor ", std::hex, actorId, std::dec, " (form type ", int(formType), "): no skeleton's capsules (",
              body.bones.size(), " 'Bip01' bones kept, ", made, " capsules made), its bound ", bound ? str::format(r / u, " m") : std::string("none"),
              bound && r > 0.1f * u && r < 15.0f * u ? " drawn as one capsule" : " not usable: its head alone at most", "; its own scale ", scale,
              ", its root's ", rootScale));
          }
        }

        if (out.size() > 4096)
          break;
      }

      // forget those not seen for 120 s (unloaded)
      for (auto it = g_bodies.begin(); it != g_bodies.end();)
        it = g_clock - it->second.seenAt > 120.0f ? g_bodies.erase(it) : std::next(it);
    }

    // ---- 05/12: the vehicles and fires ----

    std::string trimmed(const std::string& s) {
      size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
      return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }

    // New Vegas Drivables' vehicles: each [Vehicle..] section's sForm (plugin|id) and sLiveryIDs (ids of the same plugin), from its INI,
    // its _user INI and its addons' vehicles.ini (as vr_drivables.cpp reads them; read only)
    void readVehicleForms() {
      if (g_formsRead)
        return;

      g_formsRead = true;
      std::wstring dir = vrModuleDirectory();
      std::vector<std::wstring> files = { dir + L"Data\\config\\NewVegasDrivables.ini", dir + L"Data\\config\\NewVegasDrivables_user.ini" };
      {
        WIN32_FIND_DATAW fd;
        std::wstring root = dir + L"Data\\config\\NewVegasDrivables\\addons\\";
        HANDLE h = FindFirstFileW((root + L"*").c_str(), &fd);

        if (h != INVALID_HANDLE_VALUE) {
          do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.')
              files.push_back(root + fd.cFileName + L"\\vehicles.ini");
          } while (FindNextFileW(h, &fd));

          FindClose(h);
        }
      }

      std::map<std::string, int32_t> plugins;
      uint32_t read = 0, sections = 0;

      auto pluginIndex = [&] (const std::string& name) {
        auto found = plugins.find(name);

        if (found != plugins.end())
          return found->second;

        int32_t index = vrLoadedPluginIndex(name.c_str());
        plugins[name] = index;
        return index;
      };

      for (const std::wstring& path : files) {
        FILE* file = _wfopen(path.c_str(), L"rb");

        if (!file)
          continue;

        read++;
        char line[1024];
        bool vehicle = false;
        std::string plugin;

        while (std::fgets(line, sizeof(line), file)) {
          std::string text = trimmed(line);

          if (text.empty() || text[0] == ';')
            continue;

          if (text[0] == '[') {
            vehicle = text.find("Vehicle") != std::string::npos;
            plugin.clear();
            sections += vehicle ? 1 : 0;
            continue;
          }

          size_t eq = text.find('=');

          if (!vehicle || eq == std::string::npos)
            continue;

          std::string key = trimmed(text.substr(0, eq)), value = trimmed(text.substr(eq + 1));

          if (key != "sForm" && key != "sLiveryIDs")
            continue;

          size_t at = 0;

          while (at <= value.size()) {
            size_t comma = value.find(',', at);
            std::string one = trimmed(value.substr(at, comma == std::string::npos ? std::string::npos : comma - at));
            size_t bar = one.find('|');

            if (bar != std::string::npos) {
              plugin = trimmed(one.substr(0, bar));
              one = trimmed(one.substr(bar + 1));
            }

            if (!one.empty() && !plugin.empty()) {
              int32_t index = pluginIndex(plugin);

              if (index >= 0 && index < 0xFF)
                g_vehicleForms.insert((uint32_t(index) << 24) | (uint32_t(std::strtoul(one.c_str(), nullptr, 16)) & 0xFFFFFF));
              else
                g_formsMissing++;
            }

            if (comma == std::string::npos)
              break;

            at = comma + 1;
          }
        }

        std::fclose(file);
      }

      std::string list;

      for (const auto& [name, index] : plugins)
        list += str::format(list.empty() ? "" : ", ", name, " ", index >= 0 ? str::format("index ", std::hex, index, std::dec) : std::string("NOT LOADED"));

      Logger::info(str::format("VR: Thermal heat: New Vegas Drivables' vehicles: ", g_vehicleForms.size(), " base forms (sForm + sLiveryIDs of ", sections,
        " [Vehicle] sections in ", read, " INI files; plugins: ", list.empty() ? std::string("none") : list, "; ", g_formsMissing,
        " of a plugin not loaded)"));
    }

    // a fire by its 3D root's name (the mod's ScanCellHeat words, lower case)
    bool fireName(const std::string& name) {
      static const char* const Words[] = { "fire", "flame", "burn", "torch", "brazier", "furnace", "forge", "lava", "ember", "campfire", "pyre" };
      std::string low = name;

      for (char& c : low)
        c = char(std::tolower(static_cast<unsigned char>(c)));

      for (const char* w : Words)
        if (low.find(w) != std::string::npos)
          return true;

      return false;
    }

    void scanCell(uintptr_t cell, const VrVector3& player) {
      if (!cell || !VrGameMemory::readable(cell + 0xAC, 8))
        return;

      const float u = VrGameUnitsPerMetre;
      g_scanCells++;

      if (g_lockOk == 1)
        reinterpret_cast<CellLockFn>(0x00541AC0)(cell, nullptr);

      // the cell's references (BSSimpleList at +0xAC: the item, the next node)
      uintptr_t node = cell + 0xAC;

      for (uint32_t i = 0; node && i < 16384; i++) {
        if (!VrGameMemory::readable(node, 8))
          break;

        uintptr_t ref = rawField<uintptr_t>(node, 0);
        node = rawField<uintptr_t>(node, 4);

        if (!ref || !VrGameMemory::readable(ref, 0x68))
          continue;

        g_scanRefs++;

        // a plain reference (the mod's vehicles are containers; actors come from the process list)
        if (rawField<uint8_t>(ref, VrGame::FormType) != 0x3A)
          continue;

        uintptr_t base = rawField<uintptr_t>(ref, VrGame::RefBaseForm);

        if (!base || !VrGameMemory::readable(base + VrGame::FormId, 4))
          continue;

        VrVector3 at = rawField<VrVector3>(ref, VrGame::RefLocation);
        float d = vrLength(at - player);
        uint32_t baseId = rawField<uint32_t>(base, VrGame::FormId);
        bool vehicle = g_vehiclesOn && d < 400.0f * u && g_vehicleForms.count(baseId) != 0;
        bool fire = false;

        // the mod's: fires within 9000 units, by the 3D root's name (its loaded data at +0x64, the root at +0x14)
        if (!vehicle && g_firesOn && d < 9000.0f && g_scanFires < 64) {
          uintptr_t loaded = rawField<uintptr_t>(ref, 0x64);
          uintptr_t root = loaded ? readField<uintptr_t>(loaded, 0x14) : 0;
          fire = root && fireName(nodeName(root));

          // 06/12 (user: his own shots marked): placed fires only; one made in the game (an FF id: a shot's, an effect's) left out
          if (fire && (rawField<uint32_t>(ref, VrGame::FormId) >> 24) == 0xFF) {
            fire = false;
            g_scanFiresSpawned++;
          }
        }

        if (!vehicle && !fire)
          continue;

        Warm& w = g_warm[ref];
        uint32_t formId = rawField<uint32_t>(ref, VrGame::FormId);

        if (w.ref != ref || w.formId != formId || w.base != base) {
          w = Warm();
          w.ref = ref;
          w.base = base;
          w.formId = formId;
        }

        w.fire = fire;
        w.seenAt = g_clock;
        (fire ? g_scanFires : g_scanVehicles)++;
      }

      if (g_lockOk == 1)
        reinterpret_cast<CellLockFn>(0x00541AE0)(cell, nullptr);
    }

    // the loaded cells (the player's cell inside, the loaded grid outside), every 0.5 s while a view needs them
    void scanWorld() {
      if ((!g_vehiclesOn && !g_firesOn) || g_clock - g_scanAt < 0.5f)
        return;

      g_scanAt = g_clock;
      readVehicleForms();

      if (g_lockOk < 0) {
        static const uint8_t enter[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x68, 0xEC, 0xEA, 0x02, 0x01 };
        static const uint8_t leave[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x4D, 0xFC, 0x81, 0xC1, 0x80, 0x00, 0x00, 0x00 };
        g_lockOk = VrGameMemory::matches(0x00541AC0, enter, sizeof(enter)) && VrGameMemory::matches(0x00541AE0, leave, sizeof(leave)) ? 1 : 0;
        Logger::info(g_lockOk ? "VR: Thermal heat: the cells' reference lock (0x00541AC0 / 0x00541AE0) found: the cells are scanned under it"
                              : "VR: Thermal heat: the cells' reference lock NOT found: the cells are scanned without it");
      }

      auto t0 = std::chrono::steady_clock::now();
      uintptr_t tes = readField<uintptr_t>(0x011DEA10, 0);
      uintptr_t player = readField<uintptr_t>(0x011DEA3C, 0);
      uintptr_t cell = readField<uintptr_t>(player, 0x40);

      if (!tes || !player || !cell)
        return;

      VrVector3 at = readField<VrVector3>(player, VrGame::RefLocation);
      g_scanVehicles = g_scanFires = g_scanCells = g_scanRefs = g_scanFiresSpawned = 0;

      if (readField<uint8_t>(cell, 0x24) & 1) {
        scanCell(cell, at);
      } else {
        uintptr_t grid = readField<uintptr_t>(tes, 0x08);
        uint32_t dim = readField<uint32_t>(grid, 0x0C);
        uintptr_t cells = readField<uintptr_t>(grid, 0x10);

        if (grid && cells && dim > 0 && dim <= 13 && VrGameMemory::readable(cells, dim * dim * 4)) {
          for (uint32_t i = 0; i < dim * dim; i++)
            scanCell(rawField<uintptr_t>(cells, i * 4), at);
        }
      }

      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      g_scanMs += ms;
      g_scanMsMost = std::max(g_scanMsMost, ms);
      g_scans++;
    }

    // a vehicle's shape: its nodes' places (and their bounds' centres) in its own frame; the longer of its X / Y spreads its axis
    void shape(Warm& w, uintptr_t root, float radius) {
      const float u = VrGameUnitsPerMetre;
      w.shapeRoot = root;
      w.shapeAt = g_clock;
      w.half = 0.0f;
      w.across = 0.0f;

      if (!VrGameMemory::readable(root + VrGame::ObjectWorldRotation, 0x98 - VrGame::ObjectWorldRotation + 4))
        return;

      float m[9];
      std::memcpy(m, reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(m));
      VrVector3 t = rawField<VrVector3>(root, VrGame::ObjectWorldTranslation);
      float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
      uint32_t points = 0;

      auto add = [&] (const VrVector3& p) {
        VrVector3 d = p - t;
        float x = m[0] * d.x + m[3] * d.y + m[6] * d.z;
        float y = m[1] * d.x + m[4] * d.y + m[7] * d.z;
        lo[0] = std::min(lo[0], x); hi[0] = std::max(hi[0], x);
        lo[1] = std::min(lo[1], y); hi[1] = std::max(hi[1], y);
        points++;
      };

      vrVisitGameObjects(root, 6, [&] (uintptr_t node, uint32_t depth) {
        if (depth == 0 || points >= 96 || !VrGameMemory::readable(node + VrGame::ObjectWorldTranslation, 12))
          return;

        add(rawField<VrVector3>(node, VrGame::ObjectWorldTranslation));
        uintptr_t bound = readField<uintptr_t>(node, VrGame::ObjectWorldBound);
        float r = readField<float>(bound, 12);

        if (bound && r > 0.05f * u && r < radius * 0.6f)
          add(readField<VrVector3>(bound, 0));
      });

      if (points < 2)
        return;

      float sx = hi[0] - lo[0], sy = hi[1] - lo[1];
      float along = std::max(sx, sy), side = std::min(sx, sy);

      // too little spread (one body at its origin): the bound's ball
      if (along < 0.3f * radius)
        return;

      w.alongY = sy > sx;
      w.half = std::min(0.5f * along, 0.9f * radius);
      w.across = side;
    }

    // once a frame: each warm thing checked, its bound, its motion and its heat; stale ones forgotten
    void refreshWarm() {
      if (g_warmFrame == g_frame)
        return;

      g_warmFrame = g_frame;
      const float u = VrGameUnitsPerMetre;

      if (!g_vehiclesOn && !g_firesOn) {
        g_warm.clear();
        return;
      }

      scanWorld();

      // our own cars (their roots confirmed this frame)
      if (g_vehiclesOn) {
        uintptr_t roots[4] = { };
        uint32_t k = vrOwnCarPickHide(roots, 4);

        for (uint32_t i = 0; i < k; i++) {
          Warm& w = g_warm[roots[i]];
          w.own = true;
          w.root = roots[i];
          w.seenAt = g_clock;
        }
      }

      uintptr_t player = readField<uintptr_t>(0x011DEA3C, 0);
      VrVector3 playerAt = readField<VrVector3>(player, VrGame::RefLocation);

      for (auto it = g_warm.begin(); it != g_warm.end();) {
        Warm& w = it->second;
        w.valid = false;

        // not found by the scans for 1.5 s (unloaded, gone), or not ours this frame
        if (g_clock - w.seenAt > 1.5f) {
          it = g_warm.erase(it);
          continue;
        }

        uintptr_t root = 0;

        if (w.own) {
          root = w.seenAt == g_clock ? w.root : 0;
        } else {
          // still the same reference (its id and base), its 3D now
          if (!VrGameMemory::readable(w.ref, 0x68) || rawField<uint32_t>(w.ref, VrGame::FormId) != w.formId
           || rawField<uintptr_t>(w.ref, VrGame::RefBaseForm) != w.base) {
            it = g_warm.erase(it);
            continue;
          }

          uintptr_t loaded = rawField<uintptr_t>(w.ref, 0x64);
          root = loaded ? readField<uintptr_t>(loaded, 0x14) : 0;
        }

        uintptr_t bound = root ? readField<uintptr_t>(root, VrGame::ObjectWorldBound) : 0;
        float r = readField<float>(bound, 12);

        if (!bound || !(r > 0.2f * u) || r > 40.0f * u) {
          ++it;
          continue;
        }

        w.root = root;
        w.centre = readField<VrVector3>(bound, 0);
        w.radius = r;
        w.valid = true;

        if (w.fire) {
          w.heat = 1.0f;
          ++it;
          continue;
        }

        // moving (over 1 m/s, measured over 0.1 s or more): hot; stopped: cooling over the dead's CoolSeconds after 1 s
        if (w.lastAt < 0.0f) {
          w.lastPos = w.centre;
          w.lastAt = g_clock;
        } else if (g_clock - w.lastAt >= 0.1f) {
          float speed = vrLength(w.centre - w.lastPos) / (g_clock - w.lastAt);

          if (speed > 1.0f * u && speed < 150.0f * u)
            w.movedAt = g_clock;

          w.lastPos = w.centre;
          w.lastAt = g_clock;
        }

        float since = g_clock - w.movedAt;
        w.heat = since <= 1.0f ? 1.0f : std::clamp(1.0f - (since - 1.0f) / std::max(g_coolSeconds, 1.0f), 0.0f, 1.0f);
        // the player's own ride (the player inside its bound): left out, as the mod leaves out the ride it is in
        w.playerIn = player && vrLength(playerAt - w.centre) < r * 0.9f;

        if (w.shapeRoot != root || g_clock - w.shapeAt > 5.0f)
          shape(w, root, r);

        ++it;
      }
    }

    // the vehicles' and fires' capsules (inside the cone, if any)
    void gatherWarm(const VrVector3& eye, const Cone* cone, float maxDist, std::vector<Segment>& out, Counts& n) {
      const float u = VrGameUnitsPerMetre;
      refreshWarm();
      uint32_t vehicles = 0, fires = 0;

      for (auto& [key, w] : g_warm) {
        if (!w.valid || vrLength(w.centre - eye) > maxDist + w.radius)
          continue;

        if (!inside(cone, w.centre, w.radius)) {
          n.outOfView++;
          continue;
        }

        if (w.fire) {
          if (fires >= 24)
            continue;

          fires++;
          n.fires++;
          float r = std::min(w.radius, 2.0f * u);
          out.push_back({ w.centre, w.centre, r, 1.0f, KindFire, w.formId });
          continue;
        }

        if (w.playerIn) {
          n.ownRide++;
          continue;
        }

        n.vehicles++;

        if (w.heat <= 0.0f) {
          n.vehiclesCold++;
          continue;
        }

        (w.heat >= 1.0f ? n.vehiclesHot : n.vehiclesCooling)++;

        if (vehicles >= 24)
          continue;

        vehicles++;

        if (w.half > 0.0f && VrGameMemory::readable(w.root + VrGame::ObjectWorldRotation, 36)) {
          float m[9];
          std::memcpy(m, reinterpret_cast<const void*>(w.root + VrGame::ObjectWorldRotation), sizeof(m));
          // its local X (or Y) in the world: the rotation's column
          VrVector3 axis = w.alongY ? VrVector3 { m[1], m[4], m[7] } : VrVector3 { m[0], m[3], m[6] };
          axis = unit(axis, VrVector3 { 1.0f, 0.0f, 0.0f });
          float radius = std::clamp(0.5f * w.across + 0.25f * u, 0.4f * u, 0.6f * w.radius);
          out.push_back({ w.centre - axis * w.half, w.centre + axis * w.half, radius, w.heat, KindVehicle, w.formId });
        } else {
          out.push_back({ w.centre, w.centre, 0.6f * w.radius, w.heat, KindVehicle, w.formId });
        }
      }
    }

    bool prepare() {
      if (g_vs != nullptr && g_ps != nullptr && g_decl != nullptr && g_state != nullptr)
        return true;

      if (g_failed || !g_device)
        return false;

      Com<ThermalHeatBlob> vs, ps;
      static const D3DVERTEXELEMENT9 elements[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END(),
      };

      if (!compile(VsSource, "vs_3_0", vs) || !compile(PsSource, "ps_3_0", ps)
       || FAILED(g_device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_vs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &g_ps))
       || FAILED(g_device->CreateVertexDeclaration(elements, &g_decl))
       || FAILED(g_device->CreateStateBlock(D3DSBT_ALL, &g_state))) {
        g_failed = true;
        Logger::warn("VR: Thermal heat: its shaders could not be made: the thermal view without warm bodies");
        return false;
      }

      for (uint32_t i = 0; i < Queries; i++) {
        g_device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &g_qStart[i]);
        g_device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &g_qEnd[i]);
      }

      g_device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_qFreq);
      Logger::info("VR: Thermal heat: shaders made (the actors' capsules, depth-tested against each eye's scene)");
      return true;
    }

    void release(const char* why) {
      if (g_mask[0] == nullptr && g_mask[1] == nullptr && g_msTarget[0] == nullptr)
        return;

      g_mask[0] = nullptr;
      g_mask[1] = nullptr;
      g_msTarget[0] = nullptr;
      g_maskDesc[0] = g_maskDesc[1] = D3DSURFACE_DESC { };
      g_msDesc[0] = D3DSURFACE_DESC { };
      Logger::info(str::format("VR: Thermal heat: its masks let go (", why, ")"));
    }

    void releaseScope(const char* why) {
      if (g_mask[2] == nullptr && g_msTarget[1] == nullptr && g_scopeMask == nullptr)
        return;

      g_mask[2] = nullptr;
      g_msTarget[1] = nullptr;
      g_scopeMask = nullptr;
      g_maskDesc[2] = D3DSURFACE_DESC { };
      g_msDesc[1] = D3DSURFACE_DESC { };
      Logger::info(str::format("VR: Thermal scope: its masks let go (", why, ")"));
    }

    void readTimes() {
      for (uint32_t q = 0; q < Queries; q++) {
        if (!g_qPending[q] || g_qStart[q] == nullptr || g_qEnd[q] == nullptr)
          continue;

        uint64_t a = 0, b = 0;

        if (!g_qTicks && g_qFreq != nullptr)
          g_qFreq->GetData(&g_qTicks, sizeof(g_qTicks), 0);

        if (g_qStart[q]->GetData(&a, sizeof(a), 0) == S_OK && g_qEnd[q]->GetData(&b, sizeof(b), 0) == S_OK && b > a && g_qTicks) {
          g_gpuMs[g_qTag[q]] += double(b - a) * 1000.0 / double(g_qTicks);
          g_gpuCount[g_qTag[q]]++;
          g_qPending[q] = false;
        }
      }
    }

    const char* kindName(uint8_t kind) {
      return kind == KindHead ? "the head of actor" : kind == KindBound ? "the bound of actor" : kind == KindVehicle ? "the vehicle"
           : kind == KindFire ? "the fire" : "a bone of actor";
    }

    // one capsule's quad: its ends pushed out by the radius, its sides square to the eye's line, the whole of it pulled toward the eye
    // by the radius (the limb's own near surface passes the depth test).
    // 05/12 (user: "sometimes a GREEN CONE appears" in the scope) \p scope: the quad faces the camera (its axis as seen, the pull to its
    // nearest end: a capsule lying along the line of sight no longer a quad reaching in depth, wide near and narrow far, a cone), and
    // left out (counted and logged) when the camera is inside it or any of it is nearer than ScopeFrontMetres in depth (or behind);
    // 06/12: one covering the whole view is drawn (a near NPC through 2.4 degrees)
    void addSegment(const Segment& s, const VrVector3& eye, const VrVector3& right, const VrVector3& up, const VrVector3& forward,
        float l, float r, float t, float b, float n, float f, uint32_t& drawn, bool scope = false) {
      VrVector3 mid = (s.a + s.b) * 0.5f;
      VrVector3 toEye = unit(eye - mid, forward * -1.0f);
      VrVector3 axis = s.b - s.a;
      float length = vrLength(axis);
      VrVector3 dir = length > 1e-3f ? axis * (1.0f / length) : up;
      const float fullLength = length;
      float pullBy = s.radius;

      if (scope) {
        // its axis as the camera sees it (square to the line to its middle), its quad facing the camera at its nearest end's depth
        float along = vrDot(dir, toEye);
        VrVector3 seen = dir - toEye * along;
        float part = vrLength(seen);
        length = length > 1e-3f ? length * part : 0.0f;
        dir = part > 1e-4f ? seen * (1.0f / part) : up;
        pullBy = s.radius + 0.5f * fullLength * std::fabs(along);
      }

      VrVector3 side = cross(dir, toEye);

      if (vrLength(side) < 1e-3f)
        side = right;

      side = unit(side, right);

      if (length <= 1e-3f)
        dir = unit(cross(toEye, side), up);

      float rad = s.radius;
      float core = length * 0.5f / rad;
      VrVector3 pull = toEye * pullBy;

      if (scope) {
        const float u = VrGameUnitsPerMetre;
        VrVector3 ab = s.b - s.a;
        float ab2 = vrDot(ab, ab);
        float k = ab2 > 1e-6f ? std::clamp(vrDot(eye - s.a, ab) / ab2, 0.0f, 1.0f) : 0.0f;
        float nearest = vrLength(s.a + ab * k - eye) - rad;
        float za = vrDot(s.a - eye, forward), zb = vrDot(s.b - eye, forward);
        float front = std::min(za, zb) - rad, back = std::max(za, zb) + rad;
        // its quad on the view (clip space -1..1 the view), when all of it is in front
        float wide = 0.0f, tall = 0.0f;
        VrVector3 qa = mid - dir * (length * 0.5f + rad) + pull, qc = mid + dir * (length * 0.5f + rad) + pull;
        const VrVector3 q[4] = { qa - side * rad, qa + side * rad, qc - side * rad, qc + side * rad };
        float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
        bool before = true;

        for (const VrVector3& p : q) {
          VrVector3 rel = p - eye;
          float z = vrDot(rel, forward);

          if (z <= 1e-3f) {
            before = false;
            break;
          }

          float x = (2.0f * vrDot(rel, right) / z - (r + l)) / (r - l), y = (2.0f * vrDot(rel, up) / z - (t + b)) / (t - b);
          lo[0] = std::min(lo[0], x); hi[0] = std::max(hi[0], x);
          lo[1] = std::min(lo[1], y); hi[1] = std::max(hi[1], y);
        }

        if (before) {
          wide = hi[0] - lo[0];
          tall = hi[1] - lo[1];
        }

        // 06/12 (the log: 26 'wider and taller than the whole view' lines, NPCs at 8-17 m: through 2.4 degrees a near NPC fills the
        // view; the rule dropped the very one aimed at): only the cone's guards, the camera inside it or its near side crossing the
        // near plane; one over the whole view is drawn (it fills the view where the depth test passes)
        ScopeReject why = nearest < ScopeInsideMetres * u ? RejectNear
                        : (front < std::max(n, ScopeFrontMetres * u) || !before) ? RejectBehind : RejectCount;
        auto describe = [&] {
          return str::format(kindName(s.kind), " ", std::hex, s.formId, std::dec, ": its axis ", nearest / u, " m from the scope's camera (less its radius ",
            rad / u, " m; length ", fullLength / u, " m, as seen ", length / u, " m), its depth ", front / u, " .. ", back / u, " m (the near plane ", n / u,
            " m), its quad on the view ", before ? str::format(wide * 0.5f, " x ", tall * 0.5f) : std::string("partly behind the camera"),
            " (1 = the view's width / height)");
        };

        if (why != RejectCount) {
          g_scopeRejected[why]++;

          // one line a second at most
          if (g_clock - g_scopeRejectSaidAt >= 1.0f) {
            g_scopeRejectSaidAt = g_clock;
            Logger::info(str::format("VR: Thermal scope: a capsule left out (", why == RejectNear ? "the scope's camera inside it"
              : "nearer than 0.3 m in depth or behind the camera: it would cross the near plane",
              "): ", describe()));
          }

          return;
        }

        float size = std::max(wide, tall);

        if (size > g_scopeLargest) {
          g_scopeLargest = size;
          g_scopeLargestText = describe();
        }
      }
      VrVector3 a = mid - dir * (length * 0.5f + rad) + pull;
      VrVector3 c = mid + dir * (length * 0.5f + rad) + pull;
      VrVector3 corners[4] = { a - side * rad, a + side * rad, c - side * rad, c + side * rad };
      float us[4] = { -(core + 1.0f), -(core + 1.0f), core + 1.0f, core + 1.0f };
      float vs[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
      Vertex v[4];

      for (int i = 0; i < 4; i++) {
        VrVector3 rel = corners[i] - eye;
        float x = vrDot(rel, right), y = vrDot(rel, up), z = vrDot(rel, forward);
        v[i] = { (2.0f * x - (r + l) * z) / (r - l), (2.0f * y - (t + b) * z) / (t - b), f / (f - n) * z - n * f / (f - n), z,
                 us[i], vs[i], s.heat, core };
      }

      // behind the eye entirely: nothing
      if (v[0].w <= 0.0f && v[1].w <= 0.0f && v[2].w <= 0.0f && v[3].w <= 0.0f)
        return;

      const int order[6] = { 0, 1, 2, 2, 1, 3 };

      for (int i : order)
        g_vertices.push_back(v[i]);

      drawn++;
    }

    // The capsules drawn into the mask \p slot (0 / 1 the eyes: the viewport's size, drawn over all of it; 2 the scope: only its kept
    // square \p square, its frustum cut to it), the scene's depth bound for the depth test; the game's state put back.
    // 05/12 (the coordinator: the session's memory grew; the scope's targets made per sighting): the scope's drawn target reaches only
    // the square's corner (the depth's places), its mask is the square's size (resolved from the multisampled target), and both are
    // kept while the scopes' marking is on (no making and letting go per sighting).
    // Empty = drawn; else why not
    std::string drawMask(uint32_t slot, const VrGameCameraState& camera, const std::vector<Segment>& segments, uint32_t& drawn,
        const RECT* square = nullptr) {
      VrVector3 forward = { camera.rotation[0], camera.rotation[3], camera.rotation[6] };
      VrVector3 up      = { camera.rotation[1], camera.rotation[4], camera.rotation[7] };
      VrVector3 right   = { camera.rotation[2], camera.rotation[5], camera.rotation[8] };
      VrVector3 at      = { camera.translation[0], camera.translation[1], camera.translation[2] };
      float l = camera.frustum[0], r = camera.frustum[1], t = camera.frustum[2], b = camera.frustum[3], n = camera.frustum[4], f = camera.frustum[5];
      bool scope = slot == 2;
      uint32_t ms = scope ? 1 : 0;

      if (!(r - l > 1e-5f) || !(t - b > 1e-5f) || !(f - n > 1e-3f))
        return "its camera's frustum is empty";

      Com<IDirect3DSurface9> target0, depth;
      D3DVIEWPORT9 viewport = { };
      D3DSURFACE_DESC targetDesc = { };

      if (FAILED(g_device->GetRenderTarget(0, &target0)) || target0 == nullptr || FAILED(g_device->GetDepthStencilSurface(&depth)) || depth == nullptr
       || FAILED(g_device->GetViewport(&viewport)) || viewport.Width < 16 || viewport.Height < 16 || FAILED(target0->GetDesc(&targetDesc)))
        return "no scene target, depth or viewport bound";

      D3DSURFACE_DESC depthDesc = { };
      depth->GetDesc(&depthDesc);

      const bool multi = depthDesc.MultiSampleType != D3DMULTISAMPLE_NONE;
      RECT sq = { };

      // the scope's: its kept square only (inside its viewport), its frustum cut to the square
      if (scope) {
        if (!square)
          return "no kept square";

        sq.left   = std::max<LONG>(square->left, LONG(viewport.X));
        sq.top    = std::max<LONG>(square->top, LONG(viewport.Y));
        sq.right  = std::min<LONG>(square->right, LONG(viewport.X + viewport.Width));
        sq.bottom = std::min<LONG>(square->bottom, LONG(viewport.Y + viewport.Height));

        if (sq.right - sq.left < 16 || sq.bottom - sq.top < 16)
          return "the kept square is outside its viewport";

        float x0 = float(sq.left - LONG(viewport.X)) / float(viewport.Width), x1 = float(sq.right - LONG(viewport.X)) / float(viewport.Width);
        float y0 = float(sq.top - LONG(viewport.Y)) / float(viewport.Height), y1 = float(sq.bottom - LONG(viewport.Y)) / float(viewport.Height);
        float l0 = l, r0 = r, t0 = t, b0 = b;
        l = l0 + (r0 - l0) * x0;
        r = l0 + (r0 - l0) * x1;
        t = t0 - (t0 - b0) * y0;
        b = t0 - (t0 - b0) * y1;
      }

      // drawn: the eyes' over their viewport's size; the scope's in its square of a target reaching the square's corner. The mask: the
      // drawn size, the scope's the square's when resolved from a multisampled target (else the drawn target itself)
      UINT dw = scope ? UINT(sq.right) : viewport.Width, dh = scope ? UINT(sq.bottom) : viewport.Height;
      UINT w = scope && multi ? UINT(sq.right - sq.left) : dw, h = scope && multi ? UINT(sq.bottom - sq.top) : dh;
      D3DVIEWPORT9 port = scope ? D3DVIEWPORT9 { DWORD(sq.left), DWORD(sq.top), DWORD(sq.right - sq.left), DWORD(sq.bottom - sq.top), viewport.MinZ, viewport.MaxZ }
                                : D3DVIEWPORT9 { 0, 0, dw, dh, viewport.MinZ, viewport.MaxZ };
      D3DSURFACE_DESC& made = g_maskDesc[slot];

      if (dw > depthDesc.Width || dh > depthDesc.Height)
        return str::format("its ", dw, "x", dh, " mask would be larger than the scene's depth ", depthDesc.Width, "x", depthDesc.Height);

      if (g_mask[slot] == nullptr || made.Width != w || made.Height != h) {
        g_mask[slot] = nullptr;

        if (FAILED(g_device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_mask[slot], nullptr)))
          return str::format("its ", w, "x", h, " mask could not be made");

        made = D3DSURFACE_DESC { };
        made.Width = w;
        made.Height = h;
        Logger::info(str::format(scope ? "VR: Thermal scope: its mask made " : str::format("VR: Thermal heat: eye ", slot, "'s mask made "), w, "x", h,
          " (the scene's depth ", depthDesc.Width, "x", depthDesc.Height, ", format ", int(depthDesc.Format), ", multisampled ", int(depthDesc.MultiSampleType),
          scope ? str::format("; its kept square ", sq.left, ",", sq.top, " ", sq.right - sq.left, "x", sq.bottom - sq.top, " of its viewport ", viewport.X, ",",
          viewport.Y, " ", viewport.Width, "x", viewport.Height, "; ", w * h * 4 / 1024 / 1024, " MB, kept while the marking is on)") : std::string(")")));
      }

      Com<IDirect3DSurface9> maskSurface, drawSurface;

      if (FAILED(g_mask[slot]->GetSurfaceLevel(0, &maskSurface)))
        return "its mask's surface could not be had";

      if (multi) {
        D3DSURFACE_DESC& msDesc = g_msDesc[ms];

        if (g_msTarget[ms] == nullptr || msDesc.Width != dw || msDesc.Height != dh || msDesc.MultiSampleType != depthDesc.MultiSampleType
         || msDesc.MultiSampleQuality != depthDesc.MultiSampleQuality) {
          g_msTarget[ms] = nullptr;

          if (FAILED(g_device->CreateRenderTarget(dw, dh, D3DFMT_A8R8G8B8, depthDesc.MultiSampleType, depthDesc.MultiSampleQuality, FALSE, &g_msTarget[ms], nullptr)))
            return str::format("its ", dw, "x", dh, " multisampled target (", int(depthDesc.MultiSampleType), " samples) could not be made");

          msDesc = D3DSURFACE_DESC { };
          msDesc.Width = dw;
          msDesc.Height = dh;
          msDesc.MultiSampleType = depthDesc.MultiSampleType;
          msDesc.MultiSampleQuality = depthDesc.MultiSampleQuality;
          Logger::info(str::format(scope ? "VR: Thermal scope: a " : "VR: Thermal heat: a ", int(depthDesc.MultiSampleType), "-sample ", dw, "x", dh,
            " target made (the scene's depth is multisampled", scope ? str::format("; ", uint64_t(dw) * dh * 4 * uint32_t(depthDesc.MultiSampleType) / 1024 / 1024,
            " MB, kept while the marking is on)") : std::string(")")));
        }

        drawSurface = g_msTarget[ms];
      } else {
        drawSurface = maskSurface;
      }

      // the capsules in clip space
      g_vertices.clear();
      drawn = 0;

      for (const Segment& s : segments)
        addSegment(s, at, right, up, forward, l, r, t, b, n, f, drawn, scope);

      uint32_t q = g_qNext;
      bool timed = g_qStart[q] != nullptr && g_qEnd[q] != nullptr && !g_qPending[q];

      if (timed) {
        if (!g_qTicks && g_qFreq != nullptr)
          g_qFreq->Issue(D3DISSUE_END);

        g_qStart[q]->Issue(D3DISSUE_END);
      }

      g_state->Capture();
      g_device->SetRenderTarget(0, drawSurface.ptr());
      g_device->SetDepthStencilSurface(depth.ptr());
      g_device->SetViewport(&port);
      g_device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);

      if (!g_vertices.empty()) {
        g_device->SetRenderState(D3DRS_ZENABLE, TRUE);
        g_device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        g_device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        g_device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        g_device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        g_device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        g_device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        g_device->SetRenderState(D3DRS_CLIPPING, TRUE);
        g_device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        g_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        g_device->SetRenderState(D3DRS_DEPTHBIAS, 0);
        g_device->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
        g_device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        g_device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        g_device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_MAX);
        g_device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        g_device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
        g_device->SetVertexDeclaration(g_decl.ptr());
        g_device->SetVertexShader(g_vs.ptr());
        g_device->SetPixelShader(g_ps.ptr());
        g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(g_vertices.size() / 3), g_vertices.data(), sizeof(Vertex));
      }

      // a multisampled target resolved into the mask
      bool resolved = drawSurface.ptr() == maskSurface.ptr() || SUCCEEDED(g_device->StretchRect(drawSurface.ptr(), scope ? &sq : nullptr, maskSurface.ptr(), nullptr, D3DTEXF_NONE));

      // the scope's square in its mask (the whole mask when resolved; else the square of the drawn target)
      if (scope)
        g_scopeMaskRect = multi ? RECT { 0, 0, LONG(w), LONG(h) } : sq;

      g_device->SetRenderTarget(0, target0.ptr());
      g_device->SetDepthStencilSurface(depth.ptr());
      g_device->SetViewport(&viewport);
      g_state->Apply();

      if (timed) {
        g_qEnd[q]->Issue(D3DISSUE_END);
        g_qPending[q] = true;
        g_qTag[q] = scope ? 1 : 0;
        g_qNext = (q + 1) % Queries;
      }

      if (!resolved)
        return "the multisampled target could not be resolved into the mask";

      return std::string();
    }

    std::string countsText(const Counts& n) {
      return str::format("actors ", n.actors, " (skeletons ", n.withBones, ", bounds ", n.withBound, "): hot ", n.hot, ", cooling ", n.cooling,
        ", cold ", n.cold, "; vehicles ", n.vehicles, ": hot (moving) ", n.vehiclesHot, ", cooling ", n.vehiclesCooling, ", cold ", n.vehiclesCold,
        ", the player's own ride left out ", n.ownRide, "; fires ", n.fires, "; not actors (projectiles) left out ", n.notActors);
    }

    std::string scanText() {
      std::string text = str::format("the cells' scan (every 0.5 s): ", g_scans, " scans, last ", g_scanCells, " cells / ", g_scanRefs,
        " references -> Drivables vehicles ", g_scanVehicles, " (", g_vehicleForms.size(), " forms known), fires ", g_scanFires,
        " (made in the game, left out ", g_scanFiresSpawned, ")",
        ", CPU ", g_scans ? g_scanMs / double(g_scans) : 0.0, " ms a scan (most ", g_scanMsMost, ")");
      g_scanMs = 0.0;
      g_scanMsMost = 0.0;
      g_scans = 0;
      return text;
    }

    const char* scopeModeName(uint32_t mode) {
      return mode == 1 ? "GREEN MARKS (night vision, the Drivables look)" : mode == 2 ? "THERMAL white hot with the marks" : "off";
    }

  }


  void vrThermalHeatConfigure(bool enabled, float coolSeconds) {
    g_enabled = enabled;
    g_coolSeconds = std::clamp(coolSeconds, 1.0f, 600.0f);
    Logger::info(enabled ? str::format("VR: Thermal heat: d3d9.vrVertibirdThermalBodies on: living actors drawn hot in the thermal view, the dead cooling over ",
                                       g_coolSeconds, " s (d3d9.vrVertibirdThermalCoolSeconds)")
                         : std::string("VR: Thermal heat: d3d9.vrVertibirdThermalBodies off: the thermal view by the picture's brightness only"));
  }


  void vrThermalHeatConfigureMore(bool vehicles, bool fires) {
    g_vehiclesOn = vehicles;
    g_firesOn = fires;
    Logger::info(str::format("VR: Thermal heat: vehicles ", vehicles ? "on" : "off", " (d3d9.vrThermalVehicles: New Vegas Drivables' vehicles and our own cars, ",
      "hot while moving, cooling once stopped, the player's own ride left out), fires ", fires ? "on" : "off",
      " (d3d9.vrThermalFires: the mod's fire names) in the thermal views' and the scopes' masks"));
  }


  void vrThermalHeatSetDevice(IDirect3DDevice9* device) {
    if (device != g_device) {
      g_vs = nullptr;
      g_ps = nullptr;
      g_decl = nullptr;
      g_state = nullptr;

      for (uint32_t i = 0; i < 3; i++) {
        g_mask[i] = nullptr;
        g_maskDesc[i] = D3DSURFACE_DESC { };
      }

      for (uint32_t i = 0; i < 2; i++) {
        g_msTarget[i] = nullptr;
        g_msDesc[i] = D3DSURFACE_DESC { };
      }

      g_scopeMask = nullptr;
      g_scopePs = nullptr;
      g_scopePsFailed = false;

      for (uint32_t i = 0; i < Queries; i++) {
        g_qStart[i] = nullptr;
        g_qEnd[i] = nullptr;
        g_qPending[i] = false;
      }

      g_qFreq = nullptr;
      g_qTicks = 0;
      g_failed = false;
    }

    g_device = device;
  }


  void vrThermalHeatFrame(bool on) {
    auto now = std::chrono::steady_clock::now();
    float dt = std::clamp(std::chrono::duration<float>(now - g_clockWas).count(), 0.0f, 0.25f);
    g_clockWas = now;
    g_clock += dt;
    g_frame++;
    g_on = on && g_enabled;

    if (g_on) {
      g_offFor = 0.0f;
    } else {
      g_offFor += dt;

      // the masks (two eye-sized targets, a multisampled one with MSAA) let go 5 s after the view goes off
      if (g_offFor > 5.0f)
        release("the thermal view off for 5 s");
    }

    // 05/12: the scope's: kept while the marking is on (made once, not per sighting: the coordinator, the session's memory), let go 5 s
    // after it is turned off; its line every 5 s while it is used
    bool scopeUsed = g_clock - g_scopeUsedAt < 5.0f;

    if (!scopeUsed && g_scopeMode == 0 && g_binoMode == 0)
      releaseScope("the scope's marking off");

    if (scopeUsed) {
      g_scopeSaidIn -= dt;

      if (g_scopeSaidIn <= 0.0f) {
        g_scopeSaidIn = 5.0f;
        Logger::info(str::format("VR: Thermal scope: ", vrScopeBinocularActive() ? "the BINOCULARS' glass, " : "", scopeModeName(glassMode()), ": ", g_scopePasses, " masks drawn, ", g_scopeFails,
          " failed in the last 5 s; inside the scope's view (its last mask): ", countsText(g_scopeCounts), "; out of its view ", g_scopeCounts.outOfView,
          "; capsules ", g_scopeSegments.size(), ", drawn ", g_scopeDrawnSegments, "; GPU ", g_gpuCount[1] ? g_gpuMs[1] / double(g_gpuCount[1]) : 0.0,
          " ms a mask (", g_gpuCount[1], " timed); the glass laid with the mask ", g_scopeGlassMasked, " times, without it (the eye's picture magnified: ",
          "no mask) ", g_scopeGlassPlain, " times", g_maskDesc[2].Width ? str::format("; mask ", g_maskDesc[2].Width, "x", g_maskDesc[2].Height, " -> ",
          ScopeMaskSize, "x", ScopeMaskSize) : std::string(), "; capsules left out (5 s): the camera inside ", g_scopeRejected[RejectNear],
          ", crossing the near plane ", g_scopeRejected[RejectBehind], ", the player ",
          g_scopeCounts.player, g_scopeLargestText.empty() ? std::string("; none drawn") : str::format("; the largest drawn: ", g_scopeLargestText),
          g_on ? std::string() : "; " + scanText()));
        g_scopePasses = g_scopeFails = g_scopeGlassMasked = g_scopeGlassPlain = 0;
        g_scopeRejected[RejectNear] = g_scopeRejected[RejectBehind] = 0;
        g_scopeLargest = 0.0f;
        g_scopeLargestText.clear();
        g_gpuMs[1] = 0.0;
        g_gpuCount[1] = 0;
      }
    } else {
      g_scopeSaidIn = 5.0f;
    }

    if (g_device)
      readTimes();
  }


  void vrThermalHeatPass(uint32_t eye, const VrGameCameraState& camera) {
    if (!g_on || eye > 1 || !g_device || !prepare())
      return;

    VrVector3 at = { camera.translation[0], camera.translation[1], camera.translation[2] };

    // the actors (and 05/12: the vehicles and fires) once a frame (both eyes see the same)
    if (g_gathered != g_frame) {
      g_gathered = g_frame;
      g_segments.clear();
      g_counts = Counts();
      gatherActors(at, nullptr, 250.0f * VrGameUnitsPerMetre, g_segments, g_counts);
      gatherWarm(at, nullptr, 400.0f * VrGameUnitsPerMetre, g_segments, g_counts);
    }

    std::string why = drawMask(eye, camera, g_segments, g_drawnSegments);

    if (!why.empty()) {
      g_passFails++;

      if (g_lastFail != why) {
        g_lastFail = why;
        Logger::warn(str::format("VR: Thermal heat: eye ", eye, ": ", why, ": no warm bodies in this eye"));
      }

      return;
    }

    g_maskFrame[eye] = g_frame;
    g_passes++;
  }


  IDirect3DTexture9* vrThermalHeatTexture(uint32_t eye) {
    return eye <= 1 && g_on && g_maskFrame[eye] == g_frame ? g_mask[eye].ptr() : nullptr;
  }


  void vrThermalHeatLog() {
    if (!g_enabled) {
      Logger::info("VR: Thermal heat: off (d3d9.vrVertibirdThermalBodies False): the picture's brightness only");
      return;
    }

    Logger::info(str::format("VR: Thermal heat: source: the high process list's actors projected into each eye (their 'Bip01' skeletons as capsules, ",
      "else their world bound) depth-tested against the eye's scene; within 250 m (vehicles 400 m): ", countsText(g_counts), "; capsules ", g_segments.size(),
      ", in the last eye ", g_drawnSegments, "; masks drawn ", g_passes, ", failed ", g_passFails, " in the last 5 s; GPU ",
      g_gpuCount[0] ? g_gpuMs[0] / double(g_gpuCount[0]) : 0.0, " ms per eye (", g_gpuCount[0], " timed)",
      g_maskDesc[0].Width ? str::format("; mask ", g_maskDesc[0].Width, "x", g_maskDesc[0].Height,
      g_msTarget[0] != nullptr ? str::format(", drawn ", int(g_msDesc[0].MultiSampleType), "-sample and resolved") : std::string()) : std::string(),
      "; ", scanText()));
    g_gpuMs[0] = 0.0;
    g_gpuCount[0] = 0;
    g_passes = 0;
    g_passFails = 0;
  }


  void vrThermalScopeSetMode(uint32_t mode, const char* by) {
    mode = std::min(mode, 2u);

    if (mode != g_scopeMode || !by)
      Logger::info(str::format("VR: Thermal scope: the scopes' marking ", scopeModeName(mode), " (", by ? by : "the VR options at the start",
        "; drawn on the scope's glass only, its own view's actors and vehicles inside it)"));

    g_scopeMode = mode;
  }


  void vrThermalBinocularSetMode(uint32_t mode, const char* by) {
    mode = std::min(mode, 2u);

    if (mode != g_binoMode || !by)
      Logger::info(str::format("VR: Thermal scope: the binoculars' marking ", scopeModeName(mode), " (", by ? by : "the VR options at the start",
        "; drawn on the binoculars' glass only, raised to the eyes or with the left trigger)"));

    g_binoMode = mode;
  }


  uint32_t vrThermalScopeMode() {
    return glassMode();
  }


  void vrThermalScopePass(const VrGameCameraState& camera, const RECT& source) {
    if (glassMode() == 0 || !g_device || !prepare())
      return;

    g_scopeUsedAt = g_clock;
    VrVector3 at = { camera.translation[0], camera.translation[1], camera.translation[2] };
    Cone cone;
    cone.at      = at;
    cone.forward = { camera.rotation[0], camera.rotation[3], camera.rotation[6] };
    cone.up      = { camera.rotation[1], camera.rotation[4], camera.rotation[7] };
    cone.right   = { camera.rotation[2], camera.rotation[5], camera.rotation[8] };
    cone.l = camera.frustum[0];
    cone.r = camera.frustum[1];
    cone.t = camera.frustum[2];
    cone.b = camera.frustum[3];

    // the proof the pass's camera is the scope's own view's (its first passes)
    if (g_scopeCameraSaid < 3) {
      g_scopeCameraSaid++;
      VrVector3 scopeAt, scopeForward;

      if (vrScopeOwnViewCamera(scopeAt, scopeForward)) {
        float cosine = std::clamp(vrDot(unit(scopeForward, cone.forward), cone.forward), -1.0f, 1.0f);
        Logger::info(str::format("VR: Thermal scope: the pass's camera ", vrLength(scopeAt - at) / VrGameUnitsPerMetre * 100.0f, " cm and ",
          std::acos(cosine) * 57.29578f, " degrees from the scope's own view camera; its view ", std::atan(cone.r) * 57.29578f * 2.0f, " x ",
          std::atan(cone.t) * 57.29578f * 2.0f, " degrees; the kept square ", source.left, ",", source.top, " ", source.right - source.left, "x",
          source.bottom - source.top));
      } else {
        Logger::info("VR: Thermal scope: the scope's own view camera is not known this frame");
      }
    }

    g_scopeSegments.clear();
    g_scopeCounts = Counts();
    gatherActors(at, &cone, 600.0f * VrGameUnitsPerMetre, g_scopeSegments, g_scopeCounts);
    gatherWarm(at, &cone, 600.0f * VrGameUnitsPerMetre, g_scopeSegments, g_scopeCounts);

    auto fail = [&] (const std::string& why) {
      g_scopeFails++;

      if (g_scopeLastFail != why) {
        g_scopeLastFail = why;
        Logger::warn(str::format("VR: Thermal scope: ", why, ": no marks on the glass"));
      }
    };

    std::string why = drawMask(2, camera, g_scopeSegments, g_scopeDrawnSegments, &source);

    if (!why.empty())
      return fail(why);

    if (g_scopeMask == nullptr && FAILED(g_device->CreateTexture(ScopeMaskSize, ScopeMaskSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
        D3DPOOL_DEFAULT, &g_scopeMask, nullptr))) {
      g_scopeMask = nullptr;
      return fail("its kept square could not be made");
    }

    // the same square the scope's picture was kept from, made smaller
    Com<IDirect3DSurface9> full, kept;
    RECT square = g_scopeMaskRect;

    if (square.right - square.left < 16 || square.bottom - square.top < 16)
      return fail("the kept square is outside its mask");

    if (FAILED(g_mask[2]->GetSurfaceLevel(0, &full)) || FAILED(g_scopeMask->GetSurfaceLevel(0, &kept))
     || FAILED(g_device->StretchRect(full.ptr(), &square, kept.ptr(), nullptr, D3DTEXF_LINEAR)))
      return fail("its square could not be kept");

    g_scopeMaskAt = g_clock;
    g_scopePasses++;
  }


  bool vrThermalScopeBegin(bool own, float alpha) {
    const uint32_t mode = glassMode();

    if (mode == 0 || !g_device || g_scopePsFailed)
      return false;

    if (g_scopePs == nullptr) {
      Com<ThermalHeatBlob> code;

      if (!compile(ScopePsSource, "ps_2_0", code) || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &g_scopePs))) {
        g_scopePs = nullptr;
        g_scopePsFailed = true;
        Logger::warn("VR: Thermal scope: the glass's marking shader (ps_2_0) could not be made: the scopes as before");
        return false;
      }

      Logger::info("VR: Thermal scope: the glass's marking shader made");
    }

    // its mask: the scope's own view only (the eye's picture magnified has no mask of its own), made within the last 0.25 s
    bool masked = own && g_scopeMask != nullptr && g_clock - g_scopeMaskAt < 0.25f;
    (masked ? g_scopeGlassMasked : g_scopeGlassPlain)++;
    g_scopeUsedAt = g_clock;

    const float p[4] = { float(mode), 0.5f + 0.5f * std::sin(g_clock * 4.712389f), std::clamp(alpha, 0.0f, 1.0f), masked ? 1.0f : 0.0f };
    const float q[4] = { 2.0f / float(ScopeMaskSize), 2.0f / float(ScopeMaskSize), 0.85f, 0.0f };
    g_device->SetPixelShader(g_scopePs.ptr());
    g_device->SetPixelShaderConstantF(0, p, 1);
    g_device->SetPixelShaderConstantF(1, q, 1);
    g_device->SetPixelShaderConstantF(2, MarkColour, 1);
    g_device->SetTexture(1, masked ? g_scopeMask.ptr() : nullptr);
    g_device->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    g_device->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    g_device->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    g_device->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    g_device->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    g_device->SetSamplerState(1, D3DSAMP_SRGBTEXTURE, FALSE);
    return true;
  }


  void vrThermalScopeEnd() {
    if (!g_device)
      return;

    g_device->SetPixelShader(nullptr);
    g_device->SetTexture(1, nullptr);
  }

}
