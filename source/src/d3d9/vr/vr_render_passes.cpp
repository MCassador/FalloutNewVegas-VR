#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_lens_mask.h"
#include "vr_occlusion_culling.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include <cstring>

#include "vr_render_passes.h"
#include "vr_mask_diag.h"
#include "vr_stats.h"   // 05/12 round 5 (perf-0512): the game's part's spike for 'VR: Event hitch'
#include "vr_perf_probe.h"
#include "vr_pipboy_glass.h"
#include "vr_pipboy_remote.h"
#include "vr_device_probe.h"
#include "vr_body.h"
#include "vr_hdr_scrub.h"
#include "vr_wounds.h"
#include "vr_body_map.h"
#include "vr_scope.h"
#include "vr_game_nodes.h"
#include "vr_math.h"
#include "vr_fsr2.h"
#include "vr_actor_mask.h"   // 05/12 round 3
#include "vr_gpu_pass.h"   // 10/12 (gpupass1012, measure only)
#include "vr_second_eye_replay.h"   // 10/12 (replay1012)
#include "vr_thermal_heat.h"   // 04/12 later: the thermal view's warm bodies, each eye
#include "vr_yaw_warp.h"   // 10/12 (yawwarp2-1012): the world's depth for the repeated slots' warp

namespace dxvk {
  void vrMuzzleFlashLightToWorld();
  // 16/11 (user: lower the shadows ONLY in PvP; d3d9.vrPvpShadows "off" / "low" / "on"): while vrPvpPerf is on in a PvP
  // session the actors' roots are culled during the shadow pass (the BT trick of d3d9.vrTitanNoShadow for all: a light
  // whose caster is culled is culled itself and faded out, nothing stale drawn). "off": every actor; "low": all but the
  // PvpShadowKeep nearest to the player. Outside PvP nothing changes (the approved 1024 / filter 1)
  namespace {
    int               g_pvpShadowMode = 1;      // 0 on (unchanged), 1 off, 2 low
    std::atomic<bool> g_pvpShadowsOn { false };
    constexpr uint32_t PvpShadowKeep = 2;
    constexpr uint32_t PvpShadowMost = 256;
    // the shadow pass's own time (left eye's draw), per window, for the before/after lines
    double   g_shadowWindowMs = 0.0, g_shadowWindowPeak = 0.0;
    uint32_t g_shadowWindowPasses = 0, g_shadowWindowCulled = 0;

    const char* pvpShadowName(int mode) {
      return mode == 1 ? "off" : mode == 2 ? "low" : "on";
    }

    void shadowWindowLog(const char* why) {
      if (!g_shadowWindowPasses)
        return;
      Logger::info(str::format("VR: Sombras: ", why, ": passe de sombras ", g_shadowWindowMs / g_shadowWindowPasses, " ms em media, pico ",
        g_shadowWindowPeak, " ms, em ", g_shadowWindowPasses, " passes; atores sem sombra ", g_shadowWindowCulled / g_shadowWindowPasses,
        " por passe (PvP ", g_pvpShadowsOn.load() ? pvpShadowName(g_pvpShadowMode) : "fora", ")"));
      g_shadowWindowMs = g_shadowWindowPeak = 0.0;
      g_shadowWindowPasses = g_shadowWindowCulled = 0;
    }
  }

  void vrRenderPvpShadowsConfigure(const std::string& mode) {
    g_pvpShadowMode = mode == "on" || mode == "normal" ? 0 : mode == "low" ? 2 : 1;
    Logger::info(str::format("VR: Sombras no PvP: ", pvpShadowName(g_pvpShadowMode), " (d3d9.vrPvpShadows; fora do PvP sem mudanca)"));
  }

  void vrRenderPvpShadows(bool on) {
    on = on && g_pvpShadowMode != 0;
    if (on == g_pvpShadowsOn.load())
      return;
    shadowWindowLog(on ? "antes do PvP" : "no PvP");
    g_pvpShadowsOn = on;
    Logger::info(str::format("VR: Sombras no PvP: ", on ? str::format("reduzidas (", pvpShadowName(g_pvpShadowMode), ")") : std::string("de volta ao normal")));
  }

  // 13/11: d3d9.vrTitanNoShadow (vr_weapon_hand.cpp)
  uint32_t vrTitanShadowRoots(uint8_t** roots, uint32_t max);
  void vrTitanShadowPassDone(double ms, uint32_t culled);
}

namespace dxvk {

  bool g_vrKeepWorldDepth = false;

  // d3d9_device.cpp: FSR 3.1's soft alpha-tested edges
  extern float g_vrSoftAlpha;
  extern bool  g_vrSoftAlphaNow;

  // 06/11: d3d9.vrComfortEffects
  bool g_vrComfortEffects = true;

  // 05/11: each pass's time this frame, both eyes (the slow frames' log, vr_stereo_renderer.cpp)
  double g_vrPassFrameMs[8] = { };

  namespace {
    // 28/10: d3d9.vrFirstPersonDepth
    bool g_firstPersonDepth = true;
    bool g_loggedKeep       = false;
  }

  namespace {

    using ClearFn = void (__fastcall*)(void* renderer, void* unused, const void* rect, uint32_t flags);
    using PassFn  = uintptr_t (__fastcall*)(void* main, void* unused);
    using Pass4Fn = uintptr_t (__fastcall*)(void* main, void* unused,
      uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);

    // Stereo frames covered by each logged window
    constexpr uint32_t WindowFrames = 900;

    VrRenderPasses* g_renderPasses = nullptr;

    template<typename Fn>
    Fn game(uintptr_t address) {
      return reinterpret_cast<Fn>(address);
    }

    std::string fixed(double value) {
      std::ostringstream stream;
      stream << std::fixed << std::setprecision(2) << value;
      return stream.str();
    }

    // 06/12 round 16 (perf-0512): Main::UpdateOffscreenInterface (0x00871A50) timed inside DrawWorld_UpdateOffscreenBuffers (0x00871290)
    constexpr uintptr_t UpdateOffscreenInterface = 0x00871A50;
    double   g_offscreenUiMs = 0.0, g_offscreenUiMost = 0.0;
    uint32_t g_offscreenUiCalls = 0;
    double   g_offscreenOursMs = 0.0, g_offscreenOursMost = 0.0;   // 06/12 round 18: our work in the same hook

    void __fastcall offscreenUiHook(void* self, void* unused) {
      (void) unused;
      auto from = std::chrono::high_resolution_clock::now();
      reinterpret_cast<void (__fastcall*)(void*, void*)>(UpdateOffscreenInterface)(self, nullptr);
      double ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - from).count();
      g_offscreenUiMs += ms;
      g_offscreenUiMost = std::max(g_offscreenUiMost, ms);
      g_offscreenUiCalls++;
    }

    bool redirect(uintptr_t site, uintptr_t target, const void* hook, const char* name) {
      if (VrGameMemory::redirectCall(site, target, hook))
        return true;

      Logger::info(str::format("VR: The ", name, " call of the world render was not found, it is not timed per eye"));
      return false;
    }

    // The update passes also step the render threads' stages, which only
    // take effect with multithreaded rendering. Skipping a pass then would
    // leave the other thread waiting for those stages.
    bool multiThreadedRendering() {
      return *reinterpret_cast<const uint8_t*>(VrGame::MultiThreadedRendering) != 0;
    }

    template<typename T>
    T read(uintptr_t address) {
      return *reinterpret_cast<const T*>(address);
    }

    // Shadow lights of the world scene, far above iActorShadowCount
    constexpr uint32_t MaxShadowLights = 256;

    // Each shadow light keeps its shadow box's planes in the clip space of
    // the eye that first drew shadowed geometry; drawing the shadow maps is
    // what makes the next eye compute them again. When the right eye skips
    // that pass, the flag is cleared here instead, or the right eye would
    // cut its shadows with the left eye's planes.
    void forgetShadowClipPlanes() {
      auto node = read<uintptr_t>(VrGame::ShadowSceneNodes);

      if (!node)
        return;

      auto item = read<uintptr_t>(node + VrGame::ShadowSceneNodeShadowLightsOffset);

      for (uint32_t i = 0; item && i < MaxShadowLights; i++) {
        auto light = read<uintptr_t>(item + VrGame::ShadowListItemLightOffset);

        if (light)
          *reinterpret_cast<uint8_t*>(light + VrGame::ShadowLightClipPlanesReadyOffset) = 0;

        item = read<uintptr_t>(item + VrGame::ShadowListItemNextOffset);
      }
    }

  }


  namespace {

    // 18/11 (FPS held by the game's thread; C:\src\fnv-re\fps-cpu-decomp.md): Main::DrawWorld_DrawScene (0x00873200), on its
    // single-threaded path (bMTRendering off), culls the world scene into the accumulator with BSShaderUtil::AccumulateScene,
    // then draws it with RenderScenePreResolveDepth and RenderScenePostResolveDepth (all __cdecl, three arguments)
    constexpr uintptr_t SceneCullCallSite     = 0x0087415B;
    constexpr uintptr_t SceneDrawPreCallSite  = 0x00874180;
    constexpr uintptr_t SceneDrawPostCallSite = 0x008741DB;
    constexpr uintptr_t AccumulateSceneFn     = 0x00B6BEE0;
    constexpr uintptr_t RenderScenePreFn      = 0x00B6BA20;
    constexpr uintptr_t RenderScenePostFn     = 0x00B6B930;

    // BSCullingProcess +0xC4: its accumulator. BSCullingProcess::AppendVirtual (0x00C4F1D0) hands each visible geometry to
    // the accumulator's RegisterObject (+0x98 of its table, __thiscall, NiGeometry*, returns bool); BSCullingProcess::Process
    // (0x00C4F070) first calls StartAccumulating (+0x8C, the camera only: RenderScenePreResolveDepth calls it again)
    constexpr uintptr_t CullerAccumulator  = 0xC4;
    constexpr uint32_t  RegisterObjectSlot = 0x98 / 4;
    constexpr uint32_t  TableCopySlots     = 64;
    // NiRefObject: the count at +4, DeleteThis the second entry of the table
    constexpr uintptr_t RefCountOffset     = 4;

    using SceneCullFn = void (__cdecl*)(void* camera, void* scene, void* culler);
    using SceneDrawFn = void (__cdecl*)(void* camera, void* accumulator, uint32_t spu);
    using RegisterFn  = bool (__fastcall*)(void* accumulator, void* unused, void* geometry);
    using DeleteFn    = void (__fastcall*)(void* object, void* unused);

    // d3d9.vrCullOnce: what the left eye registered (each object held by a reference until the right eye drew it)
    struct CullRecord {
      std::vector<uint8_t*> objects;
      void*            scene       = nullptr;
      void*            culler      = nullptr;
      void*            accumulator = nullptr;
      uint64_t         frame       = 0;
      VrGameCameraPose pose       = { };
      double           leftMs      = 0.0;
      bool             ready       = false;
      bool             singlePass  = false;   // 24/11: made by d3d9.vrSinglePass's walk
    };

    CullRecord g_cull;
    uint64_t   g_cullFrame     = 0;
    bool       g_cullLeftSeen  = false;
    bool       g_cullRightSeen = false;
    void*      g_recordingAcc  = nullptr;
    uint32_t   g_registerDepth = 0;
    RegisterFn g_register      = nullptr;
    uintptr_t  g_tableCopy[1 + TableCopySlots] = { };
    const uintptr_t* g_tableCopied = nullptr;

    // The "VR: Perf:" window (the frames of the render profile's)
    struct PerfWindow {
      double   cullMs[2] = { }, drawMs[2] = { };
      double   replayLeftMs = 0.0, replayMs = 0.0;
      uint64_t replayedObjects = 0;
      uint32_t replays = 0;
      uint32_t noView = 0, notWorldCamera = 0, leftAway = 0, rightAway = 0, noRecord = 0, noTable = 0;
    };

    PerfWindow g_perf;

    bool __fastcall recordRegister(void* accumulator, void* unused, void* geometry) {
      g_registerDepth++;
      bool registered = g_register(accumulator, nullptr, geometry);
      g_registerDepth--;

      // Only the objects the culling handed in: one registered by another's registration is registered again by it
      if (registered && geometry && g_registerDepth == 0 && accumulator == g_recordingAcc) {
        auto object = static_cast<uint8_t*>(geometry);
        __atomic_add_fetch(reinterpret_cast<int32_t*>(object + RefCountOffset), 1, __ATOMIC_SEQ_CST);
        g_cull.objects.push_back(object);
      }

      return registered;
    }

    void releaseCullRecord() {
      for (uint8_t* object : g_cull.objects) {
        if (__atomic_sub_fetch(reinterpret_cast<int32_t*>(object + RefCountOffset), 1, __ATOMIC_SEQ_CST) == 0)
          (*reinterpret_cast<DeleteFn* const*>(object))[1](object, nullptr);
      }

      g_cull.objects.clear();
      g_cull.ready = false;
    }

    // The accumulator given a copy of its table with RegisterObject recorded (its own put back right after the culling)
    bool recordWith(void* accumulator) {
      auto table = *reinterpret_cast<const uintptr_t* const*>(accumulator);

      if (table != g_tableCopied) {
        if (!table || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(table - 1), sizeof(g_tableCopy)))
          return false;

        std::memcpy(g_tableCopy, table - 1, sizeof(g_tableCopy));
        g_register = reinterpret_cast<RegisterFn>(table[RegisterObjectSlot]);
        g_tableCopy[1 + RegisterObjectSlot] = reinterpret_cast<uintptr_t>(&recordRegister);
        g_tableCopied = table;
      }

      *reinterpret_cast<const uintptr_t**>(accumulator) = &g_tableCopy[1];
      return true;
    }

    // The eye drawn from about the head: the view of both eyes holds it (not the aircraft's, the Titan's, a seat's camera)
    bool eyeAtView(const VrGameCameraState& eye, const VrGameCameraPose& view) {
      const float most = 0.15f * VrGameUnitsPerMetre;
      float dx = eye.translation[0] - view.position.x;
      float dy = eye.translation[1] - view.position.y;
      float dz = eye.translation[2] - view.position.z;
      float facing = eye.rotation[0] * view.forward.x + eye.rotation[3] * view.forward.y + eye.rotation[6] * view.forward.z;
      return dx * dx + dy * dy + dz * dz < most * most && facing > 0.95f;
    }

  }


  namespace {

    // 24/11 (user: "a first single-pass test", separate and switchable; d3d9.vrSinglePass, off by default, flipped live by the VR
    // menu's Tests row): the world scene's culling walk (BSShaderUtil::AccumulateScene 0x00B6BEE0 -> BSCullingProcess::Process
    // 0x00C4F070 -> the scene's Cull / OnVisible) done ONCE a frame, by the left eye, and its list registered again by the right eye
    // (the cull-once machinery above). Unlike d3d9.vrCullOnce, the left eye walks with its OWN camera (fades, billboards, LODs and the
    // accumulator's sorting all its own, as without the key): only the culler's six frustum planes come from a camera holding both
    // eyes' view volumes. Process calls NiCullingProcess::SetFrustum (0x00A694A0, at 0x00C4F0C1): it copies the camera's frustum (7
    // dwords to culler +0x10) and builds the planes (culler +0x2C, active mask +0x8C = 0x3F) from the camera's world transform
    // (+0x68); that one call is made with the combined camera in place, the left eye's camera put back and its frustum copied back
    // to +0x10 right after it. The combined camera: the left eye's axes, behind the eyes' midpoint by (half the eyes' gap) / (the
    // widest tangent of that side), its tangents, near and far grown to hold the 8 corners of both eyes' view volumes (the right
    // eye's from last frame's place relative to the left), with a margin over the floats the game builds its planes with, then
    // checked corner by corner; at the right eye its ACTUAL camera's 8 corners are checked again, or the right eye culls as usual.
    // Both view volumes inside the planes = every object either eye's own planes keep is kept (an extra one lies outside that eye's
    // view volume: clipped by the GPU, no pixel). A fading actor's group (BSFadeNode::OnVisible: RenderBound ..
    // DispatchBatchRenderer 0x00B63090, called at 0x00B4E9F7) is not a RegisterObject: a walk with one lets the right eye cull as usual.
    constexpr uintptr_t CullerSetFrustumCallSite = 0x00C4F0C1;
    constexpr uintptr_t CullerSetFrustumFn       = 0x00A694A0;
    constexpr uintptr_t CullerCameraOffset       = 0x0C;
    constexpr uintptr_t CullerFrustumCopy        = 0x10;
    constexpr size_t    CullerFrustumBytes       = 7 * sizeof(uint32_t);
    constexpr uintptr_t FadeDispatchCallSite     = 0x00B4E9F7;
    constexpr uintptr_t FadeDispatchFn           = 0x00B63090;

    using SetFrustumFn = void (__fastcall*)(void* culler, void* unused, const void* frustum);
    using DispatchFn   = void (__fastcall*)(void* accumulator, void* unused);

    std::atomic<bool> g_singlePass { false };
    bool              g_singlePassHooks = false;

    // A camera in doubles: rotation (row-major, columns forward, up, right, as VrGameCamera::apply writes them), place, frustum
    // (left, right, top, bottom as tangents; near, far)
    struct SpCamera {
      double rot[9] = { };
      double pos[3] = { };
      double fr[6]  = { };
    };

    SpCamera spFrom(const VrGameCameraState& s) {
      SpCamera c;
      for (uint32_t i = 0; i < 9; i++) c.rot[i] = s.rotation[i];
      for (uint32_t i = 0; i < 3; i++) c.pos[i] = s.translation[i];
      for (uint32_t i = 0; i < 6; i++) c.fr[i]  = s.frustum[i];
      return c;
    }

    // World component k of the camera's axis a (0 forward, 1 up, 2 right)
    inline double spAxis(const SpCamera& c, uint32_t a, uint32_t k) {
      return c.rot[k * 3 + a];
    }

    // A world point in the camera's frame: forward, up, right
    void spLocal(const SpCamera& c, const double p[3], double out[3]) {
      const double d[3] = { p[0] - c.pos[0], p[1] - c.pos[1], p[2] - c.pos[2] };

      for (uint32_t a = 0; a < 3; a++)
        out[a] = spAxis(c, a, 0) * d[0] + spAxis(c, a, 1) * d[1] + spAxis(c, a, 2) * d[2];
    }

    // The 8 corners of the camera's view volume, in the world
    void spCorners(const SpCamera& c, double out[8][3]) {
      uint32_t n = 0;

      for (uint32_t z = 0; z < 2; z++) {
        double depth = c.fr[4 + z];

        for (uint32_t h = 0; h < 2; h++) {
          double side = (h ? c.fr[1] : c.fr[0]) * depth;

          for (uint32_t v = 0; v < 2; v++) {
            double up = (v ? c.fr[2] : c.fr[3]) * depth;

            for (uint32_t k = 0; k < 3; k++)
              out[n][k] = c.pos[k] + spAxis(c, 0, k) * depth + spAxis(c, 1, k) * up + spAxis(c, 2, k) * side;

            n++;
          }
        }
      }
    }

    bool spInside(const SpCamera& c, const double p[3]) {
      double l[3];
      spLocal(c, p, l);
      double f = l[0];
      return f >= c.fr[4] && f <= c.fr[5]
          && l[2] >= c.fr[0] * f && l[2] <= c.fr[1] * f
          && l[1] >= c.fr[3] * f && l[1] <= c.fr[2] * f;
    }

    // The inner camera's whole view volume inside the outer's (both convex: its 8 corners inside)
    bool spHolds(const SpCamera& outer, const SpCamera& inner) {
      double corners[8][3];
      spCorners(inner, corners);

      for (const auto& p : corners) {
        if (!spInside(outer, p))
          return false;
      }

      return true;
    }

    // The right eye's axes (columns, in the left eye's frame), place (in the left eye's frame) and frustum, from the last frame
    struct SpRelative {
      bool   valid = false;
      double rot[9] = { };
      double pos[3] = { };
      double fr[6]  = { };
    };

    SpRelative g_spRel;
    SpCamera   g_spLeft;
    uint64_t   g_spLeftFrame = ~0ull;

    // 10/12 (replay1012): a camera for the second-eye replay
    VrRepCamera spRep(const SpCamera& s) {
      VrRepCamera c;
      std::memcpy(c.rot, s.rot, sizeof(c.rot));
      std::memcpy(c.pos, s.pos, sizeof(c.pos));
      std::memcpy(c.fr,  s.fr,  sizeof(c.fr));
      return c;
    }

    // Each eye's own camera at its first culling of a frame
    void spNoteEye(uint32_t eye, const VrGameCameraState& state, uint64_t frame) {
      if (eye == 0) {
        g_spLeft      = spFrom(state);
        g_spLeftFrame = frame;
        return;
      }

      if (eye != 1 || g_spLeftFrame != frame)
        return;

      SpCamera r = spFrom(state);
      SpRelative rel;

      for (uint32_t a = 0; a < 3; a++) {
        for (uint32_t b = 0; b < 3; b++)
          rel.rot[b * 3 + a] = spAxis(g_spLeft, b, 0) * spAxis(r, a, 0) + spAxis(g_spLeft, b, 1) * spAxis(r, a, 1) + spAxis(g_spLeft, b, 2) * spAxis(r, a, 2);
      }

      spLocal(g_spLeft, r.pos, rel.pos);

      for (uint32_t i = 0; i < 6; i++)
        rel.fr[i] = r.fr[i];

      double gap = std::sqrt(rel.pos[0] * rel.pos[0] + rel.pos[1] * rel.pos[1] + rel.pos[2] * rel.pos[2]);
      rel.valid = gap < 0.2 * VrGameUnitsPerMetre && r.fr[4] > 0.0 && r.fr[5] > r.fr[4];
      g_spRel = rel;
    }

    // The right eye now, from the left eye now and last frame's place of the right relative to the left
    SpCamera spRightFrom(const SpCamera& l, const SpRelative& rel) {
      SpCamera r;

      for (uint32_t a = 0; a < 3; a++) {
        for (uint32_t k = 0; k < 3; k++)
          r.rot[k * 3 + a] = spAxis(l, 0, k) * rel.rot[a] + spAxis(l, 1, k) * rel.rot[3 + a] + spAxis(l, 2, k) * rel.rot[6 + a];
      }

      for (uint32_t k = 0; k < 3; k++)
        r.pos[k] = l.pos[k] + spAxis(l, 0, k) * rel.pos[0] + spAxis(l, 1, k) * rel.pos[1] + spAxis(l, 2, k) * rel.pos[2];

      for (uint32_t i = 0; i < 6; i++)
        r.fr[i] = rel.fr[i];

      return r;
    }

    // The camera of the left eye's culling planes (nullptr), or why there is none
    const char* spCombine(const SpCamera& l, const SpCamera& r, SpCamera& c) {
      double o[3];
      spLocal(l, r.pos, o);

      double right = std::max(l.fr[1], r.fr[1]), left = std::min(l.fr[0], r.fr[0]);
      double top = std::max(l.fr[2], r.fr[2]), bottom = std::min(l.fr[3], r.fr[3]);

      if (!(right > 0.05 && left < -0.05 && top > 0.05 && bottom < -0.05))
        return "a frustum not around its axis";

      double back = std::max(std::fabs(o[2]) * 0.5 / std::min(right, -left), std::fabs(o[1]) * 0.5 / std::min(top, -bottom))
                  + std::fabs(o[0]) * 0.5;

      for (uint32_t i = 0; i < 9; i++)
        c.rot[i] = double(float(l.rot[i]));

      for (uint32_t k = 0; k < 3; k++)
        c.pos[k] = double(float((l.pos[k] + r.pos[k]) * 0.5 - spAxis(l, 0, k) * back));

      double corners[16][3];
      spCorners(l, corners);
      spCorners(r, corners + 8);

      double tr = -1e30, tl = 1e30, tt = -1e30, tb = 1e30, nearest = 1e30, farthest = 0.0;

      for (const auto& p : corners) {
        double q[3];
        spLocal(c, p, q);

        if (!(q[0] > 0.0))
          return "an eye's corner behind the combined view";

        tr = std::max(tr, q[2] / q[0]);
        tl = std::min(tl, q[2] / q[0]);
        tt = std::max(tt, q[1] / q[0]);
        tb = std::min(tb, q[1] / q[0]);
        nearest  = std::min(nearest, q[0]);
        farthest = std::max(farthest, q[0]);
      }

      // Margins over the floats the game builds its planes with: 0.05 units across at the nearest corner, 1e-4 of each tangent
      double grow = 0.05 / nearest;
      c.fr[0] = double(float(tl - grow - 1e-4 * std::fabs(tl)));
      c.fr[1] = double(float(tr + grow + 1e-4 * std::fabs(tr)));
      c.fr[2] = double(float(tt + grow + 1e-4 * std::fabs(tt)));
      c.fr[3] = double(float(tb - grow - 1e-4 * std::fabs(tb)));
      c.fr[4] = double(float(std::max(nearest * 0.999 - 0.05, nearest * 0.5)));
      c.fr[5] = double(float(farthest * 1.0001 + 1.0));

      if (c.fr[1] - c.fr[0] > 12.0 || c.fr[2] - c.fr[3] > 12.0)
        return "the combined view too wide";

      if (!spHolds(c, l))
        return "the left eye not inside the combined view";

      if (!spHolds(c, r))
        return "the right eye not inside the combined view";

      return nullptr;
    }

    VrGameCameraPose spPose(const SpCamera& c) {
      VrGameCameraPose p;
      p.forward  = VrVector3 { float(c.rot[0]), float(c.rot[3]), float(c.rot[6]) };
      p.up       = VrVector3 { float(c.rot[1]), float(c.rot[4]), float(c.rot[7]) };
      p.right    = VrVector3 { float(c.rot[2]), float(c.rot[5]), float(c.rot[8]) };
      p.position = VrVector3 { float(c.pos[0]), float(c.pos[1]), float(c.pos[2]) };
      return p;
    }

    // The left eye's walk in single pass
    struct SpWalk {
      bool          active    = false;
      void*         culler    = nullptr;
      VrGameCamera* camera    = nullptr;
      SpCamera      combined;
      bool          planesSet = false;
      uint32_t      grouped   = 0;
    };

    SpWalk   g_spWalk;
    SpCamera g_spCombined;   // this frame's planes' camera, checked again against the right eye's own

    // Process's SetFrustum call: in the left eye's single-pass walk, the planes built with the combined camera in place
    void __fastcall spSetFrustumHook(void* culler, void* unused, const void* frustum) {
      auto original = reinterpret_cast<SetFrustumFn>(CullerSetFrustumFn);
      uint8_t* camera = culler ? *reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(culler) + CullerCameraOffset) : nullptr;

      if (!g_spWalk.active || g_spWalk.planesSet || culler != g_spWalk.culler || !g_spWalk.camera
       || !g_spWalk.camera->isCamera(camera) || frustum != camera + VrGame::CameraFrustum) {
        original(culler, nullptr, frustum);
        return;
      }

      const SpCamera& c = g_spWalk.combined;
      VrGameCameraState own = g_spWalk.camera->save();
      VrGameFrustum planes;
      planes.left   = float(c.fr[0]);
      planes.right  = float(c.fr[1]);
      planes.top    = float(c.fr[2]);
      planes.bottom = float(c.fr[3]);

      g_spWalk.camera->apply(spPose(c), planes);
      g_spWalk.camera->setDepthRange(float(c.fr[4]), float(c.fr[5]));
      original(culler, nullptr, frustum);
      g_spWalk.camera->restore(own);

      // The walk keeps the left eye's own frustum (only the planes are the combined view's)
      std::memcpy(static_cast<uint8_t*>(culler) + CullerFrustumCopy, camera + VrGame::CameraFrustum, CullerFrustumBytes);
      g_spWalk.planesSet = true;
    }

    // BSFadeNode::OnVisible's DispatchBatchRenderer: a fading actor's group in the walk
    void __fastcall spFadeDispatchHook(void* accumulator, void* unused) {
      if (g_spWalk.active)
        g_spWalk.grouped++;

      reinterpret_cast<DispatchFn>(FadeDispatchFn)(accumulator, nullptr);
    }


    // 25/11 (user: "the sky's brightness is wrong, in ONE eye only"; the VR menu's "Passe unico" off fixes it): NiBillboardNode is turned
    // to the camera only in the culling walk (OnVisible 0x00A7E610 -> RotateToCamera 0x00A7DE40, whose only caller it is; the table
    // entry 0x0102C018 = NiBillboardNode's table 0x0102BF44 + 0xD4, the only table holding it), and each eye's DrawWorld_Init (and our
    // sky anchor) moves and updates the sky's roots (0x011DEB34, child 0 of the world's shadow scene node; 0x011DEDA4, child 1), an
    // update giving a billboard back its unturned transform (NiBillboardNode::UpdateDownwardPass = NiNode's). The sun's disc and glare
    // are NiBillboardNodes (Sun's init, mode 2): with the right eye's walk left out they were drawn unturned in it. So the left walk's
    // billboards are recorded in walk order (held by a reference) and the right eye turns each to its own camera (RotateToCamera also
    // updates their children) before registering the shared list: what its own walk would have done to them
    constexpr uintptr_t BillboardOnVisibleSlot = 0x0102C018;
    constexpr uintptr_t BillboardOnVisibleFn   = 0x00A7E610;
    constexpr uintptr_t BillboardRotateFn      = 0x00A7DE40;
    constexpr size_t    BillboardMost          = 4096;

    using BillboardVisibleFn = void (__fastcall*)(void* node, void* unused, void* culler);
    using BillboardTurnFn    = void (__fastcall*)(void* node, void* unused, const void* camera);

    bool      g_spBillboards        = true;    // d3d9.vrSinglePassBillboards
    bool      g_spBillboardHook     = false;
    uintptr_t g_billboardOnVisible  = BillboardOnVisibleFn;
    bool      g_spBillboardOverflow = false;
    std::vector<uint8_t*> g_spBillboardNodes;

    void __fastcall spBillboardOnVisibleHook(void* node, void* unused, void* culler) {
      if (g_spWalk.active && culler == g_spWalk.culler && node) {
        if (g_spBillboardNodes.size() < BillboardMost) {
          auto object = static_cast<uint8_t*>(node);
          __atomic_add_fetch(reinterpret_cast<int32_t*>(object + RefCountOffset), 1, __ATOMIC_SEQ_CST);
          g_spBillboardNodes.push_back(object);
        } else {
          g_spBillboardOverflow = true;
        }
      }

      reinterpret_cast<BillboardVisibleFn>(g_billboardOnVisible)(node, nullptr, culler);
    }

    void spReleaseBillboards() {
      for (uint8_t* object : g_spBillboardNodes) {
        if (__atomic_sub_fetch(reinterpret_cast<int32_t*>(object + RefCountOffset), 1, __ATOMIC_SEQ_CST) == 0)
          (*reinterpret_cast<DeleteFn* const*>(object))[1](object, nullptr);
      }

      g_spBillboardNodes.clear();
      g_spBillboardOverflow = false;
    }

    // Why a frame's walk was not shared
    enum SpReason : uint32_t {
      SpNoView, SpNotWorld, SpNoRight, SpNoCombined, SpNoTable, SpNoPlanes, SpGrouped, SpRightOutside, SpMultiThreaded,
      SpNoBillboards, SpReasonCount
    };

    const char* const SpReasonNames[SpReasonCount] = {
      "no world camera", "not the world camera", "no right eye yet", "no combined view", "the accumulator's table",
      "the planes not set", "a fading actor's group", "the right eye outside the combined view", "multithreaded rendering",
      "the billboards not recorded (their hook missing, or over 4096)",
    };

    // 5 s of frames, logged as "VR: Single pass ..." (on or off: the same numbers for the A/B)
    struct SpWindow {
      double   eyeMs[2]  = { };
      double   cullMs[2] = { };
      double   drawMs[2] = { };
      // 24/11: the eye's timed passes summed (shadows, water, scene, first person, image space) and the parts of the rest
      double   passMs[2] = { };
      double   partMs[2][uint32_t(VrEyePart::Count)] = { };
      // 24/11: passes over d3d9.vrPassSpikeMs, by pass (0 = the rest of an eye), both eyes
      uint32_t spikes[8] = { };
      double   replayMs = 0.0, replayLeftMs = 0.0, frameMs = 0.0, widthRatio = 0.0;
      uint64_t objects = 0, billboards = 0;
      uint32_t frames = 0, replays = 0, widths = 0;
      uint32_t reasons[SpReasonCount] = { };
      std::string combinedWhy;
      std::chrono::steady_clock::time_point start, lastFrame;
      bool     started = false, on = false;
    };

    SpWindow g_spWin;

    // 24/11: the eye being drawn (0, 1; NoEye outside, or the scope's own view) and its thread, for vrEyePartTicks
    uint32_t g_spEye       = ~0u;
    DWORD    g_spEyeThread = 0;
    // 24/11 (d3d9.vrPassSpikeMs): this eye's parts so far
    double   g_eyePartMs[uint32_t(VrEyePart::Count)] = { };

    void spWindowLog(const char* why) {
      SpWindow& w = g_spWin;

      if (!w.frames)
        return;

      double n = w.frames;
      double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - w.start).count();
      std::string reasons;

      for (uint32_t i = 0; i < SpReasonCount; i++) {
        if (w.reasons[i])
          reasons += str::format(reasons.empty() ? "" : ", ", SpReasonNames[i], " ", w.reasons[i],
            i == SpNoCombined && !w.combinedWhy.empty() ? str::format(" (", w.combinedWhy, ")") : std::string());
      }

      std::string tail = w.on
        ? str::format("the right eye's walk of the world replaced in ", w.replays, " of ", w.frames, " frames (",
            w.replays ? w.objects / w.replays : 0, " objects each, registered in ", fixed(w.replays ? w.replayMs / w.replays : 0.0),
            " ms; the left eye's walk for both ", fixed(w.replays ? w.replayLeftMs / w.replays : 0.0), " ms; planes ",
            fixed(w.widths ? w.widthRatio / w.widths : 0.0), "x the left eye's width; ", w.replays ? w.billboards / w.replays : 0,
            " billboards each turned to the right eye", g_spBillboards ? "" : ", d3d9.vrSinglePassBillboards OFF: none turned", ")",
            reasons.empty() ? std::string() : str::format("; culled as usual: ", reasons))
        : str::format("the right eye's culling (", fixed(w.cullMs[1] / n), " ms a frame) is what it would replace");

      Logger::info(str::format("VR: Single pass ", w.on ? "ON" : "off", " (d3d9.vrSinglePass", why, "): ", fixed(secs), " s, ",
        w.frames, " frames, ", fixed(w.frameMs / n), " ms a frame (", fixed(secs > 0.0 ? n / secs : 0.0),
        " fps); CPU ms a frame, left | right eye: whole eye ", fixed(w.eyeMs[0] / n), " | ", fixed(w.eyeMs[1] / n), " (both ",
        fixed((w.eyeMs[0] + w.eyeMs[1]) / n), "), scene culling ", fixed(w.cullMs[0] / n), " | ", fixed(w.cullMs[1] / n),
        ", scene drawing ", fixed(w.drawMs[0] / n), " | ", fixed(w.drawMs[1] / n), "; ", tail));

      // 24/11: the rest of each eye (the whole eye minus its timed passes), part by part; "other" = the game's own Swap and DrawWorld
      // steps around them (DrawWorld_Init, V.A.T.S. query, render targets, Interface::DrawHUDMenu3D, garbage, ...), not timed one by one
      static const char* const PartNames[uint32_t(VrEyePart::Count)] = {
        "interface cull", "eye capture", "head HUD drawn", "hand HUD drawn", "menu drawn", "the game's interface (no layer of ours)", "present" };
      double rest[2];
      std::string parts;

      for (uint32_t e = 0; e < 2; e++) {
        rest[e] = w.eyeMs[e] - w.passMs[e];
      }

      double known[2] = { };

      for (uint32_t p = 0; p < uint32_t(VrEyePart::Count); p++) {
        known[0] += w.partMs[0][p];
        known[1] += w.partMs[1][p];
        parts += str::format(", ", PartNames[p], " ", fixed(w.partMs[0][p] / n), " | ", fixed(w.partMs[1][p] / n));
      }

      Logger::info(str::format("VR: Single pass: the rest of the eye, CPU ms a frame, left | right: ", fixed(rest[0] / n), " | ",
        fixed(rest[1] / n), " (whole eye ", fixed(w.eyeMs[0] / n), " | ", fixed(w.eyeMs[1] / n), " minus the passes ", fixed(w.passMs[0] / n),
        " | ", fixed(w.passMs[1] / n), ")", parts, ", other (the game's own steps) ", fixed((rest[0] - known[0]) / n), " | ",
        fixed((rest[1] - known[1]) / n), "; spikes (d3d9.vrPassSpikeMs): shadow maps ", w.spikes[1], ", water ", w.spikes[2], ", scene ",
        w.spikes[3], ", first person ", w.spikes[4], ", image space ", w.spikes[5], ", the rest of an eye ", w.spikes[0], ", the game's part ", w.spikes[6]));
    }

    void spWindowFrame() {
      auto now = std::chrono::steady_clock::now();
      SpWindow& w = g_spWin;
      bool on = g_singlePass.load() && g_singlePassHooks;

      if (w.started && on != w.on) {
        spWindowLog(", just switched");
        w.started = false;
      }

      if (!w.started) {
        w = SpWindow();
        w.started = true;
        w.on = on;
        w.start = w.lastFrame = now;
        return;
      }

      w.frames++;
      w.frameMs += std::chrono::duration<double, std::milli>(now - w.lastFrame).count();
      w.lastFrame = now;

      if (now - w.start >= std::chrono::seconds(5)) {
        spWindowLog("");
        w = SpWindow();
        w.started = true;
        w.on = on;
        w.start = w.lastFrame = now;
      }
    }

  }


  // 25/11: the scene's culling (0x0087415B) and opaque (0x00874180) calls are ours: occlusion culling calls in from them
  bool g_sceneHookedForOcclusion = false;

  bool vrRenderPassesSceneHooked() {
    return g_sceneHookedForOcclusion;
  }


  void vrSinglePassSet(bool on, const char* by) {
    if (on && !g_singlePassHooks) {
      Logger::warn(str::format("VR: Single pass asked by ", by, " but NOT available (its calls were not found): the eyes cull as before"));
      on = false;
    }

    bool was = g_singlePass.exchange(on);
    static bool told = false;

    if (was != on || !told) {
      told = true;
      Logger::info(str::format("VR: Single pass ", on ? "ON" : "off", " by ", by, on
        ? ": the world's culling walked once a frame by the left eye (its own camera; the planes of a view holding both eyes) and its list registered by the right eye"
        : ": each eye walks the world's culling, as the game does"));
    }
  }


  bool vrSinglePassOn() {
    return g_singlePass.load();
  }


  void vrSinglePassBillboardsConfigure(bool on) {
    g_spBillboards = on;
  }


  void vrEyePartTicks(VrEyePart part, int64_t ticks) {
    uint32_t eye = g_spEye;

    if (eye > 1 || uint32_t(part) >= uint32_t(VrEyePart::Count) || GetCurrentThreadId() != g_spEyeThread)
      return;

    static const double msPerTick = [] {
      LARGE_INTEGER frequency;
      QueryPerformanceFrequency(&frequency);
      return 1000.0 / double(frequency.QuadPart);
    } ();

    g_spWin.partMs[eye][uint32_t(part)] += double(ticks) * msPerTick;
    g_eyePartMs[uint32_t(part)] += double(ticks) * msPerTick;
  }


  namespace {

    // 24/11 (user: stable 72 fps; the 22:21 log's left eye: shadow maps longest 10.01 ms against 0.02 on average, image space 5.76 / 0.28,
    // water 3.89 / 0.21, scene 4.29 / 1.68; the old per-pass line only fired over 25 ms and "Slow frame" over a 28 ms frame, capped at
    // 300 lines and reached): every eye pass over d3d9.vrPassSpikeMs logged with what happened inside it, so the cause is read, not guessed
    float    g_spikeMs      = 3.0f;
    // 05/12 (perf-0512, d3d9.vrSpikeRestNoPresent): the rest of an eye judged without the present's frame-latency wait (the GPU's)
    bool     g_spikeRestNoPresent = true;
    uint32_t g_spikeLogs    = 0;
    constexpr uint32_t SpikeLogMost = 1500;
    double   g_cyclesPerMs  = 0.0;   // the game's thread computing all along (the passes under the mark, averaged)
    std::chrono::steady_clock::time_point g_sessionStart = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point g_lastFrameEnd;
    double   g_lastFrameGapMs = 0.0;  // the stereo frame before this one: from its end to the end before it
    uint64_t g_framesSinceGap = 0;    // stereo frames since one more than 100 ms after the last (a menu, a loading screen)
    double   g_eyePassMs   = 0.0;     // this eye's timed passes so far

    using K32MemoryInfoFn = BOOL (WINAPI*)(HANDLE, void*, DWORD);

    struct SpikeMark {
      ULONG64   cycles = 0;
      ULONGLONG reads  = 0, readBytes = 0;
      DWORD     faults = 0;
    };

    // PROCESS_MEMORY_COUNTERS's first two fields (cb, PageFaultCount)
    DWORD pageFaults() {
      static K32MemoryInfoFn info = reinterpret_cast<K32MemoryInfoFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo")));
      DWORD counters[18] = { };
      counters[0] = sizeof(counters);
      return info && info(GetCurrentProcess(), counters, sizeof(counters)) ? counters[1] : 0;
    }

    SpikeMark spikeMark() {
      SpikeMark m;

      if (g_spikeMs <= 0.0f)
        return m;

      QueryThreadCycleTime(GetCurrentThread(), &m.cycles);
      IO_COUNTERS io = { };

      if (GetProcessIoCounters(GetCurrentProcess(), &io)) {
        m.reads     = io.ReadOperationCount;
        m.readBytes = io.ReadTransferCount;
      }

      m.faults = pageFaults();
      return m;
    }

    const char* passName(uint32_t pass) {
      static const char* const Names[] = { "the rest of the eye", "shadow maps", "water", "scene", "first person", "image space" };
      return pass < std::size(Names) ? Names[pass] : "?";
    }

    // The world's shadow lights now: listed, in view, geometries in their lists, clip planes ready
    // 06/12 round 15 (perf-0512): the shadow lights and those in view (Stats draw)
    void shadowLightCounts(uint32_t& count, uint32_t& inView);

    std::string shadowLightsText() {
      if (!VrGameMemory::readable(VrGame::ShadowSceneNodes, 4))
        return "no shadow scene";

      uintptr_t node = read<uintptr_t>(VrGame::ShadowSceneNodes);

      if (!node || !VrGameMemory::readable(node + VrGame::ShadowSceneNodeShadowLightsOffset, 4))
        return "no shadow scene";

      uintptr_t item = read<uintptr_t>(node + VrGame::ShadowSceneNodeShadowLightsOffset);
      uint32_t count = 0, inView = 0, geometries = 0, ready = 0;

      for (uint32_t i = 0; item && i < MaxShadowLights && VrGameMemory::readable(item, 12); i++) {
        uintptr_t light = read<uintptr_t>(item + VrGame::ShadowListItemLightOffset);

        if (light && VrGameMemory::readable(light, 0x20C)) {
          count++;
          inView     += read<uint16_t>(light + 0x110) != 0xFF ? 1 : 0;
          geometries += read<uint32_t>(light + 0xE8);
          ready      += read<uint8_t>(light + 0x208) ? 1 : 0;
        }

        item = read<uintptr_t>(item + VrGame::ShadowListItemNextOffset);
      }

      return str::format("shadow lights ", count, " (", inView, " in view, ", geometries, " geometries in their lists, clip planes ready ", ready, ")");
    }


    void shadowLightCounts(uint32_t& count, uint32_t& inView) {
      count = inView = 0;

      if (!VrGameMemory::readable(VrGame::ShadowSceneNodes, 4))
        return;

      uintptr_t node = read<uintptr_t>(VrGame::ShadowSceneNodes);

      if (!node || !VrGameMemory::readable(node + VrGame::ShadowSceneNodeShadowLightsOffset, 4))
        return;

      uintptr_t item = read<uintptr_t>(node + VrGame::ShadowSceneNodeShadowLightsOffset);

      for (uint32_t i = 0; item && i < MaxShadowLights && VrGameMemory::readable(item, 12); i++) {
        uintptr_t light = read<uintptr_t>(item + VrGame::ShadowListItemLightOffset);

        if (light && VrGameMemory::readable(light, 0x20C)) {
          count++;
          inView += read<uint16_t>(light + 0x110) != 0xFF ? 1 : 0;
        }

        item = read<uintptr_t>(item + VrGame::ShadowListItemNextOffset);
      }
    }

    // A pass (or the rest of an eye: pass 0) over the mark: logged with its context; under it, the busy reference learns
    void notePassTime(uint32_t pass, uint32_t eye, double ms, const SpikeMark& at, const uint32_t counts[3], const double times[3],
                      const std::string& extra) {
      if (g_spikeMs <= 0.0f || eye > 1 || (!at.cycles && pass))
        return;

      ULONG64 cycles = 0;
      QueryThreadCycleTime(GetCurrentThread(), &cycles);
      double used = at.cycles && cycles > at.cycles ? double(cycles - at.cycles) : 0.0;

      if (ms < g_spikeMs) {
        if (pass && ms > 0.3 && used > 0.0) {
          double rate = used / ms;
          g_cyclesPerMs = g_cyclesPerMs > 0.0 ? std::max(g_cyclesPerMs * 0.999, rate) : rate;
        }
        return;
      }

      g_spWin.spikes[pass < 8 ? pass : 0]++;

      // 25/11: the steady 3-4 ms ones used up the 1500 lines before a flight: 8 ms and over up to 3000 lines, under it the first 300
      static uint32_t bigLogs = 0;
      bool big = ms >= 8.0;
      uint32_t& logs = big ? bigLogs : g_spikeLogs;
      const uint32_t most = big ? 3000u : 300u;

      if (logs >= most)
        return;

      logs++;
      SpikeMark now = spikeMark();
      double busy = g_cyclesPerMs > 0.0 && used > 0.0 ? 100.0 * used / ms / g_cyclesPerMs : -1.0;
      double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_sessionStart).count();

      Logger::info(str::format("VR: Spike: ", passName(pass), " (", eye ? "right" : "left", " eye) ", fixed(ms), " ms, stereo frame ", g_cullFrame,
        " at ", fixed(secs), " s; in it: ", counts ? str::format("made ", g_vrProbeCount[0] - counts[0], " textures in ", fixed(g_vrProbeMs[0] - times[0]),
        " ms, read back ", g_vrProbeCount[1] - counts[1], " pictures in ", fixed(g_vrProbeMs[1] - times[1]), " ms, made ",
        g_vrProbeCount[2] - counts[2], " shaders in ", fixed(g_vrProbeMs[2] - times[2]), " ms, ") : std::string(),
        "the game's thread busy ", busy < 0.0 ? std::string("?") : str::format(int(busy + 0.5), " %"), ", ", now.reads - at.reads, " file reads (",
        (now.readBytes - at.readBytes) / 1024, " KB), ", now.faults - at.faults, " page faults; the frame before ", fixed(g_lastFrameGapMs),
        " ms, ", g_framesSinceGap, " frames since a gap over 100 ms", extra.empty() ? std::string() : "; " + extra,
        logs == most ? (big ? " (the last line of the spikes over 8 ms; the 5 s line keeps counting)" : " (the last line of the spikes under 8 ms; the 5 s line keeps counting)") : ""));
    }

  }


  void vrPassSpikeConfigure(float ms) {
    g_spikeMs = std::max(0.0f, ms);
    Logger::info(g_spikeMs > 0.0f
      ? str::format("VR: Spike: every eye pass over ", g_spikeMs, " ms logged with what happened in it (d3d9.vrPassSpikeMs; 0 = off), at most ", SpikeLogMost, " lines")
      : std::string("VR: Spike: the per-pass spike lines are off (d3d9.vrPassSpikeMs 0)"));
  }


  void vrSpikeRestNoPresentConfigure(bool on) {
    g_spikeRestNoPresent = on;
    Logger::info(on ? "VR: Spike: the rest of an eye is a spike without the present's wait for the GPU (d3d9.vrSpikeRestNoPresent True; the wait in the 5 s line's 'present')"
                    : "VR: Spike: the rest of an eye is a spike with the present's wait, as before (d3d9.vrSpikeRestNoPresent False)");
  }


  uint64_t vrStereoFrameNumber() {
    return g_cullFrame;
  }


  namespace {

    // 25/11 (the flight's stutters): the game's part between our frames
    SpikeMark g_eyeMark;
    SpikeMark g_gameMark;
    bool      g_gameMarked = false;
    uint32_t  g_gameCell   = 0;
    float     g_gamePos[3] = { };
    float     g_lastPos[3] = { };
    bool      g_hasLastPos = false;
    double    g_gameUsual  = 0.0;
    uint32_t  g_gameLogs   = 0;
    std::chrono::steady_clock::time_point g_gameAt, g_lastPosAt;

    bool playerPlace(uint32_t& cell, float place[3]) {
      cell = 0;

      if (!VrGameMemory::readable(VrGame::Player, 4))
        return false;

      uintptr_t player = read<uintptr_t>(VrGame::Player);

      if (!player || !VrGameMemory::readable(player + VrGame::RefLocation, 12) || !VrGameMemory::readable(player + 0x40, 4))
        return false;

      for (uint32_t i = 0; i < 3; i++)
        place[i] = read<float>(player + VrGame::RefLocation + 4 * i);

      uintptr_t parent = read<uintptr_t>(player + 0x40);

      if (parent && VrGameMemory::readable(parent + VrGame::FormId, 4))
        cell = read<uint32_t>(parent + VrGame::FormId);

      return true;
    }

  }


  bool vrAircraftPiloting();      // vr_aircraft.cpp
  bool vrAircraftCockpitView();   // vr_aircraft.cpp


  void vrGamePartBegin() {
    g_gameMarked = false;

    if (g_spikeMs <= 0.0f)
      return;

    g_gameMark = spikeMark();
    g_gameAt   = std::chrono::steady_clock::now();
    playerPlace(g_gameCell, g_gamePos);
    vrPerfOutsideMark();
    g_gameMarked = true;
  }


  void vrGamePartEnd(double ms) {
    if (!g_gameMarked)
      return;

    g_gameMarked = false;

    if (ms <= 0.0)
      return;

    bool spike = g_gameUsual > 0.0 && ms >= std::max(8.0, g_gameUsual + 5.0);

    if (!spike) {
      g_gameUsual = g_gameUsual > 0.0 ? g_gameUsual + (ms - g_gameUsual) * 0.02 : ms;
      return;
    }

    g_spWin.spikes[6]++;

    if (g_gameLogs >= 2000)
      return;

    g_gameLogs++;
    SpikeMark now = spikeMark();
    ULONG64 cycles = now.cycles;
    double used = g_gameMark.cycles && cycles > g_gameMark.cycles ? double(cycles - g_gameMark.cycles) : 0.0;
    double busy = g_cyclesPerMs > 0.0 && used > 0.0 ? 100.0 * used / ms / g_cyclesPerMs : -1.0;

    uint32_t cell = 0;
    float place[3] = { };
    bool known = playerPlace(cell, place);
    auto at = std::chrono::steady_clock::now();
    double moved = known ? std::sqrt(double(place[0] - g_gamePos[0]) * (place[0] - g_gamePos[0]) + double(place[1] - g_gamePos[1]) * (place[1] - g_gamePos[1])
      + double(place[2] - g_gamePos[2]) * (place[2] - g_gamePos[2])) / VrGameUnitsPerMetre : 0.0;
    double speed = 0.0;

    if (known && g_hasLastPos) {
      double dt = std::chrono::duration<double>(at - g_lastPosAt).count();
      double d = std::sqrt(double(place[0] - g_lastPos[0]) * (place[0] - g_lastPos[0]) + double(place[1] - g_lastPos[1]) * (place[1] - g_lastPos[1]));
      speed = dt > 0.0 && dt < 5.0 ? d / VrGameUnitsPerMetre / dt : 0.0;
    }

    if (known) {
      std::copy(place, place + 3, g_lastPos);
      g_lastPosAt = at;
      g_hasLastPos = true;
    }

    bool flying = vrAircraftPiloting();
    std::string steps = vrPerfOutsideTop(4);
    // 05/12 round 5 (perf-0512): the same facts for this frame's 'VR: Event hitch' (block=game: which part of the game's)
    vrStatsGameSpike(uint32_t(now.reads - g_gameMark.reads), uint32_t((now.readBytes - g_gameMark.readBytes) / 1024),
      uint32_t(now.faults - g_gameMark.faults), busy < 0.0 ? -1 : int32_t(busy + 0.5), known && cell != g_gameCell, vrPerfOutsideTop(1));
    double secs = std::chrono::duration<double>(at - g_sessionStart).count();

    Logger::info(str::format("VR: Spike: the game's part (OnIdle: AI, physics, scripts, loading) ", fixed(ms), " ms (usual ", fixed(g_gameUsual),
      "), stereo frame ", g_cullFrame, " at ", fixed(secs), " s; in it: the game's thread busy ", busy < 0.0 ? std::string("?") : str::format(int(busy + 0.5), " %"),
      ", ", now.reads - g_gameMark.reads, " file reads (", (now.readBytes - g_gameMark.readBytes) / 1024, " KB), ", now.faults - g_gameMark.faults,
      " page faults; the player's cell ", str::format(std::hex, g_gameCell), cell != g_gameCell ? str::format(" -> ", std::hex, cell, std::dec, " (CHANGED)") : std::string(" (same)"),
      ", moved ", fixed(moved), " m in it, ", fixed(speed), " m/s horizontally since the last line; ",
      flying ? (vrAircraftCockpitView() ? "flying the airplane, cockpit view" : "flying the airplane, chase (third person) view") : "not flying an airplane",
      steps.empty() ? std::string("; the main loop's steps not timed (d3d9.vrPerfProbes False)") : "; the biggest steps in it: " + steps,
      g_gameLogs == 2000 ? " (the last game's-part spike line)" : ""));
  }


  // 06/12 round 16 (perf-0512): the offscreen interface's time since the last call (consumed by 'VR: Stats draw')
  void vrOffscreenUiTake(double& ms, double& most, uint32_t& calls) {
    ms = g_offscreenUiMs;
    most = g_offscreenUiMost;
    calls = g_offscreenUiCalls;
    g_offscreenUiMs = g_offscreenUiMost = 0.0;
    g_offscreenUiCalls = 0;
  }


  // 06/12 round 18 (perf-0512): from our console screen's hook at 0x008719F8
  void vrOffscreenUiNote(double gameMs, double oursMs) {
    g_offscreenUiMs += gameMs;
    g_offscreenUiMost = std::max(g_offscreenUiMost, gameMs);
    g_offscreenUiCalls++;
    g_offscreenOursMs += oursMs;
    g_offscreenOursMost = std::max(g_offscreenOursMost, oursMs);
  }


  void vrOffscreenOursTake(double& ms, double& most) {
    ms = g_offscreenOursMs;
    most = g_offscreenOursMost;
    g_offscreenOursMs = g_offscreenOursMost = 0.0;
  }


  // 06/12 (perf, sombras card): the busy reference of the spike lines, for other slow-call lines (vr_pipboy_always_on.cpp); 0 = not learnt yet
  double vrGameThreadCyclesPerMs() {
    return g_cyclesPerMs;
  }


  // 06/12 round 15 (perf-0512)
  void vrShadowLightCounts(uint32_t& count, uint32_t& inView) {
    shadowLightCounts(count, inView);
  }


  VrRenderPasses::VrRenderPasses(const VrRenderPassConfig& config, ViewFn view)
  : m_config(config), m_view(std::move(view)), m_profile(WindowFrames) { }


  VrRenderPasses::~VrRenderPasses() {
    // The redirected calls stay in place and fall through to the game's functions
    g_renderPasses = nullptr;
  }


  std::unique_ptr<VrRenderPasses> VrRenderPasses::install(const VrRenderPassConfig& config, ViewFn view) {
    if (g_renderPasses || !VrGameMemory::readable(VrGame::MultiThreadedRendering, 1))
      return nullptr;

    VrRenderPassConfig used = config;

    redirect(VrGame::WaterPassCallSite, VrGame::DrawWorldUpdateWater,
      reinterpret_cast<const void*>(&VrRenderPasses::waterHook), "water reflection");
    used.shareShadows = redirect(VrGame::ShadowPassCallSite, VrGame::DrawWorldShadows,
      reinterpret_cast<const void*>(&VrRenderPasses::shadowsHook), "shadow map") && used.shareShadows;

    redirect(VrGame::ScenePassCallSite, VrGame::DrawWorldDrawScene,
      reinterpret_cast<const void*>(&VrRenderPasses::sceneHook), "scene");
    redirect(VrGame::FirstPersonPassCallSite, VrGame::DrawWorldFirstPerson,
      reinterpret_cast<const void*>(&VrRenderPasses::firstPersonHook), "first-person");
    redirect(VrGame::ImageSpacePassCallSite, VrGame::DrawWorldImageSpace,
      reinterpret_cast<const void*>(&VrRenderPasses::imageSpaceHook), "image space");

    // 06/12 round 18 (perf-0512): the call at 0x008719F8 is our VrConsoleScreen's hook already (the round-16 byte scan found 0 sites):
    // timed inside that hook (vr_console_screen.cpp -> vrOffscreenUiNote)
    Logger::info("VR: Offscreen pass: Main::UpdateOffscreenInterface timed inside our console screen's hook at 0x008719F8 ('VR: Stats draw' offscreen_ui_ms: the game's call; offscreen_ours_ms: our Pip-Boy / menu capture / console work there)");

    if (used.handsDepthTest) {
      used.handsDepthTest = VrGameMemory::redirectCall(VrGame::FirstPersonDepthClearSite,
        VrGame::RendererClearBuffer, reinterpret_cast<const void*>(&VrRenderPasses::firstPersonClearHook));

      Logger::info(used.handsDepthTest
        ? "VR: The hands and the weapon are hidden by the world in front of them"
        : "VR: The depth clear of the first-person render was not found, the hands are drawn over the world");
    }

    // 18/11: the scene pass's culling and drawing timed per eye; the culling call also does d3d9.vrCullOnce
    {
      bool culled = VrGameMemory::redirectCall(SceneCullCallSite, AccumulateSceneFn,
        reinterpret_cast<const void*>(&VrRenderPasses::sceneCullHook));
      bool pre = VrGameMemory::redirectCall(SceneDrawPreCallSite, RenderScenePreFn,
        reinterpret_cast<const void*>(&VrRenderPasses::sceneDrawPreHook));
      bool post = VrGameMemory::redirectCall(SceneDrawPostCallSite, RenderScenePostFn,
        reinterpret_cast<const void*>(&VrRenderPasses::sceneDrawPostHook));
      used.cullOnce = used.cullOnce && culled;
      // 25/11: d3d9.vrOcclusionCulling (upstream v1.0 port) works inside these two calls
      g_sceneHookedForOcclusion = culled && pre;

      Logger::info(str::format("VR: Perf: the world scene's culling ", culled ? "and" : "NOT found (another plugin's hook?);",
        " its drawing ", pre && post ? "timed per eye" : "NOT found", "; cull once for both eyes ",
        used.cullOnce ? "ON (d3d9.vrCullOnce: the left eye culls for the view of both, the right eye draws its list)"
                      : config.cullOnce ? "off (its call was not found)" : "off (d3d9.vrCullOnce False)"));

      // 24/11: d3d9.vrSinglePass (off by default; the VR menu's Tests row flips it live): the culler's planes call and the fading
      // groups' dispatch, both passing straight through until a single-pass walk runs
      bool planes = VrGameMemory::redirectCall(CullerSetFrustumCallSite, CullerSetFrustumFn,
        reinterpret_cast<const void*>(&spSetFrustumHook));
      bool groups = planes && VrGameMemory::redirectCall(FadeDispatchCallSite, FadeDispatchFn,
        reinterpret_cast<const void*>(&spFadeDispatchHook));
      g_singlePassHooks = culled && planes && groups;

      // 25/11: NiBillboardNode::OnVisible's table entry (the sky's billboards in the right eye)
      uintptr_t billboardBefore = 0;
      g_spBillboardHook = VrGameMemory::redirectVirtualChained(BillboardOnVisibleSlot, BillboardOnVisibleFn,
        reinterpret_cast<const void*>(&spBillboardOnVisibleHook), &billboardBefore);

      if (g_spBillboardHook && billboardBefore)
        g_billboardOnVisible = billboardBefore;

      Logger::info(str::format("VR: Single pass: the billboards ", g_spBillboards ? "turned to the right eye's camera" : "NOT turned (d3d9.vrSinglePassBillboards False)",
        "; NiBillboardNode::OnVisible's entry 0x0102C018 ", g_spBillboardHook ? "taken" : "NOT taken (single pass then not shared while it is needed)",
        billboardBefore && billboardBefore != BillboardOnVisibleFn ? str::format(", after another module's 0x", std::hex, billboardBefore) : std::string()));
      Logger::info(str::format("VR: Single pass: ", g_singlePassHooks ? "ready" : "NOT available", " (the scene's culling call ",
        culled ? "found" : "NOT found", ", the culler's planes call 0x00C4F0C1 ", planes ? "found" : "NOT found",
        ", the fading groups' call 0x00B4E9F7 ", groups ? "found" : "NOT found", "); a line 'VR: Single pass' every 5 s, on or off"));
      vrSinglePassSet(config.singlePass, "d3d9.vrSinglePass");
    }

    if (used.shareShadows)
      Logger::info("VR: Shadow maps are drawn once per frame for both eyes");

    if (used.shareWater)
      Logger::info("VR: The water's reflection is drawn once per frame for both eyes (d3d9.vrShareWater)");

    std::unique_ptr<VrRenderPasses> passes(new VrRenderPasses(used, std::move(view)));
    g_renderPasses = passes.get();
    return passes;
  }


  namespace {
    // 02/11: the eye whose scope picture waits for the image space
    uint32_t g_scopePendingEye = 0xFFFFFFFFu;
    // 18/11 (test of d20c: the third-person scope panel never drawn: no 'Scopes: drawn'; in the third person the game skips the
    // first-person pass the scope hangs on): the panel is begun at the image space or, failing that, at the eye's end
    uint32_t g_panelDoneEye = 0xFFFFFFFFu;
  }


  namespace {
    // 20/11 (the left eye dark after the scope pass; the first-person pass run inside it cured it (dump L4/L7) but duplicated the hand and
    // made the NPCs differ between the eyes): the game's Main::DrawWorld_MTSetup1stPerson (0x00874C10) sets the world shadow scene node's
    // eye position (0x00870790, node+0x1F0) and LIGHTING OFFSET (0x008750E0, node+0x1E4 = minus the first-person model's world place) and
    // the flag 0x011DE9D1 for the first-person draw; Main::DrawWorld_MTRender1stPerson (0x00875110), the pass our scope pass skipped,
    // puts them back at its end (if the flag: eye position = the world camera's parent's place, lighting offset = 0x011F426C). Skipped, the
    // next pass lit the world with the first-person offset. d3d9.vrScopeLightReset: that tail alone where the scope pass skips the pass
    constexpr uintptr_t SceneLightingOffset = 0x1E4;
    constexpr uintptr_t SceneEyePosition    = 0x1F0;
    constexpr uintptr_t FirstPersonLitFlag  = 0x011DE9D1;
    constexpr uintptr_t LightingOffsetZero  = 0x011F426C;
    constexpr uintptr_t SceneGraphCamera    = 0xAC;

    uint8_t* worldShadowNode() {
      if (!VrGameMemory::readable(VrGame::ShadowSceneNodes, 4))
        return nullptr;

      auto node = *reinterpret_cast<uint8_t* const*>(VrGame::ShadowSceneNodes);
      return node && VrGameMemory::readable(reinterpret_cast<uintptr_t>(node) + SceneLightingOffset, 0x18) ? node : nullptr;
    }

    std::string lightText(uint8_t* node) {
      if (!node)
        return "no shadow scene node";

      const float* o = reinterpret_cast<const float*>(node + SceneLightingOffset);
      const float* e = reinterpret_cast<const float*>(node + SceneEyePosition);
      bool flag = VrGameMemory::readable(FirstPersonLitFlag, 1) && *reinterpret_cast<const uint8_t*>(FirstPersonLitFlag);
      return str::format("lighting offset ", o[0], " ", o[1], " ", o[2], ", eye position ", e[0], " ", e[1], " ", e[2], ", first-person flag ", flag ? 1 : 0);
    }

    // The tail of 0x00875110: returns false if not needed or not possible
    bool scopeLightReset() {
      uint8_t* node = worldShadowNode();

      if (!node || !VrGameMemory::readable(FirstPersonLitFlag, 1) || !*reinterpret_cast<const uint8_t*>(FirstPersonLitFlag)
       || !VrGameMemory::readable(VrGame::WorldSceneGraph, 4) || !VrGameMemory::readable(LightingOffsetZero, 12))
        return false;

      auto graph  = *reinterpret_cast<uint8_t* const*>(VrGame::WorldSceneGraph);
      auto camera = graph && VrGameMemory::readable(reinterpret_cast<uintptr_t>(graph) + SceneGraphCamera, 4)
        ? *reinterpret_cast<uint8_t* const*>(graph + SceneGraphCamera) : nullptr;
      auto parent = camera && VrGameMemory::readable(reinterpret_cast<uintptr_t>(camera) + VrGame::ObjectParent, 4)
        ? *reinterpret_cast<uint8_t* const*>(camera + VrGame::ObjectParent) : nullptr;

      if (!parent || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(parent) + VrGame::NodeLocalTranslate, 12))
        return false;

      std::memcpy(node + SceneEyePosition, parent + VrGame::NodeLocalTranslate, 12);
      std::memcpy(node + SceneLightingOffset, reinterpret_cast<const void*>(LightingOffsetZero), 12);
      return true;
    }

    // The proof, once: the right eye's end (kept each frame), the scope pass before and after the reset, the next left eye's start
    std::string g_rightEyeLight = "not seen";
    uint32_t    g_scopeResets   = 0;
    uint32_t    g_lightProof    = 0;   // 1: the next left eye's start to log
  }


  namespace {
    // 20/11 (user, 2e40b99816d6: with the scope's own view the NPCs in the LEFT eye in a different pose or place than in the right):
    // log only, once: the nearest actor with 3D (high process list, 0x011E0E88 / 0x011E0EA4), its root's and head's world places at the
    // right eye's end, the scope pass's start and end, and the next left eye's start
    uintptr_t g_npcActor = 0;
    uint32_t  g_npcProof = 0;   // 1 armed at a right eye's end, 2 the scope pass's start logged, 3 its end, 4 done

    using NpcIsActorFn = bool (__fastcall*)(uintptr_t ref, void* unused);
    using NpcGet3DFn   = uintptr_t (__fastcall*)(uintptr_t ref, void* unused);

    template<typename Fn>
    Fn npcSlot(uintptr_t ref, uintptr_t offset) {
      auto table = *reinterpret_cast<const uintptr_t*>(ref);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(table + offset));
    }

    uintptr_t npcNearest() {
      if (!VrGameMemory::readable(VrGame::Player, 4) || !VrGameMemory::readable(VrGame::ProcessActors, 4) || !VrGameMemory::readable(VrGame::ProcessHighEnd, 4))
        return 0;

      uintptr_t self = *reinterpret_cast<const uintptr_t*>(VrGame::Player);
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (!self || !actors || end > 4096 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * 4))
        return 0;

      VrVector3 at = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
      uintptr_t best = 0;
      float bestDistance = 1e30f;

      for (uint32_t i = 0; i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !VrGameMemory::readable(actor, 0x40) || !(npcSlot<NpcIsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr)))
          continue;

        if (!npcSlot<NpcGet3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr))
          continue;

        float d = vrLength(*reinterpret_cast<const VrVector3*>(actor + VrGame::RefLocation) - at);

        if (d < bestDistance) {
          bestDistance = d;
          best = actor;
        }
      }

      return best;
    }

    std::string npcText() {
      uintptr_t actor = g_npcActor;

      if (!actor || !VrGameMemory::readable(actor, 0x40))
        return "the actor is gone";

      uintptr_t root = npcSlot<NpcGet3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);

      if (!root || !VrGameMemory::readable(root + VrGame::ObjectWorldTranslation, 12))
        return "no 3D";

      uintptr_t node = vrGameAsNode(root);
      uintptr_t head = node ? vrFindGameObject(node, "Bip01 Head", 48) : 0;
      uintptr_t pelvis = node ? vrFindGameObject(node, "Bip01 Pelvis", 48) : 0;
      auto place = [] (uintptr_t object) {
        if (!object || !VrGameMemory::readable(object + VrGame::ObjectWorldTranslation, 12))
          return std::string("-");

        const float* p = reinterpret_cast<const float*>(object + VrGame::ObjectWorldTranslation);
        return str::format(p[0], " ", p[1], " ", p[2]);
      };

      return str::format("root ", place(root), ", pelvis ", place(pelvis), ", head ", place(head));
    }

    void npcProofAt(const char* where) {
      Logger::info(str::format("VR: Scopes: NPC proof (actor ", std::hex, g_npcActor, std::dec, "), ", where, ": ", npcText()));
    }
  }


  namespace {
    // 20/11 (user: while sighting, an NPC DUPLICATED and its clothes broken in the other eye; the NPC proof: its bones the same at the right
    // eye's end, the scope pass's start and end and the next left eye's start): NiXenonRenderer::CalculateBoneMatrices (0x00E6FE30) keeps a
    // skinned mesh's bone matrices and skips them while its key equals [renderer+0x8BC]+0x3C (0x00E8BF90; checked 0x00E6FE4F..0x00E6FE62),
    // a counter raised only by the renderer's frame end after a good EndScene (0x00E69660 -> 0x00E8BF80). Two passes with no frame end
    // between them share the matrices: the second draws a body or clothes with the first pass's camera. MODWVR closes the renderer's open
    // frame before its scope draw and before its right eye (its 0x1044D5D0: renderer 0x011F4748, if +0x200 == 1: 0x00B6B330
    // (EndUsingRenderTargetGroup), 0x00B6B6C0, the frame end (vtable +0x180); if it ends: +0x204++, +0x200 = 0). d3d9.vrScopeCloseFrame:
    // the same before the scope pass and before the first eye after it (frames without a scope pass as before)
    constexpr uintptr_t RendererGlobal      = 0x011F4748;
    constexpr uintptr_t RendererFrameState  = 0x200;
    constexpr uintptr_t RendererFrameId     = 0x204;
    constexpr uintptr_t RendererSkinKeyObj  = 0x8BC;
    constexpr uintptr_t SkinKeyOffset       = 0x3C;
    constexpr uintptr_t RendererEndFrameSlot = 0x180;
    constexpr uintptr_t EndUsingRenderTargetGroup = 0x00B6B330;
    constexpr uintptr_t ClearRenderedTextures     = 0x00B6B6C0;

    bool g_closeAfterScope = false;   // the first eye after a scope pass

    // 20/11 (PROVEN by the test of 9157544fcf1e, logs-2011\luneta-fechaquadro.log: at the scope pass's start the skin matrices' key 7075,
    // frame state 0, at the next left eye's start the same 7075 (state 2); the key rises inside the eye passes, not inside the scope pass;
    // nothing to close): the left eye reused the scope pass's bone matrices for every skinned mesh the scope drew (an NPC doubled, its
    // clothes broken). d3d9.vrScopeSkinKey: the key raised as the game does after an EndScene (0x00E8BF80, ecx = [renderer+0x8BC]) right
    // before the scope pass (it does not reuse the right eye's) and right after it (the next eye does not reuse the scope's)
    constexpr uintptr_t SkinKeyRaise = 0x00E8BF80;
    uint8_t* gameRenderer();
    bool g_skinKeyLogNext = false;

    uint32_t skinKey(uint8_t* renderer) {
      auto keyObj = renderer ? *reinterpret_cast<uint8_t* const*>(renderer + RendererSkinKeyObj) : nullptr;
      return keyObj && VrGameMemory::readable(reinterpret_cast<uintptr_t>(keyObj) + SkinKeyOffset, 4)
        ? *reinterpret_cast<const uint32_t*>(keyObj + SkinKeyOffset) : 0xFFFFFFFFu;
    }

    void raiseSkinKey(const char* where) {
      static uint32_t logs[2] = { };
      uint32_t which = where[0] == 'b' ? 0 : 1;   // "before ..." / "after ..."
      uint8_t* renderer = gameRenderer();
      auto keyObj = renderer ? *reinterpret_cast<uint8_t* const*>(renderer + RendererSkinKeyObj) : nullptr;

      if (!keyObj || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(keyObj) + SkinKeyOffset, 4))
        return;

      uint32_t before = skinKey(renderer);
      using RaiseFn = void (__fastcall*)(void* self, void* unused);
      reinterpret_cast<RaiseFn>(SkinKeyRaise)(keyObj, nullptr);

      if (logs[which] < 3) {
        logs[which]++;
        Logger::info(str::format("VR: Scopes: d3d9.vrScopeSkinKey, ", where, ": the skin matrices' key ", before, " -> ", skinKey(renderer),
          " (0x00E8BF80, as after the game's EndScene)"));
      }
    }

    uint8_t* gameRenderer() {
      if (!VrGameMemory::readable(RendererGlobal, 4))
        return nullptr;

      auto renderer = *reinterpret_cast<uint8_t* const*>(RendererGlobal);
      return renderer && VrGameMemory::readable(reinterpret_cast<uintptr_t>(renderer), RendererSkinKeyObj + 4) ? renderer : nullptr;
    }

    std::string frameText(uint8_t* renderer) {
      if (!renderer)
        return "no renderer";

      auto keyObj = *reinterpret_cast<uint8_t* const*>(renderer + RendererSkinKeyObj);
      uint32_t key = keyObj && VrGameMemory::readable(reinterpret_cast<uintptr_t>(keyObj) + SkinKeyOffset, 4)
        ? *reinterpret_cast<const uint32_t*>(keyObj + SkinKeyOffset) : 0xFFFFFFFFu;
      return str::format("skin matrices' key ", key, ", frame state ", *reinterpret_cast<const int32_t*>(renderer + RendererFrameState),
        ", frame id ", *reinterpret_cast<const uint32_t*>(renderer + RendererFrameId));
    }

    void closeOpenFrame(const char* where) {
      static uint32_t logs[2] = { };
      uint32_t which = where[0] == 's' ? 0 : 1;   // "scope ..." / "eye ..."
      uint8_t* renderer = gameRenderer();
      std::string before = frameText(renderer);
      bool closed = false;

      if (renderer && *reinterpret_cast<const int32_t*>(renderer + RendererFrameState) == 1) {
        using ThisFn = bool (__fastcall*)(void* self, void* unused);
        using CdeclFn = void (__cdecl*)();
        reinterpret_cast<ThisFn>(EndUsingRenderTargetGroup)(renderer, nullptr);
        reinterpret_cast<CdeclFn>(ClearRenderedTextures)();
        auto table = *reinterpret_cast<const uintptr_t* const*>(renderer);
        auto endFrame = reinterpret_cast<ThisFn>(table[RendererEndFrameSlot / 4]);

        if (endFrame(renderer, nullptr)) {
          (*reinterpret_cast<uint32_t*>(renderer + RendererFrameId))++;
          *reinterpret_cast<int32_t*>(renderer + RendererFrameState) = 0;
          closed = true;
        }
      }

      if (logs[which] < 3) {
        logs[which]++;
        Logger::info(str::format("VR: Scopes: d3d9.vrScopeCloseFrame, ", where, ": BEFORE ", before, " | ",
          closed ? "the open frame closed (as MODWVR's 0x1044D5D0)" : "nothing closed", " | AFTER ", frameText(renderer)));
      }
    }
  }


  namespace {
    void logSceneLights(const char* pass);
  }


  void VrRenderPasses::beginEye(uint32_t eye) {
    vrLensMaskEye(eye);

    // 20/11: d3d9.vrScopeSkinKey's proof: the first eye's key after a scope pass
    if (eye <= 1 && g_skinKeyLogNext && !vrScopeViewDrawing()) {
      static uint32_t logs = 0;
      g_skinKeyLogNext = false;

      if (logs++ < 3)
        Logger::info(str::format("VR: Scopes: d3d9.vrScopeSkinKey, the next ", eye == 0 ? "left" : "right", " eye's start: the skin matrices' key ",
          skinKey(gameRenderer())));
    }

    // 20/11: d3d9.vrScopeCloseFrame: the first eye after a scope pass (the scope pass's own beginEye(1), old route, excluded)
    if (eye <= 1 && g_closeAfterScope && !vrScopeViewDrawing()) {
      g_closeAfterScope = false;
      closeOpenFrame(eye == 0 ? "eye after the scope pass (left)" : "eye after the scope pass (right)");
    }

    if (eye == 0 && g_npcProof == 3) {
      g_npcProof = 4;
      npcProofAt("4 the next left eye's START");
    }

    // 20/11: d3d9.vrScopeLightReset's proof, once
    if (eye == 0 && g_lightProof == 1) {
      g_lightProof = 2;
      Logger::info(str::format("VR: Scopes: light reset proof: the next left eye's start: ", lightText(worldShadowNode())));
    }

    if (eye == 0 && vrScopeDiagWindow())
      logSceneLights("the left eye's START (what the last pass of the last frame left)");
    m_eye      = eye;
    m_eyeStart = high_resolution_clock::now();
    // 24/11: d3d9.vrSinglePass's 5 s line, the rest of the eye
    g_spEye       = eye <= 1 && !vrScopeViewDrawing() ? eye : NoEye;
    g_spEyeThread = GetCurrentThreadId();
    g_eyePassMs   = 0.0;
    std::fill(std::begin(g_eyePartMs), std::end(g_eyePartMs), 0.0);
    g_eyeMark     = spikeMark();

    if (eye == 0) {
      // 18/11: d3d9.vrCullOnce: a new stereo frame (a list the right eye did not draw let go)
      g_cullFrame++;
      g_cullLeftSeen  = false;
      g_cullRightSeen = false;

      if (!g_cull.objects.empty() || g_cull.ready) {
        g_perf.noRecord += g_cull.ready ? 1 : 0;
        releaseCullRecord();
      }

      m_shadowsDrawnForLeft = false;

      // 03/11 (user: with the scope's own view, the shadows outside it flicker): the shadow lights' clip planes were
      // left ready by the last drawing (the scope's own view, its narrow camera at the eyepiece), the left eye then
      // used them: made again for its own camera each frame
      forgetShadowClipPlanes();
      m_waterDrawnForLeft   = false;
    }
  }


  namespace {
    // 19/11 (d3d9.vrScopeDumpImage, diagnostic only): the world shadow scene node's lights (decomp ShadowSceneNode: lLightList +0xB4,
    // lShadowLightList +0xC0, items { next, previous, light }; ShadowSceneLight: iEnabledPasses +0x8, fLuminance +0xC, fLODDimmer +0xD0,
    // fShadowLODDimmer +0xD4, lGeomList count +0xE8, bCastShadow +0xEC, spLight +0xF8, usFrustumCull +0x110 (0xFF = culled, as
    // GetActiveLightCount reads it), bClipSpacePlanesReady +0x208) as a pass leaves them
    void logSceneLights(const char* pass) {
      static uint32_t logs = 0;

      if (logs >= 24 || !VrGameMemory::readable(VrGame::ShadowSceneNodes, 4))
        return;

      logs++;

      uintptr_t node = read<uintptr_t>(VrGame::ShadowSceneNodes);

      if (!node || !VrGameMemory::readable(node + 0xB4, 0x18))
        return;

      std::string text;

      for (uint32_t list = 0; list < 2; list++) {
        uintptr_t item = read<uintptr_t>(node + (list ? 0xC0 : 0xB4));
        uint32_t count = 0, active = 0, ready = 0, geometries = 0;
        double dimmers = 0.0;
        std::string each;

        for (uint32_t i = 0; item && i < MaxShadowLights && VrGameMemory::readable(item, 12); i++) {
          uintptr_t light = read<uintptr_t>(item + VrGame::ShadowListItemLightOffset);

          if (light && VrGameMemory::readable(light, 0x20C)) {
            uint16_t cull = read<uint16_t>(light + 0x110);
            float dim = read<float>(light + 0xD0);
            count++;
            active += cull != 0xFF ? 1 : 0;
            ready += read<uint8_t>(light + 0x208) ? 1 : 0;
            dimmers += std::isfinite(dim) ? dim : 0.0f;
            geometries += read<uint32_t>(light + 0xE8);

            if (count <= 24)
              each += str::format(count > 1 ? " " : "", std::hex, (light & 0xFFFF), std::dec, ":", cull == 0xFF ? std::string("off") : str::format(cull),
                "/", fixed(dim), list ? str::format("/s", fixed(read<float>(light + 0xD4))) : std::string(), "/g", read<uint32_t>(light + 0xE8),
                "/p", read<int32_t>(light + 0x8));
          }

          item = read<uintptr_t>(item + VrGame::ShadowListItemNextOffset);
        }

        text += str::format(list ? "; shadow lights " : "lights ", count, ", in view ", active, ", dimmers ", fixed(dimmers), ", geometries lit ", geometries,
          list ? str::format(", clip planes ready ", ready) : std::string(), " [", each, "]");
      }

      Logger::info(str::format("VR: Scopes: dump: lights as ", pass, " left them (id:frustum/dimmer", "/s shadow dimmer/g geometries/p passes): ", text));
    }
  }


  namespace {
    // 19/11 (720864003e59: the left eye after a scope pass still lit by the ambient only, mean 0.057 against 0.144, with its lights
    // 'in view 19' as after the right eye: the in-view lists, the culling, rooms and portals DISPROVEN; emissive surfaces the same, lit ones
    // nearly black): d3d9.vrScopeDumpImage, diagnostic only: the game's memory the scope pass CHANGES and the next left eye does NOT write
    // again before it draws: snapshots at the right eye's end (R), the scope pass's end (S) and the left eye's scene draw (L); a dword is
    // reported when S != R and L == S. Regions: the game's globals 0x01180000-0x01280000, the world shadow scene node (0x200) and each of
    // its lights (ShadowSceneLight, 0x250)
    struct MemRegion {
      uintptr_t   base = 0;
      uint32_t    size = 0;
      std::string name;
    };

    struct MemShot {
      std::vector<uint8_t> bytes;
      std::vector<uint8_t> readable;   // per 4 KB page of each region, in order
      bool valid = false;
    };

    std::vector<MemRegion> g_memRegions;
    MemShot g_shotR, g_shotS, g_shotL;
    std::vector<uintptr_t> g_suspects;

    void memRegions() {
      g_memRegions.clear();
      g_memRegions.push_back({ 0x01180000, 0x00100000, "globals" });

      uintptr_t node = VrGameMemory::readable(VrGame::ShadowSceneNodes, 4) ? read<uintptr_t>(VrGame::ShadowSceneNodes) : 0;

      if (!node)
        return;

      g_memRegions.push_back({ node, 0x200, "shadow scene node" });

      for (uint32_t list = 0; list < 2; list++) {
        uintptr_t item = VrGameMemory::readable(node + (list ? 0xC0 : 0xB4), 4) ? read<uintptr_t>(node + (list ? 0xC0 : 0xB4)) : 0;

        for (uint32_t i = 0; item && i < 64 && VrGameMemory::readable(item, 12); i++) {
          uintptr_t light = read<uintptr_t>(item + VrGame::ShadowListItemLightOffset);

          if (light)
            g_memRegions.push_back({ light, 0x250, str::format(list ? "shadow light " : "light ", std::hex, (light & 0xFFFF)) });

          item = read<uintptr_t>(item + VrGame::ShadowListItemNextOffset);
        }
      }
    }

    void memShot(MemShot& shot) {
      shot.bytes.clear();
      shot.readable.clear();

      for (const MemRegion& r : g_memRegions) {
        size_t at = shot.bytes.size();
        shot.bytes.resize(at + r.size, 0);

        for (uint32_t page = 0; page < r.size; page += 0x1000) {
          uint32_t n = std::min<uint32_t>(0x1000, r.size - page);
          bool ok = VrGameMemory::readable(r.base + page, n);
          shot.readable.push_back(ok ? 1 : 0);

          if (ok)
            std::memcpy(shot.bytes.data() + at + page, reinterpret_cast<const void*>(r.base + page), n);
        }
      }

      shot.valid = true;
    }

    std::string dwordText(uint32_t v) {
      float f;
      std::memcpy(&f, &v, 4);
      bool asFloat = std::isfinite(f) && std::abs(f) > 1e-6f && std::abs(f) < 1e7f;
      return asFloat ? str::format(std::hex, v, std::dec, " (", f, ")") : str::format(std::hex, v, std::dec);
    }

    MemShot g_shotLend;

    // 20/11: at the END of the left eye's scene draw: what the scope pass changed and stayed so from the left eye's draw's start to its end
    // (the left eye read it and never wrote it): after a full scope pass (L1, L6); after none (L2) how those stand against the right eye's end
    std::vector<uintptr_t> g_endSuspects;

    void memEnd(uint32_t stage) {
      memShot(g_shotLend);

      if (!g_shotR.valid || g_shotLend.bytes.size() != g_shotR.bytes.size() || g_shotL.bytes.size() != g_shotR.bytes.size())
        return;

      bool full = stage == 1 || stage == 6;
      bool none = stage == 2;

      if (!full && !none)
        return;

      if (full && (!g_shotS.valid || g_shotS.bytes.size() != g_shotR.bytes.size()))
        return;

      std::string text;
      uint32_t count = 0, listed = 0, same = 0;
      size_t at = 0, pageIndex = 0;
      std::vector<uintptr_t> found;

      for (const MemRegion& r : g_memRegions) {
        for (uint32_t off = 0; off + 4 <= r.size; off += 4) {
          size_t page = pageIndex + off / 0x1000;

          if (!g_shotR.readable[page] || !g_shotL.readable[page] || !g_shotLend.readable[page] || (full && !g_shotS.readable[page]))
            continue;

          uint32_t vr, vs = 0, vl, ve;
          std::memcpy(&vr, g_shotR.bytes.data() + at + off, 4);
          std::memcpy(&vl, g_shotL.bytes.data() + at + off, 4);
          std::memcpy(&ve, g_shotLend.bytes.data() + at + off, 4);

          if (full) {
            std::memcpy(&vs, g_shotS.bytes.data() + at + off, 4);

            if (vs == vr || vl != vs || ve != vs)
              continue;

            count++;
            found.push_back(r.base + off);

            if (listed < 3000) {
              listed++;
              text += str::format(listed > 1 ? "; " : "", r.name, "+", std::hex, off, " @", r.base + off, std::dec, ": R ", dwordText(vr), " S ", dwordText(vs));
            }
          } else {
            if (std::find(g_endSuspects.begin(), g_endSuspects.end(), r.base + off) == g_endSuspects.end())
              continue;

            count++;
            same += (vl == vr && ve == vr) ? 1 : 0;

            if (listed < 3000) {
              listed++;
              text += str::format(listed > 1 ? "; " : "", r.name, "+", std::hex, off, std::dec, ": R ", dwordText(vr), " Lstart ", dwordText(vl), " Lend ", dwordText(ve));
            }
          }
        }

        at += r.size;
        pageIndex += (r.size + 0xFFF) / 0x1000;
      }

      if (full) {
        if (stage == 1)
          g_endSuspects = found;

        Logger::info(str::format("VR: Scopes: dump memory L", stage, " (after a full scope pass): ", count,
          " dwords the scope pass changed and the left eye kept from its draw's start to its END (S != R, Lstart == Lend == S): ", text));
      } else {
        Logger::info(str::format("VR: Scopes: dump memory L2 (no scope pass before): L1's ", count, " suspects, ", same,
          " as the right eye left them through the left eye's whole draw: ", text));
      }
    }

    // At the left eye's scene draw: what the scope pass changed and the left eye kept (stage A, C), or, after no scope pass (B), how A's
    // suspects stand between the right eye's end and the left eye's draw
    void memReport(uint32_t stage) {
      if (!g_shotR.valid || g_shotR.bytes.size() != g_shotL.bytes.size())
        return;

      bool afterScope = stage != 2;

      if (afterScope && (!g_shotS.valid || g_shotS.bytes.size() != g_shotR.bytes.size())) {
        Logger::info("VR: Scopes: dump memory: no scope pass snapshot to compare");
        return;
      }

      std::string text;
      uint32_t changed = 0, kept = 0, listed = 0;
      size_t at = 0;
      size_t pageIndex = 0;
      std::vector<uintptr_t> found;

      for (const MemRegion& r : g_memRegions) {
        for (uint32_t off = 0; off + 4 <= r.size; off += 4) {
          size_t page = pageIndex + off / 0x1000;

          if (!g_shotR.readable[page] || !g_shotL.readable[page] || (afterScope && !g_shotS.readable[page]))
            continue;

          uint32_t vr, vs = 0, vl;
          std::memcpy(&vr, g_shotR.bytes.data() + at + off, 4);
          std::memcpy(&vl, g_shotL.bytes.data() + at + off, 4);

          if (afterScope) {
            std::memcpy(&vs, g_shotS.bytes.data() + at + off, 4);

            if (vs == vr)
              continue;

            changed++;

            if (vl != vs)
              continue;

            kept++;
            found.push_back(r.base + off);

            if (listed < 160) {
              listed++;
              text += str::format(listed > 1 ? "; " : "", r.name, "+", std::hex, off, " @", r.base + off, std::dec, ": R ", dwordText(vr), " S ", dwordText(vs));
            }
          } else {
            if (std::find(g_suspects.begin(), g_suspects.end(), r.base + off) == g_suspects.end())
              continue;

            changed++;
            kept += vl == vr ? 1 : 0;

            if (listed < 160) {
              listed++;
              text += str::format(listed > 1 ? "; " : "", r.name, "+", std::hex, off, std::dec, ": R ", dwordText(vr), " L ", dwordText(vl));
            }
          }
        }

        at += r.size;
        pageIndex += (r.size + 0xFFF) / 0x1000;
      }

      if (afterScope) {
        if (stage == 1)
          g_suspects = found;

        Logger::info(str::format("VR: Scopes: dump memory ", stage == 1 ? "A" : "C", ": the scope pass changed ", changed,
          " dwords; the left eye drew with ", kept, " of them still as the scope pass left them (S != R, L == S): ", text));
      } else {
        Logger::info(str::format("VR: Scopes: dump memory B (no scope pass before): A's ", changed, " suspects, ", kept,
          " the same at the left eye's draw as at the right eye's end: ", text));
      }
    }
  }


  void VrRenderPasses::beginScopePass(bool clean) {
    vrPerfContext(3);

    if (vrScopeCloseFrame())
      closeOpenFrame("scope pass's start");

    if (vrScopeSkinKey()) {
      raiseSkinKey("before the scope pass");
      g_skinKeyLogNext = true;
    }

    if (!clean) {
      beginEye(1);
      g_closeAfterScope = vrScopeCloseFrame();
      return;
    }

    beginEye(NoEye);
    g_closeAfterScope = vrScopeCloseFrame();
    m_scopeClean = true;

    if (g_npcProof == 1) {
      g_npcProof = 2;
      npcProofAt("2 the scope pass's START");
    }
    // The clip planes the right eye's draw left ready are not the scope's; the scope pass draws its own shadow maps
    forgetShadowClipPlanes();

    static bool told = false;

    if (!told) {
      told = true;
      Logger::info("VR: Scopes: d3d9.vrScopeCleanPass: the scope's own view is a pass of its own after both eyes (MODWVR's way), not a second right eye: "
        "no eye identity (no per-eye timing, exposure hold, lens mask or FSR keep), its own shadow maps and water reflection drawn (not the left eye's reused), "
        "the cull-once record and the eyes' left/right counters untouched, the shadow lights' clip planes cleared before and after it; "
        "after it the world camera's port is put back (renderScopeView) and its pose and frustum at the frame's end, as before");
    }
  }


  void VrRenderPasses::endScopePass() {
    endEye();
    vrPerfContext(2);

    if (vrScopeSkinKey())
      raiseSkinKey("after the scope pass");

    if (g_npcProof == 2) {
      g_npcProof = 3;
      npcProofAt("3 the scope pass's END");
    }

    if (m_scopeClean) {
      m_scopeClean = false;
      // What the scope pass's draw left ready for its own camera is not the next left eye's
      forgetShadowClipPlanes();
    }
  }


  void VrRenderPasses::endEye() {
    vrLensMaskEye(NoEye);

    // 20/11: d3d9.vrScopeLightReset's proof: the right eye's end, kept until the proof is logged
    if (m_eye == 1 && !m_scopeClean && g_lightProof == 0 && g_scopeResets >= 290)
      g_rightEyeLight = lightText(worldShadowNode());

    // 20/11: the NPC proof, armed at a right eye's end after ~3 s of scope passes
    if (m_eye == 1 && !m_scopeClean && g_npcProof == 0 && g_scopeResets >= 320) {
      g_npcActor = npcNearest();

      if (g_npcActor) {
        g_npcProof = 1;
        npcProofAt("1 the right eye's END");
      } else {
        g_npcProof = 4;
        Logger::info("VR: Scopes: NPC proof: no actor with 3D in the high process list");
      }
    }


    // The scope's own view ends as a second right eye (renderScopeView: beginEye(1), its view's end before endEye)
    {
      static uint32_t rightEnds = 0;
      const char* label = "a pass";

      if (m_eye == NoEye && m_scopeClean && vrScopeHealing()) {
        label = "the healing pass (culling only, the left eye's camera)";
      } else if (m_eye == NoEye && m_scopeClean) {
        label = "the scope's own view (its own pass)";

        if (vrScopeDumpOn() && vrScopeWanted() && g_shotR.valid)
          memShot(g_shotS);
      } else if (m_eye == 0) {
        rightEnds = 0;
        label = "the left eye";
      } else if (m_eye == 1) {
        label = ++rightEnds == 1 ? "the right eye" : "the scope's own view (after both eyes)";

        // 19/11: d3d9.vrScopeDumpImage: R and S
        if (vrScopeDumpOn() && vrScopeWanted()) {
          if (rightEnds == 1) {
            memRegions();
            memShot(g_shotR);
            g_shotS.valid = false;
          } else if (rightEnds == 2 && g_shotR.valid) {
            memShot(g_shotS);
          }
        }
      }

      if (vrScopeDiagWindow())
        logSceneLights(label);
    }

    // 18/11: the power armour's third-person scope panel, when neither the first-person pass nor the image space began it
    if (m_eye != NoEye && g_scopePendingEye == NoEye && g_panelDoneEye != m_eye && vrScopePanelActive() && !vrScopeViewDrawing() && m_camera.acquire()) {
      VrGameCameraState state = m_camera.save();

      if (vrScopeBeforeFirstPerson(m_eye, m_camera.readPose(), state.frustum)) {
        vrScopeAfterFirstPerson(m_eye);
        static uint32_t said = 0;

        if (said++ < 3)
          Logger::info("VR: Scopes: the third-person panel drawn at the eye's end (no first-person pass, no image space)");
      }
    }

    g_panelDoneEye = NoEye;

    // 02/11: no image space ran after the gun: the scope's picture drawn now (as before)
    if (g_scopePendingEye != NoEye) {
      uint32_t eye = g_scopePendingEye;
      g_scopePendingEye = NoEye;
      vrScopeAfterFirstPerson(eye);
    }

    if (m_eye == NoEye)
      return;

    auto ms = std::chrono::duration<double, std::milli>(high_resolution_clock::now() - m_eyeStart).count();

    // 24/11: d3d9.vrSinglePass's 5 s line: each eye's whole time
    if (m_eye <= 1 && !m_scopeClean && !vrScopeViewDrawing()) {
      g_spWin.eyeMs[m_eye] += ms;

      // 24/11: d3d9.vrPassSpikeMs: the rest of this eye (its whole time minus its passes), with its parts
      double rest = ms - g_eyePassMs;
      // 05/12 (perf-0512): 3164 of 051918's 3324 spike lines were this wait for the GPU in the right eye's present, not the CPU
      double restCpu = g_spikeRestNoPresent ? rest - g_eyePartMs[uint32_t(VrEyePart::Present)] : rest;

      if (g_spikeMs > 0.0f && restCpu >= g_spikeMs) {
        static const char* const PartNames[uint32_t(VrEyePart::Count)] = {
          "interface cull", "eye capture", "head HUD", "hand HUD", "menu", "the game's interface", "present" };
        std::string parts;
        double known = 0.0;

        for (uint32_t p = 0; p < uint32_t(VrEyePart::Count); p++) {
          known += g_eyePartMs[p];

          if (g_eyePartMs[p] >= 0.05)
            parts += str::format(parts.empty() ? "" : ", ", PartNames[p], " ", fixed(g_eyePartMs[p]));
        }

        SpikeMark eyeIo = g_eyeMark;
        eyeIo.cycles = 0;
        notePassTime(0, m_eye, rest, eyeIo, nullptr, nullptr, str::format("(file reads and page faults over the whole eye) whole eye ", fixed(ms), " ms, its passes ", fixed(g_eyePassMs),
          " ms; of the rest: ", parts.empty() ? std::string("none of ours") : parts, ", the game's own steps ", fixed(rest - known), " ms"));
      }
    }

    m_profile.add(m_eye, VrRenderPass::Eye, ms);
    m_eye = NoEye;
    g_spEye = NoEye;
  }


  void VrRenderPasses::endFrame() {
    vrPerfFrameEnd();
    spWindowFrame();

    // 24/11: d3d9.vrPassSpikeMs's context: how long the last frame took and how many frames since a pause (a menu, a loading screen)
    {
      auto now = std::chrono::steady_clock::now();
      g_lastFrameGapMs = g_lastFrameEnd.time_since_epoch().count() ? std::chrono::duration<double, std::milli>(now - g_lastFrameEnd).count() : 0.0;
      g_lastFrameEnd = now;
      g_framesSinceGap = g_lastFrameGapMs > 100.0 ? 0 : g_framesSinceGap + 1;
    }

    if (m_profile.endFrame()) {
      logWindow();
      m_profile.reset();
      m_shadowsReused = 0;
      m_waterReused   = 0;
    }
  }


  template<typename Fn>
  uintptr_t VrRenderPasses::runPass(VrRenderPass pass, Fn&& fn) {
    if (m_eye == NoEye)
      return fn();

    uint32_t eye = m_eye;
    auto start = high_resolution_clock::now();
    const uint32_t counts[3] = { g_vrProbeCount[0], g_vrProbeCount[1], g_vrProbeCount[2] };
    g_vrProbeImageSpace = pass == VrRenderPass::ImageSpace;
    g_vrProbeInPass = true;
    // 05/11: the eye's adaptation moved once a frame, by the left eye (the game's HDR pass 0x00BADB90 blends each view into the
    // one global picture, so two steps a frame and each eye its own brightness); and not at all with a scope at the eye
    // (user: passed before the camera, a strange glow outside it: its dark body fills the view, the game takes the view for
    // dark and brightens the world)
    g_vrHoldExposure = pass == VrRenderPass::ImageSpace && ((eye == 1 && g_vrHoldExposureRightEye) || vrScopeNearEye());
    const double   times[3]  = { g_vrProbeMs[0], g_vrProbeMs[1], g_vrProbeMs[2] };
    // 24/11: d3d9.vrPassSpikeMs: what the thread and the process did during the pass
    const SpikeMark spikeAt = eye <= 1 && !vrScopeViewDrawing() ? spikeMark() : SpikeMark();
    // 21/11: the step-by-step timing's marks (vr_perf_probe.cpp): the pass, then our work after it
    static const VrPerf PassMarks[VrRenderPassCount][2] = {
      { VrPerf::Count, VrPerf::Count }, { VrPerf::ShadowsPass, VrPerf::ShadowsAfter }, { VrPerf::WaterPass, VrPerf::WaterAfter },
      { VrPerf::ScenePass, VrPerf::SceneAfter }, { VrPerf::FirstPersonPass, VrPerf::FirstPersonAfter },
      { VrPerf::ImageSpacePass, VrPerf::ImageSpaceAfter },
    };
    vrPerfMark(PassMarks[uint32_t(pass)][0]);
    // 05/12 round 8 (perf-0512): the pass's GPU time (Stats gpu); passes 1-5 = shadows, water, scene, first person, image space
    const uint32_t gpuPair = eye <= 1 && !m_scopeClean && !vrScopeViewDrawing() && uint32_t(pass) >= 1 && uint32_t(pass) <= 5
      ? vrStatsGpuStageBegin(uint32_t(pass) - 1) : ~0u;
    uintptr_t result;
    {
      // 10/12 (gpupass1012, d3d9.vrGpuPassTimes): the game's pass as a zone (a scope's own view apart)
      static const char* const GpuPassNames[VrRenderPassCount] = { "eye_pass", "shadows_pipboy", "water", "scene", "first_person", "imagespace" };
      VrGpuZone gpuZone(vrScopeViewDrawing() ? "scope_view_pass" : GpuPassNames[uint32_t(pass)], false);
      result = fn();
    }
    vrStatsGpuStageEnd(gpuPair);
    vrPerfMark(PassMarks[uint32_t(pass)][1]);
    double ms = std::chrono::duration<double, std::milli>(high_resolution_clock::now() - start).count();
    g_vrProbeImageSpace = false;
    g_vrProbeInPass = false;
    g_vrHoldExposure = false;

    m_profile.add(eye, pass, ms);

    // 24/11: d3d9.vrSinglePass's 5 s line: the eye's timed passes, for the rest of the eye
    if (eye <= 1 && !m_scopeClean && !vrScopeViewDrawing()) {
      g_spWin.passMs[eye] += ms;
      g_eyePassMs += ms;

      // 24/11: d3d9.vrPassSpikeMs (the shadow pass also says what its lights were)
      notePassTime(uint32_t(pass), eye, ms, spikeAt, counts, times,
        pass == VrRenderPass::Shadows && ms >= g_spikeMs && g_spikeMs > 0.0f ? shadowLightsText() : std::string());
    }

    if (uint32_t(pass) < 8)
      g_vrPassFrameMs[uint32_t(pass)] += ms;

    // 04/11 (user: a little hitch walking or running): what took so long in a pass that did
    static uint32_t hitchLogs = 0;

    if (ms > 25.0 && hitchLogs < 120) {
      hitchLogs++;
      // How often: a stall on a clock, or when something happens
      static high_resolution_clock::time_point lastHitch = start;
      double gap = std::chrono::duration<double>(start - lastHitch).count();
      lastHitch = start;
      Logger::info(str::format("VR: Hitch: ", gap, " s since the last, pass ", uint32_t(pass), " (eye ", eye, ") took ", ms, " ms; in it: made ",
        g_vrProbeCount[0] - counts[0], " textures in ", g_vrProbeMs[0] - times[0], " ms, read back ",
        g_vrProbeCount[1] - counts[1], " pictures in ", g_vrProbeMs[1] - times[1], " ms, made ",
        g_vrProbeCount[2] - counts[2], " shaders in ", g_vrProbeMs[2] - times[2], " ms"));
    }

    return result;
  }


  template<typename Fn>
  uintptr_t VrRenderPasses::runShadows(Fn&& fn) {
    if (m_eye == NoEye || !sharesShadows())
      return runPass(VrRenderPass::Shadows, std::forward<Fn>(fn));

    // The right eye keeps the maps drawn for the left eye
    if (m_eye == 1 && m_shadowsDrawnForLeft) {
      forgetShadowClipPlanes();
      m_shadowsReused += 1;
      return 0;
    }

    // Shadows are kept or dropped by what the camera sees: the left eye
    // draws them for the view of both eyes
    VrGameCameraState saved;
    VrGameCameraPose pose;
    VrGameFrustum frustum;

    bool moved = m_camera.acquire() && m_view && m_view(pose, frustum);

    if (moved) {
      saved = m_camera.save();
      m_camera.apply(pose, frustum);
    }

    uintptr_t result = runPass(VrRenderPass::Shadows, std::forward<Fn>(fn));

    if (moved)
      m_camera.restore(saved);

    if (m_eye == 0)
      m_shadowsDrawnForLeft = true;

    return result;
  }


  template<typename Fn>
  uintptr_t VrRenderPasses::runWater(Fn&& fn) {
    if (m_eye == NoEye || !m_config.shareWater || multiThreadedRendering())
      return runPass(VrRenderPass::Water, std::forward<Fn>(fn));

    // The right eye keeps the reflection drawn for the left eye (its result is not read by the game)
    if (m_eye == 1 && m_waterDrawnForLeft) {
      m_waterReused += 1;
      return 0;
    }

    // Drawn from the left eye's own view (not the view of both, as the shadows: the water's shader may read its
    // reflection at each eye's place on the screen, the left eye's then exact, the right eye's off by the eyes' gap)
    uintptr_t result = runPass(VrRenderPass::Water, std::forward<Fn>(fn));

    if (m_eye == 0)
      m_waterDrawnForLeft = true;

    return result;
  }


  bool VrRenderPasses::sharesShadows() const {
    return m_config.shareShadows && !multiThreadedRendering();
  }


  void VrRenderPasses::logWindow() {
    auto times = [this] (VrRenderPass pass) {
      return str::format(
        fixed(m_profile.averageMs(0, pass)), "/", fixed(m_profile.maxMs(0, pass)), " | ",
        fixed(m_profile.averageMs(1, pass)), "/", fixed(m_profile.maxMs(1, pass)));
    };

    Logger::info(str::format("VR: Render per eye over ", m_profile.frames(),
      " frames, average/longest ms for the left | right eye: whole eye ", times(VrRenderPass::Eye),
      ", shadow maps ", times(VrRenderPass::Shadows),
      ", water ", times(VrRenderPass::Water),
      ", scene ", times(VrRenderPass::Scene),
      ", first person ", times(VrRenderPass::FirstPerson),
      ", image space ", times(VrRenderPass::ImageSpace),
      ", rest of the eye ", fixed(m_profile.otherMs(0)), " | ", fixed(m_profile.otherMs(1)),
      ". Shadow maps reused by the right eye in ", m_shadowsReused, " frames, the water's reflection in ", m_waterReused));

    logPerf();
  }


  void VrRenderPasses::logPerf() {
    double frames = std::max<double>(1.0, m_profile.frames());
    PerfWindow& w = g_perf;

    std::string once;

    if (!m_config.cullOnce) {
      once = str::format("cull once off (d3d9.vrCullOnce False): at most about ", fixed(w.cullMs[1] / frames),
        " ms a frame to save, the right eye's culling");
    } else {
      double perReplay = w.replays ? 1.0 / w.replays : 0.0;
      once = str::format("cull once ON (d3d9.vrCullOnce): the right eye drew the left eye's list in ", w.replays, " frames (",
        w.replays ? w.replayedObjects / w.replays : 0, " objects each), its culling ", fixed(w.replayMs * perReplay),
        " ms instead of about ", fixed(w.replayLeftMs * perReplay), " ms (the left eye's for both): saved about ",
        fixed((w.replayLeftMs - w.replayMs) / frames), " ms a frame; culled again in ",
        w.noView + w.notWorldCamera + w.leftAway + w.rightAway + w.noRecord + w.noTable, " (no view of both eyes ", w.noView,
        ", not the world camera ", w.notWorldCamera, ", the eyes off the head: left ", w.leftAway, " right ", w.rightAway,
        ", left's list unused ", w.noRecord, ", table ", w.noTable, ")");
    }

    Logger::info(str::format("VR: Perf: the world scene over ", m_profile.frames(), " frames, ms a frame for the left | right eye: culling ",
      fixed(w.cullMs[0] / frames), " | ", fixed(w.cullMs[1] / frames), ", drawing ", fixed(w.drawMs[0] / frames), " | ",
      fixed(w.drawMs[1] / frames), "; ", once));

    g_perf = PerfWindow();

    // 21/11: the step-by-step timing's lines (vr_perf_probe.cpp)
    vrPerfLog(m_profile.frames());
  }


  uintptr_t __fastcall VrRenderPasses::waterHook(void* main, void* unused) {
    vrPerfMark(VrPerf::WaterHook);
    auto original = game<PassFn>(VrGame::DrawWorldUpdateWater);

    if (!g_renderPasses)
      return original(main, nullptr);

    // 02/11 (user: the scope must not touch the world past its own size): the scope's own view leaves the water's
    // reflection as the eyes drew it
    // 20/11: d3d9.vrScopeCleanPass: a pass of its own draws its own (the next left eye draws the eyes' again)
    if (vrScopeViewDrawing() && !g_renderPasses->m_scopeClean)
      return 0;

    return g_renderPasses->runWater(
      [&] { return original(main, nullptr); });
  }


  uintptr_t __fastcall VrRenderPasses::shadowsHook(void* main, void* unused) {
    vrPerfMark(VrPerf::ShadowsHook);
    auto original = game<PassFn>(VrGame::DrawWorldShadows);

    if (!g_renderPasses)
      return original(main, nullptr);

    return g_renderPasses->runShadows([&] {
      // 13/11 (d3d9.vrTitanNoShadow; user: "that dark shadow on the ground doesn't even show"): BT's root culled only
      // while the game picks and draws the actors' shadow maps (DrawWorldShadows 0x00871290: a light whose caster is
      // culled is culled itself and faded out, as the game does with the player's own node there), put back as it was
      uint8_t* roots[8];
      uint32_t were[8];
      uint32_t count = vrTitanShadowRoots(roots, 8);

      for (uint32_t i = 0; i < count; i++) {
        uint32_t& flags = *reinterpret_cast<uint32_t*>(roots[i] + VrGame::ObjectFlags);
        were[i] = flags & VrGame::ObjectFlagAppCulled;
        flags |= VrGame::ObjectFlagAppCulled;
      }

      // 16/11 (d3d9.vrPvpShadows): the actors' roots culled for this pass only (PvP)
      uintptr_t pvpRoots[PvpShadowMost];
      uint32_t  pvpCount = 0;
      if (g_pvpShadowsOn.load() && VrGameMemory::readable(VrGame::ProcessActors, 4) && VrGameMemory::readable(VrGame::ProcessHighEnd, 4)) {
        auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
        uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
        uintptr_t player = VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
        float px = 0.0f, py = 0.0f;
        if (player && VrGameMemory::readable(player + VrGame::RefLocation, 8)) {
          px = *reinterpret_cast<const float*>(player + VrGame::RefLocation);
          py = *reinterpret_cast<const float*>(player + VrGame::RefLocation + 4);
        }
        // "low": the nearest few keep theirs
        uintptr_t keep[PvpShadowKeep] = { };
        float keepD[PvpShadowKeep] = { 1e30f, 1e30f };
        if (g_pvpShadowMode == 2 && actors && end <= 4096 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * 4)) {
          for (uint32_t i = 0; i < end; i++) {
            uintptr_t actor = actors[i];
            if (!actor || actor == player || !VrGameMemory::readable(actor + VrGame::RefLocation, 8))
              continue;
            float dx = *reinterpret_cast<const float*>(actor + VrGame::RefLocation) - px;
            float dy = *reinterpret_cast<const float*>(actor + VrGame::RefLocation + 4) - py;
            float d = dx * dx + dy * dy;
            for (uint32_t k = 0; k < PvpShadowKeep; k++) {
              if (d < keepD[k]) {
                for (uint32_t m = PvpShadowKeep - 1; m > k; m--) { keepD[m] = keepD[m - 1]; keep[m] = keep[m - 1]; }
                keepD[k] = d;
                keep[k] = actor;
                break;
              }
            }
          }
        }
        if (actors && end <= 4096 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * 4)) {
          for (uint32_t i = 0; i < end && pvpCount < PvpShadowMost; i++) {
            uintptr_t actor = actors[i];
            if (!actor || actor == player || actor == keep[0] || actor == keep[1] || !VrGameMemory::readable(actor + 0x64, 4))
              continue;
            uintptr_t state = *reinterpret_cast<const uintptr_t*>(actor + 0x64);
            if (!state || !VrGameMemory::readable(state + 0x14, 4))
              continue;
            uintptr_t root = *reinterpret_cast<const uintptr_t*>(state + 0x14);
            if (!root || !VrGameMemory::readable(root + VrGame::ObjectFlags, 4))
              continue;
            uint32_t& flags = *reinterpret_cast<uint32_t*>(root + VrGame::ObjectFlags);
            if (flags & VrGame::ObjectFlagAppCulled)
              continue;
            flags |= VrGame::ObjectFlagAppCulled;
            pvpRoots[pvpCount++] = root;
          }
        }
      }

      auto start = std::chrono::high_resolution_clock::now();
      uintptr_t result = original(main, nullptr);
      double ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start).count();

      for (uint32_t i = 0; i < pvpCount; i++) {
        uint32_t& flags = *reinterpret_cast<uint32_t*>(pvpRoots[i] + VrGame::ObjectFlags);
        flags &= ~VrGame::ObjectFlagAppCulled;
      }

      for (uint32_t i = 0; i < count; i++) {
        uint32_t& flags = *reinterpret_cast<uint32_t*>(roots[i] + VrGame::ObjectFlags);
        flags = (flags & ~VrGame::ObjectFlagAppCulled) | were[i];
      }

      vrTitanShadowPassDone(ms, count);

      // The before/after: every 1800 passes, and at each PvP switch
      g_shadowWindowMs += ms;
      g_shadowWindowPeak = std::max(g_shadowWindowPeak, ms);
      g_shadowWindowPasses++;
      g_shadowWindowCulled += pvpCount;
      if (g_shadowWindowPasses >= 1800)
        shadowWindowLog("janela de 1800 passes");
      return result;
    });
  }


  uintptr_t __fastcall VrRenderPasses::sceneHook(void* main, void* unused,
      uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) {
    vrPerfMark(VrPerf::SceneHook);
    auto original = game<Pass4Fn>(VrGame::DrawWorldDrawScene);

    if (!g_renderPasses)
      return original(main, nullptr, a, b, c, d);

    // 29/10: the shot's flash lights the world from the muzzle in the hand (vr_weapon_hand.cpp)
    vrMuzzleFlashLightToWorld();

    // 12/11: the other players' Pip-Boys: each one's glow by his own light, his live screen (for this pass only)
    vrPipRemoteSceneBegin();

    // 19/11: FSR temporal's motion vectors from the camera exactly as this eye's scene is drawn with it
    if (g_renderPasses->m_eye <= 1 && !vrScopeViewDrawing() && vrFsr2Wanted() && g_renderPasses->m_camera.acquire())
      vrFsr2NoteSceneCamera(g_renderPasses->m_eye, g_renderPasses->m_camera.save());

    // 19/11: FSR 3.1's soft alpha-tested edges, the eye's scene only (not the interface, nor the scope's own view)
    g_vrSoftAlphaNow = g_vrSoftAlpha > 0.0f && g_renderPasses->m_eye <= 1 && !vrScopeViewDrawing() && vrFsr2Wanted();

    // 05/12 round 3 (vr_actor_mask.cpp): the eye's scene's skinned draws into the actor mask (off unless d3d9.vrUpscalerHostActorMask)
    // 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1): also with FSR 1, for the Frame Gen's own motion (the mask draws only while it captures)
    bool actorMask = g_renderPasses->m_eye <= 1 && !vrScopeViewDrawing() && (vrFsr2Wanted() || vrActorMaskFsr1On());

    if (actorMask)
      vrActorMaskSceneBegin(g_renderPasses->m_eye);

    uintptr_t drawn = g_renderPasses->runPass(VrRenderPass::Scene,
      [&] { return original(main, nullptr, a, b, c, d); });

    g_vrSoftAlphaNow = false;

    if (actorMask)
      vrActorMaskSceneEnd();

    vrPipRemoteSceneEnd();

    // 05/11: before anything reads the scene: the bloom would spread a wrong pixel into a blinking blob
    vrPerfMark(VrPerf::SceneHdrScrub);
    vrHdrScrub();
    vrPerfMark(VrPerf::SceneWounds);

    // 28/10: the wounds opened into the bodies just drawn, from the eye's camera
    if (g_renderPasses->m_camera.acquire()) {
      VrGameCameraState camera = g_renderPasses->m_camera.save();
      vrWoundsDraw(camera.rotation, camera.translation, camera.frustum);

      // 23/11 (MODWVR's body map): the blood painted on our body drawn over its skin, from the eye's camera
      if (g_renderPasses->m_eye <= 1 && !vrScopeViewDrawing()) {
        vrBodyMapDrawWorld(camera);
        // 23/11: MODWVR's blood in the air and its stains
        vrBloodDrawWorld(camera);
      }
    }

    vrPerfMark(VrPerf::SceneHookEnd);
    return drawn;
  }


  void vrSetFirstPersonDepth(bool enabled) {
    g_firstPersonDepth = enabled;
    Logger::info(enabled ? "VR: The first-person gun and arms go into the world's depth (d3d9.vrFirstPersonDepth)"
                         : "VR: The first-person gun and arms are drawn over the world, as the game does (d3d9.vrFirstPersonDepth)");
  }


  namespace {
    // 13/11: the first-person passes, and whether the game had set each up (Main_DrawWorld_MTSetup1stPerson's flag 0x011DE9D1)
    uint32_t g_fpPassCalls = 0, g_fpPassSetUp = 0, g_fpPassNotSetUp = 0;
    constexpr uintptr_t FirstPersonSetUpFlag = 0x011DE9D1;
  }


  void vrFirstPersonPassStats(uint32_t& calls, uint32_t& setUp, uint32_t& notSetUp) {
    calls    = g_fpPassCalls;
    setUp    = g_fpPassSetUp;
    notSetUp = g_fpPassNotSetUp;
  }


  bool vrFirstPersonDrawShift(VrVector3& shift);   // vr_weapon_hand.cpp


  uintptr_t __fastcall VrRenderPasses::firstPersonHook(void* main, void* unused,
      uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) {
    vrPerfMark(VrPerf::FirstPersonHook);
    auto original = game<Pass4Fn>(VrGame::DrawWorldFirstPerson);

    g_fpPassCalls++;

    if (VrGameMemory::readable(FirstPersonSetUpFlag, 1))
      (*reinterpret_cast<const uint8_t*>(FirstPersonSetUpFlag) ? g_fpPassSetUp : g_fpPassNotSetUp)++;

    if (!g_renderPasses)
      return original(main, nullptr, a, b, c, d);

    // 27/10: the scope's own view: the world kept before the gun is drawn; the gun, the arms (and the image space
    // effects after them) not drawn for it, the frame is never shown (the game reads neither pass's result)
    if (vrScopeViewDrawing()) {
      vrScopeViewTake();
      vrScopeNoteOwnTaken(vrScopeViewTaken(), "the first-person pass");

      // 05/12 (user: the Drivables' green marking for sniper scopes; vr_thermal_heat.cpp): with the scopes' marking on, the actors and vehicles
      // inside the scope's view drawn now with its camera, its depth (the world, no gun) still bound; the square its picture was kept from kept
      {
        RECT source = { };

        if (vrThermalScopeMode() != 0 && vrScopeOwnViewSource(source) && g_renderPasses->m_camera.acquire())
          vrThermalScopePass(g_renderPasses->m_camera.save(), source);
      }

      // 20/11: d3d9.vrScopeDumpImage: one frame with the first-person pass run (diagnostic)
      if (vrScopeDiagVariant() == 3)
        return original(main, nullptr, a, b, c, d);

      // 20/11: like an eye: the first-person pass run, its model culled
      // 20/11 (CAUSE PROVEN by the test of 66b523c29c16, logs-2011\luneta-l7.log: the left eye after a scope pass that skips the game's
      // first-person pass (Main::DrawWorld_MTRender1stPerson 0x00875110) is dark, mean 0.07; with that pass run, its model culled or not
      // (dump L4 0.113, L7 0.129) as bright as after no scope pass (L2 0.121); the image space alone (L5 0.071) no help): d3d9.vrScopeRunFirstPerson,
      // the scope's own view runs the first-person pass with the first-person model culled (its picture is already kept above, the tracers hidden)
      if (vrScopeDiagVariant() == 5 || (vrScopeRunFirstPerson() && !vrScopeHealing() && vrScopeDiagVariant() == 0)) {
        static bool told = false;

        if (!told && vrScopeDiagVariant() == 0) {
          told = true;
          Logger::info("VR: Scopes: d3d9.vrScopeRunFirstPerson: the scope's own view runs the game's first-person pass (0x00875110) with the first-person model culled, as an eye does (the next eye is no longer left dark; proven by the dump's L4/L7 of 20/11)");
        }

        uint8_t* who = VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<uint8_t* const*>(VrGame::Player) : nullptr;
        uint8_t* fp  = who && VrGameMemory::readable(reinterpret_cast<uintptr_t>(who) + VrGame::PlayerFirstPersonRoot, 4)
          ? *reinterpret_cast<uint8_t* const*>(who + VrGame::PlayerFirstPersonRoot) : nullptr;
        uint32_t* flags = fp && VrGameMemory::readable(reinterpret_cast<uintptr_t>(fp) + VrGame::ObjectFlags, 4)
          ? reinterpret_cast<uint32_t*>(fp + VrGame::ObjectFlags) : nullptr;
        uint32_t was = flags ? *flags : 0;

        if (flags)
          *flags |= VrGame::ObjectFlagAppCulled;

        uintptr_t result = original(main, nullptr, a, b, c, d);

        if (flags)
          *flags = (*flags & ~VrGame::ObjectFlagAppCulled) | (was & VrGame::ObjectFlagAppCulled);

        return result;
      }

      // 20/11: d3d9.vrScopeLightReset: the first-person pass skipped, its tail done (see scopeLightReset)
      if (vrScopeLightReset()) {
        std::string before = g_scopeResets + 1 < 300 ? std::string() : lightText(worldShadowNode());
        bool done = scopeLightReset();
        g_scopeResets++;

        if (g_scopeResets == 1)
          Logger::info(str::format("VR: Scopes: d3d9.vrScopeLightReset: the scope pass skips the game's first-person pass (0x00875110); its end done instead: ",
            "the world shadow scene node's eye position (0x00870790, +0x1F0) set to the world camera's parent's place and its lighting offset ",
            "(0x008750E0, +0x1E4) to 0x011F426C, when the first-person flag 0x011DE9D1 is set (", done ? "done" : "not needed", ")"));

        if (g_scopeResets == 300) {
          g_lightProof = 1;
          Logger::info(str::format("VR: Scopes: light reset proof: the right eye's end: ", g_rightEyeLight, " | the scope pass, its first-person pass skipped, BEFORE the reset: ",
            before, " | AFTER the reset (", done ? "done" : "not needed", "): ", lightText(worldShadowNode())));
        }
      }

      return 0;
    }

    // 27/10: the world around a scope's aim point kept before the gun is drawn, magnified in its eyepiece after
    uint32_t eye = g_renderPasses->m_eye;
    bool scope = false;

    if (eye != NoEye && vrScopeWanted() && g_renderPasses->m_camera.acquire()) {
      VrGameCameraState state = g_renderPasses->m_camera.save();
      scope = vrScopeBeforeFirstPerson(eye, g_renderPasses->m_camera.readPose(), state.frustum);
    }

    // 28/10: the gun and arms drawn into the world's depth, their camera with the world camera's frustum
    VrGameCamera firstPerson;
    VrGameCameraState firstPersonWas = { };
    bool keep = false;

    if (g_firstPersonDepth && eye != NoEye && g_renderPasses->m_camera.acquire()) {
      void* camera = *reinterpret_cast<void**>(static_cast<uint8_t*>(main) + VrGame::MainFirstPersonCamera);

      if (camera && !g_renderPasses->m_camera.isCamera(camera)) {
        VrGameCameraState world = g_renderPasses->m_camera.save();
        firstPerson.attach(camera);
        firstPersonWas = firstPerson.save();
        VrGameCameraState placed = firstPersonWas;
        std::memcpy(placed.frustum, world.frustum, sizeof(placed.frustum));
        firstPerson.restore(placed);
        keep = true;

        if (!g_loggedKeep) {
          g_loggedKeep = true;
          Logger::info(str::format("VR: The first-person gun and arms are drawn into the world's depth (their near plane ",
            firstPersonWas.frustum[4], " -> ", world.frustum[4], ", far ", firstPersonWas.frustum[5], " -> ", world.frustum[5], ")"));
        }
      }
    }

    g_vrKeepWorldDepth = keep;

    vrBodyNakedFirstPerson(true);
    // 12/11: the closed Pip-Boy's glass shows the last image of the open one, for this pass only
    vrPipBoyGlassBeginFirstPerson();

    // 08/12 (objmv0812): the arms', gun's and Pip-Boy's own motion into the actor mask too (nothing unless d3d9.vrObjectMotionVectors)
    bool fpObjectMotion = eye <= 1 && !scope && (vrFsr2Wanted() || vrActorMaskFsr1On());   // 10/12 (npcfg1012)

    if (fpObjectMotion)
      vrActorMaskFirstPersonBegin(eye);

    // 10/12 (yawwarp2-1012, d3d9.vrRepeatYawWarp): the world's depth (MSAA 2x, resolved to the nearest sample) kept around this pass for
    // the repeated slots' warp; the one bound at the eye's copy is another (log 0057: 'multisample 0', near_pct 0 in every window, as
    // FSR 3.1's depth was all far on 19/11). Before the pass: the cabin and car (the game's first-person clear empties the depth here
    // unless its call was taken - 'The depth clear of the first-person render was not found'); after it: the arms and gun, drawn with
    // the world's frustum (d3d9.vrFirstPersonDepth), so the same near/far
    const bool yawDepth = eye <= 1 && !scope && !vrScopeViewDrawing() && vrYawWarpWanted();
    float yawNear = 0.0f, yawFar = 0.0f;

    if (yawDepth && g_renderPasses->m_camera.acquire()) {
      const VrGameCameraState worldNow = g_renderPasses->m_camera.save();
      yawNear = worldNow.frustum[4];
      yawFar = worldNow.frustum[5];
    }

    if (yawDepth && (!g_renderPasses->m_config.handsDepthTest || !keep)) {
      VrGpuZone gpuZone("yawwarp_scene_depth", true);   // 10/12 (cpu1012c, d3d9.vrGpuPassTimes, measure only)
      vrYawWarpSceneDepth(eye, false, yawNear, yawFar);
    }

    uintptr_t result = g_renderPasses->runPass(VrRenderPass::FirstPerson,
      [&] { return original(main, nullptr, a, b, c, d); });

    if (yawDepth && keep) {
      VrGpuZone gpuZone("yawwarp_scene_depth", true);   // 10/12 (cpu1012c, d3d9.vrGpuPassTimes, measure only)
      vrYawWarpSceneDepth(eye, true, yawNear, yawFar);
    }

    if (fpObjectMotion)
      vrActorMaskFirstPersonEnd();

    vrPipBoyGlassEndFirstPerson();
    vrBodyNakedFirstPerson(false);

    // 23/11 (MODWVR's body map): the blood painted on our first-person arms drawn over them with the camera the game drew them
    // with (its first-person camera: the arms' frame and frustum); the test of 0563ee3c1800 drew it with the world's ('floating')
    if (eye <= 1 && !scope && g_renderPasses->m_camera.acquire()) {
      VrGameCameraState worldEye = g_renderPasses->m_camera.save(), armsEye = worldEye;
      void* fpCamera = *reinterpret_cast<void**>(static_cast<uint8_t*>(main) + VrGame::MainFirstPersonCamera);
      bool hasArms = fpCamera && !g_renderPasses->m_camera.isCamera(fpCamera);

      if (hasArms) {
        VrGameCamera armsCamera;
        armsCamera.attach(fpCamera);
        armsEye = armsCamera.save();
      }

      vrBodyMapDrawFirstPerson(worldEye, hasArms ? &armsEye : nullptr);
    }

    // 04/12 later (user: "people and creatures must glow"; vr_thermal_heat.cpp): with the Vertibird's thermal view on, this eye's warm
    // bodies drawn now, the scene's depth (the gun and arms in it) still bound for their depth test, with the eye's own world camera
    if (eye <= 1 && !scope && g_renderPasses->m_camera.acquire())
      vrThermalHeatPass(eye, g_renderPasses->m_camera.save());

    // 19/11 (FSR 3.1's depth was all far): the scene's depth, the gun and arms in it, kept before the image space
    if (eye <= 1 && !scope && vrFsr2Wanted())
      vrFsr2KeepSceneDepth(eye);

    g_vrKeepWorldDepth = false;

    if (keep)
      firstPerson.restore(firstPersonWas);

    // 02/11 (user: held to the eye and taken away, the scope's glow stays over the world): drawn after the image space
    // (imageSpaceHook), not before its exposure and bloom; at once if no image space follows
    if (scope)
      g_scopePendingEye = eye;

    return result;
  }


  namespace {
    using ImageSpaceManagerFn = void* (*)();
    using ImageSpaceGetEffectFn = uint8_t* (__fastcall*)(void* manager, void* unused, uint32_t id);
  }


  uintptr_t __fastcall VrRenderPasses::imageSpaceHook(void* main, void* unused,
      uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) {
    vrPerfMark(VrPerf::ImageSpaceHook);
    auto original = game<Pass4Fn>(VrGame::DrawWorldImageSpace);

    if (!g_renderPasses)
      return original(main, nullptr, a, b, c, d);

    // 27/10: not for the scope's own view (its picture is kept before them; the eyes' adaptation is not moved by it)
    // 20/11: d3d9.vrScopeDumpImage: one frame with it run (diagnostic)
    if (vrScopeViewDrawing())
      return vrScopeDiagVariant() == 4 || vrScopeDiagVariant() == 5 ? original(main, nullptr, a, b, c, d) : 0;

    // 06/11 (double vision and blurs centred on the screen do not fuse in two eyes: image-modifiers notes, 26 records with
    // double vision, 39 with radial blur, 7 with motion blur): out, the manager's own values given to the game's globals
    // each frame (0x00B8D020); the plain full-screen blur, the fades and the tints stay
    if (g_vrComfortEffects) {
      static const bool sane = VrGameMemory::readable(VrGame::ImageSpaceManagerSingleton, 1);
      void* manager = sane ? game<ImageSpaceManagerFn>(VrGame::ImageSpaceManagerSingleton)() : nullptr;

      if (manager) {
        *reinterpret_cast<float*>(0x01202400) = 0.0f;   // the double vision

        for (uint32_t id : { 5u, 6u, 12u }) {           // depth radial blur, radial blur, motion blur
          auto* effect = game<ImageSpaceGetEffectFn>(VrGame::ImageSpaceGetEffect)(manager, nullptr, id);

          if (effect && VrGameMemory::readable(reinterpret_cast<uintptr_t>(effect) + 4, 1)) {
            static uint32_t told = 0;

            if (effect[4] && !(told & (1u << id))) {
              told |= 1u << id;
              Logger::info(str::format("VR: A screen effect that does not fuse in two eyes left out (image space effect ", id, ")"));
            }

            effect[4] = 0;
          }
        }
      }
    }

    // 18/11 (test of 3ac6: the third-person scope panel stayed empty; the log: 'waits for its own view' and 'the scope's own view drawn' 3 times
    // in all): the scope's own view is kept at the first-person pass, which the game skips in the third person: kept here then, before
    // the image space (as the first-person pass keeps it: the world, no gun)
    if (vrScopeViewDrawing()) {
      if (!vrScopeViewTaken()) {
        vrScopeViewTake();
        vrScopeNoteOwnTaken(vrScopeViewTaken(), "the image space");

        // 05/12: the scopes' marking, as at the first-person pass (the third person: no first-person pass)
        RECT source = { };

        if (vrThermalScopeMode() != 0 && vrScopeOwnViewSource(source) && g_renderPasses->m_camera.acquire())
          vrThermalScopePass(g_renderPasses->m_camera.save(), source);
      }

      return g_renderPasses->runPass(VrRenderPass::ImageSpace, [&] { return original(main, nullptr, a, b, c, d); });
    }

    // 18/11: the power armour's third-person scope panel begun here when the first-person pass did not (the third person)
    if (g_scopePendingEye == NoEye && g_renderPasses->m_eye != NoEye && vrScopePanelActive() && g_renderPasses->m_camera.acquire()) {
      VrGameCameraState state = g_renderPasses->m_camera.save();
      uint32_t eye = g_renderPasses->m_eye;

      if (vrScopeBeforeFirstPerson(eye, g_renderPasses->m_camera.readPose(), state.frustum)) {
        g_scopePendingEye = eye;
        g_panelDoneEye = eye;
        static uint32_t said = 0;

        if (said++ < 3)
          Logger::info("VR: Scopes: the third-person panel begun at the image space (no first-person pass)");
      }
    }

    uintptr_t result = g_renderPasses->runPass(VrRenderPass::ImageSpace,
      [&] { return original(main, nullptr, a, b, c, d); });

    // 19/11: d3d9.vrScopeDumpImage: the left eye's picture, before any glass is laid on it
    uint32_t passEye = g_renderPasses->m_eye;

    if (passEye == 0)
      vrScopeLeftEyeDiag(false);

    // 02/11: the scope's picture after the image space
    if (g_scopePendingEye != NoEye) {
      uint32_t eye = g_scopePendingEye;
      g_scopePendingEye = NoEye;
      vrScopeAfterImageSpace(eye);
    }

    // 19/11: d3d9.vrScopeDumpImage: the left eye's picture again, after any glass was laid on it
    if (passEye == 0)
      vrScopeLeftEyeDiag(true);

    return result;
  }


  void __fastcall VrRenderPasses::firstPersonClearHook(void* renderer, void* unused,
      const void* rect, uint32_t flags) {
    // The world's depth stays for the first-person model
    if (g_renderPasses && g_renderPasses->m_config.handsDepthTest)
      flags &= ~VrGame::ClearDepthBuffer;

    if (flags)
      game<ClearFn>(VrGame::RendererClearBuffer)(renderer, nullptr, rect, flags);
  }


  void __cdecl VrRenderPasses::sceneCullHook(void* camera, void* scene, void* culler) {
    vrPerfMark(VrPerf::SceneCull);

    if (!g_renderPasses) {
      game<SceneCullFn>(AccumulateSceneFn)(camera, scene, culler);
      return;
    }

    g_renderPasses->cullScene(camera, scene, culler);
  }


  void VrRenderPasses::cullScene(void* camera, void* scene, void* culler) {
    auto original = game<SceneCullFn>(AccumulateSceneFn);
    uint32_t eye = m_eye;

    // Not an eye (a panel's frame), or the scope's own view: as the game does, not timed
    if (eye > 1 || vrScopeViewDrawing()) {
      original(camera, scene, culler);
      return;
    }


    bool& seen = eye == 0 ? g_cullLeftSeen : g_cullRightSeen;
    bool first = !seen;
    seen = true;

    // 24/11 (d3d9.vrSinglePass): each eye's own camera at its first culling of the frame (the right eye's place relative to the left)
    bool sp = g_singlePass.load() && g_singlePassHooks;

    if (first && m_camera.acquire() && m_camera.isCamera(camera))
      spNoteEye(eye, m_camera.save(), g_cullFrame);

    // 25/11: the last frame's billboards let go
    if (first && eye == 0)
      spReleaseBillboards();

    if (sp && first && eye == 0 && multiThreadedRendering())
      g_spWin.reasons[SpMultiThreaded]++;

    auto start = high_resolution_clock::now();
    auto elapsed = [&start] {
      return std::chrono::duration<double, std::milli>(high_resolution_clock::now() - start).count();
    };

    // 25/11: d3d9.vrOcclusionCulling (upstream v1.0 port): the eye's own walk, its own answers (as upstream)
    auto ownWalk = [&] {
      bool occ = VrOcclusionCulling::walkBegin(camera, culler, false);
      original(camera, scene, culler);

      if (occ)
        VrOcclusionCulling::walkEnd();
    };

    if (!(m_config.cullOnce || sp) || !first || multiThreadedRendering() || !scene || !culler) {
      ownWalk();
      { double spMs = elapsed(); g_perf.cullMs[eye] += spMs; g_spWin.cullMs[eye] += spMs; }
      return;
    }

    void* accumulator = *reinterpret_cast<void* const*>(static_cast<uint8_t*>(culler) + CullerAccumulator);

    if (eye == 0 && sp) {
      // 24/11: d3d9.vrSinglePass: the left eye's own walk with the planes of a view holding both eyes, its list kept for the right eye
      releaseCullRecord();
      const char* why = nullptr;
      uint32_t reason = SpReasonCount;
      SpCamera combined;

      if (!accumulator || !m_camera.acquire())
        reason = SpNoView;
      else if (!m_camera.isCamera(camera))
        reason = SpNotWorld;
      else if (!g_spRel.valid || g_spLeftFrame != g_cullFrame)
        reason = SpNoRight;
      else if ((why = spCombine(g_spLeft, spRightFrom(g_spLeft, g_spRel), combined)) != nullptr)
        reason = SpNoCombined;
      else if (!recordWith(accumulator))
        reason = SpNoTable;

      if (reason != SpReasonCount) {
        g_spWin.reasons[reason]++;

        if (why)
          g_spWin.combinedWhy = why;

        ownWalk();
        double ms = elapsed();
        g_perf.cullMs[0]  += ms;
        g_spWin.cullMs[0] += ms;
        return;
      }

      g_spWalk.active    = true;
      g_spWalk.culler    = culler;
      g_spWalk.camera    = &m_camera;
      g_spWalk.combined  = combined;
      g_spWalk.planesSet = false;
      g_spWalk.grouped   = 0;
      g_recordingAcc = accumulator;
      g_cull.objects.reserve(8192);
      // 25/11: d3d9.vrOcclusionCulling: the walk for both eyes leaves out only what both eyes' answers find covered
      bool occ = VrOcclusionCulling::walkBegin(camera, culler, true);
      original(camera, scene, culler);

      if (occ)
        VrOcclusionCulling::walkEnd();

      g_recordingAcc = nullptr;
      *reinterpret_cast<const uintptr_t**>(accumulator) = g_tableCopied;
      g_spWalk.active = false;
      g_spWalk.camera = nullptr;

      g_cull.scene       = scene;
      g_cull.culler      = culler;
      g_cull.accumulator = accumulator;
      g_cull.frame       = g_cullFrame;
      g_cull.leftMs      = elapsed();
      g_cull.singlePass  = true;
      bool billboardsOk  = !g_spBillboards || (g_spBillboardHook && !g_spBillboardOverflow);
      g_cull.ready       = !g_cull.objects.empty() && g_spWalk.planesSet && !g_spWalk.grouped && billboardsOk;

      // 10/12 (replay1012), d3d9.vrSecondEyeReplay: this frame's two eyes (the right one as the walk foresaw it)
      if (g_cull.ready && vrRepOn())
        vrRepNoteLeft(g_cullFrame, spRep(g_spLeft), spRep(spRightFrom(g_spLeft, g_spRel)));
      g_spCombined       = combined;
      g_perf.cullMs[0]  += g_cull.leftMs;
      g_spWin.cullMs[0] += g_cull.leftMs;

      if (!g_spWalk.planesSet) {
        g_spWin.reasons[SpNoPlanes]++;
      } else if (g_spWalk.grouped) {
        g_spWin.reasons[SpGrouped]++;
      } else if (!billboardsOk) {
        g_spWin.reasons[SpNoBillboards]++;
      } else {
        g_spWin.widthRatio += (combined.fr[1] - combined.fr[0]) / std::max(1e-3, g_spLeft.fr[1] - g_spLeft.fr[0]);
        g_spWin.widths++;
      }

      static bool told = false;

      if (!told && g_cull.ready) {
        told = true;
        double d[3];
        spLocal(g_spLeft, combined.pos, d);
        Logger::info(str::format("VR: Single pass: the left eye walked the world for both eyes, ", g_cull.objects.size(),
          " objects kept for the right eye; the planes' camera ", fixed(d[0] / VrGameUnitsPerMetre * 100.0), " cm ahead, ",
          fixed(d[2] / VrGameUnitsPerMetre * 100.0), " cm right of the left eye, tangents left/right/top/bottom ",
          fixed(combined.fr[0]), "/", fixed(combined.fr[1]), "/", fixed(combined.fr[2]), "/", fixed(combined.fr[3]), " (the left eye's ",
          fixed(g_spLeft.fr[0]), "/", fixed(g_spLeft.fr[1]), "/", fixed(g_spLeft.fr[2]), "/", fixed(g_spLeft.fr[3]), "), near ",
          fixed(combined.fr[4]), " far ", combined.fr[5], " (the left eye's ", fixed(g_spLeft.fr[4]), " / ", g_spLeft.fr[5], ")"));
      }

      return;
    }

    if (eye == 0) {
      // The left eye: culled from the head with the view of both eyes, what it registers kept for the right eye
      releaseCullRecord();

      VrGameCameraPose pose;
      VrGameFrustum frustum;
      VrGameCameraState eyeCamera;
      const char* refused = nullptr;

      if (!accumulator || !m_camera.acquire() || !m_view || !m_view(pose, frustum))
        g_perf.noView++, refused = "view";
      else if (!m_camera.isCamera(camera))
        g_perf.notWorldCamera++, refused = "camera";
      else if (!eyeAtView(eyeCamera = m_camera.save(), pose))
        g_perf.leftAway++, refused = "away";
      else if (!recordWith(accumulator))
        g_perf.noTable++, refused = "table";

      if (refused) {
        ownWalk();
        { double spMs = elapsed(); g_perf.cullMs[0] += spMs; g_spWin.cullMs[0] += spMs; }
        return;
      }

      // 25/11: d3d9.vrOcclusionCulling: begun at the eye (its place recorded), walked from the head for both eyes
      bool occ = VrOcclusionCulling::walkBegin(camera, culler, true);
      m_camera.apply(pose, frustum);
      g_recordingAcc = accumulator;
      g_cull.objects.reserve(8192);
      original(camera, scene, culler);

      if (occ)
        VrOcclusionCulling::walkEnd();

      g_recordingAcc = nullptr;
      *reinterpret_cast<const uintptr_t**>(accumulator) = g_tableCopied;
      m_camera.restore(eyeCamera);

      g_cull.scene       = scene;
      g_cull.culler      = culler;
      g_cull.accumulator = accumulator;
      g_cull.frame       = g_cullFrame;
      g_cull.pose        = pose;
      g_cull.leftMs      = elapsed();
      g_cull.ready       = !g_cull.objects.empty();
      g_cull.singlePass  = false;
      { double spMs = g_cull.leftMs; g_perf.cullMs[0] += spMs; g_spWin.cullMs[0] += spMs; }

      static bool told = false;

      if (!told && g_cull.ready) {
        told = true;
        Logger::info(str::format("VR: Perf: cull once: the left eye culled the world for both eyes, ", g_cull.objects.size(),
          " objects kept for the right eye (d3d9.vrCullOnce)"));
      }
      return;
    }

    // The right eye: the game's own start of the pass (its accumulator, this eye's camera), the walk of the scene left out
    // (its root culled for the call), then the left eye's objects registered again
    bool usable = g_cull.ready && g_cull.frame == g_cullFrame && g_cull.scene == scene && g_cull.culler == culler
               && g_cull.accumulator == accumulator && m_camera.acquire() && m_camera.isCamera(camera);

    if (usable && g_cull.singlePass) {
      // 24/11: d3d9.vrSinglePass: the right eye's ACTUAL view volume inside the planes the left eye walked with, corner by corner
      if (!spHolds(g_spCombined, spFrom(m_camera.save()))) {
        g_spWin.reasons[SpRightOutside]++;
        usable = false;
      }
    } else if (usable && !eyeAtView(m_camera.save(), g_cull.pose)) {
      g_perf.rightAway++;
      usable = false;
    } else if (!usable) {
      g_perf.noRecord++;
    }

    if (!usable) {
      releaseCullRecord();
      ownWalk();
      { double spMs = elapsed(); g_perf.cullMs[1] += spMs; g_spWin.cullMs[1] += spMs; }
      return;
    }

    // 25/11: d3d9.vrOcclusionCulling: the right eye tests the left walk's candidates in its own depth
    VrOcclusionCulling::shareRight(camera);

    uint32_t& flags = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(scene) + VrGame::ObjectFlags);
    uint32_t were = flags & VrGame::ObjectFlagAppCulled;
    flags |= VrGame::ObjectFlagAppCulled;
    original(camera, scene, culler);
    flags = (flags & ~VrGame::ObjectFlagAppCulled) | were;

    // 10/12 (replay1012), d3d9.vrSecondEyeReplay: the left eye's recorded scene run again for this eye: nothing registered (its game call draws
    // nothing, its draws come from the replay)
    bool replayed = g_cull.singlePass && vrRepOn() && vrRepRightDecide(g_cullFrame, spRep(spFrom(m_camera.save())));

    // 25/11: the left walk's billboards turned to this eye's camera (the sun's disc and glare after the sky's update), as its walk would
    if (!replayed && g_cull.singlePass && g_spBillboards) {
      auto turn = reinterpret_cast<BillboardTurnFn>(BillboardRotateFn);

      for (uint8_t* node : g_spBillboardNodes)
        turn(node, nullptr, camera);

      g_spWin.billboards += g_spBillboardNodes.size();
    }

    auto reg = reinterpret_cast<RegisterFn>((*reinterpret_cast<const uintptr_t* const*>(accumulator))[RegisterObjectSlot]);

    if (!replayed) {
      for (uint8_t* object : g_cull.objects)
        reg(accumulator, nullptr, object);
    }

    double ms = elapsed();
    { double spMs = ms; g_perf.cullMs[1] += spMs; g_spWin.cullMs[1] += spMs; }
    g_perf.replays++;
    g_perf.replayMs += ms;
    g_perf.replayLeftMs += g_cull.leftMs;
    g_perf.replayedObjects += g_cull.objects.size();

    if (g_cull.singlePass) {
      g_spWin.replays++;
      g_spWin.replayMs     += ms;
      g_spWin.replayLeftMs += g_cull.leftMs;
      g_spWin.objects      += g_cull.objects.size();
    }

    releaseCullRecord();
  }


  void __cdecl VrRenderPasses::sceneDrawPreHook(void* camera, void* accumulator, uint32_t spu) {
    vrPerfMark(VrPerf::SceneDrawPre);
    uint32_t eye = g_renderPasses ? g_renderPasses->m_eye : NoEye;

    // 19/11: d3d9.vrScopeDumpImage: L, at the left eye's scene draw of A, B and C
    if (eye == 0 && !vrScopeViewDrawing() && vrScopeLeftStage() && g_shotR.valid) {
      memShot(g_shotL);
      g_shotLend.valid = false;
    }

    if (eye > 1 || vrScopeViewDrawing()) {
      // 20/11: d3d9.vrScopeDumpImage: one frame with the scope's scene not drawn (diagnostic)
      if (vrScopeViewDrawing() && vrScopeDiagVariant() == 2)
        return;

      game<SceneDrawFn>(RenderScenePreFn)(camera, accumulator, spu);
      return;
    }

    auto start = high_resolution_clock::now();
    // 10/12 (replay1012), d3d9.vrSecondEyeReplay: the left eye's scene recorded, the right eye's replayed (its game call then draws nothing)
    // 10/12 (cpu1012c, d3d9.vrGpuPassTimes, measure only): the game's opaque scene draw (with the replay) its own zone inside 'scene'
    const uint32_t gpuDraw = g_vrGpuPassOn ? vrGpuPassPush("scene_opaque", false) : ~0u;
    bool repOn  = vrRepOn();
    bool repRec = repOn && eye == 0 && vrRepLeftBegin(0, g_cullFrame, g_renderPasses->m_camera.acquire() && g_renderPasses->m_camera.isCamera(camera));
    bool repRun = repOn && eye == 1 && vrRepRightBegin(0, g_cullFrame);
    game<SceneDrawFn>(RenderScenePreFn)(camera, accumulator, spu);

    if (repOn) {
      double repMs = std::chrono::duration<double, std::milli>(high_resolution_clock::now() - start).count();

      if (repRec)
        vrRepLeftEnd(0, repMs);
      else if (eye == 0)
        vrRepLeftPlain(0, repMs);
      else
        vrRepRightEnd(0, repRun, repMs);
    }

    if (gpuDraw != ~0u)
      vrGpuPassPop(gpuDraw);

    { double spMs = std::chrono::duration<double, std::milli>(high_resolution_clock::now() - start).count(); g_perf.drawMs[eye] += spMs; g_spWin.drawMs[eye] += spMs; }

    // 25/11: d3d9.vrOcclusionCulling (upstream v1.0 port): the depth buffer holds the eye's finished opaque scene: its box tests
    VrOcclusionCulling::afterOpaque(camera);
  }


  void __cdecl VrRenderPasses::sceneDrawPostHook(void* camera, void* accumulator, uint32_t spu) {
    vrPerfMark(VrPerf::SceneDrawPost);
    uint32_t eye = g_renderPasses ? g_renderPasses->m_eye : NoEye;

    if (eye > 1 || vrScopeViewDrawing()) {
      // 20/11: d3d9.vrScopeDumpImage: one frame with the scope's scene not drawn (diagnostic)
      if (vrScopeViewDrawing() && vrScopeDiagVariant() == 2)
        return;

      game<SceneDrawFn>(RenderScenePostFn)(camera, accumulator, spu);
      vrPerfMark(VrPerf::SceneAfterDraw);
      return;
    }

    // 19/11 (item C): the scene before and after its transparent part, for FSR 3.1's reactive mask
    vrFsr2CaptureScene(eye, 0);
    vrMaskDiagSceneBegin(eye);   // 05/12: d3d9.vrMaskDiag (measure only)
    auto start = high_resolution_clock::now();
    // 10/12 (replay1012), d3d9.vrSecondEyeReplay: the left eye's scene recorded, the right eye's replayed (its game call then draws nothing)
    // 10/12 (cpu1012c, d3d9.vrGpuPassTimes, measure only): the game's transparent scene draw (with the replay) its own zone inside 'scene'
    const uint32_t gpuDraw = g_vrGpuPassOn ? vrGpuPassPush("scene_post", false) : ~0u;
    bool repOn  = vrRepOn();
    bool repRec = repOn && eye == 0 && vrRepLeftBegin(1, g_cullFrame, g_renderPasses->m_camera.acquire() && g_renderPasses->m_camera.isCamera(camera));
    bool repRun = repOn && eye == 1 && vrRepRightBegin(1, g_cullFrame);
    game<SceneDrawFn>(RenderScenePostFn)(camera, accumulator, spu);

    if (repOn) {
      double repMs = std::chrono::duration<double, std::milli>(high_resolution_clock::now() - start).count();

      if (repRec)
        vrRepLeftEnd(1, repMs);
      else if (eye == 0)
        vrRepLeftPlain(1, repMs);
      else
        vrRepRightEnd(1, repRun, repMs);
    }

    if (gpuDraw != ~0u)
      vrGpuPassPop(gpuDraw);

    { double spMs = std::chrono::duration<double, std::milli>(high_resolution_clock::now() - start).count(); g_perf.drawMs[eye] += spMs; g_spWin.drawMs[eye] += spMs; }
    vrMaskDiagSceneEnd(eye);
    vrFsr2CaptureScene(eye, 1);

    // 20/11: d3d9.vrScopeDumpImage: the left eye's draw ended (Lend)
    if (eye == 0 && vrScopeLeftStage() && g_shotL.valid)
      memEnd(vrScopeLeftStage());

    vrPerfMark(VrPerf::SceneAfterDraw);
  }

}
