#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <iterator>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_net.h"
#include "vr_perf_probe.h"
#include "vr_eye_quality.h"   // 08/12 (eyeq0812): photos of both eyes at each MARK
#include "vr_item_scripts.h"
#include "vr_nvcoop_bridge.h"
#include "vr_net_give.h"
#include "vr_pvp_hits.h"
#include "vr_net_chat.h"
#include "vr_host_panel.h"
#include "vr_filthy_snacks.h"
#include "vr_creature_ride.h"
#include "vr_game_hotkeys.h"
#include "vr_pipboy_select.h"
#include "vr_crash_log.h"
#include "vr_d3d9_bridge.h"
#include "vr_hdr_scrub.h"
#include "vr_scope.h"
#include "vr_steady_aim.h"
#include "vr_bullet_time.h"
#include "vr_vats_aim.h"
#include "vr_audio_device.h"
#include "vr_game_addresses.h"
#include "vr_game_sound.h"
#include "vr_game_ammo.h"
#include "vr_game_console.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_growth_diag.h"
#include "vr_settings_dump.h"
#include "vr_head_hud.h"
#include "vr_math.h"
#include "vr_climb.h"
#include "vr_modwvr_move.h"   // 09/12 (andar0912)
#include "vr_lens_mask.h"
#include "vr_npc_touch.h"
#include "vr_npc_jiggle.h"
#include "vr_panel_compose.h"
#include "vr_wounds.h"
#include "vr_body_map.h"
#include "vr_nvse.h"
#include "vr_stereo_renderer.h"
#include "vr_repeated_passes.h"
#include "vr_cabin_layout.h"
#include "vr_body.h"
#include "vr_body_match.h"
#include "vr_seated_stand.h"   // 06/12 (seated -> standing)
#include "vr_body_tracking.h"
#include "vr_knife_stuck.h"
#include "vr_magazine_drop.h"
#include "vr_punch_feel.h"   // 07/12 (spidy0712): lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0
#include "vr_reload_styles.h"
#include "vr_chamber_round.h"
#include "vr_gamepad_hook.h"
#include "vr_controller_pad.h"
#include "vr_live_pipboy.h"
#include "vr_pipboy_glass.h"
#include "vr_pipboy_always_on.h"
#include "vr_options_menu.h"
#include "vr_power_armor.h"
#include "vr_pa_helmet.h"
#include "vr_fsr.h"
#include "vr_framegen.h"
#include "vr_yaw_warp.h"   // 10/12 (yawwarp1012)
#include "vr_openxr_backend.h"
#include "vr_fsr2.h"
#include "vr_upscaler_host.h"
#include "vr_mask_diag.h"
#include "vr_weapon_types.h"

namespace dxvk {
  float vrOutputScale();   // vr_system.cpp

  namespace {
    // 19/11: FSR temporal: each eye's camera this frame without the sub-pixel jitter
    VrFsr2View g_fsr2Views[2];

    // 27/11 (d3d9.vrSubmitFullSize: the cost of the larger eye images): the GPU's time of the eye copy (FSR 1 / FSR 3.1 /
    // the plain copy), timestamp pairs in a ring read a few frames later, said every 1800 eyes
    constexpr uint32_t   EyeCopyQueries = 8;
    IDirect3DDevice9*    g_eyeCopyDevice = nullptr;
    Com<IDirect3DQuery9> g_eyeCopyStart[EyeCopyQueries], g_eyeCopyEnd[EyeCopyQueries], g_eyeCopyFreq;
    bool                 g_eyeCopyPending[EyeCopyQueries] = { };
    uint32_t             g_eyeCopyQuery = 0, g_eyeCopyTimed = 0, g_eyeCopyRuns = 0;
    double               g_eyeCopyMs = 0.0, g_eyeCopyMaxMs = 0.0;
    uint64_t             g_eyeCopyTicks = 0;

    uint32_t eyeCopyTimeBegin(IDirect3DDevice9* device) {
      if (g_eyeCopyDevice != device) {
        g_eyeCopyDevice = device;
        g_eyeCopyTicks = 0;
        g_eyeCopyFreq = nullptr;

        for (uint32_t i = 0; i < EyeCopyQueries; i++) {
          g_eyeCopyStart[i] = nullptr;
          g_eyeCopyEnd[i] = nullptr;
          g_eyeCopyPending[i] = false;
          device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &g_eyeCopyStart[i]);
          device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &g_eyeCopyEnd[i]);
        }

        device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_eyeCopyFreq);
      }

      uint32_t q = g_eyeCopyQuery;
      g_eyeCopyQuery = (g_eyeCopyQuery + 1) % EyeCopyQueries;

      if (g_eyeCopyPending[q] && g_eyeCopyStart[q] != nullptr && g_eyeCopyEnd[q] != nullptr) {
        uint64_t a = 0, b = 0;

        if (!g_eyeCopyTicks && g_eyeCopyFreq != nullptr)
          g_eyeCopyFreq->GetData(&g_eyeCopyTicks, sizeof(g_eyeCopyTicks), 0);

        if (g_eyeCopyStart[q]->GetData(&a, sizeof(a), 0) == S_OK && g_eyeCopyEnd[q]->GetData(&b, sizeof(b), 0) == S_OK
         && b > a && g_eyeCopyTicks) {
          double ms = double(b - a) * 1000.0 / double(g_eyeCopyTicks);
          g_eyeCopyMs += ms;
          g_eyeCopyMaxMs = std::max(g_eyeCopyMaxMs, ms);
          g_eyeCopyTimed++;
        }

        g_eyeCopyPending[q] = false;
      }

      if (g_eyeCopyStart[q] != nullptr && g_eyeCopyEnd[q] != nullptr) {
        if (!g_eyeCopyTicks && g_eyeCopyFreq != nullptr)
          g_eyeCopyFreq->Issue(D3DISSUE_END);

        g_eyeCopyStart[q]->Issue(D3DISSUE_END);
      }

      return q;
    }

    void eyeCopyTimeEnd(uint32_t q, IDirect3DSurface9* from, IDirect3DSurface9* into) {
      if (g_eyeCopyStart[q] != nullptr && g_eyeCopyEnd[q] != nullptr) {
        g_eyeCopyEnd[q]->Issue(D3DISSUE_END);
        g_eyeCopyPending[q] = true;
      }

      if (++g_eyeCopyRuns % 1800 == 0 && g_eyeCopyTimed) {
        D3DSURFACE_DESC a = { }, b = { };

        if (from)
          from->GetDesc(&a);
        if (into)
          into->GetDesc(&b);

        Logger::info(str::format("VR: Eye copy: ", g_eyeCopyMs / double(g_eyeCopyTimed), " ms of GPU per eye (longest ", g_eyeCopyMaxMs,
          "), a ", a.Width, "x", a.Height, " game target into a ", b.Width, "x", b.Height, " eye image, ", g_eyeCopyTimed, " eyes timed; Fov Render ",
          vrFsrFovRender(), "%", vrFsrFovRender() > 0 ? " (on: compare with 0% from the VR menu)" : " (off)"));
        g_eyeCopyMs = 0.0;
        g_eyeCopyMaxMs = 0.0;
        g_eyeCopyTimed = 0;
      }
    }
  }
}
#include "vr_hitch_probe.h"
#include "vr_device_probe.h"   // 05/12 (perf-0512): the device calls' counts a window
#include "vr_stats.h"   // 05/12 (perf-0512 round 2)
#include "vr_gpu_pass.h"   // 10/12 (gpupass1012, measure only)
#include "vr_options_file.h"   // 05/12 night (perf-0512): the coalesced save
#include "vr_self_hit.h"
#include "vr_warthog_diag.h"
#include "vr_own_car.h"
#include "vr_own_tank.h"   // 05/12 D: our body hidden in the personal tanks
#include "vr_foreign_menu.h"
#include "vr_drivables.h"
#include "vr_ride_comfort.h"
#include "vr_game_settings.h"
#include "vr_thermal.h"     // 04/12: the Vertibird's thermal view
#include "vr_flashlight.h"   // 06/12: the wrist flashlight (Filthy Flashlight's native path, MIT)
#include "vr_gun_rattle.h"   // 06/12: the gun rattles when shaken (MODWVR's add-on, written again)
#include "vr_vis_holsters.h"   // 07/12: the weapons kept on the body shown where they are (Visible Holsters, written again)
#include "vr_gun_loose.h"       // 07/12 (armasolta0712): the firearm let go flies loose with physics, caught in the air, back to its holster
#include "vr_door_gun.h"    // 04/12: the Vertibird's door minigun
#include "vr_thermal_heat.h" // 04/12 later: the thermal view's warm bodies
#include "vr_plane_physics.h" // 04/12: the airplanes' landing, collision and gear
#include "vr_jet.h"            // 05/12: the personal VTOL jet (model 14)
#include "vr_titan_jump.h"     // 06/12: the Titan's jumps in the third-person view
#include "vr_trigger_hands.h"  // 07/12 (gatilho0712): the trigger's hysteresis, the hands' One-Euro, the two-hand focus
#include "vr_slot_motion.h"     // 07/12 (heli0712): the shown camera slot by slot without our frame gen

namespace dxvk {

  // 19/11: d3d9.vrFireCameraHold (see renderFrame, after vrStaleCameraFix)
  bool g_fireCameraHold = true;

  // 12/11: the Pip-Boy's per-frame diagnostics (d3d9.vrPipBoyFrameDiag, False: they served their purpose)
  extern bool g_vrPipBoyFrameDiag;


  // 12/11: d3d9.vrFreelookLean, the eyes' sideways lean with the head tilted (the extra turn of the Tactical Freelook copy is gone)
  static bool g_freelookLean = true;

  void vrSetFreelookLean(bool on) {
    g_freelookLean = on;
  }

  // 13/11: d3d9.vrCullFromEyes / d3d9.vrCullFromEyesMargin (degrees added to the head's 10 while it is on)
  static bool  g_cullFromEyes = true;
  static float g_cullFromEyesMargin = 0.0872665f;

  static bool g_pvpSpectate = true;

  void vrSetPvpSpectate(bool on) {
    g_pvpSpectate = on;
  }

  // 03/12 (user: "a MARK button: when I see something wrong I hold it and the log gets a clearly marked block"): d3d9.vrMarkButton
  static bool g_markOn = true;
  static std::atomic<uint32_t> g_markCount { 0 };
  static std::atomic<bool> g_markTotalSaid { false };

  static bool g_desktopPresent = true;   // 08/12 (desk0812, d3d9.vrDesktopPresent; vrDesktopPresentConfigure below)

  void vrMarkConfigure(bool on) {
    g_markOn = on;
    Logger::info(str::format("VR: MARK button: ", on ? "on" : "OFF", " (d3d9.vrMarkButton): squeeze BOTH grips, then press Y (left hand) = a 'VR: ===== MARK #N' "
      "block in this log and a short pulse in both controllers (at most once a second; that Y never reaches the game: no Wait, no pause, no VR menu)"));
  }

  void vrMarkLogTotal(const char* why) {
    if (g_markTotalSaid.exchange(true))
      return;

    Logger::info(str::format("VR: MARK button: ", g_markCount.load(), " mark(s) written this session (", why, ")"));
  }

  void vrSetCullFromEyes(bool on, float extraMarginDegrees) {
    g_cullFromEyes = on;
    g_cullFromEyesMargin = std::clamp(extraMarginDegrees, 0.0f, 30.0f) * 0.01745329f;
  }

  void vrTitanGrantReset();
  void vrTitanGrantTick(bool inGame, float dt);
  // 10/12 (tempo1012, vr_game_timer.cpp, d3d9.vrLockFrameTimeNoFg): the game's locked step for our car (else the measured dt)
  float vrGameTimerVehicleDt(float measured);
  // 13/11: vr_titan_wheel.cpp (14/11: B near our BT opens its companion wheel)
  bool vrTitanWheelTick(VrGameStateKind state, float dt, bool buttonsHeld);
  // 30/11: the vehicle menu (vr_vehicle_menu.cpp)
  void vrVehicleMenuFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
    VrGameStateKind state, const std::function<void()>& closeOthers);
  bool vrVehicleMenuOpen();
  bool vrTitanWheelButton(bool b, bool y, bool onFoot, bool piloting, float dt);
  std::string vrTitanWheelHint();
  // 04/12: vr_weapon_hand.cpp, the first-person arms of the last frame (shoulders, elbows, hands) for the MARK block
  std::string vrArmsGeometryLine();
  void vrPipBoyKitReset();
  void vrPipBoyKitTick(bool live, float dt);
  // 18/11: defined further down (the holsters' HUD line), used by the power armour's block in renderFrame
  static void holsterHudMessage(const std::string& text);
  // 18/11 (d3d9.vrPowerArmorThirdStickMove): the right stick's camera snaps, taken by the third person's camera
  static float g_paCamSnap = 0.0f;

  // 29/10: d3d9_device.cpp, the forced alpha to coverage left out (V.A.T.S.)
  extern bool g_vrSuspendAlphaToCoverage;

  namespace {

    // 27/10: the hand's fingers end this far ahead of the controller's grip, along where it points (m)
    constexpr float NpcTouchFingers = 0.09f;

    // 12/11: the camera hold of the Pip-Boy's opening (cm applied this frame, for the diag line)
    float g_pipHoldCm = 0.0f;

    // 12/11: the hold's state, shared with the close diag (phase 0 idle, 1 open, 2 after the close, 3 giving back)
    enum class PipHold { Idle, Holding, After, Fading };
    PipHold   g_pipHoldPhase  = PipHold::Idle;
    VrVector3 g_pipHeldRel    = { };
    VrVector3 g_pipRelNow     = { };
    float     g_pipHoldWeight = 0.0f;
    float     g_pipHoldTimer  = 0.0f;

    // Main::Swap is __thiscall without stack arguments
    using SwapFn = void (__fastcall*)(void* main, void* unused);

    // InterfaceManager::RenderInterface is __thiscall with two stack arguments,
    // which a __fastcall function with an unused second argument matches exactly
    using RenderInterfaceFn = void (__fastcall*)(void* interfaceManager, void* unused,
      void* arg0, uint32_t arg1);

    // The interface cull is __cdecl with three arguments
    using InterfaceCullFn = void (__cdecl*)(void* camera, void* sceneGraph, void* data);

    // MTRenderManager::AddAccumTask is __thiscall with nine stack arguments
    using AccumTaskFn = void (__fastcall*)(void* manager, void* unused,
      uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4,
      uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8);

    // PlaceCamera is __thiscall without arguments
    using PlaceCameraFn = void (__fastcall*)(void* main, void* unused);

    // NiCamera::UpdateWorldData is __thiscall with one stack argument
    using CameraUpdateFn = void (__fastcall*)(void* camera, void* unused, void* updateData);

    VrStereoRenderer* g_stereoRenderer = nullptr;

    // HUD groups shown on the panel in front of the head
    constexpr uintptr_t HeadHudGroups[] = {
      VrGame::HudMessages, VrGame::HudQuestReminder, VrGame::HudSubtitles,
      VrGame::HudRadiationMeter, VrGame::HudXpMeter, VrGame::HudSneakMeter };

    // HUD groups shown on the hands
    constexpr uintptr_t HandHudGroups[] = {
      VrGame::HudHitPoints, VrGame::HudActionPoints, VrGame::HudAmmoTypeLabel,
      VrGame::HudConditionArrows, VrGame::HudInfo };

    // Head pose used to place the panel before the headset reported one:
    // standing at the origin and looking ahead
    constexpr float DefaultHeadHeight = 1.6f;

    // Head rotation the culling view allows for on every side, in radians:
    // the game culls with the head pose of the previous frame
    constexpr float CullingMargin = 0.1745329f;

    // Steepest slope of the line from the head to a dialogue's speaker that
    // the panel follows, in radians
    constexpr float MaxSpeakerPanelPitch = 0.7853982f;

    // Frames, counted once the Pip-Boy is closed, during which the game's
    // Pip-Boy control cannot reopen it after the gaze pressed back
    constexpr uint32_t PipBoyBackReleaseFrames = 3;

    // Pulse on the right controller when a melee swing hits, stronger for
    // a power attack, with its duration in nanoseconds
    constexpr float   MeleeHitHaptic      = 0.5f;
    constexpr float   MeleePowerHaptic    = 1.0f;
    constexpr int64_t MeleeHapticDuration = 40'000'000;

    // Short tick on the right controller when a power attack is charged
    constexpr float   ChargedHaptic         = 0.3f;
    constexpr int64_t ChargedHapticDuration = 15'000'000;

    constexpr uint32_t MaxLoggedPowerHits = 200;

    // Pulses of a throw by hand: a faint one on the left controller when it
    // takes the pin or the lighter reaches the fuse, a firm one when the
    // weapon is armed, and one on the right controller when it leaves
    constexpr float   ThrowTouchHaptic    = 0.15f;
    constexpr float   ThrowArmedHaptic    = 0.6f;
    constexpr float   ThrowReleaseHaptic  = 0.4f;
    constexpr int64_t ThrowHapticDuration = 25'000'000;

    // Pulses of the manual reload: on the left controller when it takes a
    // magazine, on both when the magazine goes in, a faint one when the
    // magazine enters or leaves its well, and a long dull one when no
    // rounds are left behind the back, unlike any other
    constexpr float   MagazineTakenHaptic    = 0.4f;
    constexpr float   MagazineInsertedHaptic = 0.7f;
    constexpr float   MagazineFaintHaptic    = 0.15f;
    constexpr int64_t MagazineHapticDuration = 25'000'000;
    constexpr float   NoRoundsHaptic         = 0.3f;
    constexpr int64_t NoRoundsHapticDuration = 150'000'000;

    // Pulses of the right hand at the holster: a light one when it gets
    // there, a firm one when the weapon goes in or comes out
    constexpr float   HolsterReachedHaptic   = 0.15f;
    constexpr float   HolsterHaptic          = 0.6f;
    constexpr int64_t HolsterHapticDuration  = 25'000'000;

    // A hand taking hold of an object, and letting go of it
    constexpr float   GrabHaptic             = 0.4f;
    constexpr float   ReleaseHaptic          = 0.1f;
    constexpr int64_t GrabHapticDuration     = 20'000'000;

    // The quick wheel opens with the right stick pushed this far down, and
    // stays open while it is pushed at least this far any way
    constexpr float   WheelOpenDeflection    = 0.6f;
    constexpr float   WheelKeepDeflection    = 0.3f;

    // Pulses of the quick wheel and of the ammunition in the left hand:
    // a tick for each cell or type, a firm one when it is used, a long dull
    // one when it is refused
    constexpr float   QuickTickHaptic        = 0.12f;
    constexpr int64_t QuickTickDuration      = 12'000'000;
    constexpr float   QuickUsedHaptic        = 0.5f;
    constexpr int64_t QuickUsedDuration      = 30'000'000;

    /**
     * \brief Checks whether a state has no 3D scene and is shown on the panel
     */
    bool showsPanel(VrGameStateKind state) {
      return state == VrGameStateKind::MainMenu
          || state == VrGameStateKind::Loading;
    }

    /**
     * \brief Converts a rectangle in interface units to pixels of an image
     */
    RECT interfaceToPixels(const VrInterfaceRect& rect, float scale, const D3DSURFACE_DESC& desc) {
      return {
        std::clamp(LONG(std::lround(rect.left   * scale)), LONG(0), LONG(desc.Width)),
        std::clamp(LONG(std::lround(rect.top    * scale)), LONG(0), LONG(desc.Height)),
        std::clamp(LONG(std::lround(rect.right  * scale)), LONG(0), LONG(desc.Width)),
        std::clamp(LONG(std::lround(rect.bottom * scale)), LONG(0), LONG(desc.Height)) };
    }

    VrInterfaceRect pixelsToRect(const RECT& rect) {
      return { float(rect.left), float(rect.top), float(rect.right), float(rect.bottom) };
    }

    RECT rectToPixels(const VrInterfaceRect& rect) {
      return { LONG(rect.left), LONG(rect.top), LONG(rect.right), LONG(rect.bottom) };
    }

    SwapFn            g_originalSwap            = reinterpret_cast<SwapFn>(VrGame::Swap);
    RenderInterfaceFn g_originalRenderInterface = reinterpret_cast<RenderInterfaceFn>(VrGame::RenderInterface);
    InterfaceCullFn   g_originalInterfaceCull   = reinterpret_cast<InterfaceCullFn>(VrGame::InterfaceCull);
    AccumTaskFn       g_originalAccumTask       = reinterpret_cast<AccumTaskFn>(VrGame::AddAccumTask);
    PlaceCameraFn     g_originalPlaceCamera     = reinterpret_cast<PlaceCameraFn>(VrGame::PlaceCamera);
    CameraUpdateFn    g_originalCameraUpdate    = reinterpret_cast<CameraUpdateFn>(VrGame::CameraUpdateWorldData);

    // The module an address is in (for the log)
    std::string moduleOf(uintptr_t address) {
      HMODULE module = nullptr;

      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(address), &module) || !module)
        return "no module";

      char path[MAX_PATH] = { };
      GetModuleFileNameA(module, path, MAX_PATH);
      const char* name = std::strrchr(path, '\\');
      return name ? name + 1 : path;
    }

    // 25/10: a call redirected to the hook, whatever it reaches now: the game's function, or another plugin's hook
    // of it (then called in its place); what it reached is given back
    bool hookCall(uintptr_t site, uintptr_t game, const void* hook, uintptr_t& reached, const char* name) {
      uintptr_t target = 0;

      if (!VrGameMemory::callTarget(site, &target)) {
        Logger::warn(str::format("VR: The game's ", name, " call at 0x", std::hex, site, " is not a call, stereo rendering cannot hook it"));
        return false;
      }

      if (target != game)
        Logger::info(str::format("VR: The game's ", name, " call at 0x", std::hex, site, " already goes to 0x", target,
          std::dec, " (", moduleOf(target), "), the VR hook calls it in its place"));

      reached = target;
      return VrGameMemory::redirectCall(site, target, hook);
    }

  }


  VrStereoRenderer::VrStereoRenderer(IVRBackend& backend, IDirect3DDevice9* device,
    bool showPreview, const VrPanelConfig& panel)
  : m_backend(backend), m_device(device), m_showPreview(showPreview), m_panelConfig(panel),
    m_controls(backend) { }


  VrStereoRenderer::~VrStereoRenderer() {
    // The patched calls stay in place and fall through to the game's own code
    g_stereoRenderer = nullptr;
    vrMarkLogTotal("the VR renderer closed");   // 03/12 (d3d9.vrMarkButton)
    hidePanel();
    hideHud();
    hideHandHud();
  }


  std::unique_ptr<VrStereoRenderer> VrStereoRenderer::install(
          IVRBackend&           backend,
          IDirect3DDevice9*     device,
          bool                  showPreview,
    const VrPanelConfig&        panel,
    const VrTurnConfig&         turn,
          bool                  weaponInHand,
    const VrGameTimerConfig&    timer,
    const VrRenderPassConfig&   passes,
    const VrDeveloperConfig&    developer,
    const VrSwingConfig&        swing) {
    if (g_stereoRenderer)
      return nullptr;

    // Every hook forwards to the game's own function while no renderer is
    // active, so a patch that stays in place after a later one failed is inert
    // 25/10: chained to another plugin's hook of the same call when there is one (JIP LN NVSE and the like)
    uintptr_t reached = 0;
    bool patched = hookCall(VrGame::SwapCallSite, VrGame::Swap,
      reinterpret_cast<const void*>(&VrStereoRenderer::swapHook), reached, "swap");
    g_originalSwap = patched ? reinterpret_cast<SwapFn>(reached) : g_originalSwap;
    reached = 0;

    patched = patched && hookCall(VrGame::RenderInterfaceCallSite, VrGame::RenderInterface,
      reinterpret_cast<const void*>(&VrStereoRenderer::renderInterfaceHook), reached, "interface render");
    g_originalRenderInterface = patched && reached ? reinterpret_cast<RenderInterfaceFn>(reached) : g_originalRenderInterface;
    reached = 0;

    patched = patched && hookCall(VrGame::InterfaceCullCallSite, VrGame::InterfaceCull,
      reinterpret_cast<const void*>(&VrStereoRenderer::interfaceCullHook), reached, "interface cull");
    g_originalInterfaceCull = patched && reached ? reinterpret_cast<InterfaceCullFn>(reached) : g_originalInterfaceCull;
    reached = 0;

    patched = patched && hookCall(VrGame::InterfaceAccumTaskCallSite, VrGame::AddAccumTask,
      reinterpret_cast<const void*>(&VrStereoRenderer::accumTaskHook), reached, "interface accumulation");
    g_originalAccumTask = patched && reached ? reinterpret_cast<AccumTaskFn>(reached) : g_originalAccumTask;
    reached = 0;

    // The camera's placement has three calls and one function to go on to: each must reach the same one
    uintptr_t placeCamera = 0;

    for (uintptr_t site : VrGame::PlaceCameraCallSites) {
      uintptr_t target = 0;

      if (patched && VrGameMemory::callTarget(site, &target) && placeCamera && target != placeCamera) {
        Logger::warn(str::format("VR: The game's camera placement calls reach different functions (0x", std::hex,
          placeCamera, " and 0x", target, " at 0x", site, std::dec, ", ", moduleOf(target), "), stereo rendering cannot hook them"));
        patched = false;
      }

      patched = patched && hookCall(site, VrGame::PlaceCamera,
        reinterpret_cast<const void*>(&VrStereoRenderer::placeCameraHook), reached, "camera placement");
      placeCamera = patched ? reached : placeCamera;
    }

    if (placeCamera)
      g_originalPlaceCamera = reinterpret_cast<PlaceCameraFn>(placeCamera);

    if (patched && VrGameMemory::readable(VrGame::CameraUpdateWorldDataSlot, sizeof(uintptr_t))) {
      uintptr_t entry = *reinterpret_cast<const uintptr_t*>(VrGame::CameraUpdateWorldDataSlot);

      if (entry != VrGame::CameraUpdateWorldData)
        Logger::info(str::format("VR: The camera's world update already goes to 0x", std::hex, entry, std::dec,
          " (", moduleOf(entry), "), the VR hook calls it in its place"));

      patched = VrGameMemory::redirectVirtual(VrGame::CameraUpdateWorldDataSlot, entry,
        reinterpret_cast<const void*>(&VrStereoRenderer::cameraUpdateHook));
      g_originalCameraUpdate = reinterpret_cast<CameraUpdateFn>(entry);
    } else {
      patched = false;
    }

    if (!patched) {
      Logger::info("VR: The game's frame code was not found, stereo rendering is disabled");
      return nullptr;
    }

    std::unique_ptr<VrStereoRenderer> renderer(new VrStereoRenderer(backend, device, showPreview, panel));

    if (!renderer->m_gameState.initialize())
      Logger::info("VR: The game state flags were not found, game state changes are not logged");

    renderer->m_hudAvailable = renderer->m_hudLayers.initialize();
    renderer->m_tileTextureRetry.initialize();

    if (!renderer->m_hudAvailable)
      Logger::info("VR: The HUD layout was not found, the HUD is not shown in the headset");
    else if (!renderer->m_hudLayers.menusFound())
      Logger::info("VR: The menu list was not found, HUD messages are not shown while a menu is open");

    renderer->m_hudMetersAvailable = renderer->m_hudAvailable && renderer->m_hudLayers.rectsFound()
      && renderer->m_hudMeters.initialize();

    if (renderer->m_hudAvailable && !renderer->m_hudMetersAvailable)
      Logger::info("VR: The radiation, XP and sneak meters' layout was not found, they are shown where the game places them on the HUD panel");

    renderer->m_handHudAvailable = renderer->m_hudAvailable && renderer->m_hudLayers.rectsFound();
    renderer->m_promptAvailable  = renderer->m_handHudAvailable
      && renderer->m_activateTarget.initialize();

    if (!renderer->m_handHudAvailable)
      Logger::info("VR: The health bar, compass, action points, ammunition and interaction prompt are not shown in the headset");
    else if (!renderer->m_promptAvailable)
      Logger::info("VR: The activation target was not found, the interaction prompt is not shown in the headset");
    else if (!renderer->m_promptIcon.initialize())
      Logger::info("VR: The prompt's button icon was not found, the prompt shows the activate button at both hands");

    if (!renderer->m_menuScenes.initialize())
      Logger::info("VR: The menu scene functions were not found, menus such as lockpicking show no 3D model in the headset");

    renderer->m_menuBackgroundFound =VrGameMemory::matches(VrGame::StaticMenuBackgroundReadSite,
        VrGame::StaticMenuBackgroundRead, sizeof(VrGame::StaticMenuBackgroundRead))
      && VrGameMemory::readable(VrGame::StaticMenuBackground, 1);

    if (!renderer->m_menuBackgroundFound)
      Logger::info("VR: The menu background setting was not found, menus may show a frozen image of the world");

    renderer->m_controls.setHeadLook(VrHeadLook::install(turn));
    renderer->m_steadyAim = VrSteadyAim::install();

    auto sneak = VrSneak::install();

    if (!sneak)
      Logger::info("VR: The player's sneak state was not found, the player sneaks with the sneak button only");

    renderer->m_controls.setSneak(std::move(sneak));

    if (weaponInHand)
      renderer->m_weaponHand = VrWeaponHand::install();

    // The blade is measured where the weapon is drawn in the hand
    if (renderer->m_weaponHand)
      renderer->m_meleeSwing = VrMeleeSwing::install(swing);

    if (renderer->m_weaponHand)
      renderer->m_handThrow = VrHandThrow::install(*renderer->m_weaponHand);

    if (!renderer->m_handThrow)
      Logger::info("VR: Grenades and thrown weapons are thrown by the game's animation, as with a gamepad");

    if (!renderer->m_meleeSwing)
      Logger::info("VR: Melee weapons are swung by the game's animation, as with a gamepad");
    else
      renderer->m_powerRules = VrPowerAttackRules::install(swing.powerCost);

    if (renderer->m_meleeSwing && !renderer->m_powerRules)
      Logger::warn("VR: The game's power attack rules were not found, melee swings are never power attacks");

    renderer->m_painter    = std::make_unique<VrPainter>(device);
    renderer->m_chargeRing = std::make_unique<VrChargeRing>(*renderer->m_painter, backend);
    renderer->m_gunsight   = std::make_unique<VrPaintPanel>(*renderer->m_painter, backend, VrPanelId::Gunsight);
    renderer->m_planeHud   = std::make_unique<VrPaintPanel>(*renderer->m_painter, backend, VrPanelId::PlaneHud);
    renderer->m_quickWheel = std::make_unique<VrQuickWheel>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_ammoLabel  = std::make_unique<VrAmmoLabel>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_holsterLabels = std::make_unique<VrHolsterLabels>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_netTags    = std::make_unique<VrNetTags>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_pvpFeedback = std::make_unique<VrPvpFeedback>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_vatsLabel  = std::make_unique<VrVatsLabel>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_lootPanel  = std::make_unique<VrLootPanel>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_quickMenu  = std::make_unique<VrQuickMenu>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_lobbyScreen = std::make_unique<VrNetLobbyScreen>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_pvpScreen   = std::make_unique<VrPvpScreen>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_notice     = std::make_unique<VrNotice>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_titanMap   = std::make_unique<VrTitanMap>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_cabinPanel = std::make_unique<VrCabinPanel>(*renderer->m_painter, backend, renderer->m_gameImages);
    renderer->m_vertibirdTurn.setConfig(turn);
    renderer->m_cabinPrompt = std::make_unique<VrPaintPanel>(*renderer->m_painter, backend, VrPanelId::CabinPrompt);
    renderer->m_cabinPromptList = std::make_unique<VrPaintList>(640, 112);

    if (VrGameConsole::install())
      renderer->m_terminal = std::make_unique<VrConsoleTerminal>(*renderer->m_painter, backend);

    renderer->m_handPick = VrHandActivatePick::install();

    if (!renderer->m_handPick)
      Logger::info("VR: The activation pick was not found, the activation target follows the view");

    renderer->m_skyAnchor = VrSkyAnchor::install();

    if (!renderer->m_skyAnchor)
      Logger::warn("VR: The sky placement was not found, the sky is drawn around the camera instead of each eye");

    VrStereoRenderer* self = renderer.get();
    renderer->m_cullingCamera = VrCullingCamera::install(
      [self] (VrGameCameraPose& pose, VrGameFrustum& frustum) { return self->cullingView(pose, frustum); });

    // The gaze finds the Pip-Boy's screen through the free left hand's pose
    renderer->m_pipBoyGazeAvailable = renderer->m_weaponHand && renderer->m_pipBoyControl.initialize();

    if (!renderer->m_pipBoyGazeAvailable)
      Logger::info("VR: The Pip-Boy does not open when the left forearm is looked at");

    renderer->m_pipBoyRender = VrPipBoyRender::install(
      [self] (const VrVector3* shift) { self->setScreenPass(shift); });

    renderer->m_pipBoyAnimation = VrPipBoyAnimation::install();

    if (!renderer->m_pipBoyAnimation)
      Logger::info("VR: The Pip-Boy animation waits were not found, the arm is raised and lowered as in the game");

    renderer->m_weaponDrawn = VrWeaponDrawn::install();
    vrNetMainMenuInstall();
    vrNetCellScriptGuardInstall();

    if (!renderer->m_weaponDrawn)
      Logger::info("VR: The weapon draw code was not found, the weapon is drawn and holstered as in the game");

    renderer->m_comfortSettings = VrComfortSettings::install();

    if (!renderer->m_comfortSettings)
      Logger::info("VR: The idle and kill camera settings were not found, the game may leave the first person");

    renderer->m_npcGaze = VrNpcGaze::install();

    if (!renderer->m_npcGaze)
      Logger::info("VR: The player's look-at location was not found, actors look at the game's camera");

    renderer->m_manualReload = VrManualReload::install();

    if (!renderer->m_manualReload)
      Logger::info("VR: The player's reload was not found, the weapons are reloaded as in the game");

    // 27/10: d3d9.vrPhysicsGrab = False leaves it out (two crashes drawing the first-person model since it came)
    renderer->m_physicsGrab = vrPhysicsGrabWanted() ? VrPhysicsGrab::install() : nullptr;

    if (!vrPhysicsGrabWanted())
      Logger::info("VR: Holding world objects with the hands is off (d3d9.vrPhysicsGrab)");

    if (renderer->m_physicsGrab)
      renderer->m_controls.setGrabByHands(true);
    else
      Logger::info("VR: The game's grab was not found, the right grip grabs as the game's grab key");

    if (renderer->m_manualReload && renderer->m_weaponHand) {
      renderer->m_partHighlight = VrPartHighlight::install(
        [self] (uint8_t*& root, std::vector<uint8_t*>& parts, VrGameWorldTransforms& drawn) {
          return self->m_weaponHand->takeHighlight(root, parts, drawn);
        });

      if (!renderer->m_partHighlight)
        Logger::info("VR: The game's V.A.T.S. highlight was not found, the weapon's parts to work do not glow");
    }

    if (developer.enabled) {
      renderer->m_developerMode = VrDeveloperMode::install(developer.weaponTypes);

      if (renderer->m_developerMode) {
        std::string types;

        for (uint32_t type = 0; type < VrWeaponTypeCount; type++) {
          if (developer.weaponTypes & (1u << type))
            types += str::format(types.empty() ? "" : ", ", vrWeaponTypeName(type));
        }

        Logger::info(str::format("VR: Developer mode is on: god mode, unlimited ammunition and the weapons of type ",
          types.empty() ? "(none)" : types, " after each loading screen"));
      } else
        Logger::warn("VR: The functions the developer mode calls were not found, it is off");
    }

    renderer->m_gameTimer = VrGameTimer::install(timer);

    vrScopeSetDevice(renderer->m_device);

    renderer->m_renderPasses = VrRenderPasses::install(passes,
      [self] (VrGameCameraPose& pose, VrGameFrustum& frustum) { return self->sharedPassView(pose, frustum); });

    if (!renderer->m_renderPasses)
      Logger::info("VR: The world render's passes were not found, they are drawn for each eye and not timed");

    // 25/11: upstream v0.20 port: the passes after the left eye's see no time passing (d3d9.vrRepeatedPassesOnce)
    vrRepeatedPassesInstall();

    // 25/11: upstream v1.0 port: occlusion culling per eye, both eyes' answers for a shared walk (d3d9.vrOcclusionCulling)
    if (vrOcclusionCullingWanted()) {
      renderer->m_occlusion = VrOcclusionCulling::install(renderer->m_device, renderer->m_renderPasses && vrRenderPassesSceneHooked());

      if (renderer->m_occlusion)
        renderer->m_occlusion->setEnabled(true);
    } else {
      Logger::info("VR: Occlusion culling off (d3d9.vrOcclusionCulling False)");
    }

    if (!renderer->m_gameTimer)
      Logger::info("VR: The game's frame timer update was not found, it is not measured");

    g_stereoRenderer = renderer.get();
    return renderer;
  }


  void __fastcall VrStereoRenderer::swapHook(
          void*                 main,
          void*                 unused) {
    if (g_stereoRenderer)
      g_stereoRenderer->renderFrame(main);
    else
      g_originalSwap(main, nullptr);
  }


  void __fastcall VrStereoRenderer::renderInterfaceHook(
          void*                 interfaceManager,
          void*                 unused,
          void*                 arg0,
          uint32_t              arg1) {
    // The 3D image is complete here and the interface is not drawn yet
    // 24/11: each part timed for d3d9.vrSinglePass's 5 s line ("rest of the eye": the eye's capture, the interface by what it draws)
    if (g_stereoRenderer) {
      vrPerfMark(VrPerf::InterfaceCapture);
      int64_t captureStart = vrPerfNow();
      {
        VrGpuZone gpuZone("eye_capture", true);   // 10/12 (gpupass1012): the terminal + copyRenderTarget (its parts below)
        g_stereoRenderer->captureEye();
      }
      vrEyePartTicks(VrEyePart::EyeCapture, vrPerfNow() - captureStart);
      vrPerfMark(VrPerf::InterfaceLayer);

      InterfaceLayer drawn = g_stereoRenderer->eyeLayer();
      int64_t layerStart = vrPerfNow();
      const uint32_t gpuLayer = g_vrGpuPassOn ? vrGpuPassPush("interface_layer", false) : ~0u;   // 10/12 (gpupass1012)
      const bool layerDrawn = g_stereoRenderer->renderLayer(interfaceManager, arg0, arg1);

      if (gpuLayer != ~0u)
        vrGpuPassPop(gpuLayer);

      if (layerDrawn) {
        vrEyePartTicks(drawn == InterfaceLayer::Hud ? VrEyePart::HeadHud : drawn == InterfaceLayer::HandHud ? VrEyePart::HandHud : VrEyePart::Menu,
          vrPerfNow() - layerStart);
        vrPerfMark(VrPerf::InterfaceAfter);
        g_stereoRenderer->openForeignWindow();
        return;
      }
    }

    int64_t interfaceStart = vrPerfNow();
    {
      VrGpuZone gpuZone("interface_game", false);   // 10/12 (gpupass1012)
      g_originalRenderInterface(interfaceManager, nullptr, arg0, arg1);
    }
    vrEyePartTicks(VrEyePart::GameInterface, vrPerfNow() - interfaceStart);
    vrPerfMark(VrPerf::InterfaceAfter);

    if (g_stereoRenderer)
      g_stereoRenderer->openForeignWindow();
  }


  // 02/12 (user: New Vegas Drivables' F10 menu only on the PC's window): an eye's interface is drawn; what other modules draw
  // from here to the eye's Present is theirs (vr_foreign_menu.cpp). Not for the scope's and the healing's own views
  void VrStereoRenderer::openForeignWindow() {
    if (m_eye <= 1 && !m_scopePass && !m_healPass)
      vrForeignMenuEyeWindow(m_eye);
  }


  void __cdecl VrStereoRenderer::interfaceCullHook(
          void*                 camera,
          void*                 sceneGraph,
          void*                 data) {
    vrPerfMark(VrPerf::InterfaceCull);
    int64_t cullStart = vrPerfNow();

    if (g_stereoRenderer)
      g_stereoRenderer->isolateHud();

    g_originalInterfaceCull(camera, sceneGraph, data);
    // 24/11: d3d9.vrSinglePass's 5 s line (counted only on the game's thread)
    vrEyePartTicks(VrEyePart::InterfaceCull, vrPerfNow() - cullStart);
  }


  void __fastcall VrStereoRenderer::accumTaskHook(
          void*                 manager,
          void*                 unused,
          uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4,
          uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8) {
    if (g_stereoRenderer)
      g_stereoRenderer->isolateHud();

    g_originalAccumTask(manager, nullptr, a0, a1, a2, a3, a4, a5, a6, a7, a8);
  }


  void __fastcall VrStereoRenderer::placeCameraHook(
          void*                 main,
          void*                 unused) {
    vrPerfMark(VrPerf::DrawPlaceCamera);

    if (g_stereoRenderer && g_stereoRenderer->m_eyeView && g_stereoRenderer->m_weaponHand)
      g_stereoRenderer->m_weaponHand->beforePlaceCamera(main, g_stereoRenderer->m_eyePosition);

    // 26/10: the game draws the first-person model here only while the third-person one is culled: the body is
    // culled for this pass alone
    vrBodyFirstPersonPass(true);
    g_originalPlaceCamera(main, nullptr);
    vrBodyFirstPersonPass(false);

    if (g_stereoRenderer && g_stereoRenderer->m_eyeView)
      g_stereoRenderer->applyEyePose();
  }


  void __fastcall VrStereoRenderer::cameraUpdateHook(
          void*                 camera,
          void*                 unused,
          void*                 updateData) {
    g_originalCameraUpdate(camera, nullptr, updateData);

    if (g_stereoRenderer && g_stereoRenderer->m_eyeView
     && g_stereoRenderer->m_renderCamera.isCamera(camera))
      g_stereoRenderer->applyEyePose();
  }


  VrPresentMode VrStereoRenderer::onPresent(IDirect3DSwapChain9* swapchain) {
    // 02/12: the eye's late window (vr_foreign_menu.cpp) ends at its Present
    vrForeignMenuEyeEnd();

    // 27/10: the scope's own view is not presented
    if (m_eye == 0 || m_scopePass || m_healPass)
      return VrPresentMode::Drop;

    bool paced = m_swapped && m_paced;

    if (m_eye == NoEye) {
      bool swapped = m_swapped;

      if (!swapped && m_mainThread == GetCurrentThreadId())
        updateBlockedInput();

      m_swapped = false;
      updatePanel(swapchain);

      // 28/10 (user: the loading screens do not show): on OpenComposite nothing shows without a frame handed in
      if (!swapped && m_backend.composesPanels() && submitBlockedFrame())
        paced = true;
    }

    if (!paced)
      return VrPresentMode::Game;

    // 08/12 (desk0812, d3d9.vrDesktopPresent False): the desktop window not presented to
    if (!g_desktopPresent)
      return VrPresentMode::DropFlush;

    if (!m_loggedImmediatePresent) {
      Logger::info("VR: Frames paced by the headset are presented to the window without waiting for its vertical blank");
      m_loggedImmediatePresent = true;
    }

    return VrPresentMode::Immediate;
  }


  extern double g_vrPassFrameMs[8];   // vr_render_passes.cpp


  namespace {

    // 07/12 (Visible Holsters, vr_vis_holsters.cpp): its update ran this frame from the holsters' own (updateModwvrHolster), else
    // updateHolsterPlaces runs it with no grips; the old hip spots of the last frame
    bool      g_visHolstersRan = false;
    bool      g_visHipKnown    = false;
    VrVector3 g_visHipAt[2]    = { };

    // What the holsters know, for the visible holsters' update (the hands, the eight places, the shoulders' reach spots, the weapon)
    void visHolsterFill(VrVisHolsterInput& vi, const VrHolsters8& h8, const VrModwvrHolster& mh, const VrModwvrHolsterInput& in) {
      vi.now  = in.now;
      vi.head = in.head;

      for (uint32_t h = 0; h < 2; h++) {
        vi.tracked[h] = in.tracked[h];
        vi.hand[h]    = in.hand[h];
        vi.grip[h]    = in.grip[h];
        vi.busy[h]    = in.busy[h];
      }

      for (uint32_t k = 0; k < 8; k++) {
        vi.slotKnown[k] = h8.placeOf(k, vi.slotAt[k], vi.slotRadius[k]);
        vi.slotOn[k]    = vrHolsters8On(k);
      }

      for (uint32_t h = 0; h < 2; h++) {
        vi.carried[h] = h8.carriedSlot(h);

        if (vi.carried[h] >= 0 && vi.carried[h] < 8 && in.tracked[h]) {
          vi.slotAt[vi.carried[h]]    = in.hand[h].position;
          vi.slotKnown[vi.carried[h]] = true;
        }
      }

      vi.backKnown = mh.backReach(in, vi.backSpot, vi.backForward, vi.backRight);
      vi.hipKnown  = g_visHipKnown;
      vi.hipAt[0]  = g_visHipAt[0];
      vi.hipAt[1]  = g_visHipAt[1];
      vi.weapon    = static_cast<const uint8_t*>(in.weapon);
      vi.type      = in.type;
      vi.out       = in.out;
      vi.action    = in.action;
      vi.holder    = mh.holder();
      vi.drawing   = mh.pending() >= 0;

      uint32_t offHand = 0, offForm = 0;
      int32_t rounds = 0;

      if (vrOffhandNet(offHand, offForm, rounds)) {
        vi.offhandForm = offForm;
        vi.offhandHand = int32_t(offHand);
      }

      vi.powerArmor = vrPowerArmorWornNow();
    }

    // 05/12 (perf-0512): the blocks' checkpoint costs, every 900 frames (defined after the hand block's probe)
    void logBlockCosts(uint32_t frames);
    // 05/12 night (perf-0512): each eye's final frustum this frame and the screen pass's switch (d3d9.vrScreenPassEyeFrustum)
    VrGameFrustum g_eyeFinalFrustum[2] = { };
    uint64_t      g_eyeFinalFrustumFrame[2] = { ~0ull, ~0ull };
    bool          g_screenPassEyeFrustum = true;
    uint32_t      g_screenPassLogs = 0;
    uint32_t      g_eyeFinalLast = 2;
    // 05/12 night (perf-0512): the main menu's warm-ups (vrSetMenuWarmups)
    bool          g_menuWarmAircraft = true;
    bool          g_menuWarmWounds   = true;
    uint32_t      g_menuWarmFrames   = 0;
    // 05/12 round 5 (perf-0512): d3d9.vrSlowFrameMargin, d3d9.vrTitanMenuPreload
    double        g_slowFrameMargin  = 8.0;
    bool          g_menuWarmTitan    = true;
    double        g_framePeriodMs    = 0.0;   // 06/12 round 14 (perf-0512): the runtime's period this frame (SSW's doubled one)
    double        g_inputPollMs      = 0.0;   // 07/12 (perf0712b): this frame's runtime input poll (xrLocateSpace + xrSyncActions), for the 'Slow frame' line
    // 05/12 (perf-0512 round 2): the device the stats read DXVK's counters from (set each frame)
    IDirect3DDevice9* g_statsDevice = nullptr;
    // 05/12 (perf-0512 round 2, d3d9.vrBodyMapWarmup): the body map's 8 shaders and its atlas made on a load / main menu frame
    bool g_bodyMapWarmup = true;

    // 26/10 (user: the frame rate drops, is it our code?): the CPU time of the VR frame's parts, the eyes and what
    // is done around them, logged every 900 frames drawn in the game
    struct FrameSections {
      // 27/10: finer (the game's thread busy 92-95 % of the time): the frame's start with the compositor's wait, and the
      // hands' parts one by one
      static constexpr uint32_t Count = 15;
      static constexpr const char* Names[Count] = {
        "input, camera and aircraft", "gaze, holster, wheel and weapon hand", "body", "Titan and aircraft controls",
        "Pip-Boy gaze", "the eyes", "after the eyes", "reload", "ammunition choice", "melee", "throws",
        "Stimpak", "hand pick", "the frame's start and the compositor's wait", "climbing",
      };

      double   ms[Count] = { };
      uint32_t frames = 0;
      std::chrono::steady_clock::time_point last;

      // 05/11 (the hitch running: which part grows in a slow frame, its usual time taken away): this frame's times, the
      // usual ones, and the game's own part: from the end of our frame to the start of the next (AI, physics, scripts)
      double this_frame[Count] = { };
      double usual[Count] = { };
      double passUsual[8] = { };
      double gameMs = 0.0, gameUsual = 0.0;
      bool   ended = false;
      uint32_t slowLogs = 0;
      // 06/12 round 17 (perf-0512): the 'Slow frame' lines' budget (30 a minute, over 100 ms always), the suppressed ones said once a minute
      double   slowTokens = 30.0;
      uint32_t slowSuppressed = 0;
      std::chrono::steady_clock::time_point slowTokensAt, slowSaidAt;
      std::chrono::steady_clock::time_point endedAt, lastSlow;

      // 11/11 (user: raising the Pip-Boy gives a hitch, MODWVR's does not): the frames around each opening, all of them,
      // as total (the game's part / the eyes / ours besides): the 6 before it in a ring, then 45 after it
      static constexpr uint32_t RingSize = 6;
      std::string ring[RingSize];
      uint32_t ringNext = 0;
      uint32_t watchLeft = 0;
      uint32_t watchLogs = 0;
      double   watchWorst = 0.0;
      std::string watched;

      void watchOpening() {
        if (watchLogs >= 40)
          return;

        watched = "before:";

        for (uint32_t i = 0; i < RingSize; i++) {
          const std::string& s = ring[(ringNext + i) % RingSize];

          if (!s.empty())
            watched += " " + s;
        }

        watched += " | opening and after:";
        watchLeft = 45;
        watchWorst = 0.0;
      }

      // 12/11 (user: "when I raise my arm to look at the Pip-Boy it gives a tranco"): the frame the wrist's opening is asked
      // in, what is known then and the time of the open call; the log of that frame once it ends (its total as the frame
      // gap, the shadow / offscreen menu pass and the eyes), and every 5 s the worst frame gap around the openings
      bool        openAsked = false;
      std::string openWhat;
      double      openCallMs = 0.0;
      uint32_t    jerkLeft = 0;
      uint32_t    jerkOpens = 0;
      double      jerkMax = 0.0;
      std::chrono::steady_clock::time_point jerkLast = std::chrono::steady_clock::now();

      void noteOpen(const std::string& what, double callMs) {
        openAsked  = true;
        openWhat   = what;
        openCallMs = callMs;
      }

      // 12/11 (always-on Pip-Boy study: what an open Pip-Boy costs a frame): every 5 s with it open, the frames with it
      // open against those with it closed, total (the game's part / the eyes)
      bool     pipOpen = false;
      double   perfSum[2][3] = { };
      uint32_t perfN[2] = { };
      std::chrono::steady_clock::time_point perfLast = std::chrono::steady_clock::now();

      void watchPerf(double total, double eyes) {
        uint32_t k = pipOpen ? 1 : 0;
        perfSum[k][0] += total;
        perfSum[k][1] += gameMs;
        perfSum[k][2] += eyes;
        perfN[k]++;

        auto now = std::chrono::steady_clock::now();

        if (now - perfLast < std::chrono::seconds(5))
          return;

        perfLast = now;

        if (perfN[1]) {
          auto avg = [this] (uint32_t i, uint32_t j) { return perfN[i] ? int(perfSum[i][j] / perfN[i] * 10.0 + 0.5) / 10.0 : 0.0; };
          Logger::info(str::format("VR: Pip-Boy open cost (5 s): open ", perfN[1], " frames ", avg(1, 0), " ms (game ", avg(1, 1), " / eyes ", avg(1, 2),
            "), closed ", perfN[0], " frames ", avg(0, 0), " ms (game ", avg(0, 1), " / eyes ", avg(0, 2), ")",
            perfN[0] ? str::format(": +", int((avg(1, 0) - avg(0, 0)) * 10.0) / 10.0, " ms a frame open") : std::string()));
        }

        for (auto& row : perfSum)
          for (double& v : row)
            v = 0.0;

        perfN[0] = perfN[1] = 0;
      }

      void watchJerk(double total, double eyes) {
        watchPerf(total, eyes);

        if (openAsked) {
          openAsked = false;
          jerkLeft = 6;
          jerkOpens++;
          Logger::info(str::format("VR: Pip-Boy wrist open: frame gap ", int(total * 10.0 + 0.5) / 10.0, " ms, state change ", openWhat,
            "; in that frame the game's part ", int(gameMs * 10.0 + 0.5) / 10.0, " ms, the open call ", int(openCallMs * 10.0 + 0.5) / 10.0,
            " ms, the eyes ", int(eyes * 10.0 + 0.5) / 10.0, " ms of which the shadow maps and the Pip-Boy's offscreen menu (pass 1) ",
            int(g_vrPassFrameMs[1] * 10.0 + 0.5) / 10.0, " ms, the scene (pass 3) ", int(g_vrPassFrameMs[3] * 10.0 + 0.5) / 10.0, " ms"));
        }

        if (jerkLeft) {
          jerkLeft--;
          jerkMax = std::max(jerkMax, total);
        }

        auto now = std::chrono::steady_clock::now();

        if (now - jerkLast > std::chrono::seconds(5)) {
          jerkLast = now;

          if (jerkOpens) {
            Logger::info(str::format("VR: Pip-Boy open jerk: max frame gap ", int(jerkMax * 10.0 + 0.5) / 10.0, " ms (", jerkOpens, " opening(s) in 5 s)"));
            jerkOpens = 0;
            jerkMax   = 0.0;
          }
        }
      }

      void start() {
        last = std::chrono::steady_clock::now();
        gameMs = ended ? std::chrono::duration<double, std::milli>(last - endedAt).count() : 0.0;
        ended = false;

        for (double& v : this_frame)
          v = 0.0;

        for (double& v : g_vrPassFrameMs)
          v = 0.0;
      }

      void mark(uint32_t i) {
        auto now = std::chrono::steady_clock::now();
        double took = std::chrono::duration<double, std::milli>(now - last).count();
        ms[i] += took;
        this_frame[i] += took;
        last = now;
      }

      void slowFrame() {
        double total = gameMs;

        for (double v : this_frame)
          total += v;

        auto now = std::chrono::steady_clock::now();

        watchJerk(total, this_frame[5]);

        {
          double eyes = this_frame[5];
          std::string s = str::format(int(total * 10.0 + 0.5) / 10.0, "(", int(gameMs * 10.0 + 0.5) / 10.0, "/",
            int(eyes * 10.0 + 0.5) / 10.0, "/", int((total - gameMs - eyes) * 10.0 + 0.5) / 10.0, ")");
          ring[ringNext] = s;
          ringNext = (ringNext + 1) % RingSize;

          if (watchLeft) {
            watched += " " + s;
            watchWorst = std::max(watchWorst, total);

            if (--watchLeft == 0) {
              watchLogs++;
              Logger::info(str::format("VR: Pip-Boy: the frames around its opening, ms total (the game's part / the eyes / "
                "ours besides), the worst ", watchWorst, " ms, usually ", gameUsual, " for the game's part: ", watched));
              watched.clear();
            }
          }
        }

        // 05/12 round 5 (perf-0512; 052153: 276 of the 300 'Slow frame' lines were 28-35 ms frames of a 36 fps session whose usual frame is
        // 27 ms, the 300 lines used up in 3 minutes): slow = over 28 ms AND over the usual frame by d3d9.vrSlowFrameMargin (0 = the old rule);
        // the cause = the part grown the most over its usual (the eyes refined to a pass, else 'the rest of the eyes': the eye's work
        // besides the passes, its GPU waits), counted for every slow frame ('VR: Stats slow'), past the 300 lines
        double usualTotal = gameUsual;

        for (uint32_t i = 0; i < Count; i++)
          usualTotal += usual[i];

        // 06/12 round 14 (perf-0512; 060055: 130 'gpu_wait' slow frames at a locked 36): at half rate (the runtime's period over 20 ms) the
        // usual frame is that period, a slow frame one that missed its slot (over the period + 4 ms), and the pacing wait is never the cause
        const bool halfRate = g_framePeriodMs > 20.0;
        // 06/12 round 17 (perf-0512; 060134: 2,678 'spread' frames of ~32 ms at half rate): a frame misses its slot only past 1.5 periods; the
        // frames over the period + 4 ms still counted ('over_period')
        if (halfRate && gameMs > 0.0 && total > g_framePeriodMs + 4.0)
          vrStatsAdd(VrStatK::OverPeriod);

        const bool slow = halfRate ? gameMs > 0.0 && total > g_framePeriodMs * 1.5
          : gameMs > 0.0 && total > 28.0 && gameUsual > 0.0 && (g_slowFrameMargin <= 0.0 || total > usualTotal + g_slowFrameMargin);
        uint32_t cause = 15;
        double causeMs = gameMs - gameUsual;

        for (uint32_t i = 0; i < Count; i++) {
          if (halfRate && i == 13)
            continue;

          if (this_frame[i] - usual[i] > causeMs) {
            causeMs = this_frame[i] - usual[i];
            cause = i;
          }
        }

        if (cause == 5) {
          uint32_t pass = 8;
          double passMs = 2.0;

          for (uint32_t i = 0; i < 8; i++) {
            if (g_vrPassFrameMs[i] - passUsual[i] > passMs) {
              passMs = g_vrPassFrameMs[i] - passUsual[i];
              pass = i;
            }
          }

          cause = pass < 8 ? 16 + pass : 25;
        }

        const uint32_t mostCause = cause;

        if (causeMs < 2.0)
          cause = 24;

        // 06/12 round 17 (perf-0512; 060134: the 300 lines used up on foot, every flight after unlogged): a budget of 30 a minute, frames over
        // 100 ms always (4000 lines at most); the lines left out said once a minute
        if (slowTokensAt.time_since_epoch().count())
          slowTokens = std::min(30.0, slowTokens + std::chrono::duration<double>(now - slowTokensAt).count() * 0.5);

        slowTokensAt = now;
        const bool budgetOk = total > 100.0 || (slowTokens >= 1.0 && now - lastSlow > std::chrono::milliseconds(150));
        const bool logIt = slow && slowLogs < 4000 && budgetOk;

        if (logIt && total <= 100.0)
          slowTokens -= 1.0;

        if (slow && !logIt)
          slowSuppressed++;

        if (slowSuppressed && now - slowSaidAt > std::chrono::seconds(60)) {
          slowSaidAt = now;
          Logger::info(str::format("VR: Slow frame: ", slowSuppressed, " line(s) not written in the last minute (budget 30 a minute, over 100 ms always; every slow frame is counted in VR: Stats slow)"));
          slowSuppressed = 0;
        }

        // 06/12 round 15 (perf-0512; 060055: frame 1 285 ms with no 'Slow frame' line, the usual not known yet): the first frame of play and
        // the first after a pause / load over 1 s, its parts said whatever the usual
        {
          static uint32_t pauseLogs = 0;
          const double sinceEnd = endedAt.time_since_epoch().count() ? std::chrono::duration<double>(now - endedAt).count() - total / 1000.0 : -1.0;

          if ((sinceEnd < 0.0 || sinceEnd > 1.0) && total > 40.0 && pauseLogs < 60) {
            pauseLogs++;
            std::string parts = str::format("the game's part ", gameMs);

            for (uint32_t i = 0; i < Count; i++) {
              if (this_frame[i] > 1.0)
                parts += str::format(", ", Names[i], " ", this_frame[i]);
            }

            for (uint32_t i = 0; i < 8; i++) {
              if (g_vrPassFrameMs[i] > 1.0)
                parts += str::format(", pass ", i, " ", g_vrPassFrameMs[i]);
            }

            Logger::info(str::format("VR: Frame after ", sinceEnd < 0.0 ? std::string("the start of play") : str::format("a pause / load of ", sinceEnd, " s"),
              ": ", total, " ms (stereo frame ", vrStereoFrameNumber(), "): ", parts));
          }
        }

        if (slow)
          vrStatsSlow(cause, total, logIt);

        if (logIt) {
          slowLogs++;
          lastSlow = now;
          std::string grew;

          if (gameMs - gameUsual > 2.0)
            grew += str::format(" the game's part +", gameMs - gameUsual);

          for (uint32_t i = 0; i < Count; i++) {
            if (this_frame[i] - usual[i] > 2.0)
              grew += str::format(", ", Names[i], " +", this_frame[i] - usual[i]);
          }

          for (uint32_t i = 0; i < 8; i++) {
            if (g_vrPassFrameMs[i] - passUsual[i] > 2.0)
              grew += str::format(", pass ", i, " +", g_vrPassFrameMs[i] - passUsual[i]);
          }

          // 24/11: the stereo frame's number, to match the "VR: Spike:" lines
          if (grew.empty())
            grew = str::format(" no part over its usual by 2 ms (the most: ", vrStatsSlowKey(mostCause), " +", causeMs, ")");

          // 07/12 (perf0712b; log 07/12 17:39: 267 of 300 'Block hitch (input...)' = 'back buffer taken' -> 'input polled', the runtime's xrSyncActions
          // held 20-30 ms while our fill thread is in xrEndFrame ('input over 60 s': 73 of 73 began in xrEndFrame): the poll's own ms said
          if (std::strcmp(vrStatsSlowKey(cause), "input") == 0)
            grew += str::format(" (of it the runtime's input poll, xrSyncActions + xrLocateSpace: ", int(g_inputPollMs * 100.0 + 0.5) / 100.0, " ms)");

          Logger::info(str::format("VR: Slow frame: ", total, " ms (stereo frame ", vrStereoFrameNumber(), "), more than usual:", grew,
            "; cause=", vrStatsSlowKey(cause)));
        }

        // Slow frames left out of the usual, so one does not hide the next. 05/12 round 5: with the margin, a slow frame still moves it at a
        // tenth of the rate (a session that stays slower, the GPU's limit, gets its own usual)
        if (g_slowFrameMargin <= 0.0 ? total < 28.0 : true) {
          const double rate = (g_slowFrameMargin <= 0.0 || !slow) ? 0.02 : 0.002;
          gameUsual += (gameMs - gameUsual) * rate;

          for (uint32_t i = 0; i < Count; i++)
            usual[i] += (this_frame[i] - usual[i]) * rate;

          for (uint32_t i = 0; i < 8; i++)
            passUsual[i] += (g_vrPassFrameMs[i] - passUsual[i]) * rate;
        }
      }

      void end() {
        slowFrame();
        // 05/12 (perf-0512 round 2, d3d9.vrStatsLog): the frame's interval and parts for 'VR: Stats', every 5 s
        vrStatsFrame(g_statsDevice, this_frame, Count, gameMs);
        ended = true;
        endedAt = std::chrono::steady_clock::now();
        // 25/11 (the flight's stutters): the game's part until our next frame, watched (vr_render_passes.cpp)
        vrGamePartBegin();

        if (++frames < 900)
          return;

        std::string parts;

        for (uint32_t i = 0; i < Count; i++)
          parts += str::format(i ? ", " : "", Names[i], " ", ms[i] / frames);

        uint32_t queries = 0;
        double queryMs = 0.0;
        VrGameMemory::takeQueryStats(queries, queryMs);
        Logger::info(str::format("VR: CPU per frame over ", frames, " frames (ms): ", parts, "; memory checks (VirtualQuery) ",
          double(queries) / frames, " a frame, ", queryMs / frames, " ms a frame"));
        // 02/12: the inventory item scripts not run (vr_item_scripts.cpp)
        vrItemScriptsLog(frames);
        // 05/12 (perf-0512): the checkpoints of 'input, camera and aircraft' and 'body'
        logBlockCosts(frames);

        for (double& v : ms)
          v = 0.0;

        frames = 0;
      }
    } g_sections;

    // 18/11 (the log: "gaze, holster, wheel and weapon hand" +8 / +16 ms in dozens of slow frames, usually 0.01-0.2 ms,
    // about once a second): the block's checkpoints (vr_hitch_probe.h) when it took 4 ms or more: the three largest gaps
    // (from which checkpoint to which), the memory checks (VirtualQuery) in it and the game's state
    uint32_t g_handProbeLogs = 0;
    uint32_t g_handProbeOver = 0;

    // 05/12 (perf-0512, d3d9.vrBlockProbes): the checkpoints of the blocks 'input, camera and aircraft' (0) and 'body' (1): each gap's
    // average and longest every 900 frames, and the block over 4 ms logged with its 3 largest gaps
    struct BlockGapStat {
      const char* from = nullptr;
      const char* to   = nullptr;
      double      sum  = 0.0, most = 0.0;
    };

    struct BlockStats {
      const char*  name = nullptr;
      BlockGapStat gaps[96];
      uint32_t     count = 0, over = 0, logs = 0;
    };

    BlockStats g_blockStats[3];
    bool       g_blockProbes = true;
    // 07/12 (perf0712b): 'Block hitch (input...)' lines whose biggest gap is the runtime's input poll (xrSyncActions, already in 'VR: OpenXR: input poll
    // slow'): at most this many (d3d9.vrBlockHitchRuntimeLines, -1 = no cap), so the 300 lines are left for our own gaps; the rest counted
    int32_t    g_blockRuntimeBudget = 40;
    uint32_t   g_blockRuntimeLines = 0, g_blockRuntimeSkipped = 0;

    void beginBlockProbe(const char* label) {
      if (g_blockProbes)
        vrHitchProbeBegin(label);
    }

    void endBlockProbe(uint32_t which, const char* name, VrGameStateKind state) {
      VrHitchProbe& p = g_vrHitchProbe;

      if (!g_blockProbes || !p.on || which > 2)
        return;

      vrHitchMark("the block's end");
      p.on = false;

      uint32_t queries = 0;
      double queryMs = 0.0, queryLongest = 0.0;
      VrGameMemory::takeProbeQueryStats(queries, queryMs, queryLongest);
      BlockStats& b = g_blockStats[which];
      b.name = name;

      if (p.count < 2)
        return;

      uint32_t top[3] = { 0, 0, 0 };
      double   gap[3] = { -1.0, -1.0, -1.0 };

      for (uint32_t i = 1; i < p.count; i++) {
        double g = std::chrono::duration<double, std::milli>(p.at[i] - p.at[i - 1]).count();
        BlockGapStat* s = nullptr;

        if (i - 1 < b.count && b.gaps[i - 1].from == p.label[i - 1] && b.gaps[i - 1].to == p.label[i])
          s = &b.gaps[i - 1];

        for (uint32_t k = 0; !s && k < b.count; k++) {
          if (b.gaps[k].from == p.label[i - 1] && b.gaps[k].to == p.label[i])
            s = &b.gaps[k];
        }

        if (!s && b.count < std::size(b.gaps)) {
          s = &b.gaps[b.count++];
          s->from = p.label[i - 1];
          s->to   = p.label[i];
        }

        if (s) {
          s->sum += g;
          s->most = std::max(s->most, g);
        }

        for (uint32_t k = 0; k < 3; k++) {
          if (g > gap[k]) {
            for (uint32_t m = 2; m > k; m--) {
              gap[m] = gap[m - 1];
              top[m] = top[m - 1];
            }

            gap[k] = g;
            top[k] = i;
            break;
          }
        }
      }

      double total = std::chrono::duration<double, std::milli>(p.at[p.count - 1] - p.at[0]).count();

      if (total < 4.0)
        return;

      b.over++;

      if (b.logs >= 300)
        return;

      if (which == 0 && top[0] && g_blockRuntimeBudget >= 0 && std::strcmp(p.label[top[0] - 1], "back buffer taken") == 0
       && std::strcmp(p.label[top[0]], "input polled") == 0 && gap[0] >= 0.5 * total) {
        if (g_blockRuntimeLines >= uint32_t(g_blockRuntimeBudget)) {
          if (g_blockRuntimeSkipped++ % 100 == 0)
            Logger::info(str::format("VR: Block hitch (", name, "): ", g_blockRuntimeSkipped, " more frame(s) whose biggest gap is the runtime's input poll not written ",
              "(d3d9.vrBlockHitchRuntimeLines ", g_blockRuntimeBudget, "; 'VR: OpenXR: input poll slow' and 'input over 60 s' have them); our own gaps still written"));
          return;
        }

        g_blockRuntimeLines++;
      }

      b.logs++;
      std::string parts;

      for (uint32_t k = 0; k < 3; k++) {
        if (!top[k])
          continue;

        parts += str::format(k ? "; " : "", int(gap[k] * 100.0 + 0.5) / 100.0, " ms from '", p.label[top[k] - 1], "' to '", p.label[top[k]], "'");
      }

      Logger::info(str::format("VR: Block hitch (", name, "): ", int(total * 100.0 + 0.5) / 100.0, " ms (", VrGameState::name(state), ", ", p.count,
        " checkpoints", p.lost ? str::format(", ", p.lost, " lost") : std::string(), "): ", parts, "; VirtualQuery ", queries, " calls ",
        int(queryMs * 100.0 + 0.5) / 100.0, " ms; ", b.over, " such so far (d3d9.vrBlockProbes)"));
    }

    void logBlockCosts(uint32_t frames) {
      if (!g_blockProbes)
        return;

      frames = std::max(frames, 1u);

      for (BlockStats& b : g_blockStats) {
        if (!b.name || !b.count)
          continue;

        uint32_t order[96];
        double all = 0.0;

        for (uint32_t k = 0; k < b.count; k++) {
          order[k] = k;
          all += b.gaps[k].sum;
        }

        std::sort(order, order + b.count, [&b] (uint32_t x, uint32_t y) { return b.gaps[x].sum > b.gaps[y].sum; });
        std::string parts;

        for (uint32_t k = 0; k < b.count && k < 10; k++) {
          const BlockGapStat& s = b.gaps[order[k]];
          parts += str::format(k ? "; " : "", "'", s.from, "' -> '", s.to, "' ", int(s.sum / frames * 1000.0 + 0.5) / 1000.0, " (longest ",
            int(s.most * 100.0 + 0.5) / 100.0, ")");
        }

        Logger::info(str::format("VR: Block costs over ", frames, " frames (", b.name, "), ms a frame, all ", int(all / frames * 1000.0 + 0.5) / 1000.0,
          ": ", parts, "; ", b.over, " frames over 4 ms in the session (d3d9.vrBlockProbes)"));

        for (uint32_t k = 0; k < b.count; k++) {
          b.gaps[k].sum  = 0.0;
          b.gaps[k].most = 0.0;
        }
      }

      // 05/12 (perf-0512): the device's textures, read-backs and shaders made in the window (d3d9_device.cpp's VrDeviceProbe)
      {
        static uint32_t lastCount[3] = { };
        static double   lastMs[3]    = { };
        uint32_t n[3];
        double   t[3];

        for (uint32_t k = 0; k < 3; k++) {
          n[k] = g_vrProbeCount[k] - lastCount[k];
          t[k] = g_vrProbeMs[k] - lastMs[k];
          lastCount[k] = g_vrProbeCount[k];
          lastMs[k]    = g_vrProbeMs[k];
        }

        Logger::info(str::format("VR: Device calls over ", frames, " frames: textures made ", n[0], " (", int(t[0] * 100.0 + 0.5) / 100.0,
          " ms), pictures read back ", n[1], " (", int(t[1] * 100.0 + 0.5) / 100.0, " ms), shaders made ", n[2], " (", int(t[2] * 100.0 + 0.5) / 100.0,
          " ms); in the session ", g_vrProbeCount[0], " / ", g_vrProbeCount[1], " / ", g_vrProbeCount[2], " (d3d9.vrBlockProbes)"));
      }
    }

    void endHandProbe(VrGameStateKind state) {
      VrHitchProbe& p = g_vrHitchProbe;
      vrHitchMark("the block's end");
      p.on = false;

      uint32_t queries = 0;
      double queryMs = 0.0, queryLongest = 0.0;
      VrGameMemory::takeProbeQueryStats(queries, queryMs, queryLongest);

      if (p.count < 2)
        return;

      double total = std::chrono::duration<double, std::milli>(p.at[p.count - 1] - p.at[0]).count();

      if (total < 4.0)
        return;

      g_handProbeOver++;

      if (g_handProbeLogs >= 400)
        return;

      g_handProbeLogs++;
      uint32_t top[3] = { 0, 0, 0 };
      double   gap[3] = { -1.0, -1.0, -1.0 };

      for (uint32_t i = 1; i < p.count; i++) {
        double g = std::chrono::duration<double, std::milli>(p.at[i] - p.at[i - 1]).count();

        for (uint32_t k = 0; k < 3; k++) {
          if (g > gap[k]) {
            for (uint32_t m = 2; m > k; m--) {
              gap[m] = gap[m - 1];
              top[m] = top[m - 1];
            }

            gap[k] = g;
            top[k] = i;
            break;
          }
        }
      }

      std::string parts;

      for (uint32_t k = 0; k < 3; k++) {
        if (!top[k])
          continue;

        parts += str::format(k ? "; " : "", int(gap[k] * 100.0 + 0.5) / 100.0, " ms from '", p.label[top[k] - 1], "' to '", p.label[top[k]], "'");
      }

      Logger::info(str::format("VR: Hand block hitch: ", int(total * 100.0 + 0.5) / 100.0, " ms (", VrGameState::name(state), ", ", p.count, " checkpoints",
        p.lost ? str::format(", ", p.lost, " lost") : std::string(), "): ", parts, "; VirtualQuery ", queries, " calls ",
        int(queryMs * 100.0 + 0.5) / 100.0, " ms, the longest ", int(queryLongest * 100.0 + 0.5) / 100.0, " ms; ", g_handProbeOver, " such so far"));
    }

    // 13/11 (user, piloting BT: "walking with it, depending on the terrain, it gets pulled upward, jumping, and it hitches"):
    // d3d9.vrTitanCameraGlide, the pilot's eyes (and the cockpit, BT's arms and gun, all placed from them) glide over
    // BT's steps as the on-foot camera settle does (which is off in the Titan); d3d9.vrTitanPilotDiag, its log lines
    bool g_titanGlide = true;
    bool g_titanPilotDiag = true;
    // 13/11 (user: "walking in the robot, passing over higher things it glitches; remove this camera sway caused by holes and
    // higher terrain"): vrSetTitanCameraSteady
    float g_titanCamBand     = 0.35f;   // m, d3d9.vrTitanCameraDeadBandCm
    float g_titanCamSmooth   = 0.5f;    // s, d3d9.vrTitanCameraSmoothS
    float g_titanCamRecentre = 3.0f;    // s, d3d9.vrTitanCameraRecentreS
    // 13/11 (user: "remove the BT's ZOOM, it's really bad"; the log: "the view zooms in (A), as Titanfall's aim" = our own
    // zoom on A, 27/10): d3d9.vrTitanZoom, off by default
    bool  g_titanZoomOn      = false;
    // 13/11 (user: "a third-person camera while piloting, almost like the parachute's"): d3d9.vrTitanThirdPerson (True = the
    // toggle offered: A, which no longer zooms, with no execution offered; the piloting starts in the first person). The eyes
    // behind and over BT (ThirdBack, ThirdUp over its feet, at the cockpit's size), level, turning with BT's heading over
    // ThirdYawEase and following its place over ThirdFollow (no snap on dashes or jumps), the head looking round from there. Drawn
    // as the V.A.T.S.'s view from outside: BT whole (its legs, arms and XO-16 animated), its hatch closed, the cockpit, the hands,
    // the gun in the hands and the cockpit's HUD not drawn. Steering, the jump and the dash the same; the shots the game's own,
    // along the game's camera (the head's look from the pilot's place). The Pip-Boy opening goes back to the first person
    // until it is closed
    // (13/11, the 7c6a log: turned on and off every few frames, its piloted BT read from a pointer the body hiding let go of;
    // off by default until a log shows it holds)
    bool  g_titanThirdKey    = false;
    // 13/11 (user: "an NPC talked to me while piloting; after the dialogue the camera is all wrong, in first and third person,
    // and does not come back"): the stale camera fix (the game's camera left pulled toward Camera3rd, as after the new game's bed)
    // was off piloting (both by the Titan and by the script's movement off), and nothing was put back when a menu closed.
    // d3d9.vrTitanMenuRestore (True): piloting, the stale camera fix works; when a menu (a dialogue) closes back to the game:
    // the game's camera put back in the first person if left in the third, the third-person view's follow started anew, and
    // for 4 s the state logged (the game's camera against Camera1st/Camera3rd, the third-person flags)
    bool  g_titanMenuRestore = true;
    // 14/11 (vrSetDeathMenuResets)
    bool  g_holsterKeepThroughMenu = true;
    bool  g_pipBoyNoOpenDead = true;
    bool  g_chuteNoDead = true;
    // (13/11: the heading followed over 0.25 s, behind the model as drawn: "it walks sideways, more to the right")
    constexpr float ThirdBack = 9.0f, ThirdUp = 8.5f, ThirdYawEase = 0.25f, ThirdFollow = 0.15f, ThirdFollowUp = 0.3f;   // m, m, s, s, s

  }


  void vrSetTitanMenuRestore(bool on) {
    g_titanMenuRestore = on;
    Logger::info(str::format("VR: Titan: piloting, a menu (a dialogue) closing puts the camera back ", on ? "ON" : "off", " (d3d9.vrTitanMenuRestore)"));
  }


  void vrSetDeathMenuResets(bool keepThroughMenu, bool pipBoyNoOpenDead, bool chuteNoDead) {
    g_holsterKeepThroughMenu = keepThroughMenu;
    g_pipBoyNoOpenDead = pipBoyNoOpenDead;
    g_chuteNoDead = chuteNoDead;
    Logger::info(str::format("VR: Menus and death: a weapon held when a menu (a dialogue) opens stays in the hand after it until that grip closes again ",
      keepThroughMenu ? "ON" : "off", " (d3d9.vrHolsterKeepThroughMenu); dead, the wrist does not ask the Pip-Boy ", pipBoyNoOpenDead ? "ON" : "off",
      " (d3d9.vrPipBoyNoOpenDead); dead, no parachute nor move back into the air ", chuteNoDead ? "ON" : "off", " (d3d9.vrChuteNoDead)"));
  }


  bool vrChuteNoDead() {
    return g_chuteNoDead;
  }


  bool vrPlayerDeadNow() {
    // 1 dying, 2 dead (not 3 unconscious nor 5 restrained: a co-op down or a script's hold stays alive for these gates)
    uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

    if (!self || !VrGameMemory::readable(self + VrGame::ActorLifeState, sizeof(uint32_t)))
      return false;

    uint32_t life = *reinterpret_cast<const uint32_t*>(self + VrGame::ActorLifeState);
    return life == 1 || life == 2;
  }


  void vrSetTitanThirdPerson(bool on) {
    g_titanThirdKey = on;
    Logger::info(str::format("VR: Titan: the third-person view while piloting ", on ? "offered on A (no execution offered), piloting starts in the first person" : "off",
      " (d3d9.vrTitanThirdPerson)"));
  }


  void vrSetTitanZoom(bool on) {
    g_titanZoomOn = on;
    Logger::info(str::format("VR: Titan: the view's zoom on A ", on ? "ON" : "OFF (A does nothing in the Titan but the execution)", " (d3d9.vrTitanZoom)"));
  }


  void vrSetTitanCameraSteady(float deadBandCm, float smoothS, float recentreS) {
    g_titanCamBand     = std::clamp(deadBandCm, 0.0f, 150.0f) / 100.0f;
    g_titanCamSmooth   = std::clamp(smoothS, 0.0f, 3.0f);
    g_titanCamRecentre = std::clamp(recentreS, 0.5f, 60.0f);
    bool steady = g_titanCamBand > 0.0f || g_titanCamSmooth > 0.0f;
    Logger::info(str::format("VR: Titan pilot: the eyes' height ", steady ? str::format("held steady: changes within ", g_titanCamBand * 100.0f,
      " cm not followed (d3d9.vrTitanCameraDeadBandCm), a real change taken over ", g_titanCamSmooth, " s critically damped (d3d9.vrTitanCameraSmoothS), back to the "
      "true height within the band over ", g_titanCamRecentre, " s (d3d9.vrTitanCameraRecentreS); never over 1.2 m from it; jumps and boarding exact")
      : std::string("as the 13/11 glide (both 0)")));
  }


  bool vrBlockProbesOn() {
    return g_blockProbes;
  }


  void vrSetBodyMapWarmup(bool on) {
    g_bodyMapWarmup = on;
    Logger::info(on ? "VR: Body map: made ahead on a load or main menu frame (d3d9.vrBodyMapWarmup True; at the first NPC hit it cost 177-192 ms)"
                    : "VR: Body map: made at the first wound, as before (d3d9.vrBodyMapWarmup False)");
  }


  bool vrEyeFinalFrustumNow(VrGameFrustum& out) {
    // 05/12 night (perf-0512): the eye being drawn, its frustum as the scene got it (widened, jittered) - only under FSR temporal's crop
    if (!g_screenPassEyeFrustum || !vrFsr2Wanted() || g_eyeFinalLast > 1 || g_eyeFinalFrustumFrame[g_eyeFinalLast] != vrStereoFrameNumber())
      return false;

    out = g_eyeFinalFrustum[g_eyeFinalLast];
    return true;
  }


  void vrSetScreenPassEyeFrustum(bool on) {
    g_screenPassEyeFrustum = on;
    Logger::info(on ? "VR: Screen pass: the open Pip-Boy's and the rendered menus' screens drawn with the eye's own frustum under FSR temporal / the external upscaler (d3d9.vrScreenPassEyeFrustum True)"
                    : "VR: Screen pass: drawn with the plain frustum, as before (d3d9.vrScreenPassEyeFrustum False)");
  }


  void vrWarthogPrecompileMenuFrame();          // vr_warthog_diag.cpp (05/12 night, perf-0512)
  void vrWarthogPrecompileMenuConfigure(bool on);
  void vrAircraftModelPreload();                // vr_aircraft.cpp
  void vrSelfHitWarmup();                       // vr_self_hit.cpp
  int32_t vrTitanFalloutLoaded();               // vr_weapon_hand.cpp (05/12 round 5)
  bool vrParachuteModelPreload();               // vr_weapon_hand.cpp (05/12 round 7)
  void vrTitanSoundsWarmup();                   // vr_titan_sounds.cpp (05/12 round 7)
  bool vrDesktopLockScreenUp();                 // vr_desktop_watch.cpp (06/12 round 13)
  double vrFilthySnacksPrecompile();            // vr_filthy_snacks.cpp (06/12 round 13)
  bool vrSystemExitEnded();                     // vr_system.cpp (05/12 round 5)

  void vrSetSlowFrameMargin(float ms) {
    g_slowFrameMargin = std::max(0.0f, ms);
    Logger::info(ms > 0.0f ? str::format("VR: Slow frame: a frame over 28 ms AND over the usual frame by ", ms, " ms (d3d9.vrSlowFrameMargin; the usual follows a "
      "slower session at a tenth of the rate); each line ends with 'cause=<key>'; every slow frame counted by cause in 'VR: Stats slow' every 5 s")
                           : std::string("VR: Slow frame: over 28 ms as before (d3d9.vrSlowFrameMargin 0); every slow frame counted in 'VR: Stats slow'"));
  }

  void vrSetTitanMenuPreload(bool on) {
    g_menuWarmTitan = on;
    Logger::info(str::format("VR: Main menu warm-up: the shots' tracers (titan_cockpit.nif) and BT's world model (TitanFallout.esp loaded) ",
      on ? "on" : "off", " (d3d9.vrTitanMenuPreload; 052153: the first shot's frame 242 ms, the first in-play frame's Titan block +86 ms)"));
  }

  void vrSetMenuWarmups(bool warthog, bool aircraft, bool wounds) {
    g_menuWarmAircraft = aircraft;
    g_menuWarmWounds   = wounds;
    vrWarthogPrecompileMenuConfigure(warthog);
    Logger::info(str::format("VR: Main menu warm-up (work moved out of play, on main-menu frames): the Warthog / vehicle menu scripts ", warthog ? "on" : "off",
      " (d3d9.vrWarthogPrecompileMenu), the Vertibird model ", aircraft ? "on" : "off", " (d3d9.vrAircraftModelPreload), the wound models ",
      wounds ? "on" : "off", " (d3d9.vrSelfHitWarmup)"));
  }


  void vrBlockHitchRuntimeBudget(int32_t lines) {
    g_blockRuntimeBudget = lines;
    Logger::info(str::format("VR: Block probes: lines whose biggest gap is the runtime's input poll capped at ", lines, " (d3d9.vrBlockHitchRuntimeLines; -1 = no cap)"));
  }


  void vrSetBlockProbes(bool on) {
    g_blockProbes = on;
    Logger::info(on ? "VR: Block probes on (d3d9.vrBlockProbes): checkpoints in 'input, camera and aircraft' and 'body'; lines 'VR: Block costs' every 900 frames, 'VR: Block hitch' over 4 ms"
                    : "VR: Block probes off (d3d9.vrBlockProbes False)");
  }


  void vrSetTitanCameraGlide(bool glide, bool diag) {
    g_titanGlide     = glide;
    g_titanPilotDiag = diag;
    Logger::info(str::format("VR: Titan pilot: the eyes ", glide ? "glide over BT's steps (up to 1 m under, 0.6 m over its raw height, 0.12 s)"
      : "follow BT's height as it is (as before)", " (d3d9.vrTitanCameraGlide); pilot camera diagnostics ", diag ? "on" : "off", " (d3d9.vrTitanPilotDiag)"));
  }


  void VrStereoRenderer::renderFrame(void* main) {
    // 28/10 (user: Virtual Desktop lost its connection: Windows put the PC to sleep for being idle, 15 minutes with
    // no mouse or keyboard while played in the headset, at 11:15, 13:22 and 14:01): the PC kept awake while the game
    // runs, as a video player does (on the game's thread, until it ends)
    static bool keptAwake = false;

    if (!keptAwake) {
      keptAwake = true;
      bool kept = SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) != 0;
      Logger::info(kept ? "VR: The PC is kept from sleeping while the game runs (no mouse or keyboard in the headset)"
                        : "VR: Windows did not keep the PC from sleeping");
    }

    // 28/10: a present without a swap on another thread waits for no frame of the main loop, it skips its own
    std::lock_guard<std::mutex> frameLock(m_frameLock);

    vrHangWatchFrame();
    VrGameMemory::newFrame();
    VrOptionsFile::flushPending();   // 05/12 night (perf-0512): a coalesced vr_options.ini write, 0.3 s after the last change
    g_sections.start();
    // 21/11: the step-by-step timing (vr_perf_probe.cpp): our frame's start; the game's marks placed when due
    vrPerfFrameStart();
    // 25/11: the game's part since our last frame (its steps closed by the mark above)
    vrGamePartEnd(g_sections.gameMs);
    m_mainFrames++;

    // 27/10: the scope is found again by each eye's placement of the gun
    vrScopeNewFrame();
    m_mainThread   = GetCurrentThreadId();
    m_swapped      = true;
    m_paced        = false;
    m_blockedInput = false;

    // 25/11: d3d9.vrRepeatedPassesOnce: the fades' step taken from the game's timer for this frame
    vrRepeatedPassesBeginFrame();

    disableStaticMenuBackground();

    // 11/11: our frame's drawing hook back in front if Real Time Menus wrote its own call over it
    vrLivePipBoyKeepHook();

    m_tileTextureRetry.update();

    VrGameStateKind state = readGameState();
    // 01/12 (Frame Gen virtual loop): gameplay only (menus, Pip-Boy, loads, V.A.T.S.: plain pass-through)
    // 02/12 (the 799d log: 'not gameplay: a menu' 40-57 times / 5 s walking): a menu that keeps the world running (Real Time Menus, the
    // live menus; the game's menu mode flag clear) is gameplay for the frame gen too (the world moves, our panels are in the picture)
    {
      bool worldRuns = state == VrGameStateKind::InGame || (state == VrGameStateKind::Menu && !(m_gameState.whyBits() & 1u));
      vrFrameGenSetGameplay(worldRuns && !vrBulletTimeIsActive());
      vrFrameGenSetGameplayWhy(uint32_t(state) | (m_gameState.whyBits() << 8) | (vrGameStateLiveMenuId() << 16), vrBulletTimeIsActive());
    }

    // 13/11 (FPS 66 -> 38 over a session): every 30 s what may grow (d3d9.vrGrowthLog)
    vrGrowthFrame(m_device, state == VrGameStateKind::Loading);
    // 13/11 (user: "optimize the Titan so it lags less"): every 10 s while piloting, what the Titan costs us
    vrTitanCostFrame(m_device);

    // 13/11: a held Pip-Boy (the 2500) keeps the game's own screen (d3d9.vrPipBoyNewScreenOnHeld); the model logged as it changes
    if (m_weaponHand)
      vrPipBoyGlassSetWorn(m_weaponHand->pipBoyHandheld(), m_weaponHand->pipBoyModelKey().c_str());

    // 12/11: the Pip-Boy glass keeps the open Pip-Boy's image (dropped at a loading screen and in the main menu)
    vrPipBoyGlassFrame(state);
    // 12/11 (test): the glass shows the game's hidden Pip-Boy menu, live (off by default)
    vrPipBoyAlwaysOnFrame(state);

    // 04/11 (user: walking or running, the body gives a little hitch, a hole in the ground perhaps): a frame much longer
    // than the others, and the player stopped short with the frames as they were (his collision, not the picture)
    {
      using Clock = std::chrono::high_resolution_clock;
      static Clock::time_point lastAt = Clock::now(), lastLog = { };
      static VrVector3 lastPlace = { };
      static float smooth = 0.0f;
      static bool hasPlace = false;
      static uint32_t logs = 0;
      Clock::time_point nowAt = Clock::now();
      float ms = std::chrono::duration<float, std::milli>(nowAt - lastAt).count();
      lastAt = nowAt;
      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

      if (state == VrGameStateKind::InGame && self && VrGameMemory::readable(self + VrGame::RefLocation, 12)) {
        VrVector3 place = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);

        if (hasPlace && ms > 1.0f && ms < 500.0f) {
          VrVector3 step = { place.x - lastPlace.x, place.y - lastPlace.y, 0.0f };
          float speed = vrLength(step) / VrGameUnitsPerMetre / (ms / 1000.0f);
          bool longFrame = ms > 28.0f;
          bool stopped = smooth > 1.5f && speed < smooth * 0.35f && ms < 25.0f;
          static uint32_t afterStop = 0;

          // What the frames after one stopped short did: twice as far (the step late) or as ever (a step lost)
          if (afterStop) {
            afterStop--;

            if (logs < 200)
              Logger::info(str::format("VR: Hitch: after it, ", ms, " ms, moving at ", speed, " m/s"));
          }

          if (stopped && logs < 120)
            afterStop = 2;

          if ((longFrame || stopped) && smooth > 1.0f && logs < 120 && nowAt - lastLog > std::chrono::milliseconds(150)) {
            logs++;
            lastLog = nowAt;
            Logger::info(str::format(longFrame ? "VR: Hitch: a long frame, " : "VR: Hitch: stopped short, ", ms, " ms, moving at ", speed,
              " m/s (just before ", smooth, " m/s), at ", place.x, " ", place.y, " ", place.z, ", ", place.z - lastPlace.z, " up, close slow ", m_closeSlow ? 1 : 0));
          }

          smooth += (speed - smooth) * 0.15f;
        }

        lastPlace = place;
        hasPlace = true;
      } else {
        hasPlace = false;
      }
    }

    // 10/11 (user: talking to an NPC, it goes to third person; the dialogue no longer pauses, Real Time Menus' setting for
    // the co-op, so the game's camera runs in it): in the dialogue too, first person kept
    if (m_comfortSettings) {
      using IsMenuActiveFn = bool (__cdecl*)(uint32_t menuId, uint32_t unused);
      bool dialogue = state == VrGameStateKind::Menu && reinterpret_cast<IsMenuActiveFn>(VrGame::IsMenuActive)(0x3F1, 0);
      m_comfortSettings->update(state == VrGameStateKind::InGame || dialogue);
    }

    if (m_developerMode)
      m_developerMode->update(state);

    if (m_manualReload)
      m_manualReload->update();

    // 13/11 (d3d9.vrTitanUseBt7274Model): TitanFallout's BT given BT-7274's model at the main menu, before a save's BT is built.
    // Here, before the panel's early return (log c41c: the main menu draws the panel frame, the old call further down never ran)
    if (state == VrGameStateKind::MainMenu)
      vrTitanModelTick();

    if (showsPanel(state)) {
      m_layer = InterfaceLayer::None;
      vrModwvrGameFrame(state, 0.0f);   // 05/12: the MODWVR game profile put back on the main menu / a load (vr_game_settings.cpp)
      hideHud();
      hideHandHud();
      m_powerCharge.reset();
      m_powerRefusal.reset();

      if (m_chargeRing)
        m_chargeRing->hide();

      hideQuickPanels();
      renderPanelFrame(main, state);
      return;
    }

    // 07/11 (MODWVR's holster): the weapon out only while a hand holds it, never drawn back by the mod
    if (m_weaponDrawn && state == VrGameStateKind::InGame && !vrModwvrHolsterEnabled())
      m_weaponDrawn->update();

    m_layer = chooseLayer(state);
    m_hudRendered  = false;
    m_handHudRendered = false;
    m_menuRendered = false;
    m_overPipBoy   = state == VrGameStateKind::PipBoy;
    m_menuDrawn    = !m_overPipBoy;
    m_dialogueSpeaker = m_controls.takeDialogueSpeaker();

    // The panel is placed again when it switches from the whole frame to a
    // menu drawn in game
    if (m_layer != InterfaceLayer::Menu || !m_panelShowsMenu)
      hidePanel();

    if (m_texturesFailed || !m_renderCamera.acquire() || !createEyeTextures()) {
      g_originalSwap(main, nullptr);
      return;
    }

    vrPerfMark(VrPerf::FrameWait);
    VrFrameTiming timing = m_backend.waitFrame();
    g_sections.mark(13);
    g_framePeriodMs = timing.predictedPeriod > 0 ? double(timing.predictedPeriod) * 1e-6 : 0.0;   // 06/12 round 14 (perf-0512)
    beginBlockProbe("the frame's wait done");   // 05/12 (perf-0512): the checkpoints of 'input, camera and aircraft'
    vrPerfMark(VrPerf::FrameAfterWait);
    VrD3D9Bridge::beginFrame(m_device, m_backend);
    vrHitchMark("bridge frame begun");   // 05/12 round 5 (perf-0512; 052146: 50-91 ms between 'the frame's wait done' and 'input polled')
    m_paced = timing.paced;

    if (!timing.shouldRender) {
      VrD3D9Bridge::submitEmptyFrame(m_device, m_backend, timing.predictedDisplayTime);
      g_originalSwap(main, nullptr);
      return;
    }

    if (FAILED(m_device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &m_gameTarget))) {
      VrD3D9Bridge::submitEmptyFrame(m_device, m_backend, timing.predictedDisplayTime);
      g_originalSwap(main, nullptr);
      return;
    }

    vrHitchMark("back buffer taken");   // 05/12 round 5 (perf-0512)
    // 06/12 round 13 (perf-0512; 060021: the poll 88-208 ms a frame as the headset's stream dropped and the lock screen came, 4.8 fps): with the
    // lock screen in front, or after two polls over 150 ms in a row, the last input kept and the runtime asked again 1 s later
    static VrInputState s_lastInput;
    static auto s_pollAgainAt = std::chrono::steady_clock::time_point();
    static uint32_t s_slowPolls = 0, s_backoffs = 0;
    const auto pollFrom = std::chrono::steady_clock::now();
    const bool keepInput = vrDesktopLockScreenUp() || pollFrom < s_pollAgainAt;
    VrInputState input = keepInput ? s_lastInput : m_backend.pollInput(timing.predictedDisplayTime);

    if (!keepInput) {
      double pollMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pollFrom).count();
      s_slowPolls = pollMs > 150.0 ? s_slowPolls + 1 : 0;

      if (s_slowPolls >= 2) {
        s_slowPolls = 0;
        s_pollAgainAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);

        if (s_backoffs++ < 40)
          Logger::warn(str::format("VR: Input: the runtime's input poll took ", pollMs, " ms twice running (the headset's stream dropped?): the last input kept, asked again in 1 s"));
      }

      s_lastInput = input;
    }
    g_inputPollMs = keepInput ? 0.0 : std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pollFrom).count();   // 07/12 perf0712b
    vrWoundsSetDevice(m_device);
    vrHitchMark("input polled");
    // 07/12 (gatilho0712, vr_trigger_hands.cpp; d3d9.vrHandSmoothing / d3d9.vrTriggerHysteresis): the controllers' poses through a One-Euro in the
    // room's space, and (a firearm drawn) the right trigger's fire by its analog value with hysteresis and a 90 ms tap buffer, before anything
    // below reads them (the revolver as the weapon hand saw it last frame; piloting the Titan the runtime's button as before)
    vrHandSmoothingApply(input);
    vrTriggerApply(input, state == VrGameStateKind::InGame, m_weaponHand && m_weaponHand->actionRoll(), vrPadPiloting());
    vrBodyMapSetDevice(m_device);
    g_statsDevice = m_device;   // 05/12 (perf-0512 round 2)
    vrHdrScrubSetDevice(m_device);
    vrThermalHeatSetDevice(m_device);   // 04/12 later: the thermal view's warm bodies (drawn in each eye's pass)
    // 03/12 (user: "a MARK button"; d3d9.vrMarkButton): both grips held, then Y = a marked block in the log; that Y taken before anything reads it
    updateMarkChord(input, state);
    // 05/12 (user: "the MODWVR add-on night-vision in our mod, with OUR night vision"; vr_thermal.cpp, d3d9.vrNightVision*): the right hand beside
    // the right temple + A switches our night vision, the left hand beside the left temple + X the Pip-Boy light; that press taken from
    // everything else (the rides' A = exit, X's chords) until let go
    {
      bool playing = state == VrGameStateKind::InGame && input.hasActions && !(m_quickMenu && m_quickMenu->isOpen());
      const VrControllerState& gl = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& gr = input.controllers[uint32_t(VrHand::Right)];
      bool a = input.hasActions && input.actions.isPressed(VrAction::Activate);
      bool x = input.hasActions && input.actions.isPressed(VrAction::Reload);
      uint32_t taken = vrNightVisionInput(playing, input.isHeadTracked, input.headPose, gl.isActive, gl.gripPose, gr.isActive, gr.gripPose, a, x);

      if (taken & 1u)
        input.actions.setPressed(VrAction::Reload, false);

      if (taken & 2u)
        input.actions.setPressed(VrAction::Activate, false);

      if (taken & 4u) {
        float hold = m_pipBoyControl.lightHoldTime();
        bool asked = m_controls.requestPipBoyLight(hold);
        Logger::info(str::format("VR: Night vision: the Pip-Boy light: the game's Pip-Boy control held ", hold, " s (+0.25) ",
          asked ? "now" : hold <= 0.0f ? "NOT: the light's setting was not found" : "NOT: a switch is already running"));
      }
    }
    // 06/12 (user: "Filthy Flashlight ... lanterna"; vr_flashlight.cpp, d3d9.vrFlashlight): the right hand at the Pip-Boy's screen + the left trigger
    // held 0.5 s (MODWVR's / Filthy Flashlight's 'hold the left trigger near the Wrist-Boy') switches the Pip-Boy light by the game's control, as the
    // temple gesture; on foot only, not sighting (the left trigger stays the vehicles' and the hold-breath's). The light then rides the left hand's beam
    {
      const VrControllerState& fl = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& fr = input.controllers[uint32_t(VrHand::Right)];
      bool playing = state == VrGameStateKind::InGame && input.hasActions && !(m_quickMenu && m_quickMenu->isOpen());
      bool onFoot = !vrTitanModeActive() && !vrAircraftPiloting() && !vrOwnCarSeated() && !vrDrivablesRiding() && !vrScopeSighting();
      bool leftTrigger = input.hasActions && input.actions.isPressed(VrAction::Magazine);
      float apart = fl.isActive && fr.isActive ? vrLength(fl.gripPose.position - fr.gripPose.position) : -1.0f;
      uint32_t taken = vrFlashlightInput(playing, onFoot, m_rightHandAtPipBoy, leftTrigger, apart);

      if (taken & 1u)
        input.actions.setPressed(VrAction::Magazine, false);

      if (taken & 4u) {
        float hold = m_pipBoyControl.lightHoldTime();
        vrFlashlightNoteRequest(m_controls.requestPipBoyLight(hold), hold);
      }

      VrGameCameraPose leftGame = fl.isActive && m_hasReference ? handInGame(fl) : VrGameCameraPose { };
      // 06/12 round 2: the left hand as DRAWN (kept right after its placement, the model's draw shift added): its bones are shifted
      VrVector3 drawnAt;
      VrGameRotation drawnRot;
      bool drawn = m_weaponHand && m_weaponHand->firstPersonHand(0, drawnAt, drawnRot);
      // 06/12 round 4 (d3d9.vrFlashlightHandBlocks): the right hand as drawn, to block the beam
      VrVector3 rightAt;
      VrGameRotation rightRot;
      bool right = fr.isActive && m_weaponHand && m_weaponHand->firstPersonHand(1, rightAt, rightRot);
      vrFlashlightFrame(state == VrGameStateKind::InGame, fl.isActive && m_hasReference, leftGame.position, leftGame.forward, drawn, drawnAt, drawnRot,
        right, rightAt, rightRot);
      // 06/12 (user: MODWVR's Gun Rattle add-on "adicione isso ao nosso mod"; vr_gun_rattle.cpp, d3d9.vrGunRattle): a firearm shaken rattles,
      // heard from the gun's side of the head
      VrGameCameraPose rattleHead = m_hasReference && input.isHeadTracked
        ? vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, input.headPose), VrGameUnitsPerMetre) : VrGameCameraPose { };
      vrGunRattleFrame(playing, onFoot, m_hasReference && input.isHeadTracked ? &rattleHead : nullptr);
    }
    // 04/12 (user: New Vegas Drivables' thermal view in our Vertibird; d3d9.vrVertibirdThermal; vr_thermal.cpp): in it X held + Y cycles the
    // thermal view (white hot, black hot, off); that Y taken from its first frame (as the MARK's), so no pause / Wait / VR menu sees it
    // (kept through a menu or the Pip-Boy, drawn only in game)
    {
      bool inVertibird = vrAircraftPiloting() && m_aircraft.kind() == VrAircraft::Kind::Vertibird;
      bool inGame = state == VrGameStateKind::InGame && input.hasActions;
      bool thermalX = inGame && input.actions.isPressed(VrAction::Reload);
      bool thermalY = inGame && (input.actions.isPressed(VrAction::PauseHold) || input.actions.isPressed(VrAction::MenuOption));

      if (vrThermalInput(thermalX, thermalY, inVertibird && inGame)) {
        input.actions.setPressed(VrAction::PauseHold, false);
        input.actions.setPressed(VrAction::MenuOption, false);
      }

      vrThermalFrame(inVertibird, inGame, vrFsrActive());
      vrHitchMark("night vision, thermal");
    }
    // 05/12 (user: "a button on the controller that opens the mod's F10 menu"; d3d9.vrDrivablesMenuChord; vr_foreign_menu.cpp): Y held, then the
    // right stick's click, sends New Vegas Drivables' menu key; both taken here, before the VR menus, the rides, bullet time and the controls read them
    vrForeignMenuChord(input, state);
    updateLobbyScreen(input, state);
    vrHitchMark("MARK chord, menu chord, lobby");

    // 02/11 (user: the VR menu opened by Y+B as the Mario Galaxy mod's): Y (the pause held) and B (jump) together open
    // or close it, neither going to the game meanwhile; while it is open the right trigger and A are its own
    if (m_quickMenu && input.hasActions) {
      bool y = input.actions.isPressed(VrAction::PauseHold) || input.actions.isPressed(VrAction::MenuOption);
      bool b = input.actions.isPressed(VrAction::Jump) || input.actions.isPressed(VrAction::MenuBack);

      if (y && b && !m_quickMenuCombo && input.isHeadTracked) {
        m_quickMenuCombo = true;
        m_quickMenu->toggle(input.headPose);
      } else if (!y && !b) {
        m_quickMenuCombo = false;
      }

      bool trigger = input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::MenuSelect)
        || input.actions.isPressed(VrAction::MenuRightTrigger);

      if (m_quickMenu->isOpen()) {
        const VrControllerState& aimLeft  = input.controllers[uint32_t(VrHand::Left)];
        const VrControllerState& aimRight = input.controllers[uint32_t(VrHand::Right)];
        const VrPose* aims[VrHandCount] = { };
        bool triggers[VrHandCount] = { };
        aims[uint32_t(VrHand::Left)]      = aimLeft.isActive ? &aimLeft.aimPose : nullptr;
        aims[uint32_t(VrHand::Right)]     = aimRight.isActive ? &aimRight.aimPose : nullptr;
        triggers[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::Magazine) || input.actions.isPressed(VrAction::MenuLeftTrigger);
        triggers[uint32_t(VrHand::Right)] = trigger;
        m_quickMenu->update(input.headPose, aims, triggers);
      }

      if (m_quickMenuCombo || m_quickMenu->isOpen()) {
        for (VrAction a : { VrAction::PauseHold, VrAction::Jump, VrAction::MenuOption, VrAction::MenuBack })
          input.actions.setPressed(a, false);
      }

      if (m_quickMenu->isOpen()) {
        for (VrAction a : { VrAction::Attack, VrAction::Activate, VrAction::MenuSelect, VrAction::MenuRightTrigger, VrAction::Pause,
                            VrAction::Magazine, VrAction::MenuLeftTrigger })
          input.actions.setPressed(a, false);
      }
    }
    // 13/11 (co-op PvP): a hand another player tore off grips and pulls nothing in the game, on foot (vr_pvp_hits.cpp)
    vrPvpFilterInput(input, state == VrGameStateKind::InGame && !vrTitanModeActive() && !vrAircraftPiloting() && m_chuteState == 0);
    updateTitanMapPointing(input, state);
    trackHead(input);

    // 26/10 (user: recentring the view by holding the controller's button broke the arms, the hands and the body):
    // SteamVR moved its tracking space, the reference is taken again where the head is; so too on a jump of the head
    // no one can make in a frame, even a long one (half a metre; a fast turn over a slow frame is no recentre)
    bool jumped = input.isHeadTracked && m_hasLastHead && vrLength(input.headPose.position - m_lastHead.position) > 0.5f;

    if (input.isHeadTracked) {
      m_lastHead    = input.headPose;
      m_hasLastHead = true;
    }

    if (input.isHeadTracked && (!m_hasReference || input.recentred || jumped)) {
      if (m_hasReference)
        Logger::info(input.recentred ? "VR: The view is centred again after SteamVR's recentre"
                                     : "VR: The head jumped in a frame (a recentre), the view is centred again");

      m_reference    = vrMakeRecenterReference(input.headPose);
      m_hasReference = true;
      // 09/12 (andar0912): MODWVR clears the room walk still pending and the view's smoothing at a recentre
      vrModwvrPendingClear("recentre");
      vrModwvrCameraReset();
      updatePosture(input, true, 0.0f);
      vrRideSmoothRecentred();   // 08/12 (camsuave0812): the 'Presa suave' chase camera's heading behind the car again
    }

    // 28/10: calibrated, the eyes' height, the hands' reach and the aim angle
    updateBodyMatch(input, state);
    vrHitchMark("PvP input, Titan map, head, body match");

    // The weapon hand decided on the previous frame whether the game aims,
    // the melee guard whether it blocks (the same control), and the gaze
    // whether the Pip-Boy closes
    if (m_weaponHand) {
      m_controls.setGameAim(m_weaponHand->wantsGameAim() || (m_meleeSwing && m_meleeSwing->wantsBlock()));

      if (m_steadyAim)
        m_steadyAim->setSteadied(m_weaponHand->leftHandOnWeapon());
    }

    m_controls.setSwingsWithHand((m_meleeSwing && m_meleeSwing->swingsWithHand())
      || (m_handThrow && m_handThrow->throwsWithHand()));

    m_controls.setMenuBack(m_closePipBoy);

    // The prompt's hand was chosen on the previous frame too
    m_controls.setPromptAtLeftHand(m_promptShown && m_promptAt == VrHand::Left);

    // 12/11: the Pip-Boy editor takes the right grip and A at the Pip-Boy (not the light)
    updatePipBoyAdjust(input, state);
    vrHitchMark("Pip-Boy adjust");

    // The right grip switches the Pip-Boy light while the right hand is at it
    // 13/11 (co-op PvP): not a right hand torn off
    m_rightHandAtPipBoy = !m_pipAdjTaken && !vrPvpHandLost(1) && isRightHandAtPipBoy(input, state);
    m_controls.setRightHandAtPipBoy(m_rightHandAtPipBoy ? m_pipBoyControl.lightHoldTime() : 0.0f);

    // The right grip holsters or draws at the holster, and the trigger does
    // not draw the holstered weapon
    m_controls.setRightHandAtHolster(handAtHolster(VrHand::Right));

    // X changes the ammunition in the left hand, the quick wheel holds the
    // right stick
    m_controls.setReloadTaken(m_ammoInHand);
    // 27/10 (user: aiming, the character doesn't turn with the right stick): sighting through a scope, the right
    // stick still turns; pushed up or down (more than aside) it zooms (up in, down out)
    m_controls.setRightStickTaken((m_quickWheel && m_quickWheel->isOpen()) || vrAircraftPiloting());
    m_controls.setSneakTaken(m_chuteState != 0);
    m_controls.setPointersTaken((m_quickMenu && m_quickMenu->isOpen()) || (m_lobbyScreen && m_lobbyScreen->isOpen()) || vrNetChatScreenOpen()
      || vrPipBoySelectOpen() || vrHostPanelOpen() || (m_pvpScreen && m_pvpScreen->isOpen()) || vrVehicleMenuOpen()
      || vrForeignMenuTakesPointers());
    // 07/12 (fgmenu0712): the same panels and the quick wheel, for the frame gen's watch around our menus (measurement only)
    vrFrameGenNoteOurMenu((m_quickMenu && m_quickMenu->isOpen()) || (m_quickWheel && m_quickWheel->isOpen()) || (m_lobbyScreen && m_lobbyScreen->isOpen())
      || vrNetChatScreenOpen() || vrPipBoySelectOpen() || vrHostPanelOpen() || (m_pvpScreen && m_pvpScreen->isOpen()) || vrVehicleMenuOpen()
      || vrForeignMenuTakesPointers());

    // The Pip-Boy inventory's hotkey wheel takes the navigation stick
    m_controls.setHotKeyWheelShown(state == VrGameStateKind::PipBoy && VrGameHotKeys::inventoryWheelShown());
    // 28/10 (user: moving through the Pip-Boy with the left stick walks him): with the right stick; 29/10 (user: the
    // left one moves through it too, it must only walk): the menus see no left stick meanwhile (their own gamepad
    // state; the dead zone raised before, iXenonMenuStickDeadZone, is never read by the game)
    {
      bool open = state == VrGameStateKind::PipBoy && !m_menuOverPipBoy;
      m_controls.setPipBoyOpen(open);
      VrGamepadHook::setMenusWithoutLeftStick(open);

      if (open != m_loggedPipBoyStick) {
        m_loggedPipBoyStick = open;

        if (open) {
          Logger::info("VR: The Pip-Boy open: moved through with the right stick, the left one walks (the menus see no left stick)");
          // 29/10 (diagnostics, user: a green light opening it): the lights near the player logged meanwhile
          vrWeaponHandDiagLights();
        }
      }
    }
    m_controls.setHandsFree(m_weaponDrawn && m_weaponDrawn->playerHolstered());

    // 16/11 (MODWVR 1.1.6's dual wield): the grips and triggers as pulled, then the second gun's hand's taken from the rest of the game: its grip is
    // not the weapon's support nor a grab, its left trigger not the magazine's (the right trigger is taken by the left-hand weapon's swap below)
    m_dwRawGrip[0]    = input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip);
    m_dwRawGrip[1]    = input.hasActions && input.actions.isPressed(VrAction::Grab);
    m_dwRawTrigger[0] = input.hasActions && input.actions.isPressed(VrAction::Magazine);
    m_dwRawTrigger[1] = input.hasActions && input.actions.isPressed(VrAction::Attack);
    vrHitchMark("the controls' flags");

    // 29/11 stage 3 (vr_warthog_diag; d3d9.vrWarthogTriggers / vrWarthogThirdPerson): seated in the Warthog the triggers are its pedals
    // (RT / LT, RB in the turret) and the left stick's click its view: none of them ours or the game's meanwhile
    if (state == VrGameStateKind::InGame && input.hasActions) {
      bool takeTriggers = false, takeSneak = false;
      vrWarthogNoteButtons(m_dwRawTrigger[1], m_dwRawTrigger[0], input.actions.isPressed(VrAction::Sneak), takeTriggers, takeSneak);

      if (takeTriggers) {
        input.actions.setPressed(VrAction::Attack, false);
        input.actions.setPressed(VrAction::Magazine, false);
      }

      if (takeSneak)
        input.actions.setPressed(VrAction::Sneak, false);

      // 29/11 stage 17: driving, a grip away from the wheel = the mod's boost (X), B (our Jump) = its handbrake (Y), the donut
      bool takeB = false;
      vrWarthogDriveButtons(m_dwRawGrip[0], m_dwRawGrip[1], input.actions.isPressed(VrAction::Jump), m_dwRawTrigger[1], takeB);

      if (takeB)
        input.actions.setPressed(VrAction::Jump, false);

      // 07/12 (html0712; log 1946: 41 'Block hitch' of 5-8.5 ms from 'the controls' flags' to 'own car / Drivables input, holster keys',
      // most in the first 3 minutes and at the horse's boarding L2514-2533): the pieces between, timing only (d3d9.vrBlockProbes)
      vrHitchMark("Warthog buttons");

      // 30/11 own cars, stage 1 (vr_own_car.cpp): A pointed at one of our cars boards it; in its seat its controls are taken here
      // (before the magazine's A, the game and the rest of ours read them)
      {
        static auto ownWas = std::chrono::steady_clock::now();
        auto ownNow = std::chrono::steady_clock::now();
        float ownStep = std::clamp(std::chrono::duration<float>(ownNow - ownWas).count(), 0.0f, 0.1f);
        ownWas = ownNow;
        VrOwnCarInput oc;
        oc.live = m_hasReference;

        for (uint32_t h = 0; h < 2; h++) {
          const VrControllerState& hc = input.controllers[h];
          oc.tracked[h] = oc.live && hc.isActive;

          if (oc.tracked[h]) {
            VrGameCameraPose hp = handInGame(hc);
            oc.hand[h] = hp.position;
            oc.aim[h]  = hp.forward;
          }

          oc.grip[h] = m_dwRawGrip[h];
        }

        oc.triggerRight = m_dwRawTrigger[1];
        oc.triggerLeft  = m_dwRawTrigger[0];
        oc.a     = input.actions.isPressed(VrAction::Activate);
        oc.b     = input.actions.isPressed(VrAction::Jump);
        oc.y     = input.actions.isPressed(VrAction::PauseHold) || input.actions.isPressed(VrAction::MenuOption);
        oc.sneak = input.actions.isPressed(VrAction::Sneak);
        oc.horn  = input.actions.isPressed(VrAction::Vats);
        oc.move  = input.actions.move;
        oc.turn  = input.actions.turn;
        oc.headKnown = input.isHeadTracked && m_hasReference;

        if (oc.headKnown) {
          oc.head = trackingPointInGame(input.headPose.position);
          VrVector3 ahead = trackingPointInGame(input.headPose.position + vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f }));
          oc.headForward = ahead - oc.head;

          // 08/12 (camsuave0812): 'Presa suave': the head's way as seen in the picture (the tank's head aim goes where you look)
          if (!m_bulletCinema && m_warthogChaseOn && vrWarthogThirdHandsAtSeat())
            vrRideSmoothAimRotate(oc.headForward);
        }

        VrOwnCarTake ot;
        vrOwnCarInputFrame(oc, ownStep, ot);
        vrHitchMark("own car input");   // 07/12 html0712
        // 03/12 a (vr_drivables.cpp, d3d9.vrDrivablesGripHands): the hands near a New Vegas Drivables ride's grips
        vrDrivablesHandsFrame(oc.tracked, oc.hand);
        vrHitchMark("Drivables hands");   // 07/12 html0712

        if (ot.triggers) {
          if (!ot.keepAttack)   // 30/11 later: the armed driver's RT fires
            input.actions.setPressed(VrAction::Attack, false);
          input.actions.setPressed(VrAction::Magazine, false);
        }

        if (ot.activate)
          input.actions.setPressed(VrAction::Activate, false);

        if (ot.jump)
          input.actions.setPressed(VrAction::Jump, false);

        if (ot.sneak)
          input.actions.setPressed(VrAction::Sneak, false);

        // 30/11: the driver's horn (vrBulletTimeUpdate, later in this frame, never sees that click)
        if (ot.vats)
          input.actions.setPressed(VrAction::Vats, false);

        if (ot.grips) {
          if (!ot.keepRightGrip)   // 30/11 later: the armed driver's gun hand
            input.actions.setPressed(VrAction::Grab, false);
          input.actions.setPressed(VrAction::TwoHandGrip, false);
        }

        if (ot.move)
          input.actions.move = VrVector2 { };

        if (ot.turn)
          input.actions.turn = VrVector2 { };
      }

      // 03/12 f (vr_drivables.cpp, d3d9.vrDrivablesNoBulletTime): no bullet time in a New Vegas Drivables ride nor just after one
      if (vrDrivablesBlocksBulletTime())
        input.actions.setPressed(VrAction::Vats, false);

      // 02/12 c (vr_drivables.cpp, d3d9.vrDrivablesButtons; the d910 log: only A, Y (Jump), L3 and the left stick ever reached the game's pad
      // in its rides): the mod's own keys from our buttons (fnv-re\drivables-controles.md), what they use kept from the game and from us
      {
        VrDrivablesButtonsIn bi;
        bi.live = m_hasReference;
        bi.x = input.actions.isPressed(VrAction::Reload);
        bi.y = input.actions.isPressed(VrAction::PauseHold) || input.actions.isPressed(VrAction::MenuOption);
        bi.a = input.actions.isPressed(VrAction::Activate);
        bi.b = input.actions.isPressed(VrAction::Jump);
        bi.leftTrigger = m_dwRawTrigger[0];
        bi.rightTrigger = m_dwRawTrigger[1];
        bi.leftGrip = m_dwRawGrip[0];
        bi.rightGrip = m_dwRawGrip[1];
        bi.leftClick = input.actions.isPressed(VrAction::Sneak);
        bi.rightClick = input.actions.isPressed(VrAction::Vats);
        bi.moveY = input.actions.move.y;
        bi.turnX = input.actions.turn.x;   // 03/12 g: a plane's rudder
        VrDrivablesButtonsTake bt;
        vrDrivablesButtons(bi, bt);
        vrHitchMark("Drivables buttons");   // 07/12 html0712

        if (bt.reload)      input.actions.setPressed(VrAction::Reload, false);
        if (bt.y)         { input.actions.setPressed(VrAction::PauseHold, false); input.actions.setPressed(VrAction::MenuOption, false); }
        if (bt.activate)    input.actions.setPressed(VrAction::Activate, false);
        if (bt.jump)        input.actions.setPressed(VrAction::Jump, false);
        if (bt.attack)      input.actions.setPressed(VrAction::Attack, false);
        if (bt.leftTrigger) input.actions.setPressed(VrAction::Magazine, false);
        if (bt.leftGrip)    input.actions.setPressed(VrAction::TwoHandGrip, false);
        if (bt.rightGrip)   input.actions.setPressed(VrAction::Grab, false);
        if (bt.leftClick)   input.actions.setPressed(VrAction::Sneak, false);
        if (bt.rightClick)  input.actions.setPressed(VrAction::Vats, false);
      }

      // 02/12 (vr_drivables.cpp, d3d9.vrDrivablesThirdPerson): in New Vegas Drivables' rides the left stick's click switches FNVVR's own
      // chase view, as in our own cars (an aircraft: a double click, the clicks still the game's)
      {
        bool takeClick = false;
        vrDrivablesInputFrame(m_hasReference, input.actions.isPressed(VrAction::Sneak), takeClick);

        if (takeClick)
          input.actions.setPressed(VrAction::Sneak, false);
      }
    } else {
      bool takeClickOff = false;
      vrDrivablesInputFrame(false, false, takeClickOff);
      VrDrivablesButtonsIn biOff;
      VrDrivablesButtonsTake btOff;
      vrDrivablesButtons(biOff, btOff);   // 02/12 c: the mod's keys let go outside the game
      VrOwnCarInput ocOff;
      VrOwnCarTake otOff;
      vrOwnCarInputFrame(ocOff, 0.0f, otOff);
      bool takeTriggers = false, takeSneak = false, takeB = false;
      vrWarthogNoteButtons(false, false, false, takeTriggers, takeSneak);
      vrWarthogDriveButtons(false, false, false, false, takeB);
    }

    if (state == VrGameStateKind::InGame && input.hasActions && vrDualWieldEnabled()) {
      if (vrOffhandHolds(0)) {
        input.actions.setPressed(VrAction::TwoHandGrip, false);
        input.actions.setPressed(VrAction::Magazine, false);
      }

      if (vrOffhandHolds(1))
        input.actions.setPressed(VrAction::Grab, false);

      // 22/11 (d3d9.vrSecondGunReload): a right trigger press begun at the left second gun's well or rack part, holding its magazine, or at the pouch with
      // its magazine out is its reload's until let go: the right hand's weapon does not fire it
      if (vrOffhandReloadTakesRightTrigger(m_dwRawTrigger[1]))
        input.actions.setPressed(VrAction::Attack, false);
    }

    // 07/11 (MODWVR 0x1054D7E3: a weapon in the left hand fires with the left trigger), the right one firing nothing
    if (vrModwvrHolsterEnabled() && m_modwvrHolster.visible() && m_modwvrHolster.holder() == 0
     && state == VrGameStateKind::InGame && input.hasActions && !(m_quickMenu && m_quickMenu->isOpen())) {
      input.actions.setPressed(VrAction::Attack, input.actions.isPressed(VrAction::Magazine));
      input.actions.setPressed(VrAction::Magazine, false);
    }

    // 14/11: the right trigger as the player pulled it, before anything below takes it from the game: the Pip-Boy's button gate
    // (updatePipBoyGaze) reads this one (vrPipBoyOpenNeedsButton)
    m_pipOpenRawAttack = input.hasActions && input.actions.isPressed(VrAction::Attack);
    // 14/11: the hands' X (left, Reload) and A (right, Activate) as pressed, for the holsters' hold A / X and the hotkey wheel's A
    m_holsterKey[0] = input.hasActions && input.actions.isPressed(VrAction::Reload);
    m_holsterKey[1] = input.hasActions && input.actions.isPressed(VrAction::Activate);
    // 14/11: the grips as the player pressed them (vr_filthy_snacks: a squeeze ends the empty bottle's sticky hold)
    m_snackRawGrip[0] = input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip);
    m_snackRawGrip[1] = input.hasActions && input.actions.isPressed(VrAction::Grab);
    vrHitchMark("own car / Drivables input, holster keys");

    // 11/11 (user: "the favourite weapons' wheel on the right stick down: I want it holding the grip + trigger"): the right
    // grip held, then the trigger pulled, opens it (the trigger fires no shot); it stays open while either is held, the
    // cell pointed at chosen when both are let go. The hand must be empty of anything else (not holding an object or an
    // NPC, not at the holster or the Pip-Boy). Both kept from the game while it is open and until both are let go
    {
      bool inGame = state == VrGameStateKind::InGame && input.hasActions && !vrAircraftPiloting() && !vrTitanModeActive();
      bool grip   = inGame && input.actions.isPressed(VrAction::Grab);
      bool trig   = inGame && input.actions.isPressed(VrAction::Attack);
      bool pulled = trig && !m_wheelTrigWas;
      bool open   = m_quickWheel && m_quickWheel->isOpen();
      m_wheelTrigWas = trig;

      // 17/11 (user: "why doesn't the wheel on right grip + trigger work?"; log roleta-d3d9 L1606-1681: a gun drawn from holster 1, then every
      // grip + trigger refused with "the right hand is busy (... holster 1 ...)": with a weapon out the right grip is the holster's hold of it).
      // d3d9.menu "Troca de arma": holsters only (0): no wheel; the wheel only (1): the holsters do not hold the grip; both (2): as before
      const uint32_t swapMode = vrOptionsWeaponSwap();
      bool handFree = !m_rightHandAtPipBoy && (swapMode == 1 || !handAtHolster(VrHand::Right)) && !vrNpcTouchHolds(1)
        && !(m_physicsGrab && m_physicsGrab->holds(VrHand::Right)) && !(m_quickMenu && m_quickMenu->isOpen());
      // 04/12 l (the 2246 log: on the Light enduro the wheel opened 7 times at 27-29 m/s with the right trigger the throttle (RT 255) and the
      // right grip on the bar, nothing chosen; the 2246 flatbed L13566 the left one with the brake): refused while a ride moves
      // (vr_drivables.cpp, d3d9.vrDrivablesWheelStopSpeed)
      bool rideRefuses = !open && swapMode != 0 && grip && pulled && handFree && vrDrivablesWheelChordRefused(1);
      bool chord = swapMode != 0 && (open ? (grip || trig) : (grip && pulled && handFree && !rideRefuses));

      if (swapMode == 0 && grip && pulled) {
        static uint32_t said = 0;

        if (said++ < 3)
          Logger::info("VR: The quick wheel not opened by grip + trigger: the menu's Troca de arma is on Coldres (holsters only)");
      }

      if (chord && !m_wheelChord && !open)
        Logger::info("VR: The quick wheel asked by the right grip + trigger (the trigger's pull kept from the game)");
      else if (grip && pulled && !handFree && !open) {
        static uint32_t said = 0;

        if (said++ < 10)
          Logger::info(str::format("VR: The quick wheel not opened by grip + trigger: the right hand is busy (Pip-Boy ", m_rightHandAtPipBoy ? 1 : 0,
            ", holster ", handAtHolster(VrHand::Right) ? 1 : 0, ", holds an NPC ", vrNpcTouchHolds(1) ? 1 : 0,
            ", holds an object ", m_physicsGrab && m_physicsGrab->holds(VrHand::Right) ? 1 : 0, ")"));
      }

      // 19/11 (d3d9.vrNoAttackMove): whether the walking stick is pushed (a shot's animation then leaves the stick's walk alone)
      vrSetMoveStickActive(input.hasActions && vrLength(VrVector3 { input.actions.move.x, input.actions.move.y, 0.0f }) > 0.15f);

      // 19/11: one wheel at a time: the right's chord only while the left's has not the wheel
      if (open && m_wheelHand == 0)
        chord = false;

      m_wheelChord = chord;

      if (chord)
        m_wheelEat = true;
      else if (!grip && !trig)
        m_wheelEat = false;

      if (m_wheelEat) {
        input.actions.setPressed(VrAction::Attack, false);
        input.actions.setPressed(VrAction::Grab, false);
      }

      // 19/11 (user: "a roleta nas duas maos"; d3d9.vrWheelBothHands): the LEFT grip held, then the left trigger pulled, the left hand empty (no second weapon,
      // not holding the main weapon nor its support, no magazine or reload part, not at a holster, nor an NPC or an object, no item pulled out): the wheel at the
      // left hand. Choosing: the left trigger let go (the grip still held, so a weapon chosen for the left hand stays in it); the grip let go first closes it
      // with nothing. The raw grip / trigger (before the second weapon's mask)
      {
        bool gripL = inGame && m_dwRawGrip[0];
        bool trigL = inGame && m_dwRawTrigger[0];
        bool pulledL = trigL && !m_wheelTrigWasLeft;
        m_wheelTrigWasLeft = trigL;
        bool ownsWheel = open && m_wheelHand == 0;
        // 22/11 (user: "once it is in the left hand I can't open the wheel again to put it away"; log 22/11 L2623: refused with 'second weapon 1'): a second
        // weapon does not keep the wheel shut. A melee one's trigger fires nothing; a GUN's (user, 2nd test: "with the weapon in the LEFT hand I can't remove
        // it or open the wheel") is the wheel's when the grip was pressed first: that press is kept from the gun (m_wheelEatLeft masks od.trigger[0] below),
        // a trigger pulled with the grip open fires as before. The grip squeezed at a holster still puts it back (not free there)
        bool freeL = vrWheelBothHands() && swapMode != 0 && !(m_modwvrHolster.visible() && m_modwvrHolster.holder() == 0)
          && !handAtHolster(VrHand::Left) && !vrNpcTouchHolds(0) && !(m_physicsGrab && m_physicsGrab->holds(VrHand::Left))
          && !(m_quickMenu && m_quickMenu->isOpen()) && !(m_weaponHand && m_weaponHand->heldByBothHands())
          && !(m_manualReload && (m_manualReload->leftHandBusy() || m_manualReload->magazineState() == VrMagazineState::InHand
               || m_manualReload->magazineState() == VrMagazineState::Seating))
          && !(vrHolsters8Enabled() && m_holsters8.holdsItem(0));
        bool chordL = ownsWheel ? (gripL && trigL) : (!open && gripL && pulledL && freeL && !vrDrivablesWheelChordRefused(0));   // 04/12 l

        if (ownsWheel && !gripL && m_quickWheel) {
          m_quickWheel->cancelChoice();
          Logger::info("VR: Wheel: the left grip let go first: closed with nothing chosen");
        }

        if (chordL && !m_wheelChordLeft && !ownsWheel) {
          m_wheelHand = 0;
          Logger::info(!vrOffhandHolds(0) ? "VR: Wheel: asked by the left grip + trigger (the left hand is empty)"
            : vrOffhandMeleeActive() ? "VR: Wheel: asked by the left grip + trigger (the left hand holds a melee second weapon: GUARDAR puts it away, another weapon takes its place)"
            : "VR: Wheel: left wheel with a gun in the left: grip first, trigger masked (the gun does not fire this press; GUARDAR puts it away, another weapon takes its place)");
        } else if (gripL && pulledL && !freeL && !open && vrWheelBothHands()) {
          static uint32_t said = 0;

          if (said++ < 10)
            Logger::info(str::format("VR: Wheel: the left grip + trigger did not open it: the left hand is busy (second weapon ", vrOffhandHolds(0) ? 1 : 0, ", main weapon ",
              m_modwvrHolster.visible() && m_modwvrHolster.holder() == 0 ? 1 : 0, ", holster ", handAtHolster(VrHand::Left) ? 1 : 0, ", reload ",
              m_manualReload && m_manualReload->leftHandBusy() ? 1 : 0, ", both hands on the gun ", m_weaponHand && m_weaponHand->heldByBothHands() ? 1 : 0, ")"));
        }

        if (m_wheelChord && !open)
          m_wheelHand = 1;

        m_wheelChordLeft = chordL;

        if (chordL)
          m_wheelEatLeft = true;
        else if (!gripL && !trigL)
          m_wheelEatLeft = false;

        if (m_wheelEatLeft) {
          input.actions.setPressed(VrAction::TwoHandGrip, false);
          input.actions.setPressed(VrAction::Magazine, false);
        }
      }
    }

    // 23/11 (d3d9.vrAkimboLeftHand; user: the Another Millenia akimbo pistols, "the second gun in the LEFT hand"): with the akimbo gun drawn in the
    // left hand the left trigger fires the same weapon (from the left gun's muzzle: VrWeaponHand::akimboMuzzle), the right trigger from the right
    // gun. A left press is a shot only when the left hand has no reload part, the magazine is in and nothing else is held in it (else the
    // reload's, as before); a new press of one trigger while the other holds the shot lets the game's attack go one frame (a new shot)
    {
      static bool wasLeft = false, wasRight = false, leftFires = false;
      bool on    = state == VrGameStateKind::InGame && input.hasActions && vrAkimboLeftHandActive() && !(m_quickMenu && m_quickMenu->isOpen());
      bool trigL = on && input.actions.isPressed(VrAction::Magazine);
      bool trigR = on && input.actions.isPressed(VrAction::Attack);

      if (trigL && !wasLeft && !leftFires) {
        leftFires = !(m_manualReload && (m_manualReload->leftHandBusy() || m_manualReload->magazineState() != VrMagazineState::InWeapon))
          && !(vrHolsters8Enabled() && m_holsters8.holdsItem(0)) && !vrNpcTouchHolds(0) && !(m_physicsGrab && m_physicsGrab->holds(VrHand::Left));
        static uint32_t logs = 0;

        if (!leftFires && logs < 10 && ++logs)
          Logger::info("VR: Akimbo: the left trigger kept for the reload (the left hand holds a reload part, the magazine is out, or the hand holds something): no shot");
      }

      if (!trigL)
        leftFires = false;

      bool left  = trigL && leftFires;
      bool again = (left && !wasLeft && wasRight) || (trigR && !wasRight && wasLeft);
      vrAkimboTriggers(left, trigR);

      if (left) {
        input.actions.setPressed(VrAction::Magazine, false);
        input.actions.setPressed(VrAction::Attack, !again);
      } else if (again) {
        input.actions.setPressed(VrAction::Attack, false);
      }

      wasLeft  = left;
      wasRight = trigR;
    }

    // 14/11 (MODWVR 1.1.5): the A / X of a hand with an item pulled out of a holster is the item's (hold it to use it), and the A while
    // the hotkey wheel is open toggles a holster: neither goes to the game (the wheel's choice itself is unchanged: grip + trigger)
    if (state == VrGameStateKind::InGame && input.hasActions && vrHolsters8Enabled()) {
      if ((vrHoldUseEnabled() && m_holsters8.holdsItem(1)) || placeCarriedBy(1))
        input.actions.setPressed(VrAction::Activate, false);

      if ((vrHoldUseEnabled() && m_holsters8.holdsItem(0)) || placeCarriedBy(0))
        input.actions.setPressed(VrAction::Reload, false);

      if (m_quickWheel && m_quickWheel->isOpen())
        input.actions.setPressed(VrAction::Activate, false);
    }

    // 14/11 (Filthy Casual TTR): A / X with the empty bottle held "sticky" puts it in the inventory: not the game's
    if (state == VrGameStateKind::InGame && input.hasActions) {
      if (vrFilthySnacksTakesKey(1))
        input.actions.setPressed(VrAction::Activate, false);

      if (vrFilthySnacksTakesKey(0))
        input.actions.setPressed(VrAction::Reload, false);
    }

    // 22/11 (user: "eject the magazines by pressing A"; d3d9.vrEjectMagazineButton): A (the gun in the right hand) / X (the gun in the left: the main one or the
    // wheel's second gun) pressed with nothing to activate ejects its magazine (vr_manual_reload / vr_offhand); that press is kept from the game until let go.
    // After the holsters' and the snacks' own uses of A / X above; not in a menu, the wheel, a vehicle, the Titan, bullet time, the loot panel, with that hand
    // holding an NPC or an object or at a holster, nor as part of a chord with Y or B, nor with a downed co-op friend within 3 m (A held revives him)
    {
      bool chord = input.hasActions && (input.actions.isPressed(VrAction::Jump) || input.actions.isPressed(VrAction::PauseHold)
        || input.actions.isPressed(VrAction::MenuOption));
      bool downedNear = false;
      {
        VrNetTag tags[8];
        uint32_t count = vrNetTags(tags, 8);

        for (uint32_t i = 0; i < count && !downedNear; i++)
          downedNear = tags[i].downed && vrLength(tags[i].head - m_gameCameraPose.position) < 3.0f * VrGameUnitsPerMetre;
      }
      bool ejectAllowed = state == VrGameStateKind::InGame && input.hasActions && !chord && !downedNear && !vrAircraftPiloting() && !vrTitanModeActive()
        && !vrBulletTimeMarksActive() && !(m_quickMenu && m_quickMenu->isOpen()) && !(m_quickWheel && m_quickWheel->isOpen()) && !m_lootTakes;   // 06/12 b: A marks only in ours
      bool rightFree = ejectAllowed && !vrNpcTouchHolds(1) && !(m_physicsGrab && m_physicsGrab->holds(VrHand::Right)) && !handAtHolster(VrHand::Right);
      bool leftFree  = ejectAllowed && !vrNpcTouchHolds(0) && !(m_physicsGrab && m_physicsGrab->holds(VrHand::Left)) && !handAtHolster(VrHand::Left);

      // 29/11 (vr_warthog_diag): whether this kept A from the game, remembered (nothing else changed)
      m_warthogEjectTookA = vrReloadTakesEjectButton(1, input.hasActions && input.actions.isPressed(VrAction::Activate), rightFree);

      if (m_warthogEjectTookA)
        input.actions.setPressed(VrAction::Activate, false);

      if (vrReloadTakesEjectButton(0, input.hasActions && input.actions.isPressed(VrAction::Reload), leftFree))
        input.actions.setPressed(VrAction::Reload, false);
    }

    // 14/11 (user: "a weapon drawn, the trigger at the wrist must not also fire the gun"): with the Pip-Boy's button gate on
    // (d3d9.vrPipBoyOpenNeedsButton), a right trigger pulled with the right hand within d3d9.vrPipBoyOpenReach of the left wrist's
    // screen belongs to the Pip-Boy (it opens or closes it): the game gets no Attack from that pull, until the trigger is let go.
    // Not with the weapon in both hands (two-hand grip), the left hand loading / throwing, a held Pip-Boy, BT's console, the screen in
    // front, nor a weapon fired from the left hand. Taken at the pull only: a trigger already held on arriving at the wrist still fires
    {
      bool raw = m_pipOpenRawAttack && input.actions.isPressed(VrAction::Attack);

      if (!raw) {
        m_pipOpenEat = false;
      } else if (!m_pipOpenEat && !m_pipOpenRawWas && vrPipBoyOpenNeedsButton() && m_pipBoyGazeAvailable
              && state == VrGameStateKind::InGame && m_pipBoyControl.state() == VrPipBoyState::Closed
              && !input.actions.isPressed(VrAction::TwoHandGrip)
              && !(m_manualReload && m_manualReload->leftHandBusy()) && !(m_handThrow && m_handThrow->leftHandBusy())
              && !(m_hhActive && m_weaponHand->pipBoyHandheld()) && !m_titanPipOnConsole && !m_pipFrontShown   // 14/11: the "Na frente" mode too
              && !(vrModwvrHolsterEnabled() && m_modwvrHolster.visible() && m_modwvrHolster.holder() == 0)) {
        const VrControllerState& wl = input.controllers[uint32_t(VrHand::Left)];
        const VrControllerState& wr = input.controllers[uint32_t(VrHand::Right)];
        const VrVector3* wo = m_weaponHand->pipBoyScreen();

        if (wl.isActive && wr.isActive && wo) {
          float d = vrLength(wr.gripPose.position - vrComputeControllerPoint(wl, *wo));

          if (d <= vrPipBoyOpenReach()) {
            m_pipOpenEat = true;
            Logger::info(str::format("VR: Pip-Boy open: the right trigger at the wrist taken by the Pip-Boy, not fired (the right hand ", int(d * 100.0f + 0.5f),
              " cm from the wrist's screen, within ", int(vrPipBoyOpenReach() * 100.0f + 0.5f), " cm)"));
          }
        }
      }

      m_pipOpenRawWas = raw;

      if (m_pipOpenEat)
        input.actions.setPressed(VrAction::Attack, false);
    }

    // 23/11 (user: "a weapon in the right hand brought near the Pip-Boy to open it or to move the Lil-Pip's lid: the gun FIRES"): the pull
    // above is taken only at its press and with the Pip-Boy shut. While the right hand is within the open reach of the wrist's screen, grabs
    // the lid, or the Pip-Boy is up, and for 0.3 s after (the shot that opened it never goes off; the close pull too), the right trigger fires nothing
    // (d3d9.vrPipBoyNoFire). Not with the weapon in both hands, a held Pip-Boy, BT's console nor the screen in front
    if (vrPipBoyNoFire() && input.hasActions) {
      int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
      bool atWrist = vrLilPipLidGrabbed() || state == VrGameStateKind::PipBoy;

      if (!atWrist && state == VrGameStateKind::InGame && !input.actions.isPressed(VrAction::TwoHandGrip)
       && !(m_hhActive && m_weaponHand->pipBoyHandheld()) && !m_titanPipOnConsole && !m_pipFrontShown) {
        const VrControllerState& nl = input.controllers[uint32_t(VrHand::Left)];
        const VrControllerState& nr = input.controllers[uint32_t(VrHand::Right)];
        const VrVector3* no = m_weaponHand->pipBoyScreen();

        atWrist = nl.isActive && nr.isActive && no && vrLength(nr.gripPose.position - vrComputeControllerPoint(nl, *no)) <= vrPipBoyOpenReach();
      }

      if (atWrist)
        m_pipNoFireUntil = nowMs + 300;

      if (nowMs < m_pipNoFireUntil && state == VrGameStateKind::InGame && input.actions.isPressed(VrAction::Attack)) {
        input.actions.setPressed(VrAction::Attack, false);

        if (!m_pipNoFireLogged) {
          m_pipNoFireLogged = true;
          Logger::info(str::format("VR: Pip-Boy: the right trigger taken from the game, no shot (", vrLilPipLidGrabbed() ? "the hand holds the lid" : atWrist ? "the hand is at the wrist" : "just after, within 0.3 s",
            "; d3d9.vrPipBoyNoFire)"));
        }
      } else if (!m_pipOpenRawAttack) {
        m_pipNoFireLogged = false;
      }
    }

    // 07/12 (armasolta0712, vr_gun_loose.cpp): the gun loose in the world (flying, on the ground, going back) fires and reloads nothing
    if (vrLooseGunActive() && input.hasActions && state == VrGameStateKind::InGame) {
      static uint32_t looseNoFireLogs = 0;

      if ((input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::Reload)) && looseNoFireLogs < 20) {
        looseNoFireLogs++;
        Logger::info("VR: LooseGun: the trigger / reload taken from the game while the gun is loose (no shot)");
      }

      input.actions.setPressed(VrAction::Attack, false);
      input.actions.setPressed(VrAction::Reload, false);
    }

    float dt = frameSeconds(timing);
    vrSlotMotionFrameStart();   // 07/12 (heli0712): our step's moment, just after waitFrame (vr_slot_motion.cpp)
    // 12/11 (user: walking with the Pip-Boy open): the right hand near its screen gives it the controls, away they walk
    updatePipBoyHandInput(input, state == VrGameStateKind::PipBoy && !m_menuOverPipBoy, dt);
    vrHitchMark("up to the Pip-Boy hand input");
    // 12/11 (crash 18:04, the inventory list stale with the world running): a change of the player's inventory with the
    // Pip-Boy's inventory up rebuilds its list
    g_sections.pipOpen = state == VrGameStateKind::PipBoy;
    vrLivePipBoyInventoryWatch(state == VrGameStateKind::PipBoy && m_pipBoyControl.state() == VrPipBoyState::Open, m_menuOverPipBoy, dt);
    updateNotice(input, dt);
    // 12/11: a held Pip-Boy (the Pip-Boy 2500...) taken from the hip by the left grip, its grip kept from the game
    updatePipBoyHandheld(input, state, dt);
    vrHitchMark("live Pip-Boy watch, notice, handheld Pip-Boy");

    const VrControllerState& trigger = input.controllers[uint32_t(VrHand::Right)];

    if (vrScopeNoteTrigger(state == VrGameStateKind::InGame && input.actions.isPressed(VrAction::Attack),
          trigger.isActive && trigger.hasFingers ? trigger.fingerCurl[1] : -1.0f) && m_weaponHand)
      m_weaponHand->notePressTarget();
    vrScopeAdjustZoom(state == VrGameStateKind::InGame && std::abs(input.actions.turn.y) > std::abs(input.actions.turn.x)
      ? input.actions.turn.y : 0.0f, dt);
    if (state == VrGameStateKind::InGame)
      vrAudioDeviceWatch();
      vrHitchMark("audio device watch");

    updateStimGrips(input, state);
    // 14/11: Filthy Casual TTR's creature rides (vr_creature_ride.cpp): its grips / B / sticks taken before anything else reads them
    updateCreatureRide(input, state);
    updateClimbGrips(input, state);
    vrHitchMark("stims, creature ride, climb grips");
    // 18/11 (user: Fallout 4's power armor in New Vegas, stage 2; vr_power_armor.cpp): the game's power armour left standing in the world;
    // both hands at its chest and both grips held get in. While both hands are at it and a grip is down the grips are its, not the game's
    {
      VrPowerArmorInput pa;
      pa.live = state == VrGameStateKind::InGame && input.hasActions && input.isHeadTracked && m_hasReference
        && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) == 0 && !vrTitanModeActive() && !vrAircraftPiloting()
        && !vrCreatureRiding() && !(m_quickMenu && m_quickMenu->isOpen());
      pa.dt = dt;

      for (uint32_t h = 0; h < 2; h++) {
        const VrControllerState& c = input.controllers[h];
        pa.tracked[h] = pa.live && c.isActive && !vrPvpHandLost(h);

        if (pa.tracked[h]) {
          VrGameCameraPose hp = handInGame(c);
          pa.hand[h] = hp.position;
          pa.aim[h]  = hp.forward;
        }

        // 18/11 stage 2b: the grips and triggers as pulled, before the dual wield's or anything else takes them (m_dwRaw*)
        pa.grip[h]    = m_dwRawGrip[h];
        pa.trigger[h] = m_dwRawTrigger[h];
      }

      pa.a = m_holsterKey[1];
      pa.headKnown = pa.live && input.isHeadTracked;

      if (pa.headKnown) {
        pa.head = trackingPointInGame(input.headPose.position);
        VrVector3 ahead = trackingPointInGame(input.headPose.position + vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f }));
        pa.headFwd = { ahead.x - pa.head.x, ahead.y - pa.head.y, ahead.z - pa.head.z };
      }

      // 18/11 stage 2c: what A would activate, and whether the right hand is empty (no weapon shown, no holster item, no object, no NPC)
      if (pa.live) {
        pa.activateRef = m_activateTarget.reference();
        int32_t type = -1;
        const uint8_t* equipped = VrWeaponDrawn::equippedWeapon(type);
        bool weaponOut = VrWeaponDrawn::weaponOut() && equipped && type >= 1;

        if (weaponOut && vrModwvrHolsterEnabled() && !m_modwvrHolster.visible())
          weaponOut = false;

        pa.rightBusy = weaponOut || (vrHolsters8Enabled() && m_holsters8.itemSlot(1) >= 0)
          || (m_physicsGrab && m_physicsGrab->holds(VrHand::Right)) || vrNpcTouchHolds(1);
      }

      VrPowerArmorOutput paOut = vrPowerArmorInput(pa);

      // 18/11 (d3d9.vrPowerArmorThirdScope): the left trigger held with a gun out in the third person is the scope's: not the game's
      {
        float sd = 0.0f, sh = 0.0f;

        if (vrPowerArmorThirdScopeOn(sd, sh) && m_dwRawTrigger[0] && vrPowerArmorThirdAimWeapon())
          paOut.trigger[0] = true;
      }

      // 18/11 (test of 1b85, d3d9.vrPowerArmorThirdLie): the real player lying (the head under ThirdLieBelow over the floor 0.4 s; up over it + 0.3 m)
      {
        static bool lying = false;
        static float lowFor = 0.0f;
        float below = 0.6f;

        if (vrPowerArmorThirdLieOn(below) && input.isHeadTracked) {
          float headUp = input.headPose.position.y - vrBodyFloorShift();
          // 18/11 (test of 1b32: "lying does not work"; the log: never 'lying down', but 'VR: Lying: crawl speed' twice = the first person's
          // lying (the right stick pushed down twice, m_stickLie, or the body's) was on and only the head's height was asked): the same
          // lying as the first person, or the real head low
          // 18/11 (test of 3ac6: crouched after lying, the character sideways and low; the log: "the right stick flicked up: the player gets
          // up" with the lying pose left on, "body 1"): the body's own lying is not updated while the third person hides it (vr_body stops
          // with its last state): there only the stick's
          bool fpLie = m_stickLie || (vrBodyLying() && !vrPowerArmorThirdActive());
          static float logWait = 0.0f;
          logWait -= dt;

          if (logWait <= 0.0f) {
            logWait = 5.0f;
            static uint32_t headLogs = 0;

            if (headLogs < 40 && ++headLogs)
              Logger::info(str::format("VR: PowerArmor: third person lie check: the head ", headUp, " m over the floor (lies under ", below, "), the first person's lying ",
                fpLie ? "ON" : "off", " (stick ", m_stickLie ? 1 : 0, ", body ", vrBodyLying() ? 1 : 0, ")"));
          }

          if (!lying) {
            lowFor = headUp < below ? lowFor + dt : 0.0f;

            if (lowFor > 0.4f || fpLie) {
              lying = true;
              Logger::info(str::format("VR: PowerArmor: third person: lying down (", fpLie ? "the first person's lying: the right stick or the body" : "the head low",
                ", the head ", headUp, " m over the floor)"));
            }
          } else if (!fpLie && headUp > below + 0.3f) {
            lying = false;
            lowFor = 0.0f;
            Logger::info(str::format("VR: PowerArmor: third person: up again (the head ", headUp, " m over the floor)"));
          }
        } else {
          lying = false;
          lowFor = 0.0f;
        }

        vrPowerArmorThirdLying(lying);
      }

      // 18/11 (test of daa2, d3d9.vrPowerArmorThirdStickMove): in the power armour's third person the left stick walks and turns the character
      // toward where it points from the head (a console's third person); with a weapon out it faces the aim and the stick strafes. The right
      // stick does not turn the body: pushed aside it snaps the camera 30 degrees
      {
        static bool snapHeld = false, said = false;

        VrVector3 autoTarget = { };
        float autoYaw = 0.0f;
        int autoPhase = vrPowerArmorThirdAuto(autoTarget, autoYaw);
        uintptr_t autoSelf = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

        if (autoPhase && input.hasActions && pa.live && autoSelf && vrPowerArmorThirdActive()) {
          // 18/11 stage 2d: the third person's walk in / out: the sticks are the walk's
          VrVector3 at = *reinterpret_cast<const VrVector3*>(autoSelf + VrGame::RefLocation);
          input.actions.turn.x = 0.0f;

          if (autoPhase == 1) {
            vrPowerArmorThirdMoveYaw(true, std::atan2(autoTarget.x - at.x, autoTarget.y - at.y));
            input.actions.move = VrVector2 { 0.0f, 0.6f };
          } else if (autoPhase == 2) {
            vrPowerArmorThirdMoveYaw(true, autoYaw);
            input.actions.move = VrVector2 { };
          } else if (autoPhase == 3) {
            vrPowerArmorThirdMoveYaw(true, autoYaw);
            input.actions.move = VrVector2 { 0.0f, 0.35f };
          } else {
            vrPowerArmorThirdMoveYaw(false, 0.0f);
            input.actions.move = VrVector2 { 0.0f, -0.6f };
          }
        } else if (vrPowerArmorThirdStickMove() && input.hasActions && pa.live) {
          float tx = input.actions.turn.x;
          input.actions.turn.x = 0.0f;

          if (std::abs(tx) > 0.7f && !snapHeld) {
            snapHeld = true;
            g_paCamSnap += tx > 0.0f ? 0.5236f : -0.5236f;
            Logger::info(str::format("VR: PowerArmor: third person: the right stick snapped the camera ", tx > 0.0f ? 30 : -30, " deg"));
          } else if (std::abs(tx) < 0.3f) {
            snapHeld = false;
          }

          VrVector2 mv = input.actions.move;
          float mag = std::min(1.0f, std::sqrt(mv.x * mv.x + mv.y * mv.y));
          uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
          float flat = std::sqrt(pa.headFwd.x * pa.headFwd.x + pa.headFwd.y * pa.headFwd.y);

          if (mag > 0.15f && self && pa.headKnown && flat > 1e-4f) {
            float headYaw = std::atan2(pa.headFwd.x, pa.headFwd.y);
            float want = headYaw + std::atan2(mv.x, mv.y);
            float heading = *reinterpret_cast<const float*>(self + 0x2C);

            if (vrPowerArmorThirdAimWeapon()) {
              // 18/11 (PvP test of 8faa: "it walks sideways"): facing the aim, the stick in the aim's own frame: forward goes toward the
              // aim, aside strafes (it was the head's way turned into the body's, the body then turned off the aim by the gun facing)
              input.actions.move = VrVector2 { mv.x, mv.y };
              vrPowerArmorThirdMoveYaw(false, 0.0f);
              (void) heading;
              static uint32_t aimMoveLogs = 0;

              if (aimMoveLogs < 3 && ++aimMoveLogs)
                Logger::info(str::format("VR: PowerArmor: third person: a gun out, the left stick walks in the aim's frame (forward = toward the aim; the head ",
                  std::remainder(want - heading, 6.2831853f) * 57.29578f - std::atan2(mv.x, mv.y) * 57.29578f, " deg off the body now)"));
            } else {
              // Turned to it (the main loop), walking forward; a turn over 100 degrees first turns a little before it walks
              float rel = std::remainder(want - heading, 6.2831853f);
              float go = std::abs(rel) > 1.75f ? 0.2f : 1.0f;
              input.actions.move = VrVector2 { 0.0f, mag * go };
              vrPowerArmorThirdMoveYaw(true, want);
            }

            if (!said) {
              said = true;
              Logger::info("VR: PowerArmor: third person: the left stick walks and turns the character (from the head's direction); the right stick's turn taken (camera snap)");
            }
          } else {
            vrPowerArmorThirdMoveYaw(false, 0.0f);
          }
        } else {
          vrPowerArmorThirdMoveYaw(false, 0.0f);
          snapHeld = false;
        }
      }

      if (input.hasActions) {
        if (paOut.grip[0])
          input.actions.setPressed(VrAction::TwoHandGrip, false);

        if (paOut.grip[1])
          input.actions.setPressed(VrAction::Grab, false);

        if (paOut.trigger[0])
          input.actions.setPressed(VrAction::Magazine, false);

        if (paOut.trigger[1])
          input.actions.setPressed(VrAction::Attack, false);

        if (paOut.a)
          input.actions.setPressed(VrAction::Activate, false);
      }

      std::string paText;
      float paPulse = 0.0f;

      if (vrPowerArmorTakeMessage(paText, paPulse)) {
        if (!paText.empty())
          holsterHudMessage(paText);

        if (paPulse > 0.0f) {
          m_backend.applyHaptic(VrHand::Left, paPulse, 120'000'000);
          m_backend.applyHaptic(VrHand::Right, paPulse, 120'000'000);
        }
      }
    }
    // 14/11 (user: "I want that clicking B near it opens the wheel"): B on foot near our unpiloted TitanFallout BT opens its companion
    // wheel (vr_titan_wheel.cpp); that press is kept from the game (no jump) and from the loot panel and the stick's moves below.
    // Anywhere else B is untouched (the VR menu's Y+B above has already taken B when it is used)
    if (input.hasActions) {
      bool b = input.actions.isPressed(VrAction::Jump);
      bool y = input.actions.isPressed(VrAction::PauseHold) || input.actions.isPressed(VrAction::MenuOption);
      bool onFoot = state == VrGameStateKind::InGame && !vrAircraftPiloting() && m_chuteState == 0 && !m_chuteAsking
        && !m_quickMenuCombo && !(m_quickMenu && m_quickMenu->isOpen());

      if (vrTitanWheelButton(b, y, onFoot, vrTitanModeActive(), dt))
        input.actions.setPressed(VrAction::Jump, false);
    }
    updateLootPanel(input, state);
    vrHitchMark("power armor input, up to the loot panel");
    updateRightStickMoves(input, state, dt);
    // 09/12 (andar0912, vr_modwvr_move.cpp): on foot for MODWVR's walk, view and body (none of it in a vehicle, a seat, the Titan, a
    // parachute, V.A.T.S., the bullet time's camera, third person, lying, climbing's seat or played seated); last frame's vehicle camera too
    {
      vrModwvrMoveInit();
      uintptr_t self = *reinterpret_cast<const uintptr_t*>(VrGame::Player);
      bool third = self && *reinterpret_cast<const uint8_t*>(self + VrGame::PlayerCurrentThirdPerson);
      bool vats  = *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) != 0;
      m_mwOnFoot = (state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy) && m_hasReference && input.isHeadTracked
        && self && !third && !vats && !vrTitanModeActive() && !vrAircraftPiloting() && !m_aircraft.piloting() && !m_aircraft.vertibirdCabin()
        && m_chuteState == 0 && !m_chuteAsking && !m_riding && !m_bulletCinema && !vrDrivablesRiding() && !vrOwnCarSeated()
        && !vrBodySeated() && !vrBodyLying() && !m_stickLie && !vrPowerArmorThirdActive() && !vrClimbSitting() && !m_controls.seatedPlay()
        && !m_mwVehicleLast;
      vrModwvrMoveSetOnFoot(m_mwOnFoot);
      vrModwvrMoveStatsTick(dt);
    }

    updatePlayerSprint(input, state, dt);
    vrHitchMark("right stick, sprint");
    vrNoteActorClasses();
    vrHitchMark("actor classes noted");
    updateControls(input, state, true, dt);
    vrHitchMark("updateControls");

    if (m_controls.switchesPipBoyLight() && !m_loggedPipBoyLight) {
      Logger::info("VR: The right grip at the Pip-Boy holds the Pip-Boy control to switch the light");
      m_loggedPipBoyLight = true;
    }

    auto views = m_backend.locateViews(timing.predictedDisplayTime);

    m_cullingFov    = vrComputeCullingFov(views[0].fov, views[1].fov, CullingMargin);
    m_cullingFovWide = vrComputeCullingFov(views[0].fov, views[1].fov, CullingMargin + g_cullFromEyesMargin);
    m_hasCullingFov = true;

    m_gameCamera     = m_renderCamera.save();
    logGameFrustum();
    m_gameCameraPose = m_renderCamera.readPose();
    vrHitchMark("locateViews, culling fov, game camera");
    m_slotBallsThisFrame = false;

    // 19/11 (item B): the hands in the game's world, as the eyes are placed, for FSR 3.1's motion vectors
    if (vrFsr2Wanted()) {
      VrGameCameraPose hands[2] = { };
      bool valid[2] = { };

      for (uint32_t h = 0; h < 2; h++) {
        valid[h] = m_hasReference && input.controllers[h].isActive;

        if (valid[h])
          hands[h] = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, input.controllers[h].gripPose),
            VrGameUnitsPerMetre);
      }

      vrFsr2SetHands(hands, valid);
    }

    // 13/11 (user: a new game, out of Doc Mitchell's house "the body all bugged" until a dialogue): the game's camera left
    // pulled toward a stale Camera3rd put back on Camera1st (vr_body.cpp, d3d9.vrCameraStaleFix)
    vrStaleCameraTitan(g_titanMenuRestore && vrTitanModeActive());
    vrHitchMark("up to the stale camera fix");
    vrStaleCameraFix(state == VrGameStateKind::InGame, state == VrGameStateKind::PipBoy,
      (vrTitanModeActive() && !g_titanMenuRestore) || vrAircraftPiloting() || m_chuteState != 0 || m_riding || m_bulletCinema
      || vrDrivablesRiding(), dt, m_gameCameraPose.position);   // 02/12: New Vegas Drivables' camera is the mod's in its rides (never put back)

    // 19/11 (user: firing, the body rocks forward and back; the trace logs-1911/d3d9-8da27: the skeleton steady, but the game's first-person camera
    // kicked back 5 cm each shot and our eyes, placed on it, 3 to 17 cm, the body following them): d3d9.vrFireCameraHold: with a weapon out, the game
    // camera's place from the player (along his heading: forward, right, up) is kept from the last moment with no shot (0.6 s) and held while he fires,
    // eased back over 0.3 s after: neither the view nor the body takes the shot's camera kick (the recoil is the gun's in the hand only)
    if (g_fireCameraHold) {
      static bool      hasRest = false;
      static VrVector3 rest = { };
      static float     holding = 0.0f, burstKick = 0.0f;
      static uint32_t  logs = 0;
      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      bool usable = self && state == VrGameStateKind::InGame && VrWeaponDrawn::weaponOut() && !vrTitanModeActive() && !vrAircraftPiloting()
        && m_chuteState == 0 && !m_riding && !m_bulletCinema;

      if (usable) {
        VrVector3 actorAt = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
        float h = *reinterpret_cast<const float*>(self + VrGame::RefHeading);
        VrVector3 fwd = { std::sin(h), std::cos(h), 0.0f }, rgt = { std::cos(h), -std::sin(h), 0.0f };
        VrVector3 d = m_gameCameraPose.position - actorAt;
        VrVector3 local = { vrDot(d, fwd), vrDot(d, rgt), d.z };
        bool firing = vrPlayerFiredWithin(0.6f);

        if (!firing && holding <= 0.0f) {
          rest = local;
          hasRest = true;

          if (burstKick > 0.0f && logs < 40) {
            logs++;
            Logger::info(str::format("VR: Fire camera: a burst's camera kick of up to ", burstKick / VrGameUnitsPerMetre * 100.0f,
              " cm kept out of the view and the body (d3d9.vrFireCameraHold)"));
          }

          burstKick = 0.0f;
        } else if (hasRest) {
          holding = firing ? 1.0f : std::max(holding - dt / 0.3f, 0.0f);
          burstKick = std::max(burstKick, vrLength(local - rest));
          VrVector3 kept = local + (rest - local) * holding;
          m_gameCameraPose.position = actorAt + fwd * kept.x + rgt * kept.y + VrVector3 { 0.0f, 0.0f, kept.z };

          if (!firing && holding <= 0.0f)
            rest = local;
        }
      } else {
        hasRest = false;
        holding = 0.0f;
      }
    }

    // 13/11 (d3d9.vrTitanMenuRestore): see g_titanMenuRestore
    {
      static VrGameStateKind lastState = VrGameStateKind::Unknown;
      static float watch = 0.0f, watchWait = 0.0f;
      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      auto flagsText = [self] () {
        return self ? str::format(int(*reinterpret_cast<const uint8_t*>(self + VrGame::PlayerCurrentThirdPerson)), int(*reinterpret_cast<const uint8_t*>(self + VrGame::PlayerThirdPerson)),
          int(*reinterpret_cast<const uint8_t*>(self + VrGame::PlayerWantsThirdPerson)), int(*reinterpret_cast<const uint8_t*>(self + VrGame::PlayerTempThirdPerson))) : std::string("?");
      };

      if (g_titanMenuRestore && vrTitanModeActive() && state == VrGameStateKind::InGame && lastState == VrGameStateKind::Menu && self) {
        bool gameThird = *reinterpret_cast<const uint8_t*>(self + VrGame::PlayerThirdPerson) || *reinterpret_cast<const uint8_t*>(self + VrGame::PlayerWantsThirdPerson);

        if (gameThird && !m_chuteViewThird)
          reinterpret_cast<void (__thiscall*)(uintptr_t, uint8_t)>(VrGame::SetFirstPerson)(self, 1);

        m_titanThirdHas = false;
        watch = 4.0f;
        watchWait = 0.0f;
        Logger::info(str::format("VR: Titan: a menu (a dialogue) closed while piloting: the game's third-person flags (current/view/wanted/temporary) ", flagsText(),
          gameThird ? ": the game's camera put back in the first person" : ", the game's camera in the first person", "; the third-person view's follow started anew (", m_titanThird ? "on" : "off",
          "), the stale camera fix on while piloting (d3d9.vrTitanMenuRestore)"));
      }

      if (watch > 0.0f && self) {
        watch -= dt;
        watchWait -= dt;

        if (watchWait <= 0.0f) {
          watchWait = 0.25f;
          uintptr_t c1 = VrGameMemory::readable(0x011E07D0, 4) ? *reinterpret_cast<const uintptr_t*>(0x011E07D0) : 0;
          uintptr_t c3 = VrGameMemory::readable(0x011E07D4, 4) ? *reinterpret_cast<const uintptr_t*>(0x011E07D4) : 0;
          const float u = VrGameUnitsPerMetre;
          VrVector3 p1 = c1 ? *reinterpret_cast<const VrVector3*>(c1 + VrGame::ObjectWorldTranslation) : VrVector3 { };
          VrVector3 p3 = c3 ? *reinterpret_cast<const VrVector3*>(c3 + VrGame::ObjectWorldTranslation) : VrVector3 { };
          VrVector3 feet = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
          Logger::info(str::format("VR: Titan menu watch: the game's camera ", vrLength(m_gameCameraPose.position - p1) / u * 100.0f, " cm from Camera1st, Camera3rd ",
            vrLength(p3 - p1) / u * 100.0f, " cm from it; the camera ", (m_gameCameraPose.position.z - feet.z) / u * 100.0f, " cm over the player's feet; third-person flags ", flagsText(),
            ", state ", uint32_t(state), ", our third-person view ", m_titanThirdOn ? "on" : "off"));
        }
      }

      lastState = state;
    }

    // 14/11 (d3d9.vrTitanMenuHold): a menu (a dialogue) open while piloting holds BT still (vr_weapon_hand titanMenuHold)
    if (m_weaponHand)
      m_weaponHand->titanMenuHold(state == VrGameStateKind::Menu);

    // The game placed its first-person model for its own camera
    VrGameCameraPose modelCamera = m_gameCameraPose;

    // 09/12 (andar0912, d3d9.vrTurnPivotHead; MODWVR 0x108a6100): on foot, the stick's turns since the last frame turn the room's
    // anchor about the head (its offset from the reference turned back by the turn), so the head stays where it was in the world and
    // the view turns about it, not about the room's centre; the turn's angles and speed are the user's as before
    {
      float turn = vrHeadLookTakePivotTurn();

      if (turn != 0.0f && std::isfinite(turn) && std::abs(turn) < 3.2f && vrModwvrTurnPivotHead() && m_mwOnFoot && m_hasReference
       && input.isHeadTracked) {
        VrVector3 head = input.headPose.position;
        VrVector3 v = vrRotate(vrConjugate(m_reference.orientation), head - m_reference.position);
        float a = v.x, b = -v.z, c = std::cos(turn), s = std::sin(turn);
        float a2 = a * c - b * s, b2 = a * s + b * c;
        m_reference.position = head - vrRotate(m_reference.orientation, VrVector3 { a2, v.y, -b2 });
        vrModwvrCountPivot(turn);
      }
    }

    // The game turned its camera with the head already
    bool cameraAdjusted = m_controls.updateCamera(m_gameCameraPose, dt);
    vrHitchMark("the controls' camera");

    // 13/11: the game's own camera as the visibility pass sees it, against the eyes' base before they are drawn (vrCullFromEyes)
    const VrGameCameraPose cullLiveCamera = m_gameCameraPose;

    // 12/11 (user: the Pip-Boy "still has some animation", "something pulls the body"; the log, the same in every opening:
    // ~230 ms after it opens the game's first-person camera steps 8.2 cm (5 back, 6 forward, 2 up) from the root in ONE frame
    // and comes back over ~0.35 s, the root and the spine of the game's own skeleton steady. The body is placed under the eyes
    // (neckTop - head, vr_body.cpp), so the eyes' step is the body's pull: its shift moved by the same 8.1 cm and back). The
    // camera's place from the root (after the head-look is taken off it) is kept as it was just before the open, with the
    // Pip-Boy open and for 0.4 s after it closes, then given back over 0.2 s. Standing or crouching only (the head look
    // follows the head, not lying, seated, in a vehicle). A change past 15 cm from it (a crouch, a fall, a door) lets it go.
    // It is the only correction: the body is not touched, it follows the eyes as always
    {
      using Hold = PipHold;
      // 12/11 (user: "when it closes, when I stop looking at it, it still does some animation"): after the close it is no
      // longer a fixed 0.4 s + 0.2 s blend: the hold stays until the game's camera has SETTLED back (within 0.5 cm of where
      // it was, steady 3 frames, not before 0.4 s), then it is let go with no blend (the values match); the cap is 2.0 s,
      // then a 0.3 s blend
      constexpr float AfterTime = 0.4f, FadeTime = 0.2f, LetGo = 0.15f, SettleCm = 0.5f, SettleStep = 0.3f, AfterCap = 2.0f, CapFade = 1.0f;
      // 12/11 (user: "still some animation"; the log: 8 of 32 closes never settled, 0.7-2.6 cm slid back over 0.3 s): given back over 1 s
      constexpr uint32_t SettleFrames = 3;
      Hold& hold = g_pipHoldPhase;
      VrVector3& heldRel = g_pipHeldRel;
      float& weight = g_pipHoldWeight;
      float& timer = g_pipHoldTimer;
      static VrVector3 lastRel = { }, prevRel = { };
      static bool lastValid = false;
      static float peak = 0.0f, closePeak = 0.0f, fade = FadeTime, settleStart = 0.0f;
      static uint32_t holds = 0, settleRun = 0;

      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      const float u = VrGameUnitsPerMetre;
      bool ok = self && VrGameMemory::readable(self + VrGame::RefHeading, 16) && cameraAdjusted && dt > 1e-3f && dt < 0.12f
        && (state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy)
        && !vrBodyLying() && !vrBodySeated() && !vrAircraftPiloting() && !vrTitanModeActive();
      bool pipOpen = state == VrGameStateKind::PipBoy || m_pipBoyControl.state() == VrPipBoyState::Open;
      g_pipHoldCm = 0.0f;

      if (ok) {
        const VrVector3 root = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
        // 12/11 (user: "it still PULLS toward me"; the log, 4th close: held at 5.3 -0.9, the camera at -4.8 1.5 cm from the root:
        // the same ~5 cm ahead of the root, turned ~170 degrees): the camera's place from the root turns with the player's
        // heading (the head drives it), and it was held in the world's axes, so turning the head with the Pip-Boy open slid
        // the eyes (and the body under them) sideways by up to twice that (10.5 cm, given back 2 s after the close). Kept in
        // the heading's axes (x right, y ahead, z up), only the game's own step held
        const float heading = *reinterpret_cast<const float*>(self + VrGame::RefHeading);
        const float hs = std::isfinite(heading) ? std::sin(heading) : 0.0f;
        const float hc = std::isfinite(heading) ? std::cos(heading) : 1.0f;
        auto toWorld = [hs, hc] (const VrVector3& v) {
          return VrVector3 { v.x * hc + v.y * hs, -v.x * hs + v.y * hc, v.z };
        };
        const VrVector3 relWorld = m_gameCameraPose.position - root;
        const VrVector3 rel = { relWorld.x * hc - relWorld.y * hs, relWorld.x * hs + relWorld.y * hc, relWorld.z };
        g_pipRelNow = rel;
        VrVector3 corr = heldRel - rel;
        float gap = vrLength(corr) / u;

        auto cm = [] (float m) { return int(m * 1000.0f + 0.5f) / 10.0f; };
        auto letGo = [&] (const char* why) {
          Logger::info(str::format("VR: Pip-Boy open: held camera step ", cm(peak), " cm (the body, placed under the eyes, with it) / hand 0 cm (our arm and hand bones stay on the controller, the drawn hand 0 cm off) / fingers ours, not the game's; ",
            why, " (", cm(gap), " cm from where it was)"));
          hold = Hold::Fading;
          timer = 0.0f;
          fade = FadeTime;
        };

        if (hold == Hold::Idle) {
          if (!pipOpen) {
            lastRel   = rel;
            lastValid = true;
          } else if (lastValid) {
            hold     = Hold::Holding;
            heldRel  = lastRel;
            weight   = 1.0f;
            peak     = 0.0f;
            holds++;
            lastValid = false;
            corr = heldRel - rel;
            gap  = vrLength(corr) / u;
          }
        } else if ((hold == Hold::After || hold == Hold::Fading) && pipOpen) {
          hold = Hold::Holding;
        }

        if (hold == Hold::Holding || hold == Hold::After || hold == Hold::Fading) {
          if (hold == Hold::Holding) {
            weight = std::min(weight + dt / FadeTime, 1.0f);
            peak   = std::max(peak, gap);

            if (gap > LetGo) {
              letGo("let go: it moved past 15 cm");
            } else if (!pipOpen) {
              hold  = Hold::After;
              timer = 0.0f;
              closePeak = gap;
              settleRun = 0;
              prevRel = rel;
              Logger::info(str::format("VR: Pip-Boy open: held camera step ", cm(peak), " cm (the body, placed under the eyes, with it) / hand 0 cm (our arm and hand bones stay on the controller, the drawn hand 0 cm off) / fingers ours, not the game's; kept until the game's camera settles after it closes (at least ",
                AfterTime, " s, at most ", AfterCap, " s)"));
            }
          } else if (hold == Hold::After) {
            timer += dt;
            peak = std::max(peak, gap);
            closePeak = std::max(closePeak, gap);
            float step = vrLength(rel - prevRel) / u;
            prevRel = rel;

            if (gap > LetGo) {
              letGo("let go after closing: it moved past 15 cm");
            } else {
              if (gap * 100.0f <= SettleCm && step * 100.0f <= SettleStep) {
                if (settleRun++ == 0)
                  settleStart = timer;
              } else {
                settleRun = 0;
              }

              if (settleRun >= SettleFrames && timer >= AfterTime) {
                Logger::info(str::format("VR: Pip-Boy close: game camera settled after ", int(settleStart * 1000.0f), " ms (step ", cm(closePeak), " cm), released at ",
                  int(timer * 1000.0f), " ms, slide ", cm(gap), " cm"));
                hold   = Hold::Idle;
                weight = 0.0f;
                corr   = { };
              } else if (timer >= AfterCap) {
                Logger::info(str::format("VR: Pip-Boy close: game camera did NOT settle (step ", cm(closePeak), " cm, ", cm(gap), " cm still off), released at ",
                  int(timer * 1000.0f), " ms, slide ", cm(gap), " cm over ", int(CapFade * 1000.0f), " ms"));
                hold  = Hold::Fading;
                timer = 0.0f;
                fade  = CapFade;
              }
            }
          }

          if (hold == Hold::Fading) {
            weight -= dt / fade;

            if (weight <= 0.0f) {
              weight = 0.0f;
              hold   = Hold::Idle;
            }
          }

          if (hold != Hold::Idle) {
            m_gameCameraPose.position = m_gameCameraPose.position + toWorld(corr) * weight;
            g_pipHoldCm = gap * weight * 100.0f;
          }
        }
      } else if (hold != Hold::Idle) {
        // Lying, a vehicle, the head look off: not held, given back over 0.2 s from the next frame it can
        hold = Hold::Idle;
        weight = 0.0f;
        lastValid = false;
      }
    }

    // 02/11 (user: V.A.T.S.'s cameras in the bullet time, optional): the last marked shot's camera, a moment
    {
      VrGameCameraPose cinema;
      bool wasCinema = m_bulletCinema;
      bool firing = input.hasActions && input.actions.isPressed(VrAction::Attack);
      m_bulletCinema = state == VrGameStateKind::InGame && vrBulletTimeCamera(m_gameCameraPose, cinema, firing);

      // The player's own camera kept: the hands and the shots stay where he is (handInGame)
      m_ownCameraPose = m_gameCameraPose;

      if (m_bulletCinema)
        m_gameCameraPose = cinema;

      if (m_bulletCinema != wasCinema)
        Logger::info(m_bulletCinema ? "VR: Bullet time: the eyes on the last shot's camera" : "VR: Bullet time: the eyes back");
    }

    // 11/11 (user: "the BT's marker never shows up for us"): TitanFallout's perk and marker given once per game loaded
    if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
      vrTitanGrantReset();
      // 11/11: a Vertibird called by the flare, coming down at a load, stopped
      vrVertibirdCallReset();
      // 12/11: the Pip-Boys given and watched again after the load
      vrPipBoyKitReset();
      // 30/11 stage 28 (item 4): the Warthog's seat, nodes and view state cleared (not on a menu: that keeps the seat)
      vrWarthogLoading();
      // 30/11: our own cars' seat and 3D forgotten (found again after the load)
      vrOwnCarLoading();
      // 03/12 b: New Vegas Drivables' ride state forgotten (vr_drivables.cpp)
      vrDrivablesLoading();
    }
    else {
      vrTitanGrantTick(state == VrGameStateKind::InGame, dt);
      // 12/11 (user: the 3 Pip-Boys without Pip-Boy Selection Menu, ShowOff and the backpack scripts): made playable and
      // given at each load; the one worn and the left hand's glove looked after (also with the Pip-Boy open: Apparel)
      vrPipBoyKitTick(state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy, dt);
    }

    // 11/11 (user: "a function for BT like follower NPCs: dismiss him or tell him to stay put"): the VR menu's BT orders
    vrTitanOrdersTick(state == VrGameStateKind::InGame, state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu, dt);
    vrHitchMark("Titan grant, Pip-Boy kit, Titan orders");

    // 13/11 (user: "give our BT the companion command wheel, like the new BT-7274 has"): vr_titan_wheel.cpp; the VR menu closed
    // when its row asks for the wheel
    {
      bool held = (input.hasActions && (input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::Activate)
        || input.actions.isPressed(VrAction::MenuSelect) || input.actions.isPressed(VrAction::MenuRightTrigger)))
        || (m_quickMenu && m_quickMenu->isOpen());

      if (vrTitanWheelTick(state, dt, held) && m_quickMenu && m_quickMenu->isOpen())
        m_quickMenu->close();
    }

    // 09/11 (user: "all in sync"): what our VR adds to the players of New Vegas Co-op
    if (state != VrGameStateKind::Loading && state != VrGameStateKind::MainMenu && state != VrGameStateKind::Unknown)
    {
      vrNetSetRay([this] (const VrVector3& from, const VrVector3& to, float& share) { return m_weaponHand && m_weaponHand->titanRay(from, to, share); });
      vrNetUpdate(m_aircraft, vrAircraftPiloting() || vrTitanModeActive() || m_chuteState != 0, dt);
      vrHitchMark("Titan wheel, net update");
    }

    // 25/10 (user: pilot the P-51 in first person): in an aircraft's cockpit view, the eyes in it, turned with it
    m_hasAircraftAim = false;

    // 09/11 (user, a print: "opening a locker it came in front of me"; the log: it was the view): with a menu open the eyes stayed on the game's own camera, without
    // what turns them in the Vertibird: they stay in it, and on foot in it all goes on as the world does behind the menu
    bool vertibirdMenu = (state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy) && m_aircraft.kind() == VrAircraft::Kind::Vertibird;
    static bool g_vbMenuWas = false;

    if (vertibirdMenu) {
      if (m_aircraft.vertibirdInterior())
        m_aircraft.update(m_gameCameraPose, dt);
        vrHitchMark("aircraft update (first)");

      VrGameCameraPose cockpit;
      bool kept = m_aircraft.cockpitPose(cockpit);

      // 21/11 DIAGNOSTIC (user, print: "opening the Pip-Boy in the helicopter I went out of it, back when it closes"): once per opening,
      // whether the cockpit's pose was there, how far it is from the game's camera, and the third-person view's state
      static uint32_t menuSaid = 0;

      if (!g_vbMenuWas && menuSaid < 20 && ++menuSaid) {
        Logger::info(str::format("VR: Aircraft DIAG: a menu / the Pip-Boy open in the Vertibird (model ", vrOptionsVertibirdModel(), "): the cockpit's pose ",
          kept ? "KEPT" : "MISSING", ", ", kept ? vrLength(cockpit.position - m_gameCameraPose.position) / VrGameUnitsPerMetre : -1.0f,
          " m from the game's camera; the helicopter's third-person view asked ", m_heliChase ? 1 : 0, ", on ", m_heliChaseOn ? 1 : 0,
          "; piloting ", m_aircraft.piloting() ? 1 : 0, ", interior ", m_aircraft.vertibirdInterior() ? 1 : 0));
      }

      if (kept)
        m_gameCameraPose = cockpit;
    }

    g_vbMenuWas = vertibirdMenu;   // 21/11: the diagnostic said at each opening

    // 20/11 (user: "the Pip-Boy works now, but I go out of the aircraft"; the log: 3.4 m between the cockpit's eyes and the game's
    // camera): the P-51 / Bronco's cockpit too, its pose as last placed (the game stands still behind the menu)
    if (!vertibirdMenu && (state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy) && m_aircraft.cockpit()
     && m_aircraft.kind() != VrAircraft::Kind::Vertibird) {
      VrGameCameraPose cockpit;

      if (m_aircraft.cockpitPose(cockpit)) {
        m_gameCameraPose = cockpit;

        if (!m_planeMenuSaid) {
          m_planeMenuSaid = true;
          Logger::info("VR: Aircraft: a menu or the Pip-Boy open in the cockpit: the eyes kept in it (as in the Vertibird)");
        }
      }
    } else if (state == VrGameStateKind::InGame) {
      m_planeMenuSaid = false;
    }

    // 13/11 (user, co-op: the friend riding in our Vertibird "bugs when he opens the Pip-Boy"; his log: "Net diag, ours as
    // sent ... eyes 13 17 170 (from our feet) ... riding ... Pip-Boy open", "our body's root is 1205 cm aside ...: not sent"):
    // riding in another player's aircraft, a menu or the Pip-Boy put our eyes back on our character kept 12 m beside it; the
    // seat kept as for the pilot's own (vertibirdMenu above)
    {
      bool rideMenu = !vertibirdMenu && (state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy) && vrNetRideFixOn();
      VrGameCameraPose rideCockpit;
      bool kept = rideMenu && vrNetRideSeat(rideCockpit);

      if (kept)
        m_gameCameraPose = rideCockpit;

      if (kept != m_rideMenuSeatWas) {
        m_rideMenuSeatWas = kept;
        Logger::info(kept ? "VR: Net: riding with a menu or the Pip-Boy open: the eyes kept in his seat (d3d9.vrNetRideFix), not on our character beside his aircraft"
                          : "VR: Net: riding with a menu: closed (or no longer riding)");
      }
    }

    // 14/11 (Filthy Casual TTR's creature ride; user on 257a0492d8a0: "the camera on the creature must adjust BY ITSELF like lying down
    // does", the eyes in its neck; "mounted, the Pip-Boy goes under the ground"; the log: base pose 104-106 cm over the feet, the real
    // eyes 88): the eyes' base set so that the real eyes come onto the saddle's eye point (vr_creature_ride: the spine bones), the head's
    // offset from the base (in the seat's axes) taken out over 2 s, so leaning still moves the view; kept with a menu or the Pip-Boy open
    // (as in the Vertibird), where the seat stays
    VrGameCameraPose creatureEyes;
    bool creatureSeated = false;
    {
      static bool known = false;
      static VrVector3 kept;
      static auto at = std::chrono::steady_clock::now();
      static auto saidAt = std::chrono::steady_clock::now();
      VrGameCameraPose seat;
      bool can = (state == VrGameStateKind::InGame || state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy) && !vertibirdMenu
        && m_hasHeadPose && m_hasReference && vrCreatureRideSeat(seat);

      if (can) {
        auto now = std::chrono::steady_clock::now();
        float step = std::clamp(std::chrono::duration<float>(now - at).count(), 0.0f, 0.1f);
        at = now;
        VrGameCameraPose eye = vrComputeEyeCameraPose(seat, vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
        VrVector3 off = eye.position - seat.position;
        VrVector3 l { vrDot(off, seat.right), vrDot(off, seat.forward), vrDot(off, seat.up) };

        if (!known) {
          kept  = l;
          known = true;
          saidAt = now;
          Logger::info(str::format("VR: Ride: the eyes brought onto the saddle's eye point: the head was ", l.x / VrGameUnitsPerMetre * 100.0f, " cm right, ",
            l.y / VrGameUnitsPerMetre * 100.0f, " cm forward, ", l.z / VrGameUnitsPerMetre * 100.0f, " cm up of the base"));
        } else if (state == VrGameStateKind::InGame) {
          kept = kept + (l - kept) * std::min(step / 2.0f, 1.0f);
        }

        seat.position = seat.position - (seat.right * kept.x + seat.forward * kept.y + seat.up * kept.z);
        creatureEyes   = seat;
        creatureSeated = true;

        if (std::chrono::duration<float>(now - saidAt).count() > 10.0f) {
          saidAt = now;
          VrVector3 real = vrComputeEyeCameraPose(seat, vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre).position;
          VrGameCameraPose target;
          vrCreatureRideSeat(target);
          VrVector3 d = real - target.position;
          Logger::info(str::format("VR: Ride: the real eyes ", vrDot(d, seat.up) / VrGameUnitsPerMetre * 100.0f, " cm over / ", vrDot(d, seat.forward) / VrGameUnitsPerMetre * 100.0f,
            " cm ahead of the saddle's eye point (the head's offset taken out: ", kept.z / VrGameUnitsPerMetre * 100.0f, " cm)"));
        }
      } else {
        known = false;
      }

      if (creatureSeated && state != VrGameStateKind::InGame)
        m_gameCameraPose = creatureEyes;
    }

    // 29/11 stage 3 (d3d9.vrWarthogSeatEyes; the 806d log: seated, the eyes 2.2-2.8 m from WHDriverSeat on the mod's chase camera): seated in
    // the Halo Warthog the eyes' base on its seat (the creature ride's way: the real eyes brought onto the seat's eye point, the head's offset
    // taken out over 2 s, kept with a menu or the Pip-Boy open); d3d9.vrWarthogThirdPerson: the left stick's click puts it 6 m behind, 2.2 m
    // over, looking 10 degrees down, the heading followed smoothly (the helicopters' chase way; the body still seated, as there)
    // 29/11 stage 16: the drawn Warthog glided in the world BEFORE its seat is read for the eyes (the car, the seat and the eyes one pose)
    if (state == VrGameStateKind::InGame) {
      vrWarthogBodyGlideFrame(dt);
      // 30/11 own cars (vr_own_car.cpp): the physics, the drawn car and the seated player, before the seat is read for the eyes
      // 10/12 (tempo1012): with d3d9.vrLockFrameTimeNoFg the car moves by the world's step (its display step), not the measured one
      vrOwnCarFrame(vrGameTimerVehicleDt(dt));
      vrHitchMark("Warthog glide, own car frame");

      // 04/12 (user approved item 2 of fnv-re\carros-comparacao.md: "vibracao no controle, sem tremer a camera"; d3d9.vrOwnCarHaptics):
      // our car's impacts and its engine felt in the controllers, never in the camera
      {
        float carAmp[2] = { 0.0f, 0.0f }, carSeconds = 0.0f;

        if (vrOwnCarHaptics(carAmp, carSeconds)) {
          for (uint32_t h = 0; h < 2; h++)
            if (carAmp[h] > 0.0f)
              m_backend.applyHaptic(h ? VrHand::Right : VrHand::Left, carAmp[h], int64_t(double(carSeconds) * 1e9));
        }
      }

      // 02/12 (vr_drivables.cpp): New Vegas Drivables' rides: where the game's camera, the character and the seat are (log only)
      // 03/12 j: the game's own camera's forward (the mod's crosshair in a ride; vr_drivables' VTOL reticle)
      vrDrivablesGameCameraForward(VrVector3 { m_gameCamera.rotation[0], m_gameCamera.rotation[3], m_gameCamera.rotation[6] });
      vrDrivablesFrame(m_gameCameraPose.position, dt);
      vrHitchMark("Drivables frame");
    }

    VrGameCameraPose warthogEyes;
    bool warthogSeated = false;
    bool warthogChase  = false;
    {
      static bool known = false;
      static VrVector3 kept;
      static auto at = std::chrono::steady_clock::now();
      static auto saidAt = std::chrono::steady_clock::now();
      VrGameCameraPose seat;
      bool third = false;
      bool can = (state == VrGameStateKind::InGame || state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy) && !vertibirdMenu
        && !creatureSeated && m_hasHeadPose && m_hasReference && vrWarthogSeat(seat, third);

      if (can) {
        auto now = std::chrono::steady_clock::now();
        float step = std::clamp(std::chrono::duration<float>(now - at).count(), 0.0f, 0.1f);
        at = now;
        // 03/12 (user: comfort in vehicles; d3d9.vrRideHorizonGround / Air, vr_ride_comfort.cpp): the vehicle's full frame read before the
        // smoothing below (which makes the roll level), then in first person the horizon lock: the share of its pitch / roll left by the
        // setting (100 % = level, as the ground rides were) reaches the view, low-pass filtered
        VrVector3 rideForward, rideUp;
        bool rideAir = false;
        int32_t rideLegacy = -1;
        bool rideFrame = !third && vrRideVehicleFrame(rideForward, rideUp, rideAir, rideLegacy);
        // 30/11: d3d9.vrWarthogEyeSmooth (first person only; the third person's own springs untouched)
        vrWarthogEyeSmoothFrame(seat, third ? -1.0f : step);

        if (rideFrame)
          vrRideHorizon(seat, rideForward, rideUp, rideAir, rideLegacy, step, "vehicle seat");
        VrGameCameraPose eye = vrComputeEyeCameraPose(seat, vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
        VrVector3 off = eye.position - seat.position;
        VrVector3 l { vrDot(off, seat.right), vrDot(off, seat.forward), vrDot(off, seat.up) };

        if (!known) {
          kept  = l;
          known = true;
          saidAt = now;
          m_warthogChaseForward = seat.forward;
          Logger::info(str::format("VR: Warthog eyes: on the seat's eye point (d3d9.vrWarthogSeatEyes): the head was ", l.x / VrGameUnitsPerMetre * 100.0f, " cm right, ",
            l.y / VrGameUnitsPerMetre * 100.0f, " cm forward, ", l.z / VrGameUnitsPerMetre * 100.0f, " cm up of the base; ",
            vrLength(seat.position - m_gameCameraPose.position) / VrGameUnitsPerMetre, " m from the game's camera"));
        } else if (state == VrGameStateKind::InGame) {
          kept = kept + (l - kept) * std::min(step / 2.0f, 1.0f);
        }

        VrGameCameraPose seatEyes = seat;
        seatEyes.position = seat.position - (seat.right * kept.x + seat.forward * kept.y + seat.up * kept.z);
        m_warthogSeatPose = seatEyes;
        warthogEyes   = seatEyes;
        warthogSeated = true;

        // 30/11: d3d9.vrWarthogChaseSmooth (vr_warthog_diag.cpp vrWarthogChasePose); both measured ('VR: Warthog chase:')
        if (third && vrWarthogChaseSmooth()) {
          warthogEyes  = vrWarthogChasePose(seat, step, !m_warthogChaseOn);
          vrWarthogChaseMeasure(warthogEyes, seat, step, !m_warthogChaseOn);
          m_warthogChaseForward = seat.forward;
          m_warthogChaseAnchor  = seat.position;
          warthogChase = true;
        } else if (third) {
          VrVector3 f = m_warthogChaseForward + (seat.forward - m_warthogChaseForward) * std::min(1.0f, step * 3.0f);
          float fl = std::hypot(f.x, f.y);
          m_warthogChaseForward = fl > 1e-3f ? VrVector3 { f.x / fl, f.y / fl, 0.0f } : seat.forward;
          constexpr float Back = 6.0f, Over = 2.2f, Down = 0.17f;   // metres, radians
          VrVector3 h = m_warthogChaseForward;
          VrGameCameraPose chase = seat;
          chase.right    = { h.y, -h.x, 0.0f };
          chase.forward  = h * std::cos(Down) - VrVector3 { 0.0f, 0.0f, std::sin(Down) };
          chase.up       = h * std::sin(Down) + VrVector3 { 0.0f, 0.0f, std::cos(Down) };
          // 29/11 stage 12: the anchor glides after the seat (0.3 s), the terrain's frame-to-frame jitter not followed
          if (!m_warthogChaseOn)
            m_warthogChaseAnchor = seat.position;
          else
            m_warthogChaseAnchor = m_warthogChaseAnchor + (seat.position - m_warthogChaseAnchor) * std::min(1.0f, step / 0.3f);

          chase.position = m_warthogChaseAnchor - h * (Back * VrGameUnitsPerMetre) + VrVector3 { 0.0f, 0.0f, Over * VrGameUnitsPerMetre };
          warthogEyes  = chase;
          vrWarthogChaseMeasure(warthogEyes, seat, step, !m_warthogChaseOn);
          warthogChase = true;
        } else {
          m_warthogChaseForward = seat.forward;
        }

        if (std::chrono::duration<float>(now - saidAt).count() > 10.0f) {
          saidAt = now;
          VrVector3 real = vrComputeEyeCameraPose(seatEyes, vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre).position;
          VrVector3 d = real - seat.position;
          Logger::info(str::format("VR: Warthog eyes: ", warthogChase ? "third person; " : "", "turret yaw ", vrWarthogTurretYaw(), " head yaw ",
            std::atan2(eye.forward.x, eye.forward.y) * 57.2957795f, "; the real eyes ", vrLength(d) / VrGameUnitsPerMetre * 100.0f,
            " cm from the seat's eye point (", vrDot(d, seat.up) / VrGameUnitsPerMetre * 100.0f, " over, ", vrDot(d, seat.forward) / VrGameUnitsPerMetre * 100.0f,
            " ahead; the head's offset taken out: ", kept.z / VrGameUnitsPerMetre * 100.0f, " cm up); the game's camera ",
            vrLength(seat.position - m_gameCameraPose.position) / VrGameUnitsPerMetre, " m away"));
        }
      } else {
        if (known)
          Logger::info("VR: Warthog eyes: back on the game's camera (not seated, or d3d9.vrWarthogSeatEyes off)");

        known = false;
      }

      if (warthogChase != m_warthogChaseOn) {
        if (!warthogChase)
          vrRideSmoothLeft("the vehicle's third person ended");   // 08/12 (camsuave0812): the 'Presa suave' totals, once
        Logger::info(warthogChase ? "VR: Warthog view: third person on (6 m behind, 2.2 m over; the body seated as from the seat)"
                                  : "VR: Warthog view: third person off");

        // 29/11 stage 9: where the eyes are right after the switch, and 0.5 s later (the 10 s line brought forward)
        if (warthogSeated) {
          Logger::info(str::format("VR: Warthog view: switched: the eyes' base ", vrLength(warthogEyes.position - seat.position) / VrGameUnitsPerMetre * 100.0f,
            " cm from the seat's point, the seat ", vrLength(seat.position - m_gameCameraPose.position) / VrGameUnitsPerMetre, " m from the game's camera"));
          saidAt = std::chrono::steady_clock::now() - std::chrono::milliseconds(9500);
        }

        m_warthogHandsDiag = warthogChase ? 0.0f : 1.0f;   // stage 11: the hands for 1 s after coming back to the first person
      }

      // 29/11 stage 11: after the third person, the hands: the controller's place against where our layer drew them, 4 times in 1 s
      if (m_warthogHandsDiag > 0.0f && m_weaponHand) {
        static float tick = 0.0f;
        float before = m_warthogHandsDiag;
        m_warthogHandsDiag -= dt;
        tick += dt;

        if (tick >= 0.25f || before == 1.0f) {
          tick = 0.0f;
          std::string text;

          for (uint32_t h = 0; h < 2; h++) {
            const VrControllerState& c = input.controllers[h];
            VrGameTransform drawn;

            if (!c.isActive) {
              text += h ? " | right: not tracked" : " left: not tracked";
              continue;
            }

            // stage 16: the old line took the controller about the GAME's camera (0.6-0.7 m from the seat's eyes, and the car moving)
            // against the hand drawn about our eyes last frame: 75-104 cm that were the two cameras, not the arms. Now both against the
            // eyes' base they were placed from (the drawn hand: last frame's)
            VrVector3 want = vrComputeEyeCameraPose(warthogEyes, vrComputeEyeInReference(m_reference, c.gripPose), VrGameUnitsPerMetre).position;
            bool has = m_weaponHand->bodyHandTarget(h, drawn);
            text += str::format(h ? " | right: " : " left: ", has ? str::format(vrLength((drawn.translate - m_warthogLastEyes) - (want - warthogEyes.position)) / VrGameUnitsPerMetre * 100.0f,
              " cm from its controller (car frame)") : std::string("not drawn by us"), ", ", vrLength(want - warthogEyes.position) / VrGameUnitsPerMetre * 100.0f, " cm from the eyes' base");
          }

          Logger::info(str::format("VR: Warthog hands after the switch:", text, "; the first-person arms ", m_aircraftCulled ? "HIDDEN" : "shown"));
        }
      }

      m_warthogChaseOn = warthogChase;
      m_warthogLastEyes = warthogEyes.position;

      if (warthogSeated && state != VrGameStateKind::InGame)
        m_gameCameraPose = warthogEyes;
    }

    m_planeChaseOn = false;   // 22/11: set below, in game

    // 29/11 stage 2 (vr_warthog_diag): the Warthog's script input fixes off outside the game (the Activate key never left held)
    if (state != VrGameStateKind::InGame)
      vrWarthogNotInGame();

    bool mwPlainCamera = false;   // 09/12 (andar0912): none of the vehicles' / seats' cameras below this frame

    if (state == VrGameStateKind::InGame) {
      m_aircraft.update(m_gameCameraPose, dt);
      vrHitchMark("ride eyes, aircraft update (second)");
      VrGameCameraPose cockpit;

      // 29/11 (user: the Halo Warthog like our aircraft; stage 1): DIAGNOSTIC ONLY (d3d9.vrWarthogDiag), reads and logs, changes nothing
      {
        VrWarthogDiagInput wd;
        wd.headKnown = input.isHeadTracked;

        if (wd.headKnown) {
          wd.head = trackingPointInGame(input.headPose.position);
          VrVector3 ahead = trackingPointInGame(input.headPose.position + vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f }));
          wd.headFwd = { ahead.x - wd.head.x, ahead.y - wd.head.y, ahead.z - wd.head.z };

          // 08/12 (camsuave0812): 'Presa suave': the head's way as seen in the picture
          if (!m_bulletCinema && m_warthogChaseOn && vrWarthogThirdHandsAtSeat())
            vrRideSmoothAimRotate(wd.headFwd);
        }

        wd.eye         = m_eyePosition;
        wd.gameCamera  = m_gameCameraPose.position;
        wd.camForward  = m_gameCameraPose.forward;
        wd.aRaw        = m_holsterKey[1];
        wd.aToGame     = input.hasActions && input.actions.isPressed(VrAction::Activate);
        wd.ejectTookA  = m_warthogEjectTookA;
        wd.activateRef = m_activateTarget.reference();
        vrWarthogDiagTick(dt, wd);
        vrHitchMark("Warthog diag tick");
      }

      // 26/10: the guns aim along the game's own camera (the mod's reticle), kept for the gunsight
      // (the Vertibird has its own, on its HUD)
      if (m_aircraft.piloting() && m_aircraft.kind() != VrAircraft::Kind::Vertibird) {
        m_aircraftAim    = m_gameCameraPose;
        m_hasAircraftAim = true;
      }

      // 26/10 (user: the chase camera stutters): the chase view is the layer's own, level behind the aircraft
      // 21/11 (user: "a third-person camera in them"): the Gazelle / Alouette seen from 9 m behind and 2.6 m over, looking 12 degrees
      // down, its heading followed smoothly (level whatever it rolls)
      bool heliChase = m_heliChase && m_aircraft.kind() == VrAircraft::Kind::Vertibird && vrOptionsVertibirdModel() >= 8 && m_aircraft.cockpitPose(m_heliSeatPose);
      VrVector3 frameEyes, frameRight, frameForward, frameUp;

      if (heliChase && m_aircraft.vertibirdFrame(frameEyes, frameRight, frameForward, frameUp)) {
        VrVector3 flat = { frameForward.x, frameForward.y, 0.0f };

        if (std::hypot(flat.x, flat.y) < 0.2f)
          flat = { frameUp.x * (frameForward.z > 0.0f ? -1.0f : 1.0f), frameUp.y * (frameForward.z > 0.0f ? -1.0f : 1.0f), 0.0f };

        float length = std::hypot(flat.x, flat.y);

        if (length > 1e-3f) {
          flat = flat * (1.0f / length);

          if (!m_heliChaseOn)
            m_heliChaseForward = flat;

          VrVector3 f = m_heliChaseForward + (flat - m_heliChaseForward) * std::min(1.0f, dt * 3.0f);
          float fl = std::hypot(f.x, f.y);
          m_heliChaseForward = fl > 1e-3f ? VrVector3 { f.x / fl, f.y / fl, 0.0f } : flat;
        }

        constexpr float Down = 0.24f;   // radians
        // metres (21/11: was 9 and 2.6, "further away"); 05/12: the Apache (13, 15.7 m long) from further, d3d9.vrHeliProfiles
        const bool bigHeli = vrOptionsVertibirdModel() == 13 && vrAircraftHeliProfiles();
        const bool jetChase = vrJetIs(vrOptionsVertibirdModel());   // 05/12: the jet (15.4 m long) from 20 m behind, 4.5 m over
        const float Back = jetChase ? 20.0f : bigHeli ? 18.0f : 15.0f, Over = bigHeli ? 5.0f : 4.5f;
        VrVector3 h = m_heliChaseForward;
        VrGameCameraPose chase = m_heliSeatPose;
        chase.right    = { h.y, -h.x, 0.0f };
        chase.forward  = h * std::cos(Down) - VrVector3 { 0.0f, 0.0f, std::sin(Down) };
        chase.up       = h * std::sin(Down) + VrVector3 { 0.0f, 0.0f, std::cos(Down) };
        chase.position = m_heliSeatPose.position - h * (Back * VrGameUnitsPerMetre) + VrVector3 { 0.0f, 0.0f, Over * VrGameUnitsPerMetre };
        m_gameCameraPose = chase;
      } else {
        heliChase = false;
      }

      if (heliChase != m_heliChaseOn)
        Logger::info(heliChase ? "VR: Aircraft: helicopter third-person view (15 m behind, 4.5 m over; the body seated as from the cockpit)"
                               : "VR: Aircraft: helicopter third-person view off");

      m_heliChaseOn = heliChase;
      m_aircraft.setVertibirdChase(heliChase);

      if (heliChase) {
        // (the camera is the chase's, set above)
      } else if (m_aircraft.cockpitPose(cockpit)) {
        // 03/12 (d3d9.vrRideHorizonAir, vr_ride_comfort.cpp): our aircraft's cockpit: 0 % (the default) leaves it as it was
        vrRideHorizon(cockpit, cockpit.forward, cockpit.up, true, -1, dt, "aircraft cockpit");
        m_gameCameraPose = cockpit;
      } else if (m_aircraft.chasePose(cockpit)) {
        m_gameCameraPose = cockpit;
      }
      // 10/11 (user: "ride in the aircraft with my friend"): in his aircraft's left seat, turned with it
      else if (vrNetRideSeat(cockpit))
        m_gameCameraPose = cockpit;
      // 14/11 (Filthy Casual TTR's creature ride): on the Bighorner's / Deathclaw's back, its level frame (FCRideEye)
      else if (creatureSeated)
        m_gameCameraPose = creatureEyes;
      // 29/11 stage 3: in the Halo Warthog's seat (or behind it, third person)
      else if (warthogSeated)
        m_gameCameraPose = warthogEyes;
      // 03/12 b (vr_drivables.cpp, d3d9.vrDrivablesEyeGlide): just out of a New Vegas Drivables ride, glided from the seat to the camera
      else {
        VrVector3 glideFrom = m_gameCameraPose.position;
        vrDrivablesExitGlide(m_gameCameraPose);
        mwPlainCamera = vrLength(m_gameCameraPose.position - glideFrom) < 0.01f;
      }

      // 22/11 (user: "in the airplanes' third-person view my character doesn't appear like in the helicopters"; d3d9.vrPlaneChaseBody):
      // in the P-51's chase view the body is seated in its pilot seat, posed from it as the helicopters' (the swap before the body)
      {
        VrGameCameraPose chaseNow;
        m_planeChaseOn = vrAircraftPlaneChaseBody() && !heliChase && m_aircraft.kind() == VrAircraft::Kind::P51 && m_aircraft.piloting()
          && !m_aircraft.cockpit() && m_aircraft.chasePose(chaseNow) && m_aircraft.seatPose(m_planeChaseSeatPose);
      }
    }

    // 09/12 (andar0912, vr_modwvr_move.cpp): on foot, MODWVR's room walk and view base (none of it with a vehicle's or a seat's camera)
    {
      if (state == VrGameStateKind::InGame)
        m_mwVehicleLast = !mwPlainCamera;

      bool foot = m_mwOnFoot && !m_mwVehicleLast && cameraAdjusted && m_hasReference && input.isHeadTracked;
      VrVector3 roomWalk = { };

      // d3d9.vrRoomscaleLeash (MODWVR 0x108946b0 -> 0x1041a740): the room's anchor pulled to within 0.15 m of the head (0.05 m walking);
      // what it was pulled by, turned into the game's world as the eyes are, walked by the character's next movement steps (the
      // game's collision); the eyes' base moves on by it at once (the pending walk), so the view stays on the head. Not while climbing
      if (foot && vrModwvrLeashOn() && !vrClimbStepAsked()) {
        VrVector3 taken;

        if (vrModwvrLeash(input.headPose.position, m_reference.position, dt, taken)) {
          VrPose flatReference = m_reference;
          flatReference.position = { };
          VrPose part;
          part.position = taken;
          VrGameCameraPose axes = m_gameCameraPose;
          axes.position = { };
          VrVector3 walk = vrComputeEyeCameraPose(axes, vrComputeEyeInReference(flatReference, part), VrGameUnitsPerMetre).position;
          vrModwvrPendingAdd(walk.x, walk.y);
          roomWalk = { walk.x, walk.y, 0.0f };
        }
      }

      // d3d9.vrCameraStabilise (MODWVR 0x104baed0: 0x104af3b0, 0x104bd4a0, 0x104a9530, 0x10436750): the eyes' base from the player's
      // x/y and the walk pending, Camera1st's height held at rest, frozen, refused when it jumps, smoothed; our sneak's height change
      // (the game's sneak raise, the stick's crouch, lying, MODWVR's button-sneak lowering) put back on it
      if (foot && vrModwvrCameraStabilise()) {
        float sneakDz = m_controls.sneakCameraDz();
        VrVector3 base = m_gameCameraPose.position - VrVector3 { 0.0f, 0.0f, sneakDz };
        bool idle = !input.hasActions || (std::abs(input.actions.move.x) < 0.1f && std::abs(input.actions.move.y) < 0.1f);

        if (vrModwvrCameraBase(base, dt, idle, roomWalk))
          m_gameCameraPose.position = base + VrVector3 { 0.0f, 0.0f, sneakDz };
      } else {
        vrModwvrCameraReset();

        if (foot && vrModwvrLeashOn())
          m_gameCameraPose.position = m_gameCameraPose.position + vrModwvrPending();
      }
    }

    // 03/12 (user: in vehicles 'delayed frames' and sickness; vr_ride_comfort.cpp): the rest frame in a vehicle's third person
    // (d3d9.vrRideRestFrame) and the vehicle performance mode (d3d9.vrRidePerf), every frame
    {
      bool inGame = state == VrGameStateKind::InGame;
      VrGameCameraPose chaseNow;
      bool planeThird = m_aircraft.piloting() && !m_aircraft.cockpit() && m_aircraft.chasePose(chaseNow);
      bool vehicleThird = inGame && (m_warthogChaseOn || m_heliChaseOn || planeThird);
      const char* which = vrDrivablesRiding() ? "New Vegas Drivables ride" : vrOwnCarSeated() ? "own car" : warthogSeated ? "Warthog seat"
                        : m_aircraft.piloting() ? "our aircraft" : "none";
      vrRideRestFrame(vehicleThird, which);
      // 04/12 (d3d9.vrRideReproject): the eyes' base heading for this frame, to the OpenXR backend (our cars / Warthog / Drivables seat or
      // chase, the helicopters' and planes' chase; not the aircraft cockpits: they roll)
      vrRideReprojectFrame(inGame && (warthogSeated || m_heliChaseOn || planeThird), m_gameCameraPose, dt, which);
      // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): the same heading for the repeated slots' warp (a vehicle's seat or chase), the stick's on foot
      vrYawWarpFrame(inGame, inGame && (warthogSeated || m_heliChaseOn || planeThird), vehicleThird, m_gameCameraPose.forward.x, m_gameCameraPose.forward.y, dt);
      vrRidePerfFrame(inGame, warthogSeated || m_aircraft.piloting() || vrDrivablesRiding() || vrOwnCarSeated(), which, dt);
      // 10/12 (settingsdump1012): the game's settings in memory, the renderer and the modules in the log, 20 s / 60 s in and 3 s into a ride
      vrSettingsDumpFrame(m_device, state != VrGameStateKind::MainMenu && state != VrGameStateKind::Unknown, inGame,
        inGame && (warthogSeated || m_aircraft.piloting() || vrDrivablesRiding() || vrOwnCarSeated()), dt);
      vrModwvrGameFrame(state, dt);   // 05/12: the MODWVR game profile (vr_game_settings.cpp)
      vrHitchMark("Vertibird frame, ride rest / reproject / perf, MODWVR profile");
    }

    // 24/10 (user: getting in and out of the Titan the screen blinked and he was inside at once): TitanFallout
    // moves the player up onto the Titan, and back down, in one frame (its fades are taken out of its scripts).
    // A jump of a few metres with a climb or a drop in it is shown as a smooth ride instead: the eyes stay where
    // they were and glide to the new place, the cockpit already where the Titan is.
    {
      VrVector3 at = m_gameCameraPose.position;

      if (m_hasLastCamera && state == VrGameStateKind::InGame) {
        VrVector3 jump = at - m_lastCamera;
        float length   = vrLength(jump);

        bool titanNow = vrTitanModeActive();

        if (titanNow != m_rideTitanWas)
          m_rideTitanTime = 0.0f;

        m_rideTitanWas   = titanNow;
        m_rideTitanTime += dt;
        // 25/10: an aircraft flies metres a frame, up and down: no ride there
        // 09/11: nor where the view is changed under a parachute, or it comes back after it
        bool boarding    = (!titanNow || m_rideTitanTime < 1.0f) && !vrAircraftPiloting() && !vrNetRiding() && m_chuteState == 0 && m_chuteAfter <= 0.0f;
        // 29/11 stage 13: not the Halo Warthog's seat (the view's base jumps there on purpose: the 6de4 log, a 2 s ride after third -> first)
        if (vrWarthogSeatActive()) {
          boarding = false;
          m_riding = false;
          m_rideOffset = VrVector3 { };
        }
        // 04/12 i (vr_drivables.cpp; the 2134 log: 'The player was moved 6-7 m ... the eyes ride there in 2 s' after each exit from FNVVR's
        // chase of a New Vegas Drivables ride, L6749 / L8426 / L11610 / L15884, the arms stretched to the hands meanwhile): not in such a ride
        // nor in the 1.5 s after leaving one
        if (vrDrivablesBlocksTeleportRide()) {
          boarding = false;
          m_riding = false;
          m_rideOffset = VrVector3 { };
        }

        // 10/11 (user, print: the view left the body, the own back seen, the arms stretched to the hands; the log: sitting
        // down, the game's camera 2.9 m off taken as a boarding, a 2 s ride bent out in front): the game's third person
        // (furniture, its own) is no boarding
        {
          uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
          bool third = self && VrGameMemory::readable(self + VrGame::PlayerCurrentThirdPerson, 4)
            && (*reinterpret_cast<const uint8_t*>(self + VrGame::PlayerCurrentThirdPerson)
             || *reinterpret_cast<const uint8_t*>(self + VrGame::PlayerTempThirdPerson));
          static bool thirdWas = false;

          if ((third || thirdWas) && !titanNow)
            boarding = false;

          thirdWas = third;
        }

        if (boarding && length > TeleportRideMin * VrGameUnitsPerMetre && length < TeleportRideMax * VrGameUnitsPerMetre
         && std::abs(jump.z) > TeleportRideClimb * VrGameUnitsPerMetre) {
          m_rideStart  = m_rideOffset - jump;
          m_rideTime   = 0.0f;
          m_riding     = true;
          m_rideEmbark = jump.z > 0.0f;
          m_rideFrom   = m_lastCamera + m_rideOffset;
          m_rideLeft   = false;

          // 24/10 (user: he got into BT from behind; in Titanfall the pilot gets in through the front): the ride
          // goes round by the front of the Titan, before its open hatch, getting in and getting out
          VrVector3 forward = m_gameCameraPose.forward;
          forward.z = 0.0f;
          float flat = vrLength(forward);
          forward = flat > 1e-4f ? forward * (1.0f / flat) : VrVector3 { 0.0f, 1.0f, 0.0f };
          // Getting in, the way goes low before BT, in its hand, and rises into the cockpit
          VrVector3 front = forward * (TeleportRideFront * VrGameUnitsPerMetre);
          m_rideVia = jump.z > 0.0f ? front + VrVector3 { 0.0f, 0.0f, -1.6f * VrGameUnitsPerMetre }
                                    : m_rideStart + front + VrVector3 { 0.0f, 0.0f, -0.3f * VrGameUnitsPerMetre };
          Logger::info(str::format("VR: The player was moved ", length / VrGameUnitsPerMetre, " m (",
            jump.z / VrGameUnitsPerMetre, " m up) in one frame, the eyes ride there in ", TeleportRideTime, " s"));
        }
      }

      m_lastCamera    = at;
      m_hasLastCamera = true;

      if (m_riding) {
        m_rideTime += dt;
        float t = std::min(m_rideTime / TeleportRideTime, 1.0f);
        float eased = t * t * (3.0f - 2.0f * t);
        float rest  = 1.0f - eased;
        m_rideOffset = m_rideStart * (rest * rest) + m_rideVia * (2.0f * rest * eased);

        // Getting in with Titanfall's embark: to BT's hand, in it, then from it into the cockpit
        VrVector3 hand;
        float clock = 0.0f;

        if (m_rideEmbark && m_weaponHand && m_weaponHand->titanEmbarkHand(hand, clock)) {
          auto ease = [] (float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); };
          VrVector3 onHand = hand + VrVector3 { 0.0f, 0.0f, EmbarkOnHand * VrGameUnitsPerMetre };
          VrVector3 eyes   = m_rideFrom + (onHand - m_rideFrom) * ease(m_rideTime / EmbarkGrab);

          if (m_rideTime > EmbarkRelease) {
            if (!m_rideLeft) {
              m_rideLeft  = true;
              m_rideLeave = onHand;
            }

            // A curve from where the hand left him, by the front of the hatch, into the cockpit
            VrVector3 ahead = m_gameCameraPose.forward;
            ahead.z = 0.0f;
            float flat = vrLength(ahead);
            ahead = flat > 1e-4f ? ahead * (1.0f / flat) : VrVector3 { 0.0f, 1.0f, 0.0f };
            VrVector3 via = at + ahead * (EmbarkFront * VrGameUnitsPerMetre);
            float s = ease((m_rideTime - EmbarkRelease) / (TeleportRideTime - EmbarkRelease));
            eyes = m_rideLeave * ((1.0f - s) * (1.0f - s)) + via * (2.0f * s * (1.0f - s)) + at * (s * s);
          }

          m_rideOffset = eyes - at;
        }

        m_riding = t < 1.0f;
      } else {
        m_rideOffset = VrVector3 { 0.0f, 0.0f, 0.0f };
      }
    }

    // 06/11 (user, a print seated, "the math"; the log: the game's camera 122 cm over the feet, 7 above the model's head as
    // standing, the eyes 130 to 144 by the player's own height): as he sits, what his head has over the game's camera taken
    // away, his moves from there still followed; given back as he stands
    {
      const float u = VrGameUnitsPerMetre;

      // (the log: seated by MODWVR's script the sit state stayed 0, the game's camera 121 cm over the feet against 169 standing,
      // 72 %): the standing height its highest settled, seated under 85 % of it (back at 90 %), not sneaking
      {
        uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

        if (self && VrGameMemory::readable(self + VrGame::RefLocation, 12) && state == VrGameStateKind::InGame) {
          float high = (m_gameCameraPose.position.z - reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation)->z) / u;
          bool sneaking = reinterpret_cast<bool (__fastcall*)(uintptr_t, void*)>(VrGame::ActorIsSneaking)(self, nullptr);
          bool usable = std::isfinite(high) && !m_riding && !vrTitanModeActive() && !vrAircraftPiloting() && m_chuteState == 0 && m_chuteAfter <= 0.0f;

          // 13/11 (the friend's log riding in the user's Vertibird: "Seated: the eyes -4.7 .. 8.7 cm over the game's camera,
          // brought to it (the camera 0.75 .. 1.50 m over the feet ...)" 38 times in a ride): riding, the camera is in his
          // seat and the feet are our character's kept 12 m beside his aircraft: no game seat here, the eyes not moved
          if (vrNetRideFixOn() && vrNetRiding())
            usable = false;

          // (the log: dead, the camera 40 cm over the feet taken for a seat; the standing height 1.90 m after a moment up)
          usable = usable && *reinterpret_cast<const uint32_t*>(self + VrGame::ActorLifeState) == 0;

          // 29/11 stage 16 (the f9d9 log: 'Seated: ... the camera 1.19-1.68 m over the feet, 1.99 m standing, low' while driving and after the
          // quick exit): in the Warthog's seat the camera is 2 m over the actor (its root at the car's), learned as the standing height; out
          // of it the real 1.69 m camera was then 'low' = seated: the body's seated legs and the eyes lowered, on and off ('pulando e baixando,
          // pernas bugadas'), and the same toggling moved the eyes 3-8 cm in the seat. Not used in the seat or 2 s after
          usable = usable && !vrWarthogSeatActive();

          // 08/11 (user, a print: the head moved back, out of the body; the log: "the camera 1.667 m over the feet, 2.6853 m
          // standing, low": seated by a script while standing, the body no longer following the head): the slow way up had
          // no ceiling (a jump, a fall, a high place); both at most 2.3 m, the standing height kept within 1.0 to 2.1 m, and
          // walking no one is seated: the standing height measured again from where the camera is
          VrVector3 feetNow = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
          float walked = m_hasStandFeet && dt > 1e-4f
            ? std::sqrt((feetNow.x - m_standFeet.x) * (feetNow.x - m_standFeet.x) + (feetNow.y - m_standFeet.y) * (feetNow.y - m_standFeet.y)) / u / dt : 0.0f;
          m_standFeet    = feetNow;
          m_hasStandFeet = true;
          bool walking = walked > 0.4f && walked < 20.0f;

          if (usable && !sneaking && high > m_standCamera && high < 2.3f)
            m_standCamera += (high - m_standCamera) * std::min(dt / 0.5f, 1.0f);
          else if (usable && !sneaking && high > m_standCamera * 0.9f && high < 2.3f)
            m_standCamera += (high - m_standCamera) * std::min(dt / 20.0f, 1.0f);
          else if (usable && !sneaking && walking && high > 1.0f && high < 2.3f)
            m_standCamera += (high - m_standCamera) * std::min(dt / 0.5f, 1.0f);

          if (m_standCamera > 2.1f)
            m_standCamera = 2.1f;

          m_lowCamera = usable && !sneaking && !walking && m_standCamera > 1.0f && high > 0.7f
            && high < m_standCamera * (m_lowCamera ? 0.9f : 0.85f);
          m_cameraHigh = high;
          vrBodySetLowCamera(m_lowCamera);
        }
      }

      bool seated = vrBodySeated();

      if (seated && !m_seatedWas && m_hasReference && input.isHeadTracked) {
        float above = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, input.headPose), u).position.z
          - m_gameCameraPose.position.z;
        m_seatTarget = std::clamp(-above, -0.4f * u, 0.1f * u);
        Logger::info(str::format("VR: Seated: the eyes ", above * 100.0f / u, " cm over the game's camera, brought to it (the camera ",
          m_cameraHigh, " m over the feet, ", m_standCamera, " m standing, ", m_lowCamera ? "low" : "the game's sit state", ")"));
      }

      if (!seated)
        m_seatTarget = 0.0f;

      m_seatedWas   = seated;
      m_seatOffset += (m_seatTarget - m_seatOffset) * std::min(dt / 0.6f, 1.0f);
    }

    updateParachuteCamera(state, dt);
    vrHitchMark("up to the parachute camera");

    // 18/11 (user: "walk in third person in the power armour, as with BT"; vr_power_armor.cpp): the game's third-person view, the camera
    // behind and over the feet, its heading the body's (the head taken out, as the parachute's), eased; the Pip-Boy, menus, the Titan,
    // aircraft and parachute take it back to the first person
    {
      static bool on = false, has = false;
      static float camYaw = 0.0f;
      static VrVector3 camAt = { };
      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      bool pipOpen = state == VrGameStateKind::PipBoy || m_pipBoyControl.state() != VrPipBoyState::Closed;
      // 18/11 (test of d20c, print 309: boarding BT in the third person the camera went under the ground): any vehicle drops the power
      // armour's third person (and its 6 m stay) before anything; the game's view is put back in the first person as soon as the game is
      // in game again if we left it in the third (gameThirdLeft)
      {
        const char* vehicle = vrTitanModeActive() ? "the Titan" : vrAircraftPiloting() ? "an aircraft" : m_chuteState != 0 ? "a parachute"
          : vrCreatureRiding() ? "a creature ride" : vrNetRiding() ? "riding with the other player" : nullptr;

        if (vehicle)
          vrPowerArmorThirdVehicle(vehicle);
      }

      static bool gameThirdLeft = false;
      bool wanted = vrPowerArmorThirdWanted();
      // 18/11 stage 2d (d3d9.vrPowerArmorThirdScopeHold): with a weapon out the left trigger held is the first person (the VR scope there)
      static bool scopeHeld = false;
      bool scopeNow = wanted && (on || scopeHeld) && vrPowerArmorThirdScopeHoldOn() && input.hasActions && m_dwRawTrigger[0]
        && (vrPowerArmorThirdAimWeapon() || scopeHeld);

      if (scopeNow != scopeHeld) {
        scopeHeld = scopeNow;
        Logger::info(scopeNow ? "VR: PowerArmor: third person scope: the left trigger held with a weapon out: the first person (its VR scope) until it is let go"
                              : "VR: PowerArmor: third person scope: the left trigger let go: back to the third person");
      }

      bool want = wanted && self && state == VrGameStateKind::InGame && !pipOpen && !vrTitanModeActive() && !vrAircraftPiloting()
        && !m_chuteViewThird && m_chuteState == 0 && !m_cinema && !scopeHeld;

      if (want != on) {
        on = want;
        has = false;
        vrPowerArmorThirdSetActive(on, on ? "" : !wanted ? "asked off or not worn" : pipOpen ? "the Pip-Boy: first person until it is closed"
          : state != VrGameStateKind::InGame ? "a menu" : "the Titan, an aircraft, a parachute or V.A.T.S.");

        if (self && state == VrGameStateKind::InGame) {
          reinterpret_cast<void (__thiscall*)(uintptr_t, uint8_t)>(VrGame::SetFirstPerson)(self, on ? 0 : 1);
          gameThirdLeft = on;
        } else if (!on) {
          gameThirdLeft = true;
        }
      }

      // Turned off outside the game (a menu, a boarding's cinema): the game's view put back in the first person once in game
      if (!on && gameThirdLeft && self && state == VrGameStateKind::InGame) {
        gameThirdLeft = false;
        reinterpret_cast<void (__thiscall*)(uintptr_t, uint8_t)>(VrGame::SetFirstPerson)(self, 1);
        Logger::info("VR: PowerArmor: third person: the game's view put back in the first person (it was turned off outside the game)");
      }

      if (on && VrGameMemory::readable(self + VrGame::RefLocation, sizeof(VrVector3))) {
        const float u = VrGameUnitsPerMetre;
        float back = 2.4f, up = 1.9f, slack = 0.785f, rate = 1.05f;
        vrPowerArmorThirdCamera(back, up);
        vrPowerArmorThirdYaw(slack, rate);
        VrVector3 feet = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
        // 18/11 (test of 1b85: "late frames" jumping and moving): the camera follows the character's 3D root as DRAWN this frame (what the eyes
        // see), not the reference's place (it can differ by the frame's move); measured below: the two apart, and stutters (a frame of no step
        // then a double one)
        VrVector3 refFeet = feet;
        {
          uintptr_t state3D = VrGameMemory::readable(self + 0x64, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(self + 0x64) : 0;
          uintptr_t root = state3D && VrGameMemory::readable(state3D + 0x14, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(state3D + 0x14) : 0;

          if (root && VrGameMemory::readable(root + VrGame::ObjectWorldTranslation, sizeof(VrVector3))) {
            VrVector3 drawn = *reinterpret_cast<const VrVector3*>(root + VrGame::ObjectWorldTranslation);

            if (vrLength(drawn - feet) < 3.0f * VrGameUnitsPerMetre)
              feet = drawn;
          }
        }

        static float worstApart = 0.0f, avgStep = 0.0f, lastStepLen = 0.0f;
        static uint32_t stutters = 0;
        {
          float apart = vrLength(VrVector3 { feet.x - refFeet.x, feet.y - refFeet.y, 0.0f }) / VrGameUnitsPerMetre * 100.0f;
          worstApart = std::max(worstApart, apart);
        }
        // 18/11 (test of d699: "the character turns 100% with the camera"): the body's heading is the player's own (the stick's; the head
        // is taken out of it in this view, vr_head_look); the camera's follows it only past the slack, at a capped rate: looking around
        // and small turns leave the camera still
        float bodyYaw = *reinterpret_cast<const float*>(self + 0x2C);
        static float lastZ = 0.0f, worstStep = 0.0f, worstLag = 0.0f, diagWait = 5.0f;
        static VrVector3 lastFeet = { };
        static uint32_t diagLogs = 0, frames = 0;

        if (!has || vrLength(feet - camAt) > 5.0f * u) {
          camYaw = bodyYaw;
          camAt = feet;
          lastZ = feet.z;
          lastFeet = feet;
          has = true;
        }

        float off = std::remainder(bodyYaw - camYaw, 6.2831853f);

        // 18/11 (ThirdStickMove): the right stick's snaps; the camera never follows the body then (the left stick's way is from the head: a
        // camera turning after the body would turn that way too)
        if (g_paCamSnap != 0.0f) {
          camYaw = std::remainder(camYaw + g_paCamSnap, 6.2831853f);
          g_paCamSnap = 0.0f;
        }

        if (std::abs(off) > slack && !vrPowerArmorThirdStickMove()) {
          float need = off - (off > 0.0f ? slack : -slack);
          float stepYaw = std::clamp(need, -rate * dt, rate * dt);
          camYaw = std::remainder(camYaw + stepYaw, 6.2831853f);
        }

        // 18/11 ("late frames": the camera eased toward a place already late): across, the character's place this very frame (it stays put
        // on the screen); up, eased over 0.25 s (no bob of steps and stairs), a fall or a climb over 0.6 m taken at once
        float floorStep = 0.6f, floorSpeed = 0.8f;

        if (vrPowerArmorThirdSteady(floorStep, floorSpeed)) {
          // 18/11 (test of 1b85: "a fixed camera, no animation": it bobbed with bumps, went up with steps and jumps): the height is a floor
          // level that moves only after the character has stood 2 s more than ThirdFloorStep off it, then at a constant speed (no easing);
          // a move of more than 5 m (a door, a teleport) at once. Across: the character's velocity filtered over 0.15 s carries the camera
          // and it is pulled to the character over 0.5 s, so a push of a frame or two (a bump) is not followed but a walk is (no lag)
          static float floorZ = 0.0f, otherFor = 0.0f, stepFrom = 0.0f;
          static VrVector3 vel = { }, lastRaw = { };
          static bool moving = false, hasRaw = false;
          float step = std::max(dt, 1e-4f);

          if (!hasRaw || vrLength(feet - camAt) > 5.0f * u) {
            floorZ = feet.z;
            camAt = feet;
            vel = { };
            otherFor = 0.0f;
            moving = false;
            lastRaw = feet;
            hasRaw = true;
          }

          VrVector3 raw = (feet - lastRaw) * (1.0f / step);
          raw.z = 0.0f;
          lastRaw = feet;

          if (vrLength(raw) > 30.0f * u)
            raw = vel;

          vel = vel + (raw - vel) * (1.0f - std::exp(-step / 0.15f));
          float kp = 1.0f - std::exp(-step / 0.5f);
          camAt.x += vel.x * step + (feet.x - camAt.x) * kp;
          camAt.y += vel.y * step + (feet.y - camAt.y) * kp;

          if (std::abs(feet.z - floorZ) > floorStep * u)
            otherFor += step;
          else
            otherFor = 0.0f;

          if (otherFor > 2.0f && !moving) {
            moving = true;
            stepFrom = floorZ;
          }

          if (moving) {
            float d = feet.z - floorZ;
            float m = floorSpeed * u * step;
            floorZ += std::clamp(d, -m, m);

            if (std::abs(feet.z - floorZ) < 0.02f * u) {
              moving = false;
              otherFor = 0.0f;
              Logger::info(str::format("VR: PowerArmor: third person camera: its floor level moved ", (floorZ - stepFrom) / u, " m (the character stood 2 s on another level)"));
            }
          }

          camAt.z = floorZ;
        } else {
          // 18/11 (test of 1b32, user: "the camera is not to change its place, only not get the trembling"; "I don't want height in the camera"):
          // a fixed offset from the character drawn this frame; across, glued to it (the 5 s diag of 1b32: 0 cm between the drawn root and the
          // reference's place and 0-1 stutters: the character itself moves smoothly); up, only a spike of one frame taken out (the middle of
          // the last three heights: a one-frame jolt never reaches the camera, a real move of two frames passes, one frame late at most)
          static float z1 = 0.0f, z2 = 0.0f;
          static bool hasZ = false;

          if (!hasZ || std::abs(feet.z - z1) > 3.0f * u) {
            z1 = z2 = feet.z;
            hasZ = true;
          }

          float z0 = feet.z;
          float mid = std::max(std::min(z0, z1), std::min(std::max(z0, z1), z2));
          z2 = z1;
          z1 = z0;
          // 18/11 (test of 7d01: "running fast it trembles"; the 5 s diag: steps up to 23 cm a frame, 0-1 stutters, the character up to 25 cm
          // over/under the camera's height = the 3-frame middle a frame late on the run's ups and downs): over 3 m/s the height is the
          // character's own this frame (rigid: it cannot move on the screen); walking the one-frame spike is still taken out
          static VrVector3 lastXY = { };
          static bool hasXY = false;
          float speed = hasXY && dt > 1e-4f ? vrLength(VrVector3 { feet.x - lastXY.x, feet.y - lastXY.y, 0.0f }) / dt / u : 0.0f;
          lastXY = feet;
          hasXY = true;
          camAt.x = feet.x;
          camAt.y = feet.y;
          camAt.z = speed > 3.0f ? z0 : mid;
        }

        float sn = std::sin(camYaw), cs = std::cos(camYaw);
        m_gameCameraPose.forward  = { sn, cs, 0.0f };
        m_gameCameraPose.up       = { 0.0f, 0.0f, 1.0f };
        m_gameCameraPose.right    = { cs, -sn, 0.0f };
        // 18/11: over the right shoulder with a weapon out (eased 0.4 s), a little nearer
        static float shoulder = 0.0f;
        float shoulderWant = vrPowerArmorThirdAimWeapon() ? vrPowerArmorThirdShoulder() : 0.0f;
        shoulder += (shoulderWant - shoulder) * (1.0f - std::exp(-std::max(dt, 0.0f) / 0.4f));
        m_gameCameraPose.position = camAt - m_gameCameraPose.forward * ((back - shoulder) * u) + m_gameCameraPose.right * (shoulder * u)
          + VrVector3 { 0.0f, 0.0f, up * u };

        // Diag every 5 s: the character's step in a frame, its height against the camera's anchor (cm), the camera's heading off the body's
        frames++;
        {
          float stepLen = vrLength(VrVector3 { feet.x - lastFeet.x, feet.y - lastFeet.y, 0.0f }) / u * 100.0f;

          // 18/11 (test of edd6: "a camera bug in the third person again"; the diag: a 139 cm step in one frame): a jump of the character
          // over 60 cm in a frame, said with what was going on (the camera is glued to the character: it jumps with it)
          if (stepLen > 60.0f) {
            VrVector3 aimTarget = { };
            float aimYaw = 0.0f;
            int autoPhase = vrPowerArmorThirdAuto(aimTarget, aimYaw);
            static uint32_t jumpLogs = 0;

            if (jumpLogs++ < 30)
              Logger::info(str::format("VR: PowerArmor: third person camera: the character jumped ", stepLen, " cm in one frame (dt ", dt * 1000.0f,
                " ms; walk in/out phase ", autoPhase, ", lying ", vrBodyLying() || m_stickLie ? 1 : 0, ", menu/state ", uint32_t(state), "), from ",
                lastFeet.x, " ", lastFeet.y, " ", lastFeet.z, " to ", feet.x, " ", feet.y, " ", feet.z));
          }

          // A stutter: a frame of (almost) no step while moving, then about a double one
          if (avgStep > 2.0f && lastStepLen < 0.3f * avgStep && stepLen > 1.6f * avgStep)
            stutters++;

          avgStep += (stepLen - avgStep) * 0.1f;
          lastStepLen = stepLen;
        }
        worstStep = std::max(worstStep, vrLength(feet - lastFeet) / u * 100.0f);
        worstLag = std::max(worstLag, std::abs(feet.z - camAt.z) / u * 100.0f);
        lastFeet = feet;
        diagWait -= dt;

        if (diagWait <= 0.0f) {
          diagWait = 5.0f;

          if (diagLogs < 120 && ++diagLogs)
            Logger::info(str::format("VR: PowerArmor: third person diag (5 s, ", frames, " frames): the character's biggest step in a frame ", worstStep,
              " cm, the camera ", vrLength(VrVector3 { feet.x - camAt.x, feet.y - camAt.y, 0.0f }) / u * 100.0f, " cm across from it now, the character up to ", worstLag,
              " cm over/under the camera's floor level, the camera ", off * 57.29578f, " deg off the body's heading; the drawn root up to ", worstApart,
              " cm from the reference's place, ", stutters, " stutter(s) (a frame of no step then a double one)"));
          worstApart = 0.0f;
          stutters = 0;

          worstStep = worstLag = 0.0f;
          frames = 0;
        }

        (void) lastZ;
      }

      // 18/11 (test of d699: "aim in third person"): the right controller's ray from the camera's view, past the character, to what it meets
      // (150 m at most): where the shots from the character's gun go (vr_weapon_hand's projectile hook) and the dot is drawn
      {
        bool aimOn = on && vrPowerArmorThirdAimOn() && input.hasActions && input.controllers[1].isActive;
        bool weaponOut = false;
        VrVector3 hit = { };

        if (aimOn) {
          int32_t type = -1;
          const uint8_t* equipped = VrWeaponDrawn::equippedWeapon(type);
          weaponOut = VrWeaponDrawn::weaponOut() && equipped && type >= 1;
          const float u = VrGameUnitsPerMetre;
          VrGameCameraPose hand = handInGame(input.controllers[1]);
          VrVector3 dir = hand.forward;
          float dl = vrLength(dir);
          dir = dl > 1e-4f ? dir * (1.0f / dl) : m_gameCameraPose.forward;
          // 18/11 (user: keep the aim, steadier): the controller's way smoothed over 0.06 s (its tremble at 50 m is metres)
          {
            static VrVector3 smooth = { };
            static bool hasSmooth = false;
            float k = 1.0f - std::exp(-std::max(dt, 0.0f) / 0.06f);

            if (!hasSmooth || vrDot(smooth, dir) < 0.9f)
              smooth = dir;
            else
              smooth = smooth + (dir - smooth) * k;

            hasSmooth = true;
            float sl = vrLength(smooth);
            dir = sl > 1e-4f ? smooth * (1.0f / sl) : dir;
          }
          VrVector3 feet = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
          VrVector3 chest = feet + VrVector3 { 0.0f, 0.0f, 1.3f * u };
          float past = std::max(0.0f, vrDot(chest - hand.position, dir) + 0.7f * u);
          VrVector3 from = hand.position + dir * past;
          VrVector3 to = hand.position + dir * (150.0f * u);
          float fraction = 1.0f;
          vrClimbWorldBetween(from, to, &fraction);
          hit = from + (to - from) * std::clamp(fraction, 0.0f, 1.0f);
          vrPowerArmorThirdSetAimFrom(from);
          float dist = vrLength(hit - hand.position) / u;

          // 18/11 (d3d9.vrPowerArmorThirdScope): a scoped gun out and the left trigger held: the scope's glass in front of the eyes, its view from
          // past the character along this aim (the shots go to the same point)
          bool scoping = false;
          {
            float sd = 1.6f, sh = 24.0f;
            int32_t st = -1;
            const uint8_t* gun = VrWeaponDrawn::equippedWeapon(st);
            bool scoped = gun && VrGameMemory::readable(reinterpret_cast<uintptr_t>(gun) + 0x130, 4) && (gun[0x100] & 0x04);

            if (weaponOut && scoped && m_dwRawTrigger[0] && vrPowerArmorThirdScopeOn(sd, sh) && input.isHeadTracked) {
              VrVector3 eyes = trackingPointInGame(input.headPose.position);
              // 18/11 (user: "turning aside the scope goes off"): the glass in front of the HEAD (head-locked); the picture inside is the aim's
              VrVector3 ahead = trackingPointInGame(input.headPose.position + vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f })) - eyes;
              float al = vrLength(ahead);
              ahead = al > 1e-4f ? ahead * (1.0f / al) : dir;
              VrScopeSight sight;
              sight.valid   = true;
              sight.forward = dir;
              VrVector3 upWorld = { 0.0f, 0.0f, 1.0f };
              VrVector3 sUp = upWorld - dir * vrDot(upWorld, dir);
              float sul = vrLength(sUp);
              sight.up      = sul > 1e-3f ? sUp * (1.0f / sul) : m_gameCameraPose.up;
              sight.lens    = eyes + ahead * (sd * u);
              sight.radius  = std::tan(sh * 0.0174533f) * sd * u;
              float fov     = *reinterpret_cast<const float*>(gun + 0x110);
              sight.zoom    = fov > 1.0f && fov < 70.0f ? std::max(std::tan(37.5f / 57.29578f) / std::tan(fov * 0.5f / 57.29578f), 1.5f) : 2.5f;
              sight.gun     = gun;
              sight.reticle = VrScopeReticleMilDot;
              vrScopeSetPanel(true, sight, from);
              scoping = true;
              static uint32_t scopeLogs = 0;
              static float scopeWait = 0.0f;
              scopeWait -= dt;

              if (scopeWait <= 0.0f && scopeLogs < 40 && ++scopeLogs) {
                scopeWait = 3.0f;
                Logger::info(str::format("VR: PowerArmor: third person scope: the panel ", sd, " m ahead, ", sight.zoom, "x (the gun's sight ", fov,
                  " deg), its view from ", vrLength(from - hand.position) / u, " m along the aim, the aim point ", dist, " m away"));
              }
            }
          }

          if (!scoping)
            vrScopeSetPanel(false, VrScopeSight { }, VrVector3 { });

          if (vrPowerArmorThirdReticleOn() && weaponOut && !scoping)
            vrPowerArmorThirdReticle(true, hit, std::clamp(dist * 0.008f, 0.02f, 0.6f) * u);
          else
            vrPowerArmorThirdReticle(false, hit, 0.0f);

          static float aimWait = 0.0f;
          static uint32_t aimLogs = 0;
          aimWait -= dt;

          if (weaponOut && aimWait <= 0.0f && aimLogs < 60 && ++aimLogs) {
            aimWait = 5.0f;
            Logger::info(str::format("VR: PowerArmor: third person aim: the right controller's ray meets ", fraction < 1.0f ? "something" : "nothing (150 m)",
              " ", dist, " m away (the dot there; the shots go there from the character's gun)"));
          }
        } else {
          vrPowerArmorThirdReticle(false, hit, 0.0f);
          vrScopeSetPanel(false, VrScopeSight { }, VrVector3 { });
        }

        vrPowerArmorThirdSetAim(aimOn, hit, weaponOut);
      }
    }

    // 05/12 (user: "the game's BINOCULARS don't work: they should open so I can see what's ahead"; d3d9.vrBinocularsPanel). Proved: the game
    // opens them as a scoped gun's aim (TESObjectWEAP HasScope, its ScopeModel +0x1E8 drawn over a camera narrowed to the sight FOV +0x110);
    // FNVVR refuses that view (the scope HUD 0x007718E1, the braced aim d3d9.vrBraceScopedNoAim, our own projection), so they only worked as
    // MODWVR 1.2's two eyepieces, each eye within 14 degrees of one (the 02/12 log: the eye 68-85 degrees off). Now: raised to the eyes (the
    // right hand within 22 cm of the head, kept to 30 cm) or the left trigger held, a binocular-shaped glass head-locked 1.2 m ahead, the
    // scope's own view inside along the head's forward, the zoom from their sight FOV (tan 37.5 / tan(FOV / 2), as the power armour's panel)
    {
      static bool raised = false, was = false, said = false;
      static const uint8_t* saidGun = nullptr;
      static float logWait = 0.0f;
      bool want = false;
      int32_t btype = -1;
      const uint8_t* bgun = state == VrGameStateKind::InGame && input.isHeadTracked && vrScopeBinocularPanelEnabled()
        ? VrWeaponDrawn::equippedWeapon(btype) : nullptr;
      bool binoculars = false;

      if (bgun && VrGameMemory::readable(reinterpret_cast<uintptr_t>(bgun) + 0x110, 4)) {
        uint32_t id = *reinterpret_cast<const uint32_t*>(bgun + 0x0C);
        const char* model = VrGameMemory::readable(reinterpret_cast<uintptr_t>(bgun) + VrGame::WeaponModelPath, 4)
          ? *reinterpret_cast<const char* const*>(bgun + VrGame::WeaponModelPath) : nullptr;
        std::string path;

        for (uint32_t i = 0; model && i < 160 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(model + i), 1) && model[i]; i++)
          path.push_back(char(std::tolower(static_cast<unsigned char>(model[i]))));

        // the game's Binoculars (FalloutNV.esm 000E6346, 'weapons\1handmelee\Binoculars.NIF') or any weapon modelled as binoculars
        binoculars = id == 0x000E6346 || path.find("binocular") != std::string::npos;

        if (binoculars && saidGun != bgun) {
          saidGun = bgun;
          float fov = *reinterpret_cast<const float*>(bgun + 0x110);
          Logger::info(str::format("VR: Binoculars: found: id ", std::hex, id, std::dec, ", model '", path, "', has scope ", (bgun[0x100] & 0x04) ? 1 : 0,
            ", sight FOV ", fov, " deg; out ", VrWeaponDrawn::weaponOut() ? 1 : 0, ": raise them to the eyes or hold the left trigger"));
        }
      }

      if (binoculars && VrWeaponDrawn::weaponOut() && input.controllers[1].isActive) {
        // in the tracking space: the right hand near the head (the hand that holds them)
        float handGap = vrLength(input.controllers[1].gripPose.position - input.headPose.position);
        raised = handGap < (raised ? 0.30f : 0.22f);
        want = raised || m_dwRawTrigger[0];

        logWait -= dt;

        if (logWait <= 0.0f && (want != was || !said)) {
          logWait = 1.0f;
          said = true;
          Logger::info(str::format("VR: Binoculars: out; the right hand ", handGap * 100.0f, " cm from the head (raised under 22 cm), the left trigger ",
            m_dwRawTrigger[0] ? "held" : "free", ": the glass ", want ? "UP" : "down"));
        }
      } else {
        raised = false;
      }

      if (want) {
        const float u = VrGameUnitsPerMetre;
        VrVector3 eyes = trackingPointInGame(input.headPose.position);
        VrVector3 ahead = trackingPointInGame(input.headPose.position + vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f })) - eyes;
        float al = vrLength(ahead);
        ahead = al > 1e-4f ? ahead * (1.0f / al) : m_gameCameraPose.forward;
        constexpr float GlassMetres = 1.2f, GlassDegrees = 22.0f;
        VrScopeSight sight;
        sight.valid   = true;
        sight.forward = ahead;
        VrVector3 upWorld = { 0.0f, 0.0f, 1.0f };
        VrVector3 sUp = upWorld - ahead * vrDot(upWorld, ahead);
        float sul = vrLength(sUp);
        sight.up      = sul > 1e-3f ? sUp * (1.0f / sul) : m_gameCameraPose.up;
        sight.lens    = eyes + ahead * (GlassMetres * u);
        sight.radius  = std::tan(GlassDegrees * 0.0174533f) * GlassMetres * u;
        float fov     = *reinterpret_cast<const float*>(bgun + 0x110);
        sight.zoom    = fov > 1.0f && fov < 70.0f ? std::max(std::tan(37.5f / 57.29578f) / std::tan(fov * 0.5f / 57.29578f), 1.5f) : 2.5f;
        sight.gun     = bgun;
        sight.plain   = true;
        sight.binocular = true;
        sight.reticle = VrScopeReticleMilDot;
        // the view from 30 cm ahead of the eyes (past the face and the binoculars' own model)
        vrScopeSetBinocularPanel(true, sight, eyes + ahead * (0.3f * u));
      } else {
        vrScopeSetBinocularPanel(false, VrScopeSight { }, VrVector3 { });
      }

      was = want;
    }

    // 13/11 (user, piloting BT: "walking with it, depending on the terrain, it gets pulled upward, jumping, and it hitches").
    // The code: the on-foot camera settle (05/11, below) is off in the Titan, so the eyes take the pilot's height as it
    // comes: TitanFallout's script puts him 160 units over BT each frame (TitanAssaultScript: player.setpos z BT + 160),
    // and BT's character controller pops up the steps and rocks it walks on. The log (13/11 00:58): the pilot's height
    // changed 7-13 cm in one frame (6.6, 7.9, 9.4 units) and 4 put-downs of 1.56-3.57 m while running. Here (before the
    // body's camera is given to the cockpit, so the cockpit, BT's arms and gun and the hands stay with the eyes) the
    // height glides as the on-foot settle: a slope's speed kept, a step taken over ~0.12 s, never more than 1 m under or
    // 0.6 m over the raw height; the layer's own jump and its fall are followed as they are; a jump of 4 m (boarding,
    // a teleport) is taken at once. Horizontally nothing changes. The diagnostics (d3d9.vrTitanPilotDiag) say, for a
    // frame whose height jumped or where BT or the pilot stopped short, who moved it: BT's own place, the pilot's offset
    // over BT (TitanFallout's script, the pilot's controller) or the layer's writes of BT's place
    {
      constexpr float GlideTime = 0.12f, GlideSlope = 8.0f, GlideBelow = 1.0f, GlideAbove = 0.6f, GlideReset = 4.0f;
      const float u = VrGameUnitsPerMetre;
      static float shownZ = 0.0f, velZ = 0.0f;
      static bool has = false;

      VrTitanPilotSample sample;
      bool piloting = vrTitanPilotSample(sample) && vrTitanModeActive() && state == VrGameStateKind::InGame;
      bool usable   = piloting && dt > 1e-3f && dt < 0.12f && !m_riding && !m_cinema;

      // 13/11 (user, piloting: "looking down it looks like I'm on the ground; it doesn't feel like its real size"; d3d9.vrTitanEyeHeight):
      // TitanFallout keeps the pilot 160 units (2.29 m) over BT's feet, his eyes his standing height over that (4.02 m with 1.735 m);
      // Titanfall's cockpit eye is 5.22 m x the cockpit's size over BT's feet (4.17 m at 0.8). The difference is added here, before
      // the glide (so the steady height works on the raised eyes), eased in and out over ~0.35 s (boarding, getting out); the
      // cockpit, BT's arms and gun, the HUD and the hide distances take the body's camera from here
      {
        static float lift = 0.0f;
        static float pilotTime = 0.0f;
        static bool  said = false;
        float target = vrTitanEyeTarget();
        float want   = 0.0f;
        float stand  = m_standCamera > 1.0f && m_standCamera < 2.3f ? m_standCamera : 1.7f;
        float nominal = 160.0f / u + stand;

        if (piloting && target > 0.0f)
          want = std::clamp(target - nominal, -1.5f, 4.0f) * u;

        if (dt > 1e-4f && dt < 0.25f)
          lift += (want - lift) * (1.0f - std::exp(-dt / 0.35f));
        else if (!piloting)
          lift = 0.0f;

        pilotTime = piloting ? pilotTime + dt : 0.0f;

        if (!piloting)
          said = false;

        m_gameCameraPose.position.z += lift;

        if (piloting && !said && pilotTime > 3.0f && sample.valid) {
          said = true;
          Logger::info(str::format("VR: Titan pilot: the eyes raised ", lift / u * 100.0f, " cm: ", (m_gameCameraPose.position.z - sample.bt.z) / u,
            " m over BT's feet now (wanted ", target, " m, d3d9.vrTitanEyeHeight ", target > 0.0f ? "on" : "0 = off",
            "; TitanFallout's 2.29 m + the standing eyes ", stand, " m = ", nominal, " m)"));
        }
      }

      float raw     = m_gameCameraPose.position.z;

      // 13/11 (d3d9.vrTitanLegsOnCockpit): the raw height, for the drawn legs' offset from the eyes
      if (m_weaponHand)
        m_weaponHand->setTitanRawEyeZ(raw, piloting);

      // 13/11 (user: "when walking in the robot, sometimes passing over higher things it glitches; remove this camera sway caused
      // by holes and higher terrain"; the 9bb9 logs: the raw height jumped 5-45 cm in a frame in 0-128 frames of each 10 s, the
      // pilot's offset over BT changing by up to 45 cm in a frame, and the glide still showed up to 16-29 cm): the steady eye
      // height. The raw height is first smoothed over 0.1 s (a one-frame pop of the pilot's controller is gone), then a dead
      // band (d3d9.vrTitanCameraDeadBandCm): while it stays within the band of the height held, nothing is followed (bumps,
      // holes, rocks, BT's steps); past it the held height is set to it and the eyes go there along a critically damped
      // spring (d3d9.vrTitanCameraSmoothS: 90% of the way in that time, no overshoot). Inside the band the held height comes
      // back to the true one very slowly (d3d9.vrTitanCameraRecentreS), so a long slope does not leave the eyes off. Never
      // more than 1.2 m from the raw height; the layer's jump, its fall and boarding (a 4 m change) are taken exactly
      static float preZ = 0.0f, bandZ = 0.0f;
      static uint32_t steadySnaps = 0;
      const bool steadyMode = g_titanCamBand > 0.0f || g_titanCamSmooth > 0.0f;

      if (usable && g_titanGlide && steadyMode) {
        if (!has || std::abs(raw - shownZ) > GlideReset * u || sample.jumping) {
          shownZ = preZ = bandZ = raw;
          velZ   = 0.0f;
          has    = true;
        } else {
          preZ += (raw - preZ) * (1.0f - std::exp(-dt / 0.1f));

          if (std::abs(preZ - bandZ) > g_titanCamBand * u) {
            bandZ = preZ;
            steadySnaps++;
          } else {
            bandZ += (preZ - bandZ) * (1.0f - std::exp(-dt / g_titanCamRecentre));
          }

          if (g_titanCamSmooth > 1e-3f) {
            // The critically damped spring to the held height, solved exactly over the frame
            float w  = 3.9f / g_titanCamSmooth;
            float c1 = shownZ - bandZ;
            float c2 = velZ + w * c1;
            float e  = std::exp(-w * dt);
            shownZ = bandZ + (c1 + c2 * dt) * e;
            velZ   = (c2 - w * (c1 + c2 * dt)) * e;
          } else {
            shownZ = bandZ;
            velZ   = 0.0f;
          }

          if (shownZ < raw - 1.2f * u || shownZ > raw + 1.2f * u) {
            shownZ = std::clamp(shownZ, raw - 1.2f * u, raw + 1.2f * u);
            velZ   = 0.0f;
          }
        }

        m_gameCameraPose.position.z = shownZ;
      } else if (usable && g_titanGlide) {
        if (!has || std::abs(raw - shownZ) > GlideReset * u || sample.jumping) {
          shownZ = raw;
          velZ   = 0.0f;
          has    = true;
        } else {
          float alpha = 1.0f - std::exp(-dt / GlideTime);
          float beta  = alpha * alpha / (2.0f - alpha);
          float gap   = raw - (shownZ + velZ * dt);
          shownZ += velZ * dt + alpha * gap;
          velZ    = std::clamp(velZ + beta * gap / dt, -GlideSlope * u, GlideSlope * u);
          shownZ  = std::clamp(shownZ, raw - GlideBelow * u, raw + GlideAbove * u);
        }

        m_gameCameraPose.position.z = shownZ;
      } else {
        has = false;
      }

      // 06/12 round 2 (d3d9.vrTitanAirEyesOnBt, vr_titan_jump.cpp; the f517 log 060523, jumps #4-#6 in the cockpit: 'its height over BT
      // moved up to 204.6 / 92.6 / 149 cm from the takeoff's', steps of 71-114 cm in a frame): in the air the glide above takes the
      // pilot's raw height, which TitanFallout's script sets a frame behind BT and his own controller drops on its own; the eyes ride
      // BT's own height plus their height over it on the last frame on the ground instead (the steady height goes on from there)
      {
        static float groundOver = 0.0f;
        static bool groundHas = false;
        VrTitanAirState airFp;
        bool inAirFp = usable && vrTitanAirEyesOnBtOn() && vrTitanAirState(airFp) && (airFp.jumping || airFp.falling);

        if (!usable) {
          groundHas = false;
        } else if (!inAirFp) {
          groundOver = m_gameCameraPose.position.z - sample.bt.z;
          groundHas  = true;
        } else if (groundHas) {
          float z = sample.bt.z + groundOver;
          m_gameCameraPose.position.z = z;
          shownZ = preZ = bandZ = z;
          velZ = 0.0f;
          has = true;
        }
      }

      // The diagnostics: one line for a frame whose camera height jumped (over 5 cm, not in the layer's jump) or where BT or
      // the pilot stopped short (under a third of the speed just before, over 2 m/s), at most 4 a second and 150 a game; a
      // summary every 10 s piloting
      static bool diagHas = false;
      static VrVector3 lastBt = { }, lastPlayer = { };
      static float lastRaw = 0.0f, lastShown = 0.0f, speedBt = 0.0f, speedPlayer = 0.0f, smoothDt = 0.0f, lineWait = 0.0f;
      static uint32_t lines = 0;
      // the summary's sums
      static float sumTime = 0.0f, rawMost = 0.0f, shownMost = 0.0f, gapMost = 0.0f, dtMost = 0.0f;
      static uint32_t sumFrames = 0, jolts = 0, stalls = 0, writesXY = 0, writesZ = 0, putDowns = 0, shownJolts = 0;

      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      bool diag = g_titanPilotDiag && usable && self && VrGameMemory::readable(self + VrGame::RefLocation, 12);

      if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu)
        lines = 0;

      if (diag) {
        VrVector3 player = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);
        float shown = m_gameCameraPose.position.z;

        if (diagHas) {
          VrVector3 btStep = sample.bt - lastBt, playerStep = player - lastPlayer;
          float btFlat     = std::sqrt(btStep.x * btStep.x + btStep.y * btStep.y) / u / dt;
          float playerFlat = std::sqrt(playerStep.x * playerStep.x + playerStep.y * playerStep.y) / u / dt;
          float rawJump    = (raw - lastRaw) / u;
          float shownJump  = (shown - lastShown) / u;
          float offsetNow  = (player.z - sample.bt.z) / u, offsetWas = (lastPlayer.z - lastBt.z) / u;
          bool  jolt  = std::abs(rawJump) > 0.05f && !sample.jumping;
          bool  stall = (speedBt > 2.0f && btFlat < speedBt / 3.0f) || (speedPlayer > 2.0f && playerFlat < speedPlayer / 3.0f);
          bool  leap  = btFlat > 60.0f || playerFlat > 60.0f;   // a teleport, a door: left out

          lineWait -= dt;

          if (!leap && (jolt || stall) && lineWait <= 0.0f && lines < 150) {
            lineWait = 0.25f;
            lines++;
            Logger::info(str::format("VR: Titan pilot: ", jolt ? str::format("camera height ", rawJump > 0.0f ? "UP " : "DOWN ", std::abs(rawJump) * 100.0f, " cm in one frame")
                                                               : std::string("a stop short"),
              " (", dt * 1000.0f, " ms, usual ", smoothDt * 1000.0f, "): BT's own place ", btStep.z / u * 100.0f, " cm up, flat ", btFlat,
              " m/s (just before ", speedBt, "); the pilot ", playerStep.z / u * 100.0f, " cm up, flat ", playerFlat, " m/s (just before ", speedPlayer,
              "); his height over BT ", offsetNow * 100.0f, " cm (was ", offsetWas * 100.0f, ", TitanFallout puts 160 units = ", 160.0f / u * 100.0f,
              " cm); the layer wrote BT's place: X/Y ", sample.writesXY, " Z ", sample.writesZ, sample.writesZ ? str::format(" (largest ", sample.writeZMost / u * 100.0f, " cm)") : std::string(),
              ", put down ", sample.putDowns, "; BT ", sample.steering ? "steered" : "not steered", sample.running ? ", running" : "", sample.dashing ? ", dashing" : "",
              "; the eyes shown ", shownJump * 100.0f, " cm this frame, ", (shown - raw) / u * 100.0f, " cm from the raw height (d3d9.vrTitanCameraGlide ", g_titanGlide ? "on" : "off", ")"));
          }

          if (!leap) {
            speedBt     += (btFlat - speedBt) * 0.2f;
            speedPlayer += (playerFlat - speedPlayer) * 0.2f;
            jolts       += jolt ? 1 : 0;
            shownJolts  += std::abs(shownJump) > 0.02f && !sample.jumping ? 1 : 0;
            stalls      += stall ? 1 : 0;
            rawMost      = std::max(rawMost, sample.jumping ? 0.0f : std::abs(rawJump));
            shownMost    = std::max(shownMost, sample.jumping ? 0.0f : std::abs(shownJump));
            gapMost      = std::max(gapMost, std::abs(offsetNow - offsetWas));
          }
        }

        smoothDt   = smoothDt > 0.0f ? smoothDt + (dt - smoothDt) * 0.1f : dt;
        dtMost     = std::max(dtMost, dt);
        sumTime   += dt;
        sumFrames++;
        writesXY  += sample.writesXY;
        writesZ   += sample.writesZ;
        putDowns  += sample.putDowns;

        if (sumTime >= 10.0f) {
          Logger::info(str::format("VR: Titan pilot over ", sumTime, " s, ", sumFrames, " frames (longest ", dtMost * 1000.0f, " ms): the camera height jumped over 5 cm in ",
            jolts, " frames, largest ", rawMost * 100.0f, " cm raw, ", shownMost * 100.0f, " cm shown (d3d9.vrTitanCameraGlide ", g_titanGlide ? "on" : "off",
            "); the pilot's height over BT changed by up to ", gapMost * 100.0f, " cm in a frame; ", stalls, " frames BT or the pilot stopped short; the layer wrote BT's place X/Y ",
            writesXY, " Z ", writesZ, " times, put it down ", putDowns, " times; the eyes shown moving over 2 cm in ", shownJolts,
            " frames; steady height ", steadyMode ? str::format("on (band ", g_titanCamBand * 100.0f, " cm, ", g_titanCamSmooth, " s), followed a real change ",
              steadySnaps, " times") : std::string("off (the glide)")));
          sumTime = rawMost = shownMost = gapMost = dtMost = 0.0f;
          sumFrames = jolts = stalls = writesXY = writesZ = putDowns = shownJolts = steadySnaps = 0;
        }

        lastBt     = sample.bt;
        lastPlayer = player;
        lastRaw    = raw;
        lastShown  = shown;
        diagHas    = true;
      } else {
        diagHas = false;
        speedBt = speedPlayer = 0.0f;
      }
    }

    VrVector3 cameraOffset = m_rideOffset + VrVector3 { 0.0f, 0.0f, m_seatOffset };

    if (m_weaponHand)
      m_weaponHand->setBodyCamera(m_gameCameraPose, cameraOffset);

    m_gameCameraPose.position = m_gameCameraPose.position + cameraOffset;

    // 28/10 (user: an NPC against a wall, he could not come close to him)
    updateNearStep(input, state, dt);
    vrHitchMark("up to the near step");
    m_gameCameraPose.position = m_gameCameraPose.position + m_nearStep + m_nearPush;

    // 13/11 (d3d9.vrTitanThirdPerson): the eyes behind and over BT (see g_titanThirdKey); the cockpit, BT's arms and the gun were
    // placed from the pilot's camera above, only the eyes move
    {
      bool pipOpen = state == VrGameStateKind::PipBoy || m_pipBoyControl.state() != VrPipBoyState::Closed;
      VrVector3 feet = { };
      float heading = 0.0f;

      // 13/11 (user: "in third person, getting out of BT it must switch to the first person"): out of the Titan (any way: B, the
      // eject, death, dismissed, a load) or getting out, the view asked is let go: the next boarding starts in the first person;
      // the game's own camera put back in the first person if it is in the third (as the parachute's switch does)
      bool leaving = !vrTitanModeActive() || m_titanExitTry > 0 || (m_weaponHand && m_weaponHand->titanLeaving())
                  || state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu;

      if (leaving && m_titanThird) {
        m_titanThird = false;
        uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
        bool gameThird = self && *reinterpret_cast<const uint8_t*>(self + VrGame::PlayerThirdPerson);

        if (gameThird && !m_chuteViewThird && state == VrGameStateKind::InGame)
          reinterpret_cast<void (__thiscall*)(uintptr_t, uint8_t)>(VrGame::SetFirstPerson)(self, 1);

        Logger::info(str::format("VR: Titan: out of the Titan (", !vrTitanModeActive() ? "Titan mode off" : m_titanExitTry > 0 ? "getting out with B" : "ejecting or getting out",
          "): the third-person view let go, the eyes back at the player, the next boarding in the first person", gameThird ? "; the game's camera put back in the first person" : ""));
      }
      // 13/11 (d3d9.vrTitanThirdPipFront; user, 04fb: "on reload it pulls me to first person", "the Pip-Boy in third person: I turn my
      // hand as if it were there and the menu opens in FRONT of me"; the 04fb log: every 'third-person view off' was 'the Pip-Boy'
      // right after 'Pip-Boy always on: pre-open: right hand approaching' (L2034, 2115 at 1.58 m/s, 2235, 2514), none at the reloads
      // L1613/2354: the right hand passing the left wrist pre-opened the wrist's Pip-Boy, and any Pip-Boy state dropped the view):
      // while the third-person view is asked in the Titan, the Pip-Boy is the panel in front (the VR menu's 'Na frente', opened by
      // the wrist's turn, no hand-approach pre-open) and the view stays in the third person while it is open
      bool pipFront = g_titanThirdKey && vrTitanThirdPipFront() && m_titanThird && vrTitanModeActive();
      {
        static bool forced = false;

        if (pipFront && !forced) {
          forced = true;
          Logger::info(str::format("VR: Titan third person: the Pip-Boy opens on the panel in front (the wrist's turn opens it, the hands not drawn), the view stays; was ",
            vrPipBoyInFront() ? "in front already" : "on the wrist", " (d3d9.vrTitanThirdPipFront)"));
          vrSetPipBoyInFront(true);
        } else if (!pipFront && forced && !pipOpen) {
          forced = false;
          vrSetPipBoyInFront(vrOptionsPipBoyInFront());
          Logger::info(str::format("VR: Titan third person over: the Pip-Boy ", vrOptionsPipBoyInFront() ? "in front (the VR menu's choice)" : "on the wrist again",
            " (d3d9.vrTitanThirdPipFront)"));
        }
      }

      bool pipKeeps = pipFront && vrPipBoyInFront() && !m_titanPipOnConsole;
      bool on = g_titanThirdKey && m_titanThird && vrTitanModeActive() && !m_cinema
             && (pipKeeps ? (state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy) : (state == VrGameStateKind::InGame && !pipOpen))
             && m_weaponHand && m_weaponHand->titanChase(feet, heading);

      {
        static bool pipSaid = false;
        bool pipNow = on && pipOpen;

        if (pipNow && !pipSaid)
          Logger::info("VR: Titan third person: the Pip-Boy open on the panel in front, the view kept in the third person (d3d9.vrTitanThirdPipFront)");

        pipSaid = pipNow;
      }

      if (on != m_titanThirdOn) {
        m_titanThirdOn  = on;
        m_titanThirdHas = false;

        if (m_weaponHand) {
          m_weaponHand->setTitanThirdView(on);

          if (!on)
            m_weaponHand->setTitanThirdAnchor(VrVector3 { }, false);
        }

        Logger::info(on ? "VR: Titan: the third-person view: the eyes behind and over BT, BT drawn whole, the cockpit, the hands and the gun in them not drawn"
                        : str::format("VR: Titan: the third-person view off (", !m_titanThird ? "A" : pipOpen ? "the Pip-Boy: the first person until it is closed"
                            : m_cinema ? "V.A.T.S." : !vrTitanModeActive() ? "out of the Titan" : state != VrGameStateKind::InGame ? "a menu" : "the piloted BT not found", ")"));
      }

      if (on) {
        const float u = VrGameUnitsPerMetre;
        float size = g_titanCockpitScaleForThird();

        if (!m_titanThirdHas) {
          m_titanThirdYaw = heading;
          m_titanThirdAt  = feet;
          m_titanThirdHas = true;
          vrTitanThirdHeightReset();   // 06/12 (vr_titan_jump.cpp)
        }

        float ky = 1.0f - std::exp(-std::max(dt, 0.0f) / ThirdYawEase);
        m_titanThirdYaw = std::remainder(m_titanThirdYaw + std::remainder(heading - m_titanThirdYaw, 6.2831853f) * ky, 6.2831853f);
        float kx = 1.0f - std::exp(-std::max(dt, 0.0f) / ThirdFollow);
        float kz = 1.0f - std::exp(-std::max(dt, 0.0f) / ThirdFollowUp);

        // 13/11 (user, 6846: "it still trembles turning aside, on the dash and at the feet"; the log: its raw place stepping 8-82 cm a
        // frame, 0 on the next, while the exponential follow lagged speed x its time constant behind it, so the drawn model slid
        // over its own feet): the game-drawn BT-7274 (vrTitanPilotNative) follows a velocity-predicted target: the raw place's
        // velocity filtered over 0.12 s (a frame with no game step and the next with two average out), the target moved by it each
        // frame and pulled to the raw place over 0.2 s (no lag that grows with speed: a dash is followed, not snapped); the
        // heading as before (the model is turned to it, vr_weapon_hand)
        static VrVector3 lastFeet = { }, velocity = { };
        static bool hasLastFeet = false;

        if (vrTitanPilotNative()) {
          float step = std::max(dt, 1e-4f);
          VrVector3 raw = hasLastFeet ? (feet - lastFeet) * (1.0f / step) : VrVector3 { };
          raw.z = 0.0f;

          if (vrLength(raw) > 60.0f * u)
            raw = velocity;

          float kv = 1.0f - std::exp(-step / 0.12f);
          velocity = velocity + (raw - velocity) * kv;
          float kp = 1.0f - std::exp(-step / 0.2f);
          m_titanThirdAt.x += velocity.x * step;
          m_titanThirdAt.y += velocity.y * step;
          m_titanThirdAt.x += (feet.x - m_titanThirdAt.x) * kp;
          m_titanThirdAt.y += (feet.y - m_titanThirdAt.y) * kp;

          // 14/11 (user, 575b: "frame lag of the legs climbing onto a house in third person"): the drawn model's height is BT's own
          // reference Z (this frame), but the camera's height eased with kz, so on a big vertical step (climbing onto a roof) the
          // camera lagged and the model's legs jumped against it. d3d9.vrTitanBt7274LedgeSnap: a vertical step over 0.4 m this frame
          // snaps the camera's height to BT's at once (they climb together), small steps still eased. The step is logged
          float vstep = hasLastFeet ? feet.z - lastFeet.z : 0.0f;

          if (vrTitanBt7274LedgeSnap() && std::abs(feet.z - m_titanThirdAt.z) > 0.4f * u) {
            m_titanThirdAt.z = feet.z;
            static float ledgeWait = 0.0f;
            static uint32_t ledgeLogs = 0;
            ledgeWait -= dt;

            if (ledgeWait <= 0.0f && ledgeLogs < 40 && ++ledgeLogs) {
              ledgeWait = 0.5f;
              Logger::info(str::format("VR: Titan third person: a ledge: BT's height jumped ", vstep / u * 100.0f,
                " cm this frame, the camera's height snapped to it (no lag; d3d9.vrTitanBt7274LedgeSnap)"));
            }
          } else {
            m_titanThirdAt.z += (feet.z - m_titanThirdAt.z) * kz;
          }

          vrTitanThirdYaw(m_titanThirdYaw);
        } else if (vrTitanThirdFollowVelocityOn()) {
          // 06/12 round 2 (d3d9.vrTitanThirdFollowVelocity; the f517 log 060523: 'the drawn model at most 137.9 cm from BT's own place
          // (... across 137.0)' at 9.3 m/s, 233.1 at 9.0, 255.6 at 15.8, 'model_across_max_cm=400.9': the 0.15 s ease below = speed x
          // 0.15 s behind BT, and the model is drawn there): across, the velocity-predicted follow of the native model (no lag that
          // grows with speed, a frame with no game step and the next with two average out), never over 0.5 m from BT's place
          float step = std::max(dt, 1e-4f);
          VrVector3 rawVel = hasLastFeet ? (feet - lastFeet) * (1.0f / step) : velocity;
          rawVel.z = 0.0f;

          if (vrLength(rawVel) > 60.0f * u)
            rawVel = velocity;

          velocity = velocity + (rawVel - velocity) * (1.0f - std::exp(-step / 0.12f));
          float kp = 1.0f - std::exp(-step / 0.2f);
          m_titanThirdAt.x += velocity.x * step;
          m_titanThirdAt.y += velocity.y * step;
          m_titanThirdAt.x += (feet.x - m_titanThirdAt.x) * kp;
          m_titanThirdAt.y += (feet.y - m_titanThirdAt.y) * kp;
          float gapX = m_titanThirdAt.x - feet.x, gapY = m_titanThirdAt.y - feet.y;
          float gap  = std::sqrt(gapX * gapX + gapY * gapY);

          if (gap > 0.5f * u) {
            m_titanThirdAt.x = feet.x + gapX * (0.5f * u / gap);
            m_titanThirdAt.y = feet.y + gapY * (0.5f * u / gap);
          }

          VrTitanAirState air;
          bool inAir = vrTitanAirState(air) && (air.jumping || air.falling);
          bool locked = false;
          vrTitanThirdHeightStep(feet.z, dt, inAir, m_titanThirdAt.z, locked);

          if (!locked)
            m_titanThirdAt.z += (feet.z - m_titanThirdAt.z) * kz;
        } else {
          velocity = { };
          m_titanThirdAt.x += (feet.x - m_titanThirdAt.x) * kx;
          m_titanThirdAt.y += (feet.y - m_titanThirdAt.y) * kx;
          // 06/12 (d3d9.vrTitanThirdCameraLock / vrTitanThirdLandNoSink, vr_titan_jump.cpp; the 060446 log: a 4.7 m jump, the camera's
          // height 0.3 s behind BT = up to ~1.9 m under it going up and over it at the landing, sinking ~0.8 s after; the model through
          // its own 0.12 s filter): one filter for the model and, in the air, the camera; on the ground the camera eased as before
          VrTitanAirState air;
          bool inAir = vrTitanAirState(air) && (air.jumping || air.falling);
          bool locked = false;
          vrTitanThirdHeightStep(feet.z, dt, inAir, m_titanThirdAt.z, locked);

          if (!locked)
            m_titanThirdAt.z += (feet.z - m_titanThirdAt.z) * kz;
        }

        lastFeet = feet;
        hasLastFeet = true;

        // A teleport or a door: there at once
        if (vrLength(feet - m_titanThirdAt) > 20.0f * u)
          m_titanThirdAt = feet;

        // 13/11 (d3d9.vrTitanThirdSmoothModel): the model drawn across at this target (its height its own)
        m_weaponHand->setTitanThirdAnchor(m_titanThirdAt, true);

        float sn = std::sin(m_titanThirdYaw), cs = std::cos(m_titanThirdYaw);

        // Every 2 s: the camera's heading against the model's, and how far aside of the camera's line the model is (cm)
        {
          static float diagWait = 0.0f;
          static uint32_t diagLogs = 0;
          diagWait -= dt;

          if (diagWait <= 0.0f && diagLogs < 60) {
            diagWait = 2.0f;
            diagLogs++;
            VrVector3 rel = feet - m_titanThirdAt;
            float aside = rel.x * cs - rel.y * sn;
            Logger::info(str::format("VR: Titan third person: the camera ", std::remainder(heading - m_titanThirdYaw, 6.2831853f) * 57.29578f,
              " degrees off the model's facing, the model ", aside / u * 100.0f, " cm aside of its line (d3d9.vrTitanThirdCentre)"));
          }
        }

        m_gameCameraPose.forward  = { sn, cs, 0.0f };
        m_gameCameraPose.up       = { 0.0f, 0.0f, 1.0f };
        m_gameCameraPose.right    = { cs, -sn, 0.0f };
        m_gameCameraPose.position = m_titanThirdAt - m_gameCameraPose.forward * (ThirdBack * size * u) + VrVector3 { 0.0f, 0.0f, ThirdUp * size * u };

        // The model on screen: its raw place and the place drawn, in the camera's axes, their steps from frame to frame (cm, the
        // most in each 2 s)
        {
          static VrVector3 lastRaw = { }, lastDrawn = { };
          static bool hasLast = false;
          static float jitRaw = 0.0f, jitDrawn = 0.0f, jitWait = 0.0f;
          auto inCamera = [&] (const VrVector3& w) {
            VrVector3 d = w - m_gameCameraPose.position;
            return VrVector3 { d.x * cs - d.y * sn, d.x * sn + d.y * cs, d.z };
          };
          VrVector3 rawNow = inCamera(feet);
          VrVector3 drawnNow = inCamera(VrVector3 { m_titanThirdAt.x, m_titanThirdAt.y, feet.z });

          if (hasLast) {
            jitRaw   = std::max(jitRaw, vrLength(rawNow - lastRaw) / u * 100.0f);
            jitDrawn = std::max(jitDrawn, vrLength(drawnNow - lastDrawn) / u * 100.0f);
          }

          lastRaw = rawNow;
          lastDrawn = drawnNow;
          hasLast = true;
          jitWait -= dt;

          if (jitWait <= 0.0f) {
            jitWait = 2.0f;
            static uint32_t jitLogs = 0;

            if (jitLogs < 60 && ++jitLogs)
              Logger::info(str::format("VR: Titan third person: the model's place on screen moved up to ", jitRaw, " cm a frame at BT's raw place, ", jitDrawn,
                " cm as drawn (d3d9.vrTitanThirdSmoothModel)"));

            jitRaw = jitDrawn = 0.0f;
          }
        }
      }
    }

    // 06/12 (d3d9.vrTitanJumpSummary, vr_titan_jump.cpp): each jump or fall of the piloted BT in one line, the 5 s 'VR: Stats titan' keys
    vrTitanJumpFrame(dt, vrTitanModeActive() && state == VrGameStateKind::InGame, m_titanThirdOn, m_gameCameraPose.position);

    // 05/11 (user: running it still hitches, and the camera should not follow the holes in the ground; measured: his height
    // jumps up to 3 cm in one frame, and he is held back for 1 to 3 frames): the eyes and the hands follow a settled place
    // instead of his own. Across, it keeps his speed (no lag when he runs steadily) and gives way slowly; up, it only comes
    // slowly, under the shaking of the ground. Never further from where he really is than a hand's width
    {
      // 05/11 (measured: on a slope it sat at its limit, and every jolt came through whole): up also keeps the slope's
      // speed, up to a run down a hill: a fall is not followed by that, so a landing does not go on into the ground
      constexpr float SettleAcross = 0.06f, SettleUp = 0.10f;   // seconds
      constexpr float MaxAcross = 0.10f, MaxUp = 0.15f;         // metres
      constexpr float SlopeSpeed = 2.5f;                        // metres a second
      static VrVector3 settled = { }, velocity = { };
      static float rawZ = 0.0f, shownZ = 0.0f, farAcross = 0.0f, farUp = 0.0f, rawJolt = 0.0f, shownJolt = 0.0f;
      static uint32_t frames = 0, jolts = 0;
      static bool has = false;
      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      bool walking = state == VrGameStateKind::InGame && self && VrGameMemory::readable(self + VrGame::RefLocation, 12)
        && dt > 1e-3f && dt < 0.12f && !vrTitanModeActive() && !vrAircraftPiloting() && !m_chuteViewThird
        && !vrWarthogSeatActive();   // 29/11 stage 13: the player is moved by the Warthog's script there, not walking

      m_settleOffset = VrVector3 { };

      if (walking) {
        const float u = VrGameUnitsPerMetre;
        VrVector3 at = *reinterpret_cast<const VrVector3*>(self + VrGame::RefLocation);

        // A door, a fast travel: nothing carried over
        if (!has || vrLength(at - settled) > 1.0f * u) {
          settled = at;
          velocity = VrVector3 { };
          rawZ = shownZ = at.z;
          has = true;
        } else {
          float alpha = 1.0f - std::exp(-dt / SettleAcross);
          float beta  = alpha * alpha / (2.0f - alpha);
          float gapX  = at.x - (settled.x + velocity.x * dt);
          float gapY  = at.y - (settled.y + velocity.y * dt);

          settled.x += velocity.x * dt + alpha * gapX;
          settled.y += velocity.y * dt + alpha * gapY;
          velocity.x += beta * gapX / dt;
          velocity.y += beta * gapY / dt;

          float alphaUp = 1.0f - std::exp(-dt / SettleUp);
          float betaUp  = alphaUp * alphaUp / (2.0f - alphaUp);
          float gapZ    = at.z - (settled.z + velocity.z * dt);

          settled.z += velocity.z * dt + alphaUp * gapZ;
          velocity.z = std::clamp(velocity.z + betaUp * gapZ / dt, -SlopeSpeed * u, SlopeSpeed * u);

          float acrossX = settled.x - at.x, acrossY = settled.y - at.y;
          float across  = std::sqrt(acrossX * acrossX + acrossY * acrossY);

          if (across > MaxAcross * u) {
            settled.x = at.x + acrossX * (MaxAcross * u / across);
            settled.y = at.y + acrossY * (MaxAcross * u / across);
          }

          settled.z = std::clamp(settled.z, at.z - MaxUp * u, at.z + MaxUp * u);
          farAcross = std::max(farAcross, std::min(across, MaxAcross * u) / u);
          farUp     = std::max(farUp, std::abs(settled.z - at.z) / u);
          rawJolt   = std::max(rawJolt, std::abs(at.z - rawZ) / u);
          shownJolt = std::max(shownJolt, std::abs(settled.z - shownZ) / u);
          jolts    += std::abs(at.z - rawZ) / u > 0.01f ? 1 : 0;
          rawZ      = at.z;
          shownZ    = settled.z;

          if (++frames >= 1800) {
            Logger::info(str::format("VR: Camera settle over ", frames, " frames: farthest ", farAcross * 100.0f, " cm across, ", farUp * 100.0f,
              " cm up; the ground jolted over 1 cm ", jolts, " times, largest in a frame ", rawJolt * 100.0f, " cm, the camera ", shownJolt * 100.0f, " cm"));
            frames = jolts = 0;
            farAcross = farUp = rawJolt = shownJolt = 0.0f;
          }
        }

        m_settleOffset = settled - at;
      } else {
        has = false;
      }

      m_gameCameraPose.position = m_gameCameraPose.position + m_settleOffset;
    }

    // 17/11 (ASSISTIR O ALIADO, PVP-DESIGN.md 11.6): down in a running team match (out of the round in Elimination, waiting in the
    // Horde or for the respawn), the eyes' base moves to 3 m behind and 1.2 m over a living teammate, along OUR facing (never
    // turned for us: only our own head and turns rotate the view); it glides after him (0.3 s), a switch (trigger) or a jump
    // over 6 m is a cut; our head's own motion kept from the moment it began
    {
      const float u = VrGameUnitsPerMetre;
      bool want = g_pvpSpectate && m_hasReference && m_hasHeadPose && vrNvcoopInPvp() && vrNvcoopOwnDowned() == 1
               && !(m_pvpFeedback && m_pvpFeedback->deathCamBusy()) && !vrTitanModeActive() && !vrAircraftPiloting();
      VrNetSpectateTarget targets[16];
      uint32_t count = want ? vrNetSpectateTargets(targets, 16) : 0;
      bool trigger = m_dwRawTrigger[0] || m_dwRawTrigger[1];
      bool pressed = trigger && !m_specTriggerWas && !(m_pvpScreen && m_pvpScreen->isOpen());
      m_specTriggerWas = trigger;

      if (count) {
        uint32_t at = count;
        for (uint32_t i = 0; i < count; i++)
          if (targets[i].id == m_specId)
            at = i;
        bool cut = !m_specOn || at == count;
        if (pressed) {
          at = at == count ? 0 : (at + 1) % count;
          cut = true;
        } else if (at == count) {
          at = 0;
        }
        const VrNetSpectateTarget& t = targets[at];
        VrVector3 headNow = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, m_headPose), u).position;
        if (cut || vrLength(t.head - m_specAt) > 6.0f * u) {
          m_specAt = t.head;
          if (!m_specOn)
            m_specHead0 = headNow - m_gameCameraPose.position;
          Logger::info(str::format("VR: PvP: assistindo ", t.bot ? "o bot " : "o jogador ", uint32_t(t.id), m_specOn ? " (troca)" : " (caido: camera atras do aliado)",
            ", ", count, " aliado(s) vivo(s)"));
        } else {
          float k = 1.0f - std::exp(-std::max(dt, 0.0f) / 0.3f);
          m_specAt = m_specAt + (t.head - m_specAt) * k;
        }
        m_specOn = true;
        m_specId = t.id;
        vrNetSetSpectated(t.id, t.bot);
        // 17/11 (logs-1611 elim: two long rods from the camera to his body): our arms, hands and gun not drawn, the body
        // left to the game's downed pose while the eyes are away
        vrWeaponHandSpectating(true);
        vrBodySetSpectating(true);
        VrVector3 flat = { m_gameCameraPose.forward.x, m_gameCameraPose.forward.y, 0.0f };
        float length = vrLength(flat);
        flat = length > 1e-4f ? flat * (1.0f / length) : VrVector3 { 0.0f, 1.0f, 0.0f };
        VrVector3 anchor = m_specAt - flat * (3.0f * u) + VrVector3 { 0.0f, 0.0f, 1.2f * u };
        m_gameCameraPose.position = anchor - m_specHead0;
      } else if (m_specOn) {
        m_specOn = false;
        m_specId = 0xFF;
        vrNetSetSpectated(0xFF, false);
        vrWeaponHandSpectating(false);
        vrBodySetSpectating(false);
        Logger::info(want ? "VR: PvP: assistir: nenhum aliado vivo, a camera volta ao corpo" : "VR: PvP: assistir encerrado (de pe de novo ou fora da partida)");
      }
    }

    if (m_hasReference && m_hasHeadPose) {
      VrVector3 head = vrComputeEyeCameraPose(m_gameCameraPose,
        vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre).position;

      if (m_weaponHand)
        m_weaponHand->setHead(&head);

      // 10/11: one held kept out of the body under the head
      vrNpcTouchSetHead(&head);
    } else {
      if (m_weaponHand)
        m_weaponHand->setHead(nullptr);

      vrNpcTouchSetHead(nullptr);
    }

    // 27/10: V.A.T.S. in the Titan seen from outside (the Titan's own logic keeps the eyes in the cockpit above)
    updateTitanCinema(state, dt);
    vrHitchMark("up to the Titan cinema");

    // 27/10 (user: the NPCs' physics, as Skyrim VR's PLANCK): the hands and the right hand's melee weapon against the
    // NPCs near them, on foot only; the controllers moved out of them (or, a blade in a wound, along it) before the
    // hands, the arms, the weapon and the body are put where they are
    {
      VrNpcTouchHand touch[2];
      bool onFoot = m_hasReference && state == VrGameStateKind::InGame && !vrTitanModeActive() && !vrAircraftPiloting();

      // 02/11: a body a hand holds is not cut
      vrNpcTouchSetHandHolds(m_physicsGrab ? m_physicsGrab->heldRef(VrHand::Left) : 0,
                             m_physicsGrab ? m_physicsGrab->heldRef(VrHand::Right) : 0);
      bool grips[2] = { input.actions.isPressed(VrAction::TwoHandGrip), input.actions.isPressed(VrAction::Grab) };

      for (uint32_t i = 0; onFoot && i < 2; i++) {
        // 13/11 (co-op PvP): a hand torn off touches no one
        if (!input.controllers[i].isActive || vrPvpHandLost(i))
          continue;

        VrGameCameraPose hand = handInGame(input.controllers[i]);
        touch[i].tracked = true;
        touch[i].grip    = grips[i];
        // 02/11: the right hand holding a melee weapon by its grip takes no one
        touch[i].holding = (m_physicsGrab && m_physicsGrab->holds(i ? VrHand::Right : VrHand::Left))
          || (i == uint32_t(VrHand::Right) && m_gripHoldForm != nullptr)
          || (m_weaponHand && m_weaponHand->meleeFreeHolds(VrHand(i)));
        touch[i].palm    = hand.position;
        touch[i].fingers = hand.position + hand.forward * (NpcTouchFingers * VrGameUnitsPerMetre);
        // 30/10: the left palm faces the controller's right, the right palm its left
        touch[i].palmNormal = i == uint32_t(VrHand::Left) ? hand.right : hand.right * -1.0f;

        // 31/10 (user: a body lifted on the knife shakes and is still hit; the log: the touch's blade went in and out
        // of his thigh each frame, hitting again): no blade for the touch while something is impaled on it
        bool impaled = m_physicsGrab && m_physicsGrab->impaled();
        const VrBlade* blade = i == uint32_t(VrHand::Right) && m_weaponHand && !impaled ? m_weaponHand->blade() : nullptr;

        if (blade) {
          VrSegment world = vrBladeInWorld(hand, *blade);
          touch[i].armed     = true;
          touch[i].bladeBase = world.a;
          touch[i].bladeTip  = world.b;
        }

        // 19/11 (dual melee, MODWVR 1.1.6): the left hand's second melee weapon's blade against them too (cuts, stabs, sticks in)
        if (i == uint32_t(VrHand::Left)) {
          VrSegment world;
          const uint8_t* form = nullptr;
          int32_t formType = -1;

          if (vrOffhandMeleeBladeAt(hand, world, form, formType)) {
            touch[i].armed     = true;
            touch[i].bladeBase = world.a;
            touch[i].bladeTip  = world.b;
            touch[i].form      = form;
            touch[i].formType  = formType;
          }
        }
      }

      VrNpcTouchResult touched;
      vrNpcTouchUpdate(touch, onFoot ? dt : 0.0f, touched);
      vrHitchMark("NPC touch");
      // 26/11 (d3d9.vrLimbRip): a limb or the head torn off by the hands (both pulled apart, or one yanking a corpse's part)
      {
        const uint32_t corpseIds[2] = { m_physicsGrab ? m_physicsGrab->heldRef(VrHand::Left) : 0u,
                                        m_physicsGrab ? m_physicsGrab->heldRef(VrHand::Right) : 0u };
        vrNpcTouchRipUpdate(touch, corpseIds, onFoot ? dt : 0.0f);
      }
      // 07/11 (user: MODWVR's soft bodies, the breasts and the butt swing): fnv-re/modwvr-exato-npc-toque-balanco-feridas.md §3
      if (onFoot)
        vrNpcJiggleUpdate(touch, dt);
        vrHitchMark("NPC rip, NPC jiggle");

      // 28/10: a free hand's fingers close on the skin near (and a part cut off)
      vrSetGraspSurface(onFoot ? &vrNpcTouchSurfaceDistance : nullptr);

      for (uint32_t i = 0; onFoot && i < 2; i++) {
        if (!touched.moved[i])
          continue;

        VrVector3 shift = vrRotate(m_reference.orientation,
          vrComputeGamePointInReference(m_gameCameraPose, touch[i].palm + touched.shift[i], VrGameUnitsPerMetre)
        - vrComputeGamePointInReference(m_gameCameraPose, touch[i].palm, VrGameUnitsPerMetre));
        input.controllers[i].gripPose.position = input.controllers[i].gripPose.position + shift;
        input.controllers[i].aimPose.position  = input.controllers[i].aimPose.position + shift;
      }

      // 30/10: a hand holding someone turned, its palm flat on his skin (about its grip)
      for (uint32_t i = 0; onFoot && i < 2; i++) {
        if (!touched.turned[i])
          continue;

        const float u = VrGameUnitsPerMetre;
        VrVector3 palm = touch[i].palm + touched.shift[i];
        VrVector3 base = vrComputeGamePointInReference(m_gameCameraPose, palm, u);
        VrVector3 from = vrRotate(m_reference.orientation,
          vrComputeGamePointInReference(m_gameCameraPose, palm + touched.palmFrom[i] * u, u) - base);
        VrVector3 to   = vrRotate(m_reference.orientation,
          vrComputeGamePointInReference(m_gameCameraPose, palm + touched.palmTo[i] * u, u) - base);
        float fromLength = vrLength(from), toLength = vrLength(to);

        if (fromLength < 1e-4f || toLength < 1e-4f)
          continue;

        from = from * (1.0f / fromLength);
        to   = to * (1.0f / toLength);
        VrVector3 axis = { from.y * to.z - from.z * to.y, from.z * to.x - from.x * to.z, from.x * to.y - from.y * to.x };
        float axisLength = vrLength(axis);

        if (axisLength < 1e-5f)
          continue;

        float angle = std::atan2(axisLength, vrDot(from, to));
        VrQuaternion turn = vrQuaternionFromAxisAngle(axis * (1.0f / axisLength), angle);
        VrPose& grip = input.controllers[i].gripPose;
        VrPose& aim  = input.controllers[i].aimPose;
        aim.position     = grip.position + vrRotate(turn, aim.position - grip.position);
        aim.orientation  = vrNormalize(turn * aim.orientation);
        grip.orientation = vrNormalize(turn * grip.orientation);
      }

      if (touched.stabbed) {
        uint32_t hit = m_meleeSwing ? m_meleeSwing->stab(VrSegment { touched.stabFrom[0], touched.stabFrom[1] },
          VrSegment { touched.stabTo[0], touched.stabTo[1] }) : 0;
        m_backend.applyHaptic(VrHand::Right, 0.9f, 60'000'000);
        Logger::info(str::format("VR: NPC touch: the blade's thrust hit ", hit, hit == 1 ? " actor" : " actors"));
      } else if (vrStabDepthHapticOn() && touched.depth > 0.0f) {
        // 19/11 (user: the knife in him felt in the hand): the deeper the blade, the harder the hand buzzes as it slides (the wound's
        // resistance), and held still in him a soft beat that grows with the depth (0 to 15 cm). d3d9.vrStabDepthHaptic
        static float beat = 0.0f;
        static float loggedDepth = -1.0f;
        float deep = std::clamp(touched.depth / 0.15f, 0.0f, 1.0f);
        beat += dt;

        if (touched.sliding > 0.05f)
          m_backend.applyHaptic(VrHand::Right, std::min(0.12f + touched.sliding * (0.3f + 0.5f * deep), 1.0f), 12'000'000);
        else if (beat >= 0.35f - 0.15f * deep) {
          beat = 0.0f;
          m_backend.applyHaptic(VrHand::Right, 0.08f + 0.3f * deep, 25'000'000);
        }

        if (std::fabs(touched.depth - loggedDepth) >= 0.03f) {
          loggedDepth = touched.depth;
          Logger::info(str::format("VR: Stab haptic: the blade ", touched.depth, " m deep: the hand buzzes ", 0.08f + 0.3f * deep,
            " held, up to ", std::min(0.12f + 0.3f + 0.5f * deep, 1.0f), " sliding"));
        }
      } else if (touched.sliding > 0.05f) {
        m_backend.applyHaptic(VrHand::Right, 0.15f + 0.5f * touched.sliding, 12'000'000);
      }

      // 19/11 (dual melee): the left hand's blade: its thrust's hit, and the same buzz by its depth on the left hand
      if (touched.leftStabbed) {
        const uint8_t* form = static_cast<const uint8_t*>(touch[uint32_t(VrHand::Left)].form);
        uint32_t hit = m_meleeSwing && form ? m_meleeSwing->stabLeft(VrSegment { touched.leftStabFrom[0], touched.leftStabFrom[1] },
          VrSegment { touched.leftStabTo[0], touched.leftStabTo[1] }, form, touch[uint32_t(VrHand::Left)].formType) : 0;
        m_backend.applyHaptic(VrHand::Left, 0.9f, 60'000'000);
        Logger::info(str::format("VR: Dual melee: the left blade's thrust went in, it hit ", hit, hit == 1 ? " actor" : " actors"));
      } else if (touched.leftDepth > 0.0f) {
        static float leftBeat = 0.0f;
        float deep = std::clamp(touched.leftDepth / 0.15f, 0.0f, 1.0f);
        leftBeat += dt;

        if (!vrStabDepthHapticOn()) {
          if (touched.leftSliding > 0.05f)
            m_backend.applyHaptic(VrHand::Left, 0.15f + 0.5f * touched.leftSliding, 12'000'000);
        } else if (touched.leftSliding > 0.05f) {
          m_backend.applyHaptic(VrHand::Left, std::min(0.12f + touched.leftSliding * (0.3f + 0.5f * deep), 1.0f), 12'000'000);
        } else if (leftBeat >= 0.35f - 0.15f * deep) {
          leftBeat = 0.0f;
          m_backend.applyHaptic(VrHand::Left, 0.08f + 0.3f * deep, 25'000'000);
        }
      }
    }

    endBlockProbe(0, "input, camera and aircraft", state);   // 05/12 (perf-0512)
    g_sections.mark(0);
    {
      uint32_t q = 0;
      double qm = 0.0, ql = 0.0;
      VrGameMemory::takeProbeQueryStats(q, qm, ql);
    }
    vrHitchProbeBegin("the block's start");
    updateNpcGaze();
    vrHitchMark("NPC gaze done");
    updateHolster(input, state);
    vrHitchMark("holsters done");
    // 18/11: the stim's / pouch's places on the bones and holsters8-body.json also when the holsters' update did not run (the wheel only)
    updateHolsterPlaces(input, state);
    vrHitchMark("holster places done");
    // 14/11: Filthy Casual TTR's snacks / empty bottles, on what the holsters pulled out this frame
    updateSnacks(input, state);
    vrHitchMark("snacks done");
    updateQuickWheel(input, state);
    vrHitchMark("quick wheel done");
    updatePlaceRemoval(input);
    vrHitchMark("place removal done");
    // 06/12 d (the Wrist Boy add-on's wrist slow motion, vr_bullet_time_wrist.cpp): the right grip at the left wrist's Pip-Boy screen (within
    // VrPipBoyInputNear, out past VrPipBoyInputFar; not with both hands on the weapon, the screen in front, a held Pip-Boy nor BT's console);
    // looting: our loot panel up or a game menu
    {
      static bool wristNear = false;
      bool can = m_pipBoyGazeAvailable && m_weaponHand && (state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy)
        && !(input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip)) && !vrPipBoyInFront() && !m_pipFrontShown
        && !m_titanPipOnConsole && !(m_hhActive && m_weaponHand->pipBoyHandheld()) && !vrPvpHandLost(1);
      const VrVector3* offset = can ? m_weaponHand->pipBoyScreen() : nullptr;
      const VrControllerState& wl = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& wr = input.controllers[uint32_t(VrHand::Right)];

      if (offset && wl.isActive && wr.isActive) {
        float d = vrLength(wr.gripPose.position - vrComputeControllerPoint(wl, *offset));
        wristNear = wristNear ? d < VrPipBoyInputFar : d <= VrPipBoyInputNear;
      } else {
        wristNear = false;
      }

      vrBulletTimeWristHand(wristNear, m_lootTakes || state == VrGameStateKind::Menu);
      // 07/12 (the Wrist Boy add-on's motion: its "head" is the game camera, placed from the headset: the head moving in the room,
      // walking and anything that carries the player, as one point): our centre eye in the game's world, as the eyes are placed
      bool headOk = m_hasReference && input.isHeadTracked;
      vrBulletTimeWristHead(headOk, headOk ? vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, input.headPose),
        VrGameUnitsPerMetre).position : VrVector3 { });
    }
    vrBulletTimeUpdate(input, state, dt);
    vrHitchMark("bullet time done");
    updateWeaponHand(input, state, modelCamera, dt);
    vrHitchMark("weapon hand done");

    if (m_hasReference && input.controllers[uint32_t(VrHand::Right)].isActive) {
      VrPose handInRef = vrComputeEyeInReference(m_reference, input.controllers[uint32_t(VrHand::Right)].aimPose);
      // 01/11 (crash: Gemini's V.A.T.S. menu aim called a null function picking the weapon's ammo): not called, the
      // game's V.A.T.S. is no longer opened
      // 01/11: in the bullet time, the limb aimed at glows
      // 01/11: in the bullet time, the limb aimed at glows (JohnnyGuitar's highlight, as Just Bullet Time)
      vrBulletTimeAimUpdate(m_gameCameraPose, handInRef, true,
        state == VrGameStateKind::InGame && input.actions.isPressed(VrAction::Activate));

      // 02/11 (user: the marks as V.A.T.S.'s, the limb's name and hit chance): its label beside the limb aimed at
      VrVector3 limbAt;
      std::string limbName;
      int32_t limbChance = 0;

      if (m_vatsLabel && m_hasHeadPose && state == VrGameStateKind::InGame && vrBulletTimeAimLabel(limbAt, limbName, limbChance))
        m_vatsLabel->show(m_headPose, vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, limbAt, VrGameUnitsPerMetre)),
          limbName, limbChance);
      else if (m_vatsLabel)
        m_vatsLabel->hide();
    } else {
      vrBulletTimeAimUpdate(m_gameCameraPose, VrPose { }, false);
    }
    vrHitchMark("V.A.T.S. aim and label done");
    updateAircraftView(state);
    vrHitchMark("our aircraft view (arms shown / hidden)");   // 06/12: ours apart from the rides' and the Warthog's below
    // 29/11 stage 5 (d3d9.vrWarthogOneBody): seated in the Warthog, the game's own third-person draw of the player off (our body draws it)
    {
      VrGameCameraPose ws;
      bool wt = false;
      // 02/12 e (vr_drivables.cpp, d3d9.vrDrivablesShowArms): in New Vegas Drivables' rides the first-person model the mod culls shown first
      if (state == VrGameStateKind::InGame)
        vrDrivablesShowFirstPerson();

      vrWarthogOneBodyFrame(state == VrGameStateKind::InGame && vrWarthogSeat(ws, wt), m_eyePosition, dt);
    }
    vrHitchMark("aircraft view done");

    // 28/10 (user: leave the knife stuck in the NPC, throw it as Weapon Throw VR): the right grip with a melee weapon
    // pressed with the blade in a wound lets it go there; held and let go of in a swing throws it; with the hand
    // empty, held 0.5 s calls it back; pressed at its grip takes it back
    {
      constexpr float ThrowSpeed   = 3.0f;   // m/s at least, the hand let go of
      // 28/10 (user: it must go faster; the log: 8 to 13 m/s): twice the swing, 20 m/s at least, 35 at most
      constexpr float ThrowBoost   = 2.0f;
      constexpr float SlowestThrow = 20.0f;
      constexpr float FastestThrow = 35.0f;
      constexpr float GripFirst    = 0.12f;  // s held before a throw
      constexpr float CallAfter    = 0.5f;   // s held, the hand empty

      const float u = VrGameUnitsPerMetre;
      bool grip = state == VrGameStateKind::InGame && input.actions.isPressed(VrAction::Grab);
      bool pressed  = grip && !m_rightGripWas;
      bool released = !grip && m_rightGripWas;
      m_rightGripWas = grip;
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
      VrGameCameraPose hand = right.isActive ? handInGame(right) : VrGameCameraPose { };

      // The hand's speed, a little smoothed
      if (right.isActive && m_hasRightHandWas && dt > 1e-4f)
        m_rightHandSpeed = m_rightHandSpeed * 0.4f + (hand.position - m_rightHandWas) * (0.6f / dt);

      m_rightHandWas    = hand.position;
      m_hasRightHandWas = right.isActive;

      float heldFor = m_rightGripFor;
      m_rightGripFor = grip ? m_rightGripFor + dt : 0.0f;

      if (!grip)
        m_knifeCalled = false;

      int32_t type = -1;
      const uint8_t* form = VrWeaponDrawn::equippedWeapon(type);
      const VrBlade* blade = m_weaponHand ? m_weaponHand->blade() : nullptr;
      uintptr_t actor = 0, bone = 0;
      bool bladeIn = blade && vrNpcTouchBladeIn(actor, bone);
      VrGameTransform weaponWorld;
      float weaponScale = 1.0f;
      VrVector3 at;

      if (pressed && right.isActive) {
        if (vrKnifeStuck() && vrKnifeStuckAt(at)) {
          if (vrLength(hand.position - at) < 0.15f * u)
            vrKnifeStuckTake(hand);
        } else if (form && bladeIn && vrMeleeKeepWornOnHand(type, "the right grip pressed")) {
          // 06/12 (d3d9.vrMeleeWornStaysOnHand): a claw / gauntlet is worn, never left in him: its nails let go of him
          vrNpcTouchLetBladeGo();
        } else if (form && bladeIn && m_weaponHand->drawnWeaponWorld(hand, weaponWorld, weaponScale)) {
          vrKnifeStuckLeave(actor, bone, weaponWorld, weaponScale, form);
          vrKnifeHeldAs(hand, weaponWorld);
          vrNpcTouchLetBladeGo();
        }
      }

      // 02/11 (user, Hard Bullet: the weapon held while the grip is squeezed; its blades stick until pulled out): the
      // grip let go with the blade in him, it stays in the wound
      if (released && right.isActive && m_gripHoldArmed && form && bladeIn && !vrKnifeStuck()
       && !vrMeleeKeepWornOnHand(type, "the right grip let go")
       && m_weaponHand->drawnWeaponWorld(hand, weaponWorld, weaponScale)) {
        vrKnifeStuckLeave(actor, bone, weaponWorld, weaponScale, form);
        vrKnifeHeldAs(hand, weaponWorld);
        vrNpcTouchLetBladeGo();
        Logger::info("VR: Grip hold: the grip let go with the blade in him, it stays in the wound");
      }

      // 28/10 (user: easier to hit the place I want): the controller's aim, and the body's part nearest it
      constexpr float AssistAngle = 0.122f;  // 7 degrees
      constexpr float AssistRange = 25.0f;   // m
      VrGameCameraPose aimPose = right.isActive
        ? vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, right.aimPose), u) : VrGameCameraPose { };
      VrVector3 aimWay = aimPose.forward * (1.0f / std::max(vrLength(aimPose.forward), 1e-4f));
      // 31/10: a hand-to-hand weapon (knuckles, a claw: its "blade" the fist's) is not thrown
      bool throwable = form && blade && type != 0;
      bool aiming = grip && right.isActive && heldFor >= GripFirst && throwable && !bladeIn && !vrKnifeStuck();
      // 28/10 (user: drawing the hand back loses the aim; as V.A.T.S.: point, mark, throw): the point marked while the
      // hand is still (under 1.5 m/s) follows the laser; the swing begun, it stays where it was marked, on its bone
      VrVector3 locked;
      bool hasLock = false;

      auto boneRotation = [] (uintptr_t bone) {
        VrGameRotation r;
        std::memcpy(&r, reinterpret_cast<const void*>(bone + VrGame::ObjectWorldRotation), sizeof(r));
        return r;
      };
      auto bonePosition = [] (uintptr_t bone) {
        VrVector3 p;
        std::memcpy(&p, reinterpret_cast<const void*>(bone + VrGame::ObjectWorldTranslation), sizeof(p));
        return p;
      };

      if (!grip && !released)
        m_throwMarkBone = 0;

      if (aiming && vrLength(m_rightHandSpeed) < 1.5f * u) {
        uintptr_t bone = 0;

        if (vrNpcTouchAimAssist(aimPose.position, aimWay, AssistAngle, AssistRange, locked, bone) && bone) {
          m_throwMarkBone = bone;
          m_throwMarkIn   = vrTranspose(boneRotation(bone)) * (locked - bonePosition(bone));
        }
      }

      if (m_throwMarkBone && VrGameMemory::readable(m_throwMarkBone, 0xA0)) {
        locked  = bonePosition(m_throwMarkBone) + boneRotation(m_throwMarkBone) * m_throwMarkIn;
        hasLock = true;

        // Its speed, a little smoothed (the NPC walking)
        if (m_hasThrowMarkWas && dt > 1e-4f)
          m_throwMarkSpeed = m_throwMarkSpeed * 0.7f + (locked - m_throwMarkWas) * (0.3f / dt);

        m_throwMarkWas    = locked;
        m_hasThrowMarkWas = true;
      } else {
        m_throwMarkBone   = 0;
        m_hasThrowMarkWas = false;
        m_throwMarkSpeed  = { };
      }

      // 28/10 (user: held longer, more force): charged from 0.3 s held, full at 1.8 s
      constexpr float ChargeFrom = 0.3f;
      constexpr float ChargeFull = 1.8f;
      float charge = std::clamp((std::max(heldFor, m_rightGripFor) - ChargeFrom) / (ChargeFull - ChargeFrom), 0.0f, 1.0f);
      m_throwCharge = aiming ? charge : -1.0f;

      // Meanwhile a laser from the controller to the point marked (where it points, none marked)
      if (aiming) {
        VrPointerSubmission laser;
        laser.origin = right.aimPose;
        // 31/10 (user: the line to throw longer): as far as a part can be locked on
        laser.length = AssistRange;
        laser.active = hasLock;

        if (hasLock) {
          VrVector3 target = vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, locked, u));
          laser.origin.orientation = vrComputePanelPoseTowards(right.aimPose, target, 1.0f, 1.55f).orientation;
          laser.length = vrLength(target - right.aimPose.position);
        }

        m_backend.showPointer(VrHand::Right, laser);
        m_throwLaser = true;
      } else if (m_throwLaser) {
        m_backend.hidePointer(VrHand::Right);
        m_throwLaser = false;
      }

      // Thrown: held, then let go of in a swing
      float speed = vrLength(m_rightHandSpeed) / u;

      if (released && right.isActive && heldFor >= GripFirst && throwable && !bladeIn && !vrKnifeStuck()
       && speed >= ThrowSpeed && m_weaponHand->drawnWeaponWorld(hand, weaponWorld, weaponScale)) {
        VrSegment world = vrBladeInWorld(hand, *blade);
        // 28/10 (user: it must always go straight from the hand, the controller): along the hand's forward, as fast as
        // the swing (8 m/s at least)
        float throwSpeed = std::min(std::max(vrLength(m_rightHandSpeed) * ThrowBoost, SlowestThrow * u), FastestThrow * u)
          * (1.0f + 0.5f * charge);
        VrVector3 forward = aimWay;

        // At the part locked on: from the blade's tip, a little higher by gravity's drop on the way (1.5 m/s2)
        if (hasLock) {
          // 28/10 (user: an NPC walking): where the point marked will be when the knife gets there
          VrVector3 ahead = locked;

          for (uint32_t pass = 0; pass < 2; pass++)
            ahead = locked + m_throwMarkSpeed * (vrLength(ahead - world.b) / throwSpeed);

          VrVector3 to = ahead - world.b;
          float flight = vrLength(to) / throwSpeed;
          to.z += 0.5f * 1.5f * u * flight * flight;
          forward = to * (1.0f / std::max(vrLength(to), 1e-4f));
          Logger::info(str::format("VR: The throw is aimed at the body part locked on, ", vrLength(locked - world.b) / u, " m away"));
        }

        VrVector3 velocity = forward * throwSpeed;
        float thrown = vrLength(velocity) / u;

        if (thrown > FastestThrow)
          velocity = velocity * (FastestThrow / thrown);

        vrKnifeSetTarget(hasLock ? m_throwMarkBone : 0);
        vrKnifeThrow(weaponWorld, weaponScale, form, world.a, world.b, velocity, charge);
        vrKnifeHeldAs(hand, weaponWorld);
        m_backend.applyHaptic(VrHand::Right, 0.6f, 40'000'000);
      }

      // Called back: the hand empty, the grip held
      // 31/10 (user: calling the knife back no longer works): the bare fist has a blade since 30/10 (its punches):
      // the hand is empty with no weapon in it, not with no blade
      if (grip && right.isActive && (!form || !blade) && vrKnifeStuck() && heldFor >= CallAfter && !m_knifeCalled) {
        m_knifeCalled = true;
        vrKnifeCallBack(hand.position);
        m_backend.applyHaptic(VrHand::Right, 0.4f, 30'000'000);
      }

      vrHitchMark("knife: before its stuck update");
      vrKnifeStuckUpdate(dt, right.isActive ? &hand : nullptr);
    }
    endHandProbe(state);
    g_sections.mark(1);
    beginBlockProbe("the hand block done");   // 05/12 (perf-0512): the checkpoints of 'body'

    // 21/11: in the helicopters' third-person view the body is posed as from its seat (the camera given back after)
    struct HeliChaseSwap {
      VrGameCameraPose& pose;
      VrGameCameraPose  kept;
      bool              on;
      HeliChaseSwap(VrGameCameraPose& p, const VrGameCameraPose& seat, bool swap) : pose(p), kept(p), on(swap) { if (on) pose = seat; }
      ~HeliChaseSwap() { restore(); }
      void restore() { if (on) pose = kept; on = false; }
    } heliChaseSwap(m_gameCameraPose, m_heliChaseOn ? m_heliSeatPose : m_warthogChaseOn ? m_warthogSeatPose : m_planeChaseSeatPose,
                    m_heliChaseOn || m_planeChaseOn || m_warthogChaseOn);   // 22/11: the airplanes' chase view too; 29/11: the Warthog's

    // 26/10 (user: the body IK): the player's own body under the headset, out of the Titan and the aircraft
    if (m_hasReference && m_hasHeadPose) {
      VrGameCameraPose eyes = vrComputeEyeCameraPose(m_gameCameraPose,
        vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
      // Stage 2: its arms reach the first-person hands
      // 26/10: the controllers themselves, put in the game's world as the eyes are (the wrist behind the grip)
      VrBodyHands hands;
      // 13/11 (d3d9.vrTitanPilotBody; user: "the same as in the Vertibird"): seated in the Titan the body is the Vertibird's,
      // its arms shrunk as there (the first-person arms, hands and Pip-Boy reach the controllers: one set, no duplicates)
      const bool titanSeat = vrTitanPilotBodyOn();
      // 29/11 stage 16 (d3d9.vrWarthogThirdArms; user: 'terceira pessoa ele fica sem braco'): in our Warthog third person the first-person
      // arms are hidden (stage 9) and with d3d9.vrArms the body got no hands = no arms at all: there the seated body's own arms reach the
      // controllers about the seat (the camera is the seat's here, HeliChaseSwap), a hand on the wheel's rim where it is pinned
      const bool warthogArms = m_warthogChaseOn && vrWarthogThirdBody() && vrWarthogThirdArms() && state == VrGameStateKind::InGame;
      static bool warthogArmsWas = false;

      if (warthogArms != warthogArmsWas) {
        warthogArmsWas = warthogArms;
        Logger::info(warthogArms ? "VR: Warthog arms: third person: the seated body's own arms reach the hands (d3d9.vrWarthogThirdArms)"
                                 : "VR: Warthog arms: the body's arms as before (no third person in the Warthog)");
      }

      for (uint32_t i = 0; i < 2; i++) {
        const VrControllerState& controller = input.controllers[i];

        // 26/10: the first-person arms reach the hands themselves (d3d9.vrArms): the body below has no arms
        if (!controller.isActive || (vrArmIkEnabled() && !warthogArms))
          continue;

        VrGameCameraPose grip = vrComputeEyeCameraPose(m_gameCameraPose,
          vrComputeEyeInReference(m_reference, controller.gripPose), VrGameUnitsPerMetre);
        hands.has[i]      = true;
        hands.position[i] = grip.position - grip.forward * (BodyWristBehindGrip * VrGameUnitsPerMetre);

        // 26/10: exactly where (and turned as) the layer puts its own hand about the controller; the right hand is
        // the body's own (shown), the left the layer's Pip-Boy glove (the body's forearm reaches its wrist)
        // 26/10 (one model): the body's own hands, where (and turned as) the layer puts a hand about its controller
        VrGameTransform target;
        VrVector3 pinAt;

        if (warthogArms) {
          if (vrWarthogHandPin(i, pinAt))
            hands.position[i] = pinAt;
        } else if (m_weaponHand && m_weaponHand->bodyHandTarget(i, target)) {
          hands.position[i] = target.translate;
          hands.rotation[i] = target.rotate;
          hands.turned[i]   = true;
        }

        hands.shown[i] = true;
      }

      // stage 20: where our third-person arms are sent, every 1 s (the 21/22 prints: stretched over the gun)
      if (warthogArms) {
        static auto armsSaid = std::chrono::steady_clock::now();
        auto armsNow = std::chrono::steady_clock::now();

        if (std::chrono::duration<float>(armsNow - armsSaid).count() >= 1.0f) {
          armsSaid = armsNow;
          VrVector3 pinL, pinR;
          bool pl = vrWarthogHandPin(0, pinL), pr = vrWarthogHandPin(1, pinR);
          const float cmu = 100.0f / VrGameUnitsPerMetre;
          Logger::info(str::format("VR: Warthog arms: targets from the eyes' base (cm): L ", hands.has[0] ? str::format(int(vrLength(hands.position[0] - m_gameCameraPose.position) * cmu),
            pl ? " (on the handle)" : " (the controller)") : std::string("none"), ", R ", hands.has[1] ? str::format(int(vrLength(hands.position[1] - m_gameCameraPose.position) * cmu),
            pr ? " (on the handle)" : " (the controller)") : std::string("none")));
        }
      }

      // 09/11 (user, co-op: "each one seeing the other's hand moving"): the headset and the controllers, for the other
      // players' FNVVR (whatever draws our own arms here)
      {
        VrRemotePose own;
        own.eyes = eyes.position;
        own.look = eyes.forward;
        own.up   = eyes.up;

        for (uint32_t i = 0; i < 2; i++) {
          const VrControllerState& controller = input.controllers[i];

          if (!controller.isActive)
            continue;

          VrGameCameraPose grip = vrComputeEyeCameraPose(m_gameCameraPose,
            vrComputeEyeInReference(m_reference, controller.gripPose), VrGameUnitsPerMetre);
          own.has[i]  = true;
          own.hand[i] = grip.position - grip.forward * (BodyWristBehindGrip * VrGameUnitsPerMetre);
          VrGameTransform target;

          if (m_weaponHand && m_weaponHand->bodyHandTarget(i, target)) {
            own.hand[i]   = target.translate;
            own.turn[i]   = target.rotate;
            own.turned[i] = true;
          }
        }

        // 10/11: where the gun in the hand points, for his copy of our shots
        own.aim = m_weaponHand && m_weaponHand->shareAim(own.muzzle, own.aimWay);

        // 10/11: the fingers
        for (uint32_t i = 0; i < 2; i++)
          own.curled[i] = own.has[i] && m_weaponHand && m_weaponHand->shareCurls(i, own.curls[i]);

        // 10/11 (user: "if he holds it with both hands, show it"): the gun in the hand as it is drawn (not put away)
        own.weapon = own.turned[1] && m_weaponHand && !(m_weaponDrawn && m_weaponDrawn->playerHolstered())
                  && m_weaponHand->shareWeapon(own.weaponTurn, own.weaponAt, own.twoHanded);

        // 17/11 (user: "see my friend perfectly"): the gun in the LEFT hand is not the right wrist's: sent as a model in the left wrist's frame, his game's own
        // gun (in his right hand) left out; the right hand then stays free
        {
          VrGameRotation leftWorld;
          VrVector3 leftAt;
          std::string leftPath;

          if (m_weaponHand && own.has[0] && own.turned[0] && !(m_weaponDrawn && m_weaponDrawn->playerHolstered())
           && m_weaponHand->shareLeftWeapon(leftWorld, leftAt, leftPath)) {
            VrGameRotation back = vrTranspose(own.turn[0]);
            own.propKind = 1;
            own.propHand = 0;
            own.propTurn = back * leftWorld;
            own.propAt   = back * (leftAt - own.hand[0]);
            std::memset(own.propPath, 0, sizeof(own.propPath));
            std::memcpy(own.propPath, leftPath.c_str(), std::min(leftPath.size(), sizeof(own.propPath) - 1));
            own.weapon = false;
            own.twoHanded = false;
            own.leftOnGun = false;
          }
        }

        // 17/11 (user: "see my friend perfectly"): the item pulled to eat / drink / use (Filthy Casual's), a model copy in that hand's frame: the hand's motion to the
        // mouth or the neck is the hand's own
        if (own.propKind == 0) {
          uint32_t itemHand = 0;
          std::string itemPath;
          VrGameRotation itemWorld;
          VrVector3 itemAt;

          if (vrFilthySnacksShare(itemHand, itemPath, itemWorld, itemAt) && itemHand < 2 && own.has[itemHand] && own.turned[itemHand]) {
            VrGameRotation back = vrTranspose(own.turn[itemHand]);
            own.propKind = 2;
            own.propHand = uint8_t(itemHand);
            own.propPart = 0;
            own.propTurn = back * itemWorld;
            own.propAt   = back * (itemAt - own.hand[itemHand]);
            std::memset(own.propPath, 0, sizeof(own.propPath));
            std::memcpy(own.propPath, itemPath.c_str(), std::min(itemPath.size(), sizeof(own.propPath) - 1));
          }
        }

        // 17/11 (user: the Stimpak at the neck seen by the other player): the syringe held for the neck's stab, a model copy of the game's Stempax "Stimpak" in that hand's
        // frame (its push at the neck is in its place)
        if (own.propKind == 0 && m_weaponHand) {
          uint32_t stimHand = 0;
          uint16_t stimPart = 0;
          std::string stimPath;
          VrGameRotation stimWorld;
          VrVector3 stimAt;

          if (m_weaponHand->shareStimpak(stimWorld, stimAt, stimPath, stimPart, stimHand) && stimHand < 2 && own.has[stimHand] && own.turned[stimHand]) {
            VrGameRotation back = vrTranspose(own.turn[stimHand]);
            own.propKind = 2;
            own.propHand = uint8_t(stimHand);
            own.propPart = stimPart;
            own.propTurn = back * stimWorld;
            own.propAt   = back * (stimAt - own.hand[stimHand]);
            std::memset(own.propPath, 0, sizeof(own.propPath));
            std::memcpy(own.propPath, stimPath.c_str(), std::min(stimPath.size(), sizeof(own.propPath) - 1));
          }
        }

        // 17/11 (user: "see my friend perfectly"): the magazine in the hand during a hand reload, a model copy of the part in that hand's frame
        if (own.propKind == 0 && m_weaponHand) {
          VrGameRotation magWorld;
          VrVector3 magAt;
          std::string magPath;
          uint16_t magPart = 0;
          uint32_t magHand = 0;

          if (m_weaponHand->shareMagazine(magWorld, magAt, magPath, magPart, magHand) && magHand < 2 && own.has[magHand] && own.turned[magHand]) {
            VrGameRotation back = vrTranspose(own.turn[magHand]);
            own.propKind = 3;
            own.propHand = uint8_t(magHand);
            own.propPart = magPart;
            own.propTurn = back * magWorld;
            own.propAt   = back * (magAt - own.hand[magHand]);
            std::memset(own.propPath, 0, sizeof(own.propPath));
            std::memcpy(own.propPath, magPath.c_str(), std::min(magPath.size(), sizeof(own.propPath) - 1));
          }
        }

        // 10/11 (user: "he does not hold it with both hands right"): the left hand as drawn on the gun
        own.leftOnGun = own.weapon && own.twoHanded && m_weaponHand->shareLeftOnGun(own.leftGunTurn, own.leftGunAt);

        // 17/11 (user, co-op / PvP: the other player sees our second gun): its form, its hand and its model's frame in that hand's sent pose
        {
          uint32_t offHand = 0, offForm = 0;
          int32_t offRounds = 0;
          VrGameRotation offWorld;
          VrVector3 offAt;

          if (vrOffhandShare(offHand, offForm, offRounds, offWorld, offAt) && offHand < 2 && own.has[offHand] && own.turned[offHand]) {
            VrGameRotation back = vrTranspose(own.turn[offHand]);
            own.offhand   = true;
            own.offHand   = uint8_t(offHand);
            own.offForm   = offForm;
            own.offRounds = int16_t(std::clamp(offRounds, 0, 32000));
            own.offTurn   = back * offWorld;
            own.offAt     = back * (offAt - own.hand[offHand]);
          }
        }

        // 10/11 (user: "hold my friend too, pull him"): the grips of free hands
        if (input.hasActions) {
          own.gripped[0] = own.has[0] && !own.twoHanded && input.actions.isPressed(VrAction::TwoHandGrip);
          own.gripped[1] = own.has[1] && !own.weapon && input.actions.isPressed(VrAction::Grab);
        }

        // 10/11 (user: "walking in the cabin"): riding, the left stick walks us in his cabin
        if (vrNetRiding() && input.hasActions)
          vrNetRideMove(input.actions.move.x, input.actions.move.y, eyes.forward, dt);

        // 11/11 (user: "raise him without clicking the keyboard"): the VR A held counts for the co-op's revive
        vrNetReviveInput(input.hasActions && input.actions.isPressed(VrAction::Activate));

        // 10/11: flying the Vertibird too (our seated body, sent in its frame)
        // 10/11 (the review: the Pip-Boy open dropped our pose, his copy of us snapped to the game's stance): with it too
        // 10/11 (the audit): not under the bullet time's cinema camera (the eyes are its)
        // 11/11 (user: "my friend opens the Pip-Boy, his hand turns over, in a fist"): with the Pip-Boy open the hands are
        // sent open, and the left wrist (the Pip-Boy's) turned as the other game's own arm holds it, not as our controller
        // 11/11 (user, MODWVR's prints: "the others look at their Pip-Boy right"): the wrist follows the controller again
        // (his arm raised and turned as he really holds it, as MODWVR's tracked pose); only the fingers are sent open
        // 11/11 (user, a print: "fingers splayed, as if covering his eyes"): not sent, his copy's fingers were the game's
        // unposed ones; sent relaxed now (never a fist), the right index out (it points at the screen)
        own.pipBoy = state == VrGameStateKind::PipBoy;

        // 12/11 (user: "with the Pip-Boy open, my friend must see the moves we make"): the fingers as the controllers really
        // read them (closed at most 70 %: never a fist); the fixed relaxed and pointing ones only for a hand not read
        if (own.pipBoy) {
          static const VrFingerCurls Relaxed  = { 0.15f, 0.2f, 0.25f, 0.3f, 0.35f };
          static const VrFingerCurls Pointing = { 0.45f, 0.05f, 0.7f, 0.75f, 0.8f };
          static int saidTracked = -1;
          int tracked = 0;

          for (uint32_t i = 0; i < 2; i++) {
            if (own.curled[i]) {
              tracked |= 1 << i;

              for (uint32_t f = 0; f < VrFingerCount; f++)
                own.curls[i][f] = std::min(own.curls[i][f], 0.7f);
            } else {
              own.curls[i] = i ? Pointing : Relaxed;
            }

            own.curled[i] = own.has[i];
          }

          if (tracked != saidTracked) {
            saidTracked = tracked;
            Logger::info(str::format("VR: Net: our Pip-Boy open: the fingers sent to the others: left ", (tracked & 1) ? "as read (at most 70 % closed)" : "relaxed (not read)",
              ", right ", (tracked & 2) ? "as read (at most 70 % closed)" : "pointing (not read)"));
          }
        }

        vrNetSetOwnPose((state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy) && !vrTitanModeActive() && !m_bulletCinema
          && (!vrAircraftPiloting() || m_aircraft.kind() == VrAircraft::Kind::Vertibird || vrNetPlanePoseReady()), own);   // 22/11: his body in our airplane (co-op)
      }

      if (!m_loggedBodyHands && (hands.has[0] || hands.has[1])) {
        m_loggedBodyHands = true;
        Logger::info(str::format("VR: Body: its arms reach the controllers, the left one ",
          vrLength(hands.position[0] - eyes.position) / VrGameUnitsPerMetre, " m from the eyes, the right one ",
          vrLength(hands.position[1] - eyes.position) / VrGameUnitsPerMetre, " m"));
      }

      // 26/10: where everything is, the same frame (every 5 s)
      m_bodyDiagWait -= dt;
      uintptr_t player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

      // 10/11: the eyes over the feet, for lying down in any crouch mode (VrSneak)
      // 18/11 (test of 3ac6: "crouched, lying, in the third person I go under the ground"; the log: "the eyes -33.88 m over the feet",
      // culling 33 m off the game's camera, the first person's eyes 28 m under the feet after it): VrSneak lowers the view while lying by
      // the eyes' height it measured here, its own lowering counted back in; in the power armour's third person the eyes are the third
      // camera's, which the lowering never moves, so the lowering grew 1.5 m a second without end. There the height is given as the lying
      // one: the lowering holds (back in the first person it settles from where it was)
      if (player && state == VrGameStateKind::InGame && VrGameMemory::readable(player + VrGame::RefLocation, 12)) {
        if (vrPowerArmorThirdActive())
          m_controls.setEyesAbove(vrOptionsLieEyeHeight());
        else
          m_controls.setEyesAbove((eyes.position.z - reinterpret_cast<const VrVector3*>(player + VrGame::RefLocation)->z) / VrGameUnitsPerMetre);
      }

      // 12/11 (user, the jerk when the Pip-Boy opens; the open diag: the eyes jump ~8 cm from the root ~280 ms after the open in one
      // frame): for ~0.6 s after each of the first 3 openings, every frame, the game's raw camera, the root (the player's place),
      // the headset and the base pose (cm, from the root), and the one-frame step of the camera from the root; one line per
      // opening with the biggest step and when. Only logs: the camera is NOT held (the forearm's roll assist is what was
      // found and switched off; this says whether a step is left)
      {
        static bool pipWasOpen = false, pipSummed = true, pipHasPrev = false;
        static uint32_t pipOpens = 0;
        static std::chrono::steady_clock::time_point pipT0;
        static VrVector3 pipPrev = { };
        static float pipMaxStep = 0.0f, pipMaxAt = 0.0f;
        static uint32_t pipCloses = 0;
        static bool pipCloseLog = false;
        static std::chrono::steady_clock::time_point pipClosedAt;
        bool pipOpen = state == VrGameStateKind::PipBoy || m_pipBoyControl.state() == VrPipBoyState::Open;
        auto pipNow = std::chrono::steady_clock::now();

        if (pipOpen && !pipWasOpen) {
          pipOpens++;
          pipT0 = pipNow;
          pipSummed = false;
          pipMaxStep = 0.0f;
          pipMaxAt = 0.0f;
        }

        // 12/11 (user: "when it closes ... it still does some animation"): the close side, every frame for 1.5 s after each of the
        // first 6 closings: the raw game camera and the one the hold sees (head look off) from the root, where it is held,
        // how far off, the hold's blend and phase, and the body's shift under the eyes (cm)
        if (!pipOpen && pipWasOpen) {
          pipCloses++;
          pipClosedAt = pipNow;
          pipCloseLog = true;
        }

        pipWasOpen = pipOpen;

        if (pipCloseLog && player && VrGameMemory::readable(player + VrGame::RefLocation, 12)) {
          float sinceClose = std::chrono::duration<float>(pipNow - pipClosedAt).count();

          if (pipOpen || sinceClose > 1.5f || pipCloses > 6) {
            pipCloseLog = false;
          } else {
            const VrVector3 root = *reinterpret_cast<const VrVector3*>(player + VrGame::RefLocation);
            const VrVector3 raw  = VrVector3 { m_gameCamera.translation[0], m_gameCamera.translation[1], m_gameCamera.translation[2] } - root;
            auto cmv = [] (float v) { return int(v * 10.0f * 100.0f / VrGameUnitsPerMetre + (v >= 0.0f ? 0.5f : -0.5f)) / 10.0f; };
            static const char* const phases[] = { "idle", "open", "after", "fading" };
            if (g_vrPipBoyFrameDiag) Logger::info(str::format("VR: Pip-Boy close camera diag +", int(sinceClose * 1000.0f), " ms: raw camera ", cmv(raw.x), " ", cmv(raw.y), " ", cmv(raw.z),
              " cm from the root; seen by the hold (heading axes: right, ahead, up) ", cmv(g_pipRelNow.x), " ", cmv(g_pipRelNow.y), " ", cmv(g_pipRelNow.z), "; held at ",
              cmv(g_pipHeldRel.x), " ", cmv(g_pipHeldRel.y), " ", cmv(g_pipHeldRel.z), "; off by ", cmv(vrLength(g_pipRelNow - g_pipHeldRel)),
              " cm; phase ", phases[int(g_pipHoldPhase)], ", blend ", g_pipHoldWeight, ", applied ", g_pipHoldCm, " cm; body shift ", vrBodyShiftCm(), " cm"));
          }
        }

        if (player && VrGameMemory::readable(player + VrGame::RefLocation, 12)) {
          const VrVector3 root = *reinterpret_cast<const VrVector3*>(player + VrGame::RefLocation);
          const VrVector3 cam  = { m_gameCamera.translation[0], m_gameCamera.translation[1], m_gameCamera.translation[2] };
          const VrVector3 rel  = cam - root;
          float step = pipHasPrev ? vrLength(rel - pipPrev) / VrGameUnitsPerMetre * 100.0f : 0.0f;
          pipPrev = rel;
          pipHasPrev = true;
          float since = std::chrono::duration<float>(pipNow - pipT0).count();

          if (pipOpens > 0 && !pipSummed) {
            if (step > pipMaxStep) {
              pipMaxStep = step;
              pipMaxAt = since;
            }

            auto cm = [] (float v) { return int(v * 10.0f * 100.0f / VrGameUnitsPerMetre + (v >= 0.0f ? 0.5f : -0.5f)) / 10.0f; };

            if (pipOpens <= 3 && since <= 0.6f)
              if (g_vrPipBoyFrameDiag) Logger::info(str::format("VR: Pip-Boy open camera diag +", int(since * 1000.0f), " ms: the game camera ", cm(rel.x), " ", cm(rel.y), " ", cm(rel.z),
                " cm from the root (root at ", int(root.x), " ", int(root.y), " ", int(root.z), "), step ", step, " cm; base pose ",
                cm(m_gameCameraPose.position.x - root.x), " ", cm(m_gameCameraPose.position.y - root.y), " ", cm(m_gameCameraPose.position.z - root.z),
                "; the headset ", int(input.headPose.position.x * 1000.0f) / 10.0f, " ", int(input.headPose.position.y * 1000.0f) / 10.0f, " ",
                int(input.headPose.position.z * 1000.0f) / 10.0f, " cm in tracking space; camera held by ", g_pipHoldCm, " cm"));

            if (since >= 0.6f) {
              pipSummed = true;
              Logger::info(str::format("VR: Pip-Boy open: game camera stepped ", pipMaxStep, " cm at +", int(pipMaxAt * 1000.0f),
                " ms (the biggest one-frame step from the root in 0.6 s, the raw camera; the pose used is held, see the camera diag lines)"));
            }
          }
        }
      }

      // 06/12 (MARK #8, log 060003: the kept hands 145-151 cm behind at 54 m/s in the jet): the player's move over the last frame, so the
      // kept hands (placed a frame before) can be read against it
      static VrVector3 s_feetLast = { };
      static float s_feetMovedCm = 0.0f;

      if (player) {
        VrVector3 feetNow;
        std::memcpy(&feetNow, reinterpret_cast<const void*>(player + VrGame::RefLocation), sizeof(feetNow));
        s_feetMovedCm = vrLength(feetNow - s_feetLast) * (100.0f / VrGameUnitsPerMetre);
        s_feetLast = feetNow;
      }

      if (m_bodyDiagWait <= 0.0f && player && state == VrGameStateKind::InGame) {
        m_bodyDiagWait = 5.0f;
        VrVector3 feet;
        std::memcpy(&feet, reinterpret_cast<const void*>(player + VrGame::RefLocation), sizeof(feet));
        VrVector3 f = { eyes.forward.x, eyes.forward.y, 0.0f };
        float fl = vrLength(f);
        f = fl > 1e-4f ? f * (1.0f / fl) : VrVector3 { 0.0f, 1.0f, 0.0f };
        VrVector3 r = { f.y, -f.x, 0.0f };
        auto at = [&] (const VrVector3& p) {
          VrVector3 d = (p - feet) * (100.0f / VrGameUnitsPerMetre);
          return str::format(int(vrDot(d, f)), " ", int(vrDot(d, r)), " ", int(d.z));
        };
        VrVector3 kept[2];
        VrGameRotation unusedTurn;
        bool has[2] = { m_weaponHand && m_weaponHand->firstPersonHand(0, kept[0], unusedTurn),
                        m_weaponHand && m_weaponHand->firstPersonHand(1, kept[1], unusedTurn) };
        VrGameCameraPose grips[2];

        for (uint32_t i = 0; i < 2; i++)
          grips[i] = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, input.controllers[i].gripPose), VrGameUnitsPerMetre);

        Logger::info(str::format("VR: Body diag (cm from the feet: forward right up): eyes ", at(eyes.position),
          " | game camera ", at(VrVector3 { m_gameCamera.translation[0], m_gameCamera.translation[1], m_gameCamera.translation[2] }), " | base pose ", at(m_gameCameraPose.position),
          " | grips L ", at(grips[0].position), " R ", at(grips[1].position),
          " | kept hands L ", has[0] ? at(kept[0]) : std::string("-"), " R ", has[1] ? at(kept[1]) : std::string("-"),
          " | the player moved ", int(s_feetMovedCm), " cm in the last frame (the kept hands are from the frame before)"));
      }

      // 29/10 (user, Quest 3: the shoulders tracked for real): the headset's body tracking, its stage turned about the
      // vertical onto the headset as OpenVR gives it, put in the game as the eyes are
      VrBodyTracked tracked;
      VrTrackedBody body;

      // 01/12 (MODWVR 1.2 "Camera Tracking"): off, the tracked body is left out (the body from the headset and the controllers)
      bool cameraTracking = vrBodyCameraTracking();
      bool bodyLocated = vrTrackedBody(body) && body.hasView && body.confidence >= 0.5f;
      {
        static uint64_t skipped = 0, used = 0, lastLog = 0;
        (bodyLocated ? (cameraTracking ? used : skipped) : skipped) += bodyLocated ? 1 : 0;
        uint64_t nowMs = GetTickCount64();

        if (nowMs - lastLog > 30000 && (used || skipped)) {
          lastLog = nowMs;
          Logger::info(str::format("VR: Body: Camera Tracking ", cameraTracking ? "on" : "off", ": tracked bodies in the last 30 s used ", used, ", left out ", skipped,
            cameraTracking ? "" : " (the body solved from the headset and the controllers)"));
          used = skipped = 0;
        }
      }

      if (cameraTracking && bodyLocated) {
        auto yaw = [] (const VrQuaternion& q) {
          VrVector3 f = vrRotate(q, VrVector3 { 0.0f, 0.0f, -1.0f });
          return std::atan2(-f.x, -f.z);
        };

        VrQuaternion turn = vrQuaternionFromAxisAngle(VrVector3 { 0.0f, 1.0f, 0.0f },
          std::remainder(yaw(m_headPose.orientation) - yaw(body.view.orientation), 6.2831853f));

        auto toGame = [&] (const VrPose& joint) {
          VrPose p;
          p.orientation = vrNormalize(turn * joint.orientation);
          p.position    = m_headPose.position + vrRotate(turn, joint.position - body.view.position);
          return vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, p), VrGameUnitsPerMetre).position;
        };

        tracked.has         = true;
        tracked.shoulder[0] = toGame(body.upperArm[0]);
        tracked.shoulder[1] = toGame(body.upperArm[1]);
        tracked.chest       = toGame(body.chest);
        tracked.hips        = toGame(body.hips);
        tracked.hasLegs     = body.hasLegs;

        for (uint32_t s = 0; s < 2 && body.hasLegs; s++) {
          tracked.legTop[s] = toGame(body.upperLeg[s]);
          tracked.knee[s]   = toGame(body.knee[s]);
          tracked.ankle[s]  = toGame(body.ankle[s]);
        }
      }

      // 28/10 (user: the Pip-Boy open, the arm out of the body; the log: the body not shown then): shown with it
      VrGameCameraPose pilotSeat;
      bool inVertibird = m_aircraft.kind() == VrAircraft::Kind::Vertibird && m_aircraft.cockpitPose(pilotSeat);

      // 21/11 (user, the Gazelle: "turning, my body moved round the helicopter"): the seat's pose is the look (the game camera's
      // turn), the cabin the helicopter's: in a small cabin the body swung round the eyes. The Gazelle's seat turned with the helicopter
      vrBodySetPilotSeatHeli(inVertibird && vrOptionsVertibirdModel() >= 8);
      vrBodySetShowHead(m_heliChaseOn || m_planeChaseOn || (m_warthogChaseOn && vrWarthogThirdBody()));   // 22/11: the airplanes' chase view too; 29/11 the Warthog's

      if (inVertibird && vrOptionsVertibirdModel() >= 8) {
        VrVector3 frameEyes, frameRight, frameForward, frameUp;

        if (m_aircraft.vertibirdFrame(frameEyes, frameRight, frameForward, frameUp)) {
          pilotSeat.right   = frameRight;
          pilotSeat.forward = frameForward;
          pilotSeat.up      = frameUp;
        }
      }
      bool onFootInside = inVertibird && m_aircraft.vertibirdInterior();
      // 10/11: riding in another player's aircraft, seated in its left seat
      // 12/11 (user: "inside the cabin, he standing and I getting up, it bugs"): standing in his cabin, the body stands on its
      // floor as the pilot's does in his own (it was posed as on foot, from our character kept 12 m beside his aircraft: its
      // feet on the land under it, taken as falling with it), stepping the way we walk in it
      VrGameCameraPose rideSeat;
      bool rideOn = !inVertibird && vrNetRideSeat(rideSeat);
      bool rideSeated = rideOn && !vrNetRideStanding();
      bool rideStanding = rideOn && vrNetRideStanding();
      VrVector3 rideWay = { };
      float rideSpeed = 0.0f;

      if (rideStanding)
        vrNetRideWalk(rideWay, rideSpeed);

      float rideFloor = rideStanding ? (rideSeat.position - rideSeat.up * ((vrVertibirdCabinStandingEyes() - vrVertibirdCabinFloor()))).z : 0.0f;

      if (rideStanding != m_rideStandingWas) {
        m_rideStandingWas = rideStanding;
        Logger::info(rideStanding ? str::format("VR: Net: riding, standing: our body stands on his cabin's floor (", (rideSeat.position.z - rideFloor) / VrGameUnitsPerMetre,
                                                " m under the eyes), not posed from our character beside his aircraft")
                                  : std::string(rideOn ? "VR: Net: riding, seated: our body in his seat" : "VR: Net: riding or standing in his cabin no more: our body as on foot"));
      }

      // 13/11 (d3d9.vrTitanPilotBody; user: "put my body like in the original Titan print"): piloting BT, seated at the cockpit's
      // eye (the eyes' base pose, after the raised height and the glide, as the cockpit is), turned with BT's heading
      VrGameCameraPose titanSeatPose;
      bool titanSeated = titanSeat && !inVertibird && !rideOn && !m_riding;

      if (titanSeated) {
        VrVector3 f = m_gameCameraPose.forward;
        f.z = 0.0f;
        float fl = vrLength(f);
        f = fl > 1e-4f ? f * (1.0f / fl) : VrVector3 { 0.0f, 1.0f, 0.0f };
        titanSeatPose.forward  = f;
        titanSeatPose.up       = VrVector3 { 0.0f, 0.0f, 1.0f };
        titanSeatPose.right    = VrVector3 { f.y, -f.x, 0.0f };
        titanSeatPose.position = m_gameCameraPose.position;
      }

      // 14/11 (Filthy Casual TTR's creature ride; user: "JÁ FAÇA"): astride the Bighorner / Deathclaw, the eyes' base its FCRideEye
      VrGameCameraPose creatureSeat;
      bool creatureSeated = !inVertibird && !rideOn && !titanSeated && vrCreatureRideSeat(creatureSeat);

      // 29/11 stage 3 (d3d9.vrWarthogSeatEyes): seated in the Halo Warthog, the body seated at its seat's eye point (the Vertibird's pose)
      VrGameCameraPose warthogSeat;
      bool warthogThird = false;
      bool warthogBody = !inVertibird && !rideOn && !titanSeated && !creatureSeated && vrWarthogSeat(warthogSeat, warthogThird);
      // 29/11 stage 5 (d3d9.vrWarthogTurretStand): at the gun the body stands on the turret's floor instead
      float warthogFloor = 0.0f;
      bool warthogStand = warthogBody && vrWarthogStanding(warthogFloor);

      if (warthogBody) {
        warthogSeat = m_warthogSeatPose;

        // 04/12 f (user on 812f: the vehicle's turn BY STEPS in first person; vr_warthog_diag.cpp vrWarthogEyeYawOffset): the eyes' base
        // may face off the vehicle (the turn smoothed, or held between steps); the body's seat keeps the VEHICLE's heading, turned about the
        // eye point (the body stays in its seat, the cabin and the body turn together under the view)
        float a = vrWarthogEyeYawOffset();

        if (std::fabs(a) > 1e-4f) {
          float c = std::cos(a), s = std::sin(a);
          auto turnYaw = [c, s] (const VrVector3& v) { return VrVector3 { v.x * c + v.y * s, v.y * c - v.x * s, v.z }; };
          warthogSeat.forward = turnYaw(warthogSeat.forward);
          warthogSeat.right   = turnYaw(warthogSeat.right);
          warthogSeat.up      = turnYaw(warthogSeat.up);
        }
      }

      if (warthogBody != m_warthogBodyWas) {
        m_warthogBodyWas = warthogBody;
        Logger::info(warthogBody ? "VR: Warthog seat: the body seated at the seat (the Vertibird's seated pose)" : "VR: Warthog seat: the body out of the seat");
      }

      vrBodySetPilotSeatTitan(titanSeated);
      // 02/12 (vr_drivables.cpp, d3d9.vrDrivablesStraddle): astride New Vegas Drivables' horses, bicycles and motorcycles too
      vrBodySetPilotSeatStraddle(creatureSeated || (warthogBody && vrDrivablesStraddle()));
      // 20/11 (user: "the seated body is missing"): in the P-51 / Bronco's cockpit (drawn as the Stearman), seated at its eyes
      VrGameCameraPose planeSeat;
      // 20/11 later (user: "the camera inside my clothes ... or leave it invisible"): d3d9.vrPlaneBody (default False) the body not drawn there
      // 22/11 (d3d9.vrPlaneChaseBody): in the P-51's chase view seated in its pilot seat too (the cockpit's eyes, this frame's roll node)
      bool planeChaseSeated = m_planeChaseOn && !inVertibird && !rideOn && !titanSeated && !creatureSeated;
      bool planeSeated = planeChaseSeated || (vrAircraftPlaneBody() && !inVertibird && !rideOn && !titanSeated && !creatureSeated && m_aircraft.cockpit()
        && m_aircraft.kind() != VrAircraft::Kind::Vertibird && m_aircraft.cockpitPose(planeSeat));

      if (planeChaseSeated)
        planeSeat = m_planeChaseSeatPose;

      if (planeSeated != m_planeSeatedWas) {
        m_planeSeatedWas = planeSeated;
        Logger::info(planeSeated ? "VR: Aircraft: the body seated in the cockpit (the pilot seat at the eyes, turned with the aircraft)"
                                 : "VR: Aircraft: the body out of the cockpit seat");
      }

      if (planeChaseSeated != m_planeChaseSeatedWas) {
        m_planeChaseSeatedWas = planeChaseSeated;
        Logger::info(planeChaseSeated
          ? str::format("VR: Aircraft: chase view: the body seated in the airplane's pilot seat, its head shown (the seat ",
                        vrLength(planeSeat.position - heliChaseSwap.kept.position) / VrGameUnitsPerMetre, " m from the chase camera; d3d9.vrPlaneChaseBody)")
          : std::string("VR: Aircraft: chase view: the body out of the airplane's pilot seat"));
      }

      vrBodySetPilotSeatPlane(planeSeated);
      vrBodySetPilotSeat(inVertibird && !onFootInside ? &pilotSeat : rideSeated ? &rideSeat : titanSeated ? &titanSeatPose
        : creatureSeated ? &creatureSeat : (warthogBody && !warthogStand) ? &warthogSeat : planeSeated ? &planeSeat : nullptr);
      vrBodySetStanding(onFootInside || rideStanding || warthogStand, onFootInside ? pilotSeat.position.z - m_aircraft.vertibirdStandingEyes()
        : warthogStand ? warthogFloor : rideFloor, onFootInside ? m_vertibirdWalkWay : rideWay, onFootInside ? m_vertibirdWalkSpeed : rideSpeed);
      vrBodySetStandingRide(!onFootInside && rideStanding);  // 14/11 (d3d9.vrNetRideStandFloor)
      vrBodySetLying(onFootInside && m_aircraft.vertibirdLying(), m_vertibirdLegsWay);
      m_vertibirdHeadForward = eyes.forward;
      m_vertibirdHeadAt = eyes.position;

      // 12/11: the heading is not led by the hands with the Pip-Boy open (or closing) or the wrist coming up to it
      vrBodySetPipBoy(state == VrGameStateKind::PipBoy || m_pipBoyControl.state() == VrPipBoyState::Open, vrPipBoyWristOpen());
      // 03/12 a (vr_drivables.cpp, d3d9.vrDrivablesExitHold): just out of a New Vegas Drivables ride, not drawn while its exit clip carries the character
      // 05/12 D (vr_own_tank.cpp, d3d9.vrOwnTankHideBody): seated in one of our tanks our body is not posed (both views); the first-person
      // arms and weapon culled by it too
      const bool tankBodyHide = vrOwnTankBodyHidden();
      const bool drvExitHold = vrDrivablesBodyHold(eyes.position, dt) || tankBodyHide;
      vrHitchMark("body: before its update");
      m_body.update((state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy)
        && (!vrTitanModeActive() || titanSeated) && (!vrAircraftPiloting() || inVertibird || planeSeated) && !m_bulletCinema && !vrNetOwnDowned() && !drvExitHold, eyes.position, eyes.forward, eyes.up, hands, dt,
        tracked.has ? &tracked : nullptr);

      // 17/11 (MODWVR 1.1.6's bone-anchored holsters): the bones the holsters follow, as posed now
      m_body.captureAnchors();
      vrHitchMark("body update, anchors");

      // 22/11 (MODWVR 1.1.7, d3d9.vrSelfHit): the body as drawn now, cast against by our own shots and blades (on foot only)
      vrSelfHitHandsSeen(hands.has[0], hands.position[0], hands.has[1], hands.position[1]);
      {
        bool palmHas[2] = { };
        VrVector3 palmWrist[2], palmGrip[2];
        VrGameRotation unusedTurn;

        for (uint32_t i = 0; i < 2; i++) {
          palmGrip[i] = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, input.controllers[i].gripPose), VrGameUnitsPerMetre).position;
          palmHas[i] = input.controllers[i].isActive && m_weaponHand && m_weaponHand->firstPersonHand(i, palmWrist[i], unusedTurn);
        }

        vrSelfHitPalms(palmHas, palmWrist, palmGrip);
      }
      vrSelfHitCaptureBody(m_body, state == VrGameStateKind::InGame && !inVertibird && !rideOn && !titanSeated && !creatureSeated
        && !planeSeated && !vrTitanModeActive() && !vrAircraftPiloting() && !m_bulletCinema && !vrParachuteThirdPerson() && !tankBodyHide, eyes,
        m_weaponHand && m_weaponHand->leftHandOnWeapon(), m_weaponHand && m_weaponHand->heldByBothHands());
      vrSelfHitOnFrame();
      vrHitchMark("self hit: hands, palms, body capture, its frame");

      // 17/11: the bones as the body is drawn now, in tracking space, as an offset from the head (this frame's camera and reference, so no frame's movement is left in it)
      {
        const float u = VrGameUnitsPerMetre;
        auto toTracking = [this, u] (const VrVector3& point) {
          return vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, point, u));
        };

        // 18/11 (holster editor vs game): a bone record's x y z are metres OF THE BODY, as MODWVR reads them (0x1021ffa0: x U, U = units per metre x the player's scale;
        // 0x102225d0 divides the result by U again) and as the editor draws them on its reference body: one of the body's metres is u x the body's world scale in the
        // game (the character's scale x VrPlayerBody's scale to the player's height), which in tracking space is that over the world's scale. Before: tracking metres,
        // so the offsets were short by the body's scale over the world's (1.01 to 1.07 in the logs: 'scaled 1.0x', 'the world 0.95')
        VrVector3 groundAt = { };
        float bodyScale = 1.0f;
        bool grounded = m_hasReference && input.isHeadTracked && m_body.groundWorld(groundAt, bodyScale);

        if (!(bodyScale > 0.2f && bodyScale < 5.0f))
          bodyScale = 1.0f;

        auto place = [&] (const VrGameRotation& boneRot, const VrVector3& boneAt, AnchorTrack& track) {
          VrVector3 origin = toTracking(boneAt);
          bool ok = std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z);
          float metres = 0.0f;

          for (uint32_t k = 0; k < 3 && ok; k++) {
            VrVector3 axisGame = { boneRot.m[0][k], boneRot.m[1][k], boneRot.m[2][k] };
            VrVector3 tip = toTracking(boneAt + axisGame * (u * bodyScale)) - origin;
            float length = vrLength(tip);
            ok = length > 1e-4f && std::isfinite(length);

            if (ok) {
              track.axis[k] = tip * (1.0f / length);
              metres += length;
            }
          }

          track.known    = ok;
          track.metre    = ok ? metres / 3.0f : 1.0f;
          track.fromHead = origin - input.headPose.position;
        };

        // 30/11 Warthog stage 26 (user: 'o que ta bugando sao os pentes das armas'): while the skeleton is away from the player or within 2 s of
        // leaving a Warthog seat, the holsters' bone anchors are kept as they were (head-relative: they go with him, never to the stray bones)
        const bool keepAnchors = vrBodySkeletonAway() || vrWarthogJustLeft();
        static bool keptWas = false;

        if (keepAnchors != keptWas) {
          keptWas = keepAnchors;
          Logger::info(keepAnchors ? "VR: Holsters: the bone anchors kept head-relative (the skeleton away / just out of the Warthog)"
                                   : "VR: Holsters: the bone anchors from the body again");
        }

        for (uint32_t a = 0; a < 10; a++) {
          AnchorTrack& track = m_anchorTrack[a];

          if (keepAnchors && track.known)
            continue;

          track.known = false;
          VrGameRotation boneRot;
          VrVector3 boneAt;

          if (!m_hasReference || !input.isHeadTracked || !m_body.anchorWorld(a, boneRot, boneAt))
            continue;

          place(boneRot, boneAt, track);
        }

        // 18/11: fnvvr\holsters8-body.json (the holster editor's "real body"): the main joints and the ground too, only while an export waits
        bool exportWaits = vrHolsters8BodyExportWanted();

        for (uint32_t j = 0; j < VrPlayerBody::JointCount; j++) {
          AnchorTrack& track = m_jointTrack[j];
          track.known = false;
          VrGameRotation boneRot;
          VrVector3 boneAt;
          float scale = 1.0f;

          if (!exportWaits || !m_hasReference || !input.isHeadTracked || !m_body.jointWorld(j, boneRot, boneAt, scale))
            continue;

          place(boneRot, boneAt, track);
          track.scale = scale;
        }

        m_groundTrack.known = exportWaits && grounded;

        if (m_groundTrack.known) {
          VrVector3 ground = toTracking(groundAt);
          m_groundTrack.known    = std::isfinite(ground.x) && std::isfinite(ground.y) && std::isfinite(ground.z);
          m_groundTrack.fromHead = ground - input.headPose.position;
          m_groundTrack.scale    = bodyScale;
        }
      }

      // 10/11: the body as we see it, for the other players' FNVVR (their copy of our character takes its pose)
      VrBodyShared shared;
      bool sharedBody = m_body.share(shared);
      vrNetSetOwnBody(sharedBody ? &shared : nullptr);
      // 29/11 stage 7 (d3d9.vrWarthogSeatFit): the seated pelvis, to fit the Warthog driver's eyes to the seat
      vrWarthogBodyPelvis(sharedBody && shared.hasPelvis, shared.pelvis, dt);
      // 11/11: lying down, these very bones (as posed now, not the game's standing animation) to the other players
      vrNetSendOwnBodyBones();

      // 03/12 (d3d9.vrMarkButton): a MARK waits: the seat, the body as posed now (between its update and restore) and the hands, from here
      if (m_markPending) {
        const float cmU = 100.0f / VrGameUnitsPerMetre;
        VrVector3 fl = { eyes.forward.x, eyes.forward.y, 0.0f };
        float fll = vrLength(fl);
        fl = fll > 1e-4f ? fl * (1.0f / fll) : VrVector3 { 0.0f, 1.0f, 0.0f };
        const VrVector3 rt = { fl.y, -fl.x, 0.0f };
        // cm from the eyes along the head's flat forward / right / up
        auto rel = [&] (const VrVector3& p) {
          VrVector3 d = (p - eyes.position) * cmU;
          return str::format(int(vrDot(d, fl)), " ", int(vrDot(d, rt)), " ", int(d.z));
        };
        auto culled = [] (uintptr_t node) -> std::string {
          if (!node || !VrGameMemory::readable(node + VrGame::ObjectFlags, 4))
            return "none";
          return (*reinterpret_cast<const uint32_t*>(node + VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? "CULLED" : "drawn";
        };

        const char* provider = titanSeated ? "Titan (seated)" : inVertibird ? (onFootInside ? "Vertibird (on foot inside)" : "Vertibird (pilot seat)")
          : rideSeated ? "co-op ride (his aircraft's seat)" : rideStanding ? "co-op ride (standing in his cabin)" : creatureSeated ? "creature ride"
          : warthogBody ? (vrOwnCarSeated() ? "own car" : vrDrivablesRiding() ? "Drivables ride" : "Warthog") : planeSeated ? (planeChaseSeated ? "aircraft (chase seat)" : "aircraft cockpit")
          : vrAircraftPiloting() ? "aircraft (no seat for the body)" : vrTitanModeActive() ? "Titan (no seat for the body)" : "none (on foot)";
        m_markLines.push_back(str::format("seat: ", provider, warthogBody ? str::format(" (", warthogThird ? "third person" : "first person", warthogStand ? ", standing at the turret" : "", ")") : std::string(),
          "; seat eyes ", warthogBody ? rel(warthogSeat.position) : creatureSeated ? rel(creatureSeat.position) : planeSeated ? rel(planeSeat.position)
            : inVertibird ? rel(pilotSeat.position) : rideOn ? rel(rideSeat.position) : std::string("-"),
          " cm from the eyes; power armour ", vrPowerArmorWornNow() ? "WORN" : "no", vrPowerArmorThirdActive() ? " (third person)" : "",
          "; parachute ", m_chuteState, vrParachuteThirdPerson() ? " (third person)" : "", "; Warthog seated ", vrWarthogSeated() ? 1 : 0, " near ", vrWarthogNear() ? 1 : 0,
          ", own car driving ", vrOwnCarDriving() ? 1 : 0, ", creature riding ", vrCreatureRiding() ? 1 : 0));

        uintptr_t fpRoot = player && VrGameMemory::readable(player + VrGame::PlayerFirstPersonRoot, 4) ? *reinterpret_cast<const uintptr_t*>(player + VrGame::PlayerFirstPersonRoot) : 0;
        uintptr_t rs = player && VrGameMemory::readable(player + 0x64, 4) ? *reinterpret_cast<const uintptr_t*>(player + 0x64) : 0;   // its render state (vr_body's RefRenderState)
        uintptr_t tpRoot = rs && VrGameMemory::readable(rs + 0x14, 4) ? *reinterpret_cast<const uintptr_t*>(rs + 0x14) : 0;
        std::string joints;
        static const char* const JointNames[2] = { "head", "neck" };

        for (uint32_t j = 0; j < 2; j++) {
          VrGameRotation r;
          VrVector3 at;
          float s = 1.0f;
          joints += str::format(", ", JointNames[j], " ", m_body.jointWorld(j, r, at, s) ? rel(at) : std::string("-"));
        }

        m_markLines.push_back(str::format("body: ", sharedBody ? "POSED" : "not posed", drvExitHold ? (tankBodyHide ? " (hidden: in our tank, d3d9.vrOwnTankHideBody)" : " (held back: Drivables exit clip)") : "",
          "; cm from the eyes (fwd right up): root ", sharedBody ? rel(shared.root) : std::string("-"), ", pelvis ", sharedBody && shared.hasPelvis ? rel(shared.pelvis) : std::string("-"),
          joints, "; legs by ", sharedBody ? vrLegSourceName(shared.legSource) : "-", ", scale ", sharedBody ? shared.scale : 0.0f,
          "; pose: seated play ", vrBodySeated() ? 1 : 0, ", pilot seat ", vrBodyInPilotSeat() ? 1 : 0, ", straddle ", (creatureSeated || (warthogBody && vrDrivablesStraddle())) ? 1 : 0,
          ", copied pose ", vrDrivablesCopyPose() ? 1 : 0, ", standing in a vehicle ", (onFootInside || rideStanding || warthogStand) ? 1 : 0, ", lying ", vrBodyLying() ? 1 : 0,
          ", skeleton away ", vrBodySkeletonAway() ? 1 : 0, ", yaw off the head ", vrBodyYawOffHead(), " deg; models: first person ", culled(fpRoot), ", third person ", culled(tpRoot),
          ", body tracking ", tracked.has ? "on" : "off"));

        for (uint32_t i = 0; i < 2; i++) {
          const VrControllerState& c = input.controllers[i];
          const char* side = i ? "right" : "left";

          if (!c.isActive) {
            m_markLines.push_back(str::format("hand ", side, ": controller NOT tracked"));
            continue;
          }

          VrGameCameraPose grip = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, c.gripPose), VrGameUnitsPerMetre);
          VrVector3 drawn, pin;
          VrGameRotation dr;
          bool hasDrawn = m_weaponHand && m_weaponHand->firstPersonHand(i, drawn, dr);
          const char* pinBy = vrOwnCarHandPin(i, pin) ? "own car's wheel" : vrDrivablesHandPin(i, pin) ? "Drivables grip" : vrWarthogHandPin(i, pin) ? "Warthog handle"
            : vrCreatureRideHandPin(i, pin) ? "creature's reins" : nullptr;
          m_markLines.push_back(str::format("hand ", side, ": controller ", int(c.gripPose.position.x * 100.0f), " ", int(c.gripPose.position.y * 100.0f), " ", int(c.gripPose.position.z * 100.0f),
            " cm (tracking space), in game ", rel(grip.position), " cm from the eyes; drawn hand ", hasDrawn ? str::format(rel(drawn), " (", int(vrLength(drawn - grip.position) * cmU), " cm from the controller)") : std::string("-"),
            "; body's hand target ", hands.has[i] ? rel(hands.position[i]) : std::string("- (the first-person arms reach it)"),
            "; pinned ", pinBy ? str::format("to the ", pinBy, " at ", rel(pin), " (", int(vrLength(pin - grip.position) * cmU), " cm from the controller)") : std::string("no")));
        }
      }
    } else {
      m_body.update(false, VrVector3 { }, VrVector3 { 0.0f, 1.0f, 0.0f }, VrVector3 { 0.0f, 0.0f, 1.0f }, VrBodyHands { }, dt);
      vrNetSetOwnPose(false, VrRemotePose { });
      vrNetSetOwnBody(nullptr);
    }

    heliChaseSwap.restore();   // 21/11: the chase camera back for the rest of the frame
    vrHitchMark("body diag lines, net own pose");
    // 07/12 (Visible Holsters' selfie view, vr_vis_holsters.cpp): the copy of the body posed as the body is now, before the eyes (nothing without a copy)
    {
      // 07/12 b: the hands you hold (where the layer puts each about its controller), for the copy's arms
      VrSelfieHands selfieHands;

      for (uint32_t i = 0; i < 2; i++)
        selfieHands.has[i] = input.controllers[i].isActive && m_weaponHand && m_weaponHand->bodyHandTarget(i, selfieHands.hand[i]);

      // 07/12 c: the weapon in your hand, as you see it
      selfieHands.weaponHas = m_weaponHand && m_weaponHand->selfieWeapon(selfieHands.weapon, selfieHands.weaponScale, selfieHands.weaponHand);

      vrVisHolstersSelfieFrame(selfieHands);
    }
    // 06/12 (vr_power_armor.cpp): the power armour's dashboard, low in front of the drawn chest (first person, worn, no menu of ours). Round 2: here,
    // after m_body.update set the drawn shoulders (before it they were always cleared by the last frame's m_body.restore: never shown)
    if (m_painter)
      vrPowerArmorDashFrame(*m_painter, m_backend, m_gameImages, state == VrGameStateKind::InGame && !(m_quickMenu && m_quickMenu->isOpen()),
        m_headPose, m_hasHeadPose, m_reference, m_hasReference, m_gameCameraPose);
    // 06/12 (vr_pa_helmet.cpp): the power armour helmet's inside, placed in the world before the eyes are drawn (centred between them)
    vrPaHelmetFrame(state, m_headPose, m_hasHeadPose, m_reference, m_hasReference, m_gameCameraPose);

    // 03/12 (d3d9.vrMarkButton): the MARK block, once the eyes' base, the body and this frame's pad are known
    writeMark(input, state);

    // 09/11: the other players' characters posed as their headsets and hands, for the eyes only
    vrNetPoseOthers(dt);
    vrHitchMark("MARK block, others posed");

    // 13/11 (co-op PvP): another player's hit on us felt in the hands, the side hit harder (vr_pvp_hits.cpp)
    {
      float amplitude[2] = { };
      int64_t ns[2] = { };

      if (vrPvpTakeHaptics(amplitude, ns)) {
        for (uint32_t h = 0; h < 2; h++)
          if (amplitude[h] > 0.0f && ns[h] > 0)
            m_backend.applyHaptic(h == 0 ? VrHand::Left : VrHand::Right, amplitude[h], ns[h]);
      }
    }

    // 12/11 (co-op): their name tags and down plates over them (where they were just posed), ours when we are down
    updateNetTags(state);
    vrHitchMark("PvP haptics, net tags");

    // 16/11 (PvP): the hit/kill markers, the death card, the teammates' outline (vr_pvp_feedback.cpp)
    if (m_pvpFeedback) {
      if (state == VrGameStateKind::InGame && m_hasHeadPose && m_hasReference) {
        VrPose reference = m_reference;
        VrGameCameraPose camera = m_gameCameraPose;
        const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
        const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
        const VrPose* aim = right.isActive ? &right.aimPose : left.isActive ? &left.aimPose : nullptr;
        // 17/11 (Capture the Flag): the hands and their grips, to take a flag
        const VrPose* hands[2] = { left.isActive ? &left.gripPose : nullptr, right.isActive ? &right.gripPose : nullptr };
        const bool flagGrips[2] = { input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip),
                                    input.hasActions && input.actions.isPressed(VrAction::Grab) };
        m_pvpFeedback->update(m_headPose, aim, [&reference, &camera] (const VrVector3& world) {
          return vrTransformPoint(reference, vrComputeGamePointInReference(camera, world, VrGameUnitsPerMetre));
        }, vrOptionsMenuEnglish(), hands, flagGrips);
      } else {
        m_pvpFeedback->hide();
      }
    }

    endBlockProbe(1, "body", state);   // 05/12 (perf-0512)
    g_sections.mark(2);
    beginBlockProbe("the body block done");   // 05/12 night (perf-0512): the checkpoints of 'Titan and aircraft controls'
    updateTitanControls(input, state, dt);
    vrHitchMark("Titan controls");
    updateAircraftControls(input, state, dt);
    vrHitchMark("aircraft controls");
    updateParachute(input, state, dt);
    vrHitchMark("parachute");
    // 10/11 (user: "remove the test follower"; the crashes in the model loader after its clean-up at a load): no longer run

    if (m_weaponHand)
      m_weaponHand->placeParachute();

    vrHitchMark("parachute model placed");   // 05/12 round 7 (perf-0512): the stretch after 'parachute' split

    if (m_weaponHand && state == VrGameStateKind::InGame) {
      m_weaponHand->updateTitanWorld(dt);
      vrHitchMark("Titan world");
      m_weaponHand->placeShotTracers();
      vrHitchMark("shot tracers");
      // 23/11 (d3d9.vrLaserLength): a laser sight's beam to what it meets, its dot
      m_weaponHand->placeLaserBeam();
      vrHitchMark("laser beam");
      // 13/11: MODWVR 1.1.4's purple balls while a place on the body is moved (VrBodySlot)
      m_weaponHand->placeSlotBalls();
      vrHitchMark("slot balls");
      // 29/11 (d3d9.vrWarthogTurretSight): the Warthog turret's red dot
      m_weaponHand->placeWarthogSight();
    }
    m_slotBallsThisFrame = m_weaponHand && state == VrGameStateKind::InGame;
    endBlockProbe(2, "Titan and aircraft controls", state);   // 05/12 night (perf-0512)
    g_sections.mark(3);
    // 07/12 (armasolta0712): no reload by the hands while the gun is loose (it is not in a hand)
    if (!vrLooseGunActive())
      updateManualReload(input, state, dt);
    g_sections.mark(7);
    updateAmmoChoice(input, state);
    g_sections.mark(8);
    updateMeleeSwing(input, state, dt);
    g_sections.mark(9);
    updateHandThrow(input, state, dt);
    g_sections.mark(10);
    updateStimpak(input, state, dt);
    g_sections.mark(11);
    updateClimb(input, state, dt);
    g_sections.mark(14);
    updatePhysicsGrab(input, state);
    updateHandPick(input, state);
    g_sections.mark(12);
    updatePipBoyGaze(input, state, dt);
    g_sections.mark(4);

    // Before the interface's tiles are updated for this frame
    D3DSURFACE_DESC targetDesc = { };
    m_gameTarget->GetDesc(&targetDesc);

    m_hudMetersPlaced = m_hudMetersAvailable
      ? m_hudMeters.place(vrComputeInterfaceSize(targetDesc.Width, targetDesc.Height).y)
      : VrHudMetersPlaced();

    // 28/10 (user: walking, the head on the blade trembles, late): drawn where the blade is now
    if (m_physicsGrab && state == VrGameStateKind::InGame)
      m_physicsGrab->poseImpaled();

    // 10/11 (the review: it ran with no grab made, the braces missing)
    if (m_physicsGrab)
      m_physicsGrab->poseHeld();

    vrKnifeStuckPose();

    // 13/11 (user, online: "piloting the Vertibird, or when he is, the map bugs: some parts disappear, invisible"): the game's
    // visibility pass (terrain, multibound groups, occlusion planes, VrCullingCamera) culled from the GAME's camera turned by
    // the head, while the eyes are drawn from the aircraft's cockpit (turned, pitched and rolled with it) or the other
    // player's seat. Far from it, that pass culls from the eyes' base of this frame, moved one frame on along its motion
    // (it runs before the next frame is drawn), with a wider margin. Near it (on foot) it stays as it was.
    {
      const float u = VrGameUnitsPerMetre;
      bool live = state != VrGameStateKind::Loading && state != VrGameStateKind::MainMenu && state != VrGameStateKind::Unknown;
      float apart = vrLength(m_gameCameraPose.position - cullLiveCamera.position) / u;
      float facing = std::clamp(vrDot(m_gameCameraPose.forward, cullLiveCamera.forward), -1.0f, 1.0f);
      float upright = std::clamp(vrDot(m_gameCameraPose.up, cullLiveCamera.up), -1.0f, 1.0f);
      float turned = std::acos(std::min(facing, upright)) * 57.29578f;
      bool was = m_cullFromEyes;
      bool away = was ? (apart > 0.75f || turned > 5.0f) : (apart > 1.5f || turned > 10.0f);
      // 04/12 b (user on cdec: "the race TRACK keeps FLICKERING"; the cdec log: seated in the hot rod, first person, the eyes' base
      // 5-10 degrees off the mod's camera, the visibility pass switched between the game's camera and the eyes' base 30 times in about
      // 3 min (lines 'VR: Culling: from the eyes' base' / 'back on the game's camera'): each switch culls terrain, multibound groups and
      // the course from another camera): in a vehicle seat (ours, the Warthog's, a Drivables ride) always from the eyes' base
      // (d3d9.vrRideCullFromEyes, vr_ride_comfort.cpp)
      if (warthogSeated && vrRideCullFromEyesInSeat())
        away = true;

      // 06/12 round 22 (perf-0512; user 060420: "the jet climbing very high, the picture starts to flicker"; 21 switches between the eyes'
      // base and the game's camera in that flight, the switching that made the race track flicker on 04/12 b): piloting our aircraft or
      // riding the other player's, always from the eyes' base too (d3d9.vrAirCullFromEyes, default True; False = the 10/5 degree switch)
      if ((vrAircraftPiloting() || vrNetRiding()) && vrRideAirCullFromEyes())
        away = true;

      bool on = g_cullFromEyes && live && away;

      VrGameCameraPose base = m_gameCameraPose;
      VrVector3 step = { 0.0f, 0.0f, 0.0f };

      if (on && was && m_hasCullPoseLast) {
        step = base.position - m_cullPoseLast.position;

        // A jump (a load, a seat changed) is not a motion
        if (vrLength(step) > 10.0f * u)
          step = VrVector3 { 0.0f, 0.0f, 0.0f };
      }

      m_cullPoseLast    = base;
      m_hasCullPoseLast = on;
      base.position     = base.position + step;
      m_cullPose        = base;
      m_cullFromEyes    = on;

      if (on != was)
        vrStatsCullFlip();   // 06/12 round 22 (perf-0512): 'VR: Stats world' cull_flips

      m_cullFromEyesLogClock += dt;
      bool periodic = on && m_cullFromEyesLogClock >= 20.0f;

      if ((on != was || periodic) && m_cullFromEyesLogs < 80) {
        m_cullFromEyesLogs++;
        m_cullFromEyesLogClock = 0.0f;
        const char* why = vrAircraftPiloting() ? "piloting an aircraft" : vrNetRiding() ? "riding the other player's aircraft"
          : m_bulletCinema ? "bullet time's camera" : m_riding ? "a ride of the eyes" : vrTitanModeActive() ? "the Titan" : "the eyes moved off";

        if (on)
          Logger::info(str::format("VR: Culling: ", was ? "still " : "", "from the eyes' base (", why, "): ", apart, " m and ", turned,
            " degrees from the game's camera, ", vrLength(step) / u / std::max(dt, 1e-3f), " m/s ahead, margin +",
            g_cullFromEyesMargin * 57.29578f, " degrees, ", m_cullFromEyesPasses, " visibility passes from it so far (d3d9.vrCullFromEyes)"));
        else
          Logger::info(str::format("VR: Culling: back on the game's camera (the eyes ", apart, " m and ", turned, " degrees from it), ",
            m_cullFromEyesPasses, " visibility passes were culled from the eyes"));
      }

      // Logged once while off by the key: the case the user may see
      if (!g_cullFromEyes && live && away && !was && m_cullFromEyesLogs < 80 && m_cullFromEyesLogClock >= 20.0f) {
        m_cullFromEyesLogs++;
        m_cullFromEyesLogClock = 0.0f;
        Logger::info(str::format("VR: Culling: the eyes ", apart, " m and ", turned, " degrees from the game's camera, culled from the game's camera (d3d9.vrCullFromEyes False)"));
      }
    }

    // 20/11 (user: the left eye dark while sighting; the test of d11debf8e059, logs-2011\luneta-limpa-1152.log: after a scope pass that only
    // CULLED, its scene not drawn, the next left eye was as dark (mean 0.067) as after a full one (0.074), after none 0.41; the lights' lit
    // geometries summed 2696 at the scope pass's end, 2201 at the next left eye's start, 2697 when no scope pass came last): what the frame's
    // LAST culling leaves is what the game's lights are rebuilt from between frames, and the scope pass's narrow view left most surfaces in
    // no light's list. d3d9.vrScopeFirst: the scope's own view drawn FIRST in the frame, before the left eye (its picture used by this
    // frame's eyes), so the frame's last culling is the right eye's, as with no scope
    auto scopePass = [&] (bool first) {
      VrGameCameraPose scopePose;
      VrGameFrustum scopeFrustum;

      if (!m_renderPasses || vrScopeFirst() != first || !vrScopeViewWanted(scopePose, scopeFrustum))
        return false;

      static bool told = false;

      if (!told) {
        told = true;
        Logger::info(first
          ? "VR: Scopes: d3d9.vrScopeFirst: the scope's own view drawn FIRST in the frame, before the left eye (its picture used by this frame's eyes): the frame's last culling stays the right eye's, as with no scope (the lights' lit geometries are rebuilt between frames from it)"
          : "VR: Scopes: d3d9.vrScopeFirst = False: the scope's own view drawn after both eyes, as before 20/11");
      }

      renderScopeView(scopePose, scopeFrustum, main);
      return true;
    };

    // 20/11 (test of 61eb82c1509c, logs-2011\luneta-primeiro.log, the scope pass right before the left eye: L1 full 0.083, L3 culling only
    // 0.065, L2 none 0.305): the scope pass's culling (its scene not even drawn) leaves state the very next pass uses and does not redo;
    // after a left eye the right eye is fine. d3d9.vrScopeHealPass: after the scope's own view, the same culling-only pass (the L3 one)
    // from the LEFT eye's camera, so the left eye follows its own culling
    if (scopePass(true) && vrScopeHealPass())
      renderHealPass(views[0], main);

    // 05/12 round 5 (perf-0512, d3d9.vrGpuEyeTimes): GPU timestamps before the left eye and after each eye (read 4 frames later)
    vrStatsGpuMark(m_device, 0);
    vrGpuPassFrameBegin(m_device);   // 10/12 (gpupass1012, d3d9.vrGpuPassTimes; measure only)

    for (uint32_t eye = 0; eye < VrEyeCount; eye++) {
      m_eyeCopied[eye] = false;
      vrGpuPassEyeBegin(eye);
      renderEye(eye, views[eye], main);
      vrGpuPassEyeEnd(eye);
      vrStatsGpuMark(m_device, eye + 1);
    }

    // 27/10 (user: the zoom's picture very poor): while an eye sights through a scope, its own view drawn for the
    // next frame, from the eyepiece along the barrel, as narrow as the zoom (d3d9.vrScopeFirst = False)
    {
      VrGpuZone gpuZone("scope_view_after_eyes", false);   // 10/12 (gpupass1012)
      scopePass(false);
    }

    // 25/11: d3d9.vrOcclusionCulling: the frame's answers age by one
    if (m_occlusion)
      m_occlusion->endFrame();

    // 26/10: the body posed for the eyes goes back as the game had it, before its own logic reads it again
    m_body.restore();
    // 09/11: the other players' characters too
    vrRemoteBodyRestore();
    // 07/11: the soft bones back as the game had them
    vrNpcJiggleRestore();

    // 27/10: whether the first-person model was placed this frame
    if (m_weaponHand)
      m_weaponHand->watchPlacement(readGameState() == VrGameStateKind::InGame);

    g_sections.mark(5);
    vrPerfMark(VrPerf::FrameAfterEyes);

    // 19/11: FSR temporal's next jitter
    vrFsr2EndFrame();

    if (m_renderPasses)
      m_renderPasses->endFrame();

    m_renderCamera.restore(m_gameCamera);
    m_gameTarget = nullptr;

    if (!m_eyeCopied[0] || !m_eyeCopied[1]) {
      if (!m_loggedFailure) {
        Logger::err("VR: The game did not reach the interface while drawing an eye, the frame is dropped");
        m_loggedFailure = true;
      }

      VrD3D9Bridge::submitEmptyFrame(m_device, m_backend, timing.predictedDisplayTime);
      return;
    }

    IDirect3DTexture9* eyes[VrEyeCount] = { m_eyeTextures[0].ptr(), m_eyeTextures[1].ptr() };

    // 27/10: the panels before the eyes: after them the queue may be locked by the hand-off's thread. Gathered, and
    // handed over together (one flush of DXVK's rendering for all)
    // 05/12 round 3 (upscaler): proof that the panels come after the host's result on the GPU (only with the external upscaler on)
    vrFsr2PanelProbe(m_device);
    const uint32_t gpuPanels = g_vrGpuPassOn ? vrGpuPassPush("panels_hud_menu", true) : ~0u;   // 10/12 (gpupass1012)
    VrD3D9Bridge::beginPanels();

    if (m_hudRendered)
      submitHud();
    else
      hideHud();

    if (m_handHudRendered)
      submitHandHud(input, dt);
    else
      hideHandHud();

    updateTitanMap(state);
    updateCabinPanel(state);
    // 02/12: another module's late menu drawn in the eyes' windows (New Vegas Drivables' F10), on its panel
    vrForeignMenuPanels(m_device, m_backend, input);

    // A menu keeps its last image for a frame where it was not drawn. The
    // console's terminal stands in front of the menu it is opened from,
    // and the runtime would draw the menu over it.
    if (m_terminal && m_terminal->showsScreen())
      hidePanel();
    else if (m_menuRendered)
      submitMenu();
    else if (m_overPipBoy)
      hidePanel();

    m_menuOverPipBoy = m_overPipBoy && m_menuRendered;
    VrD3D9Bridge::endPanels(m_device, m_backend);

    if (gpuPanels != ~0u)
      vrGpuPassPop(gpuPanels);

    const uint32_t gpuSubmit = g_vrGpuPassOn ? vrGpuPassPush("submit", true) : ~0u;   // 10/12 (gpupass1012)
    bool accepted = VrD3D9Bridge::submitStereoFrame(m_device, m_backend, eyes, views, timing.predictedDisplayTime);

    if (gpuSubmit != ~0u)
      vrGpuPassPop(gpuSubmit);

    vrStatsGpuMark(m_device, 3);   // 05/12 round 5 (perf-0512)
    vrGpuPassFrameEnd();

    // 05/12 round 5 (perf-0512; 052153's last lines: 'OpenXR: session ended', 'Exit: quit seen (flag)', then this error): a frame drawn
    // while the quit's watchdog ended the session is refused; nothing the player saw (the game quitting), so not an error then
    if (!accepted && !m_loggedFailure && vrSystemExitEnded()) {
      Logger::info("VR: Exit: the last stereo frame refused (the OpenXR session already ended for the quit; nothing shown, not an error)");
      m_loggedFailure = true;
    }

    if (!accepted && !m_loggedFailure) {
      Logger::err("VR: The backend rejected a stereo frame");
      m_loggedFailure = true;
    }

    // 12/11 (the friend's log: VK_ERROR_DEVICE_LOST six times, then stereo frames rejected, an 8-20 s freeze and the crash,
    // while the host saw the co-op's channel die): the backend rejecting every frame for over 2 s is a lost GPU device. Said
    // once. The co-op bridge has no leave call (vr_nvcoop_bridge.h), so it is not left from here, and the process is not ended
    {
      static bool rejecting = false;
      static bool said = false;
      static std::chrono::steady_clock::time_point since;
      auto now = std::chrono::steady_clock::now();

      if (accepted) {
        rejecting = false;
      } else if (!rejecting) {
        rejecting = true;
        since = now;
      } else if (!said && std::chrono::duration<float>(now - since).count() > 2.0f) {
        said = true;
        Logger::err("VR: GPU device lost: the backend has rejected every stereo frame for over 2 s (the co-op has no leave call in the bridge: "
                    "the session is not left cleanly from here)");
      }
    }

    if (m_preview)
      m_preview->present(eyes);

    // 28/10: the NPCs' bones back to the game's own turns for its next update
    vrNpcTouchRestore();

    g_sections.mark(6);
    g_sections.end();
    vrPerfMark(VrPerf::FrameEnd);
  }


  // 05/12 round 5 (perf-0512; 052153 L4915: the player's first shot 242 ms, 'Titan and aircraft controls +193.4', loadShotTracers reading
  // titan_cockpit.nif; L1895: the first in-play frame's Titan block +86.4 with 'Titan: BT model read'): both read on a main-menu frame
  void VrStereoRenderer::titanMenuPreload() {
    auto t0 = std::chrono::steady_clock::now();
    bool tracers = m_weaponHand->loadShotTracers();

    if (!tracers)
      m_weaponHand->m_shotTracersFailed = false;   // tried again at the first shot, as before

    auto t1 = std::chrono::steady_clock::now();
    int32_t titan = vrTitanFalloutLoaded();
    bool bt = false;

    if (titan == 1) {
      bt = m_weaponHand->loadTitanWorld();

      if (!bt)
        m_weaponHand->m_titanWorldFailed = false;   // tried again in play, as before
    }

    auto t2 = std::chrono::steady_clock::now();
    Logger::info(str::format("VR: Main menu warm-up: the shots' tracers ", tracers ? "read" : "NOT read (again at the first shot)", " in ",
      std::chrono::duration<double, std::milli>(t1 - t0).count(), " ms; BT's world model ",
      titan == 1 ? (bt ? "read" : "NOT read (again in play)") : titan == 0 ? "not needed (TitanFallout.esp not loaded)" : "not read (the plugin list not read yet)",
      " in ", std::chrono::duration<double, std::milli>(t2 - t1).count(), " ms (d3d9.vrTitanMenuPreload)"));
  }


  // 05/12 round 7 (perf-0512; 052225: the parachute's first opening 87.0 ms for its model, 47.9 ms for the Titan sounds' first use and the
  // wind's WAV): its model held, the Titan sounds' output opened with chute_pull read, the two wind files asked to the sound worker
  void VrStereoRenderer::parachuteMenuPreload() {
    auto t0 = std::chrono::steady_clock::now();
    bool model = vrParachuteModelPreload();
    auto t1 = std::chrono::steady_clock::now();
    vrTitanSoundsWarmup();
    auto t2 = std::chrono::steady_clock::now();
    vrAudioPreload("Data\\Sound\\fx\\CodexSkydiving\\wind_dive.wav");
    vrAudioPreload("Data\\Sound\\fx\\CodexSkydiving\\wind_canopy.wav");
    Logger::info(str::format("VR: Main menu warm-up: the parachute's model ", model ? "read and held" : "NOT read (read at its opening as before)", " in ",
      std::chrono::duration<double, std::milli>(t1 - t0).count(), " ms; the Titan sounds (chute_pull) in ", std::chrono::duration<double, std::milli>(t2 - t1).count(),
      " ms; the parachute's two wind WAVs asked to the sound worker (d3d9.vrTitanMenuPreload)"));
  }


  void VrStereoRenderer::renderPanelFrame(void* main, VrGameStateKind state) {
    // 05/12 round 5 (perf-0512): the panel frames' times (Stats mod menu_ms) and the last frame's kind (the crash record)
    vrStatsMenuFrame(state == VrGameStateKind::Loading ? "loading" : state == VrGameStateKind::MainMenu ? "main menu" : "a menu or the Pip-Boy");
    VrOptionsFile::flushPending();   // 05/12 night (perf-0512): a coalesced vr_options.ini write (menus, loads)
    // 16/11 (review A6): a load, the main menu, a panel frame (not the world): no second gun is kept (its masks and model with it)
    vrOffhandDrop("let go (a load, the main menu or the session's end: not in the world)");

    // 05/12 (perf-0512 round 2; logs 052001 L2964 / 052017 L5454: the first NPC hit of a session 177-192 ms, 'MODWVR's body map made ... its 8
    // shaders compiled' in that frame): made here, on a load or main menu frame (d3d9.vrBodyMapWarmup)
    if (g_bodyMapWarmup && (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu)) {
      vrBodyMapSetDevice(m_device);
      vrBodyMapWarmup();
    }

    // 05/12 round 4 (upscaler; perf-0512: the first frame of play took 1817 ms, FSR temporal's set-up and FSR 1's shaders in it): made here
    if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
      vrFsrWarmup(m_device);
      vrFsr2Warmup(m_device);
    }

    // 05/12 night (perf-0512): on the main menu only (the game idle, not loading), one piece a frame: the Vertibird model, the wound
    // models, then the Warthog / vehicle menu scripts one a frame
    if (state == VrGameStateKind::MainMenu) {
      g_menuWarmFrames++;

      if (g_menuWarmFrames == 30 && g_menuWarmAircraft)
        vrAircraftModelPreload();
      else if (g_menuWarmFrames == 31 && g_menuWarmWounds)
        vrSelfHitWarmup();
      else if (g_menuWarmFrames == 32 && g_menuWarmTitan && m_weaponHand)
        titanMenuPreload();   // 05/12 round 5 (perf-0512)
      else if (g_menuWarmFrames == 33 && g_menuWarmTitan)
        parachuteMenuPreload();   // 05/12 round 7 (perf-0512)
      else if (g_menuWarmFrames == 34 && g_menuWarmTitan) {
        // 06/12 round 13 (perf-0512; 060021: the snacks' 8 scripts compiled at their first use, 66 ms in our NVSE loop)
        double ms = vrFilthySnacksPrecompile();
        Logger::info(str::format("VR: Main menu warm-up: the snacks' (Filthy Casual) scripts compiled in ", ms, " ms (d3d9.vrTitanMenuPreload)"));
      } else if (g_menuWarmFrames > 34) {
        vrWarthogPrecompileMenuFrame();
        vrOwnCarPrecompileMenuFrame();   // 06/12: the own cars' / tanks' scripts, one a frame (vr_own_car.cpp)
        vrFlashlightWarmup();            // 06/12: the wrist lamp's model (it cost 36 ms at the first switch on)
        vrPaHelmetMenuPreload();         // 06/12 (perf): the chosen power armour helmet's inside (its first wear cost 320 ms)
      }
    }

    // The runtime draws the panel. The game draws one frame, which
    // onPresent copies to the panel. Waiting still paces the game to the
    // headset and provides the head pose the panel is placed with.
    VrFrameTiming timing = m_backend.waitFrame();
    VrD3D9Bridge::beginFrame(m_device, m_backend);
    m_paced = timing.paced;

    // 25/11: d3d9.vrOcclusionCulling (as upstream): the world's last answers age while it is not drawn
    if (m_occlusion)
      m_occlusion->endFrame();

    // 25/11: d3d9.vrRepeatedPassesOnce: the fades read this frame's step here too (not the last stereo frame's)
    vrRepeatedPassesBeginFrame();

    VrInputState input = m_backend.pollInput(timing.predictedDisplayTime);
    // 03/12 (d3d9.vrMarkButton): the MARK chord at the main menu and loads too (the world's lines say so)
    updateMarkChord(input, state);
    // 11/11: the co-op rooms' screen works at the main menu (its Salas Online opens it); the game's menu sees no control meanwhile
    updateLobbyScreen(input, state);
    updateTitanMapPointing(input, state);
    trackHead(input);

    float dt = frameSeconds(timing);
    m_controls.setPointersTaken((m_lobbyScreen && m_lobbyScreen->isOpen()) || vrNetChatScreenOpen() || (m_pvpScreen && m_pvpScreen->isOpen()));
    updateControls(input, state, false, dt);
    writeMark(input, state);
    // 28/10: the calibration can be made on the main menu
    updateNotice(input, dt);

    // Nothing in the world can be pointed at without the stereo view
    if (m_handPick)
      m_handPick->setRays({ });

    // Nor held
    if (m_physicsGrab) {
      for (uint32_t i = 0; i < VrHandCount; i++)
        m_physicsGrab->setHand(VrHand(i), nullptr, false, false, false, false);
    }

    if (m_npcGaze)
      m_npcGaze->setHead(nullptr);

    // 28/10: OpenComposite: black eyes with the panels drawn in them (its overlays alone are not shown, nor placed)
    if (m_backend.composesPanels() && createEyeTextures()) {
      IDirect3DTexture9* eyes[VrEyeCount] = { m_eyeTextures[0].ptr(), m_eyeTextures[1].ptr() };
      auto views = m_backend.locateViews(timing.predictedDisplayTime);
      vrComposeClearEyes(m_device, eyes);
      VrD3D9Bridge::submitStereoFrame(m_device, m_backend, eyes, views, timing.predictedDisplayTime);
    } else {
      VrD3D9Bridge::submitEmptyFrame(m_device, m_backend, timing.predictedDisplayTime);
    }

    g_originalSwap(main, nullptr);
  }


  // 03/12 (user: "a MARK button: when I see something wrong I press it"; d3d9.vrMarkButton). The chord: BOTH grips held, then Y pressed.
  // Both grips + B (asked first) was taken: driving our own car unarmed / the Warthog, both grips hold the wheel and B is the handbrake
  // (vr_own_car.cpp, vrWarthogDriveButtons), on a creature B gets off with the hands on its back, in New Vegas Drivables the left grip is
  // the handbrake. Y is read only by the VR menu (Y+B), the vehicle menu (Y+A), Drivables' X+Y radio, the own car's Y+A guard, the PvP
  // scoreboard and the pause / Wait filter (held / tapped): none of them with both grips. Y counts only pressed AFTER both grips (its first
  // frame already taken), so that Y never reaches anything (no Wait tap, no pause, no VR menu); the grips themselves are left alone
  // (they were down before, doing what they do)
  void VrStereoRenderer::updateMarkChord(VrInputState& input, VrGameStateKind state) {
    auto now = std::chrono::steady_clock::now();

    if (m_markFrameWas != std::chrono::steady_clock::time_point { }) {
      float ms = std::chrono::duration<float, std::milli>(now - m_markFrameWas).count();

      if (ms > 0.0f && ms < 5000.0f) {
        m_markFrameMs = m_markFrameMs > 0.0f ? m_markFrameMs + (ms - m_markFrameMs) * 0.05f : ms;
        m_markWorstNow = std::max(m_markWorstNow, ms);
        m_markWindow += ms * 0.001f;

        if (m_markWindow >= 2.0f) {
          m_markWorstMs  = m_markWorstNow;
          m_markWorstNow = 0.0f;
          m_markWindow   = 0.0f;
        }
      }
    }

    m_markFrameWas = now;

    // 03/12 h (vr_drivables.cpp, d3d9.vrDrivablesExitMarks): automatic blocks just after leaving a New Vegas Drivables ride (the hand stretch)
    if (g_markOn && !m_markPending && vrDrivablesExitMarkDue()) {
      m_markNo++;
      g_markCount++;
      m_markAt      = now;
      m_markPending = true;
      m_markLines.clear();
      m_markInput   = "AUTOMATIC mark (not the user's): just after leaving a New Vegas Drivables ride (d3d9.vrDrivablesExitMarks)";
    }

    if (!g_markOn || !input.hasActions) {
      m_markYWas   = false;
      m_markTaking = false;
      return;
    }

    const VrActionState& a = input.actions;
    bool gripL = a.isPressed(VrAction::TwoHandGrip) || a.isPressed(VrAction::MenuPrevious);
    bool gripR = a.isPressed(VrAction::Grab) || a.isPressed(VrAction::MenuNext);
    bool y     = a.isPressed(VrAction::PauseHold) || a.isPressed(VrAction::MenuOption);

    // 05/12 b (user: the F10 chord must work with both grips held, as he holds them in vehicles; vr_foreign_menu.cpp): with both grips held
    // Y waits up to 0.3 s before it is the MARK: the right stick's click in that window (or up to 0.3 s before Y) makes it New Vegas Drivables'
    // F10 chord and no mark is written; else the mark is written as before, its time and its controllers those of the Y press. Without the
    // chord possible (X held, not in game, the mod not loaded, d3d9.vrDrivablesMenuChord False) the MARK is at once, as before
    constexpr float MarkChordWindow = 0.3f;
    static bool markWaiting = false, markWaitAgain = false, markClickWas = false;
    static std::chrono::steady_clock::time_point markWaitAt = { }, markClickAt = { };
    static std::string markWaitInput;
    bool markX = a.isPressed(VrAction::Reload) || a.isPressed(VrAction::MenuAlternate);
    bool markClick = a.isPressed(VrAction::Vats);
    bool markClickPressed = markClick && !markClickWas;
    markClickWas = markClick;

    if (markClickPressed)
      markClickAt = now;

    auto fireMark = [&] (std::chrono::steady_clock::time_point pressAt, const std::string& inputText) {
      // one asked before and never written (its frame cut short): written now with what is known
      if (m_markPending)
        writeMark(input, state);

      m_markNo++;
      g_markCount++;
      m_markAt      = pressAt;
      m_markPending = true;
      m_markLines.clear();
      m_markInput   = inputText;

      // 'it worked': a short pulse in both hands
      m_backend.applyHaptic(VrHand::Left, 0.8f, 90'000'000);
      m_backend.applyHaptic(VrHand::Right, 0.8f, 90'000'000);
    };

    if (y && !m_markYWas && gripL && gripR) {
      m_markTaking = true;
      bool again = !(m_markNo == 0 || std::chrono::duration<float>(now - m_markAt).count() >= 1.0f);

      static const char* const ActionNames[VrActionCount] = {
        "Attack(RT)", "TwoHandGrip(LG)", "Activate(A)", "Jump(B)", "Reload(X)", "Sneak(L3)", "PauseHold(Y)", "Vats(R3)", "Pause", "Grab(RG)", "Wait",
        "Magazine(LT)", "MenuSelect(A)", "MenuBack(B)", "MenuAlternate(X)", "MenuOption(Y)", "MenuPrevious(LG)", "MenuNext(RG)", "MenuLeftTrigger", "MenuRightTrigger" };
      std::string held;

      for (uint32_t i = 0; i < VrActionCount; i++)
        if (a.isPressed(VrAction(i)))
          held += str::format(held.empty() ? "" : " ", ActionNames[i]);

      std::string inputText = str::format("the controllers at the press (raw, before FNVVR took anything): ", held, "; left stick ", a.move.x, " ", a.move.y, ", right stick ",
        a.turn.x, " ", a.turn.y, "; tracked L ", input.controllers[0].isActive ? 1 : 0, " R ", input.controllers[1].isActive ? 1 : 0, ", head ", input.isHeadTracked ? 1 : 0);
      bool chordPossible = !markX && state == VrGameStateKind::InGame && vrForeignMenuChordArmed();
      float sinceClick = markClickAt != std::chrono::steady_clock::time_point { } ? std::chrono::duration<float>(now - markClickAt).count() : 1.0e9f;

      if (chordPossible && sinceClick <= MarkChordWindow) {
        // the click came first (or in this same frame): the F10 chord, no mark
        markWaiting = false;
        vrForeignMenuChordGrips(true, markClickPressed ? "together (the same frame)" : "the click first (its own deed already ran)", sinceClick, "no MARK written");
      } else if (chordPossible) {
        markWaiting   = true;
        markWaitAgain = again;
        markWaitAt    = now;
        markWaitInput = inputText;
      } else if (!again) {
        fireMark(now, inputText);
      } else {
        Logger::info(str::format("VR: MARK button: pressed again within 1 s of mark #", m_markNo, ": not written again"));
      }
    } else if (markWaiting) {
      float waited = std::chrono::duration<float>(now - markWaitAt).count();

      if (markClickPressed && !markX && waited <= MarkChordWindow) {
        // the click within the window: the F10 chord, no mark
        markWaiting = false;
        vrForeignMenuChordGrips(true, "Y first", waited, "no MARK written");
      } else if (waited > MarkChordWindow || state != VrGameStateKind::InGame) {
        markWaiting = false;

        if (!markWaitAgain) {
          fireMark(markWaitAt, str::format(markWaitInput, "; the MARK waited ", int(waited * 1000.0f + 0.5f), " ms for the F10 chord (no right click came)"));
          vrForeignMenuChordGrips(false, "Y alone", waited, str::format("MARK #", m_markNo, " written after the wait (its time the Y press's)").c_str());
        } else {
          Logger::info(str::format("VR: MARK button: pressed again within 1 s of mark #", m_markNo, ": not written again (after waiting ",
            int(waited * 1000.0f + 0.5f), " ms for the F10 chord)"));
        }
      }
    }

    m_markYWas = y;

    if (m_markTaking) {
      if (!y) {
        m_markTaking = false;
      } else {
        input.actions.setPressed(VrAction::PauseHold, false);
        input.actions.setPressed(VrAction::MenuOption, false);
      }
    }
  }


  void VrStereoRenderer::writeMark(const VrInputState& input, VrGameStateKind state) {
    if (!m_markPending)
      return;

    m_markPending = false;
    static const auto sessionStart = std::chrono::steady_clock::now();
    const std::string p = str::format("VR: MARK #", m_markNo, ": ");
    SYSTEMTIME st = { };
    GetLocalTime(&st);
    char wall[32];
    std::snprintf(wall, sizeof(wall), "%02u:%02u:%02u.%03u", unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond), unsigned(st.wMilliseconds));
    float written = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_markAt).count();

    Logger::info(str::format("VR: ===== MARK #", m_markNo, " by the user at ", wall, " (wall clock; ",
      std::chrono::duration<float>(m_markAt - sessionStart).count(), " s after the first mark check of this session; written ", int(written * 1000.0f), " ms after the press) ====="));
    vrEyeQualityUserMark(m_markNo);   // 08/12 (eyeq0812): both eyes of the newest 3 pictures shown as PNG (read only; its own thread writes them)

    auto deg = [] (float radians) { return int(std::lround(radians * 57.29578f)); };
    auto v3  = [] (const VrVector3& v) { return str::format(int(v.x), " ", int(v.y), " ", int(v.z)); };
    auto headingOf = [] (const VrVector3& f) { return int(std::lround(std::atan2(f.x, f.y) * 57.29578f)); };

    // the game
    Logger::info(str::format(p, "game: ", VrGameState::name(state), state == VrGameStateKind::InGame ? " (in game)" : state == VrGameStateKind::Loading ? " (LOADING)"
      : state == VrGameStateKind::MainMenu ? " (main menu)" : " (a menu / the Pip-Boy)", "; VR menu ", m_quickMenu && m_quickMenu->isOpen() ? "OPEN" : "closed",
      ", bullet time ", vrBulletTimeIsActive() ? "ON" : "off", ", Titan ", vrTitanModeActive() ? "ON" : "off", ", flying ", vrAircraftPiloting() ? "YES" : "no",
      ", bullet cinema ", m_bulletCinema ? 1 : 0, ", head tracked ", m_hasHeadPose ? 1 : 0, ", view centred ", m_hasReference ? 1 : 0));

    // the player
    uintptr_t player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    VrVector3 feet = { };

    if (player && VrGameMemory::readable(player, 0x700)) {
      std::memcpy(&feet, reinterpret_cast<const void*>(player + VrGame::RefLocation), sizeof(feet));
      float heading = *reinterpret_cast<const float*>(player + VrGame::RefHeading);
      float pitch   = *reinterpret_cast<const float*>(player + VrGame::RefPitch);
      uintptr_t cell = *reinterpret_cast<const uintptr_t*>(player + 0x40);
      uint32_t cellId = cell && VrGameMemory::readable(cell + VrGame::FormId, 4) ? *reinterpret_cast<const uint32_t*>(cell + VrGame::FormId) : 0;
      const uint8_t* b = reinterpret_cast<const uint8_t*>(player);

      // the weapon: out, and which (as vr_manual_reload's playerWeaponOut and the equipped entry's form)
      bool out = false;
      std::string weapon = "none";
      uintptr_t process = *reinterpret_cast<const uintptr_t*>(player + VrGame::ActorProcess);
      uintptr_t vtable = process && VrGameMemory::readable(process, 4) ? *reinterpret_cast<const uintptr_t*>(process) : 0;

      // (the game's own calls only with the world live: not at the main menu nor in a load)
      const bool live = state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy || state == VrGameStateKind::Menu;

      if (live && vtable && VrGameMemory::readable(vtable + VrGame::ProcessWeaponInfoSlot, 4) && VrGameMemory::readable(vtable + VrGame::ProcessIsWeaponOutSlot, 4)) {
        using IsOutFn = uint32_t (__fastcall*)(uintptr_t, void*);
        using EntryFn = uintptr_t (__fastcall*)(uintptr_t, void*);
        out = (reinterpret_cast<IsOutFn>(*reinterpret_cast<const uintptr_t*>(vtable + VrGame::ProcessIsWeaponOutSlot))(process, nullptr) & 0xFF) != 0;
        uintptr_t entry = reinterpret_cast<EntryFn>(*reinterpret_cast<const uintptr_t*>(vtable + VrGame::ProcessWeaponInfoSlot))(process, nullptr);
        uintptr_t form = entry && VrGameMemory::readable(entry + VrGame::InventoryEntryForm, 4) ? *reinterpret_cast<const uintptr_t*>(entry + VrGame::InventoryEntryForm) : 0;
        const char* name = form && VrGameMemory::readable(form + VrGame::WeaponFullName, 4) ? *reinterpret_cast<const char* const*>(form + VrGame::WeaponFullName) : nullptr;
        uint32_t formId = form && VrGameMemory::readable(form + VrGame::FormId, 4) ? *reinterpret_cast<const uint32_t*>(form + VrGame::FormId) : 0;

        if (form)
          weapon = str::format("'", name && VrGameMemory::readable(uintptr_t(name), 1) ? name : "?", "' (", std::hex, formId, std::dec, ")");
      }

      Logger::info(str::format(p, "player: feet at ", v3(feet), " (units), heading ", deg(heading), " deg, pitch ", deg(pitch), " deg, cell ", std::hex, cellId, std::dec,
        "; third-person bytes +64A..+64D ", int(b[VrGame::PlayerCurrentThirdPerson]), int(b[VrGame::PlayerThirdPerson]), int(b[VrGame::PlayerWantsThirdPerson]),
        int(b[VrGame::PlayerTempThirdPerson]), " (", b[VrGame::PlayerThirdPerson] ? "THIRD person" : "first person", "); weapon ", out ? "OUT " : "away ", weapon));
    } else {
      Logger::info(str::format(p, "player: none (no player reference readable)"));
    }

    // the game's camera against our eyes
    {
      const VrVector3 cam = { m_gameCamera.translation[0], m_gameCamera.translation[1], m_gameCamera.translation[2] };
      const VrVector3 camFwd = { m_gameCamera.rotation[0], m_gameCamera.rotation[3], m_gameCamera.rotation[6] };
      const float cmU = 100.0f / VrGameUnitsPerMetre;
      std::string eyesText = "-";

      if (m_hasReference && m_hasHeadPose) {
        VrGameCameraPose eyes = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
        eyesText = str::format(v3(eyes.position), ", heading ", headingOf(eyes.forward), " deg, ", int(vrLength(eyes.position - cam) * cmU), " cm from the game's camera, ",
          int((eyes.position.z - feet.z) * cmU), " cm over the feet");
      }

      Logger::info(str::format(p, "camera: the game's at ", v3(cam), " heading ", headingOf(camFwd), " deg, ", int((cam.z - feet.z) * cmU), " cm over the feet; our eyes' base at ",
        v3(m_gameCameraPose.position), " heading ", headingOf(m_gameCameraPose.forward), " deg (", int(vrLength(m_gameCameraPose.position - cam) * cmU),
        " cm from the game's camera); the eyes at ", eyesText, "; headset ", int(m_headPose.position.x * 100.0f), " ", int(m_headPose.position.y * 100.0f), " ",
        int(m_headPose.position.z * 100.0f), " cm (tracking space); chase views: heli ", m_heliChaseOn ? 1 : 0, " plane ", m_planeChaseOn ? 1 : 0, " Warthog/car ", m_warthogChaseOn ? 1 : 0));
    }

    // what only the body block knew (the stereo frame in game)
    if (m_markLines.empty())
      Logger::info(str::format(p, "seat / body / hands: not known this frame (the body block did not run: not the stereo view, or no head pose / centred view)"));

    for (const std::string& line : m_markLines)
      Logger::info(p + line);

    m_markLines.clear();

    // the pad as handed to the game this frame, and what our actions were after FNVVR took its share
    {
      VrPadState pad;
      bool active = VrGamepadHook::controllerPad(pad);
      static const char* const PadNames[16] = { "Up", "Down", "Left", "Right", "Start", "Back", "L3", "R3", "LB", "RB", "?", "?", "A", "B", "X", "Y" };
      std::string buttons;

      for (uint32_t i = 0; i < 16; i++)
        if (pad.buttons & (1u << i))
          buttons += str::format(buttons.empty() ? "" : " ", PadNames[i]);

      std::string ours;

      for (uint32_t i = 0; i < VrActionCount; i++)
        if (input.actions.isPressed(VrAction(i)))
          ours += str::format(ours.empty() ? "" : " ", i);

      Logger::info(str::format(p, "pad to the game: ", active ? "active" : "NOT active", ", buttons ", buttons.empty() ? std::string("none") : buttons,
        " (0x", std::hex, pad.buttons, std::dec, "), LT ", int(pad.leftTrigger), " RT ", int(pad.rightTrigger), ", left stick ", pad.thumbLeftX, " ", pad.thumbLeftY,
        ", right stick ", pad.thumbRightX, " ", pad.thumbRightY, "; our actions left after FNVVR's (VrAction numbers) ", ours.empty() ? std::string("none") : ours,
        ", move ", input.actions.move.x, " ", input.actions.move.y, ", turn ", input.actions.turn.x, " ", input.actions.turn.y));
      Logger::info(p + m_markInput);
    }

    // keys FNVVR holds on the keyboard for the scripts (Titan, aircraft; Drivables' in its own lines below)
    {
      static const char* const TitanKeyNames[TitanKeyCount] = { "W", "S", "A", "D", "Shift", "Space", "Q" };
      static const char* const AircraftKeyNames[AircraftKeyCount] = { "W", "S", "A", "D", "Space", "Shift", "C", "G", "H", "F", "V" };
      std::string keys;

      for (uint32_t i = 0; i < TitanKeyCount; i++)
        if (m_titanKeys[i])
          keys += str::format(keys.empty() ? "" : ", ", "Titan ", TitanKeyNames[i]);

      for (uint32_t i = 0; i < AircraftKeyCount; i++)
        if (m_aircraftKeys[i])
          keys += str::format(keys.empty() ? "" : ", ", "aircraft ", AircraftKeyNames[i]);

      Logger::info(str::format(p, "keys held by FNVVR (Titan / aircraft scripts): ", keys.empty() ? std::string("none") : keys));
    }

    vrDrivablesLogState(p.c_str());
    Logger::info(p + vrArmsGeometryLine());   // 04/12 (user: "the HAND and ARMS go UP"): the arms' geometry at the mark

    // frame timing
    Logger::info(str::format(p, "frame: ", m_markFrameMs > 0.0f ? 1000.0f / m_markFrameMs : 0.0f, " fps (", m_markFrameMs, " ms smoothed), worst ", m_markWorstMs,
      " ms in the last 2 s window; paced ", m_paced ? 1 : 0, "; frame gen: layer ", vrFrameGenLayerGenerate() ? "ON" : "off", ", virtual ", vrFrameGenVirtualGenerate() ? "ON" : "off",
      ", OpenXR ", vrOpenXrFrameGen() ? "ON" : "off"));

    Logger::info(str::format("VR: ===== end of MARK #", m_markNo, " ====="));
  }


  void VrStereoRenderer::updateControls(const VrInputState& input, VrGameStateKind state, bool stereo, float dt) {
    m_controls.setTerminalPanel(m_terminal ? m_terminal->placement() : nullptr);
    // 22/11 (MODWVR 1.1.7, d3d9.vrDialogueTurn): the dialogue on top: the right stick turns the view
    m_controls.setDialogue(state == VrGameStateKind::Menu && vrDialogueTurnEnabled() && vrDialogueOnTop());
    m_controls.update(input, state, m_hasReference ? &m_reference : nullptr, menuPanel(), dt);

    if (!m_terminal)
      return;

    VrPose head;
    head.position.y = DefaultHeadHeight;

    if (m_hasHeadPose)
      head = m_headPose;

    m_terminal->update(head, stereo, m_controls.terminalPointer(), m_controls.terminalBack(), dt);
  }


  void VrStereoRenderer::updateBlockedInput() {
    // A movie (the intro of a new game) runs a loop of its own, which polls
    // the gamepad to skip the movie but never reaches Main::Swap, so the
    // controllers would keep the state of the last game frame. They are
    // read here instead. The runtime is not waited on: the movie paces
    // itself, and the panel shows its frames.
    auto now = high_resolution_clock::now();

    float dt = m_blockedInput
      ? std::chrono::duration<float>(now - m_blockedInputTime).count()
      : 0.0f;

    if (!m_loggedBlockedInput) {
      Logger::info("VR: The game presents outside of its main loop, the controllers are read at each present");
      m_loggedBlockedInput = true;
    }

    m_blockedInputTime = now;
    m_blockedInput     = true;

    VrInputState input = m_backend.pollInput(0);
    trackHead(input);

    // 28/10 (user, as LIME's): a movie (the new game's intro) skipped holding the right grip for 6 s, a ring filling
    if (vrMoviePlaying()) {
      bool grip = input.actions.isPressed(VrAction::Grab) || input.actions.isPressed(VrAction::MenuNext);
      m_skipHeld = grip ? m_skipHeld + std::min(dt, 0.1f) : 0.0f;

      if (m_skipHeld >= 6.0f) {
        Logger::info("VR: The right grip held 6 s: the movie is skipped (the gamepad's Start, Back, A and B)");
        m_skipHeld = 0.0f;
        m_skipPressFor = 0.5f;
      }

      if (m_notice && m_hasHeadPose) {
        m_notice->show(m_headPose, vrMenuWordsKept(m_skipHeld > 0.0f ? "Pulando a introdu\xE7\xE3o..."
                                                     : "Segure o grip direito por 6 segundos para pular a introdu\xE7\xE3o."),
          m_skipHeld / 6.0f);
        m_noticeShown = true;
      }
    }

    m_controls.setSkipPress(m_skipPressFor > 0.0f);
    m_skipPressFor = std::max(m_skipPressFor - std::min(dt, 0.1f), 0.0f);

    m_controls.setDialogue(false);
    m_controls.update(input, readGameState(),
      m_hasReference ? &m_reference : nullptr, menuPanel(), dt);
  }


  void VrStereoRenderer::updateBodyMatch(VrInputState& input, VrGameStateKind state) {
    float scale = vrBodyMatchScale();
    vrSetWorldScale(scale);

    const VrBodyMatch& match = vrBodyMatch();
    bool matched = vrBodyMatched();

    // 07/11 (user: the legs and feet in the ground, seated not told; the profiles saved the eyes at 1.88 to 1.96 m, the
    // head now 1.45 to 1.55 m): the runtime's floor moved, not the player. The head and the hands going together in one
    // frame, faster than a body does, is the floor: heights are kept without it
    if (input.isHeadTracked) {
      static bool  seen = false;
      static float headWas = 0.0f, handWas[VrHandCount] = { };
      static auto  at = std::chrono::steady_clock::now();
      auto  now  = std::chrono::steady_clock::now();
      float took = std::chrono::duration<float>(now - at).count();
      float rise = input.headPose.position.y - headWas;
      bool  together = seen && std::abs(rise) > std::max(0.12f, took * 3.0f);
      uint32_t hands = 0;

      for (uint32_t i = 0; i < VrHandCount; i++) {
        if (input.controllers[i].isActive) {
          hands++;
          together = together && std::abs(input.controllers[i].gripPose.position.y - handWas[i] - rise) < 0.04f;
        }
      }

      if (together && hands) {
        vrBodyAddFloorShift(rise);

        if (m_hasReference)
          m_reference.position.y += rise;

        Logger::info(str::format("VR: Body: the runtime's floor moved ", rise * 100.0f, " cm in ", took * 1000.0f,
          " ms (the head and the hands together), ", vrBodyFloorShift() * 100.0f, " cm in all: heights keep to the first floor"));
      }

      seen    = true;
      headWas = input.headPose.position.y;
      at      = now;

      for (uint32_t i = 0; i < VrHandCount; i++)
        handWas[i] = input.controllers[i].gripPose.position.y;
    }

    // 17/11 (user: the body mangled, "something wrong with the calibration"; log boneco-calib: with the eyes calibrated at 1.67 to 1.72 m the head read 2.06 to 2.18 m over the runtime's floor for minutes,
    // "Body diag eyes 206-221 | game camera 168-172", the body hung 0.49 to 0.54 m under the head, and the calibration itself said "the eyes 2.14-2.15 m over the runtime's floor, taken again" seven
    // times before the floor came back to 1.72 m; no "floor moved" line: the 07/11 detector needs the head and hands to jump together in one frame, this shift came slowly): a head held over the
    // calibrated eyes by 30 cm or more for 3 s, in the standing posture, is the floor and not the player (nobody stands 30 cm taller): the floor is taken as that much higher, and put back the same
    // way when the head is that far under for 3 s after (the shift this made only)
    if (matched && input.isHeadTracked && m_hasReference && state == VrGameStateKind::InGame && !m_calibration.active() && !VrOptionsMenu::seated()) {
      static auto  lastAt = std::chrono::steady_clock::now();
      static float highFor = 0.0f, lowFor = 0.0f, autoShift = 0.0f;
      auto  nowAt = std::chrono::steady_clock::now();
      float step  = std::min(std::chrono::duration<float>(nowAt - lastAt).count(), 0.25f);
      lastAt = nowAt;
      float over = input.headPose.position.y - vrBodyFloorShift() - match.eyeHeight;
      highFor = over > 0.30f && over < 0.80f ? highFor + step : 0.0f;
      lowFor  = autoShift > 0.01f && over < -0.30f ? lowFor + step : 0.0f;

      if (highFor > 3.0f) {
        highFor = 0.0f;
        vrBodyAddFloorShift(over);
        autoShift += over;
        Logger::info(str::format("VR: Body: the head held ", over * 100.0f, " cm over the calibration's eyes (", match.eyeHeight, " m) for 3 s: the runtime's floor is off, not the player; "
          "the floor taken ", over * 100.0f, " cm higher (", autoShift * 100.0f, " cm in all by this check)"));
      } else if (lowFor > 3.0f) {
        lowFor = 0.0f;
        float back = std::min(-over, autoShift);
        vrBodyAddFloorShift(-back);
        autoShift -= back;
        Logger::info(str::format("VR: Body: the head held ", -over * 100.0f, " cm under the calibration's eyes for 3 s after the floor was raised: the floor put back ", back * 100.0f, " cm (",
          autoShift * 100.0f, " cm left)"));
      }
    }

    // 17/11 (user: "the body is mangled, before this did not happen"; logs boneco-calib and boneco2): the reference's height is anchored to the calibrated eyes every frame while a calibration
    // is in use (below) and was left where it was the moment the calibration stopped being in use (a calibration started with "Calibrar", or another player's empty profile chosen): the eyes then
    // stood 0.39 to 0.47 m over the game's camera for as long as it lasted ("Body diag eyes 207-221 | game camera 168", the body hung 0.40 to 0.54 m under the head, "the eyes 0.31 m above its
    // head (swimming?)"; the 14/11 log shows it too, at every calibration, for the seconds it took). Not matched, the view is as at a recentre: the reference's height from the head's, once, when the calibration stops being in use.
    {
      static bool matchedWas = false;

      if (matchedWas && !matched && input.isHeadTracked && m_hasReference) {
        float was = m_reference.position.y;
        m_reference.position.y = vrMakeRecenterReference(input.headPose).position.y;
        Logger::info(str::format("VR: Body: no calibration in use (a new one, or an empty profile): the view's height taken from the head as at a recentre (", (m_reference.position.y - was) * 100.0f,
          " cm lower), not left where the calibrated eyes put it"));
      }

      matchedWas = matched;
    }

    // The reference at the calibrated eyes, whatever the head's height when the view was centred
    if (matched && m_hasReference) {
      VrPose eyes = input.headPose;
      eyes.position.y = match.eyeHeight + vrBodyFloorShift();
      m_reference.position.y = vrMakeRecenterReference(eyes).position.y;

      if (!m_loggedBodyHeight) {
        Logger::info(str::format("VR: Body: the eyes' height the calibration's, ", match.eyeHeight,
          " m (the head now at ", input.headPose.position.y, " m), the world scaled ", scale));
        m_loggedBodyHeight = true;
      }
    } else {
      m_loggedBodyHeight = false;
    }

    // 06/12 (user, seated: "standing up, my character got higher off the ground"; log 061341-sessao: eyes 1.93-2.16 m over the root standing,
    // 1.6-1.8 seated): with no calibration in use the reference is the head's at the recentre, so his whole rise went into the view. A real
    // stand found from the head moves the reference up by it (never the body), sitting back moves it back (vr_seated_stand.cpp)
    if (m_hasReference) {
      bool calibrating = m_calibration.active();
      bool canDetect = input.isHeadTracked && state == VrGameStateKind::InGame && !vrTitanModeActive() && !vrAircraftPiloting()
        && !vrOwnCarSeated() && !vrDrivablesRiding() && !vrWarthogSeated() && !vrCreatureRiding() && !vrNetRiding() && !vrBodySeated()
        && !vrBodyLying() && !m_stickLie && m_chuteState == 0;
      float viewHeight = input.headPose.position.y - vrMakeRecenterReference(input.headPose).position.y;
      m_reference.position.y = vrSeatedStandFrame(matched || calibrating, canDetect, input.headPose.position.y, vrBodyFloorShift(),
        m_reference.position.y, viewHeight);
    }

    // The hands' reach from the shoulders: the arms stretched as far as the character's when the player's are
    float reach = vrBodyMatchReach();

    if (matched && input.isHeadTracked && std::abs(reach - 1.0f) > 0.002f) {
      VrQuaternion heading = vrHeading(input.headPose.orientation);
      float drop = std::clamp(match.eyeHeight - match.shoulderHeight, 0.1f, 0.4f);
      float half = 0.1f * match.eyeHeight / 0.936f;

      for (uint32_t i = 0; i < VrHandCount; i++) {
        VrControllerState& controller = input.controllers[i];

        if (!controller.isActive)
          continue;

        VrVector3 shoulder = input.headPose.position
          + vrRotate(heading, VrVector3 { i == uint32_t(VrHand::Left) ? -half : half, -drop, 0.06f });
        controller.gripPose.position = shoulder + (controller.gripPose.position - shoulder) * reach;
        controller.aimPose.position  = shoulder + (controller.aimPose.position - shoulder) * reach;
      }
    }

    // The guns' hand turned up about its grip, in the game only (the lasers in menus as the controller points)
    VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];

    if (state == VrGameStateKind::InGame && right.isActive && std::abs(match.aimPitch) > 0.1f) {
      VrPose aimInGrip = vrCompose(vrInverse(right.gripPose), right.aimPose);
      right.gripPose.orientation = vrNormalize(right.gripPose.orientation
        * vrQuaternionFromAxisAngle({ 1.0f, 0.0f, 0.0f }, match.aimPitch * 0.01745329f));
      right.aimPose = vrCompose(right.gripPose, aimInGrip);
    }
  }


  void VrStereoRenderer::updatePosture(const VrInputState& input, bool recentred, float dt) {
    // 29/10 (user: "it should find by itself whether I am seated or standing"): under this the head is a seated
    // player's; at a recentre taken at once, else the other posture held: standing up 3 s, sitting down 30 s (longer
    // than a crouch)
    constexpr float StandUpFor = 3.0f, SitDownFor = 30.0f;

    if (!input.isHeadTracked || m_calibration.active())
      return;

    // 29/11: seated, the line to stand up again is higher (vrStandUpAbove: the standing eyes less 20 cm), the line to sit down as before
    bool  was   = VrOptionsMenu::seated();
    float below = was ? vrStandUpAbove() : vrSeatedBelow();
    bool  low   = input.headPose.position.y - vrBodyFloorShift() < below;

    if (recentred) {
      m_postureOther = 0.0f;

      if (low != was)
        Logger::info(str::format("VR: Posture at the recentre: the head ", input.headPose.position.y, " m over the floor, ",
          low ? "under " : "over ", below, " m"));

      VrOptionsMenu::setSeated(low);
      return;
    }

    m_postureOther = low != was ? m_postureOther + std::max(dt, 0.0f) : 0.0f;

    if (m_postureOther >= (was ? StandUpFor : SitDownFor)) {
      Logger::info(str::format("VR: Posture: the head ", input.headPose.position.y, " m over the floor for ", m_postureOther,
        " s, ", low ? "under " : "over ", below, " m"));
      m_postureOther = 0.0f;
      VrOptionsMenu::setSeated(low);
    }
  }


  void VrStereoRenderer::updateNotice(const VrInputState& input, float dt) {
    m_controls.setSkipPress(false);
    m_skipHeld     = 0.0f;
    m_skipPressFor = 0.0f;

    if (vrTakeCalibrationRequest())
      m_calibration.start();

    // 29/10: the arms out measured while playing too
    if (!m_calibration.active())
      vrMeasureArms(input, dt);

    // 29/10: seated or standing, from the head
    updatePosture(input, false, dt);

    std::string text;
    float progress = -1.0f;
    VrCalibration::Result result;
    bool finished = false;
    bool shown = m_calibration.update(input, dt, text, progress, result, finished);

    if (finished) {
      VrOptionsMenu::setCalibration(result.seated ? 0.0f : result.eyeHeight, result.shoulderHeight, result.span);
      VrOptionsMenu::setSeated(result.seated);
    }

    if (shown && m_notice && m_hasHeadPose) {
      m_notice->show(m_headPose, text, progress);
      m_noticeShown = true;
    } else if (m_noticeShown && m_notice) {
      m_notice->hide();
      m_noticeShown = false;
    }
  }


  bool VrStereoRenderer::submitBlockedFrame() {
    // 28/10 (user: OpenComposite's error at the start, xrBeginFrame failed): its session is made again for the
    // game's graphics on the first frame handed in, which a loading thread's present did at the game's start; the main
    // loop hands in the first frames, as before
    if (m_mainFrames < 60)
      return false;

    std::unique_lock<std::mutex> lock(m_frameLock, std::try_to_lock);

    if (!lock.owns_lock() || !(showsPanel(readGameState()) || vrMoviePlaying()) || !createEyeTextures())
      return false;

    DWORD thread = GetCurrentThreadId();

    if (thread != m_loggedBlockedThread) {
      m_loggedBlockedThread = thread;
      Logger::info(str::format("VR: The game presents without its main loop's swap on ",
        thread == m_mainThread ? "the main thread" : "another thread", " (", thread,
        "): black eyes with the panels handed in from there (OpenComposite)"));
    }

    VrFrameTiming timing = m_backend.waitFrame();
    VrD3D9Bridge::beginFrame(m_device, m_backend);

    // The main thread's own present polled them already
    if (thread != m_mainThread)
      trackHead(m_backend.pollInput(timing.predictedDisplayTime));

    IDirect3DTexture9* eyes[VrEyeCount] = { m_eyeTextures[0].ptr(), m_eyeTextures[1].ptr() };
    auto views = m_backend.locateViews(timing.predictedDisplayTime);
    vrComposeClearEyes(m_device, eyes);
    bool handed = VrD3D9Bridge::submitStereoFrame(m_device, m_backend, eyes, views, timing.predictedDisplayTime);

    if (++m_blockedFrames % 300 == 1)
      Logger::info(str::format("VR: ", m_blockedFrames, " frames handed in from presents without a swap"));

    return handed && timing.paced;
  }


  void VrStereoRenderer::followPanel(float distance) {
    auto now = high_resolution_clock::now();
    float dt = std::clamp(std::chrono::duration<float>(now - m_panelFollowTime).count(), 0.0f, 0.1f);
    m_panelFollowTime = now;

    if (!m_hasHeadPose)
      return;

    VrPose target = vrComputePanelPose(m_headPose, distance);

    // Its heading once the head turned 25 degrees away from it or walked 30 cm off, until it is in front again
    VrVector3 shown = vrRotate(m_panelPose.orientation, { 0.0f, 0.0f, -1.0f });
    VrVector3 wanted = vrRotate(target.orientation, { 0.0f, 0.0f, -1.0f });
    float facing = shown.x * wanted.x + shown.z * wanted.z;
    float offX = target.position.x - m_panelPose.position.x;
    float offZ = target.position.z - m_panelPose.position.z;
    float off = std::sqrt(offX * offX + offZ * offZ);

    if (facing < 0.906f || off > 0.3f) {
      if (!m_panelTurning)
        Logger::info("VR: The menu's panel follows the head to in front of it");

      m_panelTurning = true;
    } else if (facing > 0.9994f && off < 0.02f) {
      m_panelTurning = false;
    }

    float ease = 1.0f - std::exp(-dt / 0.25f);
    VrPose placed = m_panelPose;

    if (m_panelTurning) {
      placed = vrLerp(m_panelPose, target, ease);
    } else {
      // Its height always, at the eyes
      placed.position.y += (target.position.y - placed.position.y) * ease;
    }

    m_panelPose = placed;
  }


  void VrStereoRenderer::trackHead(const VrInputState& input) {
    if (!input.isHeadTracked)
      return;

    m_headPose    = input.headPose;
    m_hasHeadPose = true;
  }


  void VrStereoRenderer::disableStaticMenuBackground() {
    // The game reads the setting once at startup, possibly after the
    // renderer was installed, so the flag is cleared before every frame.
    // A frozen background is a single mono image, which looks flat and
    // stuck to the head in the headset.
    if (!m_menuBackgroundFound)
      return;

    auto flag = reinterpret_cast<volatile uint8_t*>(VrGame::StaticMenuBackground);

    if (!*flag)
      return;

    *flag = 0;

    if (!m_loggedMenuBackground) {
      Logger::info("VR: Disabled the static menu background, the world stays live behind menus");
      m_loggedMenuBackground = true;
    }
  }


  VrGameStateKind VrStereoRenderer::readGameState() {
    VrGameStateKind state = m_gameState.read();

    if (state != m_lastGameState) {
      Logger::info(str::format("VR: Game state: ", VrGameState::name(state)));

      // 06/12 (crash 01:15:15 at 0x0084E3AA, fnv-re\crash-0612-44e3aa.md): the inventories' temporary reference and the next created id
      // at a load's start and end ('VR: Load ids'), kept for the crash record
      if (state == VrGameStateKind::Loading || m_lastGameState == VrGameStateKind::Loading)
        vrLoadIdsNote(state == VrGameStateKind::Loading);

      // 30/11 later (logs-3011 b28a sessao2: died seated, loaded, came back IN the car: the load block below this is not reached while
      // loading, our seat was never cleared): our own cars let go on the change itself
      // 04/12 g (the 2045 log L19537-L19569: a death's reload never reached vrDrivablesLoading below, the fall view swept 203 m after it):
      // New Vegas Drivables' ride state forgotten on the change too
      if (state == VrGameStateKind::Loading) {
        vrOwnCarClear("the game is loading (a load, a death's reload, a new game)");
        vrDrivablesLoading();
      } else if (state == VrGameStateKind::MainMenu)
        vrOwnCarClear("the main menu");

      // 11/11: the frames around the Pip-Boy's opening timed (the hitch on raising it)
      if (state == VrGameStateKind::PipBoy)
        g_sections.watchOpening();

      // 01/11 (user: aiming, his arm and weapon vanished; the log: the state went to menu): which menus are open then
      if (state == VrGameStateKind::Menu) {
        using IsMenuActiveFn = bool (__cdecl*)(uint32_t menuId, uint32_t unused);
        std::string open;

        for (uint32_t id = 0x3E9; id <= 0x440; id++)
          if (reinterpret_cast<IsMenuActiveFn>(VrGame::IsMenuActive)(id, 0))
            open += str::format(open.empty() ? "" : ", ", std::hex, "0x", id);

        Logger::info(str::format("VR: Game state: the menus open: ", open.empty() ? std::string("none") : open,
          ", menu mode ", uint32_t(*reinterpret_cast<const uint8_t*>(VrGame::MenuMode)), ", V.A.T.S. camera ",
          *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState), ", bullet time ", vrBulletTimeIsActive() ? 1 : 0,
          "; why: ", m_gameState.why()));
      }

      // 25/10 (crash on dying, when the game loaded the autosave): what the Titan's code keeps of the last world
      if (m_weaponHand && (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu))
        m_weaponHand->forgetTitanWorld();

      if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
        m_aircraft.forget();
        vrNetForget();
        m_body.forget();
        // 07/12 (Visible Holsters): what was going on dropped, the shoulders read again for the save then in game
        vrVisHolstersLoading(state == VrGameStateKind::Loading ? "loading" : "the main menu");
        // 07/12 (armasolta0712): the loose gun's copy hidden at once
        vrLooseGunLoading(state == VrGameStateKind::Loading ? "loading" : "the main menu");
      }
      m_lastGameState = state;
    }

    // 12/11 (crash in the inventory menu with the Pip-Boy open): a menu open, whatever its kind, holds back every
    // inventory and item-flag change (vr_nvse.h)
    vrInventoryGate(state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy
      || state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu);

    return state;
  }


  bool VrStereoRenderer::createEyeTextures() {
    if (m_eyeTextures[0] != nullptr)
      return true;

    Com<IDirect3DSurface9> target;

    if (FAILED(m_device->GetRenderTarget(0, &target)))
      return false;

    D3DSURFACE_DESC desc = { };
    target->GetDesc(&desc);

    VrExtent extent = m_backend.recommendedEyeExtent();

    // 19/11: FSR 3.1's output (the menu's Resolution, a percentage of the eye's area)
    // 27/11: also FSR 1 above 100 % with d3d9.vrSubmitFullSize (vr_system.cpp): the size drawn, handed to the runtime as it is
    {
      float side = vrOutputScale();
      VrExtent asked = extent;

      if (side != 1.0f && extent.width && extent.height) {
        extent.width  = std::max(16u, uint32_t(std::lround(double(extent.width) * side)));
        extent.height = std::max(16u, uint32_t(std::lround(double(extent.height) * side)));

        // The memory of the larger images: ours (two eyes and FSR 1's enlarged copy, one for both) and the runtime's
        uint32_t bytes = (desc.Format == D3DFMT_A16B16G16R16F || desc.Format == D3DFMT_A16B16G16R16) ? 8u : 4u;
        double mb      = double(extent.width) * double(extent.height) * bytes / 1048576.0;
        double askedMb = double(asked.width) * double(asked.height) * bytes / 1048576.0;
        Logger::info(str::format("VR: The eye textures made ", extent.width, "x", extent.height, " (",
          vrFsr2Wanted() ? "FSR 3.1's resolution" : "the size drawn, d3d9.vrSubmitFullSize", ") instead of the headset's ",
          asked.width, "x", asked.height, ": ", int(mb + 0.5), " MB each, ", int(2.0 * mb + 0.5), " MB for the two (+",
          int(2.0 * (mb - askedMb) + 0.5), " MB), FSR 1's enlarged copy ", int(mb + 0.5), " MB (+", int(mb - askedMb + 0.5),
          " MB); the runtime's swapchain images (OpenComposite: one chain per eye at the image's size) grow alike, +",
          int(mb - askedMb + 0.5), " MB each"));
      }
    }

    for (uint32_t i = 0; i < VrEyeCount; i++) {
      if (FAILED(m_device->CreateTexture(extent.width, extent.height, 1,
          D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT,
          &m_eyeTextures[i], nullptr))) {
        Logger::err(str::format("VR: Failed to create the ", extent.width, "x",
          extent.height, " eye textures"));
        m_eyeTextures[0] = nullptr;
        m_eyeTextures[1] = nullptr;
        m_texturesFailed = true;
        return false;
      }
    }

    if (m_showPreview)
      m_preview = VrPreviewWindow::create(m_device, extent);

    if (!m_loggedStart) {
      Logger::info(str::format("VR: Stereo rendering started, eye size ",
        extent.width, "x", extent.height, ", game target ", desc.Width, "x", desc.Height));
      m_loggedStart = true;

      // 27/10: what the lenses never show, not drawn
      vrLensMaskSetMeshes(m_backend.hiddenArea(VrEye::Left), m_backend.hiddenArea(VrEye::Right));
    }

    return true;
  }


  void VrStereoRenderer::renderEye(
          uint32_t              eye,
    const VrEyeView&            view,
          void*                 main) {
    vrPerfContext(eye);
    vrPerfMark(VrPerf::EyeOurSetup);
    m_eye     = eye;
    m_eyeView = &view;

    m_hudIsolated = false;

    applyEyePose();

    if (m_skyAnchor)
      m_skyAnchor->setEye(&m_eyePosition);

    if (m_renderPasses)
      m_renderPasses->beginEye(eye);

    // 14/11 (user: the purple spheres trail behind the body when walking): the balls placed again now, the parent's transform read at
    // this eye's draw (d3d9.vrSlotBallsPerEye)
    if (m_slotBallsThisFrame && m_weaponHand && vrSlotBallsPerEye())
      m_weaponHand->placeSlotBalls(int32_t(eye));

    // 25/11: d3d9.vrRepeatedPassesOnce (upstream v0.20): the left eye's pass moves time on for the frame
    bool repeat = eye != 0;

    if (repeat)
      vrRepeatedPassesBegin();

    // 25/11: d3d9.vrOcclusionCulling: this eye's world passes
    if (m_occlusion)
      m_occlusion->beginWorld(eye);

    g_originalSwap(main, nullptr);

    // 02/12: closed here too if the eye had no Present (vr_foreign_menu.cpp)
    vrForeignMenuEyeEnd();

    if (m_occlusion)
      m_occlusion->endWorld();

    if (repeat)
      vrRepeatedPassesEnd();

    vrPerfMark(VrPerf::EyeAfterSwap);

    if (m_renderPasses)
      m_renderPasses->endEye();

    if (m_skyAnchor)
      m_skyAnchor->setEye(nullptr);

    // Normally restored right after the interface pass
    m_hudLayers.restore();

    m_eye     = NoEye;
    m_eyeView = nullptr;
    vrPerfContext(2);
    vrPerfMark(VrPerf::BetweenEyes);
  }


  void VrStereoRenderer::renderHealPass(const VrEyeView& view, void* main) {
    auto start = std::chrono::steady_clock::now();

    m_healPass    = true;
    m_eye         = NoEye;
    m_eyeView     = &view;
    m_hudIsolated = false;

    applyEyePose();

    if (m_skyAnchor)
      m_skyAnchor->setEye(&m_eyePosition);

    m_renderPasses->beginScopePass(true);
    vrScopeHealBegin();
    // 25/11: d3d9.vrRepeatedPassesOnce: a culling walk (fades) the left eye does again
    vrRepeatedPassesBegin();
    g_originalSwap(main, nullptr);
    vrRepeatedPassesEnd();
    m_renderPasses->endScopePass();
    vrScopeHealEnd();

    if (m_skyAnchor)
      m_skyAnchor->setEye(nullptr);

    m_hudLayers.restore();
    m_eyeView  = nullptr;
    m_healPass = false;

    static uint32_t count = 0;
    static double   total = 0.0, longest = 0.0;
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    count++;
    total  += ms;
    longest = std::max(longest, ms);

    if (count == 1)
      Logger::info(str::format("VR: Scopes: d3d9.vrScopeHealPass: after the scope's own view the world was culled from the LEFT eye's camera, its scene not drawn ",
        "(the culling-only pass of the dump's L3), before the left eye (", ms, " ms)"));

    if (count % 600 == 0) {
      Logger::info(str::format("VR: Scopes: the healing pass over its last 600 frames: ", total / 600.0, " ms a frame on average, ", longest, " ms the longest"));
      total   = 0.0;
      longest = 0.0;
    }
  }


  void VrStereoRenderer::renderScopeView(const VrGameCameraPose& pose, const VrGameFrustum& frustum, void* main) {
    // As an eye that is not one: no copy, no interface layer, not presented; the shadows the left eye's
    m_scopePass    = true;
    m_scopePose    = pose;
    m_scopeFrustum = frustum;
    m_eye          = NoEye;
    m_eyeView      = &m_scopeEyeView;
    m_eyePosition  = pose.position;
    m_hudIsolated  = false;

    // 27/10 (user: optimise without touching the graphics): drawn into the target's middle square only, all its
    // picture keeps: the world camera's port narrowed to it, the frustum square (put back after)
    // 18/11: the power armour's third-person scope panel (most of the view): 1536 px
    const uint32_t ScopeViewSquare = vrScopePanelActive() ? 1536u : 1024u;
    float port[4] = { };
    uint32_t square = 0;
    D3DSURFACE_DESC targetDesc = { };

    if (vrScopeViewPortUsable() && m_gameTarget && SUCCEEDED(m_gameTarget->GetDesc(&targetDesc))) {
      m_renderCamera.readPort(port);
      bool whole = std::abs(port[0]) < 1e-4f && std::abs(port[1] - 1.0f) < 1e-4f
                && std::abs(port[2] - 1.0f) < 1e-4f && std::abs(port[3]) < 1e-4f;
      uint32_t side = std::min({ ScopeViewSquare, targetDesc.Width, targetDesc.Height });
      side -= side & 1;

      if (whole && side >= 64 && ((targetDesc.Width - side) & 1) == 0 && ((targetDesc.Height - side) & 1) == 0) {
        float w = float(targetDesc.Width), h = float(targetDesc.Height), s = float(side);
        const float narrow[4] = { (w - s) / (2.0f * w), (w + s) / (2.0f * w), (h + s) / (2.0f * h), (h - s) / (2.0f * h) };
        m_renderCamera.writePort(narrow);
        m_scopeFrustum.left  = m_scopeFrustum.bottom;
        m_scopeFrustum.right = m_scopeFrustum.top;
        square = side;

        if (!m_loggedScopePort) {
          m_loggedScopePort = true;
          Logger::info(str::format("VR: Scopes: the scope's own view drawn into the middle ", side, " px of the ", targetDesc.Width, "x",
            targetDesc.Height, " picture"));
        }
      } else if (!m_loggedScopePort) {
        m_loggedScopePort = true;
        Logger::info(str::format("VR: Scopes: the world camera's port is ", port[0], " ", port[1], " ", port[2], " ", port[3],
          ", the scope's own view is drawn over the whole picture"));
      }
    }

    applyEyePose();

    if (m_skyAnchor)
      m_skyAnchor->setEye(&m_eyePosition);

    // 20/11: d3d9.vrScopeCleanPass: a pass of its own (MODWVR's way), not a second right eye
    m_renderPasses->beginScopePass(vrScopeCleanPass());

    // 02/11: the device keeps it to the middle square (the game set whole-picture viewports)
    if (square)
      vrScopeViewTarget(targetDesc.Width, targetDesc.Height);

    vrScopeViewBegin(square);

    // 16/11 (user: "when I shoot, the bullet stays stuck in front"): the tracers and the muzzle flash hang on the barrel, in front of the lens
    if (m_weaponHand)
      m_weaponHand->scopePassHide(true);

    // 25/11: d3d9.vrRepeatedPassesOnce (upstream v0.20): the scope's own view does not move time on (the left eye's pass does)
    vrRepeatedPassesBegin();
    g_originalSwap(main, nullptr);
    vrRepeatedPassesEnd();

    if (m_weaponHand)
      m_weaponHand->scopePassHide(false);

    // 18/11 (test of 3ac6): neither the first-person pass nor the image space kept the picture (the third person): kept at the pass's end
    if (!vrScopeViewTaken()) {
      vrScopeViewTake();
      vrScopeNoteOwnTaken(vrScopeViewTaken(), "the pass's end");
    }

    vrScopeViewEnd();
    m_renderPasses->endScopePass();

    if (square)
      m_renderCamera.writePort(port);

    if (m_skyAnchor)
      m_skyAnchor->setEye(nullptr);

    m_hudLayers.restore();

    m_eyeView   = nullptr;
    m_scopePass = false;
  }


  void VrStereoRenderer::applyEyePose() {
    // 27/10: the scope's own view, its camera as it is
    if (m_scopePass) {
      m_renderCamera.apply(m_scopePose, m_scopeFrustum);
      return;
    }

    // 27/10: zoomed in the Titan, the view steadied: the head turned a zoom's share away from where it has been
    // looking lately (the enlarged world stays put as the head moves), the eye where it is on the head
    VrPose eye = m_eyeView->pose;
    float zoomed = m_titanZoomBlend * m_titanZoomBlend * (3.0f - 2.0f * m_titanZoomBlend);

    if (zoomed > 0.0f && m_zoomAnchored) {
      float share = 1.0f / (1.0f + (TitanZoom - 1.0f) * zoomed);
      VrPose steady = { vrSlerp(m_zoomAnchor, m_zoomHead.orientation, share), m_zoomHead.position };
      VrPose onHead = vrCompose(vrInverse(m_zoomHead), eye);

      // The eyes closer together by the zoom's share: the enlarged world keeps its depth
      onHead.position = onHead.position * share;
      eye = vrCompose(steady, onHead);
    }

    VrPose eyeInReference = m_hasReference
      ? vrComputeEyeInReference(m_reference, eye)
      : VrPose();

    // 12/11 (user: "I don't want that damn effect"): the Tactical Freelook (Nexus 93490) copy's EXTRA YAW (past 45 degrees from a
    // centre that followed the head over 4 s, the view turned 60 % more, up to 25 degrees, eased in over 0.5 s; added 01/11) is
    // gone: the view's yaw is exactly the head's. What is left is the lean of 01/11 (the eyes only; the hands and the gun stay):
    // the head tilted sideways past ~5 degrees moves the eyes up to 15 cm that way, behind d3d9.vrFreelookLean (default True)
    if (!m_loggedFreelook) {
      m_loggedFreelook = true;
      Logger::info(str::format("VR: Freelook: extra turn removed (lean ", g_freelookLean ? "on" : "off", ")"));
    }

    if (g_freelookLean && m_hasReference && m_hasHeadPose && !m_scopePass) {
      VrPose head = vrComputeEyeInReference(m_reference, m_headPose);
      VrVector3 side  = vrRotate(head.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
      float tilt  = std::clamp(-side.y, -1.0f, 1.0f);
      float lean  = std::fabs(tilt) > 0.09f ? std::clamp((tilt - std::copysign(0.09f, tilt)) * 0.35f, -0.15f, 0.15f) : 0.0f;
      VrVector3 sideFlat = { side.x, 0.0f, side.z };
      float sideLength = vrLength(sideFlat);

      if (lean != 0.0f && sideLength > 1e-3f)
        eyeInReference.position = eyeInReference.position + sideFlat * (lean / sideLength);
    }

    VrGameCameraPose pose = vrComputeEyeCameraPose(m_gameCameraPose, eyeInReference, VrGameUnitsPerMetre);
    m_eyePosition = pose.position;

    if (m_screenPass)
      pose.position = pose.position - m_screenShift;

    // 19/11: FSR temporal: the eye's camera kept without its jitter, then moved by the frame's fraction of a pixel
    VrGameFrustum frustum = eyeFrustum();

    if (vrFsr2Wanted() && m_eye <= 1 && !m_screenPass) {
      g_fsr2Views[m_eye].pose    = pose;
      g_fsr2Views[m_eye].frustum = frustum;

      // 19/11: drawn with square pixels into the 4:3 target (FSR is given the eye's own columns)
      D3DSURFACE_DESC target = { };

      if (m_gameTarget != nullptr && SUCCEEDED(m_gameTarget->GetDesc(&target)) && target.Height)
        vrFsr2Widen(frustum, float(target.Width) / float(target.Height));

      vrFsr2Jitter(frustum);
      vrFsr2NoteMeant(m_eye, frustum);
      // 05/12 night (perf-0512): this eye's final frustum this frame, for its rendered-menu screen pass (the Pip-Boy, the terminal)
      g_eyeFinalFrustum[m_eye] = frustum;
      g_eyeFinalFrustumFrame[m_eye] = vrStereoFrameNumber();
      g_eyeFinalLast = m_eye;
    } else if (vrFsr2Wanted() && m_eye <= 1 && m_screenPass) {
      // 05/12 night (perf-0512; user: the open Pip-Boy broken in one eye, the terminal in one eye only): the screen pass drawn with the
      // eye's own widened, jittered frustum (it was the plain one: 1.45x wider than the world it is drawn into, placed differently per eye)
      bool same = g_eyeFinalFrustumFrame[m_eye] == vrStereoFrameNumber();
      const VrGameFrustum plain = frustum;

      if (g_screenPassEyeFrustum && same)
        frustum = g_eyeFinalFrustum[m_eye];

      vrStatsAdd(VrStatK::ScreenPassDraws);   // 05/12 round 11 (perf-0512)

      if (g_screenPassLogs < 24 || (g_screenPassLogs % 600) == 0) {
        D3DSURFACE_DESC target = { };
        D3DVIEWPORT9 viewport = { };

        if (m_gameTarget != nullptr)
          m_gameTarget->GetDesc(&target);

        m_device->GetViewport(&viewport);
        Logger::info(str::format("VR: Screen pass (the open Pip-Boy / a rendered menu such as the terminal), eye ", m_eye, ", stereo frame ",
          vrStereoFrameNumber(), ": into the game target ", target.Width, "x", target.Height, " (viewport ", viewport.X, ",", viewport.Y, " ",
          viewport.Width, "x", viewport.Height, "), BEFORE the upscaler (it keeps the eye's columns); frustum L/R/T/B ", frustum.left, " ",
          frustum.right, " ", frustum.top, " ", frustum.bottom, g_screenPassEyeFrustum && same ? " = the eye's own (widened, jittered)"
          : str::format(" = the plain one (the eye's would be ", g_eyeFinalFrustum[m_eye].left, " ", g_eyeFinalFrustum[m_eye].right, ")"),
          "; plain ", plain.left, " ", plain.right, "; d3d9.vrScreenPassEyeFrustum ", g_screenPassEyeFrustum ? "True" : "False",
          same ? "" : " (the eye's frustum not set this frame)"));
      }

      g_screenPassLogs++;
    }

    m_renderCamera.apply(pose, frustum);
  }


  void VrStereoRenderer::updateTitanCinema(VrGameStateKind state, float dt) {
    const float u = VrGameUnitsPerMetre;

    // The bullet's: its flight (at this speed, within these times) and its hold on the target (s); it stops this far
    // before it (m), riding this far behind and above the bullet (m)
    constexpr float BulletSpeed = 70.0f;
    constexpr float BulletFlightMin = 0.5f;
    constexpr float BulletFlightMax = 1.3f;
    constexpr float BulletHold  = 1.4f;
    constexpr float BulletStop  = 3.0f;
    constexpr float BulletBack  = 1.2f;
    constexpr float BulletAbove = 0.25f;
    // Close: this far from the target, aside, above its middle (m); beside BT (27/10, user: at times the camera stood
    // behind the robot, its back before the target): ahead of the eyes, aside, above them (m), further aside while
    // the line to the target passes this near BT's middle (m), which is this far behind the eyes (m)
    constexpr float CloseBack = 3.5f, CloseAside = 2.5f, CloseUp = 0.5f;
    constexpr float ShoulderAhead = 1.0f, ShoulderAside = 7.0f, ShoulderUp = 2.0f;
    constexpr float BodyClear = 3.5f, BodyBehind = 1.4f;

    // V.A.T.S. playing its shots: its camera on, the game out of its menu
    bool titan = m_weaponHand && vrTitanModeActive() && state == VrGameStateKind::InGame;
    bool vats  = titan && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState);

    // 27/10 (user, print: the camera still before BT, looking at it): as V.A.T.S. plays, the game's camera goes its
    // own way (a camera of its own, before the player): BT's eyes and its aim are taken while the targets are chosen
    // (the camera still in the cockpit, turned to the chosen target)
    if (m_weaponHand && vrTitanModeActive() && state != VrGameStateKind::InGame
     && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState)) {
      if (!m_hasVatsAim)
        Logger::info("VR: Titan: V.A.T.S.'s targets chosen from the cockpit, BT's eyes and aim kept for its shots");

      m_vatsEyes   = m_gameCameraPose.position;
      m_vatsAim    = m_gameCameraPose.forward;
      m_hasVatsAim = true;
    }

    if (!vrTitanModeActive())
      m_hasVatsAim = false;
    float flight = std::clamp(vrLength(m_bulletTo - m_bulletFrom) / (BulletSpeed * u), BulletFlightMin, BulletFlightMax);

    m_cinemaAfter = vats ? 0.0f : m_cinemaAfter + dt;

    // The bullet's flight and its hold end even if V.A.T.S. ends first, within a moment
    bool keep = m_cinema && titan && m_cinemaStyle == CinemaStyle::Bullet && m_bulletTime >= 0.0f
             && m_bulletTime < flight + BulletHold && m_cinemaAfter < BulletHold + 0.5f;

    if (!vats && !keep) {
      if (m_cinema) {
        m_cinema = false;
        m_weaponHand->setTitanCinema(false);
        Logger::info("VR: Titan: V.A.T.S. done, the eyes back in the cockpit");
      }

      return;
    }

    VrVector3 aim  = m_hasVatsAim ? m_vatsAim : m_gameCameraPose.forward;
    VrVector3 eyes = m_hasVatsAim ? m_vatsEyes : m_gameCameraPose.position;
    static const char* const StyleNames[] = { "on the bullet", "close on the target", "beside BT" };

    // The target: V.A.T.S. turns the game's camera to each one
    if (vats && !m_cinema && !m_hasVatsAim)
      Logger::warn("VR: Titan: V.A.T.S. plays without its targets seen chosen, the game's camera is taken for BT's");

    if (vats && !m_cinema) {
      VrVector3 target;

      if (m_weaponHand->titanCinemaTarget(eyes, aim, target)) {
        if (!m_cinema) {
          // 27/10 (user: only the bullet's, the others stood behind the robot): always on the bullet
          m_cinemaStyle = CinemaStyle::Bullet;
          m_cinemaCount++;
          m_cinemaSide  = -m_cinemaSide;
          m_bulletTime  = -1.0f;
          Logger::info(str::format("VR: Titan: V.A.T.S. plays its shots, seen from outside, ", StyleNames[uint32_t(m_cinemaStyle)]));
        }

        m_cinemaEyes   = eyes;
        m_cinemaTarget = target;
        m_cinemaAim    = aim;
        m_cinema       = true;
        m_weaponHand->setTitanCinema(true);
      }
    }

    if (!m_cinema)
      return;

    // The first shot, for the bullet's camera
    VrVector3 from, to;

    if (m_weaponHand->takeCinemaShot(from, to) && m_cinemaStyle == CinemaStyle::Bullet && m_bulletTime < 0.0f) {
      m_bulletFrom = from;
      m_bulletTo   = to;
      m_bulletTime = 0.0f;
      flight = std::clamp(vrLength(m_bulletTo - m_bulletFrom) / (BulletSpeed * u), BulletFlightMin, BulletFlightMax);
    }

    if (m_bulletTime >= 0.0f)
      m_bulletTime += dt;

    auto level = [] (VrVector3 v, const VrVector3& fallback) {
      v.z = 0.0f;
      float length = vrLength(v);
      return length > 1e-3f ? v * (1.0f / length) : fallback;
    };

    VrVector3 along = level(m_cinemaTarget - m_cinemaEyes, level(aim, VrVector3 { 0.0f, 1.0f, 0.0f }));
    VrVector3 right = { along.y, -along.x, 0.0f };
    VrVector3 up    = { 0.0f, 0.0f, 1.0f };
    VrVector3 camera, look;

    // Beside BT: also the bullet's before its shot; out of BT's way to the target
    auto shoulder = [&] {
      look = m_cinemaTarget;
      VrVector3 body = m_cinemaEyes - along * (BodyBehind * u) - up * (2.0f * u);

      for (float aside = ShoulderAside; aside < ShoulderAside * 3.0f; aside += 2.0f) {
        camera = m_cinemaEyes + along * (ShoulderAhead * u) + right * (aside * u * m_cinemaSide) + up * (ShoulderUp * u);
        VrVector3 line = look - camera;
        float length = vrLength(line);
        VrVector3 way = length > 1e-3f ? line * (1.0f / length) : along;
        float on = std::clamp(vrDot(body - camera, way), 0.0f, length);

        if (vrLength(body - (camera + way * on)) > BodyClear * u)
          break;
      }

      camera = m_weaponHand->titanCinemaClear(m_cinemaEyes, camera);
    };

    switch (m_cinemaStyle) {
      case CinemaStyle::Bullet: {
        // Before the shot: ahead of BT's chest (out of its body), where the bullet will pass, at the target
        if (m_bulletTime < 0.0f) {
          look   = m_cinemaTarget;
          camera = m_cinemaEyes + along * (4.0f * u) + right * (1.5f * u * m_cinemaSide) + up * (0.3f * u);
          camera = m_weaponHand->titanCinemaClear(m_cinemaEyes, camera);
          break;
        }

        VrVector3 path = m_bulletTo - m_bulletFrom;
        float length = vrLength(path);
        VrVector3 way = length > 1e-3f ? path * (1.0f / length) : along;
        float stop = std::max(length - BulletStop * u, 0.0f);
        float t = std::min(m_bulletTime / flight, 1.0f);
        float s = t * t * (3.0f - 2.0f * t);
        camera = m_bulletFrom + way * (stop * s) - way * (BulletBack * u) + up * (BulletAbove * u);
        // Along the bullet in flight, at the target once it is there
        look = t < 1.0f ? camera + way * (10.0f * u) : m_bulletTo;
        break;
      }

      case CinemaStyle::Close:
        look   = m_cinemaTarget;
        camera = m_cinemaTarget - along * (CloseBack * u) + right * (CloseAside * u * m_cinemaSide) + up * (CloseUp * u);
        camera = m_weaponHand->titanCinemaClear(m_cinemaTarget, camera);
        break;

      default:
        shoulder();
        break;
    }

    VrVector3 forward = level(look - camera, along);
    m_cinemaPose.position = camera;
    m_cinemaPose.forward  = forward;
    m_cinemaPose.up       = up;
    m_cinemaPose.right    = VrVector3 { forward.y, -forward.x, 0.0f };
    m_gameCameraPose = m_cinemaPose;
  }


  float VrStereoRenderer::frameSeconds(const VrFrameTiming& timing) {
    auto now = high_resolution_clock::now();
    float period = float(timing.predictedPeriod) * 1e-9f;
    float dt = m_hasFrameClock ? std::chrono::duration<float>(now - m_frameClock).count() : period;

    m_frameClock    = now;
    m_hasFrameClock = true;
    return std::clamp(dt, 0.001f, 0.1f);
  }


  VrGameFrustum VrStereoRenderer::eyeFrustum() const {
    VrGameFrustum frustum = vrComputeGameFrustum(m_eyeView->fov);
    float k = m_titanZoomBlend * m_titanZoomBlend * (3.0f - 2.0f * m_titanZoomBlend);
    float scale = 1.0f / (1.0f + (TitanZoom - 1.0f) * k);

    frustum.left   *= scale;
    frustum.right  *= scale;
    frustum.top    *= scale;
    frustum.bottom *= scale;
    return frustum;
  }


  void VrStereoRenderer::setScreenPass(const VrVector3* shift) {
    // The pass updates the camera itself, which re-applies the pose through
    // cameraUpdateHook, and restores it before it returns
    m_screenPass = shift != nullptr;

    if (shift)
      m_screenShift = *shift;

    if (m_eyeView)
      applyEyePose();
  }


  void VrStereoRenderer::updateWeaponHand(
    const VrInputState&         input,
          VrGameStateKind       state,
    const VrGameCameraPose&     gameCamera,
          float                 dt) {
    if (!m_weaponHand)
      return;

    // 12/11: a held Pip-Boy's state, and its hip in the game's world (as a hand is: where the player is)
    {
      VrGameCameraPose hip;
      bool hasHip = m_hhActive && m_hhHasHip && m_hasReference;

      if (hasHip) {
        const VrGameCameraPose& camera = m_bulletCinema ? m_ownCameraPose : m_gameCameraPose;
        hip = vrComputeEyeCameraPose(camera, vrComputeEyeInReference(m_reference, m_hhHip), VrGameUnitsPerMetre);
      }

      m_weaponHand->setPipBoyHandheldState(m_hhActive, m_hhInHand, hasHip ? &hip : nullptr);
    }

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];

    // 17/11: the trigger finger of the hand holding the main gun (the left one when the gun is drawn there) follows its trigger, over about 0.06 s
    {
      static float pull = 0.0f;
      static bool said = false;
      bool leftHolds = vrModwvrHolsterEnabled() && m_modwvrHolster.visible() && m_modwvrHolster.holder() == 0;
      bool pulled = leftHolds ? m_dwRawTrigger[0] : m_dwRawTrigger[1];
      pull += ((pulled ? 1.0f : 0.0f) - pull) * std::min(1.0f, dt * 18.0f);
      m_weaponHand->setGunTrigger(pull);

      if (leftHolds && !said) {
        said = true;
        Logger::info("VR: [offhand] the left hand holding the main gun: its index curls with the left trigger (0.15 open to 0.85 pulled)");
      }
    }

    // A hand that holds an object is drawn on it, its fingers closed on it
    std::array<VrGrabCorrection, VrHandCount> glue;
    bool holds = state == VrGameStateKind::InGame && m_physicsGrab;

    for (uint32_t i = 0; i < VrHandCount; i++) {
      const VrControllerState& controller = input.controllers[i];
      const VrFingerCurls* tracked = controller.isActive && controller.hasFingers ? &controller.fingerCurl : nullptr;

      // 30/10 (user: the hands do not take the NPCs right; Blade & Sorcery: on a body part the fingers close until they
      // touch it, at most 0.9 (gripMaxCloseWeight), the controller's own fingers not followed): holding someone, the
      // hand closes, each finger stopped on his skin (graspCurls)
      static const VrFingerCurls GrappleCurls = { 0.8f, 0.9f, 0.9f, 0.9f, 0.9f };
      bool grapple = state == VrGameStateKind::InGame && vrNpcTouchHolds(i);
      // 31/10: the player's own curls for the part held (the hold editor)
      VrFingerCurls grappleCurls = GrappleCurls;

      if (grapple)
        vrNpcTouchHeldCurls(i, grappleCurls.data());

      const VrFingerCurls* fitted = grapple ? &grappleCurls : holds ? m_physicsGrab->heldFingers(VrHand(i)) : nullptr;

      // 02/11 (user: holding him as he dies the hand does not stay closed; it must keep the poses saved in the
      // editor): held by the physics grab with no fingers fitted (a corpse), closed as on the living, the editor's
      // fingers of the place it held him by
      VrFingerCurls keptCurls = GrappleCurls;

      if (!fitted && holds && m_physicsGrab->holds(VrHand(i))) {
        vrNpcTouchKeptCurls(i, m_physicsGrab->heldRef(VrHand(i)), keptCurls.data());
        fitted = &keptCurls;
      }

      // 13/11: MODWVR's wrapped fingers (bWrapFingers): on what the physics grab holds the
      // fingers fitted to it win over the controller's finger sensors (d3d9.vrGrabWrapOverTracking)
      bool wrapped = !grapple && fitted && fitted != &keptCurls && vrGrabModwvrSettings().wrapOverTracking;

      VrFingerCurls curls;
      bool posed = m_grabFingers[i].update(grapple ? nullptr : tracked, fitted, dt, curls, wrapped);

      // 17/11 (user: the left hand's second gun fires and its index does not pull the trigger as the right hand's does): the hand holding a second gun is closed round it
      // as a gun grip (the same curls the main gun's hand gets), its index following the trigger (pulled, or a shot made in the last 0.12 s) over about 0.06 s
      // 19/11 (user, print 325: the fingers on top of the knife, not round it): a melee weapon in the left hand: the whole hand closed round its handle
      if (state == VrGameStateKind::InGame && !grapple && !fitted && vrOffhandHolds(i) && vrOffhandMeleeActive()) {
        static bool saidMelee = false;
        VrFingerCurls knife = { 0.6f, 0.85f, 0.9f, 0.9f, 0.9f };
        curls = knife;
        posed = true;

        if (!saidMelee) {
          saidMelee = true;
          Logger::info("VR: Dual melee: the left hand closed round the knife's handle (thumb 0.6, fingers 0.85-0.9)");
        }
      } else if (state == VrGameStateKind::InGame && !grapple && !fitted && vrOffhandHolds(i)) {
        static float indexCurl[2] = { 0.15f, 0.15f };
        static bool said[2] = { };
        bool pulling = m_dwRawTrigger[i] || vrOffhandSinceShot() < 0.12f;
        indexCurl[i] += ((pulling ? 0.85f : 0.15f) - indexCurl[i]) * std::min(1.0f, dt * 18.0f);
        VrFingerCurls gun = { 0.55f, indexCurl[i], 0.7f, 0.7f, 0.7f };
        curls = gun;
        posed = true;

        if (!said[i]) {
          said[i] = true;
          Logger::info(str::format("VR: [offhand] the ", i ? "right" : "left", " hand holding the second gun is posed as a gun grip, its index curling with the trigger (0.15 open to 0.85 pulled; a shot holds it 0.12 s)"));
        }
      } else if (state == VrGameStateKind::InGame && !grapple && !fitted && i == 1 && !tracked && vrUnarmedTrigger()
              && m_weaponDrawn && !m_weaponDrawn->playerHolstered() && [] { int32_t t = -1; return !VrWeaponDrawn::equippedWeapon(t) && t < 0; }()) {
        // 26/11 (upstream v0.11 "Unarmed trigger", d3d9.vrUnarmedTrigger): the bare right hand without finger sensors: the trigger closes
        // its index, the grip the other fingers (a tracked hand already follows its own fingers). The trigger still charges the power
        // attack as before (updatePowerCharge: held for the game's fPowerAttackDelay, the next punch is a power attack): unchanged
        static float trig = 0.15f, grip = 0.25f;
        static bool said = false;
        bool trigger = m_dwRawTrigger[1], squeezed = m_dwRawGrip[1];
        trig += ((trigger ? 0.9f : 0.15f) - trig) * std::min(1.0f, dt * 18.0f);
        grip += ((squeezed ? 0.9f : 0.25f) - grip) * std::min(1.0f, dt * 18.0f);
        VrFingerCurls fist = { 0.3f + 0.45f * (grip - 0.25f) / 0.65f, trig, grip, grip, grip };
        curls = fist;
        posed = true;

        if (!said) {
          said = true;
          Logger::info("VR: Unarmed trigger (d3d9.vrUnarmedTrigger): the bare right hand's index closes with the right trigger (0.15 open to 0.9), "
            "its other fingers with the grip; the trigger held still charges the power attack (the next punch is a power attack), as before");
        }
      } else if (state == VrGameStateKind::InGame && !grapple && !fitted && i == 0 && vrAkimboLeftHandActive()) {
        // 23/11 (d3d9.vrAkimboLeftHand): the left hand on the akimbo gun: a gun grip (its other fingers are the right hand's on its gun, mirrored, in
        // the layer), the index with the left trigger
        static float akimboIndex = 0.15f;
        akimboIndex += ((m_dwRawTrigger[0] ? 0.85f : 0.15f) - akimboIndex) * std::min(1.0f, dt * 18.0f);
        VrFingerCurls gun = { 0.55f, akimboIndex, 0.7f, 0.7f, 0.7f };
        curls = gun;
        posed = true;
      }
      m_weaponHand->setFingers(VrHand(i), posed ? &curls : nullptr);
    }

    // 30/10: the magazine grip editor: the right grip drags, A picks a finger, B resets, the right stick curls; those
    // kept from the game while a magazine is held with the editor on
    {
      bool game = state == VrGameStateKind::InGame && input.hasActions;
      m_weaponHand->setGripEditInput(game && input.actions.isPressed(VrAction::Grab),
        game && input.actions.isPressed(VrAction::Activate), game && input.actions.isPressed(VrAction::Jump),
        game ? input.actions.turn.y : 0.0f, dt, game && input.actions.isPressed(VrAction::TwoHandGrip));
      // 31/10: the NPC hold editor: the other hand's grip drags the place held
      const bool grips[2] = { game && input.actions.isPressed(VrAction::TwoHandGrip), game && input.actions.isPressed(VrAction::Grab) };
      vrNpcTouchHoldEditInput(grips, game && input.actions.isPressed(VrAction::Activate),
        game && input.actions.isPressed(VrAction::Jump), game ? input.actions.turn.y : 0.0f, dt);
      vrSetPadGripEdit(game && (m_weaponHand->editsGrip() || m_weaponHand->editsMeleeGrip() || vrNpcTouchEditsHold()
        || m_pipAdjTaken));
    }

    for (uint32_t i = 0; i < VrHandCount; i++) {
      const VrGrabCorrection* correction = holds ? m_physicsGrab->handCorrection(VrHand(i)) : nullptr;
      // 14/11 (Filthy Casual TTR's creature ride: a hand holding the creature drawn where it holds it, while its grip is closed)
      VrGrabCorrection ridePin { };
      VrVector3 pinAt;

      if (!correction && vrCreatureRideHandPin(i, pinAt)) {
        ridePin.translation = pinAt - handInGame(i ? right : left).position;
        correction = &ridePin;
      }
      // 29/11 stage 5: a hand on the Warthog's wheel or gun drawn there
      else if (!correction && vrWarthogHandPin(i, pinAt)) {
        ridePin.translation = pinAt - handInGame(i ? right : left).position;
        correction = &ridePin;
      }

      glue[i] = m_grabGlue[i].update(correction, dt);
    }

    if (state == VrGameStateKind::PipBoy && m_hasReference && left.isActive) {
      VrGameCameraPose otherHand = handInGame(left);
      // 27/10 (user: with the Pip-Boy open only it was seen): the right hand at its controller too (not piloting)
      VrGameCameraPose hand = handInGame(right);
      bool withHand = right.isActive && !vrTitanModeActive();
      m_weaponHand->beginFrame(gameCamera, withHand ? &hand : nullptr, &otherHand, false, VrFirstPersonMode::PipBoy, dt);
      return;
    }

    // Menus are pointed at with the lasers, and the game animates the arms
    // in front of its camera meanwhile. V.A.T.S. is driven by the sticks
    // and shows the weapon as the game does.
    if (state == VrGameStateKind::Menu && input.hasActions
     && !*reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState)) {
      m_weaponHand->beginFrame(gameCamera, nullptr, nullptr, false, VrFirstPersonMode::Hidden, dt);
      return;
    }

    // 27/10 (user, print: in V.A.T.S. inside BT the pilot's arms played the game's animations before the eyes):
    // piloting, V.A.T.S. keeps the cockpit as it is, the hands at the controllers
    bool titanVats = vrTitanModeActive() && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState);

    // 27/10: seen from outside (V.A.T.S., or the bullet's camera ending after it), the cockpit and the pilot are not
    // drawn
    // (13/11, d3d9.vrTitanThirdReticle: the third-person view keeps the placement, the weapon hand hides the cockpit but the reticle)
    if (vrTitanModeActive() && (m_cinema || (m_titanThirdOn && !vrTitanThirdReticle()))) {
      m_weaponHand->beginFrame(gameCamera, nullptr, nullptr, false, VrFirstPersonMode::Hidden, dt);
      return;
    }

    // 29/10 (user, a print: in V.A.T.S. the weapon's textures vanish and blink): the forced alpha to coverage left
    // out while V.A.T.S. is on (d3d9_device.cpp); the weapon as the game poses it, as df4l's (the hands at the
    // controllers there broke the arms, user's print)
    g_vrSuspendAlphaToCoverage = *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) != 0;

    if ((state != VrGameStateKind::InGame && !titanVats) || !m_hasReference || !right.isActive) {
      m_weaponHand->beginFrame(gameCamera, nullptr, nullptr, false, VrFirstPersonMode::Hands, dt);
      return;
    }

    // 02/11 (user: shooting on the NPC's camera, the bullets must show): the arms and the weapon kept where the
    // player is (handInGame), the shots still from the muzzle
    VrGameCameraPose hand      = vrGrabCorrectHand(handInGame(right), glue[uint32_t(VrHand::Right)]);
    VrGameCameraPose otherHand = vrGrabCorrectHand(handInGame(left), glue[uint32_t(VrHand::Left)]);

    // 20/11 (user: "compare with the Vertibird": there the arms show): XRE locks the game's own fighting control (the field
    // fightingDisabled reads: the weapon away, the hands free at the controllers); the P-51 mod locks it with JIP's
    // DisablePlayerControlsAltEx 30591, not in that field, so the weapon came out in its cockpit and the arms were posed for it.
    // In the P-51 / Bronco cockpit view it is taken as locked too: the weapon put away, the hands free (d3d9.vrAircraftFreeHands)
    bool planeHands = vrAircraftCockpitView() && vrAircraftFreeHands() && !vrAircraftOwnHands();

    // 20/11 later (user: "a clicking noise that never stops"; the log: 88 put-aways, the game still reporting it out each time):
    // once per cockpit entry only (m_planePutAwayWait: 1 done this entry, 0 not yet)
    if (planeHands && m_weaponDrawn && VrWeaponDrawn::weaponOut() && m_planePutAwayWait == 0.0f) {
      m_planePutAwayWait = 1.0f;
      m_weaponDrawn->putAway();
      Logger::info("VR: Aircraft cockpit: the weapon put away once on entering, the hands free at the controllers (d3d9.vrAircraftFreeHands)");
    } else if (!planeHands) {
      m_planePutAwayWait = 0.0f;
    }

    VrFirstPersonMode mode = m_weaponDrawn && (m_weaponDrawn->playerHolstered() || m_weaponDrawn->fightingDisabled() || planeHands)
      ? VrFirstPersonMode::FreeHands
      : VrFirstPersonMode::Hands;

    // 01/11: left controller trigger holds breath and stabilizes the sniper scope
    vrScopeHoldBreath(input.hasActions && input.actions.isPressed(VrAction::Magazine), dt);

    // 01/11 (user: "remove the pull of my weapon in the slow motion"): vrBulletTimePullHand no longer called

    // 02/11: the right grip for the melee weapon held by the hands themselves
    m_weaponHand->setRightGrip(input.hasActions && input.actions.isPressed(VrAction::Grab));
    m_weaponHand->beginFrame(gameCamera, &hand, left.isActive ? &otherHand : nullptr,
      leftGripOnWeapon(input), mode, dt);
  }


  // 14/11: a line on the HUD (the game's own message), for the holsters
  static void holsterHudMessage(const std::string& text) {
    using ShowHudMessageFn = uint32_t (__cdecl*)(const char* text, uint32_t emotion, const char* image, const char* sound, float time, uint32_t instant);
    static const bool canSay = VrGameMemory::matches(VrGame::ShowHudMessage, VrGame::ShowHudMessagePrologue, sizeof(VrGame::ShowHudMessagePrologue));

    if (canSay && !text.empty())
      reinterpret_cast<ShowHudMessageFn>(VrGame::ShowHudMessage)(text.c_str(), VrGame::HudMessageSad, nullptr, nullptr, 2.0f, 0);
  }



  // 08/12 (desk0812; logs 0021-0027: with the game's window in front the external FSR 4 waited 12-21 ms for the GPU, with another
  // window in front 0.8 ms): the paced frames presented to the desktop window too (True, as before) or not at all (False: the window
  // keeps its last picture; the frame's work flushed to the GPU as the present did)
  void vrDesktopPresentConfigure(bool on) {
    g_desktopPresent = on;
    Logger::info(on ? "VR: Desktop window: the headset's frames also presented to the desktop window (d3d9.vrDesktopPresent)"
                    : "VR: Desktop window: the headset's frames NOT presented to the desktop window, only flushed (d3d9.vrDesktopPresent = False; desk0812)");
  }


  void vrFireCameraHoldConfigure(bool on) {
    g_fireCameraHold = on;
    Logger::info(on ? "VR: Fire camera: the game's camera kick of a shot kept out of the view and the body (d3d9.vrFireCameraHold)"
                    : "VR: Fire camera: the game's camera as it moves when firing (d3d9.vrFireCameraHold = False)");
  }


  void VrStereoRenderer::updateQuickWheel(const VrInputState& input, VrGameStateKind state) {
    if (!m_quickWheel)
      return;

    // 14/11 (MODWVR 1.1.5: "open the hotkey wheel, move to a numbered key and press ... to turn that holster off / on; press with nothing
    // selected to toggle Always Shown"): with the wheel open (right grip + trigger), A over a cell toggles that holster (back at its
    // place), A with no cell picked toggles the spheres' always shown; the wheel then closes using nothing. MODWVR's key is the
    // right trigger on the right stick's click wheel; here the right stick's click is V.A.T.S. (07/11) and the trigger holds the wheel
    {
      bool a = m_holsterKey[1];
      bool pressed = a && !m_holsterAWas;
      m_holsterAWas = a;

      if (pressed && m_quickWheel->isOpen() && vrHolsters8Enabled() && vrModwvrHolsterEnabled()) {
        VrHolsterPulse pulse;
        std::string message = m_holsters8.toggle(m_quickWheel->pickedSlot(), GetTickCount64(), pulse, 1);
        m_quickWheel->cancelChoice();
        m_backend.applyHaptic(VrHand::Right, pulse.amp, int64_t(pulse.seconds * 1.0e9f));
        holsterHudMessage(message);
      }
    }

    // 08/11 (the log: tilting back with the right stick opened the wheel, its menu mode stopping the flight): not in an aircraft
    if (state != VrGameStateKind::InGame || vrAircraftPiloting()) {
      m_quickWheel->close();
      return;
    }

    // 19/11 (d3d9.vrWheelBothHands): the wheel at the hand that opened it
    VrHand wheelHand = m_wheelHand == 0 ? VrHand::Left : VrHand::Right;
    const VrControllerState& right = input.controllers[uint32_t(wheelHand)];
    bool tracked = input.hasActions && right.isActive && m_hasHeadPose;

    const VrVector2& stick = input.actions.turn;

    // A weapon out in the right hand: a weapon chosen by the left hand is its second weapon
    int32_t mainType = -1;
    const uint8_t* mainForm = VrWeaponDrawn::equippedWeapon(mainType);
    bool mainOut = mainForm && m_weaponDrawn && !m_weaponDrawn->playerHolstered() && m_modwvrHolster.holder() != 0;

    VrQuickWheelInput wheel;
    wheel.head = tracked ? &m_headPose : nullptr;
    wheel.hand = tracked ? &right.gripPose : nullptr;
    wheel.manualReload = m_manualReload && m_manualReload->enabled();
    // 19/11 (user: "a weapon in EACH hand, as the purple holsters"): the left hand's choice always goes to the left hand, sticky
    wheel.offhand = m_wheelHand == 0;
    wheel.side    = m_wheelHand;
    wheel.hand    = tracked ? &right.gripPose : nullptr;
    wheel.held    = m_wheelHand == 0 ? m_wheelChordLeft : m_wheelChord;
    // 11/11: the right grip + trigger (renderFrame), no longer the right stick down
    (void) stick;

    switch (m_quickWheel->update(wheel)) {
      case VrQuickWheelEvent::Opened:
      case VrQuickWheelEvent::Picked:
        m_backend.applyHaptic(wheelHand, QuickTickHaptic, QuickTickDuration);
        break;

      case VrQuickWheelEvent::Used:
        m_backend.applyHaptic(wheelHand, QuickUsedHaptic, QuickUsedDuration);

        // 19/11: a weapon the left hand chose with one out in the right: its second weapon (MODWVR 1.1.6's dual wield / dual melee path)
        if (const VrHotKeyItem* pick = m_quickWheel->offhandPick()) {
          std::string why;

          // 22/11: the left hand already holds one (a melee one opens the wheel now): it goes back first, the one chosen takes its place
          if (vrOffhandHolds(0)) {
            vrOffhandDrop("put back for the one chosen on the wheel");
            Logger::info(str::format("VR: Wheel: the left hand's second weapon put back: '", pick->name, "' takes its place"));
          }

          if (vrOffhandBegin(0, -1, pick->form, pick->count, pick->name, mainOut, m_modwvrHolster.holder(), mainForm, why, true)) {
            Logger::info(str::format("VR: Wheel: '", pick->name, "' put in the LEFT hand (sticky: it stays with the grip open; squeeze the left grip at a holster to put it back)"));
          } else {
            m_backend.applyHaptic(VrHand::Left, NoRoundsHaptic, NoRoundsHapticDuration);
            Logger::info(str::format("VR: Wheel: '", pick->name, "' refused for the left hand: ", why));
          }
          break;
        }

        // A weapon chosen on the wheel comes into the hand
        if (m_quickWheel->drawsWeapon() && m_weaponDrawn && !vrModwvrHolsterEnabled())
          m_weaponDrawn->draw();
        break;

      case VrQuickWheelEvent::Failed:
        m_backend.applyHaptic(wheelHand, NoRoundsHaptic, NoRoundsHapticDuration);
        break;

      // 19/11 ("on the wheel, no way to be left with no weapon in the hand"): the hub's GUARDAR: the left hand's second weapon back to its holster; the right hand's
      // main weapon put away and unequipped (bare hands; with Troca de arma = Roleta an equipped weapon would come out again by itself)
      case VrQuickWheelEvent::PutAway: {
        m_backend.applyHaptic(wheelHand, QuickUsedHaptic, QuickUsedDuration);

        if (wheelHand == VrHand::Left) {
          if (vrOffhandHolds(0)) {
            vrOffhandDrop("put away from the wheel (GUARDAR)");
            Logger::info("VR: Wheel: the left hand's second weapon put away (GUARDAR)");
          } else {
            Logger::info("VR: Wheel: GUARDAR with the left hand: it holds nothing");
          }
        } else if (mainForm && mainType != 0) {
          static void* unequip = nullptr;
          static bool tried = false;

          if (!tried) {
            tried = true;
            unequip = vrNvseCompile("ref rWeap\nBegin Function { rWeap }\nplayer.UnequipItem rWeap 0 1\nEnd\n");
          }

          if (m_weaponDrawn)
            m_weaponDrawn->putAway();

          bool ran = unequip && vrNvseRun(unequip, const_cast<uint8_t*>(mainForm));
          Logger::info(str::format("VR: Wheel: the right hand's weapon put away and unequipped (GUARDAR): bare hands", ran ? "" : " (the unequip script did not run: only put away)"));
        } else if (vrOffhandHolds(0)) {
          // 22/11 (user: "I can't put away the weapon in the left hand"; log 22/11 L2816-2817: GUARDAR with the right hand bare did nothing while the left held
          // the Bozar): the right hand bare, GUARDAR puts the LEFT hand's second weapon away (its holster path, as the left-opened wheel's GUARDAR)
          vrOffhandDrop("put away from the right hand's wheel (GUARDAR, the right hand bare)");
          Logger::info("VR: Wheel: GUARDAR with the right hand bare: the LEFT hand's second weapon put away");
        } else {
          Logger::info("VR: Wheel: GUARDAR with the right hand: bare hands already");
        }
      } break;

      case VrQuickWheelEvent::Closed:
      case VrQuickWheelEvent::None:
        break;
    }
  }


  void VrStereoRenderer::updateAmmoChoice(const VrInputState& input, VrGameStateKind state) {
    bool inGame = state == VrGameStateKind::InGame && input.hasActions;
    bool down   = inGame && input.actions.isPressed(VrAction::Reload);
    bool pressed = down && !m_ammoButtonDown;
    m_ammoButtonDown = down;

    bool holds = inGame && m_manualReload && m_manualReload->holdsAmmo();

    // The press was kept from the game if the hand already held it
    if (pressed && holds && m_ammoInHand) {
      if (m_manualReload->cycleAmmo())
        m_backend.applyHaptic(VrHand::Left, QuickTickHaptic * 2.0f, QuickTickDuration);
      else
        m_backend.applyHaptic(VrHand::Left, NoRoundsHaptic, NoRoundsHapticDuration);
    }

    m_ammoInHand = holds;

    const VrControllerState& left = input.controllers[uint32_t(VrHand::Left)];

    if (!m_ammoLabel || !holds || !left.isActive || !m_hasHeadPose || !VrGameAmmo::available()) {
      if (m_ammoLabel)
        m_ammoLabel->hide();
      return;
    }

    // Only a weapon that takes several types says which one the hand holds
    std::vector<VrAmmoType> types = VrGameAmmo::types();
    const VrAmmoType* held = nullptr;
    bool more = false;

    for (const VrAmmoType& type : types) {
      if (type.form == m_manualReload->heldAmmo())
        held = &type;
      else if (type.held > 0)
        more = true;
    }

    if (types.size() < 2 || !held) {
      m_ammoLabel->hide();
      return;
    }

    m_ammoLabel->show(m_headPose, left.gripPose.position, held->name, held->held, more);
  }


  // 11/11 (user: "a server list like MODWVR's"): the co-op rooms' screen, opened by the main menu's Salas Online or the VR
  // menu's Online tab, at the main menu (the panel frame) and in game alike. While it is open every control is its own (the
  // game and its menus see none); once it closes, what was held stays away from the game until let go (the trigger that
  // pressed its button does not click the main menu under it)
  void VrStereoRenderer::updateLobbyScreen(VrInputState& input, VrGameStateKind state) {
    // 12/11: the co-op's VR text chat (vr_net_chat.cpp): its screen (opened from the VR menu's Online tab, the VR menu and
    // the rooms' screen closed first) and the lines heard; while its screen is open every control is its own
    if (m_painter)
      vrNetChatFrame(*m_painter, m_backend, m_gameImages, input, state, [this] {
        if (m_quickMenu && m_quickMenu->isOpen())
          m_quickMenu->close();

        if (m_lobbyScreen && m_lobbyScreen->isOpen())
          m_lobbyScreen->close("the chat screen opened");

        if (m_pvpScreen && m_pvpScreen->isOpen())
          m_pvpScreen->close("the chat screen opened");
      });

    // 12/11 (user: "[ Trocar Pip-Boy ]" as the Select Pip-Boy did): the panel of the Pip-Boys carried (vr_pipboy_select.cpp),
    // asked by vr_pipboy_kit.cpp when it is equipped from Apparel; while it is open every control is its own
    if (m_painter)
      vrPipBoySelectFrame(*m_painter, m_backend, m_gameImages, input, state, [this] {
        if (m_quickMenu && m_quickMenu->isOpen())
          m_quickMenu->close();

        if (m_lobbyScreen && m_lobbyScreen->isOpen())
          m_lobbyScreen->close("the Pip-Boy panel opened");

        if (m_pvpScreen && m_pvpScreen->isOpen())
          m_pvpScreen->close("the Pip-Boy panel opened");
      });

    // 30/11 (user: a separate floating menu to call the vehicles): the vehicle menu (vr_vehicle_menu.cpp), opened by Y+A on foot or the VR
    // menu's Veiculos row; while it is open every control is its own
    if (m_painter)
      vrVehicleMenuFrame(*m_painter, m_backend, m_gameImages, input, state, [this] {
        if (m_quickMenu && m_quickMenu->isOpen())
          m_quickMenu->close();

        if (m_lobbyScreen && m_lobbyScreen->isOpen())
          m_lobbyScreen->close("the vehicle menu opened");

        if (m_pvpScreen && m_pvpScreen->isOpen())
          m_pvpScreen->close("the vehicle menu opened");
      });

    // 02/12 (user: New Vegas Drivables' F10 menu in the headset, used with the lasers): its panel's lasers, A Enter, B Esc; while it is
    // shown every control is its own (vr_foreign_menu.cpp)
    if (!vrVehicleMenuOpen())
      vrForeignMenuFrame(m_backend, input, state);

    // 12/11 (user: a host / session panel like MODWVR's): the co-op session's panel (vr_host_panel.cpp), opened from the VR menu's
    // Online tab; while it is open every control is its own
    if (m_painter)
      vrHostPanelFrame(*m_painter, m_backend, m_gameImages, input, state, [this] {
        if (m_quickMenu && m_quickMenu->isOpen())
          m_quickMenu->close();

        if (m_lobbyScreen && m_lobbyScreen->isOpen())
          m_lobbyScreen->close("the host panel opened");

        if (m_pvpScreen && m_pvpScreen->isOpen())
          m_pvpScreen->close("the host panel opened");
      });

    if (!m_lobbyScreen)
      return;

    bool usable = input.isHeadTracked && m_lobbyScreen->usable();

    if (usable)
      vrNetLobbyScreenAlive();

    std::string from;

    if (vrNetLobbyScreenTakeRequest(from)) {
      if (!usable) {
        Logger::warn(str::format("VR: Net: Lobby screen: asked (", from, ") but it cannot be shown now (head tracked ", input.isHeadTracked ? 1 : 0,
          ", font and drawing ", m_lobbyScreen->usable() ? 1 : 0, "): not opened"));
      } else {
        if (m_quickMenu && m_quickMenu->isOpen())
          m_quickMenu->close();

        if (m_pvpScreen)
          m_pvpScreen->close("the rooms screen opened");

        m_lobbyScreen->open(input.headPose, from);
      }
    }

    // 15/11 (PvP stage 1): the PvP screen, asked by the main menu's PvP, the rooms screen's PVP button or the VR menu; never
    // open with the rooms screen. Closed while the PvP character loads, it opens again by itself in the lobby (or to show
    // NVCoop's failure): wantsReopen follows NVCoop's PvP phase, so nothing waits forever
    std::string pvpFrom;

    if (m_pvpScreen && vrNetPvpScreenTakeRequest(pvpFrom)) {
      if (!input.isHeadTracked || !m_pvpScreen->usable()) {
        Logger::warn(str::format("VR: PvP: screen asked (", pvpFrom, ") but it cannot be shown now (head tracked ", input.isHeadTracked ? 1 : 0, ")"));
      } else {
        if (m_quickMenu && m_quickMenu->isOpen())
          m_quickMenu->close();

        m_lobbyScreen->close("the PvP screen opened");
        m_pvpScreen->open(input.headPose, pvpFrom);
      }
    }

    if (m_pvpScreen && usable && m_pvpScreen->usable() && m_pvpScreen->wantsReopen()) {
      if (m_quickMenu && m_quickMenu->isOpen())
        m_quickMenu->close();

      m_lobbyScreen->close("the PvP screen opened");
      m_pvpScreen->open(input.headPose, "the PvP room's lobby is up");
    }

    // 16/11 (user: "when the match ends nothing happens"): the round's results open by themselves, for everyone
    if (m_pvpScreen && usable && m_pvpScreen->usable() && m_pvpScreen->wantsResults()) {
      if (m_quickMenu && m_quickMenu->isOpen())
        m_quickMenu->close();

      m_lobbyScreen->close("the PvP results opened");
      m_pvpScreen->open(input.headPose, "the round's results");
    }

    // 16/11 (MODWVR's death screen): our death in a running match opens the scoreboard with class / look / mic; the
    // respawn closes it
    if (m_pvpScreen && usable && m_pvpScreen->usable() && !(m_pvpFeedback && m_pvpFeedback->deathCamBusy())
        && m_pvpScreen->wantsDeathScreen()) {
      if (m_quickMenu && m_quickMenu->isOpen())
        m_quickMenu->close();

      m_lobbyScreen->close("the PvP death screen opened");
      m_pvpScreen->open(input.headPose, "our death in the match");
    }

    if (m_pvpScreen && m_lobbyScreen->isOpen() && m_pvpScreen->isOpen())
      m_pvpScreen->close("the rooms screen opened");

    // In a PvP match (its lobby included) the Wait press shows the scoreboard; the game's sleep/wait never opens
    VrMatchSnapshot pvpMatch;
    bool inMatch = m_pvpScreen && vrNetMatchSnapshot(pvpMatch) && state == VrGameStateKind::InGame;
    m_controls.setWaitToScoreboard(inMatch);

    if (m_pvpScreen) {
      // 16/11 (user: "the Y scoreboard: mute, kick and the mic too"): Y in a match opens the PvP screen's scoreboard (its
      // MUDO/KICK per player and MIC), Y again or B closes it
      if (m_controls.takeScoreboardPress() && inMatch && input.isHeadTracked && !m_pvpScreen->isOpen()) {
        if (m_quickMenu && m_quickMenu->isOpen())
          m_quickMenu->close();
        m_lobbyScreen->close("the PvP scoreboard opened");
        m_pvpScreen->openScoreboard(input.headPose);
      }

      m_pvpScreen->updateScoreboard(inMatch);
      // 16/11: the match's HUD (clock, score, streak, kill feed)
      m_pvpScreen->updateHud(input.isHeadTracked ? &input.headPose : nullptr, inMatch);
    }

    bool pvpWasOpen = m_pvpScreen && m_pvpScreen->isOpen();

    // Y (the pause held / the Wait tap) pressed again closes the scoreboard opened by it
    bool yNow = input.hasActions && (input.actions.isPressed(VrAction::PauseHold) || input.actions.isPressed(VrAction::Wait));
    if (pvpWasOpen && yNow && !m_pvpYWas && m_pvpScreen->openedAsScoreboard()) {
      m_pvpScreen->close("Y (scoreboard)");
      pvpWasOpen = false;
    }
    m_pvpYWas = yNow;

    if (pvpWasOpen) {
      const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
      const VrPose* aims[VrHandCount] = { };
      bool triggers[VrHandCount] = { };
      bool back = false;

      if (input.hasActions) {
        aims[uint32_t(VrHand::Left)]      = left.isActive ? &left.aimPose : nullptr;
        aims[uint32_t(VrHand::Right)]     = right.isActive ? &right.aimPose : nullptr;
        triggers[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::Magazine) || input.actions.isPressed(VrAction::MenuLeftTrigger);
        triggers[uint32_t(VrHand::Right)] = input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::MenuSelect)
          || input.actions.isPressed(VrAction::MenuRightTrigger);
        back = input.actions.isPressed(VrAction::MenuBack) || input.actions.isPressed(VrAction::Jump);
      }

      m_pvpScreen->update(aims, triggers, back, state == VrGameStateKind::MainMenu);
    }

    bool wasOpen = m_lobbyScreen->isOpen();

    if (wasOpen) {
      const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
      const VrPose* aims[VrHandCount] = { };
      bool triggers[VrHandCount] = { };
      bool back = false;

      if (input.hasActions) {
        aims[uint32_t(VrHand::Left)]      = left.isActive ? &left.aimPose : nullptr;
        aims[uint32_t(VrHand::Right)]     = right.isActive ? &right.aimPose : nullptr;
        triggers[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::Magazine) || input.actions.isPressed(VrAction::MenuLeftTrigger);
        triggers[uint32_t(VrHand::Right)] = input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::MenuSelect)
          || input.actions.isPressed(VrAction::MenuRightTrigger);
        back = input.actions.isPressed(VrAction::MenuBack) || input.actions.isPressed(VrAction::Jump);
      }

      m_lobbyScreen->update(aims, triggers, back, state == VrGameStateKind::MainMenu);
    }

    if (wasOpen || m_lobbyScreen->isOpen() || pvpWasOpen || (m_pvpScreen && m_pvpScreen->isOpen())) {
      m_lobbyEat = input.actions.pressed;
      input.actions = VrActionState();
    } else if (m_lobbyEat) {
      m_lobbyEat &= input.actions.pressed;
      input.actions.pressed &= ~m_lobbyEat;
    }
  }


  void VrStereoRenderer::hideQuickPanels() {
    if (m_quickWheel)
      m_quickWheel->close();

    if (m_ammoLabel)
      m_ammoLabel->hide();

    if (m_netTags)
      m_netTags->hide();
  }


  void VrStereoRenderer::updateNetTags(VrGameStateKind state) {
    if (!m_netTags)
      return;

    if (state != VrGameStateKind::InGame || !m_hasHeadPose || !m_hasReference) {
      m_netTags->hide();
      return;
    }

    VrPose reference = m_reference;
    VrGameCameraPose camera = m_gameCameraPose;
    m_netTags->update(m_headPose, [&reference, &camera] (const VrVector3& world) {
      return vrTransformPoint(reference, vrComputeGamePointInReference(camera, world, VrGameUnitsPerMetre));
    }, vrOptionsMenuEnglish(), vrOptionsNetNameTags());
  }


  bool VrStereoRenderer::placeCarriedBy(uint32_t hand) const {
    return hand < 2 && (m_holsters8.carriedSlot(hand) >= 0 || m_modwvrHolster.carriedHip(hand) >= 0 || m_neckHold[hand].armed || (hand == 0 && m_pouchHold.armed));
  }


  // 14/11 (user: "how the f*** do I remove an old sphere, MODWVR's guy lets you"): while a hand carries a place or a holster (the 3 s hold, the
  // ball in the hand), A (right) / X (left) of THAT hand turns it off: no ball, no zone, no hold; strong pulse and a line on the HUD; back on
  // in the VR menu (Coldres / Lugares do corpo). The key is kept from the game while it carries
  void VrStereoRenderer::updatePlaceRemoval(const VrInputState& input) {
    for (uint32_t h = 0; h < 2; h++) {
      bool key = m_holsterKey[h];
      bool press = key && !m_removeKeyWas[h];
      m_removeKeyWas[h] = key;

      if (!press || !input.hasActions)
        continue;

      bool english = vrOptionsMenuEnglish();
      std::string message;
      int32_t slot = m_holsters8.carriedSlot(h);
      int32_t hip  = m_modwvrHolster.carriedHip(h);

      if (slot >= 0) {
        vrSetHolsters8On(uint32_t(slot), false);
        message = english ? str::format("Holster ", slot + 1, " off - back on in the VR menu > Holsters")
                          : str::format("Coldre ", slot + 1, " desligado - religue no menu VR > Coldres");
      } else if (hip >= 0) {
        vrSetBodySlotOn(hip ? VrBodySlot::RightHip : VrBodySlot::LeftHip, false);
        m_modwvrHolster.dropHipHold(h);
        message = english ? str::format(hip ? "Right" : "Left", " hip off - back on in the VR menu > Body places")
                          : str::format("Quadril ", hip ? "direito" : "esquerdo", " desligado - religue no menu VR > Lugares do corpo");
      } else if (m_neckHold[h].armed) {
        vrSetBodySlotOn(VrBodySlot::Neck, false);
        m_neckHold[h] = VrSlotHold();
        message = english ? "Neck (stimpak) off - back on in the VR menu > Body places" : "Pescoço (estimulante) desligado - religue no menu VR > Lugares do corpo";
      } else if (h == 0 && m_pouchHold.armed) {
        vrSetBodySlotOn(VrBodySlot::Pouch, false);
        m_pouchHold = VrSlotHold();
        message = english ? "Ammo pouch off - back on in the VR menu > Body places" : "Bolsa de munição desligada - religue no menu VR > Lugares do corpo";
      } else {
        continue;
      }

      m_backend.applyHaptic(h == 0 ? VrHand::Left : VrHand::Right, 1.0f, 300'000'000);
      holsterHudMessage(message);
      Logger::info(str::format("VR: Body slots: ", h ? "A" : "X", " pressed while carrying: ", message));
    }
  }


  bool VrStereoRenderer::handAtHolster(VrHand hand) const {
    // 17/11: the wheel only: no holster holds a grip
    if (vrOptionsWeaponSwap() == 1)
      return false;

    if (vrModwvrHolsterEnabled())
      return m_modwvrHolster.takesGrip(uint32_t(hand)) || m_holsters8.takesGrip(uint32_t(hand));

    return hand == VrHand::Right && m_holster.atHolster();
  }


  // 18/11: the body's bones (and, for holsters8-body.json, the joints and the ground), taken when the body was posed as offsets from the head with their own axes, put at the
  // head as it is now: the holsters' update runs before this frame's body is posed, and the world moves between the frames (walking backwards left them behind)
  void VrStereoRenderer::fillHolsterBones(VrHolsters8Input& h8, const VrVector3& head) const {
    for (uint32_t a = 0; a < 10; a++) {
      const AnchorTrack& track = m_anchorTrack[a];
      h8.anchor[a].known = track.known;

      if (track.known) {
        h8.anchor[a].at    = head + track.fromHead;
        h8.anchor[a].metre = track.metre;

        for (uint32_t k = 0; k < 3; k++)
          h8.anchor[a].axis[k] = track.axis[k];
      }
    }

    for (uint32_t j = 0; j < VrPlayerBody::JointCount && j < VrHolsters8Input::JointCount; j++) {
      const AnchorTrack& track = m_jointTrack[j];
      h8.joint[j].known = track.known;

      if (track.known) {
        h8.joint[j].at    = head + track.fromHead;
        h8.joint[j].metre = track.metre;
        h8.jointScale[j]  = track.scale;

        for (uint32_t k = 0; k < 3; k++)
          h8.joint[j].axis[k] = track.axis[k];
      }
    }

    h8.groundKnown = m_groundTrack.known;
    h8.ground      = head + m_groundTrack.fromHead;
    h8.bodyScale   = m_groundTrack.scale;
  }


  // 18/11 (user: the stim / pouch on the bones did nothing; the logs: "Troca de arma = Roleta: no holsters" and never "bone-anchored holsters placed"): with the wheel only
  // (or a hand-to-hand weapon, or d3d9.vrHolsters8 = False) updateModwvrHolster and so the holsters' update never ran, and neither did the stim's and the pouch's places on the
  // bones, their move into holsters8.ini nor holsters8-body.json. When it did not run this frame, the places alone are kept up to date (no holster gesture, no sphere)
  void VrStereoRenderer::updateHolsterPlaces(const VrInputState& input, VrGameStateKind state) {
    // 07/12 (Visible Holsters): when the holsters' own update did not run it (the wheel only, a hand-to-hand weapon, MODWVR's holsters off), the
    // weapons are still shown on the body; no grip is taken
    if (!g_visHolstersRan) {
      uintptr_t pcv = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      bool thirdv = pcv && *reinterpret_cast<const uint8_t*>(pcv + VrGame::PlayerThirdPerson);
      bool vrMenuOpen = m_quickMenu && m_quickMenu->isOpen();
      int32_t typev = -1;
      VrModwvrHolsterInput iv;
      iv.active    = state == VrGameStateKind::InGame && input.isHeadTracked && m_hasReference && pcv && !thirdv
        && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) == 0 && !vrTitanModeActive() && !vrAircraftPiloting();
      iv.now       = GetTickCount64();
      iv.recentred = input.recentred;
      iv.head      = input.headPose;
      iv.weapon    = VrWeaponDrawn::equippedWeapon(typev);
      iv.type      = typev;
      iv.out       = VrWeaponDrawn::weaponOut();
      iv.action    = VrWeaponDrawn::playerAction();

      for (uint32_t h = 0; h < 2; h++) {
        iv.tracked[h] = input.controllers[h].isActive;
        iv.hand[h]    = input.controllers[h].gripPose;
      }

      VrVisHolsterInput vi;
      visHolsterFill(vi, m_holsters8, m_modwvrHolster, iv);
      vi.active    = iv.active && !vrMenuOpen && !vrCreatureRiding() && !m_riding && m_chuteState == 0;
      vi.menu      = state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy || vrMenuOpen;
      vi.sceneMenu = state == VrGameStateKind::Menu;   // 07/12: the selfie view's copy let go of (a load starts from a game menu)
      vi.grips     = false;
      vi.axesKnown = iv.active && m_modwvrHolster.bodyAxes(iv, vi.forward, vi.right);
      vi.toGame    = [this] (const VrVector3& p) { return trackingPointInGame(p); };
      vrVisHolstersUpdate(vi);
    }

    g_visHolstersRan = false;

    if (m_holsters8Ran) {
      m_holsters8Ran = false;
      return;
    }

    uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    bool thirdPerson = pc && *reinterpret_cast<const uint8_t*>(pc + VrGame::PlayerThirdPerson);

    VrModwvrHolsterInput in;
    in.active    = state == VrGameStateKind::InGame && input.isHeadTracked && m_hasReference && pc && (!thirdPerson || vrPowerArmorThirdHolsters())
      && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) == 0 && !vrTitanModeActive() && !vrAircraftPiloting();
    in.now       = GetTickCount64();
    in.recentred = input.recentred;
    in.head      = input.headPose;

    VrHolsters8Input h8;
    h8.active    = in.active;
    h8.now       = in.now;
    h8.recentred = in.recentred;
    h8.head      = in.head;
    h8.axesKnown = in.active && m_modwvrHolster.trackBody(in, h8.forward, h8.right);
    vrHitchMark("holster places: the input");
    fillHolsterBones(h8, in.head.position);
    vrHitchMark("holster places: their bones filled");
    m_holsters8.updatePlaces(h8);
  }


  void VrStereoRenderer::updateModwvrHolster(const VrInputState& input, VrGameStateKind state) {
    int32_t type = -1;
    const uint8_t* weapon = VrWeaponDrawn::equippedWeapon(type);
    const auto& controllers = input.controllers;
    uint64_t now = GetTickCount64();

    uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    bool thirdPerson = pc && *reinterpret_cast<const uint8_t*>(pc + VrGame::PlayerThirdPerson);

    VrModwvrHolsterInput in;
    // §2.2 (fnv-re/modwvr-exato-coldre-troca.md): in game, first person, no V.A.T.S., no Pip-Boy; piloting or flying
    // the grips are theirs
    // 18/11 (d3d9.vrPowerArmorThirdHolsters): also in the power armour's third person (the hands in tracking space, as always; no spheres)
    in.active    = state == VrGameStateKind::InGame && input.hasActions && input.isHeadTracked && m_hasReference
      && (!thirdPerson || vrPowerArmorThirdHolsters()) && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) == 0
      && !vrTitanModeActive() && !vrAircraftPiloting();

    // 10/11 (user: boarded the Titan, it bugged, could not pilot it; the log: "Titan Machine Gun" drawn by
    // TitanFallout's script, then "out with no hand on it (the game drew it): put away" before the piloting began):
    // the Titan's own guns are never the holster's (put away, the script takes the player out of the Titan)
    if (weapon && VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon) + VrGame::WeaponFullName, sizeof(uintptr_t))) {
      const char* name = *reinterpret_cast<const char* const*>(weapon + VrGame::WeaponFullName);

      if (name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 8) && std::strstr(name, "Titan") && !std::strstr(name, "Marker")) {
        static bool said = false;

        if (in.active && !said) {
          said = true;
          Logger::info("VR: Holster: the Titan's gun is out: left to TitanFallout (not put away)");
        }

        // 11/11 (user: "I had to press a button for it to pilot; I want it to pilot as soon as I get in"; the log:
        // TitanFallout equips the Titan's gun but leaves it put away, and the piloting begins with the gun in the
        // hand): in game with the Titan's gun equipped and put away, it is drawn at once.
        // 11/11 (the review M5: it was drawn every 0.5 s for ever, also on a guest, where TitanFallout's scripts do not run
        // and the gun is never taken off, and when equipped from the Pip-Boy: it could not be put away): only in the 5 s
        // after the Titan's gun came into the hand, at most 6 times, and only as the holster would (in.active: first
        // person, no V.A.T.S., not piloting nor in the Titan)
        static const uint8_t* titanGun = nullptr;
        static uint64_t titanGunSince = 0, titanGunSeen = 0, titanLastAsk = 0;
        static uint32_t titanAsks = 0;

        if (weapon != titanGun || now - titanGunSeen > 1000) {
          titanGun = weapon;
          titanGunSince = now;
          titanAsks = 0;
        }

        titanGunSeen = now;

        if (in.active && m_weaponDrawn && !VrWeaponDrawn::weaponOut() && now - titanGunSince < 5000 && titanAsks < 6
         && now - titanLastAsk > 500) {
          titanLastAsk = now;
          titanAsks++;
          Logger::info(str::format("VR: Titan: the Titan's gun is equipped but put away (TitanFallout's way in): drawn so the piloting begins (",
            titanAsks, " of 6", titanAsks == 6 ? "; no more" : "", ")"));
          m_weaponDrawn->draw();
        }

        in.active = false;
      }
    }

    in.now       = now;
    in.recentred = input.recentred;
    in.head      = input.headPose;
    in.weapon    = weapon;
    in.type      = type;
    in.out       = VrWeaponDrawn::weaponOut();
    in.action    = VrWeaponDrawn::playerAction();
    in.throwing  = m_handThrow && m_handThrow->leftHandBusy();
    in.grip[0]   = input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip) && !vrOffhandHolds(0);
    in.grip[1]   = input.hasActions && input.actions.isPressed(VrAction::Grab) && !vrOffhandHolds(1);

    for (uint32_t h = 0; h < 2; h++) {
      // 13/11 (co-op PvP): a hand torn off draws, holds and supports nothing
      in.tracked[h] = controllers[h].isActive && !vrPvpHandLost(h);
      in.hand[h]    = controllers[h].gripPose;
    }

    // A hand taking something else draws nothing (MODWVR 0x10189C20 grabbing, 0x1025AF30 a reload's part)
    in.busy[1] = m_rightHandAtPipBoy || (m_quickWheel && m_quickWheel->isOpen()) || vrNpcTouchHolds(1)
      || (m_physicsGrab && m_physicsGrab->holds(VrHand::Right));
    in.busy[0] = vrNpcTouchHolds(0) || (m_physicsGrab && m_physicsGrab->holds(VrHand::Left))
      || (m_manualReload && m_manualReload->leftHandBusy() && !m_reloadSwapped) || (m_handThrow && m_handThrow->leftHandBusy());
    // 17/11 (MODWVR §7.3 HoldsReloadPart(S)): the reload's part held by the RIGHT hand (the gun in the left, the roles swapped): that hand supports / draws nothing
    if (m_reloadSwapped && m_manualReload && m_manualReload->leftHandBusy())
      in.busy[1] = true;

    // 20/11 (d3d9.vrReloadLeftHandGun; MODWVR 1.1.6: its support latch 0x101F5680 is refused while HandTaken(S) 0x1000D422 -> 0x103BC300, the reload hand
    // reserved near the MAGAZINE (flag 0x119D92D9, set at 0x103A9F61 with the status "MAGAZINE ")): the RIGHT hand within the magazine's reach of the well of the
    // gun in the LEFT hand takes no NEW support (ours latched it 10 cm from the barrel's line, and the latched support turned the magazine off: no eject, no
    // insert); a support already latched stays (MODWVR keeps a latch while its grip stays closed) but the magazine there still works (MODWVR's exception for the
    // magazine release with the support latched, modwvr-exato-ferrolho.md §3.3): see updateManualReload's leftOnWeapon
    m_rightAtLeftGunWell = m_reloadSwapped && vrReloadLeftHandGun() && rightNearLeftGunWell(controllers.data());

    // §7.3 the other hand on the weapon (the support): its grip closed on it (7 cm the first 3 frames after closing,
    // then 3.7 cm from its surface: here the barrel's line, 3 cm more), held while that grip stays closed
    int32_t supportHand = m_modwvrHolster.weaponLeft() ? 1 : 0;
    bool supportGrip = in.grip[supportHand] && in.tracked[supportHand];
    m_ttSupportFrames = supportGrip ? (m_ttSupportGripWas ? m_ttSupportFrames + 1 : 0) : 0;
    m_ttSupportGripWas = supportGrip;

    VrGameCameraPose frame;
    bool hasFrame = in.out && m_weaponHand && m_weaponHand->modwvrWeaponFrame(frame);

    if (!supportGrip || in.busy[supportHand]) {
      m_ttSupport = false;
    } else if (!m_ttSupport && hasFrame && !(supportHand == 1 && m_rightAtLeftGunWell)) {
      VrVector3 at = handInGame(controllers[supportHand]).position;
      VrVector3 muzzle, way;
      VrVector3 handle = frame.position;
      VrVector3 tip    = m_weaponHand->modwvrAimRay(muzzle, way) ? muzzle : handle + frame.forward * (0.4f * VrGameUnitsPerMetre);
      VrVector3 along  = tip - handle;
      float length = vrDot(along, along);
      float t = length > 1e-6f ? std::clamp(vrDot(at - handle, along) / length, 0.0f, 1.0f) : 0.0f;
      float reach = (m_ttSupportFrames <= 3 ? 0.10f : 0.067f) * VrGameUnitsPerMetre;
      m_ttSupport = vrLength(handle + along * t - at) <= reach
        || (supportHand == 0 && m_weaponHand->leftHandOnWeapon());
    }

    in.support = m_ttSupport;
    // 11/11 (user: adjusting the magazines meant pulling the gun from the back, its grip held): the magazine editor on,
    // the gun stays in the right hand with its grip open (the editor's right grip drags the magazine)
    in.editHold = vrGripEdit();

    // §7.4 each hand's distance from the weapon's handle (the frame its hand has)
    for (uint32_t h = 0; h < 2; h++)
      in.handle[h] = hasFrame && in.tracked[h]
        ? vrLength(handInGame(controllers[h]).position - frame.position) / VrGameUnitsPerMetre : 1e9f;

    // 13/11 (co-op PvP): the right arm torn off with a gun in it: the gun to the left hand (MODWVR's passing), 0.8 s for
    // the left grip to take it (else let go, as an open grip lets go; drawn again by the left hand from a holster)
    {
      static bool rightWasLost = false;
      bool rightLost = vrPvpHandLost(1);

      if (rightLost && !rightWasLost)
        Logger::info(str::format("VR: PvP: the right arm torn off: the weapon ", m_modwvrHolster.passToLeft(800)));
      else if (!rightLost && rightWasLost)
        Logger::info(str::format("VR: PvP: the right arm back: the weapon stays in the hand that has it (", m_modwvrHolster.holder() == 0 ? "the left" : m_modwvrHolster.holder() == 1 ? "the right" : "none",
          "); MODWVR's passing gives it back to the right hand"));

      rightWasLost = rightLost;
    }

    // 14/11 (user: "they get in the way when mounted in some actions"): riding a creature, in the Vertibird's seat, in another player's aircraft,
    // under the parachute: no holster ball, no holster / place grab zone (the grips are the ride's), once per entry in the log
    bool vehicleNow = false;
    const char* vehicleWhy = nullptr;
    {
      VrGameCameraPose seatA, seatB;

      if (vrCreatureRiding() || vrCreatureRideOwnsGrips())
        vehicleWhy = "riding a creature";
      else if (m_riding || (m_aircraft.kind() == VrAircraft::Kind::Vertibird && m_aircraft.cockpitPose(seatA)))
        vehicleWhy = "in the Vertibird";
      else if (vrNetRideSeat(seatB))
        vehicleWhy = "in another player's aircraft";
      else if (m_chuteState != 0)
        vehicleWhy = "under the parachute";
      else if (vrTitanModeActive() || vrAircraftPiloting())
        vehicleWhy = "in a Titan / aircraft";

      vehicleNow = vehicleWhy != nullptr;
      static bool wasVehicle = false;

      if (vehicleNow != wasVehicle) {
        wasVehicle = vehicleNow;
        Logger::info(vehicleNow ? str::format("VR: Holsters: ", vehicleWhy, ": no holster balls, no holster / place grab zones (the grips are the ride's)")
                                : std::string("VR: Holsters: no longer mounted: the holsters and their zones are back"));
      }
    }

    in.zonesOff = vehicleNow;

    // 07/12 (armasolta0712; vr_gun_loose.cpp, logic adapted from cyberpunk-vr-port, MIT): the firearm let go out of a holster flies as our copy with
    // its own physics; the game keeps it drawn and hidden in the hand (looseKeep). Before the holsters: a grip closed to catch it draws nothing
    {
      static auto looseLast = std::chrono::steady_clock::now();
      auto looseNow = std::chrono::steady_clock::now();
      VrLooseGunInput li;
      li.inGame  = state == VrGameStateKind::InGame;
      li.active  = in.active;
      li.stopWhy = vehicleWhy;
      li.weapon  = weapon;
      li.type    = type;
      li.out     = in.out;
      li.shown   = m_modwvrHolster.visible();
      li.holder  = m_modwvrHolster.holder();
      li.inHand  = m_modwvrHolster.hold() == VrModwvrHold::Hand;
      li.dt      = std::chrono::duration<float>(looseNow - looseLast).count();
      looseLast  = looseNow;

      if (m_weaponHand && in.out && li.shown && li.inHand)
        li.poseKnown = m_weaponHand->selfieWeapon(li.pose, li.poseScale, li.poseHand);

      for (uint32_t h = 0; h < 2; h++) {
        li.tracked[h]   = in.tracked[h];
        li.hand[h]      = handInGame(controllers[h]);
        li.grip[h]      = in.grip[h];
        li.busy[h]      = in.busy[h];
        li.atHolster[h] = in.tracked[h] && handAtHolster(VrHand(h));
      }

      VrLooseGunOutput lg = vrLooseGunFrame(li);
      bool loose = vrLooseGunActive();

      for (uint32_t h = 0; h < 2; h++)
        in.busy[h] = in.busy[h] || ((loose || lg.catchHand >= 0) && lg.claim[h]);

      if (loose || lg.catchHand >= 0) {
        in.support  = false;
        m_ttSupport = false;
      }

      in.looseKeep = lg.keep;

      if (lg.catchHand >= 0) {
        m_modwvrHolster.catchLoose(uint32_t(lg.catchHand), weapon);

        if (m_weaponHand)
          m_weaponHand->forgetModwvrPlace();
      }

      if (lg.pulseHand >= 0)
        m_backend.applyHaptic(VrHand(lg.pulseHand), lg.pulseAmp, int64_t(lg.pulseSec * 1.0e9f));
    }

    // 07/12 (Visible Holsters): the body's heading the numbered holsters used this frame
    bool      visAxes  = false;
    VrVector3 visFwd   = { 0.0f, 0.0f, -1.0f };
    VrVector3 visRight = { 1.0f, 0.0f, 0.0f };

    // 14/11: MODWVR 1.1.5's eight numbered holsters (vr_holsters8.cpp): before the shoulder / hip draw, which they take precedence over
    if (vrHolsters8Enabled()) {
      VrHolsters8Input h8;
      h8.active    = in.active && !vehicleNow;
      h8.now       = in.now;
      h8.recentred = in.recentred;
      h8.head      = in.head;
      h8.weaponOut = in.out;
      h8.weapon    = in.weapon;
      h8.type      = in.type;
      h8.action    = in.action;
      h8.editHold  = in.editHold;
      // 14/11 (user: the spheres trail when walking): the body's heading kept every frame (d3d9.vrHolsters8BodyYaw), not only on a press
      if (vrHolsters8BodyYaw()) {
        h8.axesKnown = in.active && m_modwvrHolster.trackBody(in, h8.forward, h8.right);
      } else {
        h8.axesKnown = in.active && m_modwvrHolster.bodyAxes(in, h8.forward, h8.right);
      }

      visAxes  = h8.axesKnown;
      visFwd   = h8.forward;
      visRight = h8.right;

      for (uint32_t h = 0; h < 2; h++) {
        h8.tracked[h] = in.tracked[h];
        h8.hand[h]    = in.hand[h];
        h8.grip[h]    = in.grip[h] && !vrOffhandHolds(h);
        // The grip is a weapon's (held or being drawn) or another system's: no pull / move starts
        h8.busy[h]    = in.busy[h] || m_modwvrHolster.takesGrip(h);
        h8.key[h]     = m_holsterKey[h];
      }

      // 17/11: the body's bones as an offset from the head with their own axes, put at the head as it is now (18/11: fillHolsterBones, shared with updateHolsterPlaces)
      vrHitchMark("holsters: the 8 holsters' input");
      fillHolsterBones(h8, in.head.position);
      vrHitchMark("holsters: their bones filled");
      // 18/11: this frame's holsters' update ran (updateHolsterPlaces does nothing then)
      m_holsters8Ran = true;

      VrHolsters8Output o8 = m_holsters8.update(h8);
      vrHitchMark("holsters: the 8 holsters' update");

      // 16/11 (MODWVR 1.1.6's dual wield): a gun pulled while a weapon is out is the second gun
      if (o8.offhandHand >= 0) {
        std::string why;

        if (!vrOffhandBegin(uint32_t(o8.offhandHand), o8.offhandSlot, o8.offhandForm, o8.offhandCount, o8.offhandName, in.out, m_modwvrHolster.holder(),
              static_cast<const uint8_t*>(weapon), why)) {
          m_backend.applyHaptic(VrHand(o8.offhandHand), 0.15f, 20'000'000);
          Logger::info(str::format("VR: [offhand] '", o8.offhandName, "' pulled from holster ", o8.offhandSlot + 1, " refused as a second gun: ", why));
        } else {
          m_backend.applyHaptic(VrHand(o8.offhandHand), 0.35f, 40'000'000);
        }
      }

      // 14/11 (vr_filthy_snacks): a drink used by hold A / X leaves its empty bottle
      for (uint32_t h = 0; h < 2; h++)
        m_snackUsed[h] = m_snackUsed[h] || o8.usedHand[h];

      for (uint32_t p = 0; p < o8.pulseCount; p++)
        m_backend.applyHaptic(VrHand(o8.pulses[p].hand), o8.pulses[p].amp, int64_t(o8.pulses[p].seconds * 1.0e9f));

      if (!o8.message.empty())
        holsterHudMessage(o8.message);

      if (o8.drawHand >= 0 && !m_modwvrHolster.beginDraw(uint32_t(o8.drawHand), now, type, in.out))
        Logger::info("VR: Holsters: the weapon from the holster could not be drawn (a draw is waiting, or no holster type): left");

      for (uint32_t h = 0; h < 2; h++)
        in.busy[h] = in.busy[h] || m_holsters8.takesGrip(h);

      in.weaponBound = m_holsters8.weaponBound(weapon);

      // The purple balls and the numbers (the spheres: always, or 3 s after a change, or while one is moved)
      VrHolsterView view = m_holsters8.view();

      for (uint32_t i = 0; i < VrHolsterCount; i++) {
        // 07/12 (Visible Holsters' WeaponsReplaceHolsterBalls): a holster that shows its weapon has no ball
        if (view.visible[i] && vrHolsterSpheres() && !vrVisHolsterReplacesBall(i))
          vrSetSlotBall(VrBodySlot(uint32_t(VrBodySlot::Holster1) + i), trackingPointInGame(view.at[i]), view.radius[i] * VrGameUnitsPerMetre, view.moving, true);
      }

      vrHitchMark("holsters: their spheres");

      if (m_holsterLabels)
        m_holsterLabels->update(input.headPose, view);

      vrHitchMark("holsters: their labels");
    } else if (m_holsterLabels) {
      m_holsterLabels->hideAll();
    }

    // 07/12 (user: the add-on Visible Holsters v1.0.3 written again in FNVVR; vr_vis_holsters.cpp, d3d9.vrVisHolster*, the VR menu's tab
    // "Armas no corpo"): the weapons on the numbered holsters, the shoulders and the back shown where they are kept; a shoulder's weapon taken
    // by the grip (equipped and drawn, or the second gun). Before the shoulder / hip draw, which then starts nothing with a grip it took
    {
      g_visHolstersRan = true;
      bool vrMenuOpen = m_quickMenu && m_quickMenu->isOpen();
      VrVisHolsterInput vi;
      visHolsterFill(vi, m_holsters8, m_modwvrHolster, in);
      // 07/12 (armasolta0712): the loose gun is in no hand: its put away is decided where the hand let it go
      if (vrLooseGunActive())
        vi.holder = -1;
      vi.active    = in.active && !vehicleNow && !vrMenuOpen;
      vi.menu      = state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy || vrMenuOpen;
      vi.sceneMenu = state == VrGameStateKind::Menu;   // 07/12: the selfie view's copy let go of (a load starts from a game menu)
      vi.grips     = true;
      vi.axesKnown = visAxes || (in.active && m_modwvrHolster.bodyAxes(in, visFwd, visRight));
      vi.forward   = visFwd;
      vi.right     = visRight;
      vi.toGame    = [this] (const VrVector3& p) { return trackingPointInGame(p); };
      vrHitchMark("holsters: before the visible holsters");
      VrVisHolsterOutput vo = vrVisHolstersUpdate(vi);
      vrHitchMark("holsters: the visible holsters");

      for (uint32_t h = 0; h < 2; h++)
        in.busy[h] = in.busy[h] || vo.claim[h];

      if (vo.pulseHand >= 0)
        m_backend.applyHaptic(VrHand(vo.pulseHand), vo.pulseAmp, int64_t(vo.pulseSec * 1.0e9f));

      if (vo.putAway && m_weaponDrawn) {
        Logger::info("VR: VisHolster: the weapon out put away (a swap of roles with a shoulder weapon)");
        m_weaponDrawn->putAway();
      }

      if (vo.drawHand >= 0) {
        int32_t drawType = -1;
        VrWeaponDrawn::equippedWeapon(drawType);

        if (!m_modwvrHolster.beginDraw(uint32_t(vo.drawHand), now, drawType, VrWeaponDrawn::weaponOut()))
          Logger::info("VR: VisHolster: the shoulder's weapon could not be drawn (a draw is waiting, or no holster type): left");
      }
    }

    // 01/12 (MODWVR 1.2's changelog: "haptic vibration while a hand is inside a virtual holster"; his fn 0x10262a60, per hand per frame): the
    // zone = the numbered holster the hand is in (0x10260090: on, within its radius + 2 cm, not one riding that arm), else the backpack zone over
    // a shoulder (0x1025be80 mode 2: 8 its left side, 9 its right); a new zone starts the clock again, and while in one a pulse of 0.04 for
    // 0.1 s every 90 ms or more (GetTickCount64; haptic vtable+0xBC = (hand, amplitude, seconds), xrApplyHapticFeedback at 0x10868560).
    // Off with d3d9.vrHolsterInsideHaptic = False (or the VR menu's Lugares do corpo row)
    {
      static int32_t  zoneWas[2]   = { -1, -1 };
      static uint64_t lastPulse[2] = { };
      static uint64_t since[2]     = { };
      static uint32_t count[2]     = { };
      static uint32_t logs         = 0;

      for (uint32_t h = 0; h < 2; h++) {
        int32_t zone = -1;

        if (vrHolsterInsideHaptic() && in.active && !vehicleNow && in.tracked[h]) {
          if (vrHolsters8Enabled())
            zone = m_holsters8.insideHolster(h, in.hand[h].position);

          if (zone < 0)
            zone = m_modwvrHolster.backpackZone(in, h);
        }

        if (zone != zoneWas[h]) {
          auto zoneName = [] (int32_t z) {
            return z < 0 ? std::string("no zone") : z < 8 ? str::format("holster ", z + 1) : std::string(z == 8 ? "the backpack zone (left side)" : "the backpack zone (right side)");
          };

          if (++logs <= 200 || logs % 100 == 0) {
            if (zoneWas[h] >= 0)
              Logger::info(str::format("VR: Holster haptic: the ", h ? "right" : "left", " hand left ", zoneName(zoneWas[h]), " after ", count[h], " pulses in ",
                float(in.now - since[h]) / 1000.0f, " s"));

            if (zone >= 0)
              Logger::info(str::format("VR: Holster haptic: the ", h ? "right" : "left", " hand went into ", zoneName(zone), ": buzzing ", vrHolsterInsideHapticAmp(),
                " for 0.1 s every 90 ms while it stays (MODWVR 1.2)"));
          }

          zoneWas[h]   = zone;
          lastPulse[h] = 0;
          since[h]     = in.now;
          count[h]     = 0;
        }

        if (zone >= 0 && in.now - lastPulse[h] >= 90) {
          m_backend.applyHaptic(VrHand(h), vrHolsterInsideHapticAmp(), 100'000'000);
          lastPulse[h] = in.now;
          count[h]++;
        }
      }
    }

    // 14/11 (user: "bug when leaving a conversation with an NPC"; log 1411 L6834-L6839 and L7263-L7267: the dialogue closes, its
    // first frame in game reads the holding grip open, "the right grip opened: let go" then "let go: put away": the gun drawn
    // from holster 1 put away by every dialogue). A weapon in a hand when a menu opens: that hand's grip read as held through the
    // menu and after it, until the grip really closes again (then it is the hand's as before: opening it lets go)
    // (d3d9.vrHolsterKeepThroughMenu). Only the MODWVR holster's grip (the eight holsters read the real one)
    {
      static bool latch[2] = { };
      static const void* latchWeap = nullptr;

      if (!g_holsterKeepThroughMenu || state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu || !in.out
       || (latchWeap && in.weapon != latchWeap)) {
        if (latch[0] || latch[1])
          Logger::info(str::format("VR: Holster: the weapon kept through a menu: given up (", !in.out ? "put away" : latchWeap && in.weapon != latchWeap ? "another weapon" : "a load", ")"));

        latch[0] = latch[1] = false;
        latchWeap = nullptr;
      }

      if (g_holsterKeepThroughMenu && state == VrGameStateKind::Menu && in.out) {
        int32_t h = m_modwvrHolster.holder();

        if (h >= 0 && !latch[h] && m_modwvrHolster.takesGrip(uint32_t(h))) {
          latch[h]  = true;
          latchWeap = in.weapon;
          Logger::info(str::format("VR: Holster: a menu (a dialogue) open with the weapon in the ", h == 0 ? "left" : "right",
            " hand: kept there after it until that grip closes again (d3d9.vrHolsterKeepThroughMenu)"));
        }
      }

      for (uint32_t h = 0; h < 2; h++) {
        if (!latch[h])
          continue;

        if (in.active && in.grip[h]) {
          latch[h] = false;
          Logger::info(str::format("VR: Holster: after the menu the ", h == 0 ? "left" : "right", " grip closed on the weapon again: the hand's as before"));
        } else {
          in.grip[h] = true;
        }
      }

      if (!latch[0] && !latch[1])
        latchWeap = nullptr;
    }

    // 16/11 (MODWVR 1.1.6's dual wield): the second gun's frame (its hand's grip and trigger as pulled; the shot is asked of the game here)
    if (vrDualWieldEnabled()) {
      VrOffhandInput od;
      od.active     = in.active && !vehicleNow;
      od.now        = in.now;
      od.menu       = false;
      od.mainOut    = in.out;
      od.mainHolder = m_modwvrHolster.holder();

      for (uint32_t h = 0; h < 2; h++) {
        od.tracked[h] = in.tracked[h];
        od.hand[h]    = handInGame(controllers[h]);
        // 17/11: the wrist target the hand is drawn in (the second gun is held in it as the game holds the gun in the right hand's)
        {
          VrGameTransform wristTarget;
          od.wristKnown[h] = m_weaponHand && controllers[h].isActive && m_weaponHand->bodyHandTarget(h, wristTarget);

          if (od.wristKnown[h])
            od.wrist[h] = wristTarget;
        }

        od.grip[h]    = m_dwRawGrip[h];
        od.trigger[h] = m_dwRawTrigger[h] && !(h == 0 && m_wheelEatLeft);   // 22/11: the left wheel's press (grip first) fires nothing
        // 19/11: a sticky second weapon is put back by the grip squeezed at a holster
        od.putAway[h] = m_dwRawGrip[h] && !m_offhandGripWas[h] && handAtHolster(VrHand(h));
        m_offhandGripWas[h] = m_dwRawGrip[h];
      }

      vrHitchMark("holsters: before the second gun's update");
      VrOffhandOutput oo = vrOffhandUpdate(od);
      vrHitchMark("holsters: the second gun's update");

      for (uint32_t h = 0; h < 2; h++) {
        if (oo.pulse[h] > 0.0f)
          m_backend.applyHaptic(VrHand(h), oo.pulse[h], int64_t(oo.pulseSec[h] * 1.0e9f));
      }
    }

    vrHitchMark("holsters: before the shoulder / hip holsters' update");
    VrModwvrHolsterOutput out = m_modwvrHolster.update(in);
    vrHitchMark("holsters: the shoulder / hip holsters' update");

    // 07/12 (armasolta0712): let go by its hand: loose with physics (from the next frame the holster keeps it out and hidden), unless at a
    // holster / zone (put away as before)
    if (out.letGo) {
      const char* zone = out.letGoZone;
      std::string zoneText;
      int32_t h = out.letGoHand;

      if (!zone && h >= 0 && in.tracked[h] && !vehicleNow) {
        int32_t z = vrHolsters8Enabled() ? m_holsters8.insideHolster(uint32_t(h), in.hand[h].position) : -1;

        if (z >= 0 && z < 8) {
          zoneText = str::format("numbered holster ", z + 1);
          zone = zoneText.c_str();
        } else if (m_modwvrHolster.backpackZone(in, uint32_t(h)) >= 0) {
          zone = "the backpack zone";
        }
      }

      if (!zone && m_manualReload && m_manualReload->leftHandBusy())
        zone = "a reload in the hands";

      vrLooseGunLetGo(h, zone);
    }

    vrLooseGunAfterHolsters();
    // 07/12 (Visible Holsters' "old hip spot"): the hips' places for the next frame
    g_visHipKnown = out.hipsKnown;

    if (out.hipsKnown) {
      g_visHipAt[0] = out.hipAt[0];
      g_visHipAt[1] = out.hipAt[1];
    }

    // 07/11: each draw (the weapon out again, the same one too) waits again for the game to settle it, held still
    if ((in.out && !m_ttWasOut) || out.ready) {
      if (m_weaponHand)
        m_weaponHand->restartDraw();

      // 20/11 (diagnostic only): what the animations do after a draw, to compare with an equip from the Pip-Boy / the wheel
      vrEquipDiagStart(out.ready ? "a holster draw (MODWVR's holster ready)" : "the weapon out (drawn by the game or a holster)");
    }

    m_ttWasOut = in.out;

    if (out.ready)
      vrPadPulseReady(0.12f);

    if (out.cancelReload)
      VrWeaponDrawn::cancelReloadAction();

    if (out.putAway && m_weaponDrawn)
      m_weaponDrawn->putAway();

    if (m_weaponDrawn)
      m_weaponDrawn->followGame(VrWeaponDrawn::weaponOut());

    if (out.pulseHand >= 0)
      m_backend.applyHaptic(VrHand(out.pulseHand), out.amplitude, int64_t(out.seconds * 1.0e9f));

    // 13/11: MODWVR 1.1.4's purple balls: each hip's place, in the game world
    if (out.hipsKnown) {
      vrSetSlotBall(VrBodySlot::LeftHip,  trackingPointInGame(out.hipAt[0]), out.hipRadiusEach[0] * VrGameUnitsPerMetre, out.hipMoving);
      vrSetSlotBall(VrBodySlot::RightHip, trackingPointInGame(out.hipAt[1]), out.hipRadiusEach[1] * VrGameUnitsPerMetre, out.hipMoving);
    }

    // The weapon's place for the layer: the right hand, the left by its handle, where a hand holds it, loose
    if (m_weaponHand) {
      VrModwvrHold hold = m_modwvrHolster.hold();
      uint32_t mode = hold == VrModwvrHold::Loose ? 3u : hold == VrModwvrHold::WhereItIs ? 2u
        : m_modwvrHolster.weaponLeft() ? 1u : 0u;
      m_weaponHand->setModwvrHold(mode, m_modwvrHolster.holder(), m_modwvrHolster.handChanges(),
        m_modwvrHolster.visible() || !in.out, true, m_ttSupport);
    }
  }


  void VrStereoRenderer::updateHolster(const VrInputState& input, VrGameStateKind state) {
    // 07/12 (armasolta0712): a frame without updateModwvrHolster (MODWVR's holsters off, the wheel only, a hand-to-hand weapon) ends a loose gun
    vrLooseGunFrameStart();

    // 17/11 (user: "when I add a weapon through the Pip-Boy, it must appear on my back"): a weapon the Pip-Boy equipped goes into a free numbered holster
    {
      int32_t equippedKind = -1;
      const uint8_t* equipped = VrWeaponDrawn::equippedWeapon(equippedKind);
      vrHitchMark("holsters: the equipped weapon read");
      vrHolsters8NoteEquip(equipped, equippedKind, state == VrGameStateKind::PipBoy, GetTickCount64());
      vrHitchMark("holsters: a Pip-Boy equip noted");
    }

    if (!m_weaponDrawn) {
      vrOffhandDrop("let go (no weapon system)");
      return;
    }

    // 07/11 (user: "draw from the back exactly as MODWVR", "passing from one hand to the other"): MODWVR's holsters and
    // hands replace the mod's own
    if (vrModwvrHolsterEnabled()) {
      // 10/11 (user: the claws, the boxing gloves, the knuckles "right on the hand", not drawn from the back): a
      // hand-to-hand weapon is out on the hand as soon as it is equipped (as in 1.0, where it had no holster); the
      // body's holsters for the rest
      int32_t equippedType = -1;
      VrWeaponDrawn::equippedWeapon(equippedType);

      // 17/11 (user: "an option: the holsters or the wheel"): Troca de arma = Roleta: no holsters at all, any weapon is out on the hand as soon as it is
      // equipped (as the hand-to-hand ones), the right grip stays free for the wheel (grip + trigger); no two-hand hold, no second gun
      const bool wheelOnly = vrOptionsWeaponSwap() == 1;

      if (wheelOnly) {
        static bool said = false;

        if (!said) {
          said = true;
          Logger::info("VR: Holster: Troca de arma = Roleta: no holsters, the weapon is out on the hand as soon as it is equipped; the right grip + trigger is the wheel");
        }
      }

      if (equippedType == 0 || wheelOnly) {
        // 16/11 (review A6): a hand-to-hand weapon as the main one: MODWVR's second gun needs a weapon OUT in the other hand, and this path never reaches
        // updateModwvrHolster (where vrOffhandUpdate runs): the second gun, its masks (left grip / trigger) and its model must not stay for ever
        // 19/11: a sticky one (the wheel's) stays, and is updated here (updateModwvrHolster does not run)
        if (vrOffhandSticky()) {
          VrOffhandInput od;
          od.active = state == VrGameStateKind::InGame && !vrAircraftPiloting() && !vrTitanModeActive();
          od.now    = GetTickCount64();
          od.mainOut    = false;
          od.mainHolder = -1;

          for (uint32_t h = 0; h < 2; h++) {
            const VrControllerState& c = input.controllers[h];
            od.tracked[h] = input.hasActions && c.isActive;
            od.hand[h]    = handInGame(c);
            VrGameTransform wristTarget;
            od.wristKnown[h] = m_weaponHand && c.isActive && m_weaponHand->bodyHandTarget(h, wristTarget);

            if (od.wristKnown[h])
              od.wrist[h] = wristTarget;

            od.grip[h]    = m_dwRawGrip[h];
            od.trigger[h] = m_dwRawTrigger[h] && !(h == 0 && m_wheelEatLeft);   // 22/11: the left wheel's press (grip first) fires nothing
            od.putAway[h] = m_dwRawGrip[h] && !m_offhandGripWas[h] && handAtHolster(VrHand(h));
            m_offhandGripWas[h] = m_dwRawGrip[h];
          }

          VrOffhandOutput oo = vrOffhandUpdate(od);

          for (uint32_t h = 0; h < 2; h++) {
            if (oo.pulse[h] > 0.0f)
              m_backend.applyHaptic(VrHand(h), oo.pulse[h], int64_t(oo.pulseSec[h] * 1.0e9f));
          }
        } else {
          vrOffhandDrop("goes back on its holster (the main weapon is a hand-to-hand weapon)");
        }
        static auto lastAsk = std::chrono::steady_clock::time_point();
        auto now = std::chrono::steady_clock::now();

        if (state == VrGameStateKind::InGame && !VrWeaponDrawn::weaponOut() && !m_weaponDrawn->fightingDisabled()
         && VrWeaponDrawn::playerAction() < 0 && now - lastAsk > std::chrono::seconds(1)) {
          lastAsk = now;
          m_weaponDrawn->draw();

          if (!m_loggedFistOnHand) {
            m_loggedFistOnHand = true;
            Logger::info("VR: Holster: a hand-to-hand weapon is out on the hand as soon as it is equipped (not drawn from the body)");
          }
        }

        m_weaponDrawn->followGame(VrWeaponDrawn::weaponOut());

        if (m_weaponHand)
          m_weaponHand->setModwvrHold(0, 1, 0, true, false);

        return;
      }

      updateModwvrHolster(input, state);
      return;
    }

    if (m_weaponHand)
      m_weaponHand->setModwvrHold(0, 1, 0, true, false);

    // 13/11 (co-op PvP): the mod's own holster (MODWVR's off) holds the weapon in the right hand only: that arm torn off,
    // the weapon is put away (every 0.5 s while it comes out again)
    if (vrPvpHandLost(1) && state == VrGameStateKind::InGame && m_weaponDrawn && !m_weaponDrawn->playerHolstered()) {
      static uint64_t lastAway = 0;
      uint64_t tick = GetTickCount64();

      if (tick - lastAway > 500) {
        lastAway = tick;
        m_weaponDrawn->putAway();
        Logger::info("VR: PvP: the right arm torn off (the mod's own holster, right hand only): the weapon put away");
      }
    }

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];

    int32_t type = -1;
    VrWeaponDrawn::equippedWeapon(type);

    VrHolsterInput holster;
    // 25/10: piloting a Titan the right grip dashes, the Titan's gun is not holstered
    holster.active = state == VrGameStateKind::InGame && m_hasReference && m_hasHeadPose
      && right.isActive && input.hasActions && !m_rightHandAtPipBoy && !vrTitanModeActive();

    // 28/10 (user: crouching to take an NPC, the knife left the hand; the log: "The player holstered the weapon"):
    // not with a person near the hand, crouched, or holding
    if (holster.active) {
      // 28/10 (the log: holstered by a dead NPC): anyone, dead too; nor with the blade in a wound
      uintptr_t bladeActor = 0, bladeBone = 0;
      bool nearPerson = vrNpcTouchAnyoneNear(handInGame(right).position, 0.8f) || vrNpcTouchBladeIn(bladeActor, bladeBone);
      bool crouched   = vrComputeEyeInReference(m_reference, m_headPose).position.y < -0.3f;
      bool holding    = (m_physicsGrab && m_physicsGrab->holds(VrHand::Right)) || vrNpcTouchHolds(1);

      if (nearPerson || crouched || holding) {
        holster.active = false;

        if (!m_loggedHolsterBlocked) {
          Logger::info(str::format("VR: The holster is not used ", nearPerson ? "with a person near the hand" : crouched ? "crouched" : "holding"));
          m_loggedHolsterBlocked = true;
        }
      }
    }
    holster.kind   = vrHolsterForWeaponType(type);
    holster.drawn  = !m_weaponDrawn->playerHolstered();
    holster.grip   = input.actions.isPressed(VrAction::Grab);

    if (holster.active) {
      holster.head = vrComputeEyeCameraPose(m_gameCameraPose,
        vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
      holster.hand = handInGame(right).position;
    }

    // 28/10 (user: the weapon taken in the Pip-Boy, the hand went off forward): a weapon equipped while the player had
    // his holstered is drawn
    {
      int32_t equippedType = -1;
      const uint8_t* equipped = VrWeaponDrawn::equippedWeapon(equippedType);

      if (equipped && equipped != m_lastEquipped && m_lastEquipped && m_weaponDrawn->playerHolstered()) {
        Logger::info("VR: A weapon equipped while the player had his holstered: it is drawn");
        m_weaponDrawn->draw();
      }

      m_lastEquipped = equipped;
    }

    switch (m_holster.update(holster)) {
      case VrHolsterEvent::Entered:
        m_backend.applyHaptic(VrHand::Right, HolsterReachedHaptic, HolsterHapticDuration);
        break;

      case VrHolsterEvent::Holstered:
        m_weaponDrawn->holster();
        m_backend.applyHaptic(VrHand::Right, HolsterHaptic, HolsterHapticDuration);
        break;

      case VrHolsterEvent::Drawn:
        m_weaponDrawn->draw();
        m_backend.applyHaptic(VrHand::Right, HolsterHaptic, HolsterHapticDuration);
        break;

      case VrHolsterEvent::None:
        break;
    }

    // 02/11 (user, Hard Bullet: "I draw it from the Pip-Boy, it comes to my hand; I keep squeezing the grip to hold
    // it; let go of the grip and it falls"): a melee weapon (one- or two-handed) stays in the right hand while its grip
    // is squeezed. It comes to the hand free; once the grip has squeezed it, opening the grip (GripLetGo) drops it in
    // the world. Not while holstering (the holster takes it), held by the left hand too, or its blade in a body.
    {
      constexpr float GripLetGo = 0.15f;   // s
      auto now = std::chrono::steady_clock::now();
      float dt = m_gripHoldLast.time_since_epoch().count()
        ? std::min(std::chrono::duration<float>(now - m_gripHoldLast).count(), 0.1f) : 0.0f;
      m_gripHoldLast = now;

      int32_t meleeType = -1;
      const uint8_t* form = VrWeaponDrawn::equippedWeapon(meleeType);
      bool melee = form && (meleeType == 1 || meleeType == 2);
      // 02/11 (user: undo the melee weapons): the grip hold switched off
      constexpr bool GripHold0211 = false;
      bool inHand = GripHold0211 && melee && state == VrGameStateKind::InGame && input.hasActions && right.isActive
        && !m_weaponDrawn->playerHolstered() && !vrTitanModeActive() && !m_rightHandAtPipBoy;

      if (!inHand || form != m_gripHoldForm) {
        m_gripHoldForm  = inHand ? form : nullptr;
        m_gripHoldArmed = false;
        m_gripOpenFor   = 0.0f;
      }

      if (inHand) {
        bool squeezed = input.actions.isPressed(VrAction::Grab);
        uintptr_t lodgedActor = 0, lodgedBone = 0;
        // Thrown or left in a wound, the knife is not in the hand to fall
        bool kept = (m_weaponHand && m_weaponHand->heldByBothHands()) || vrNpcTouchBladeIn(lodgedActor, lodgedBone)
          || vrKnifeStuck() || (m_weaponHand && m_weaponHand->meleeFreeActive());

        // 02/11: the drop could not be done: put away, not back in the hand
        if (vrWeaponDropTakeFailed()) {
          m_weaponDrawn->holster();
          Logger::info("VR: Melee by hand: the weapon could not be dropped, put away instead");
        }

        // 02/11: held by the hands themselves, they decide when it falls
        if (m_weaponHand && m_weaponHand->takeMeleeDrop() && !vrNpcTouchBladeIn(lodgedActor, lodgedBone)) {
          // Let go of at the holster it is put away there (Hard Bullet's holsters), else it falls
          if (m_holster.atHolster()) {
            m_weaponDrawn->holster();
            m_backend.applyHaptic(VrHand::Right, HolsterHaptic, HolsterHapticDuration);
            Logger::info("VR: Melee by hand: let go of at the holster, put away");
          } else {
            VrVector3 at = m_weaponHand->meleeDropAt();
            vrWeaponDropRequest(form, &at);
          }

          m_gripHoldArmed = false;
          m_gripHoldForm  = nullptr;
        }

        if (squeezed) {
          if (!m_gripHoldArmed && m_gripHoldLogs++ < 20)
            Logger::info("VR: Grip hold: the melee weapon is held while the right grip is squeezed");

          m_gripHoldArmed = true;
          m_gripOpenFor   = 0.0f;
        } else if (m_gripHoldArmed && !kept) {
          m_gripOpenFor += dt;

          if (m_gripOpenFor >= GripLetGo) {
            // 02/11 (the log: no drop script compiled from the frame): asked for, compiled and run on the game's main
            // loop (vrWeaponDropOnMainLoop), as the NPCs' scripts are
            vrWeaponDropRequest(form, nullptr);

            if (m_gripHoldLogs++ < 40)
              Logger::info("VR: Grip hold: the right grip let go, the melee weapon is dropped (on the main loop)");

            m_gripHoldArmed = false;
            m_gripOpenFor   = 0.0f;
            m_gripHoldForm  = nullptr;
          }
        } else {
          m_gripOpenFor = 0.0f;
        }
      }
    }
  }


  void VrStereoRenderer::updateAircraftView(VrGameStateKind state) {
    // (in the Vertibird he sits with his arms: 08/11, user: "seeing my body")
    bool flying = vrAircraftPiloting() && m_aircraft.kind() != VrAircraft::Kind::Vertibird && state == VrGameStateKind::InGame;
    // 20/11 (user: "my hands should show as in the other aircraft"): in the cockpit view the arms are drawn, as in the Vertibird
    bool armsHidden = (flying && (!m_aircraft.cockpit() || vrAircraftOwnHands())) || (m_heliChaseOn && state == VrGameStateKind::InGame)
      || (m_warthogChaseOn && vrWarthogThirdBody() && state == VrGameStateKind::InGame);   // 29/11 stage 4: the Warthog's third person too (stage 9: hidden again, prints 10-11: arms from the camera)

    // The player's first-person model (the arms and the weapon at the controllers) culled while flying
    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    uintptr_t root   = object ? *reinterpret_cast<const uintptr_t*>(object + VrGame::PlayerFirstPersonRoot) : 0;

    // 20/11 DIAGNOSTIC (user: "the arms and hands do not show, only the weapon"): the first-person meshes in the cockpit, every 3 s
    // for 30 s: culled, their world bound's centre from the eyes and radius (the game's shoulder is ~2.7 m from the hand there)
    static uint32_t armsDiagFrames = 0, armsDiagLines = 0;

    if (root && flying && !armsHidden && armsDiagLines < 10 && (armsDiagFrames++ % 270) == 0) {
      armsDiagLines++;
      VrVector3 eyes = m_gameCameraPose.position;
      std::string list;
      uint32_t meshes = 0;

      vrVisitGameObjects(root, 40, [&] (uintptr_t obj, uint32_t) {
        uintptr_t t = VrGameMemory::readable(obj, 4) ? *reinterpret_cast<const uintptr_t*>(obj) : 0;
        uintptr_t asGeometry = t && VrGameMemory::readable(t + 0x18, 4) ? *reinterpret_cast<const uintptr_t*>(t + 0x18) : 0;
        uintptr_t geometry = asGeometry ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(asGeometry)(obj, nullptr) : 0;

        if (!geometry || !VrGameMemory::readable(geometry, 0xC0) || meshes >= 14)
          return;

        meshes++;
        uint32_t flags = *reinterpret_cast<const uint32_t*>(geometry + VrGame::ObjectFlags);
        uintptr_t bound = *reinterpret_cast<const uintptr_t*>(geometry + VrGame::ObjectWorldBound);
        const char* label = *reinterpret_cast<const char* const*>(geometry + VrGame::ObjectName);
        std::string where = "no bound";

        if (bound && VrGameMemory::readable(bound, 16)) {
          VrVector3 c = *reinterpret_cast<const VrVector3*>(bound);
          float r = *reinterpret_cast<const float*>(bound + 12);
          where = str::format(vrLength(c - eyes) / VrGameUnitsPerMetre, " m r ", r / VrGameUnitsPerMetre);
        }

        list += str::format(" | '", label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1) ? label : "?", "'",
                            (flags & VrGame::ObjectFlagAppCulled) ? " CULLED" : "", " ", where, " flags 0x", std::hex, flags, std::dec);
      });

      VrVector3 rootAt = *reinterpret_cast<const VrVector3*>(root + VrGame::ObjectWorldTranslation);
      Logger::info(str::format("VR: Aircraft DIAG: first-person meshes in the cockpit (root flags 0x", std::hex, *reinterpret_cast<const uint32_t*>(root + VrGame::ObjectFlags),
                               std::dec, ", the root ", vrLength(rootAt - eyes) / VrGameUnitsPerMetre, " m from the eyes)", list));
    }

    if (!flying)
      armsDiagLines = 0;

    if (root && (armsHidden || m_aircraftCulled)) {
      uint32_t& flags = *reinterpret_cast<uint32_t*>(root + VrGame::ObjectFlags);
      flags = armsHidden ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);

      if (armsHidden != m_aircraftCulled)
        Logger::info(armsHidden ? "VR: Aircraft: the player's arms and weapon are hidden (flying, chase view)"
                                : flying ? "VR: Aircraft: the player's arms drawn in the cockpit (as in the Vertibird)" : "VR: Aircraft: the player's arms and weapon are drawn again");

      m_aircraftCulled = armsHidden;
    }

    // 20/11 (user: "the third person's menus in real time in the cockpit, and off the third person"): our instruments' panel
    // on the dashboard, right of the stick, facing the eyes; its picture made again 4 times a second
    if (m_planeHud && m_planeHudOn) {
      VrPlaneInstruments in = vrAircraftInstruments();
      VrGameCameraPose seat;

      if (flying && m_aircraft.cockpit() && in.known && m_hasReference && m_hasHeadPose && m_aircraft.cockpitPose(seat)) {
        m_planeHudWait -= 1.0f / 60.0f;

        if (m_planeHudWait <= 0.0f) {
          m_planeHudWait = 0.25f;
          VrPaintList list(320, 220);
          list.fillRoundedRect(0.0f, 0.0f, 320.0f, 220.0f, 16.0f, VrColour { 0.02f, 0.06f, 0.03f, 0.82f });

          if (const VrPaintFont* font = m_gameImages.font()) {
            VrColour green = VrColour::fromRgba(0x7CF08CFFu);
            VrColour amber = VrColour::fromRgba(0xF0C060FFu);
            VrColour red   = VrColour::fromRgba(0xF06050FFu);
            auto line = [&] (float y, const std::string& text, const VrColour& colour) { list.drawText(*font, text, 18.0f, y, 1.15f, colour); };
            line(34.0f,  str::format("VEL  ", int(in.knots + 0.5f), " kt"), green);
            line(62.0f,  in.feet < 2750.0f ? str::format("ALT  ", int(in.feet + 0.5f), " ft") : std::string("ALT  --"), green);
            line(90.0f,  str::format("SUB  ", in.climbFpm >= 0.0f ? "+" : "", int(in.climbFpm), " ft/m"), green);
            line(118.0f, str::format("RUMO ", int(in.heading + 0.5f) % 360, "   MOTOR ", int(in.throttle * 100.0f + 0.5f), "%"), green);
            line(146.0f, str::format("CASCO ", int(in.hull + 0.5f), "%"), in.hull > 60.0f ? green : in.hull > 25.0f ? amber : red);
            line(174.0f, str::format("MUNICAO ", int(in.ammo + 0.5f)), in.ammo > 50.0f ? green : amber);
            line(202.0f, in.turboLeft > 0.0f ? str::format("TURBO ", int(in.turboLeft * 10.0f) / 10.0f, " s")
                       : in.turboWait > 0.0f ? str::format("TURBO espera ", int(in.turboWait + 0.5f), " s") : std::string("TURBO pronto"),
                 in.turboWait > 0.0f ? amber : green);
          }

          if (!m_planeHud->paint(list)) {
            Logger::err("VR: Aircraft: the instruments' panel could not be drawn");
            m_planeHud.reset();
          }
        }

        if (m_planeHud) {
          // 0.42 m ahead, 0.30 m down, 0.20 m right of the eyes' seat, in the aircraft's frame
          const float u = VrGameUnitsPerMetre;
          VrVector3 point = seat.position + seat.forward * (0.42f * u) - seat.up * (0.30f * u) + seat.right * (0.20f * u);
          VrVector3 local = vrComputeGamePointInReference(m_gameCameraPose, point, u);
          VrPose pose;
          pose.position    = m_reference.position + vrRotate(m_reference.orientation, local);
          pose.orientation = m_headPose.orientation;
          m_planeHud->show(pose, 0.20f);
        }
      } else {
        m_planeHud->hide();
        m_planeHudWait = 0.0f;
      }
    }

    // 05/12 build B (d3d9.vrHeliWeaponHud): the personal helicopters' small weapons HUD (heat or magazine, the other weapon, the flares, the hull),
    // on the airplanes' instrument panel (unused there since 20/11), 1.0 m ahead and 0.28 m under the eyes' seat, facing the head; its picture
    // made again 5 times a second. And the head's look in the game, for the Apache's chin cannon (d3d9.vrHeliCannonHeadAim)
    {
      static bool  s_heliHudShown = false;
      static float s_heliHudWait = 0.0f;
      vrAircraftHeliTick();   // 05/12 B3: the rockets' blast radius back in time, flying or not
      VrHeliHud hud;
      VrGameCameraPose seat;
      const bool heliHud = m_planeHud && !m_planeHudOn && state == VrGameStateKind::InGame && vrAircraftPiloting() && m_aircraft.kind() == VrAircraft::Kind::Vertibird
        && !m_heliChaseOn && m_hasReference && m_hasHeadPose && m_aircraft.cockpitPose(seat) && vrAircraftHeliHud(hud);

      if (m_hasReference && m_hasHeadPose && state == VrGameStateKind::InGame) {
        const VrGameCameraPose head = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
        vrAircraftHeliHeadLook(head.position, head.forward);
      }

      // 05/12 B2: the game's own HUD (its sprites in Textures\FNVVR\HeliPessoal, placed as in its prefabs, metres from the pilot's eyes,
      // one panel across the windscreen); our text panel when its sprites are not there
      static int s_gameHud = -1;

      if (s_gameHud < 0 && heliHud)
        s_gameHud = m_gameImages.picture("FNVVR\\HeliPessoal\\crosshair_thicker_backdrop.dds") ? 1 : 0;

      // 05/12 HUD: a panel fixed to the airframe (the game's HUDs are the aircraft's own sprite renderers: they turn with it, never with the
      // head; ours faced the head and swam against the cockpit): its middle right / up / ahead of the eyes' seat, its face square to the seat
      auto airframePose = [&] (const VrGameCameraPose& at, float rightM, float upM, float aheadM) {
        const float u = VrGameUnitsPerMetre;
        const VrVector3 point = at.position + at.forward * (aheadM * u) + at.right * (rightM * u) + at.up * (upM * u);
        const VrVector3 c = vrComputeGamePointInReference(m_gameCameraPose, point, u);
        VrVector3 x = vrRotate(m_reference.orientation, vrComputeGamePointInReference(m_gameCameraPose, point + at.right * u, u) - c);
        VrVector3 y = vrRotate(m_reference.orientation, vrComputeGamePointInReference(m_gameCameraPose, point + at.up * u, u) - c);
        x = x * (1.0f / std::max(vrLength(x), 1e-6f));
        y = y - x * vrDot(x, y);
        y = y * (1.0f / std::max(vrLength(y), 1e-6f));
        const VrVector3 z = { x.y * y.z - x.z * y.y, x.z * y.x - x.x * y.z, x.x * y.y - x.y * y.x };
        const float m00 = x.x, m01 = y.x, m02 = z.x, m10 = x.y, m11 = y.y, m12 = z.y, m20 = x.z, m21 = y.z, m22 = z.z;
        const float trace = m00 + m11 + m22;
        VrQuaternion q;

        if (trace > 0.0f) {
          const float s = std::sqrt(trace + 1.0f) * 2.0f;
          q = { (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s };
        } else if (m00 > m11 && m00 > m22) {
          const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
          q = { 0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
        } else if (m11 > m22) {
          const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
          q = { (m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s };
        } else {
          const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
          q = { (m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s };
        }

        VrPose pose;
        pose.position = m_reference.position + vrRotate(m_reference.orientation, c);
        pose.orientation = vrNormalize(q);
        return pose;
      };

      // 05/12 HUD (user: "tem que ajustar o hud dele, deixar exatamente igual do forefront ... veja o tamanho e posicao corretas"): the
      // jet's HUD as the game's prefab has it (forefront-ref\FASE2-HUD.md, read from NetJet: JetHUD at 0 / 1.074 / 8.000, the pilot's seat at
      // 0 / 1.074 / 4.408): ONE plane 3.592 m ahead of the eyes, at their height, fixed to the airframe (its own sprite renderers, a child of
      // the jet: not following the head); every element at its read place and size (metres from the plane's middle at eye height): the
      // speed meter (-1.0, 0.027) and the height meter (1.0, 0.027) 1.805 m with their 0.516 m indicators between -0.738 and 0.693, the
      // compass (ticks at 0.819, its arrow 0.56), the lock (0, -0.227) 0.442 m, the gun's heat / the rockets' info at -0.414, the health at
      // -0.578 / -0.608 / -0.708, the bank meter (0, -0.905) 1.352 m with its pointer about (0, -0.667), the flares (-0.573, -0.875) and VTOL
      // (0.573, -0.875) 0.205 m; its colours read (green 0 1 0, icons white, warnings red, repairs 0.818 1 0). INFERRED (their code is not
      // read): the compass' scale (90 degrees over its 1.4 m), the ladder's rungs (every 5 degrees, 0.209 m each side from 0.29 m), the
      // meters' ranges (0-116 m/s, 0-300 m over the floor), the bars' fill. The menu's size / drop rows only offset it (100 % / 0 = exact)
      if (heliHud && hud.jet) {
        constexpr float Ppm = 300.0f, Depth = 3.592f, Left = -1.905f, Right = 1.905f, Top = 0.87f, Bottom = -1.581f;
        constexpr float W = Right - Left, H = Top - Bottom, CentreY = 0.5f * (Top + Bottom);

        if (hud.jetHud) {
          s_heliHudWait -= 1.0f / 60.0f;

          if (s_heliHudWait <= 0.0f) {
            s_heliHudWait = 0.05f;
            VrPaintList list(uint32_t(W * Ppm), uint32_t(H * Ppm));
            const VrColour green = { 0.0f, 1.0f, 0.0f, 1.0f }, red = { 1.0f, 0.0f, 0.0f, 1.0f }, white = { 1.0f, 1.0f, 1.0f, 1.0f };
            const VrColour dim = { 1.0f, 1.0f, 1.0f, 0.35f };   // (the repairs icon, 0.818 1 0, is not drawn: no repairs in the air)
            auto X = [&] (float x) { return (x - Left) * Ppm; };
            auto Y = [&] (float y) { return (Top - y) * Ppm; };
            auto sprite = [&] (const char* name, float x, float y, float w, float h, const VrColour& c, bool flip = false) {
              if (const VrImage* image = m_gameImages.picture(std::string("FNVVR\\JatoVTOL\\hud_") + name + ".dds"))
                list.drawImage(*image, VrPaintImageUse::Shape, X(x - 0.5f * w), Y(y + 0.5f * h), X(x + 0.5f * w), Y(y - 0.5f * h),
                               flip ? 1.0f : 0.0f, flip ? 1.0f : 0.0f, flip ? 0.0f : 1.0f, flip ? 0.0f : 1.0f, c);
            };
            auto rect = [&] (float x0, float y0, float x1, float y1, const VrColour& c) {
              list.fillRect(X(x0), Y(y1), X(x1), Y(y0), c);
            };
            auto line = [&] (float x0, float y0, float x1, float y1, float thick, const VrColour& c) {
              const float dx = x1 - x0, dy = y1 - y0, l = std::max(std::hypot(dx, dy), 1e-4f), nx = -dy / l * thick * 0.5f, ny = dx / l * thick * 0.5f;
              list.fillTriangle(X(x0 + nx), Y(y0 + ny), X(x1 + nx), Y(y1 + ny), X(x1 - nx), Y(y1 - ny), c);
              list.fillTriangle(X(x0 + nx), Y(y0 + ny), X(x1 - nx), Y(y1 - ny), X(x0 - nx), Y(y0 - ny), c);
            };
            const VrPaintFont* font = m_gameImages.font();
            auto text = [&] (const std::string& t, float x, float y, float scale, const VrColour& c) {
              if (font)
                list.drawText(*font, t, X(x), Y(y), scale, c);
            };

            // the compass (Top/Compass: ticks at 0.819, labels at 0.68, its arrow at 0.56; INFERRED: 90 degrees over its 1.4 m)
            {
              constexpr float Span = 1.4f, Degrees = 90.0f;
              const float heading = hud.heading;

              for (int d = -60; d <= 420; d += 5) {
                float off = float(d) - heading;
                off = off - 360.0f * std::floor((off + 180.0f) / 360.0f);
                const float x = off / Degrees * Span;

                if (std::abs(x) > 0.5f * Span)
                  continue;

                const bool major = (((d % 360) + 360) % 360) % 30 == 0;
                rect(x - 0.005f, 0.819f - (major ? 0.049f : 0.025f), x + 0.005f, 0.819f + (major ? 0.049f : 0.025f), green);

                if (major && d >= 0 && d < 360) {
                  const int h = d % 360;
                  const std::string label = h == 0 ? "N" : h == 90 ? "E" : h == 180 ? "S" : h == 270 ? "W" : std::to_string(h / 10);
                  text(label, x - 0.025f * float(label.size()), 0.74f, 1.2f, green);
                }
              }

              list.fillTriangle(X(0.0f), Y(0.6f), X(-0.035f), Y(0.535f), X(0.035f), Y(0.535f), green);   // its arrow (0.095 m), pointing up
            }

            // the pitch ladder (Center/PitchLadder: 0.209 m lines; INFERRED: a rung every 5 degrees, from 0.29 m out, turned with the bank)
            {
              const float b = hud.bank * 0.0174533f, cb = std::cos(b), sb = std::sin(b);

              for (int p = -90; p <= 90; p += 5) {
                const float yy = Depth * std::tan((float(p) - hud.pitch) * 0.0174533f);

                if (std::abs(float(p) - hud.pitch) > 40.0f || std::abs(yy) > 0.45f)
                  continue;

                for (float side : { -1.0f, 1.0f }) {
                  const float xa = side * 0.29f, xb = side * (0.29f + 0.209f);
                  line(xa * cb + yy * sb, -xa * sb + yy * cb, xb * cb + yy * sb, -xb * sb + yy * cb, p == 0 ? 0.014f : 0.01f, green);
                }

                if (p != 0)
                  text(std::to_string(std::abs(p)), (0.52f) * cb + yy * sb, -(0.52f) * sb + yy * cb + 0.02f, 1.0f, green);
              }
            }

            // the speed (left) and height (right) meters with their indicators (read: bounds -0.738 .. 0.693 of the meter's middle)
            sprite("speed_meter", -1.0f, 0.027f, 1.805f, 1.805f, green);
            sprite("alt_meter", 1.0f, 0.027f, 1.805f, 1.805f, green);
            {
              const float sy = 0.027f - 0.738f + 1.431f * std::clamp(hud.speed / 116.0f, 0.0f, 1.0f);
              const float ay = 0.027f - 0.738f + 1.431f * std::clamp(hud.altitude / 300.0f, 0.0f, 1.0f);
              sprite("indicator", -1.093f, sy, 0.516f, 0.516f, green);
              sprite("indicator", 1.093f, ay, 0.516f, 0.516f, green, true);   // turned 180 degrees (its prefab)
              text(std::to_string(int(hud.speed * 3.6f + 0.5f)), -1.30f, sy + 0.03f, 1.3f, green);
              text(std::to_string(int(hud.altitude + 0.5f)), 1.20f, ay + 0.03f, 1.3f, green);
            }

            // the lock (Center/LockOnInfo at -0.227, 0.442 m): CONTACT while it holds, LOCK when locked
            if (hud.lock == 2)
              sprite("lock_hud", 0.0f, -0.227f, 0.442f, 0.442f, white);
            else if (hud.lock == 1)
              sprite("contact_hud", 0.0f, -0.227f, 0.442f, 0.442f, white);

            // the weapon (Bottom at -0.414): the gun's heat info (our gun: its magazine, INFERRED fill) or the rockets' info
            if (hud.slot == 0) {
              sprite("notif_heat", -0.248f, -0.414f, 0.205f, 0.205f, green);
              const float share = hud.gunReload > 0.0f ? 0.0f : std::clamp(float(hud.gunRounds) / 60.0f, 0.0f, 1.0f);
              rect(-0.165f, -0.428f, -0.165f + 0.330f * share, -0.400f, white);

              if (hud.gunReload > 0.0f)
                sprite("notif_warn", 0.248f, -0.414f, 0.205f, 0.205f, red);
            } else {
              sprite("notif_rkts", -0.266f, -0.414f, 0.205f, 0.102f, green);
              const float share = hud.missileReload > 0.0f ? 0.0f : std::clamp(float(hud.missiles) / 2.0f, 0.0f, 1.0f);
              rect(-0.1635f, -0.439f, -0.1635f + 0.153f * share, -0.425f, white);
              text(hud.missileReload > 0.0f ? std::to_string(int(hud.missileReload + 0.99f)) : std::to_string(hud.missiles), 0.02f, -0.39f, 1.2f, white);
            }

            // the health (Bottom/HealthInfo: its frame line, its bar at -0.608, its %, the warning under 25 %)
            sprite("health_line", -0.001f, -0.708f, 0.691f, 0.885f, green);
            if (const VrImage* bar = m_gameImages.picture("FNVVR\\JatoVTOL\\hud_vehicle_health.dds")) {
              const float share = std::clamp(hud.hull, 0.0f, 1.0f);
              list.drawImage(*bar, VrPaintImageUse::Shape, X(-0.3455f), Y(-0.565f), X(-0.3455f + 0.691f * share), Y(-0.651f), 0.0f, 0.0f, share, 1.0f, hud.hull > 0.25f ? white : red);
            }
            text(str::format(int(hud.hull * 100.0f + 0.5f), "%"), -0.05f, -0.52f, 1.2f, green);

            if (hud.hull <= 0.25f)
              sprite("notif_warn", -0.265f, -0.71f, 0.276f, 0.276f, red);

            // the bank meter (0, -0.905; 1.352 m) and its pointer turned about (0, -0.667) by the bank
            sprite("bank_meter", 0.0f, -0.905f, 1.352f, 1.352f, green);
            {
              const float b = std::clamp(hud.bank, -90.0f, 90.0f) * 0.0174533f;
              sprite("arrowpointer", 0.359f * std::sin(b), -0.667f - 0.359f * std::cos(b), 0.058f, 0.058f, green);
            }

            // the flares and the VTOL icons
            sprite("flares_icon", -0.573f, -0.875f, 0.205f, 0.205f, hud.flaresReady ? white : dim);

            if (hud.vtol)
              sprite("vtol_icon", 0.573f, -0.875f, 0.205f, 0.205f, white);

            if (!m_planeHud->paint(list)) {
              Logger::err("VR: Jet: its HUD could not be drawn");
              m_planeHud.reset();
            }
          }

          if (m_planeHud) {
            const float hudSize = std::clamp(vrJetHudSize(), 0.2f, 1.5f), hudDrop = std::clamp(vrJetHudDrop(), 0.0f, 40.0f);
            const VrPose pose = airframePose(seat, 0.0f, CentreY * hudSize - Depth * std::tan(hudDrop * 0.0174533f), Depth);
            m_planeHud->show(pose, W * hudSize);
            static float s_saidSize = -1.0f, s_saidDrop = -1.0f;

            if (!s_heliHudShown || s_saidSize != hudSize || s_saidDrop != hudDrop) {
              s_saidSize = hudSize;
              s_saidDrop = hudDrop;
              const float cy = CentreY * hudSize - Depth * std::tan(hudDrop * 0.0174533f);
              Logger::info(str::format("VR: Jet: its HUD as the game's (forefront-ref\\FASE2-HUD.md): its middle 0 m right, ", cy, " m up, ", Depth, " m ahead of the eyes; ",
                W * hudSize, " x ", H * hudSize, " m = ", 2.0f * std::atan(0.5f * W * hudSize / Depth) * 57.29578f, " x ",
                (std::atan((cy + 0.5f * H * hudSize) / Depth) - std::atan((cy - 0.5f * H * hudSize) / Depth)) * 57.29578f,
                " degrees, fixed to the airframe (the game's: 3.81 x 2.45 m at 3.592 m = 55.9 x 37.4 degrees, its middle 0.356 m under the eyes); size ",
                int(hudSize * 100.0f), " %, drop ", hudDrop, " degrees (the menu's offsets; 100 % / 0 = exact)"));
            }

            s_heliHudShown = true;
          }
        } else if (s_heliHudShown) {
          if (m_planeHud)
            m_planeHud->hide();

          s_heliHudShown = false;
          s_heliHudWait = 0.0f;
        }
      } else if (heliHud && s_gameHud == 1) {
        const bool ah = hud.model == 13;
        const float depth = ah ? 2.464f : 2.686f, cx = ah ? 0.40f : 0.72f, cy = ah ? -0.05f : -0.13f, wm = ah ? 2.2f : 3.8f, hm = 1.75f;
        constexpr float Ppm = 300.0f;
        auto X = [&] (float x) { return (x - cx + 0.5f * wm) * Ppm; };
        auto Y = [&] (float y) { return (cy + 0.5f * hm - y) * Ppm; };
        s_heliHudWait -= 1.0f / 60.0f;

        if (s_heliHudWait <= 0.0f) {
          s_heliHudWait = 0.1f;
          VrPaintList list(uint32_t(wm * Ppm), uint32_t(hm * Ppm));
          const VrColour green = { 0.0f, 1.0f, 0.0f, 1.0f }, red = { 1.0f, 0.0f, 0.0f, 1.0f }, white = { 1.0f, 1.0f, 1.0f, 1.0f };
          const VrColour dim = { 0.35f, 0.35f, 0.35f, 0.6f }, amber = { 1.0f, 0.75f, 0.2f, 1.0f };
          auto sprite = [&] (const char* name, float x, float y, float w, float h, const VrColour& c) {
            if (const VrImage* image = m_gameImages.picture(std::string("FNVVR\\HeliPessoal\\") + name + ".dds"))
              list.drawImage(*image, VrPaintImageUse::Shape, X(x - 0.5f * w), Y(y + 0.5f * h), X(x + 0.5f * w), Y(y - 0.5f * h), 0.0f, 0.0f, 1.0f, 1.0f, c);
          };
          auto bar = [&] (float x, float y, float w, float h, float share, const VrColour& c) {
            list.fillRect(X(x - 0.5f * w), Y(y + 0.5f * h), X(x - 0.5f * w + w * std::clamp(share, 0.0f, 1.0f)), Y(y - 0.5f * h), c);
          };
          auto line = [&] (float x0, float y0, float x1, float y1, float thick, const VrColour& c) {
            const float dx = x1 - x0, dy = y1 - y0, l = std::max(std::hypot(dx, dy), 1e-4f), nx = -dy / l * thick * 0.5f, ny = dx / l * thick * 0.5f;
            list.fillTriangle(X(x0 + nx), Y(y0 + ny), X(x1 + nx), Y(y1 + ny), X(x1 - nx), Y(y1 - ny), c);
            list.fillTriangle(X(x0 + nx), Y(y0 + ny), X(x1 - nx), Y(y1 - ny), X(x0 - nx), Y(y0 - ny), c);
          };
          const VrPaintFont* font = m_gameImages.font();
          auto text = [&] (const std::string& t, float x, float y, float scale, const VrColour& c) {
            if (font)
              list.drawText(*font, t, X(x), Y(y), scale, c);
          };
          // their places (metres from the eyes: right, up): the Little Bird's / the Apache's pilot HUD
          const float compassY = ah ? 0.725f : 0.655f, compassX = ah ? 0.0f : 0.867f;
          sprite("vehicle_compass", compassX, compassY, 2.219f, 0.111f, green);
          sprite("arrow", compassX, compassY - 0.042f, 0.064f, 0.064f, green);
          text(str::format(int(hud.heading + 0.5f) % 360), compassX - 0.05f, compassY + 0.12f, 1.6f, green);
          // the horizon: its two lines turned by the bank, moved by the nose
          {
            const float hx = ah ? 0.0f : -0.063f, hy = (ah ? -0.012f : -0.009f) - std::clamp(std::tan(hud.pitch * 0.0174533f) * depth, -0.45f, 0.45f);
            const float c = std::cos(-hud.bank * 0.0174533f), s = std::sin(-hud.bank * 0.0174533f);
            for (float side : { -1.0f, 1.0f })
              line(hx + side * 0.12f * c, hy + side * 0.12f * s, hx + side * 0.47f * c, hy + side * 0.47f * s, 0.012f, green);
          }
          // the weapon: the Little Bird's heat (HEAT, its bar, the red warning), the Apache's rockets (HYDRA, its bar) and the cannon's rounds
          if (!ah) {
            sprite("notif_heat", -0.432f, -0.247f, 0.256f, 0.256f, hud.overheated ? red : green);
            bar(-0.065f, -0.247f, 0.465f, 0.036f, hud.heat, hud.overheated ? red : white);   // 05/12 HUD: the game's white bar (red overheated, inferred)
            if (hud.overheated)
              sprite("notif_warn", 0.308f, -0.247f, 0.256f, 0.256f, red);
          } else {
            sprite("notif_hydra", -0.367f, -0.177f, 0.256f, 0.128f, hud.rocketReload > 0.0f ? amber : green);
            bar(-0.133f, -0.200f, 0.192f, 0.017f, hud.rocketReload > 0.0f ? 0.0f : hud.rockets, green);
            if (hud.rocketReload > 0.0f)
              text(str::format(int(hud.rocketReload + 0.99f), " s"), -0.02f, -0.17f, 1.3f, amber);
            text(hud.cannonReload > 0.0f ? str::format("CANHAO ", int(hud.cannonReload + 0.99f), " s") : str::format("CANHAO ", hud.cannonRounds),
              -0.45f, -0.05f, 1.3f, hud.slot == 0 ? (hud.cannonReload > 0.0f ? amber : green) : dim);
            text(hud.slot == 1 ? "> FOGUETES" : "> CANHAO", -0.45f, 0.06f, 1.3f, green);
          }
          // the flares
          sprite("flares_icon", ah ? -0.513f : -0.583f, ah ? -0.361f : -0.431f, 0.205f, 0.205f, hud.flaresReady ? white : dim);
          if (!hud.flaresReady)
            text(str::format(int(hud.flareWait + 0.99f)), (ah ? -0.513f : -0.583f) + 0.12f, (ah ? -0.361f : -0.431f) - 0.03f, 1.3f, amber);
          // the hull
          {
            const float hx = ah ? 0.0f : -0.07f, hy = ah ? -0.361f : -0.431f;
            sprite("health_line", hx - 0.001f, hy - 0.10f, 0.691f, 0.885f, green);
            if (const VrImage* hb = m_gameImages.picture("FNVVR\\HeliPessoal\\vehicle_health.dds")) {   // 05/12 HUD: the game's white bar, cut at the hull's share
              const float share = std::clamp(hud.hull, 0.0f, 1.0f);
              list.drawImage(*hb, VrPaintImageUse::Shape, X(hx - 0.3455f), Y(hy + 0.043f), X(hx - 0.3455f + 0.691f * share), Y(hy - 0.043f), 0.0f, 0.0f, share, 1.0f, hud.hull > 0.25f ? white : red);
            }
            text(str::format(int(hud.hull * 100.0f + 0.5f), "%"), hx - 0.05f, hy - 0.12f, 1.3f, hud.hull > 0.25f ? green : red);
            if (hud.hull <= 0.25f)
              sprite("notif_warn", ah ? -0.265f : -0.335f, ah ? -0.463f : -0.533f, 0.276f, 0.276f, red);
          }
          // the controls: the collective in its box, the nose / turn dot in its circle, the roll's triangle
          {
            const float ix = ah ? 0.6f : 0.537f, ty = ah ? 0.098f : 0.031f, ry = ah ? -0.18f : -0.246f;
            sprite("square_outline", ix, ty, 0.108f, 0.108f, green);
            bar(ix, ty + 0.045f * std::clamp(hud.collective, -1.0f, 1.0f), 0.08f, 0.008f, 1.0f, green);
            sprite("squircle_r56w8", ix, ry, 0.128f, 0.128f, green);
            sprite("circle", ix + 0.05f * hud.stickYaw, ry - 0.05f * hud.stickPitch, 0.02f, 0.02f, green);
            const float a = hud.stickRoll * 0.785f;
            sprite("triangle64x64", ix + 0.1f * std::sin(a), ry + 0.1f * std::cos(a), 0.032f, 0.032f, green);
          }
          // the height: its meter and the arrow on it (0-250 m)
          {
            const float mx = ah ? 0.921f : 2.03f, my = ah ? 0.037f : 0.087f;
            sprite("altitude_meter", mx, my, 1.075f, 1.075f, green);
            const float ay = my - 0.45f + 0.9f * std::clamp(hud.altitude / 250.0f, 0.0f, 1.0f);
            sprite("arrow", mx + 0.196f, ay, 0.082f, 0.082f, green);
            text(str::format(int(hud.altitude + 0.5f), " m"), mx + 0.25f, ay - 0.02f, 1.3f, green);
          }

          if (!m_planeHud->paint(list)) {
            Logger::err("VR: Heli weapons: the game's HUD could not be drawn");
            m_planeHud.reset();
          }
        }

        if (m_planeHud) {
          // 05/12 HUD (user: "deixar exatamente igual do forefront ... veja o tamanho e posicao corretas"): the game's place, not ours: the
          // pilot's HUD (PilotHUD / HelicopterHUD, a child of the helicopter: fixed to the airframe) with its middle at (cx, cy) right / up of
          // the eyes and its plane `depth` ahead (read: the Apache's 2.464 m, the Little Bird's 2.686 m from its seat), its full size; the
          // menu's size / drop rows only offset it (100 % / 0 = exact). Before (05/12 C): 45 % and its top 12 degrees under the sight line,
          // centred on the eyes (its cx left out), facing the head
          const float hudSize = std::clamp(vrAircraftHeliHudSize(), 0.2f, 1.5f), hudDrop = std::clamp(vrAircraftHeliHudDrop(), 0.0f, 40.0f);
          const float showW = wm * hudSize, showH = hm * hudSize;
          // (+ 1.0 / 0.4 cm: the elements' places below were read 1 cm / 4 mm low of the prefab's against the seat; FASE2-HUD.md)
          const float px = cx * hudSize, py = (cy + (hud.model == 13 ? 0.010f : 0.004f)) * hudSize - depth * std::tan(hudDrop * 0.0174533f);
          const VrPose pose = airframePose(seat, px, py, depth);
          m_planeHud->show(pose, showW);
          static float s_saidSize = -1.0f, s_saidDrop = -1.0f;
          static uint32_t s_saidModel = 0;

          if (!s_heliHudShown || s_saidSize != hudSize || s_saidDrop != hudDrop || s_saidModel != hud.model) {
            s_saidSize = hudSize;
            s_saidDrop = hudDrop;
            s_saidModel = hud.model;
            Logger::info(str::format("VR: Heli weapons: the game's HUD (model ", hud.model, ", forefront-ref\\FASE2-HUD.md): its middle ", px, " m right, ", py, " m up, ", depth,
              " m ahead of the eyes; ", showW, " x ", showH, " m = ", (std::atan((px + 0.5f * showW) / depth) - std::atan((px - 0.5f * showW) / depth)) * 57.29578f, " x ",
              (std::atan((py + 0.5f * showH) / depth) - std::atan((py - 0.5f * showH) / depth)) * 57.29578f, " degrees, fixed to the airframe (the game's: ",
              wm, " x ", hm, " m at ", depth, " m, its middle ", cx, " right, ", cy, " up); size ", int(hudSize * 100.0f), " %, drop ", hudDrop,
              " degrees (the menu's offsets; 100 % / 0 = exact)"));
          }

          s_heliHudShown = true;
        }
      } else if (heliHud) {
        s_heliHudWait -= 1.0f / 60.0f;

        if (s_heliHudWait <= 0.0f) {
          s_heliHudWait = 0.2f;
          VrPaintList list(320, 200);
          list.fillRoundedRect(0.0f, 0.0f, 320.0f, 200.0f, 14.0f, VrColour { 0.02f, 0.05f, 0.03f, 0.78f });

          if (const VrPaintFont* font = m_gameImages.font()) {
            const VrColour colours[3] = { VrColour::fromRgba(0x7CF08CFFu), VrColour::fromRgba(0xF0C060FFu), VrColour::fromRgba(0xF06050FFu) };
            const float ys[5] = { 30.0f, 64.0f, 110.0f, 142.0f, 174.0f };

            for (uint32_t i = 0; i < 5; i++)
              if (!hud.lines[i].empty())
                list.drawText(*font, hud.lines[i], 16.0f, ys[i], 1.05f, colours[std::min(hud.colour[i], 2u)]);

            const float bar = std::clamp(hud.bar, 0.0f, 1.0f);
            const VrColour barColour = hud.barHot ? (bar > 0.8f ? colours[2] : bar > 0.5f ? colours[1] : colours[0]) : (bar < 0.25f ? colours[1] : colours[0]);
            list.fillRect(120.0f, 52.0f, 300.0f, 72.0f, VrColour { 0.1f, 0.1f, 0.1f, 0.9f });
            list.fillRect(120.0f, 52.0f, 120.0f + 180.0f * bar, 72.0f, barColour);
          }

          if (!m_planeHud->paint(list)) {
            Logger::err("VR: Heli weapons: the HUD could not be drawn");
            m_planeHud.reset();
          }
        }

        if (m_planeHud) {
          const float u = VrGameUnitsPerMetre;
          VrVector3 point = seat.position + seat.forward * (1.0f * u) - seat.up * (0.28f * u);
          VrVector3 local = vrComputeGamePointInReference(m_gameCameraPose, point, u);
          VrPose pose;
          pose.position    = m_reference.position + vrRotate(m_reference.orientation, local);
          pose.orientation = m_headPose.orientation;
          m_planeHud->show(pose, 0.22f);

          if (!s_heliHudShown)
            Logger::info("VR: Heli weapons: the HUD shown (1 m ahead, 0.28 m under the eyes; d3d9.vrHeliWeaponHud)");

          s_heliHudShown = true;
        }
      } else if (s_heliHudShown) {
        if (m_planeHud)
          m_planeHud->hide();

        s_heliHudShown = false;
        s_heliHudWait = 0.0f;
      }
    }

    // The gunsight: far along the game camera's line (where the mod converges the guns), over the scene, facing
    // the head, its size for its distance
    if (!m_gunsight)
      return;

    // 21/11: in the Gazelle / Alouette, where XRE's gun's shots go
    VrVector3 heliPoint;
    bool heliSight = state == VrGameStateKind::InGame && m_hasReference && m_hasHeadPose && m_aircraft.kind() == VrAircraft::Kind::Vertibird
      && m_aircraft.vertibirdGunPoint(heliPoint, m_vertibirdDt);

    // 21/11 (user: "the last airplane's sight must be its own"): none drawn in the biplane (its ring sight)
    if (!heliSight && (!flying || !m_hasAircraftAim || !m_hasReference || !m_hasHeadPose || vrOptionsPlaneIndex() == 3)) {
      m_gunsight->hide();
      return;
    }

    // 05/12 B2: in the personal 12/13 with the game's sprites: its reticle (the pilots' Crosshair, 4.6 m at ~75 m; the Apache's cannon by
    // the head: its gunner's four lines and edges)
    static int s_sightKind = 0;
    float sightAngle = AircraftSightSize;
    {
      VrHeliHud sightHud;
      int kind = 0;

      const bool sightKnown = heliSight && vrAircraftHeliHud(sightHud);

      // 05/12 jet B: the jet's own sight (kind 3: its crosshair, the flight path marker, the lock)
      if (sightKnown && sightHud.jet) {
        if (m_gameImages.picture("FNVVR\\JatoVTOL\\hud_crosshair_icon2.dds"))
          kind = 3;
      } else if (sightKnown && m_gameImages.picture("FNVVR\\HeliPessoal\\crosshair_thicker_backdrop.dds")) {
        kind = sightHud.model == 13 && sightHud.slot == 0 ? 2 : 1;
      }

      if (kind != s_sightKind) {
        s_sightKind = kind;
        m_gunsightPainted = false;
      }

      if (kind == 1)
        sightAngle = sightHud.model == 13 ? 0.0643f : 0.0599f;
      else if (kind == 2)
        sightAngle = 0.16f;
      else if (kind == 3)
        sightAngle = 0.55f;   // 05/12 jet B: its sight's panel (the flight path and the lock move on it: painted 30 times a second)

      static float s_jetSightWait = 0.0f;

      if (kind == 3) {
        s_jetSightWait -= std::clamp(m_vertibirdDt, 0.0f, 0.1f);

        if (s_jetSightWait <= 0.0f) {
          s_jetSightWait = 1.0f / 30.0f;
          m_gunsightPainted = false;
        }
      }

      if (kind && !m_gunsightPainted) {
        VrPaintList list(kind == 3 ? 512 : 256, kind == 3 ? 512 : 256);

        if (kind == 3) {
          // 05/12 jet B: the jet's sight as the game's (its sprites): its crosshair in the middle, the flight path marker where it goes (its
          // velocity), the lock's square / reticle on the target; a panel 0.55 rad wide on the sight point, facing the head: a way's place on
          // it is where that way crosses the panel's plane (the head's right / up from the panel's middle)
          const VrColour g = { 0.0f, 1.0f, 0.0f, 1.0f }, r = { 1.0f, 0.15f, 0.1f, 1.0f }, a = { 1.0f, 0.63f, 0.08f, 1.0f };
          const VrGameCameraPose head = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
          const VrVector3 c = heliPoint - head.position;
          const float cf = vrDot(c, head.forward), w = vrLength(c) * sightAngle;
          auto mark = [&] (const VrVector3& way, float& px, float& py) {
            const float vf = vrDot(way, head.forward);

            if (vf <= 1e-3f || cf <= 1e-3f || w <= 1e-3f)
              return false;

            const VrVector3 p = way * (cf / vf) - c;
            px = 256.0f + vrDot(p, head.right) / w * 512.0f;
            py = 256.0f - vrDot(p, head.up) / w * 512.0f;
            return px > 24.0f && px < 488.0f && py > 24.0f && py < 488.0f;
          };
          auto sprite = [&] (const char* name, float x, float y, float s, const VrColour& colour) {
            if (const VrImage* image = m_gameImages.picture(std::string("FNVVR\\JatoVTOL\\hud_") + name + ".dds"))
              list.drawImage(*image, VrPaintImageUse::Shape, x - 0.5f * s, y - 0.5f * s, x + 0.5f * s, y + 0.5f * s, 0.0f, 0.0f, 1.0f, 1.0f, colour);
          };
          // 05/12 HUD: the game's sizes (NetJet/JetHUD/Weapons, read): crosshair and flight path 0.2595 rad, the visor 0.384 rad, its reticle 0.0486 rad
          constexpr float PxPerRad = 512.0f / 0.55f;
          const VrColour wh = { 1.0f, 1.0f, 1.0f, 1.0f };
          sprite("crosshair_icon2", 256.0f, 256.0f, 0.2595f * PxPerRad, g);

          if (sightHud.slot == 1)
            sprite("jet_lockonreticle", 256.0f, 256.0f, 0.384f * PxPerRad, g);
          float px = 0.0f, py = 0.0f;

          if (sightHud.speed > 5.0f && vrLength(sightHud.velocity) > 1e-3f && mark(sightHud.velocity, px, py))
            sprite("vector_crosshair", px, py, 0.2595f * PxPerRad, wh);

          if (sightHud.lock > 0 && mark(sightHud.target - head.position, px, py))
            sprite("square_outline", px, py, 0.0486f * PxPerRad, sightHud.lock == 2 ? wh : VrColour { 1.0f, 1.0f, 1.0f, 0.6f });

          (void) r;
          (void) a;
        } else if (kind == 1) {
          if (const VrImage* image = m_gameImages.picture("FNVVR\\HeliPessoal\\crosshair_thicker_backdrop.dds"))
            list.drawImage(*image, VrPaintImageUse::Shape, 0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 0.0f, 1.0f, 1.0f, VrColour { 1.0f, 1.0f, 1.0f, 1.0f });
        } else {
          const VrColour g = { 0.0f, 1.0f, 0.0f, 1.0f };   // lines from a third to the end of the half, 4 % thick, an edge at the inner end
          list.fillRect(128.0f - 3.0f, 0.0f, 128.0f + 3.0f, 85.0f, g);
          list.fillRect(128.0f - 3.0f, 171.0f, 128.0f + 3.0f, 256.0f, g);
          list.fillRect(0.0f, 128.0f - 3.0f, 85.0f, 128.0f + 3.0f, g);
          list.fillRect(171.0f, 128.0f - 3.0f, 256.0f, 128.0f + 3.0f, g);
          list.fillRect(85.0f - 3.0f, 128.0f - 14.0f, 85.0f + 3.0f, 128.0f + 14.0f, g);
          list.fillRect(171.0f - 3.0f, 128.0f - 14.0f, 171.0f + 3.0f, 128.0f + 14.0f, g);
          list.fillRect(128.0f - 14.0f, 85.0f - 3.0f, 128.0f + 14.0f, 85.0f + 3.0f, g);
          list.fillRect(128.0f - 14.0f, 171.0f - 3.0f, 128.0f + 14.0f, 171.0f + 3.0f, g);
        }

        m_gunsightPainted = m_gunsight->paint(list);
      }
    }

    if (!m_gunsightPainted) {
      VrPaintList list(256, 256);
      VrColour colour = VrColour::fromRgba(0xA8F0B8FFu);
      list.fillSector(128.0f, 128.0f, 96.0f, 104.0f, 0.0f, 6.2831853f, colour.faded(0.85f));
      list.fillSector(128.0f, 128.0f, 0.0f, 7.0f, 0.0f, 6.2831853f, colour);
      list.fillRect(124.0f, 20.0f, 132.0f, 72.0f, colour);
      list.fillRect(124.0f, 184.0f, 132.0f, 236.0f, colour);
      list.fillRect(20.0f, 124.0f, 72.0f, 132.0f, colour);
      list.fillRect(184.0f, 124.0f, 236.0f, 132.0f, colour);
      m_gunsightPainted = m_gunsight->paint(list);

      if (!m_gunsightPainted) {
        Logger::err("VR: Aircraft: failed to draw the gunsight");
        m_gunsight.reset();
        return;
      }
    }

    VrVector3 point = heliSight ? heliPoint : m_aircraftAim.position + m_aircraftAim.forward * (AircraftSightDistance * VrGameUnitsPerMetre);
    // 20/11 (user: "check that the shots follow the sight exactly"): at the point the guns converge on (Fire.gek's GetReticlePos),
    // not 250 m along the game camera's line (seen from our eyes ~2.5 m off it, a nearer or further target sat off the sight)
    VrVector3 converge;

    if (heliSight)
      point = heliPoint;
    else if (vrAircraftAimPoint(converge) && vrLength(converge - m_aircraftAim.position) > 20.0f * VrGameUnitsPerMetre)
      point = converge;
    // 21/11 (user: the sights' frames): the sight's distance eased (~0.15 s) along its way from the eyes
    {
      VrVector3 from = m_gameCameraPose.position;
      VrVector3 way = point - from;
      float distance = vrLength(way);

      if (distance > 1.0f) {
        way = way * (1.0f / distance);
        float ease = 1.0f - std::exp(-std::clamp(m_vertibirdDt, 0.0f, 0.1f) / 0.15f);
        m_sightDistance = m_sightDistance > 1.0f ? m_sightDistance + (distance - m_sightDistance) * ease : distance;
        point = from + way * m_sightDistance;
      }
    }

    VrVector3 local = vrComputeGamePointInReference(m_gameCameraPose, point, VrGameUnitsPerMetre);
    VrPose pose;
    pose.position    = m_reference.position + vrRotate(m_reference.orientation, local);
    pose.orientation = m_headPose.orientation;
    m_gunsight->show(pose, vrLength(pose.position - m_headPose.position) * sightAngle);   // 05/12 B2: the game's reticle at its own size
  }


  void VrStereoRenderer::updateGuidedMissiles(const VrInputState& input, VrGameStateKind state) {
    // 08/11 (user: the XRE Smart Arms' guided missiles in VR): its script (compiled only, read from its bytes) asks each frame
    // for the game's attack and aim controls through xNVSE, which sees the keyboard and mouse alone: both together mark the
    // target at the reticle, the attack alone with a target launches, and it keeps the launcher from firing by itself while
    // aiming or with no target. Launcher in hand: the left trigger is the right mouse button, the right trigger the left one
    constexpr int32_t LauncherType = 9;
    int32_t type = -1;
    const uint8_t* weapon = VrWeaponDrawn::equippedWeapon(type);
    bool able = state == VrGameStateKind::InGame && input.hasActions && weapon && type == LauncherType
      && m_weaponDrawn && !m_weaponDrawn->playerHolstered() && !vrAircraftPiloting() && !vrTitanModeActive()
      && !(m_quickMenu && m_quickMenu->isOpen()) && !(m_quickWheel && m_quickWheel->isOpen());

    if (able && m_smartArms < 0) {
      void* player = *reinterpret_cast<void* const*>(VrGame::Player);
      void* script = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to GetModIndex \"XRE - Smart Arms.esp\"\nSetFunctionValue iVal\nEnd\n");
      double index = 255.0;
      m_smartArms = script && vrNvseNumber(script, player, index) && index >= 0.0 && index < 255.0 ? 1 : 0;
      Logger::info(m_smartArms ? "VR: Guided missiles: XRE - Smart Arms.esp is loaded: with a launcher, the left trigger is its aim, both triggers mark the target, the right one launches"
                               : "VR: Guided missiles: no XRE - Smart Arms.esp");
    }

    able = able && m_smartArms > 0;

    bool aim  = able && input.actions.isPressed(VrAction::Magazine) && !(m_manualReload && m_manualReload->leftHandBusy());
    bool fire = able && input.actions.isPressed(VrAction::Attack);

    auto button = [] (bool down, DWORD press, DWORD release) {
      INPUT event = { };
      event.type       = INPUT_MOUSE;
      event.mi.dwFlags = down ? press : release;
      SendInput(1, &event, sizeof(event));
    };

    if (aim != m_smartAim) {
      button(aim, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP);
      m_smartAim = aim;
    }

    if (fire != m_smartFire) {
      button(fire, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP);
      m_smartFire = fire;

      if (fire && m_smartLogs++ < 20)
        Logger::info(aim ? "VR: Guided missiles: both triggers, for its script a target marked" : "VR: Guided missiles: the right trigger, for its script a launch if a target is marked");
    }
  }


  namespace VertibirdKey {

    enum : uint32_t {
      TiltForward, TiltBack, TurnLeft, TurnRight, Climb, Drop, SideLeft, SideRight, ThrottleUp, ThrottleDown,
      Fire, Exit, Weapon, Menu, Boosters, Zoom, SearchLight, WalkW, WalkA, WalkS, WalkD, KeyCount,
    };

  }


  void VrStereoRenderer::showCabinPrompt(const std::string& text, const VrInputState& input, VrHand hand) {
    // 09/11 (user: "they do not show as before, to press A"): where the game's own prompt is, in its colour: at the fingertip
    const VrControllerState& controller = input.controllers[uint32_t(hand)];

    if (text.empty() || !m_cabinPrompt || !controller.isActive || !m_hasHeadPose) {
      if (m_cabinPromptShown && m_cabinPrompt)
        m_cabinPrompt->hide();

      m_cabinPromptShown = false;
      return;
    }

    if (text != m_cabinPromptText) {
      float width = float(m_cabinPromptList->width()), height = float(m_cabinPromptList->height());
      m_cabinPromptList->clear();
      m_cabinPromptList->fillRoundedRect(0.0f, 0.0f, width, height, 0.2f * height, VrColour { 0.0f, 0.0f, 0.0f, 0.72f });

      if (const VrPaintFont* font = m_gameImages.font())
        m_cabinPromptList->drawTextBlock(*font, text, 0.5f * width, 0.5f * height, 0.94f * width, 1.5f, 0.8f, 2, VrGameImages::hudColour());

      if (!m_cabinPrompt->paint(*m_cabinPromptList)) {
        Logger::err("VR: Aircraft: the cabin's prompt could not be drawn, it is not shown");
        m_cabinPrompt.reset();
        return;
      }

      m_cabinPromptText = text;
    }

    m_cabinPrompt->show(vrComputePromptPanelPose(controller, m_headPose), 0.26f);
    m_cabinPromptShown = true;
  }


  void VrStereoRenderer::updateVertibirdControls(const VrInputState& input, VrGameStateKind state) {
    // 08/11 (user: the XRE Vertibird flown in VR): its script reads the keyboard (xNVSE's IsKeyPressed, the keys in its
    // globals, these its defaults). The sticks as a stick: a key pressed a share of the frames, as far as they are pushed
    struct Key {
      WORD        scan;
      bool        extended;
      const char* name;
    };

    using namespace VertibirdKey;

    static constexpr Key Keys[KeyCount] = {
      { 0x48, false, "Num8" }, { 0x50, false, "Num2" }, { 0x4B, false, "Num4" }, { 0x4D, false, "Num6" },
      { 0x48, true, "Up" }, { 0x50, true, "Down" }, { 0x4B, true, "Left" }, { 0x4D, true, "Right" },
      { 0x47, false, "Num7" }, { 0x4F, false, "Num1" },
      { 0x1D, true, "Right Ctrl" }, { 0x1C, true, "Num Enter" }, { 0x35, true, "Num/" }, { 0x37, false, "Num*" },
      { 0x49, false, "Num9" }, { 0x51, true, "PgDn" }, { 0x4A, false, "Num-" },
      { 0x11, false, "W" }, { 0x1E, false, "A" }, { 0x1F, false, "S" }, { 0x20, false, "D" },
    };
    static_assert(KeyCount == VertibirdKeyCount);

    bool usable = state == VrGameStateKind::InGame && input.hasActions;
    // Shutting down the pilot stays in the seat, a press of B there must not start a landing
    bool flying = usable && vrAircraftPiloting() && m_aircraft.kind() == VrAircraft::Kind::Vertibird && !m_aircraft.vertibirdShuttingDown();
    bool cabin  = usable && m_aircraft.vertibirdCabin();
    bool keys[KeyCount] = { };
    bool inside = flying && m_aircraft.vertibirdInterior();
    // 12/11 review: back in the seat from walking in the cabin (the left stick its walk there, its climb in the seat)
    static bool s_insideWas = false;
    bool insideWas = s_insideWas;
    s_insideWas = inside;

    if (inside) {
      // 08/11: on foot in its interior: the left stick walks towards where the head looks, B back to the seat. It hovers: nothing goes to the aircraft
      m_aircraft.vertibirdSticks(0.0f, 0.0f, 0.0f, 0.0f);
      // 08/11 (user: "at the back the right stick does not turn the character"): as on foot: the same steps or smooth turning as the game's options
      m_aircraft.vertibirdTurn(m_vertibirdTurn.update(input.actions.turn.x, m_vertibirdDt));
      VrVector3 eyes, right, forward, up;

      if (m_aircraft.vertibirdFrame(eyes, right, forward, up)) {
        float a = vrDot(m_vertibirdHeadForward, right), c = vrDot(m_vertibirdHeadForward, forward);
        float length = std::sqrt(a * a + c * c);

        if (length > 1e-3f) {
          a /= length;
          c /= length;
          float push = input.actions.move.y, side = input.actions.move.x;
          push = std::abs(push) < 0.15f ? 0.0f : push;
          side = std::abs(side) < 0.15f ? 0.0f : side;
          float acrossWay = push * a + side * c, alongWay = push * c - side * a;
          m_aircraft.vertibirdWalk(acrossWay, alongWay, m_vertibirdDt);
          VrVector3 way = right * acrossWay + forward * alongWay;
          float wayLength = vrLength(way);
          m_vertibirdWalkSpeed = std::min(wayLength, 1.0f) * 2.0f;
          m_vertibirdWalkWay = wayLength > 1e-3f ? way * (1.0f / wayLength) : VrVector3 { };
        }

        m_vertibirdLegsWay = forward;

        // 09/11 (user: "I cannot use the things"): what a hand points at or touches, as the game's activation (along the hands), else what he looks at:
        // its name and what A does on the HUD, A does it
        int32_t item = -1;
        float bestScore = 1e9f;
        constexpr float MostFar = 2.6f;
        const float u = VrGameUnitsPerMetre;
        uint32_t things = m_hasReference ? m_aircraft.vertibirdItemCount() : 0;

        auto consider = [&] (const VrVector3& from, const VrVector3& way, float bias) {
          for (uint32_t t = 0; t < things; t++) {
            VrVector3 point;
            float radius = 0.0f;

            if (!m_aircraft.vertibirdItemPoint(t, point, radius))
              continue;

            VrVector3 to = vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, point, u)) - from;
            float dist = vrLength(to), along = vrDot(to, way), reach = radius / u;

            if (dist > MostFar || along < -reach)
              continue;

            float off = dist < reach ? 0.0f : std::sqrt(std::max(0.0f, dist * dist - along * along));

            if (off < reach && off / reach + bias < bestScore) {
              bestScore = off / reach + bias;
              item = int32_t(t);
            }
          }
        };

        VrHand promptHand = VrHand::Right;

        for (VrHand hand : { VrHand::Right, VrHand::Left }) {
          const VrControllerState& controller = input.controllers[uint32_t(hand)];
          int32_t before = item;

          if (controller.isActive)
            consider(controller.aimPose.position, vrRotate(controller.aimPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f }), 0.0f);

          if (item != before)
            promptHand = hand;
        }

        if (item < 0 && m_hasHeadPose)
          consider(m_headPose.position, vrRotate(m_headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f }), 0.0f);

        if (item != m_vertibirdItem) {
          m_vertibirdItem = item;

          if (item >= 0)
            m_backend.applyHaptic(promptHand, 0.1f, 15'000'000);
        }

        // 04/12 (d3d9.vrVertibirdDoorGun): the door gun held, its own prompt, and A uses nothing (the jump door, 'Porta de salto', is right
        // at the gun: A there would jump out); a free hand near its handles, its prompt when no thing is pointed at
        bool gunHeld = vrDoorGunHeld();
        showCabinPrompt(m_aircraft.vertibirdLying() ? std::string(m_aircraft.vertibirdCanSleep() ? "A) Dormir   B) Levantar" : "Pouse para dormir   B) Levantar")
          : gunHeld ? std::string(vrDoorGunPrompt()) : item >= 0 ? m_aircraft.vertibirdItemLabel(item) : std::string(vrDoorGunPrompt()), input, promptHand);

        bool a2 = input.actions.isPressed(VrAction::Activate);

        if (a2 && !m_vertibirdAWas) {
          if (m_aircraft.vertibirdLying())
            m_aircraft.vertibirdSleep();
          else if (item >= 0 && !gunHeld)
            m_aircraft.vertibirdItemUse(item);
        }

        m_vertibirdAWas = a2;
      }

      // 09/11 (user: "a button to stand up and sit"): the left stick's click, as crouching and standing on foot
      bool stickClick = input.actions.isPressed(VrAction::Sneak);

      if (stickClick && !m_vertibirdStickWas) {
        m_aircraft.vertibirdSitNearest();
        m_backend.applyHaptic(VrHand::Left, 0.3f, 40'000'000);
      }

      m_vertibirdStickWas = stickClick;

      bool b = input.actions.isPressed(VrAction::Jump);

      if (b && !m_vertibirdBWas) {
        if (m_aircraft.vertibirdLying())
          m_aircraft.vertibirdGetUp();
        else
          m_aircraft.vertibirdSetInterior(false);

        m_backend.applyHaptic(VrHand::Right, 0.3f, 40'000'000);
      }

      m_vertibirdBWas      = b;
      m_vertibirdExitHold  = 0;
      m_vertibirdOutArmed  = false;
      m_vertibirdGoingDown = false;
      m_vertibirdPanelLand = false;
    } else if (flying) {
      m_vertibirdTurn.reset();
      auto held = [&] (VrAction action) { return input.actions.isPressed(action); };

      bool stickClick = held(VrAction::Sneak);

      // 21/11 (user: "inside the helicopter I was out of it for a few seconds"; the log: the third-person view asked by the left stick's
      // click while it was pushed to climb/turn): in the helicopters the view needs the click HELD 0.4 s (a push's click does nothing)
      static float clickHeld = 0.0f;
      static bool  clickDone = false;
      clickHeld = stickClick ? clickHeld + m_vertibirdDt : 0.0f;

      if (!stickClick)
        clickDone = false;

      if (vrOptionsVertibirdModel() >= 8) {
        if (stickClick && !clickDone && clickHeld >= 0.4f) {
          clickDone = true;
          m_heliChase = !m_heliChase;
          Logger::info(m_heliChase ? "VR: Aircraft: left stick click held: helicopter third-person view asked" : "VR: Aircraft: left stick click held: back to the cockpit");
          m_backend.applyHaptic(VrHand::Left, 0.3f, 40'000'000);
        }
      } else if (stickClick && !m_vertibirdStickWas) {
        m_aircraft.vertibirdStandUp();
        m_backend.applyHaptic(VrHand::Left, 0.3f, 40'000'000);
      }

      m_vertibirdStickWas = stickClick;

      // 12/11 (user: "when he boards, don't let it go up by itself"; the host's log: "key Up pressed" 22 times and "key Num/"
      // as he sat down): he walked in with the left stick pushed (its climb key) and boarded with A (its weapon key): each
      // held back from the aircraft until let go once
      if (!m_vertibirdFlying || insideWas) {
        m_vertibirdClimbHeld = std::abs(input.actions.move.y) >= 0.15f;
        m_vertibirdAHeld = held(VrAction::Activate);

        if (m_vertibirdClimbHeld || m_vertibirdAHeld)
          Logger::info(str::format("VR: Aircraft: sat in the Vertibird with ", m_vertibirdClimbHeld ? str::format("the left stick held (", input.actions.move.y, ")") : std::string(),
            m_vertibirdClimbHeld && m_vertibirdAHeld ? " and " : "", m_vertibirdAHeld ? "A held" : "", ": not passed to it until let go (it would climb by itself)"));
      }

      if (m_vertibirdClimbHeld && std::abs(input.actions.move.y) < 0.15f) {
        m_vertibirdClimbHeld = false;
        Logger::info("VR: Aircraft: the left stick let go since boarding: up and down on it from now");
      }

      if (m_vertibirdAHeld && !held(VrAction::Activate))
        m_vertibirdAHeld = false;

      float liftStick = m_vertibirdClimbHeld ? 0.0f : input.actions.move.y;

      auto pulse = [] (float push, float& share) {
        float amount = std::abs(push);

        if (amount < 0.15f) {
          share = 0.0f;
          return false;
        }

        if (amount > 0.9f)
          return true;

        share += amount;

        if (share < 1.0f)
          return false;

        share -= 1.0f;
        return true;
      };

      auto axis = [&] (float push, float& share, uint32_t plus, uint32_t minus) {
        bool on = pulse(push, share);
        keys[plus]  = on && push > 0.0f;
        keys[minus] = on && push < 0.0f;
      };

      // 08/11 (user: "full control, loops, rolling over"; then: rolling on the right stick): flown free the sticks go to the aircraft: right
      // stick nose and rolling over, left stick up and down along its own up, and turning. Its script's own keys for these are left alone
      bool free = m_aircraft.vertibirdFree();
      bool heliTaken[2] = { false, false };   // 05/12 build A: a hand on the personal 12/13's collective / cyclic

      if (free) {
        auto stick = [] (float push) {
          float amount = std::abs(push);
          return amount < 0.15f ? 0.0f : std::copysign((amount - 0.15f) / 0.85f, push);
        };

        float sp = stick(input.actions.turn.y), sy = stick(input.actions.move.x), sr = stick(input.actions.turn.x), sl = stick(liftStick);

        // 05/12 build A: the helicopters (8-13): the VR menu's stick sensitivity and inverted nose (100 % / off = as before); the personal
        // 12/13: the cyclic and the collective taken in the hands (Forefront's "Stick Flying"; the thumbsticks keep working)
        if (vrOptionsVertibirdModel() >= 8) {
          VrHeliHands hands;

          if (m_hasReference) {
            for (uint32_t h = 0; h < 2; h++) {
              const VrControllerState& controller = input.controllers[h];
              hands.tracked[h] = controller.isActive;

              if (controller.isActive)
                hands.pose[h] = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, controller.gripPose), VrGameUnitsPerMetre);
            }

            hands.grip[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::TwoHandGrip);
            hands.grip[uint32_t(VrHand::Right)] = input.actions.isPressed(VrAction::Grab);
          }

          VrHeliSticks taken;

          if (m_aircraft.heliStickFlying(hands, m_vertibirdDt, taken)) {
            if (taken.taken[1]) {
              sp = taken.pitch;
              sr = taken.roll;
              sy = std::clamp(sy + taken.yaw, -1.0f, 1.0f);
            }

            if (taken.taken[0])
              sl = std::clamp(sl + taken.lift, -1.0f, 1.0f);
          }

          for (uint32_t h = 0; h < 2; h++) {
            heliTaken[h] = taken.taken[h];

            if (taken.haptic[h] > 0.0f)
              m_backend.applyHaptic(h ? VrHand::Right : VrHand::Left, taken.haptic[h], 60'000'000);
          }

          const bool jetModel = vrJetIs(vrOptionsVertibirdModel());   // 05/12: the jet's own (as the game: separate for the jet)
          const float sens = jetModel ? vrJetSensitivity() : vrAircraftHeliSensitivity();
          sp = std::clamp(sp * sens, -1.0f, 1.0f);
          sr = std::clamp(sr * sens, -1.0f, 1.0f);
          sy = std::clamp(sy * sens, -1.0f, 1.0f);

          if (jetModel ? vrJetInvertPitch() : vrAircraftHeliInvertPitch())
            sp = -sp;
        }

        m_aircraft.vertibirdSticks(sp, sy, sr, sl);
      } else {
        VrHeliSticks none;
        m_aircraft.heliStickFlying(VrHeliHands { }, m_vertibirdDt, none);   // 05/12 build A: not flying free: the hands let go
        m_aircraft.vertibirdSticks(0.0f, 0.0f, 0.0f, 0.0f);
        axis(input.actions.turn.y, m_vertibirdShare[0], TiltForward, TiltBack);
        axis(input.actions.turn.x, m_vertibirdShare[1], TurnRight, TurnLeft);
        axis(liftStick, m_vertibirdShare[2], Climb, Drop);
        axis(input.actions.move.x, m_vertibirdShare[3], SideRight, SideLeft);
      }

      // 08/11 (user: "near the ground I press B and it should land"): B starts it from this high (units): the key that goes
      // down until this near the floor, then the script's own landing. Pushed up meanwhile, it is called off. On the
      // ground, a new press held gets out
      constexpr float LandFrom = 1000.0f, LandHandOver = 120.0f;
      constexpr uint32_t OutAfterFrames = 50;
      bool b = held(VrAction::Jump);
      float floorDistance = m_aircraft.vertibirdFloor();
      int32_t landing = m_aircraft.vertibirdLanding();

      // The panel's button asks the same
      bool panelLand = m_vertibirdPanelLand;
      m_vertibirdPanelLand = false;

      if (panelLand && landing == 0 && m_aircraft.vertibirdControlsOn()) {
        if (floorDistance < LandFrom) {
          m_vertibirdGoingDown = true;
          Logger::info(str::format("VR: Aircraft: the panel sends the Vertibird down to land, ", floorDistance / VrGameUnitsPerMetre, " m over the floor"));
        } else {
          Logger::info(str::format("VR: Aircraft: too high to land (", floorDistance / VrGameUnitsPerMetre, " m over the floor, ", LandFrom / VrGameUnitsPerMetre, " m at most)"));
          m_aircraft.vertibirdAssist(true, false);
        }
      }

      if (b && !m_vertibirdBWas) {
        m_vertibirdOutArmed = landing == 3;
        m_vertibirdExitHold = 0;

        if (landing == 0 && m_aircraft.vertibirdControlsOn()) {
          if (floorDistance < LandFrom) {
            m_vertibirdGoingDown = true;
            m_backend.applyHaptic(VrHand::Right, 0.4f, 50'000'000);
            Logger::info(str::format("VR: Aircraft: the Vertibird goes down to land, ", floorDistance / VrGameUnitsPerMetre, " m over the floor"));
          } else {
            // Too high: it comes back to level, which is what is wanted when lost upside down
            m_backend.applyHaptic(VrHand::Right, 0.1f, 25'000'000);
            Logger::info(str::format("VR: Aircraft: too high to land (", floorDistance / VrGameUnitsPerMetre, " m over the floor, ", LandFrom / VrGameUnitsPerMetre, " m at most)"));
            m_aircraft.vertibirdAssist(true, false);
          }
        }
      }

      m_vertibirdBWas = b;
      m_vertibirdExitHold = b && m_vertibirdOutArmed ? m_vertibirdExitHold + 1 : 0;

      if (m_vertibirdGoingDown) {
        if (landing != 0 || input.actions.move.y > 0.5f) {
          m_vertibirdGoingDown = false;
          m_aircraft.vertibirdAssist(false, false);
        } else if (floorDistance < LandHandOver) {
          m_vertibirdGoingDown = false;
          m_aircraft.vertibirdAssist(false, false);
          m_aircraft.vertibirdLand();
          Logger::info("VR: Aircraft: the Vertibird lands");
        } else if (free) {
          m_aircraft.vertibirdAssist(true, true);
        } else {
          keys[Drop]  = true;
          keys[Climb] = false;
        }
      }

      keys[ThrottleUp]   = held(VrAction::Magazine);
      keys[ThrottleDown] = held(VrAction::TwoHandGrip);
      keys[Fire]         = held(VrAction::Attack);
      keys[Exit]         = m_vertibirdExitHold > OutAfterFrames;
      keys[Weapon]       = held(VrAction::Activate) && !m_vertibirdAHeld;

      // 12/11: on the ground (its landing done), the climb key is its own take-off (the XRE's ReTakeOff)
      if (landing == 3 && keys[Climb] && !m_vertibirdTakeOffSaid)
        Logger::info(str::format("VR: Aircraft: on the ground, the pilot's left stick up (", input.actions.move.y, "): its climb key, the XRE's own take-off"));

      m_vertibirdTakeOffSaid = landing == 3 && keys[Climb];

      // 04/12 (d3d9.vrVertibirdThermal; vr_thermal.cpp): X held is the thermal chord's first half (X held + Y), so the XRE's menu is X's
      // clean TAP (released within 0.5 s, no Y), pulsed as the panel's MENU button pulses it; the key off, X as it was pressed, as before
      if (vrThermalEnabled()) {
        keys[Menu] = false;

        if (vrThermalTakeMenuTap())
          m_vertibirdPanelKeys[Menu] = 8;
      } else {
        keys[Menu] = held(VrAction::Reload);
      }
      keys[Boosters]     = held(VrAction::Grab);
      // 06/12 (d3d9.vrJetHoverLeftStick): in the jet the right stick's click asks the hover (it slows down first), not XRE's zoom key
      {
        static bool s_jetClickWas = false;
        const bool jetClick = vrJetIs(vrOptionsVertibirdModel()) && vrJetHoverLeftStickOn();
        const bool click = held(VrAction::Vats);

        if (jetClick && click && !s_jetClickWas)
          vrJetHoverRequest();

        s_jetClickWas = click;
        keys[Zoom] = click && !jetClick;
      }

      // 05/12 build B (d3d9.vrHeliWeapons): the personal 12/13's weapons: RT fires when the gun is ready (heat, magazine, reload), A switches
      // the Apache's cannon / rockets (XRE's weapon key pressed by us until its weapon is the chosen one), LT the flares with the force flight
      {
        VrHeliArmsIn armsIn;
        armsIn.fire = held(VrAction::Attack);
        armsIn.weaponPress = held(VrAction::Activate) && !m_vertibirdAHeld && !m_heliAWas;
        armsIn.flares = held(VrAction::Magazine) && m_aircraft.vertibirdFree() && vrAircraftHeliForceModel();
        m_heliAWas = held(VrAction::Activate);
        VrHeliArmsOut armsOut;

        if (vrAircraftHeliArms(armsIn, m_vertibirdDt, armsOut)) {
          keys[Fire] = armsOut.fire;
          keys[Weapon] = armsOut.weaponPulse;

          if (armsOut.flaresUsed && vrAircraftHeliForceModel())   // the left trigger is the flares', not XRE's power (unused by the force flight)
            keys[ThrottleUp] = false;

          for (uint32_t h = 0; h < 2; h++)
            if (armsOut.haptic[h] > 0.0f)
              m_backend.applyHaptic(h ? VrHand::Right : VrHand::Left, armsOut.haptic[h], 50'000'000);
        }
      }

      // 05/12 build A: a grip holding the personal 12/13's collective / cyclic is not the power-down key / the boosters
      if (heliTaken[0])
        keys[ThrottleDown] = false;

      if (heliTaken[1])
        keys[Boosters] = false;

      for (uint32_t i = 0; i < KeyCount; i++) {
        if (m_vertibirdPanelKeys[i]) {
          m_vertibirdPanelKeys[i]--;
          keys[i] = true;
        }
      }
    } else {
      m_vertibirdExitHold  = 0;
      m_vertibirdBWas      = false;
      m_vertibirdOutArmed  = false;
      m_vertibirdGoingDown = false;
      m_vertibirdPanelLand = false;
      m_aircraft.vertibirdSticks(0.0f, 0.0f, 0.0f, 0.0f);
      VrHeliSticks none;
      m_aircraft.heliStickFlying(VrHeliHands { }, m_vertibirdDt, none);   // 05/12 build A: not flying: the hands let go
    }

    // 04/12 (user: New Vegas Drivables' door minigun on ours; d3d9.vrVertibirdDoorGun; vr_door_gun.cpp): the vanilla minigun hung at the jump
    // door of our cabin's back while we pilot ours; walking in the interior (it hovers), a grip on its handles takes it, the hands aim it, the
    // right trigger fires (a haptic pulse on the holding hands each shot)
    {
      // hung while we pilot ours (a menu or the Pip-Boy open too: not taken off and hung again); used only in game, in its interior
      bool ours = vrAircraftPiloting() && m_aircraft.kind() == VrAircraft::Kind::Vertibird;
      bool atGun = ours && usable && inside && !m_aircraft.vertibirdLying() && m_hasReference;
      VrDoorGunHands gunIn;

      if (atGun) {
        for (uint32_t h = 0; h < 2; h++) {
          const VrControllerState& controller = input.controllers[h];
          gunIn.tracked[h] = controller.isActive;

          if (controller.isActive)
            gunIn.hand[h] = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, controller.gripPose), VrGameUnitsPerMetre).position;
        }

        gunIn.grip[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::TwoHandGrip);
        gunIn.grip[uint32_t(VrHand::Right)] = input.actions.isPressed(VrAction::Grab);
        gunIn.trigger = input.actions.isPressed(VrAction::Attack);
      }

      VrDoorGunFeedback gunOut;
      vrDoorGunFrame(ours ? vrAircraftDoorGunCabin() : 0, atGun, gunIn, m_vertibirdDt, gunOut);

      // The frame's proof, once each time in the interior: the gun's pivot (our cabin node's frame) against the jump door's point (the interior's
      // own way, vertibirdItemPoint); 19.7 units apart when the cabin's frame is the seat's eyes' as assumed (-152 -58 -22 vs -169 -58 -12)
      static bool s_gunFrameSaid = false;
      VrVector3 gunPivot;

      if (!atGun) {
        s_gunFrameSaid = false;
      } else if (!s_gunFrameSaid && vrDoorGunPivotWorld(gunPivot)) {
        s_gunFrameSaid = true;

        for (uint32_t t = 0; t < m_aircraft.vertibirdItemCount(); t++) {
          VrVector3 point;
          float radius = 0.0f;

          if (m_aircraft.vertibirdItemLabel(int32_t(t)).rfind("Porta de salto", 0) == 0 && m_aircraft.vertibirdItemPoint(t, point, radius)) {
            Logger::info(str::format("VR: Door gun: the frame check: its pivot ", vrLength(gunPivot - point), " units from the jump door's point (19.7 expected; ",
              "far more = our cabin's frame is not the seat's eyes')"));
            break;
          }
        }
      }

      for (uint32_t h = 0; h < 2; h++) {
        if (gunOut.haptic[h] > 0.0f)
          m_backend.applyHaptic(VrHand(h), gunOut.haptic[h], 14'000'000);
      }
    }

    // (14/11: on foot near our BT, the same prompt says "B) Comandos do BT": vr_titan_wheel.cpp; empty elsewhere: hidden)
    if (!inside && m_chuteState == 0 && !m_chuteAsking)
      showCabinPrompt(state == VrGameStateKind::InGame ? vrTitanWheelHint() : std::string(), input, VrHand::Right);

    // 08/11 (user: no sound flying; then: still none, only once going up): its blades' loop played on the sound device from here, higher
    // and louder with its power: the game's looped sounds stay silent in VR, the mod's on an activator and asked of the game alike
    // (09/11: and not with the player out of it, under his parachute)
    // 17/11 (PvP: the rotor kept on after dying in it): down in PvP the blades' loop stops at once
    bool  blades = flying && m_aircraft.vertibirdBlades() && m_chuteState == 0 && !(vrNvcoopInPvp() && vrNvcoopOwnDowned() == 1);
    float power  = blades ? m_aircraft.vertibirdPower() : 0.0f;

    if (blades != m_rotorSoundOn) {
      m_rotorSoundOn = blades;
      Logger::info(str::format("VR: Audio: the aircraft's blades ", blades ? "heard" : "silent", " (flying ", flying ? 1 : 0, ", blades ",
        m_aircraft.vertibirdBlades() ? 1 : 0, ", parachute ", m_chuteState, ")"));
    }
    // 05/12 jet B: the personal 12/13/14 play their own engines (the game's sounds, by throttle, speed and the hover; vr_aircraft.cpp
    // vrAircraftEngineSound): then XRE's blades and boosters stay silent
    const bool ownEngine = vrAircraftEngineSound(blades, power, m_vertibirdDt);
    vrAudioLoop(0, "Data\\Sound\\fx\\XRocket\\XREVertibird\\XRocketVertibirdBlades700rpm_5st_Amb.wav", blades && !ownEngine, -7.0f + 5.5f * power, 0.94f + 0.26f * power);
    vrAudioLoop(1, "Data\\Sound\\fx\\XRocket\\XREVertibird\\XRocketVertibirdBoosters.wav", blades && !ownEngine && m_aircraft.vertibirdBoosting(), -3.0f, 1.0f);

    if (cabin) {
      keys[WalkW] = input.actions.move.y >  0.35f;
      keys[WalkS] = input.actions.move.y < -0.35f;
      keys[WalkA] = input.actions.move.x < -0.35f;
      keys[WalkD] = input.actions.move.x >  0.35f;
    }

    if (flying && !m_vertibirdFlying)
      Logger::info("VR: Aircraft: the controllers fly the Vertibird: right stick nose and turn, left stick up and down and, flown free, rolling over "
                   "(not free: sideways), right trigger fires, left trigger more power, left grip less, right grip boosters, A weapon, X menu, B lands or levels, held on the ground out, "
                   "right stick's click zoom, left stick's click up from the seat");

    m_vertibirdFlying = flying;

    for (uint32_t i = 0; i < KeyCount; i++) {
      if (keys[i] == m_vertibirdKeys[i])
        continue;

      INPUT key = { };
      key.type       = INPUT_KEYBOARD;
      key.ki.wScan   = Keys[i].scan;
      key.ki.dwFlags = KEYEVENTF_SCANCODE | (Keys[i].extended ? KEYEVENTF_EXTENDEDKEY : 0) | (keys[i] ? 0 : KEYEVENTF_KEYUP);
      SendInput(1, &key, sizeof(key));
      m_vertibirdKeys[i] = keys[i];

      if (keys[i] && m_vertibirdKeyLogs++ < 40)
        Logger::info(str::format("VR: Aircraft: key ", Keys[i].name, " pressed for the Vertibird's script"));
    }
  }


  void VrStereoRenderer::updateAircraftControls(const VrInputState& input, VrGameStateKind state, float dt) {
    // The mods' scripts read the keyboard and the mouse (xNVSE's IsKeyPressed, JIP's GetCameraMovement)
    m_vertibirdDt = dt;
    updateVertibirdControls(input, state);
    updateGuidedMissiles(input, state);

    bool flying = vrAircraftPiloting() && m_aircraft.kind() != VrAircraft::Kind::Vertibird
      && state == VrGameStateKind::InGame && input.hasActions;
    VrVector2 move  = flying ? input.actions.move : VrVector2 { };
    VrVector2 stick = flying ? input.actions.turn : VrVector2 { };
    auto held = [&] (VrAction action) { return flying && input.actions.isPressed(action); };

    // 20/11 (user: flown as in the Far Cry 5 VR video): d3d9.vrAircraftHandStick: the right grip takes an invisible stick where
    // the hand is; the hand moved forward or back from there (full at HandStickTravel) is the nose down or up, to a side the bank.
    // Forward and right are the head's heading when it was taken. The wheel brakes, the right grip without it, stay on S
    const VrControllerState& rightHand = input.controllers[uint32_t(VrHand::Right)];
    bool handStick = flying && vrAircraftHandStick() && held(VrAction::Grab) && rightHand.isActive;

    if (handStick && !m_handStickHeld) {
      VrVector3 ahead = vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      ahead.y = 0.0f;
      float length = vrLength(ahead);
      m_handStickForward = length > 0.01f ? ahead * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
      m_handStickStart   = rightHand.gripPose.position;
      m_handStickLogTime = 0.0f;
      Logger::info(str::format("VR: Aircraft: hand stick taken at ", m_handStickStart.x, " ", m_handStickStart.y, " ", m_handStickStart.z,
                               ", forward ", m_handStickForward.x, " ", m_handStickForward.z));
    } else if (!handStick && m_handStickHeld) {
      Logger::info("VR: Aircraft: hand stick let go (pitch and bank back to the thumbstick)");
    }

    m_handStickHeld = handStick;

    if (handStick) {
      constexpr float HandStickTravel = 0.07f;   // metres for a full deflection
      constexpr float HandStickDead   = 0.008f;
      VrVector3 moved = rightHand.gripPose.position - m_handStickStart;
      VrVector3 right = { -m_handStickForward.z, 0.0f, m_handStickForward.x };
      auto axis = [&] (float metres) {
        float a = std::abs(metres) < HandStickDead ? 0.0f : (metres - std::copysign(HandStickDead, metres)) / (HandStickTravel - HandStickDead);
        return std::clamp(a, -1.0f, 1.0f);
      };
      stick = { axis(vrDot(moved, right)), axis(vrDot(moved, m_handStickForward)) };
      m_handStickLogTime -= dt;

      if (m_handStickLogTime <= 0.0f) {
        m_handStickLogTime = 1.0f;
        Logger::info(str::format("VR: Aircraft: hand stick moved forward ", vrDot(moved, m_handStickForward), " m, right ", vrDot(moved, right),
                                 " m: bank ", stick.x, ", nose down ", stick.y));
      }
    }

    // 20/11: d3d9.vrAircraftStartCockpit: boarded, the script puts him in its chase view; 0.6 s later, still there, V once
    if (!flying) {
      m_startCockpitTime = 0.0f;
      m_startCockpitStep = 0;
    } else if (m_startCockpitStep < 2) {
      m_startCockpitTime += dt;

      if (m_startCockpitStep == 0 && m_startCockpitTime > 0.6f) {
        if (!vrAircraftStartCockpit() || m_aircraft.cockpit()) {
          m_startCockpitStep = 2;
          Logger::info(m_aircraft.cockpit() ? "VR: Aircraft: boarded in the cockpit view already" : "VR: Aircraft: boarded, its view left as it is");
        } else {
          m_startCockpitStep = 1;
          m_startCockpitTime = 0.0f;
          Logger::info("VR: Aircraft: boarded in the chase view: V pressed once for the cockpit view");
        }
      } else if (m_startCockpitStep == 1 && m_startCockpitTime > 0.12f) {
        m_startCockpitStep = 2;
      }
    }

    // Getting out takes B held a moment (the script lets him out only on the ground, nearly stopped)
    m_aircraftExitHold = held(VrAction::Jump) ? m_aircraftExitHold + dt : 0.0f;

    auto pulsed = [] (float push, float& share) {
      if (push < 0.15f) {
        share = 0.0f;
        return false;
      }

      if (push > 0.9f)
        return true;

      share += (push - 0.15f) / 0.75f;

      if (share < 1.0f)
        return false;

      share -= 1.0f;
      return true;
    };

    // 04/12 (user: "the WHEELS coming out of the plane to land ... the Drivables layout uses X + left trigger"; d3d9.vrPlaneGearChord):
    // X held + the left trigger pressed = the gear (G, a short press), as Drivables; X's own deeds (the flaps H in the chase view, the
    // Pip-Boy in the cockpit) then wait for X's release and are skipped when the chord was used; the left trigger under X is not turbo.
    // d3d9.vrPlaneBrakeTrigger: on the ground the left trigger brakes (the mod's Space), in the air it stays the turbo (Shift)
    static bool  planeXWas = false, planeLtWas = false, planeChordUsed = false;
    static float planeGearPulse = 0.0f, planeFlapPulse = 0.0f;
    const bool planeChord = flying && vrPlaneGearChord();
    const bool planeX  = held(VrAction::Reload);
    const bool planeLt = held(VrAction::Magazine);
    const bool planeGround = flying && vrPlaneBrakeTrigger() && vrPlaneOnGround();
    bool planeXTap = false;   // X let go without the chord: its own deed now
    planeGearPulse = std::max(0.0f, planeGearPulse - dt);
    planeFlapPulse = std::max(0.0f, planeFlapPulse - dt);

    if (planeChord) {
      if (planeX && planeLt && !planeLtWas && !planeChordUsed) {
        planeChordUsed = true;
        planeGearPulse = 0.12f;
        Logger::info("VR: Aircraft: X + left trigger: the gear (G) for its script (d3d9.vrPlaneGearChord)");
      }

      if (!planeX && planeXWas) {
        planeXTap = !planeChordUsed;

        if (planeXTap && !vrAircraftCockpitView())
          planeFlapPulse = 0.12f;
      }

      if (!planeX)
        planeChordUsed = false;
    } else {
      planeChordUsed = false;
    }

    const bool ltFree = planeLt && !(planeChord && planeX);

    bool keys[AircraftKeyCount] = {
      pulsed(move.y, m_aircraftShare[0]),    // W: power (21/11: pulsed with the push)
      pulsed(-move.y, m_aircraftShare[1]),   // S: slower, brakes, reverse on the ground
      pulsed(-move.x, m_aircraftShare[2]),   // A: turn left
      pulsed(move.x, m_aircraftShare[3]),    // D: turn right
      (held(VrAction::Grab) && !handStick) || (ltFree && planeGround),   // Space: wheel brakes (right grip without the stick; 04/12: the left trigger on the ground)
      ltFree && !planeGround,          // Left Shift: turbo (left trigger; 04/12: in the air only)
      held(VrAction::TwoHandGrip),     // C: flares (left grip)
      held(VrAction::Activate) || planeGearPulse > 0.0f,   // G: gear (A; 04/12: or X + left trigger)
      planeChord ? planeFlapPulse > 0.0f : planeX && !vrAircraftCockpitView(),   // H: flaps (X; in the cockpit X is the Pip-Boy; 04/12: on X's release with the chord)
      m_aircraftExitHold > 0.6f,       // F: out (B held)
      held(VrAction::Sneak) || m_startCockpitStep == 1,  // V: chase or cockpit view (20/11: the LEFT stick's click; once when boarded)
    };

    static constexpr WORD ScanCodes[AircraftKeyCount] = { 0x11, 0x1F, 0x1E, 0x20, 0x39, 0x2A, 0x2E, 0x22, 0x23, 0x21, 0x2F };
    static constexpr const char* KeyNames[AircraftKeyCount] = { "W", "S", "A", "D", "Space", "Shift", "C", "G", "H", "F", "V" };

    if (!m_wasFlying && flying)
      Logger::info("VR: Aircraft: the controllers fly it: left stick power/turn, right stick pitch/bank, right trigger "
        "guns, left trigger turbo, right grip the stick in the hand (brakes on S), left grip flares, A gear, X flaps, B held out, LEFT stick click view");

    if (!m_wasFlying && flying && (vrPlaneGearChord() || vrPlaneBrakeTrigger()))
      Logger::info(str::format("VR: Aircraft: 04/12: ", vrPlaneBrakeTrigger() ? "the left trigger brakes on the ground (turbo in the air); " : "",
        vrPlaneGearChord() ? "X + left trigger the gear too (X's flaps / Pip-Boy on its release)" : ""));

    for (uint32_t i = 0; i < AircraftKeyCount; i++) {
      if (keys[i] == m_aircraftKeys[i])
        continue;

      INPUT key = { };
      key.type       = INPUT_KEYBOARD;
      key.ki.wScan   = ScanCodes[i];
      key.ki.dwFlags = KEYEVENTF_SCANCODE | (keys[i] ? 0 : KEYEVENTF_KEYUP);
      SendInput(1, &key, sizeof(key));
      m_aircraftKeys[i] = keys[i];

      if (keys[i] && m_aircraftKeyLogs++ < 40)
        Logger::info(str::format("VR: Aircraft: key ", KeyNames[i], " pressed for its script"));
    }

    // 20/11 (user: "the Pip-Boy still does not work" in the aircraft): X in the cockpit opens it, as the wrist would
    {
      bool xNow = held(VrAction::Reload) && vrAircraftCockpitView();
      // 04/12 (d3d9.vrPlaneGearChord): with the chord the Pip-Boy on X's release, never after X + left trigger
      bool ask = planeChord ? (planeXTap && vrAircraftCockpitView()) : (xNow && !m_aircraftPipBoyWas);

      if (ask && state == VrGameStateKind::InGame) {
        m_pipBoyControl.open();
        Logger::info(planeChord ? "VR: Aircraft cockpit: X let go (no gear chord): the Pip-Boy asked (the wrist's own way)"
                                : "VR: Aircraft cockpit: X pressed: the Pip-Boy asked (the wrist's own way)");
      }

      m_aircraftPipBoyWas = xNow;
    }

    planeXWas  = planeX;
    planeLtWas = planeLt;

    // 04/12: the airplane's pulses (touchdown, hard landing, crash, gear locked, gear-up / stall / terrain warnings) in both hands
    {
      float planeAmp[2] = { 0.0f, 0.0f }, planeSeconds = 0.0f;

      if (flying && vrPlanePhysicsHaptics(planeAmp, planeSeconds)) {
        for (uint32_t h = 0; h < 2; h++)
          if (planeAmp[h] > 0.0f)
            m_backend.applyHaptic(h ? VrHand::Right : VrHand::Left, planeAmp[h], int64_t(double(planeSeconds) * 1e9));
      }
    }

    // The guns: the left mouse button
    bool fire = held(VrAction::Attack);
    // 20/11: the rounds' streaks and the missiles (the right stick's click, its press)
    bool missileNow = held(VrAction::Vats);
    vrAircraftSetGuns(fire, missileNow && !m_aircraftMissileWas);
    m_aircraftMissileWas = missileNow;

    if (fire != m_aircraftFire) {
      INPUT button = { };
      button.type       = INPUT_MOUSE;
      button.mi.dwFlags = fire ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
      SendInput(1, &button, sizeof(button));
      m_aircraftFire = fire;
    }

    // 20/11: the Stearman's stick shows it
    vrAircraftSetStickDeflection(stick.x, stick.y);

    // 20/11: our own hands at the controllers in the cockpit (the right on the stick while it is held)
    {
      bool ownHands = flying && vrAircraftCockpitView() && vrAircraftOwnHands();
      VrGameCameraPose hands[2];
      const VrGameCameraPose* placed[2] = { nullptr, nullptr };

      for (uint32_t i = 0; ownHands && i < 2; i++) {
        if (input.controllers[i].isActive) {
          hands[i]  = handInGame(input.controllers[i]);
          placed[i] = &hands[i];
        }
      }

      vrAircraftPlaceHands(ownHands, placed[0], placed[1], handStick);
    }

    // Pitch and bank: the mouse, the stick's square for a gentle middle (forward the nose down, as a stick)
    // 21/11: the P-51 (Stearman / Maule): the stick straight to its pitch and bank, as the Vertibird's (the thumbstick's 15 % dead middle)
    bool steered = false;

    if (flying && m_aircraft.kind() == VrAircraft::Kind::P51 && vrAircraftDirectStick()) {
      auto dead = [] (float v) {
        float a = std::abs(v);
        return a < 0.15f ? 0.0f : std::copysign((a - 0.15f) / 0.85f, v);
      };
      VrVector2 s = handStick ? stick : VrVector2 { dead(stick.x), dead(stick.y) };
      // 21/11: fine near the middle (aiming), full at the end
      auto expo = [] (float v) { return 0.4f * v + 0.6f * v * std::abs(v); };
      s = { expo(s.x), expo(s.y) };
      steered = vrAircraftSteer(-s.y, s.x, dt);   // forward: the nose down
    }

    if (flying && !steered) {
      auto curve = [] (float v) { return v * std::abs(v); };
      // 20/11 (user: "turning too fast"): d3d9.vrAircraftStickRate (default 450, was 900)
      m_aircraftMouse.x += curve(stick.x) * vrAircraftStickRate() * dt;
      m_aircraftMouse.y += curve(stick.y) * vrAircraftStickRate() * dt;
      LONG dx = LONG(m_aircraftMouse.x);
      LONG dy = LONG(m_aircraftMouse.y);
      m_aircraftMouse.x -= float(dx);
      m_aircraftMouse.y -= float(dy);

      if (dx || dy) {
        INPUT motion = { };
        motion.type       = INPUT_MOUSE;
        motion.mi.dx      = dx;
        motion.mi.dy      = dy;
        motion.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &motion, sizeof(motion));
      }
    } else {
      m_aircraftMouse = VrVector2 { };
    }

    if (m_wasFlying && !flying && m_aircraft.kind() == VrAircraft::Kind::P51 && vrAircraftDirectStick())
      vrAircraftSteer(0.0f, 0.0f, 0.0f);   // nothing left held in its script

    if (m_wasFlying && !flying)
      Logger::info("VR: Aircraft: out of it (or a menu), its keys let go");

    m_wasFlying = flying;
  }


  namespace {

    // 12/11 (friend's game: B held, Space pressed four times, never out; Shift held, no run): TitanFallout's Titan
    // scripts (TitanAssaultScript 0x000ADD, TitanTankScript 0x002A98) read get out, run, the missile and the moves with
    // xNVSE's IsControlPressed 12 (Jump), 9 (Run), 11 (Auto Move), 0-3 (Forward, Backward, Left, Right): true while the
    // key THE GAME BINDS to that control is down (or its mouse button), not a fixed key. Its Titan Options only set
    // its Follow, Guard, Repair and Self Destruct hotkeys (globals 0x004D19-0x004D1C, read with IsKeyPressed).
    // OSInputGlobals keeps one DirectInput key per control (0xFF unbound) in four tables of 0x1C: keyboard, mouse,
    // joystick, gamepad (the gamepad's at InputControllerBindings, see vr_controls.cpp)
    constexpr uintptr_t InputKeyboardBindings = VrGame::InputControllerBindings - 3 * 0x1C;   // 0x1B94
    constexpr uintptr_t InputMouseBindings    = VrGame::InputControllerBindings - 2 * 0x1C;   // 0x1BB0

    // TESDataHandler's ModList (+0x210): its count of loaded plugins (+0x218), ModInfo* by load index (+0x21C);
    // ModInfo's file name (+0x20), load index (+0x40C)
    constexpr uintptr_t DataHandlerModCount = 0x218;
    constexpr uintptr_t DataHandlerMods     = 0x21C;
    constexpr uintptr_t ModInfoName         = 0x20;
    constexpr uintptr_t ModInfoIndex        = 0x40C;

    // TitanFallout.esp's TitanFollowHotkey (GLOB, 72 = Numpad 8 by default); a TESGlobal (form type 6), its value
    constexpr uint32_t  TitanFollowHotkeyId = 0x004D19;
    constexpr uintptr_t GlobalFormType      = 0x04;
    constexpr uintptr_t GlobalFloatValue    = 0x24;

    // The game's binding of a control: its keyboard key and mouse button (0xFF none); false: not read
    bool gameControlBinding(uint32_t control, uint8_t& key, uint8_t& mouse) {
      if (control >= 0x1C || !VrGameMemory::readable(VrGame::InputGlobals, sizeof(uintptr_t)))
        return false;

      uintptr_t input = *reinterpret_cast<const uintptr_t*>(VrGame::InputGlobals);

      if (!input || !VrGameMemory::readable(input + InputKeyboardBindings, 2 * 0x1C))
        return false;

      key   = *reinterpret_cast<const uint8_t*>(input + InputKeyboardBindings + control);
      mouse = *reinterpret_cast<const uint8_t*>(input + InputMouseBindings + control);
      return true;
    }

    // A DirectInput key code: its key's name on this keyboard and the code
    std::string dikName(uint32_t dik) {
      char name[64] = { };
      LONG code = LONG((dik & 0x7F) << 16) | ((dik & 0x80) ? LONG(1 << 24) : 0);
      std::string text = GetKeyNameTextA(code, name, sizeof(name)) > 0 ? std::string(name) : std::string("key");
      return str::format(text, " 0x", std::hex, dik, std::dec);
    }

    // A DirectInput key code down or up by SendInput: the codes from 0x80 (arrows, right Ctrl, Numpad Enter...) are
    // their scan code with the extended flag
    void sendDik(uint32_t dik, bool down) {
      INPUT key = { };
      key.type       = INPUT_KEYBOARD;
      key.ki.wScan   = WORD(dik & 0x7F);
      key.ki.dwFlags = KEYEVENTF_SCANCODE | ((dik & 0x80) ? KEYEVENTF_EXTENDEDKEY : 0) | (down ? 0 : KEYEVENTF_KEYUP);
      SendInput(1, &key, sizeof(key));
    }

    // Whether the active window is the game's (SendInput's keys go to the active window); if not, which it is
    bool gameWindowActive(std::string& other) {
      HWND window = GetForegroundWindow();
      DWORD process = 0;

      if (window)
        GetWindowThreadProcessId(window, &process);

      if (window && process == GetCurrentProcessId())
        return true;

      char title[128] = { };

      if (window)
        GetWindowTextA(window, title, sizeof(title));

      other = window ? str::format("'", title, "', process ", process) : std::string("none");
      return false;
    }

    // A loaded plugin's load index: -2 not loaded, -1 the game's list not read
    int32_t loadedPluginIndex(const char* file) {
      if (!VrGameMemory::readable(VrGame::DataHandler, sizeof(uintptr_t)))
        return -1;

      uintptr_t data = *reinterpret_cast<const uintptr_t*>(VrGame::DataHandler);

      if (!data || !VrGameMemory::readable(data + DataHandlerModCount, 4 + 0xFF * 4))
        return -1;

      uint32_t count = std::min<uint32_t>(*reinterpret_cast<const uint32_t*>(data + DataHandlerModCount), 0xFF);

      for (uint32_t i = 0; i < count; i++) {
        uintptr_t mod = *reinterpret_cast<const uintptr_t*>(data + DataHandlerMods + 4 * i);

        if (!mod || !VrGameMemory::readable(mod, ModInfoIndex + 1))
          continue;

        const char* name = reinterpret_cast<const char*>(mod + ModInfoName);

        if (strnlen(name, 0x104) < 0x104 && _stricmp(name, file) == 0) {
          uint8_t index = *reinterpret_cast<const uint8_t*>(mod + ModInfoIndex);
          return index < 0xFF ? int32_t(index) : int32_t(i);
        }
      }

      return -2;
    }

    // A TESGlobal's value by its plugin's load index and its own id; false: not found
    bool pluginGlobal(int32_t index, uint32_t id, float& value) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      if (!usable || index < 0)
        return false;

      auto form = reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)((uint32_t(index) << 24) | id));

      if (!form || !VrGameMemory::readable(form, GlobalFloatValue + sizeof(float))
       || *reinterpret_cast<const uint8_t*>(form + GlobalFormType) != 6)
        return false;

      value = *reinterpret_cast<const float*>(form + GlobalFloatValue);
      return true;
    }

  }


  void VrStereoRenderer::updateTitanControls(const VrInputState& input, VrGameStateKind state, float dt) {
    // 27/10: the XO-16's reload rumbles in the gun's hand
    if (m_weaponHand) {
      if (float rumble = m_weaponHand->takeXo16Rumble())
        m_backend.applyHaptic(VrHand::Right, rumble, 45'000'000);
    }

    // TitanFallout fires the Titan's missile on the game's Auto Move control, which the gamepad has no button
    // for: piloting, the left trigger holds its keyboard key (Q by default). The reload with the hands is off
    // in the Titan, so that the left trigger does not pull the gun's magazine; X reloads as in the game.
    bool titan  = vrTitanModeActive() && state == VrGameStateKind::InGame;
    bool fire   = titan && input.hasActions && input.actions.isPressed(VrAction::Magazine);

    // 27/10: the zoom, on and off with A (an execution offered, A starts it instead); gone out of the Titan, eased
    // out in its menus
    bool zoomClick = titan && input.hasActions && input.actions.isPressed(VrAction::Activate);

    if (zoomClick && !m_titanZoomClick && !g_titanZoomOn && !(m_weaponHand && m_weaponHand->titanExecutable())) {
      // 13/11 (d3d9.vrTitanThirdPerson): A switches the first and the third person while piloting
      if (g_titanThirdKey) {
        m_titanThird = !m_titanThird;
        Logger::info(m_titanThird ? "VR: Titan: A pressed: the third-person view (behind and over BT; A again for the cockpit)"
                                  : "VR: Titan: A pressed: back in the cockpit (the first-person view)");
      } else {
        static uint32_t offLogs = 0;

        if (offLogs++ < 5)
          Logger::info("VR: Titan: A pressed, no zoom (d3d9.vrTitanZoom = False)");
      }
    }

    if (!vrTitanModeActive())
      m_titanThird = false;

    if (!g_titanZoomOn)
      m_titanZoom = false;

    if (zoomClick && !m_titanZoomClick && g_titanZoomOn && !(m_weaponHand && m_weaponHand->titanExecutable())) {
      m_titanZoom = !m_titanZoom;
      Logger::info(m_titanZoom ? "VR: Titan: the view zooms in (A), as Titanfall's aim, steadied against the head's turns"
                               : "VR: Titan: the zoom is let go");
    }

    m_titanZoomClick = zoomClick;

    if (!vrTitanModeActive())
      m_titanZoom = false;

    float zoomWant = (m_titanZoom && titan) ? 1.0f : 0.0f;
    m_titanZoomBlend += std::clamp(zoomWant - m_titanZoomBlend, -dt / TitanZoomTime, dt / TitanZoomTime);

    // Where the head has been looking lately, for the steadied view
    if (input.isHeadTracked) {
      m_zoomHead = input.headPose;

      if (!m_zoomAnchored || m_titanZoomBlend <= 0.0f)
        m_zoomAnchor = input.headPose.orientation;
      else
        m_zoomAnchor = vrSlerp(m_zoomAnchor, input.headPose.orientation, 1.0f - std::exp(-dt / TitanZoomFollow));

      m_zoomAnchored = true;
    }

    // 24/10 (log: the stick at rest is 0, B reached the VR layer, yet the Titan never got out): the Titan's script
    // reads its controls with xNVSE's IsControlPressed, which only sees the keyboard and the mouse. Piloting, the
    // controllers also hold the keys of the default bindings: the move stick W/A/S/D (Shift pushed to the end,
    // to run), B Space (Jump, gets out), the left trigger Q (Auto Move, the missile).
    const VrVector2 move = (titan && input.hasActions) ? input.actions.move : VrVector2 { };

    // 24/10 (user: run on the left stick's click): the click starts running, the stick at rest for a moment
    // ends it
    bool click  = titan && input.hasActions && input.actions.isPressed(VrAction::Sneak);
    bool moving = std::max(std::abs(move.x), std::abs(move.y)) > TitanStickThreshold;

    if (click && !m_titanRunClick && moving)
      m_titanRun = !m_titanRun;

    m_titanRunClick = click;
    m_titanRest = moving ? 0.0f : m_titanRest + dt;

    if (!titan || m_titanRest > 0.6f)
      m_titanRun = false;

    if (m_weaponHand) {
      m_weaponHand->setTitanSteering(titan && moving);
      m_weaponHand->setTitanMove(move);
      m_weaponHand->setTitanRun(m_titanRun);
    }

    // A, with a wounded enemy offered: BT's execution
    bool activate = titan && input.hasActions && input.actions.isPressed(VrAction::Activate);

    if (activate && !m_titanActivateDown && m_weaponHand && m_weaponHand->titanExecutable())
      m_weaponHand->startTitanExecution();

    m_titanActivateDown = activate;

    // The grips' taps: the dash
    const bool grips[2] = {
      titan && input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip),
      titan && input.hasActions && input.actions.isPressed(VrAction::Grab),
    };

    // The left grip takes what BT's left hand reaches (a take is no dash); holding someone, the right grip tears
    // its head off (no dash either)
    if (m_weaponHand)
      m_weaponHand->setTitanLeftGrip(grips[0]);

    for (uint32_t i = 0; i < 2; i++) {
      if (grips[i]) {
        if (m_dashGrip[i] < 0.0f && i == 1 && m_weaponHand && m_weaponHand->titanHolding()) {
          m_weaponHand->titanHeldAction(1);
          m_dashGrip[i] = 100.0f;
        }

        m_dashGrip[i] = m_dashGrip[i] < 0.0f ? 0.0f : m_dashGrip[i] + dt;
      } else {
        bool took = i == 0 && m_weaponHand && m_weaponHand->titanGrabbedThisPress();

        if (!took && m_dashGrip[i] >= 0.0f && m_dashGrip[i] < TitanDashTap && m_weaponHand) {
          VrVector2 way = moving ? move : VrVector2 { i == 0 ? -1.0f : 1.0f, 0.0f };
          m_weaponHand->requestTitanDash(way);
        }

        m_dashGrip[i] = -1.0f;
      }
    }

    // The map screen took the left trigger (updateTitanMapPointing): no missile
    bool rawFire = fire;

    // 25/10 (user: take NPCs in BT's left hand, break them in two, tear their heads off): holding someone, the left
    // trigger crushes them instead of firing the missile
    bool holding = m_weaponHand && m_weaponHand->titanHolding();

    if (holding && fire && !m_titanFireDown)
      m_weaponHand->titanHeldAction(2);

    // The missile trigger: BT's rocket pod rises, the missile leaves from it
    if (!holding && fire && !m_titanFireDown && m_weaponHand)
      m_weaponHand->startTitanPod();

    m_titanFireDown = rawFire;

    if (holding)
      fire = false;

    // 12/11 (friend's game: Space never got him out, Shift never ran): the keys pressed for TitanFallout's script are
    // the game's keyboard keys of the controls it reads (see gameControlBinding), and its Follow hotkey its global's
    // value; looked at every second in the game. A key held for it when its binding changes is let go first.
    m_titanScanWait -= dt;

    if (state == VrGameStateKind::InGame && m_titanScanWait <= 0.0f) {
      m_titanScanWait = 1.0f;
      static constexpr uint32_t Controls[TitanKeyCount] = { 0, 1, 2, 3, 9, 12, 11 };
      static constexpr uint32_t Defaults[TitanKeyCount] = { 0x11, 0x1F, 0x1E, 0x20, 0x2A, 0x39, 0x10 };
      static constexpr const char* ControlNames[TitanKeyCount] = { "Forward", "Backward", "Left", "Right", "Run", "Jump", "Auto Move" };
      std::string parts[TitanKeyCount];

      for (uint32_t i = 0; i < TitanKeyCount; i++) {
        uint8_t key = 0xFF;
        uint8_t mouse = 0xFF;
        bool read  = gameControlBinding(Controls[i], key, mouse);
        bool bound = read && key != 0xFF && key != 0;
        uint32_t scan = bound ? key : Defaults[i];
        std::string where;

        if (!read)
          where = "default: the game's bindings not read";
        else if (!bound)
          where = str::format("default: the game's ", ControlNames[i], " has no key",
            mouse != 0xFF ? str::format(" (mouse button ", uint32_t(mouse), ")") : std::string(), ", the script will not see this one");
        else
          where = str::format("the game's ", ControlNames[i], ", control ", Controls[i]);

        parts[i] = str::format(dikName(scan), " (", where, ")");

        if (scan != m_titanScan[i]) {
          if (m_titanKeys[i]) {
            sendDik(m_titanScan[i], false);
            m_titanKeys[i] = false;
          }

          m_titanScan[i] = scan;
        }
      }

      if (m_titanFalloutIndex == -1)
        m_titanFalloutIndex = loadedPluginIndex("TitanFallout.esp");

      float hotkey = 0.0f;
      bool found = pluginGlobal(m_titanFalloutIndex, TitanFollowHotkeyId, hotkey);
      uint32_t follow = found && hotkey >= 1.0f && hotkey < 256.0f ? uint32_t(hotkey) : uint32_t(TitanFollowScanCode);
      std::string followWhere = found
        ? (hotkey >= 1.0f && hotkey < 256.0f ? str::format("global TitanFollowHotkey 0x", std::hex, (uint32_t(m_titanFalloutIndex) << 24) | TitanFollowHotkeyId, std::dec)
                                             : str::format("default: its global TitanFollowHotkey is ", hotkey, ", no key"))
        : std::string(m_titanFalloutIndex == -2 ? "default: TitanFallout.esp not loaded" : "default: its global TitanFollowHotkey not found");

      // (changed only while it is not held)
      if (!m_titanFollowDown)
        m_titanFollowScan = follow;

      std::string text = str::format("get out ", parts[5], ", run ", parts[4], ", missile ", parts[6],
        ", jump: none in its script (its Jump control gets out; B tapped is FNVVR's own jump), forward ", parts[0],
        ", back ", parts[1], ", left ", parts[2], ", right ", parts[3],
        "; Follow hotkey ", dikName(follow), " (", followWhere, ")");

      if (text != m_titanScanText && (titan || !m_titanScanText.empty())) {
        m_titanScanText = text;
        Logger::info("VR: Titan: TitanFallout's keys (its script's IsControlPressed: the game's keyboard key of each control): " + text);
      }
    }

    // 24/10 (user: B in the Pip-Boy picked the weapon and got him out of the Titan): getting out takes B held
    // for TitanExitHoldTime, pressed again after it was let go in the game, not in a menu
    bool exitHeld = titan && input.hasActions && input.actions.isPressed(VrAction::Jump);

    if (!titan) {
      m_titanExitArmed = false;
      m_titanExitHold  = 0.0f;
      m_titanExitLetGo = 0.0f;
      m_titanExitPulse = 0.0f;
      m_titanExitWait  = 0.0f;
      m_titanExitTry   = 0;
    } else if (!exitHeld) {
      m_titanExitLetGo += dt;

      // Really let go (not B dropping for a frame)
      if (m_titanExitHold <= 0.0f || m_titanExitLetGo >= TitanExitDebounce) {
        // B tapped: the Titan jumps
        if (m_titanExitArmed && m_titanExitHold > 0.0f && m_titanExitHold < TitanJumpTapTime && m_weaponHand)
          m_weaponHand->requestTitanJump();

        m_titanExitArmed = true;
        m_titanExitHold  = 0.0f;

        // Out of tries and let go: B can start again
        if (m_titanExitTry >= TitanExitTries && m_titanExitPulse <= 0.0f)
          m_titanExitTry = 0;
      }
    } else {
      m_titanExitLetGo = 0.0f;

      if (m_titanExitArmed)
        m_titanExitHold += dt;
    }

    // 16/11 (PvP: a killstreak BT's end): out of BT by the same path as B held
    bool pvpExit = titan && m_titanExitTry == 0 && vrNetTakePvpTitanExit();
    if (pvpExit)
      Logger::info("VR: PvP: a recompensa BT acabou: saindo do BT como B segurado");

    // Held long enough: Space held for a while, pressed again while still in
    if (titan && (pvpExit || (m_titanExitArmed && m_titanExitHold >= TitanExitHoldTime)) && m_titanExitTry == 0) {
      m_titanExitTry   = 1;
      m_titanExitPulse = TitanExitPress;
      std::string other;
      bool active = gameWindowActive(other);
      Logger::info(str::format("VR: Titan: B held, getting out (", dikName(m_titanScan[5]), " for the Titan's script, the game's Jump key); ",
        active ? std::string("the game window is the active window")
               : "the game window is NOT the active window (the active one: " + other + "): Windows gives the key to that window, the Titan's script does not see it"));
      vrTitanExitRequested();

      // Doomed: getting out is the eject
      if (m_weaponHand && vrTitanDoomed())
        m_weaponHand->armTitanEject();
    } else if (titan && vrTitanWeaponHeld() && m_titanExitTry > 0 && m_titanExitTry < TitanExitTries && m_titanExitPulse <= 0.0f) {
      m_titanExitWait += dt;

      if (m_titanExitWait >= TitanExitGap) {
        m_titanExitWait  = 0.0f;
        m_titanExitPulse = TitanExitPress;
        m_titanExitTry++;
        std::string other;
        bool active = gameWindowActive(other);
        Logger::info(str::format("VR: Titan: still in the Titan, ", dikName(m_titanScan[5]), " pressed again (try ", m_titanExitTry, "); ",
          active ? std::string("the game window is the active window") : "the game window is NOT the active window (the active one: " + other + ")"));
      }
    }

    bool titanExit = titan && m_titanExitPulse > 0.0f;
    m_titanExitPulse = std::max(m_titanExitPulse - dt, 0.0f);
    bool keys[TitanKeyCount] = {
      move.y >  TitanStickThreshold,
      move.y < -TitanStickThreshold,
      move.x < -TitanStickThreshold,
      move.x >  TitanStickThreshold,
      titan && m_titanRun,
      titanExit,
      // 25/10: the missile once BT's pod has swung out (the trigger started it), not at the trigger
      titan && !holding && m_weaponHand ? m_weaponHand->titanMissileKey() : fire,
    };

    // 24/10 (user: no way to run): the Titan's script only picks its run when a move starts, with Run already
    // held; Run comes when the stick reaches its end, after the move. A change of Run lets go of the move keys
    // for a few frames, so that the script starts the move again with Run as it is.
    if (keys[4] != m_titanKeys[4])
      m_titanRepress = TitanRepressFrames;

    // 14/11 (d3d9.vrTitanMenuHold): after a menu held BT still, the move keys go for a few frames: TitanFallout's script (its walk
    // group left set) goes to the idle and starts the walk/run anew with the stick
    if (m_weaponHand && m_weaponHand->takeTitanMenuRepress())
      m_titanRepress = TitanRepressFrames;

    if (m_titanRepress > 0) {
      m_titanRepress--;
      keys[0] = keys[1] = keys[2] = keys[3] = false;
    }

    // 13/11 (user: jumping with the stick forward the walk's footsteps play in the air; they are the keys of TitanFallout's
    // walk/run clip, which our W/S/A/D keep playing): d3d9.vrTitanJumpQuietSteps, in the layer's jump (not a settle) the move
    // keys are let go (the layer moves BT across in the air); pressed again on landing, the run's key kept held
    {
      static bool airSaid = false;
      bool air = titan && m_weaponHand && m_weaponHand->titanAirKeysOff();

      if (air) {
        if (!airSaid && (keys[0] || keys[1] || keys[2] || keys[3]))
          Logger::info("VR: Titan jump: the move keys let go in the air (TitanFallout's walk/run clip and its footsteps stop; d3d9.vrTitanJumpQuietSteps)");

        airSaid = true;
        keys[0] = keys[1] = keys[2] = keys[3] = false;
      } else if (airSaid) {
        airSaid = false;
        Logger::info("VR: Titan jump: landed, the move keys pressed again as the stick holds them");
      }
    }

    static constexpr WORD ScanCodes[TitanKeyCount] = { 0x11, 0x1F, 0x1E, 0x20, 0x2A, 0x39, 0x10 };
    static constexpr const char* KeyNames[TitanKeyCount] = { "W", "S", "A", "D", "Shift", "Space", "Q" };

    // 25/10 (user: the pilot slow forward and fast backward, also after restarting the game): a key the layer pressed
    // for the Titan's script whose release was lost stays down in Windows until it is released (S down: forward slow,
    // backward fast); on the first frame each of them is let go, the ones found down named
    if (!m_titanKeysCleared) {
      m_titanKeysCleared = true;
      static constexpr int VirtualKeys[TitanKeyCount] = { 'W', 'S', 'A', 'D', VK_SHIFT, VK_SPACE, 'Q' };
      std::string down;

      for (uint32_t i = 0; i < TitanKeyCount; i++) {
        if (GetAsyncKeyState(VirtualKeys[i]) & 0x8000)
          down += std::string(down.empty() ? "" : ", ") + KeyNames[i];

        INPUT key = { };
        key.type       = INPUT_KEYBOARD;
        key.ki.wScan   = ScanCodes[i];
        key.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        SendInput(1, &key, sizeof(key));
        m_titanKeys[i] = false;
      }

      Logger::info(down.empty() ? std::string("VR: Titan: none of its script's keys was down at the start")
                                : "VR: Titan: its script's keys found down at the start, let go: " + down);
    }

    // 25/10 (user: out of BT the pilot walks slowly): getting out, every key held for the Titan's script is let go
    // again, whatever was noted (a Shift left down makes the game walk)
    if (m_wasPiloting && !titan) {
      for (uint32_t i = 0; i < TitanKeyCount; i++) {
        sendDik(m_titanScan[i], false);
        m_titanKeys[i] = false;
      }

      Logger::info("VR: Titan: out of the Titan, its script's keys are let go");
    }

    m_wasPiloting = titan;

    for (uint32_t i = 0; i < TitanKeyCount; i++) {
      if (keys[i] == m_titanKeys[i])
        continue;

      sendDik(m_titanScan[i], keys[i]);
      m_titanKeys[i] = keys[i];

      if (keys[i] && m_titanMissileLogs++ < 60)
        Logger::info(str::format("VR: Titan: key ", dikName(m_titanScan[i]), " (", KeyNames[i], " by default) pressed for the Titan's script"));

      // 12/11: the run's key (the exit's is logged with B held) goes to the active window
      std::string other;

      if (keys[i] && i == 4 && m_titanFocusLogs < 20 && !gameWindowActive(other)) {
        m_titanFocusLogs++;
        Logger::info(str::format("VR: Titan: run pressed (", dikName(m_titanScan[i]), ") while the game window is NOT the active window "
          "(the active one: ", other, "): Windows gives the key to that window, the Titan's script does not see it"));
      }
    }

    // 24/10 (user: the Titan walks round like mad on its own): TitanFallout's Titan guards a spot until its
    // Follow hotkey is pressed (Numpad 8 by default, a keyboard key only). With nobody in it, the hotkey is held
    // now and then; the script ignores it once it follows, and a follower of the player fights at his side.
    // 25/10 (user: BT does not follow, it wanders round over there): Guard (Numpad 2) had been pressed instead,
    // while the layer walked it; the game's AI walks it now, so it is Follow again.
    m_titanFollowTime -= dt;

    // Held for a while: the script reads the key on its own frames, a key held for one frame may go by unseen
    if (m_titanFollowDown && m_titanFollowTime <= TitanFollowEvery - TitanFollowHold) {
      sendDik(m_titanFollowScan, false);
      m_titanFollowDown = false;
    } else if (!m_titanFollowDown && !titan && state == VrGameStateKind::InGame && m_titanFollowTime <= 0.0f
            && m_weaponHand && m_weaponHand->titanNear() && !vrNetIsGuest()) {
      // (11/11: not in a guest's game: TitanFallout's Follow called the host's BT after the guest)
      // (11/11: a BT of ours told to stay from the VR menu stays all the same: its own script package, given again by
      // updateTitanOrders if this hotkey's ResetAI took it off, and the layer's hold)
      sendDik(m_titanFollowScan, true);
      m_titanFollowDown = true;
      m_titanFollowTime = TitanFollowEvery;

      if (!m_loggedTitanFollow) {
        m_loggedTitanFollow = true;
        Logger::info(str::format("VR: Titan: its Follow hotkey (", dikName(m_titanFollowScan), ") is pressed, the game's AI walks it after the player"));
      }
    }

    // The reload control piloting: BT's left hand follows the reload
    bool reloadPressed = titan && input.hasActions && input.actions.isPressed(VrAction::Reload);

    if (reloadPressed && !m_titanReloadDown && m_weaponHand)
      m_weaponHand->startTitanReload();

    m_titanReloadDown = reloadPressed;

    // 13/11 (co-op PvP): an arm torn off by another player: no hands' reload (it needs both), the game's reload (X) instead
    bool armLost = vrPvpAnyArmLost();
    // 17/11 (user: with only one gun, in the LEFT hand, an empty gun clicks: no way to eject the magazine and take a new one): the hands' reload is made for the gun in the right hand and the
    // magazine in the left (the frames of the well, rack and held magazine, the left trigger, the left finger rig, the pouch); with the main gun in the left hand it is off and the game's
    // own reload (X, and the automatic one when the clip empties) works as it does with the hands' reload off
    // 17/11 (user: still cannot eject and take a new magazine with the RIGHT hand): with d3d9.vrLeftGunReload (True) the hands' reload stays on with its roles
    // swapped (updateManualReload: the right hand takes the magazine; MODWVR's HoldsReloadPart(S) by the support hand's index); off only with it False
    bool leftGun = vrModwvrHolsterEnabled() && m_modwvrHolster.visible() && m_modwvrHolster.holder() == 0 && !vrLeftGunReloadSwap();
    bool reload = m_manualReloadWanted && !titan && !armLost && !leftGun;

    if (m_manualReload && reload != m_manualReloadApplied) {
      m_manualReload->setEnabled(reload);
      m_manualReloadApplied = reload;

      if (m_manualReloadWanted && !titan)
        Logger::info(armLost ? "VR: PvP: an arm lost: the hands' reload off, the game's own reload (X) until it is back"
                             : leftGun ? "VR: left-gun reload: the main gun is in the LEFT hand: the hands' reload (made for the gun in the right, the magazine in the left) is off, the game's own reload (X, and the automatic one) works"
                                       : "VR: PvP: the arms back / the gun back in the right hand: the hands' reload on again");
    }

    // What the Titan's script reads: the stick, Jump (gets out) and Run, every 2 s while piloting
    if (titan && input.hasActions) {
      m_titanLogTime += dt;

      if (m_titanLogTime >= 2.0f && m_titanLogs < 120) {
        // The player is put on the Titan every frame: the camera's ground speed is the Titan's
        VrVector3 at = m_gameCameraPose.position;
        VrVector3 d  = at - m_titanLogPosition;
        float speed  = m_titanLogged ? std::sqrt(d.x * d.x + d.y * d.y) / m_titanLogTime / VrGameUnitsPerMetre : 0.0f;
        m_titanLogPosition = at;
        m_titanLogged      = true;
        m_titanLogs++;
        Logger::info(str::format("VR: Titan: move stick ", input.actions.move.x, ", ", input.actions.move.y,
          " | jump (B) ", input.actions.isPressed(VrAction::Jump) ? "pressed" : "released",
          " | missile (left trigger) ", fire ? "pressed" : "released",
          " | Titan moving at ", speed, " m/s over the last ", m_titanLogTime, " s"));
        m_titanLogTime = 0.0f;
      }
    }
  }


  void VrStereoRenderer::updatePhysicsGrab(
    const VrInputState&         input,
          VrGameStateKind       state) {
    if (!m_physicsGrab)
      return;

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];

    // 27/10: not while piloting the Titan or flying (the grips are its dash and its fists)
    bool inGame = state == VrGameStateKind::InGame && m_hasReference && input.hasActions
      && !vrTitanModeActive() && !vrAircraftPiloting();

    // The right hand holds objects only while the weapon is holstered. A
    // press at the holster, at the Pip-Boy or with the quick wheel open
    // does something else, but an object held there stays held.
    bool rightBusy = handAtHolster(VrHand::Right) || m_rightHandAtPipBoy || (m_quickWheel && m_quickWheel->isOpen());
    // 26/11 (upstream v0.18 "Unarmed right hand grabs", d3d9.vrUnarmedRightGrab): also unarmed (no weapon, or one worn on the fist
    // drawn); the NPC touch keeps its grip first (vrNpcTouchGripForGrab below), the holster, Pip-Boy and wheel keep theirs (rightBusy)
    int32_t rightType = -1;
    VrWeaponDrawn::equippedWeapon(rightType);
    bool rightUnarmed = vrUnarmedRightGrab() && (rightType < 0 || rightType == 0) && !vrTitanModeActive();
    bool rightFree = m_weaponDrawn && (m_weaponDrawn->playerHolstered() || rightUnarmed)
      && (m_physicsGrab->holds(VrHand::Right) || !rightBusy) && !vrNpcTouchHolds(1);

    // The left hand is free unless it holds the weapon, arms a grenade or
    // reloads
    bool leftFree = !(m_weaponHand && m_weaponHand->leftHandOnWeapon())
      && !(m_handThrow && m_handThrow->throwsWithHand())
      && !(m_manualReload && m_manualReload->leftHandBusy())
      && !vrNpcTouchHolds(0)
      && !vrLooseGunClaims(0);   // 07/12 (armasolta0712): the left grip closed to catch the loose gun

    VrGameCameraPose rightHand;
    VrGameCameraPose leftHand;

    if (inGame && right.isActive)
      rightHand = handInGame(right);

    if (inGame && left.isActive)
      leftHand = handInGame(left);

    // The hand whose ray named the game's activation target may pull it;
    // the target stays the game's until its next pick, after this frame
    bool aimedRight = m_handPick && m_handPick->pickedWithHands() && m_handPick->hand() == VrHand::Right;
    bool aimedLeft  = m_handPick && m_handPick->pickedWithHands() && m_handPick->hand() == VrHand::Left;

    // 28/10: the part just cut off offered to the hand that held it
    m_physicsGrab->offer(VrHand::Left, vrNpcTouchCutBody(0));
    m_physicsGrab->offer(VrHand::Right, vrNpcTouchCutBody(1));

    for (uint32_t i = 0; i < VrHandCount; i++)
      m_physicsGrab->setFingerRig(VrHand(i), m_weaponHand ? m_weaponHand->fingerRig(VrHand(i)) : nullptr);

    // A held item let go of at the chest goes into the inventory
    bool chestRight = false;
    bool chestLeft  = false;

    if (inGame && m_hasHeadPose) {
      VrGameCameraPose head = vrComputeEyeCameraPose(m_gameCameraPose,
        vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
      chestRight = right.isActive && vrGrabAtChest(head, rightHand.position, VrGrabChestZone());
      chestLeft  = left.isActive  && vrGrabAtChest(head, leftHand.position, VrGrabChestZone());
    }

    // 14/11 (Filthy Casual TTR, vr_filthy_snacks): the empty bottle left in a hand is taken by it, held without the grip until squeezed
    for (uint32_t i = 0; i < VrHandCount; i++)
      m_physicsGrab->takeRef(VrHand(i), inGame ? vrFilthySnacksTakeRef(i) : 0);

    if (inGame) {
      rightFree = rightFree || m_snackFree[1];
      leftFree  = leftFree || m_snackFree[0];
    }

    // 13/11 (co-op PvP): a hand torn off is no hand for the physics (what it held falls)
    m_physicsGrab->setHand(VrHand::Right, inGame && right.isActive && !vrPvpHandLost(1) ? &rightHand : nullptr,
      vrNpcTouchGripForGrab(1, (input.actions.isPressed(VrAction::Grab) || (inGame && m_snackGrip[1])) && !vrNpcTouchRipReleases(1), m_physicsGrab->holds(VrHand::Right)), rightFree, aimedRight,
      chestRight);
    m_physicsGrab->setHand(VrHand::Left, inGame && left.isActive && !vrPvpHandLost(0) ? &leftHand : nullptr,
      vrNpcTouchGripForGrab(0, (input.actions.isPressed(VrAction::TwoHandGrip) || (inGame && m_snackGrip[0])) && !vrNpcTouchRipReleases(0), m_physicsGrab->holds(VrHand::Left)), leftFree, aimedLeft,
      chestLeft);

    // 28/10 (user: the part cut off stuck on the knife held): a thrust of the blade's tip into a part cut off keeps
    // it on the blade; flicked hard (its tip at 7 m/s) or the knife put away, let go
    {
      const VrBlade* blade = inGame && right.isActive && m_weaponHand ? m_weaponHand->blade() : nullptr;

      if (blade) {
        VrSegment world = vrBladeInWorld(rightHand, *blade);
        VrGameCameraPose tip = rightHand;
        tip.position = world.b;
        m_physicsGrab->setBlade(&tip, world.b - world.a);

        auto now = std::chrono::steady_clock::now();
        float dt = m_hasBladeTipWas ? std::chrono::duration<float>(now - m_bladeTipAt).count() : 0.0f;
        // 28/10 (the log: walking, the head fell off the blade as flicked): against the player's camera
        VrVector3 camera = m_gameCameraPose.position;
        VrVector3 velocity = dt > 1e-4f
          ? ((world.b - m_bladeTipWas) - (camera - m_bladeCameraWas)) * (1.0f / (dt * VrGameUnitsPerMetre)) : VrVector3 { };
        m_bladeTipWas = world.b;
        m_bladeCameraWas = camera;
        m_bladeTipAt = now;
        m_hasBladeTipWas = true;

        VrVector3 along = world.b - world.a;
        float length = vrLength(along);
        float thrust = length > 1e-3f ? vrDot(velocity, along * (1.0f / length)) : 0.0f;

        // 28/10 (the log: "let go (flicked)" walking at 1.5 m/s: one frame's tip out of line): smoothed, and held
        // past 9 m/s three frames
        m_bladeFlick = m_bladeFlick + (velocity - m_bladeFlick) * (dt > 0.0f ? 1.0f - std::exp(-dt / 0.05f) : 1.0f);
        m_bladeFlickFrames = vrLength(m_bladeFlick) > 9.0f ? m_bladeFlickFrames + 1 : 0;

        if (m_physicsGrab->impaled()) {
          // 31/10 (user: stuck in the NPC, pulling the knife back it comes off): drawn back along the blade faster than
          // 0.8 m/s two frames running, what is on it is let go
          m_bladeBackFrames = thrust < -0.8f ? m_bladeBackFrames + 1 : 0;

          if (m_bladeFlickFrames >= 3 || m_bladeBackFrames >= 2) {
            if (m_bladeBackFrames >= 2)
              Logger::info(str::format("VR: The knife pulled back at ", -thrust, " m/s: what is on it let go"));

            m_physicsGrab->unimpale();
            m_bladeBackFrames = 0;
          }

          // 28/10 (user: feel the knife going in): a buzz as the blade goes further in
          float depth = m_physicsGrab->impaledDepth();

          if (depth > m_impaledDepthWas + 0.002f)
            m_backend.applyHaptic(VrHand::Right, std::min(0.25f + (depth - m_impaledDepthWas) * 40.0f, 0.9f), 15'000'000);

          m_impaledDepthWas = depth;
        } else if (thrust > 0.2f) {
          m_impaledDepthWas = 0.0f;

          // 31/10 (user: the body taken on the knife, lifted or moved, only once more than half of the blade is in him,
          // run through): a whole dead body only with the blade's middle in him too (a part cut off as before)
          if (void* part = vrNpcTouchCutPartAt(world.b)) {
            bool whole = vrNpcTouchLastPartWhole();

            // 02/11 (user: the bodies keep going up): a whole dead body is carried on the blade only while the left
            // hand holds it too (the blade goes in and out of one lying, it does not lift him)
            bool supported = m_physicsGrab->holds(VrHand::Left);

            // 03/11 (user: holding him with one hand and stabbing him with the claw or the knife, he leaves my hand,
            // heavy; the log: killed, the left hand took his body while the blade impaled it too, the two pulled it
            // apart and it slid off the blade): a whole body is never impaled, the hand holds it and the blade only
            // goes in and out; a part cut off still sticks on a knife (not on a claw's nails)
            // 03/11 (user: stick the claws in and lift them with the right hand): a claw takes a whole body on its
            // nails as soon as they are in him, while the left hand holds nothing (then the hand holds him)
            bool claw = vrMeleeWeaponIsClaw();

            if (!whole && !claw)
              m_physicsGrab->impale(part, false);
            else if (whole && claw && !supported)
              m_physicsGrab->impale(part, true);
          }
        }
      } else {
        m_physicsGrab->setBlade(nullptr);
        m_hasBladeTipWas = false;
      }
    }

    // What the player's last update did
    VrPhysicsGrabEvents events = m_physicsGrab->takeEvents();

    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (events.grabbed[i])
        m_backend.applyHaptic(VrHand(i), GrabHaptic, GrabHapticDuration);
      else if (events.stored[i])
        m_backend.applyHaptic(VrHand(i), GrabHaptic * 2.0f, GrabHapticDuration * 2.0f);
      else if (events.released[i])
        m_backend.applyHaptic(VrHand(i), ReleaseHaptic, GrabHapticDuration);
    }

    // 13/11: an item given to / got from the other player (vr_net_give.cpp): a pulse (2 = both hands)
    {
      int pulseHand = 0;
      float pulseAmplitude = 0.0f, pulseSeconds = 0.0f;

      while (vrNetGiveTakePulse(pulseHand, pulseAmplitude, pulseSeconds)) {
        for (uint32_t i = 0; i < VrHandCount; i++) {
          if (pulseHand == 2 || uint32_t(pulseHand) == i)
            m_backend.applyHaptic(VrHand(i), pulseAmplitude, int64_t(pulseSeconds * 1.0e9f));
        }
      }
    }
  }


  bool VrStereoRenderer::leftGripOnWeapon(const VrInputState& input) const {
    // A left hand holding an object keeps it off the weapon (30/10: a magazine picked up from the ground too)
    return input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip)
      && !(m_physicsGrab && m_physicsGrab->holds(VrHand::Left))
      && !(m_manualReload && m_manualReload->holdsFloorMagazine());
  }


  // 20/11 (d3d9.vrReloadLeftHandGun): the right controller within the magazine's reach (12 cm, our eject reach: VrMagazineReach::eject) of the well of the gun
  // in the left hand (VrWeaponHand::magazineWell, in the gun's frame at the left controller, VrWeaponHand::leftGunFrame); logged once per reload with the hands' roles
  bool VrStereoRenderer::rightNearLeftGunWell(const VrControllerState* controllers) {
    const VrVector3* well = m_weaponHand ? m_weaponHand->magazineWell() : nullptr;

    if (!well || !controllers[0].isActive || !controllers[1].isActive)
      return false;

    VrGameCameraPose leftController = handInGame(controllers[0]), frame;

    if (!m_weaponHand->leftGunFrame(leftController, frame))
      return false;

    VrVector3 at = frame.position + frame.forward * well->x + frame.up * well->y + frame.right * well->z;
    VrVector3 right = handInGame(controllers[1]).position;
    float cm = vrLength(right - at) / VrGameUnitsPerMetre * 100.0f;
    bool atWell = cm <= 12.0f;
    static bool wasNear = false;
    static uint32_t logs = 0;

    if (atWell && !wasNear && logs < 40) {
      logs++;
      Logger::info(str::format("VR: Left-gun reload: roles: the gun in the LEFT hand, the RIGHT hand ", cm, " cm from its magazine well: reserved for the magazine "
        "(its trigger takes it out / out of the pouch and puts it in; its grip there takes no support on the gun, MODWVR 0x103BC300) (d3d9.vrReloadLeftHandGun)"));
    }

    wasNear = atWell;
    return atWell;
  }


  void VrStereoRenderer::updateManualReload(
    const VrInputState&         input,
          VrGameStateKind       state,
          float                 dt) {
    // 07/11: the spare on the chest hidden unless this frame shows it (below)
    if (m_weaponHand)
      m_weaponHand->setSparePouch(false, m_pouchAt, m_pouchForward);

    m_hasPouchAt = false;

    // 21/11 (user: "the bullet shows in the slide"): what the reload state says is chambered, for the round drawn in the gun
    {
      int32_t clip = vrPlayerClipRounds();
      VrReloadSituation chamber;
      bool known = m_manualReload != nullptr;

      if (known)
        chamber = m_manualReload->situation();

      vrChamberRoundSetState(vrChamberContentFor(known ? &chamber : nullptr, clip), clip);
    }

    if (!m_manualReload)
      return;

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];

    VrManualReloadInput hands;
    VrGameCameraPose head, rightHand, leftHand;
    hands.frameTime = dt;

    // 17/11 (user: the gun in the LEFT hand, he cannot eject the magazine and take a new one from the pouch with the RIGHT hand; MODWVR generalises its reload
    // by the support hand's index, HoldsReloadPart(S), modwvr-exato-coldre-troca.md §7.3): the main gun in the left hand, the reload's roles swapped: its
    // "weapon hand" is the gun's frame at the left controller, its "magazine hand" the right controller, its trigger the right trigger (the left one fires),
    // its grip the right grip, the right hand on the gun's front (the support) holds no magazine. The right-hand gun is unchanged
    bool swap = vrLeftGunReloadSwap() && vrModwvrHolsterEnabled() && m_modwvrHolster.visible() && m_modwvrHolster.holder() == 0;

    if (swap != m_reloadSwapped)
      Logger::info(swap ? "VR: left-gun reload: the main gun is in the LEFT hand: the hands' reload with the roles swapped (the RIGHT hand ejects, takes from the pouch with its trigger, inserts; d3d9.vrLeftGunReload)"
                        : "VR: left-gun reload: the gun back in the right hand (or put away): the hands' reload as usual (the left hand takes the magazine)");

    m_reloadSwapped = swap;

    // 22/11 (user: "with a gun in the left hand I can't take out or put in the magazine with the right hand"; log 22/11: no 'Left-gun reload' line after L108
    // while the 9mm SMG and the Bozar were in the left hand as SECOND guns, L1346/L2732): the hands' reload works on the MAIN weapon only; its left-hand roles
    // (swap above) need the main weapon in the left hand (the holster's holder 0); the second gun (vr_offhand) has no reload of its own (MODWVR 1.1.6: put it
    // back and draw it again). Diagnostic only: the right trigger or grip newly pressed within 30 cm of a second gun in the left hand logs every condition
    {
      static bool pressWas = false;
      static uint32_t logs = 0;
      bool press = m_dwRawTrigger[1] || m_dwRawGrip[1];
      uint32_t offHand = 0, offForm = 0;
      int32_t offRounds = 0;
      VrGameRotation offRot;
      VrVector3 offAt = { };

      if (press && !pressWas && logs < 20 && state == VrGameStateKind::InGame && right.isActive && vrOffhandHolds(0) && !vrOffhandMeleeActive() && !vrSecondGunReloadEnabled()
       && vrOffhandShare(offHand, offForm, offRounds, offRot, offAt)) {
        float cm = vrLength(handInGame(right).position - offAt) / VrGameUnitsPerMetre * 100.0f;

        if (cm <= 30.0f) {
          logs++;
          Logger::info(str::format("VR: Left-gun reload diag (second gun): the RIGHT ", m_dwRawTrigger[1] ? "trigger" : "grip", " pressed ", cm, " cm from the SECOND gun in the LEFT hand (form ",
            std::hex, offForm, std::dec, ", ", offRounds, " rounds): the hands' reload acts on the MAIN weapon only: swapped ", swap ? 1 : 0, " (d3d9.vrLeftGunReload ", vrLeftGunReloadSwap() ? 1 : 0,
            ", MODWVR holster ", vrModwvrHolsterEnabled() ? 1 : 0, ", main weapon shown ", m_modwvrHolster.visible() ? 1 : 0, ", its holder ", m_modwvrHolster.holder(),
            " - needs 0, the left hand), d3d9.vrReloadLeftHandGun ", vrReloadLeftHandGun() ? 1 : 0, " (needs the swap), manual reload ", m_manualReload->enabled() ? 1 : 0,
            "; the second gun has no reload of its own (put it back and draw it again)"));
        }
      }

      pressWas = press;
    }

    // 20/11 (diagnostic only): the right trigger pressed while the holster says the weapon is in the left hand but the reload is not swapped
    {
      static bool triggerWas = false;
      static uint32_t logs = 0;
      bool trigger = m_dwRawTrigger[1];
      bool inLeft  = vrModwvrHolsterEnabled() && m_modwvrHolster.weaponLeft();

      if (trigger && !triggerWas && inLeft && !swap && logs < 30) {
        logs++;
        Logger::info(str::format("VR: Left-gun reload diag: the RIGHT trigger pressed with the weapon on the LEFT but the reload NOT swapped: swap key ", vrLeftGunReloadSwap() ? 1 : 0,
          ", the weapon shown ", m_modwvrHolster.visible() ? 1 : 0, ", its holder ", m_modwvrHolster.holder(), " (0 = the left hand)"));
      }

      triggerWas = trigger;
    }

    if (m_weaponHand)
      m_weaponHand->setReloadSwap(swap);

    const VrHand magHand = swap ? VrHand::Right : VrHand::Left;
    const VrHand gunHand = swap ? VrHand::Left : VrHand::Right;

    bool tracked = state == VrGameStateKind::InGame && m_hasReference && m_hasHeadPose
      && right.isActive && left.isActive && input.hasActions;

    if (tracked) {
      head      = vrComputeEyeCameraPose(m_gameCameraPose,
        vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
      rightHand = handInGame(right);
      leftHand  = handInGame(left);

      // 17/11: swapped, the gun's frame (what its parts were measured in, at the left controller this frame) and the right controller as the magazine's hand
      if (swap) {
        VrGameCameraPose leftController = leftHand, gunFrame;
        bool known = m_weaponHand && m_weaponHand->leftGunFrame(leftController, gunFrame);
        leftHand  = handInGame(right);
        rightHand = known ? gunFrame : leftController;
        // 20/11: diagnostic of the swapped reload (vr_manual_reload.cpp 'Left-gun reload diag')
        hands.swapDiag       = true;
        hands.swapFrameKnown = known;
        static bool frameSaid = false;

        if (!known && !frameSaid) {
          frameSaid = true;
          Logger::info("VR: left-gun reload: the gun's frame in the left hand not known yet (not drawn there this frame): the left controller's own used");
        }
      }

      hands.head         = &head;
      hands.rightHand    = &rightHand;
      hands.leftHand     = &leftHand;
      hands.leftOnWeapon = swap ? m_ttSupport && !m_rightAtLeftGunWell : leftGripOnWeapon(input);
      // 07/11: MODWVR's grip was tried and REJECTED (user: "it no longer pulls the magazine out nor takes it, keep the
      // buttons as they were"): the left trigger, as before
      // 17/11: swapped, the right trigger (as pulled: with the gun in the left it fires nothing) and the right grip
      hands.grip         = swap ? m_dwRawTrigger[1] : input.actions.isPressed(VrAction::Magazine);
      hands.holdGrip     = swap ? m_dwRawGrip[1] : input.actions.isPressed(VrAction::TwoHandGrip);

      // §2/§4: the spare on the chest, 12 cm ahead and 5 cm right of the body's middle along its heading, 28 cm under
      // the eyes; turned with the head's level heading (MODWVR's lock on the head, after its first run)
      {
        constexpr float ChestForward = 0.12f, ChestSide = 0.05f, ChestBelowEye = 0.28f;
        const float u = VrGameUnitsPerMetre;
        VrVector3 f = { head.forward.x, head.forward.y, 0.0f };

        // looking down, the head's up gives the heading; looking up, its down
        if (vrLength(f) < 0.3f)
          f = f + VrVector3 { head.up.x, head.up.y, 0.0f } * (head.forward.z < 0.0f ? 1.0f : -1.0f);

        float fl = vrLength(f);
        uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

        if (fl > 1e-3f && pc) {
          f = f * (1.0f / fl);
          VrVector3 r = { f.y, -f.x, 0.0f };
          // the body's middle under the eyes (the neck's line), not the eyes leaning forward
          VrVector3 middle = head.position - f * (0.08f * u);
          hands.pouch    = middle + f * (ChestForward * u) + r * (ChestSide * u);
          hands.pouch.z  = head.position.z - ChestBelowEye * u;
          hands.hasPouch = true;

          // 13/11 (user: MODWVR 1.1.4's adjustable pouch, SavedPouch): FNVVR's place moved by
          // the player's offset (forward, right, up on the heading; zero unless moved). The move: the left trigger (what
          // takes the spare) pressed at it and held there 3 s (pulse 1.0, 0.25 s), carried and let go (pulse 0.6, 0.08 s)
          {
            VrVector3 pouchDefault = hands.pouch;
            // 18/11 (user: the ammunition pouch in the holsters' standard): on its bone once it has a [FnvvrBodySlots] record (vr_holsters8.h), in tracking space at
            // the head now, brought into the game's world; FNVVR's place (+ body_slots.ini's offset) until then and whenever the body is not drawn. The reload is unchanged
            const VrVector3 headTracking = m_headPose.position;
            auto placed = [&] () {
              VrVector3 onBone;

              if (vrHolsters8ExtraPlace(1, headTracking, onBone))
                return trackingPointInGame(onBone);

              VrVector3 o = vrBodySlotOffset(VrBodySlot::Pouch);
              return pouchDefault + f * (o.x * u) + r * (o.y * u) + VrVector3 { 0.0f, 0.0f, o.z * u };
            };
            hands.pouch = placed();

            {
              // its place in tracking space for the migration and holsters8-body.json: the game's point back through the same camera and reference
              VrVector3 pouchTracking = vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, hands.pouch, u));
              vrHolsters8ExtraReport(1, pouchTracking, headTracking, vrBodySlotRadius(VrBodySlot::Pouch, VrSpareReach), vrBodySlotOn(VrBodySlot::Pouch));
            }

            bool trigger = hands.grip;
            bool rise = trigger && !m_pouchGripWas;
            m_pouchGripWas = trigger;
            VrVector3 hand = leftHand.position;
            float d = vrLength(hand - hands.pouch) / u;

            if (!vrGripEdit() && !vrCreatureRiding() && !vrCreatureRideOwnsGrips()) {
              int32_t before = m_pouchHold.slot;
              // 14/11: resizable (the right grip while it is carried); the radius is the real reach of the take too (vr_magazine.cpp)
              const float pouchReach = vrBodySlotReach(VrBodySlot::Pouch, VrSpareReach);
              VrSlotHoldEvent event = vrSlotHoldStep(m_pouchHold, rise, trigger, d <= pouchReach ? int32_t(VrBodySlot::Pouch) : -1,
                d, pouchReach, dt);

              {
                bool rHeld = input.hasActions && input.actions.isPressed(VrAction::Grab) && right.isActive;
                VrSlotResizeEvent re = vrSlotResizeStep(m_pouchResize, VrBodySlot::Pouch, VrSpareReach, m_pouchHold.armed && trigger, rHeld, rHeld && !m_pouchRightWas,
                  right.isActive ? vrLength(rightHand.position - hand) / u : 0.0f);
                m_pouchRightWas = rHeld;

                if (re == VrSlotResizeEvent::Started)
                  m_backend.applyHaptic(VrHand::Right, 0.5f, 50'000'000);
                else if (re == VrSlotResizeEvent::Tick)
                  m_backend.applyHaptic(VrHand::Right, 0.25f, 15'000'000);
              }

              if (event == VrSlotHoldEvent::Armed) {
                m_backend.applyHaptic(magHand, 1.0f, 250'000'000);
              } else if (event == VrSlotHoldEvent::Placed) {
                VrVector3 dv = hand - pouchDefault;
                vrSetBodySlotOffset(VrBodySlot::Pouch, { vrDot(dv, f) / u, vrDot(dv, r) / u, dv.z / u }, "left");
                // 18/11: and bound to the nearest torso / leg bone there, as a holster let go (saved in holsters8.ini); the magazine hand's controller in tracking space
                vrHolsters8ExtraDrop(1, input.controllers[uint32_t(magHand)].gripPose.position, headTracking, swap ? "right" : "left");
                m_pouchHold = VrSlotHold();
                m_backend.applyHaptic(magHand, 0.6f, 80'000'000);
                // Let go at its new place: what the hand holds goes back in it this frame
                hands.pouch = placed();
              }

              if (m_pouchHold.slot >= 0 || before >= 0)
                vrLogSlotHold(event, VrBodySlot::Pouch, "left");
            } else {
              m_pouchHold = VrSlotHold();
            }

            bool moving = m_pouchHold.armed;
            vrSetSlotBall(VrBodySlot::Pouch, moving ? hand : hands.pouch, vrBodySlotReach(VrBodySlot::Pouch, VrSpareReach) * u, moving);
          }

          m_pouchAt      = hands.pouch;
          m_pouchForward = f;
          m_hasPouchAt   = true;

          // 11/11 (user: "when the adjust is on, the magazines must appear at the holster to take and adjust"; with
          // the body holsters he had to pull the gun from the back to get one): the magazine editor on, a magazine is
          // also taken and put back at the left hip, the holsters' hip (MODWVR's: 20 cm aside, 15 cm behind, 75 cm
          // under the eyes), its spare drawn there; with no gun out the trigger there draws it (see below)
          if (vrGripEdit()) {
            constexpr float HipSide = 0.20f, HipBack = 0.15f, HipBelowEye = 0.75f;
            hands.holster    = middle - r * (HipSide * u) - f * (HipBack * u);
            hands.holster.z  = head.position.z - HipBelowEye * u;
            hands.hasHolster = true;
          }
        }
      }
      hands.floorMagazine = m_physicsGrab ? m_physicsGrab->posedRef(magHand) : 0;
    }

    // The magazine and the rack part were measured when the model was
    // last drawn
    if (m_weaponHand) {
      hands.well       = m_weaponHand->magazineWell();
      hands.wellRadius = m_weaponHand->magazineRadius();
      hands.axis       = m_weaponHand->magazineAxis();
      // 17/11: swapped, the magazine is drawn centred on the right controller (VrWeaponHand::placeMagazine)
      hands.held       = swap ? VrVector3() : m_weaponHand->magazineHeld();
      hands.fired      = m_weaponHand->magazineFired();
      hands.animation  = m_weaponHand->reloadAnimation();
      hands.rack       = m_weaponHand->rackPart();
      hands.rackAxis   = m_weaponHand->rackAxis();
      hands.rackTravel = m_weaponHand->rackTravel();
      hands.rackBehind = m_weaponHand->rackBehind();
      hands.rackRadius = m_weaponHand->rackRadius();
      hands.rackLever  = m_weaponHand->rackLever();
      // 22/11 (d3d9.vrPumpSupportHand): a pump's forend, and the gun in the RIGHT hand held with both hands (the left grip on it)
      hands.rackPump     = m_weaponHand->rackPump();
      // 23/11 (d3d9.vrTubeSelfLoading): an operating rod / charging handle (Another Millenia's MP-153 '##PullRod')
      hands.rackSelfLoading = m_weaponHand->rackSelfLoading();
      hands.supportOnGun = !swap && hands.leftOnWeapon && m_weaponHand->heldByBothHands();
      hands.barrel     = m_weaponHand->actionBarrel();
      hands.roll       = m_weaponHand->actionRoll();
      hands.port       = m_weaponHand->roundPort();
      hands.lock       = m_weaponHand->lockPivot();
      hands.lockAxis   = m_weaponHand->lockAxis();
      hands.lockArm    = m_weaponHand->lockArm();
      hands.lockAngle  = m_weaponHand->lockAngle();
    }

    // 11/11: the magazine editor at the holster: offered there; the trigger there with no gun out draws the equipped
    // gun into the right hand, and its magazine comes into the left hand once it is out (the trigger still held)
    bool editOn = vrGripEdit();
    bool trigger = tracked && hands.grip;
    bool triggerPressed = trigger && !m_editTriggerWas;
    m_editTriggerWas = trigger;
    bool atEditHolster = hands.hasHolster
      && vrLength(leftHand.position - hands.holster) < VrSpareReach * VrGameUnitsPerMetre;
    m_hasEditHolster = hands.hasHolster;
    m_editHolsterAt  = hands.holster;

    if (editOn != m_editHolsterOn) {
      m_editHolsterOn = editOn;
      Logger::info(editOn
        ? str::format("VR: Grip editor: magazines offered at the left hip (the holster: 20 cm aside, 15 cm behind, 75 cm under the eyes; "
            "the left trigger takes one, ", vrModwvrHolsterEnabled() ? "body holsters" : "older holster",
            "), the chest pouch still too; with no gun out the trigger there draws it into the right hand")
        : "VR: Grip editor: magazines at the chest pouch only again");
    }

    {
      uint64_t now = GetTickCount64();
      int32_t type = -1;
      const uint8_t* equipped = VrWeaponDrawn::equippedWeapon(type);
      const char* name = equipped ? *reinterpret_cast<const char* const*>(equipped + VrGame::WeaponFullName) : nullptr;
      std::string gun = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) ? name : "";
      bool out = VrWeaponDrawn::weaponOut();

      if (editOn && triggerPressed && atEditHolster && !out && !m_editTakeUntil && m_weaponDrawn) {
        if (!equipped || type < 3 || type > 9) {
          Logger::info(str::format("VR: Grip editor: the left trigger at the holster: no gun with a magazine equipped (type ", type, "), nothing drawn"));
        } else {
          bool asked = true;

          if (vrModwvrHolsterEnabled())
            asked = m_modwvrHolster.requestDraw(now);
          else
            m_weaponDrawn->draw();

          if (asked) {
            m_editTakeUntil = now + 6000;
            Logger::info(str::format("VR: Grip editor: the left trigger at the holster with no gun out: '", gun,
              "' drawn into the right hand, its magazine comes to the left hand while the trigger is held"));
          }
        }
      }

      if (m_editTakeUntil) {
        if (!editOn || !trigger) {
          Logger::info(str::format("VR: Grip editor: the magazine asked at the holster not taken (",
            !editOn ? "the editor off" : "the trigger let go", ")"));
          m_editTakeUntil = 0;
        } else if (now > m_editTakeUntil) {
          Logger::info(str::format("VR: Grip editor: '", gun, "' not ready in 6 s (out ", out ? 1 : 0,
            ", its magazine measured ", hands.well ? 1 : 0, "): no magazine taken"));
          m_editTakeUntil = 0;
        } else if (out && hands.well) {
          hands.forceTake = true;
        }
      }
    }

    VrReloadEvents events = m_manualReload->updateHands(hands);

    // 11/11: what the editor's holster did
    if (editOn && (events.magazine == VrMagazineEvent::Taken || events.magazine == VrMagazineEvent::Ejected
     || events.magazine == VrMagazineEvent::Stowed) && (atEditHolster || m_editTakeUntil)) {
      const char* what = events.magazine == VrMagazineEvent::Taken ? "a new magazine taken into the left hand"
        : events.magazine == VrMagazineEvent::Ejected ? "the gun's own magazine taken out into the left hand"
        : "the magazine put back";
      Logger::info(str::format("VR: Grip editor: at the holster, ", what, m_editTakeUntil ? " (asked there before the gun was out)" : "",
        events.magazine == VrMagazineEvent::Stowed ? "" : "; the right grip drags it, A picks a finger, the right stick curls it, B resets"));
      m_editTakeUntil = 0;
    }

    // 30/10: a magazine let go of falls from the left hand, thrown with its velocity
    {
      static VrVector3 s_lastLeft = { };
      static bool      s_hasLast  = false;
      VrVector3 leftVelocity = { };

      if (tracked && s_hasLast && hands.frameTime > 1e-4f)
        leftVelocity = (leftHand.position - s_lastLeft) * (1.0f / hands.frameTime);

      if (events.magazine == VrMagazineEvent::Dropped && tracked)
        vrMagazineDropAt(m_weaponHand ? m_weaponHand->lastMagazinePart() : nullptr, leftHand.position, leftVelocity);

      s_hasLast  = tracked;
      s_lastLeft = tracked ? leftHand.position : s_lastLeft;
      vrMagazineDropUpdate(hands.frameTime);
    }

    // 22/11 (user approved, d3d9.vrSecondGunReload): the wheel's gun in the LEFT hand (vr_offhand) reloaded by the RIGHT hand with the main reload's
    // gestures (the right trigger, the same pouch); the main weapon's reload above is unchanged (its magazine hand, the left, is the second gun's then)
    {
      VrOffhandReloadInput second;
      second.active  = tracked;
      second.trigger = m_dwRawTrigger[1];
      second.grip    = m_dwRawGrip[1];
      second.dt      = hands.frameTime;

      if (tracked) {
        second.head     = head;
        second.hand     = handInGame(right);
        second.hasPouch = hands.hasPouch;
        second.pouch    = hands.pouch;
      }

      VrOffhandReloadOutput so = vrOffhandReloadUpdate(second);

      switch (so.magazine) {
        case VrMagazineEvent::Ejected:
        case VrMagazineEvent::Taken:
          m_backend.applyHaptic(VrHand::Right, MagazineTakenHaptic, MagazineHapticDuration);
          break;

        case VrMagazineEvent::Inserted:
          m_backend.applyHaptic(VrHand::Right, MagazineInsertedHaptic, MagazineHapticDuration);
          m_backend.applyHaptic(VrHand::Left, MagazineInsertedHaptic, MagazineHapticDuration);
          break;

        case VrMagazineEvent::NoRounds:
          m_backend.applyHaptic(VrHand::Right, NoRoundsHaptic, NoRoundsHapticDuration);
          break;

        case VrMagazineEvent::Cleared:
        case VrMagazineEvent::Engaged:
        case VrMagazineEvent::Stowed:
          m_backend.applyHaptic(VrHand::Right, MagazineFaintHaptic, MagazineHapticDuration);
          break;

        case VrMagazineEvent::Dropped:
        case VrMagazineEvent::None:
          break;
      }

      if (so.racked) {
        m_backend.applyHaptic(VrHand::Right, MagazineInsertedHaptic, MagazineHapticDuration);
        m_backend.applyHaptic(VrHand::Left, MagazineInsertedHaptic, MagazineHapticDuration);
      }
    }

    switch (events.magazine) {
      case VrMagazineEvent::Ejected:
      case VrMagazineEvent::Taken:
        m_backend.applyHaptic(magHand, MagazineTakenHaptic, MagazineHapticDuration);
        break;

      case VrMagazineEvent::Inserted:
        m_backend.applyHaptic(magHand, MagazineInsertedHaptic, MagazineHapticDuration);
        m_backend.applyHaptic(gunHand, MagazineInsertedHaptic, MagazineHapticDuration);
        break;

      case VrMagazineEvent::NoRounds:
        m_backend.applyHaptic(magHand, NoRoundsHaptic, NoRoundsHapticDuration);
        break;

      case VrMagazineEvent::Cleared:
      case VrMagazineEvent::Engaged:
        m_backend.applyHaptic(magHand, MagazineFaintHaptic, MagazineHapticDuration);
        break;

      // 30/10: put back behind the back, a faint touch
      case VrMagazineEvent::Stowed:
        m_backend.applyHaptic(magHand, MagazineFaintHaptic, MagazineHapticDuration);
        break;

      case VrMagazineEvent::Dropped:
      case VrMagazineEvent::None:
        break;
    }

    switch (events.round) {
      case VrRoundEvent::Taken:
        m_backend.applyHaptic(magHand, MagazineTakenHaptic, MagazineHapticDuration);
        break;

      case VrRoundEvent::Placed:
        m_backend.applyHaptic(magHand, MagazineInsertedHaptic, MagazineHapticDuration);
        break;

      case VrRoundEvent::NoRounds:
        m_backend.applyHaptic(magHand, NoRoundsHaptic, NoRoundsHapticDuration);
        break;

      case VrRoundEvent::Started:
      case VrRoundEvent::Full:
        m_backend.applyHaptic(magHand, MagazineFaintHaptic, MagazineHapticDuration);
        break;

      case VrRoundEvent::Stopped:
      case VrRoundEvent::Dropped:
      case VrRoundEvent::None:
        break;
    }

    // 22/11 (d3d9.vrPumpSupportHand): the pump pulled back by the support hand: a click on that hand (as the grab's take)
    if (events.pumpBack)
      m_backend.applyHaptic(magHand, 0.4f, 30'000'000);

    // 08/11 (MODWVR's §3.4, §5.1, §4.3): taken 0.4 / 30 ms on the pulling hand; served 0.8 / 80 ms on it and 0.5 / 60 ms
    // on the weapon hand; sprung home, the knock 0.5 / 50 ms on the weapon hand
    switch (events.rack) {
      case VrRackEvent::Grabbed:
        m_backend.applyHaptic(magHand, 0.4f, 30'000'000);
        break;

      case VrRackEvent::Snapped:
        m_backend.applyHaptic(VrHand::Right, 0.5f, 50'000'000);
        break;

      case VrRackEvent::Racked: {
        m_backend.applyHaptic(magHand, 0.8f, 80'000'000);
        m_backend.applyHaptic(gunHand, 0.5f, 60'000'000);

        // 30/10: the round racked out of the chamber flies out of the port, up and to its side
        VrVector3 port, outward, up;

        if (const uint8_t* ammo = m_manualReload->takeEjectedRound()) {
          if (m_weaponHand && m_weaponHand->ejectionPort(port, outward, up)) {
            const float u = VrGameUnitsPerMetre;
            vrMagazineDropRounds(ammo, 1);
            // 13/11: a shotgun's live shell wears a shell (vr_reload_styles.cpp)
            vrMagazineDropAt(nullptr, port, (outward * 2.2f + up * 1.6f) * u, vrReloadEjectModel(ammo));
          } else {
            static uint32_t noPortLogs = 0;

            if (noPortLogs++ < 10)
              Logger::info("VR: A live round racked out found no ejection port (ShellCasingNode): it stays in the inventory");
          }
        }
      } break;

      case VrRackEvent::Released:
      case VrRackEvent::None:
        break;
    }

    switch (events.action) {
      case VrBreakEvent::Opened:
      case VrBreakEvent::Closed:
        m_backend.applyHaptic(magHand, MagazineInsertedHaptic, MagazineHapticDuration);
        m_backend.applyHaptic(gunHand, MagazineInsertedHaptic, MagazineHapticDuration);
        break;

      case VrBreakEvent::None:
        break;
    }

    switch (events.lock) {
      case VrLockEvent::Grabbed:
        m_backend.applyHaptic(magHand, MagazineFaintHaptic, MagazineHapticDuration);
        break;

      case VrLockEvent::Opened:
      case VrLockEvent::Shut:
        m_backend.applyHaptic(magHand, MagazineInsertedHaptic, MagazineHapticDuration);
        break;

      case VrLockEvent::None:
        break;
    }

    if (events.jammed)
      m_backend.applyHaptic(gunHand, MagazineInsertedHaptic, MagazineHapticDuration);

    if (m_weaponHand) {
      m_weaponHand->setMagazine(m_manualReload->magazineState(), m_manualReload->magazineSeat());
      // 19/11 (guided insert): the magazine in the hand leans onto the well's line
      m_weaponHand->setMagazineGuide(m_manualReload->magazineGuide(), m_manualReload->magazineGuideAlong());
      m_weaponHand->setRack(m_manualReload->rackHeld(), m_manualReload->rackPull(), m_manualReload->rackRest());
      m_weaponHand->setPumpSupport(m_manualReload->pumpSupportPull());
      m_weaponHand->setActionOpen(m_manualReload->actionOpen());
      m_weaponHand->setLock(m_manualReload->lockTurn(), m_manualReload->lockDriven());
      m_weaponHand->setRoundLoop(m_manualReload->roundState(), m_manualReload->roundTime());
      m_weaponHand->setHighlight(vrPartsToWork(m_manualReload->situation()));
    }
    // 07/11 (MODWVR's pouch): its spare drawn on the chest
    const bool spareWanted = m_hasPouchAt && m_manualReload && m_manualReload->spareShown()
        && m_weaponDrawn && !m_weaponDrawn->playerHolstered();

    if (m_weaponHand)
      m_weaponHand->setSparePouch(spareWanted, m_hasEditHolster ? m_editHolsterAt : m_pouchAt, m_pouchForward);

    // 30/11 (user: "the pouch's magazines vanish when I turn with the right stick to the RIGHT"; diagnostic only): on each
    // stick turn (either way) at 0, 0.15, 0.5 and 1.5 s, and on each change of the spare's shown state, why it is shown or
    // not and where the pouch is from the eyes; the next two eyes' placement add how it was drawn (vr_weapon_hand.cpp)
    {
      static uint32_t countWas = 0, turnNo = 0, turnLines = 0, stateLines = 0;
      static bool started = false, wantedWas = false;
      static float since = 1e9f, turnSum = 0.0f;
      static int step = 4;
      static VrVector3 pouchAtTurn;
      static constexpr float Times[4] = { 0.0f, 0.5f, 1e9f, 1e9f };
      uint32_t count = 0;
      float last = 0.0f;
      vrHeadLookTurnDiag(count, last);
      since += dt;
      bool turned = started && count != countWas;
      started  = true;
      countWas = count;
      const float u = VrGameUnitsPerMetre;
      const bool known = tracked && m_hasPouchAt;
      auto rel = [&] (const VrVector3& p) {
        VrVector3 d = p - head.position;
        return str::format(int32_t(vrDot(d, head.forward) / u * 100.0f), " ", int32_t(vrDot(d, head.right) / u * 100.0f), " ", int32_t(vrDot(d, head.up) / u * 100.0f));
      };

      if (turned) {
        if (since > 0.4f) {
          turnNo++;
          turnSum = 0.0f;
          step    = 0;
          pouchAtTurn = m_pouchAt;
        }

        turnSum += last;
        since = 0.0f;
      }

      auto describe = [&] (const char* what) {
        VrVector3 onBone;
        float bodyHeading = 0.0f, headYaw = 0.0f;
        vrHeadLookAngles(bodyHeading, headYaw);
        bool fromBone = vrHolsters8ExtraPlace(1, m_headPose.position, onBone);
        return str::format("VR: Pouch turn diag: ", what, ": wanted ", spareWanted ? 1 : 0, " (pouch placed ", m_hasPouchAt ? 1 : 0,
          ", the reload's spare ", m_manualReload && m_manualReload->spareShown() ? 1 : 0, ", weapon state ", m_weaponDrawn ? 1 : 0,
          ", holstered ", m_weaponDrawn && m_weaponDrawn->playerHolstered() ? 1 : 0, ", magazine editor's holster ", m_hasEditHolster ? 1 : 0,
          "), the pouch ", fromBone ? "on its bone" : "at FNVVR's place", ", the anchors kept head-relative ", (vrBodySkeletonAway() || vrWarthogJustLeft()) ? 1 : 0,
          known ? str::format(", from the eyes ", rel(m_pouchAt), " cm (the head's ahead right up)", turnNo ? str::format(", moved ", int32_t(vrLength(m_pouchAt - pouchAtTurn) / u * 100.0f),
                              " cm in the world since the turn") : std::string()) : std::string(", the head not known"),
          ", the body heading ", int32_t(bodyHeading * 57.29578f), " head yaw ", int32_t(headYaw * 57.29578f), " deg");
      };

      if (step < 4 && since >= Times[step] && turnLines < 400) {
        turnLines++;
        std::string text = describe(str::format("turn #", turnNo, " ", turnSum > 0.0f ? "RIGHT " : "LEFT ", turnSum * 57.29578f, " deg, +", since, " s").c_str());

        if (m_weaponHand && known)
          m_weaponHand->requestSpareDiag(text, head.forward, head.up);
        else
          Logger::info(text);

        step++;
      }

      // 30/11 diag 2: each frame for 0.6 s after a turn starts (the first 15 turns), and any frame the pouch jumps over 8 cm
      // (60 at most): the pouch from the head in a LEVEL frame (the head's heading, up), the holsters' place from its bone
      // before the ease and eased (their frame), that frame's yaw off the head, the bone, the drawn body's yaw off the head
      {
        static uint32_t frameLines = 0, jumpLines = 0;
        static VrVector3 levelWas;
        static bool levelHas = false;
        // 30/11 diag 3 (the pouch MARK): the last second of pouch frames, logged when the LEFT stick is clicked twice within
        // 0.5 s with the stick at rest (the user clicks the moment the magazine is gone)
        struct PouchFrame { uint64_t at = 0; std::string text; };
        static constexpr uint32_t PouchRingSize = 120;
        static PouchFrame pouchRing[PouchRingSize];
        static uint32_t pouchRingAt = 0, marks = 0;
        static bool clickWas = false;
        static uint64_t clickAt = 0;
        {
          bool click = input.hasActions && input.actions.isPressed(VrAction::Sneak)
            && std::max(std::abs(input.actions.move.x), std::abs(input.actions.move.y)) < 0.3f;
          uint64_t nowMs = GetTickCount64();

          if (click && !clickWas) {
            if (clickAt && nowMs - clickAt < 500 && marks < 40) {
              marks++;
              clickAt = 0;
              Logger::info(str::format("VR: Pouch MARK #", marks, " (the left stick clicked twice): the magazine at the pouch reported gone; the last second of pouch frames, oldest first:"));

              for (uint32_t i = 0; i < PouchRingSize; i++) {
                const PouchFrame& p = pouchRing[(pouchRingAt + i) % PouchRingSize];

                if (p.at && nowMs - p.at <= 1000)
                  Logger::info(str::format("VR: Pouch MARK #", marks, " -", nowMs - p.at, " ms: ", p.text));
              }

              if (m_weaponHand && tracked)
                m_weaponHand->requestSpareDiag(str::format("VR: Pouch MARK #", marks, " now"), head.forward, head.up);
              else
                Logger::info(str::format("VR: Pouch MARK #", marks, " now: the head or the controllers not tracked (tracked ", tracked ? 1 : 0, "), wanted ", spareWanted ? 1 : 0));
            } else {
              clickAt = nowMs;
            }
          }

          clickWas = click;
        }
        VrVector3 onBone, raw, eased, bone, frameFwd;
        bool placed = tracked && vrHolsters8ExtraPlace(1, m_headPose.position, onBone);
        bool held   = vrHolsters8PouchDiag(raw, eased, bone, frameFwd);
        VrVector3 hf = vrRotate(m_headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
        VrVector3 flat = { hf.x, 0.0f, hf.z };
        float fl = vrLength(flat);

        if (placed && held && fl > 0.2f) {
          flat = flat * (1.0f / fl);
          VrVector3 side = { -flat.z, 0.0f, flat.x };
          auto level = [&] (const VrVector3& d) { return VrVector3 { vrDot(d, flat), vrDot(d, side), d.y }; };
          auto cm = [] (const VrVector3& v) { return str::format(int32_t(v.x * 100.0f), " ", int32_t(v.y * 100.0f), " ", int32_t(v.z * 100.0f)); };
          VrVector3 now = level(onBone - m_headPose.position);
          float frameOff = std::atan2(vrDot(frameFwd, side), vrDot(frameFwd, flat)) * 57.29578f;
          float pitch = std::asin(std::clamp(hf.y, -1.0f, 1.0f)) * 57.29578f;
          float jump = levelHas ? vrLength(now - levelWas) : 0.0f;
          bool inTurn = step < 4 && since < 0.6f && turnNo <= 15;

          (void) frameLines;
          // 30/11 diag 3: the drawn spare (the last eye) from the head, level (the game's z up, the head's heading)
          std::string drawnText = "not drawn";
          VrVector3 drawnRel;

          if (m_weaponHand && m_weaponHand->spareDrawn(drawnRel)) {
            VrVector3 gf = { head.forward.x, head.forward.y, 0.0f };
            float gl = vrLength(gf);
            gf = gl > 1e-3f ? gf * (1.0f / gl) : VrVector3 { 0.0f, 1.0f, 0.0f };
            VrVector3 gr = { gf.y, -gf.x, 0.0f };
            const float gu = VrGameUnitsPerMetre;
            drawnText = str::format("drawn ", int32_t(vrDot(drawnRel, gf) / gu * 100.0f), " ", int32_t(vrDot(drawnRel, gr) / gu * 100.0f), " ", int32_t(drawnRel.z / gu * 100.0f), " cm from the eye");
          }

          std::string line = str::format(inTurn ? str::format("turn #", turnNo, " ", turnSum > 0.0f ? "RIGHT " : "LEFT ", int32_t(turnSum * 57.29578f), " deg +", int32_t(since * 1000.0f), " ms")
                                                : std::string("no turn"),
            ": the pouch from the head (level: ahead right up) ", cm(now), " cm; holsters' raw ", cm(raw), " eased ", cm(eased), " cm (their frame ", int32_t(frameOff),
            " deg off the head); its bone ", cm(level(bone)), " cm; the body ", int32_t(vrBodyYawOffHead() * 57.29578f), " deg off the head; head pitch ",
            int32_t(pitch), " deg; left stick ", int32_t(std::max(std::abs(input.actions.move.x), std::abs(input.actions.move.y)) * 100.0f), "%; wanted ", spareWanted ? 1 : 0, "; ", drawnText);
          pouchRing[pouchRingAt] = { GetTickCount64(), line };
          pouchRingAt = (pouchRingAt + 1) % PouchRingSize;

          if (jump > 0.08f && jumpLines < 60) {
            jumpLines++;
            Logger::info(str::format("VR: Pouch frame diag: JUMP ", int32_t(jump * 100.0f), " cm in a frame: ", line));
          }

          levelWas = now;
          levelHas = true;
        } else {
          levelHas = false;
          pouchRing[pouchRingAt] = { GetTickCount64(), str::format("the pouch not on its bone this frame (tracked ", tracked ? 1 : 0, ", on the bone ", placed ? 1 : 0,
            ", the holsters' place ", held ? 1 : 0, "), wanted ", spareWanted ? 1 : 0, ", m_pouchAt from the eyes ", known ? rel(m_pouchAt) : std::string("-"), " cm (the head's axes)") };
          pouchRingAt = (pouchRingAt + 1) % PouchRingSize;
        }
      }

      if (spareWanted != wantedWas && stateLines < 60) {
        stateLines++;
        std::string text = describe(spareWanted ? "the spare shown again" : "the spare hidden");

        if (m_weaponHand && known)
          m_weaponHand->requestSpareDiag(text, head.forward, head.up);
        else
          Logger::info(text);
      }

      wantedWas = spareWanted;
    }

  }


  void VrStereoRenderer::updateMeleeSwing(
    const VrInputState&         input,
          VrGameStateKind       state,
          float                 dt) {
    // 07/12 (spidy0712): the hit stop (vr_punch_feel.cpp) only in game: never in a menu, the Pip-Boy, V.A.T.S. or a load
    vrPunchFeelFrame(state == VrGameStateKind::InGame);

    if (!m_meleeSwing)
      return;

    // 07/12 (spidy0712, d3d9.vrMeleeHapticByForce; lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0): a hit's
    // buzz by the blow's force (0.6 + 0.4 f for 0.06 + 0.08 f s; a heavy one on the other hand too), else the fixed one as before
    auto meleeHitHaptic = [&] (bool rightHand, float force, bool power) {
      float amplitude = 0.0f, otherAmplitude = 0.0f;
      int64_t duration = 0, otherDuration = 0;
      VrHand hand  = rightHand ? VrHand::Right : VrHand::Left;
      VrHand other = rightHand ? VrHand::Left : VrHand::Right;

      if (vrMeleeHapticByForce(force, power, rightHand, amplitude, duration, otherAmplitude, otherDuration)) {
        m_backend.applyHaptic(hand, amplitude, duration);

        if (otherDuration > 0)
          m_backend.applyHaptic(other, otherAmplitude, otherDuration);
      } else
        m_backend.applyHaptic(hand, power ? MeleePowerHaptic : MeleeHitHaptic, MeleeHapticDuration);
    };

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];

    // 13/11 (co-op PvP): a right arm torn off swings nothing (a melee weapon passed to the left hand is held, not swung)
    if (state != VrGameStateKind::InGame || !m_hasReference || !right.isActive || !input.isHeadTracked || vrPvpHandLost(1)) {
      m_meleeSwing->update(nullptr, nullptr, false, false, m_gameCameraPose, m_gameCameraPose, dt);
      m_powerCharge.reset();
      m_powerRefusal.reset();
      m_chargeRing->hide();
      return;
    }

    int32_t cost = 0;
    bool charged = updatePowerCharge(input, cost);

    // 02/11: a two-handed melee weapon held by both hands swings where it is drawn, along the line between them
    VrGameCameraPose hand = m_weaponHand->meleeSwingHand(handInGame(right));
    VrGameCameraPose head = vrComputeEyeCameraPose(m_gameCameraPose,
      vrComputeEyeInReference(m_reference, input.headPose), VrGameUnitsPerMetre);

    // 31/10: nor any swing's hit while something is impaled on the blade
    bool impaled = m_physicsGrab && m_physicsGrab->impaled();
    // 02/11 (user: physics on the guns, to strike the NPCs with the butt): no melee blade, a gun's length swung
    const VrBlade* meleeBlade = m_weaponHand->blade();
    // 17/11 (user: "no accidental bash while aiming / reloading"): not while the left hand loads or throws (the right arm moves with the gun then)
    const VrBlade* bashBlade  = meleeBlade || (m_manualReload && m_manualReload->leftHandBusy()) || (m_handThrow && m_handThrow->leftHandBusy())
      ? nullptr : m_weaponHand->bashBlade();
    // 26/11 (d3d9.vrUnarmedRightGrab): a fist holding an object does not punch
    vrMeleeSetRightHoldsObject(m_physicsGrab && m_physicsGrab->holds(VrHand::Right));
    VrMeleeHit hit = m_meleeSwing->update(&hand, impaled ? nullptr : (meleeBlade ? meleeBlade : bashBlade),
      meleeBlade && m_weaponHand->bladeIsAutomatic(), meleeBlade ? charged : false, head, m_gameCameraPose, dt,
      !meleeBlade && bashBlade);

    // One power attack spends the charge and its action points, however
    // many actors the swing hit
    if (hit.power) {
      float before = m_powerRules->actionPoints();
      m_powerRules->spend(cost);
      m_powerCharge.spend();

      if (m_loggedPowerHits < MaxLoggedPowerHits) {
        Logger::info(str::format("VR: The charged swing made a power attack for ", cost,
          " action points, from ", before, " to ", m_powerRules->actionPoints()));
        m_loggedPowerHits++;
      }
    }

    // 07/12 (spidy0712): the right hand's force taken before the left hand's swing
    float rightForce = vrMeleeTakeHitStrength();

    if (hit.count)
      meleeHitHaptic(true, rightForce, hit.power);

    // 17/11 (user: "defesa"): a melee blow parried by the gun held across it: the hand buzzes
    if (vrMeleeParryTaken())
      m_backend.applyHaptic(VrHand::Right, MeleePowerHaptic, MeleeHapticDuration);

    // 19/11 (dual melee): the left melee weapon is held as the right hand holds its blade, mirrored
    if (meleeBlade)
      vrOffhandSetRightBlade(meleeBlade->base, meleeBlade->tip);

    // 19/11 (dual melee, MODWVR 1.1.6): a second melee weapon in the left hand swings as the right's (not the left fist then)
    if (vrOffhandMeleeActive()) {
      const VrControllerState& left = input.controllers[uint32_t(VrHand::Left)];
      VrGameCameraPose leftHand;
      VrSegment world;
      const uint8_t* form = nullptr;
      int32_t formType = -1;
      bool armed = left.isActive && !vrPvpHandLost(0);

      if (armed)
        leftHand = handInGame(left);

      armed = armed && vrOffhandMeleeBladeAt(leftHand, world, form, formType);
      VrBlade leftBlade = { };

      if (armed)
        leftBlade = { vrPointToHand(leftHand, world.a), vrPointToHand(leftHand, world.b) };

      VrMeleeHit leftHit = m_meleeSwing->updateLeftMelee(armed ? &leftHand : nullptr, armed ? &leftBlade : nullptr, form, formType, m_gameCameraPose, dt);
      float leftForce = vrMeleeTakeHitStrength();   // 07/12 (spidy0712)

      if (leftHit.count)
        meleeHitHaptic(false, leftForce, false);
    } else
    // 31/10 (user: the boxing gloves only work on the right hand): the left fist punches as the right one
    {
      const VrControllerState& left = input.controllers[uint32_t(VrHand::Left)];
      const VrBlade* fist = m_weaponHand->blade();
      VrGameCameraPose leftHand;

      if (left.isActive)
        leftHand = handInGame(left);

      VrMeleeHit leftHit = m_meleeSwing->updateLeftFist(left.isActive && !vrPvpHandLost(0) && fist && vrMeleeBothFists() ? &leftHand : nullptr,
        fist, m_gameCameraPose, dt);
      float leftForce = vrMeleeTakeHitStrength();   // 07/12 (spidy0712)

      if (leftHit.count)
        meleeHitHaptic(false, leftForce, false);
    }

    if (m_powerCharge.charging())
      m_chargeRing->show(vrComputeChargeRingPose(right, input.headPose), m_powerCharge.fill(), m_powerCharge.charged());
    else if (m_throwCharge >= 0.0f)
      m_chargeRing->show(vrComputeChargeRingPose(right, input.headPose), m_throwCharge, m_throwCharge >= 1.0f);
    else
      m_chargeRing->hide();
  }


  void VrStereoRenderer::updateHandThrow(
    const VrInputState&         input,
          VrGameStateKind       state,
          float                 dt) {
    if (!m_handThrow)
      return;

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];

    VrHandThrowInput hands;
    VrGameCameraPose rightHand, leftHand;

    hands.body = m_gameCameraPose;
    hands.dt   = dt;

    if (state == VrGameStateKind::InGame && m_hasReference && right.isActive && input.hasActions) {
      rightHand     = handInGame(right);
      hands.hand    = &rightHand;
      hands.attack  = input.actions.isPressed(VrAction::Attack);
      hands.grip    = leftGripOnWeapon(input);
      hands.trigger = input.actions.isPressed(VrAction::Magazine);

      if (left.isActive) {
        leftHand        = handInGame(left);
        hands.otherHand = &leftHand;
      }
    }

    VrHandThrowEvents events = m_handThrow->update(hands);

    switch (events.arm) {
      case VrArmEvent::PinTaken:
      case VrArmEvent::Lighting:
        m_backend.applyHaptic(VrHand::Left, ThrowTouchHaptic, ThrowHapticDuration);
        break;

      case VrArmEvent::Armed:
        m_backend.applyHaptic(VrHand::Left, ThrowArmedHaptic, ThrowHapticDuration);
        break;

      case VrArmEvent::PinDropped:
      case VrArmEvent::None:
        break;
    }

    if (events.thrown)
      m_backend.applyHaptic(VrHand::Right, ThrowReleaseHaptic, ThrowHapticDuration);
  }


  bool VrStereoRenderer::updatePowerCharge(
    const VrInputState&         input,
          int32_t&              cost) {
    // Only melee weapons swung with the hand charge: the trigger runs
    // automatic ones and fires the others
    bool swung = m_meleeSwing->swingsWithHand();
    bool held  = swung && input.hasActions && input.actions.isPressed(VrAction::Attack);
    bool lacksActionPoints = false;
    bool allowed = held && m_powerRules && m_powerRules->allowed(cost, lacksActionPoints);
    bool wasCharged = m_powerCharge.charged();

    if (!m_powerRules) {
      m_powerCharge.reset();
      return false;
    }

    m_powerCharge.update(held, allowed, m_powerRules->frameTime(), m_powerRules->holdTime());

    if (m_powerRefusal.update(held, lacksActionPoints, m_powerRules->frameTime(), m_powerRules->holdTime())) {
      Logger::info(str::format("VR: A power attack for ", cost, " action points was refused, the player has ",
        m_powerRules->actionPoints()));
      m_powerRules->tellLowActionPoints();
    }

    if (m_powerCharge.charged() && !wasCharged)
      m_backend.applyHaptic(VrHand::Right, ChargedHaptic, ChargedHapticDuration);

    return m_powerCharge.charged();
  }


  void VrStereoRenderer::updatePipBoyGaze(
    const VrInputState&         input,
          VrGameStateKind       state,
          float                 dt) {
    m_closePipBoy = false;

    if (!m_pipBoyGazeAvailable)
      return;

    const VrControllerState& left = input.controllers[uint32_t(VrHand::Left)];
    const VrVector3* offset = m_weaponHand->pipBoyScreen();
    const VrVector3* facing = m_weaponHand->pipBoyScreenNormal();

    VrVector3 screen;
    VrVector3 normal;

    if (left.isActive && offset && facing) {
      screen = vrComputeControllerPoint(left, *offset);
      normal = vrComputeControllerDirection(left, *facing);
    }

    // The left hand holding the weapon is not where the screen would be,
    // nor is one bringing a magazine or a round to it, or arming a grenade
    bool gripped = input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip);
    bool loading = (m_manualReload && m_manualReload->leftHandBusy())
                || (m_handThrow && m_handThrow->leftHandBusy());

    // 12/11 (user: the Pip-Boy 2500 is held): held, it opens brought up near the eyes and looked at, closes lowered or
    // put back on the hip (no screen then); its screen's facing is not the forearm's: not asked
    constexpr float HeldOpenNear = 0.40f;
    constexpr float HeldKeepNear = 0.65f;
    bool heldWay  = m_hhActive && m_weaponHand->pipBoyHandheld();
    float heldApart = left.isActive && offset && facing && input.isHeadTracked ? vrLength(screen - input.headPose.position) : 1e9f;
    bool heldNear = heldApart <= (m_pipBoyControl.state() == VrPipBoyState::Closed ? HeldOpenNear : HeldKeepNear);
    // 12/11 (user: "closing, its screen keeps showing a moment"): let go this frame, it is on the hip already (the weapon
    // hand learns it later in the frame): no screen to look at
    bool heldAtHip = heldWay && !m_hhInHand;

    VrPipBoyGazeInput gaze;
    gaze.head     = input.isHeadTracked ? &input.headPose : nullptr;
    gaze.screen   = left.isActive && offset && facing && (!heldWay || (heldNear && !heldAtHip)) ? &screen : nullptr;
    gaze.normal   = left.isActive && offset && facing && !heldWay ? &normal : nullptr;
    gaze.state    = m_pipBoyControl.state();
    // 12/11: held, it opens at once and closes at once (vr_pipboy_gaze.h)
    gaze.held     = heldWay;
    // The right hand at the Pip-Boy reaches for its light, not its screen
    gaze.canOpen  = state == VrGameStateKind::InGame && !gripped && !loading
                 && !m_rightHandAtPipBoy && !m_controls.switchesPipBoyLight() && !m_pipAdjTaken;
    gaze.canClose = state == VrGameStateKind::PipBoy && !m_menuOverPipBoy;

    // 12/11 (crash in the inventory menu 3.9 s after a pre-open made while sprinting): no pre-open (the game's Pip-Boy
    // asked before the wrist reaches the gate) while sprinting or with an inventory change pending; the ordinary opening
    // (the wrist at the gate, the look) is not held back
    {
      std::string pending;
      bool inventory = vrInventoryPending(&pending);
      gaze.canPreOpen = !m_playerSprint && !inventory;
      gaze.preBlock = m_playerSprint ? "the player is sprinting" : inventory ? pending : std::string();
    }

    // 25/10: the Pip-Boy open on BT's console is not on the wrist: looking away does not close it, B does; once it
    // has closed (or never opened), it is the wrist's again
    m_titanPipTime += dt;

    // The game may hold the request back a moment (an animation): it is asked again
    if (m_titanPipOnConsole && m_titanPipTime < 1.0f && state == VrGameStateKind::InGame
     && m_pipBoyControl.state() == VrPipBoyState::Closed)
      m_pipBoyControl.open(VrPipBoyControl::MapMenuId);

    if (m_titanPipOnConsole && (!(vrTitanModeActive() || m_aircraft.vertibirdHasCabin())
     || (m_titanPipTime > 1.5f && m_pipBoyControl.state() == VrPipBoyState::Closed))) {
      m_titanPipOnConsole = false;
      Logger::info("VR: Titan: the Pip-Boy on the left console closed");
    }

    if (m_titanPipOnConsole) {
      gaze.canOpen  = false;
      gaze.canClose = false;
    }

    // 29/10: its screen in front of the player is not on the wrist either: looking away does not close it, B does
    // 12/11: not the one opened early by the rising wrist that never reached the gate (it closes after the usual delay)
    if (m_pipFrontShown && !m_pipBoyGaze.preOpened())
      gaze.canClose = false;

    m_weaponHand->setTitanPipBoyOnConsole(m_titanPipOnConsole);
    gaze.dt       = dt;

    // 10/11 (user: the Pip-Boy on the wrist does not open, turning it to the face): every second the left hand is near
    // the head, why it does (not) open
    {
      static float wait = 0.0f;
      static uint32_t logs = 0;
      wait -= dt;

      if (wait <= 0.0f && logs < 120 && state == VrGameStateKind::InGame && left.isActive && input.isHeadTracked
       && vrLength(left.gripPose.position - input.headPose.position) < 0.6f) {
        wait = 1.0f;
        logs++;
        bool lookAt = gaze.screen && vrIsLookingAt(input.headPose, screen, VrPipBoyGaze::MaxAngle, VrPipBoyGaze::MaxDistance);
        bool facing = gaze.screen && gaze.normal && vrIsFacing(input.headPose, screen, normal, VrPipBoyGaze::MaxFacingAngle);
        float offView = 0.0f;

        if (gaze.screen) {
          VrVector3 way = screen - input.headPose.position;
          VrVector3 fwd = vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
          offView = std::acos(std::clamp(vrDot(fwd, way) / std::max(vrLength(way), 1e-4f), -1.0f, 1.0f)) * 57.29578f;
        }

        if (g_vrPipBoyFrameDiag) Logger::info(str::format("VR: Pip-Boy gaze diag (", int(offView), " degrees off the view): screen ", gaze.screen ? "found" : "NOT found",
          gaze.screen ? str::format(" ", int(vrLength(screen - input.headPose.position) * 100.0f), " cm from the eyes") : std::string(),
          ", looked at ", lookAt ? 1 : 0, ", facing the eyes ", facing ? 1 : 0, ", can open ", gaze.canOpen ? 1 : 0,
          " (grip ", gripped ? 1 : 0, ", loading ", loading ? 1 : 0, ", right hand at it ", m_rightHandAtPipBoy ? 1 : 0,
          ", light switch ", m_controls.switchesPipBoyLight() ? 1 : 0, ", on BT's console ", m_titanPipOnConsole ? 1 : 0,
          "), state ", int(gaze.state), ", in front ", vrPipBoyInFront() ? 1 : 0, ", opens by ", vrPipBoyWristOpen() ? "the wrist" : "the look",
          vrPipBoyWristOpen() && gaze.screen ? str::format(" (", int((input.headPose.position.y - screen.y) * 100.0f), " cm below the eyes)") : std::string()));
      }
    }

    // 12/11 (user: taking the Pip-Boy 2500 "with no delay"): when it came near the eyes (closed), for the log of its opening
    auto now = high_resolution_clock::now();

    if (heldWay && gaze.state == VrPipBoyState::Closed) {
      if (gaze.screen && !m_hhNearSet) {
        m_hhNearSet = true;
        m_hhNearAt  = now;
      } else if (!gaze.screen) {
        m_hhNearSet = false;
      }
    }

    // 12/11 (Pip-Boy always on, test): its screen in view (looked at and facing the eyes, wide) or the wrist raised near
    // the face; lying (vr_pipboy_always_on draws the hidden menu only then)
    bool inView = false;

    {
      if (gaze.head && gaze.screen) {
        bool look   = vrIsLookingAt(input.headPose, screen, 1.2f, 1.0f);
        bool faces  = !gaze.normal || vrIsFacing(input.headPose, screen, normal, 1.4f);
        bool raised = vrLength(screen - input.headPose.position) < 0.6f && input.headPose.position.y - screen.y < 0.45f;
        inView = (look && faces) || raised;
      }

      vrPipBoyAlwaysOnSetView(inView, vrBodyLying() || m_stickLie);
    }

    // 12/11 (user: "the screen stays on all the time, and I only interact when my right hand comes near"): with the always-on glass
    // healthy, raising or looking at the wrist does not open the real menu; the right hand within 12 cm of the screen's centre does
    // (asked early when it closes in), the same point the open Pip-Boy's input gate uses. The always-on turned off by a fault: the
    // look / wrist rules as before. Not for a held Pip-Boy, BT's console nor the screen in front
    // 14/11 (user: "I can't raise my arm without it already activating"; MODWVR needs the right hand at the wrist): with
    // d3d9.vrPipBoyOpenNeedsButton (True) the same gate also holds without the always-on glass, and it opens only on the right trigger's
    // press with the right hand near the screen (vr_pipboy_gaze.cpp)
    bool needButton   = vrPipBoyOpenNeedsButton();
    // The pull as the player made it (renderFrame took it from the game already when the hand is at the wrist: no shot)
    bool attackNow    = m_pipOpenRawAttack;
    // 14/11 (user, "Na frente" mode: "it still opens when I raise my arm or look at it"; log "The left forearm is looked at, the
    // Pip-Boy opens"): the button gate holds in the front mode too (only where it shows differs); the always-on hand gate stays wrist-only
    gaze.handGate     = !heldWay && !m_titanPipOnConsole
                     && (needButton || (vrPipBoyAlwaysOnHealthy() && !vrPipBoyInFront() && !m_pipFrontShown));
    gaze.screenInView = inView;
    gaze.needButton   = needButton && gaze.handGate;
    gaze.buttonPress  = attackNow && !m_pipOpenAttackWas;
    gaze.handAwayCloses = vrPipBoyAlwaysOnHealthy();
    m_pipOpenAttackWas  = attackNow;

    if (gaze.handGate) {
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];

      if (right.isActive && gaze.screen)
        gaze.handDist = vrLength(right.gripPose.position - screen);

      // The right hand is at the Pip-Boy by design: only its grip (the light switch) keeps it closed
      bool lightGrip = m_rightHandAtPipBoy && input.hasActions && input.actions.isPressed(VrAction::Grab);
      // 20/11 (user: "the Pip-Boy does not work inside the aircraft"; the log: "cannot open now"): in the cockpit the grips are the
      // aircraft's (the stick, the flares), not the two-hand grip nor the Pip-Boy's light: they do not keep it closed there
      bool cockpit = vrAircraftCockpitView();
      bool gripBlocks = !cockpit && (gripped || lightGrip);
      bool lightBlocks = !cockpit && m_controls.switchesPipBoyLight();
      gaze.canOpen = state == VrGameStateKind::InGame && !gripBlocks && !loading && !lightBlocks && !m_pipAdjTaken;

      if (!gaze.canOpen && attackNow && !m_pipOpenAttackWasLogged) {
        m_pipOpenAttackWasLogged = true;
        Logger::info(str::format("VR: Pip-Boy open blocked by: ", state != VrGameStateKind::InGame ? "not in game " : "", gripBlocks ? (gripped ? "the left grip held " : "the right grip at the wrist (light) ") : "",
          loading ? "loading " : "", lightBlocks ? "the light switch " : "", m_pipAdjTaken ? "the Pip-Boy editor " : "", cockpit ? "(in the aircraft's cockpit)" : ""));
      } else if (!attackNow) {
        m_pipOpenAttackWasLogged = false;
      }
    }

    // 14/11 (user: "bugs when I die"; log 1411 L9940-L9985: dead, the trigger at the wrist asked the game's Pip-Boy 29 times in a row,
    // "in game -> Pip-Boy asked here", the game refusing it every time: the button's 1 s latch kept asking): dead, it is not asked
    // (d3d9.vrPipBoyNoOpenDead)
    {
      static bool deadSaid = false;
      bool dead = g_pipBoyNoOpenDead && vrPlayerDeadNow();

      if (dead) {
        if (!deadSaid && gaze.canOpen)
          Logger::info("VR: Pip-Boy: the player is dead: the wrist does not ask the game's Pip-Boy (it refuses it; d3d9.vrPipBoyNoOpenDead)");

        deadSaid = deadSaid || gaze.canOpen;
        gaze.canOpen    = false;
        gaze.canPreOpen = false;
      } else {
        deadSaid = false;
      }
    }

    VrPipBoyRequest request = m_pipBoyGaze.update(gaze);

    // 12/11 (user: "[ Trocar Pip-Boy ]" from Apparel): a Pip-Boy chosen with this one open: it closes first (the new one
    // equipped once closed, vr_pipboy_select.cpp)
    if (vrPipBoySelectWantsClose() && state == VrGameStateKind::PipBoy && gaze.state == VrPipBoyState::Open
     && !m_menuOverPipBoy && request != VrPipBoyRequest::Close) {
      request = VrPipBoyRequest::Close;

      if (!m_loggedSelectClose) {
        m_loggedSelectClose = true;
        Logger::info("VR: Pip-Boy: another Pip-Boy chosen with this one open: it closes first (the new one put on once closed)");
      }
    }

    switch (request) {
      case VrPipBoyRequest::Open: {
        // 12/11: timed, and the frame's log (g_sections.watchJerk): a wrist opening only
        auto openStart = std::chrono::steady_clock::now();
        m_pipBoyControl.open();

        float preBelow = 0.0f, preRise = 0.0f;
        bool  preOpen  = !heldWay && m_pipBoyGaze.preRequested(preBelow, preRise);

        if (preOpen) {
          static std::chrono::steady_clock::time_point preLast = { };
          auto preNow = std::chrono::steady_clock::now();

          if (preNow - preLast > std::chrono::milliseconds(1500)) {
            preLast = preNow;
            Logger::info(str::format("VR: Pip-Boy pre-open: the wrist rising (", int(preRise * 100.0f), " cm/s) ", int(preBelow * 100.0f),
              " cm below the eyes, the gate at ", int(VrPipBoyGaze::WristBelowEyes * 100.0f), " cm (", vrPipBoyWristOpen() ? "wrist" : "look", " mode): the game's menu asked now, so its stall comes while the arm is still coming up; the open call took ",
              int(std::chrono::duration<double, std::milli>(preNow - openStart).count() * 10.0 + 0.5) / 10.0, " ms"));
          }
        }

        if (!heldWay && (m_pipBoyGaze.byWrist() || preOpen))
          g_sections.noteOpen(str::format(preOpen ? "pre-open: " : "", VrGameState::name(state), " -> Pip-Boy asked here (the game's state, the interface layer ",
            m_layer == InterfaceLayer::Hud ? "hud" : m_layer == InterfaceLayer::Menu ? "menu" : "none", " -> menu and the arms' mode Hands -> PipBoy follow in the next frame; the body, head and arms are not re-posed by it)"),
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - openStart).count());

        if (heldWay && !m_hhOpenAsked) {
          m_hhOpenAsked   = true;
          m_hhOpenAskedAt = now;
        }

        if (heldWay && m_hhGazeLogs < 40) {
          m_hhGazeLogs++;
          Logger::info(str::format("VR: Pip-Boy (held): brought up ", int(heldApart * 100.0f), " cm from the eyes and looked at: it opens (asked ",
            m_hhNearSet ? int(std::chrono::duration<float, std::milli>(now - m_hhNearAt).count()) : -1, " ms after it came within ", int(HeldOpenNear * 100.0f), " cm)"));
        }

        if (!m_loggedPipBoyGaze) {
          Logger::info(m_pipBoyGaze.handOpened() ? "VR: The right hand reached the left wrist's Pip-Boy (always on), the real menu opens"
                     : m_pipBoyGaze.byWrist() ? "VR: The left wrist is raised to the face, the Pip-Boy opens (by the wrist, not the look)"
                                              : "VR: The left forearm is looked at, the Pip-Boy opens");
          m_loggedPipBoyGaze = true;
        }
        break;
      }

      case VrPipBoyRequest::Close:
        // ClosePipboy called here, between the game's updates, left the
        // first-person model invisible once the Pip-Boy had closed: the
        // back button closes it from the game's own interface update
        m_closePipBoy = true;

        if (heldWay && !m_hhCloseAsked) {
          m_hhCloseAsked   = true;
          m_hhCloseAskedAt = now;
        }

        if (heldWay && m_hhGazeLogs < 40) {
          m_hhGazeLogs++;
          Logger::info(str::format("VR: Pip-Boy (held): ", !offset ? "put back on the hip" : heldApart > HeldKeepNear
            ? str::format("lowered (", int(heldApart * 100.0f), " cm from the eyes)") : std::string("no longer looked at"), ": it closes"));
        }

        if (!m_loggedPipBoyGazeAway) {
          Logger::info("VR: The left forearm is no longer looked at, the Pip-Boy closes");
          m_loggedPipBoyGazeAway = true;
        }
        break;

      case VrPipBoyRequest::None:
        break;
    }

    // 12/11: a held one's opening and closing timed (logged), its screen quiet from the close asked until closed, no
    // opening flicker
    {
      VrPipBoyState nowState = m_pipBoyControl.state();

      if (nowState == VrPipBoyState::Open && m_hhOpenAsked) {
        m_hhOpenAsked = false;

        if (heldWay && m_hhTimeLogs < 60) {
          m_hhTimeLogs++;
          Logger::info(str::format("VR: Pip-Boy (held): opened ", m_hhNearSet ? int(std::chrono::duration<float, std::milli>(now - m_hhNearAt).count()) : -1,
            " ms after it was brought up (the game's opening ", int(std::chrono::duration<float, std::milli>(now - m_hhOpenAskedAt).count()),
            " ms after it was asked; at its size at once)"));
        }
      } else if (nowState == VrPipBoyState::Closed && m_hhOpenAsked
              && std::chrono::duration<float, std::milli>(now - m_hhOpenAskedAt).count() > 2000) {
        m_hhOpenAsked = false;

        if (m_hhTimeLogs < 60) {
          m_hhTimeLogs++;
          Logger::info("VR: Pip-Boy (held): asked to open 2 s ago and still closed (the game refused: V.A.T.S., an animation, controls off?)");
        }
      }

      if (m_hhCloseAsked && (nowState == VrPipBoyState::Closed
       || (nowState == VrPipBoyState::Open && std::chrono::duration<float, std::milli>(now - m_hhCloseAskedAt).count() > 1500))) {
        m_hhCloseAsked = false;

        if (m_hhTimeLogs < 60) {
          m_hhTimeLogs++;
          Logger::info(nowState == VrPipBoyState::Closed
            ? str::format("VR: Pip-Boy (held): closed ", int(std::chrono::duration<float, std::milli>(now - m_hhCloseAskedAt).count()),
                " ms after it was asked (its screen quiet meanwhile, back to its size at once)")
            : std::string("VR: Pip-Boy (held): asked to close 1.5 s ago and still open (a menu over it?): its screen the game's again"));
        }
      }

      if (nowState == VrPipBoyState::Closed)
        m_loggedSelectClose = false;

      vrPipBoyGlassSetClosingQuiet(heldWay && (m_hhCloseAsked || m_pipBoyControl.closing()));
      // 12/11 (user: "the screen keeps turning off and on"): on the wrist too, the opening flicker skipped while the glass has an image
      VrPipBoyAnimation::setSkipOpenEffect(heldWay || vrPipBoyGlassHasImage());
    }

    // The back button is pressed on the next frame and released on the
    // one after, and the game sees each change on its following update
    if (m_closePipBoy)
      m_pipBoyBackFrames = PipBoyBackReleaseFrames;
    else if (m_pipBoyBackFrames && gaze.state == VrPipBoyState::Closed)
      m_pipBoyBackFrames -= 1;

    m_pipBoyControl.blockGameOpen(m_pipBoyBackFrames != 0);

    // The Pip-Boy grows while it opens and is open, and goes back to its
    // size once the player looks away and it closes
    // 12/11 (user, again: "the Pip-Boy still PULLS toward me when I look at it; look at MODWVR"; the log: "grows while it is open,
    // up to 1.25 times", scaled about the forearm's axis its screen went out towards the eyes at every open): MODWVR's never
    // changes size; the player's size (VR menu) is its size open AND closed, nothing grows at the open. The old growth only
    // with d3d9.vrPipBoyOpenPresent = True
    bool grown = !vrPipBoyOpenPresent() || gaze.state == VrPipBoyState::Open
      || (gaze.state == VrPipBoyState::Changing && m_pipBoyGaze.isLooking());

    // 12/11 (user: the Pip-Boy 2500 "with no delay or animations"): held, at its size at once (no growing nor shrinking)
    m_weaponHand->setPipBoyScale(m_pipBoyGrowth.update(grown, m_pipBoyScale, dt, heldWay));
  }


  bool VrStereoRenderer::isRightHandAtPipBoy(
    const VrInputState&         input,
          VrGameStateKind       state) {
    if (!m_pipBoyGazeAvailable || state != VrGameStateKind::InGame
     || m_pipBoyControl.state() != VrPipBoyState::Closed)
      return false;

    const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    const VrVector3* offset = m_weaponHand->pipBoyScreen();

    // With both hands on the weapon, the right hand is close to the left
    // one and a squeeze of its grip does not reach for the light
    bool gripped = input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip);

    return left.isActive && right.isActive && offset && !gripped
        && vrIsHandAtPipBoy(right, vrComputeControllerPoint(left, *offset));
  }


  void VrStereoRenderer::updatePipBoyHandInput(const VrInputState& input, bool open, float dt) {
    // 12/11 (user: "walking, the Pip-Boy must not take my input; only when my right hand is close, within 15 cm"): the Pip-Boy open on the
    // wrist, the right grip within VrPipBoyInputNear of its screen (back out past VrPipBoyInputFar) gives it the sticks and buttons; away, the
    // left stick walks (VrControls::setPipBoyHandAway). Not for the screen in front of the player (lasers) nor BT's console
    bool gate = open && vrPipBoyHandInput() && m_pipBoyGazeAvailable && m_weaponHand && !vrPipBoyInFront() && !m_pipFrontShown && !m_titanPipOnConsole
      && !vrPvpHandLost(1);
    float dist = -1.0f;

    if (gate) {
      const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
      const VrVector3* offset = m_weaponHand->pipBoyScreen();

      if (left.isActive && right.isActive && offset) {
        dist = vrLength(right.gripPose.position - vrComputeControllerPoint(left, *offset));
        m_pipHandNear = m_pipHandNear ? dist < VrPipBoyInputFar : dist <= VrPipBoyInputNear;
      }
    } else {
      m_pipHandNear = false;
    }

    bool away = gate && !m_pipHandNear;

    // One line per change (the opening counts: the state starts unknown)
    static int said = 0;
    int now = !gate ? 0 : m_pipHandNear ? 1 : 2;

    if (now != said && now != 0) {
      std::string cm = dist >= 0.0f ? str::format(int(dist * 100.0f), " cm") : std::string("hand not tracked");
      Logger::info(now == 1 ? str::format("VR: Pip-Boy input: right hand near (", cm, ") - the Pip-Boy takes the controls")
                            : str::format("VR: Pip-Boy input: right hand away (", cm, ") - the controls walk"));
    }

    said = now;
    m_pipHandAway = away;
    m_controls.setPipBoyHandAway(away);

    // Every 5 s while it is open: the frames the player really moved (the game's position), against what the stick asked
    if (!open) {
      m_pipInputLog = 0.0f;
      m_pipWalkAsked = m_pipWalkMoved = m_pipWalkFrames = 0;
      m_pipWalkHas = false;
      return;
    }

    VrVector3 at = { };
    bool hasAt = false;

    if (VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t))) {
      auto object = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

      if (object && VrGameMemory::readable(reinterpret_cast<uintptr_t>(object) + VrGame::RefLocation, sizeof(VrVector3))) {
        at = *reinterpret_cast<const VrVector3*>(object + VrGame::RefLocation);
        hasAt = true;
      }
    }

    m_pipWalkFrames++;

    if (std::max(std::abs(input.actions.move.x), std::abs(input.actions.move.y)) > 0.3f)
      m_pipWalkAsked++;

    if (hasAt && m_pipWalkHas && dt > 1e-4f) {
      float step = std::sqrt((at.x - m_pipWalkLast.x) * (at.x - m_pipWalkLast.x) + (at.y - m_pipWalkLast.y) * (at.y - m_pipWalkLast.y));

      if (step < 3.0f * VrGameUnitsPerMetre && step / VrGameUnitsPerMetre / dt > 0.15f)
        m_pipWalkMoved++;
    }

    m_pipWalkLast = at;
    m_pipWalkHas  = hasAt;
    m_pipInputLog += dt;

    if (m_pipInputLog >= 5.0f) {
      Logger::info(str::format("VR: Pip-Boy: walking while open: ", m_pipWalkMoved, " frames moved (of ", m_pipWalkFrames, " frames open, the left stick asked in ",
        m_pipWalkAsked, "; controls ", !gate ? "always" : m_pipHandNear ? "to the Pip-Boy" : "walk", m_pipWalkAsked > 10 && m_pipWalkMoved == 0 ? "; the stick asked and the player did not move: the game blocks walking here" : "", ")"));
      m_pipInputLog = 0.0f;
      m_pipWalkAsked = m_pipWalkMoved = m_pipWalkFrames = 0;
    }
  }


  void VrStereoRenderer::updatePipBoyAdjust(
          VrInputState&         input,
          VrGameStateKind       state) {
    // 12/11 (user, the Pip-Boy 2500 awkward on the wrist: "a way to turn it and leave it where I want on the hand"): the
    // editor on, the right grip pressed within reach of the closed Pip-Boy's screen takes it (it follows the right hand
    // on the left forearm), let go it is saved for that model; A within reach (or holding it) puts its own place back
    bool on   = m_weaponHand && vrPipBoyAdjustEdit() && state == VrGameStateKind::InGame && input.hasActions
             && m_pipBoyControl.state() == VrPipBoyState::Closed && !vrTitanModeActive() && !vrAircraftPiloting();
    bool grab = on && input.actions.isPressed(VrAction::Grab);
    bool a    = on && input.actions.isPressed(VrAction::Activate);
    bool atPip = on && m_weaponHand->pipBoyAdjustNear();
    bool reset = false;

    if (!grab)
      m_pipAdjGrabElsewhere = false;
    else if (!m_pipAdjGrabWas && !atPip)
      m_pipAdjGrabElsewhere = true;

    if (!m_pipAdjHolding && grab && !m_pipAdjGrabWas && atPip) {
      m_pipAdjHolding = true;
      m_backend.applyHaptic(VrHand::Right, 0.6f, 30'000'000);
      Logger::info("VR: Pip-Boy editor: the right grip takes the Pip-Boy");
    } else if (m_pipAdjHolding && !grab) {
      m_pipAdjHolding = false;

      if (on)
        m_backend.applyHaptic(VrHand::Right, 0.35f, 20'000'000);

      Logger::info(on ? "VR: Pip-Boy editor: the right grip lets the Pip-Boy go"
                      : "VR: Pip-Boy editor: the Pip-Boy let go (the editor off, or not in the game with the Pip-Boy closed)");
    }

    // 12/11 (user: "adjust the grip of his fingers too"): a held Pip-Boy in the left hand: A at it (not dragging it)
    // picks the next finger of the hand holding it, B puts its natural hold back, the right stick curls; A while
    // dragging it puts its own place back
    bool heldEdit = on && m_hhInHand && m_weaponHand->pipBoyHandheld();
    bool b = on && input.actions.isPressed(VrAction::Jump);
    bool next = false;

    if (a && !m_pipAdjAWas && (atPip || m_pipAdjHolding)) {
      if (heldEdit && !m_pipAdjHolding) {
        next = true;
        m_backend.applyHaptic(VrHand::Right, 0.4f, 20'000'000);
      } else {
        reset = true;
        m_backend.applyHaptic(VrHand::Right, 0.8f, 50'000'000);
        Logger::info("VR: Pip-Boy editor: A at the Pip-Boy puts this model's own place back");
      }
    }

    bool fingersReset = heldEdit && atPip && !m_pipAdjHolding && b && !m_pipAdjBWas;

    if (fingersReset)
      m_backend.applyHaptic(VrHand::Right, 0.8f, 50'000'000);

    m_pipAdjGrabWas = grab;
    m_pipAdjAWas    = a;
    m_pipAdjBWas    = b;

    if (m_weaponHand)
      m_weaponHand->setPipBoyAdjustInput(m_pipAdjHolding, reset);

    bool taken = on && (m_pipAdjHolding || (atPip && !m_pipAdjGrabElsewhere));

    if (taken != m_pipAdjTaken && on)
      Logger::info(taken ? "VR: Pip-Boy editor: the right hand at the Pip-Boy, its grip and A kept from the game"
                         : "VR: Pip-Boy editor: the right hand away from the Pip-Boy, its grip and A the game's again");

    m_pipAdjTaken = taken;

    if (taken) {
      input.actions.setPressed(VrAction::Grab, false);
      input.actions.setPressed(VrAction::Activate, false);
    }

    // The fingers edited once the frame's time is known (updatePipBoyHandheld); the stick and B kept from the game
    m_pipFingerEdit  = heldEdit && taken && !m_pipAdjHolding;
    m_pipFingerNext  = m_pipFingerNext || (next && heldEdit);
    m_pipFingerReset = m_pipFingerReset || fingersReset;
    m_pipFingerStick = m_pipFingerEdit ? input.actions.turn.y : 0.0f;

    if (m_pipFingerEdit) {
      input.actions.turn.y = 0.0f;
      input.actions.setPressed(VrAction::Jump, false);
    }
  }


  // 12/11 (user: "as it is not on the arm, it should be pulled from about the waist"): where a held Pip-Boy waits, as a
  // left hand hanging there holds it: aside of the body's middle, ahead of the eyes, under them (m); the left grip within
  // this of it takes it; let go this long it goes back (the grip's action changes as the Pip-Boy opens: a frame or two
  // without it); the body's heading at most this far from the head's (radians)
  constexpr float HeldHipSide  = 0.18f;
  constexpr float HeldHipAhead = 0.05f;
  constexpr float HeldHipDown  = 0.68f;
  constexpr float HeldHipReach = 0.14f;
  constexpr float HeldLetGo    = 0.15f;
  constexpr float HeldBodyLag  = 0.6f;


  void VrStereoRenderer::updatePipBoyHandheld(
          VrInputState&         input,
          VrGameStateKind       state,
          float                 dt) {
    const VrControllerState& left = input.controllers[uint32_t(VrHand::Left)];
    bool handheld = m_weaponHand && m_weaponHand->pipBoyHandheld() && !vrTitanModeActive() && !vrAircraftPiloting()
                 && input.isHeadTracked;
    bool menu = state != VrGameStateKind::InGame;
    // The left grip: the game's action, the menu's (previous page) while the Pip-Boy is open
    bool held = input.hasActions && (input.actions.isPressed(VrAction::TwoHandGrip)
      || (menu && input.actions.isPressed(VrAction::MenuPrevious)));

    if (handheld != m_hhActive) {
      Logger::info(handheld ? "VR: Pip-Boy (held): the Pip-Boy worn is held: on the left hip, the left grip there takes it into the hand, let go it goes back; brought up to the face it opens"
                            : str::format("VR: Pip-Boy (held): not in use (", !m_weaponHand || !m_weaponHand->pipBoyHandheld() ? "the Pip-Boy worn is on the wrist"
                                : !input.isHeadTracked ? "the head not tracked" : "piloting", ")"));
      m_hhActive = handheld;

      if (!handheld)
        m_hhInHand = false;
    }

    if (!handheld) {
      m_hhHasHip  = false;
      m_hhGripWas = held;
      m_hhLetGo   = 0.0f;
      // 13/11: the wrist Pip-Boy (or none held): no place of a held one to move
      m_hhHold    = VrSlotHold();
      m_pipFingerNext  = false;
      m_pipFingerReset = false;
      return;
    }

    // 12/11: the Pip-Boy editor's fingers of the hand holding it (saved as the stick is let go)
    if (m_hhInHand)
      m_weaponHand->editPipBoyFingers(m_pipFingerNext, m_pipFingerReset, m_pipFingerEdit ? m_pipFingerStick : 0.0f, dt);

    m_pipFingerNext  = false;
    m_pipFingerReset = false;

    // The body's heading: the head's, level (looking down, its up is ahead), lagging behind it at most HeldBodyLag
    auto wrap = [] (float a) {
      while (a > 3.14159265f)
        a -= 6.2831853f;

      while (a < -3.14159265f)
        a += 6.2831853f;

      return a;
    };

    VrVector3 f = vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    VrVector3 u = vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
    float k  = f.y < 0.0f ? 1.0f : -1.0f;
    float hx = f.x + k * u.x, hz = f.z + k * u.z;

    if (!std::isfinite(hx) || !std::isfinite(hz) || hx * hx + hz * hz < 1e-8f) {
      hx = f.x;
      hz = f.z;
    }

    float head = hx * hx + hz * hz > 1e-8f ? std::atan2(-hx, -hz) : m_hhBodyYaw;

    if (!m_hhYawSet || input.recentred) {
      m_hhBodyYaw = head;
      m_hhYawSet  = true;
    }

    float d = wrap(head - m_hhBodyYaw);

    if (std::fabs(d) > HeldBodyLag)
      m_hhBodyYaw = wrap(head - std::copysign(HeldBodyLag, d));

    VrVector3 bf = { -std::sin(m_hhBodyYaw), 0.0f, -std::cos(m_hhBodyYaw) };
    VrVector3 br = {  std::cos(m_hhBodyYaw), 0.0f, -std::sin(m_hhBodyYaw) };

    // A left controller hanging there: pointing down, its top ahead
    m_hhHip.position    = input.headPose.position + bf * HeldHipAhead - br * HeldHipSide + VrVector3 { 0.0f, -HeldHipDown, 0.0f };

    // 13/11 (user: the held Pip-Boy's place on the body moved as MODWVR 1.1.4's points, VrBodySlot, with
    // permission): FNVVR's place moved by the player's offset (forward, right, up on the body's heading; zero unless moved)
    VrVector3 hipDefault = m_hhHip.position;
    {
      VrVector3 o = vrBodySlotSettings().pipBoy ? vrBodySlotOffset(VrBodySlot::PipBoyHeld) : VrVector3 { };
      m_hhHip.position = hipDefault + bf * o.x + br * o.y + VrVector3 { 0.0f, o.z, 0.0f };
    }

    m_hhHip.orientation = vrQuaternionFromAxisAngle(VrVector3 { 0.0f, 1.0f, 0.0f }, m_hhBodyYaw)
                        * vrQuaternionFromAxisAngle(VrVector3 { 1.0f, 0.0f, 0.0f }, -1.5707963f);
    m_hhHasHip = true;

    float apart = left.isActive ? vrLength(left.gripPose.position - m_hhHip.position) : 1e9f;
    bool rise = held && !m_hhGripWas;
    m_hhGripWas = held;
    bool took = false;
    // 14/11: the held Pip-Boy's place is resizable (the other hand's grip while it is carried): its radius is the real reach of the take
    const float heldReach = vrBodySlotRadius(VrBodySlot::PipBoyHeld, HeldHipReach);

    if (!m_hhInHand) {
      if (rise && !menu && left.isActive && apart <= heldReach) {
        m_hhInHand = true;
        m_hhLetGo  = 0.0f;
        took = true;
        m_backend.applyHaptic(VrHand::Left, 0.5f, 40'000'000);
        Logger::info(str::format("VR: Pip-Boy (held): taken from the left hip by the left grip (the hand ", int(apart * 100.0f),
          " cm from it), now in the left hand"));
      }
    } else if (held) {
      m_hhLetGo = 0.0f;
    } else if ((m_hhLetGo += dt) >= HeldLetGo) {
      m_hhInHand = false;
      m_hhLetGo  = 0.0f;
      m_backend.applyHaptic(VrHand::Left, 0.3f, 25'000'000);
      Logger::info(str::format("VR: Pip-Boy (held): the left grip let go (the hand ", int(apart * 100.0f), " cm from the hip): back on the left hip",
        state == VrGameStateKind::PipBoy ? ", the Pip-Boy open (it closes, no longer in the hand)" : ""));
    }

    // 13/11: MODWVR 1.1.4's hold-3-s move (VrBodySlot): the Pip-Boy taken from its place by
    // the left grip and held there 3 s (no more than HeldHipReach off; pulse 1.0 for 0.25 s): it is put back (it does not
    // stay in the hand, nor open), its place follows the hand; the grip let go (pulse 0.6 for 0.08 s): its place is there,
    // saved ([SavedPipBoyHeld]). The grip stays the move's (not the holster's draw) until let go.
    bool hhMoving = false;
    VrVector3 hhHand = left.gripPose.position;

    if (vrBodySlotSettings().pipBoy && !menu && left.isActive && !vrGripEdit()) {
      int32_t before = m_hhHold.slot;
      float timed = m_hhHold.timer;
      VrSlotHoldEvent event = vrSlotHoldStep(m_hhHold, rise, held, took ? int32_t(VrBodySlot::PipBoyHeld) : -1, apart, heldReach, dt);

      if (event == VrSlotHoldEvent::Armed) {
        m_backend.applyHaptic(VrHand::Left, 1.0f, 250'000'000);

        if (m_hhInHand) {
          m_hhInHand = false;
          m_hhLetGo  = 0.0f;
          Logger::info("VR: Body slots: the held Pip-Boy put back on its place while that place is moved (not opened)");
        }
      } else if (event == VrSlotHoldEvent::Placed) {
        VrVector3 dv = hhHand - hipDefault;
        vrSetBodySlotOffset(VrBodySlot::PipBoyHeld, { vrDot(dv, bf), vrDot(dv, br), dv.y }, "left");
        m_hhHold = VrSlotHold();
        m_backend.applyHaptic(VrHand::Left, 0.6f, 80'000'000);
        m_hhHip.position = hhHand;
      }

      // A quick take and let go (the Pip-Boy's everyday use) is not logged as a move cancelled
      if (m_hhHold.slot >= 0 || (before >= 0 && (event != VrSlotHoldEvent::Cancelled || timed >= 0.5f)))
        vrLogSlotHold(event, VrBodySlot::PipBoyHeld, "left");

      hhMoving = m_hhHold.armed;

      // 14/11: carried, the right grip resizes the place (vr_body_slots.h)
      {
        const VrControllerState& rightHand = input.controllers[uint32_t(VrHand::Right)];
        bool rHeld = input.hasActions && input.actions.isPressed(VrAction::Grab) && rightHand.isActive;
        VrSlotResizeEvent re = vrSlotResizeStep(m_hhResize, VrBodySlot::PipBoyHeld, HeldHipReach, hhMoving && held, rHeld, rHeld && !m_hhRightGripWas,
          rightHand.isActive ? vrLength(rightHand.gripPose.position - hhHand) : 0.0f);
        m_hhRightGripWas = rHeld;

        if (re == VrSlotResizeEvent::Started)
          m_backend.applyHaptic(VrHand::Right, 0.5f, 50'000'000);
        else if (re == VrSlotResizeEvent::Tick)
          m_backend.applyHaptic(VrHand::Right, 0.25f, 15'000'000);
      }
    } else {
      m_hhHold = VrSlotHold();
    }

    vrSetSlotBall(VrBodySlot::PipBoyHeld, trackingPointInGame(hhMoving ? hhHand : m_hhHip.position),
      vrBodySlotRadius(VrBodySlot::PipBoyHeld, HeldHipReach) * VrGameUnitsPerMetre, hhMoving);

    // Held (or taken now), the left grip is the Pip-Boy's: not the weapon's support, a grab, a holster's draw, nor the
    // menu's previous page; 13/11: nor while its place is timed or moved
    if (m_hhInHand || took || m_hhHold.slot >= 0) {
      input.actions.setPressed(VrAction::TwoHandGrip, false);
      input.actions.setPressed(VrAction::MenuPrevious, false);
    }

    // Each second the free left hand is near the hip, how far (the tuning of the place)
    m_hhDiagWait -= dt;

    if (!m_hhInHand && !menu && apart < 0.35f && m_hhDiagWait <= 0.0f && m_hhDiagLogs < 60) {
      m_hhDiagWait = 1.0f;
      m_hhDiagLogs++;
      VrVector3 off = left.gripPose.position - m_hhHip.position;
      Logger::info(str::format("VR: Pip-Boy (held) diag: the left hand ", int(apart * 100.0f), " cm from the hip's place (takes within ",
        int(HeldHipReach * 100.0f), "): ", int(vrDot(off, bf) * 100.0f), " cm ahead, ", int(-vrDot(off, br) * 100.0f), " cm out, ",
        int(off.y * 100.0f), " cm up of it; the hip ", int((input.headPose.position.y - m_hhHip.position.y) * 100.0f),
        " cm under the eyes; the grip ", held ? "pressed" : "open"));
    }
  }


  void VrStereoRenderer::updateHandPick(
    const VrInputState&         input,
          VrGameStateKind       state) {
    if (!m_handPick)
      return;

    // The game picks after this frame is drawn, from the same camera
    std::array<VrHandRay, VrHandCount> rays;
    std::array<const VrHandRay*, VrHandCount> tracked = { };

    for (uint32_t i = 0; i < VrHandCount; i++) {
      const VrControllerState& controller = input.controllers[i];

      if (state != VrGameStateKind::InGame || !m_hasReference || !controller.isActive)
        continue;

      VrGameCameraPose aim = vrComputeEyeCameraPose(m_gameCameraPose,
        vrComputeEyeInReference(m_reference, controller.aimPose), VrGameUnitsPerMetre);

      rays[i]    = { aim.position, aim.forward };
      tracked[i] = &rays[i];
    }

    m_handPick->setRays(tracked);
  }


  VrGameCameraPose VrStereoRenderer::handInGame(const VrControllerState& controller) const {
    // Points where the controller points, held where the controller is
    // 02/11: on the bullet time's last shot's camera, the hands where the player is, not at the camera
    // 29/11 stage 8 (d3d9.vrWarthogThirdHandsAtSeat): in the Warthog's third-person view the hands about its seat, not the chase camera
    const VrGameCameraPose& camera = m_bulletCinema ? m_ownCameraPose : (m_warthogChaseOn && vrWarthogThirdHandsAtSeat()) ? m_warthogSeatPose : m_gameCameraPose;
    VrGameCameraPose hand = vrComputeEyeCameraPose(camera,
      vrComputeEyeInReference(m_reference, controller.aimPose), VrGameUnitsPerMetre);
    hand.position = vrComputeEyeCameraPose(camera,
      vrComputeEyeInReference(m_reference, controller.gripPose), VrGameUnitsPerMetre).position;

    // 08/12 (camsuave0812): in the 'Presa suave' chase (d3d9.vrRideCameraMode 6) the picture's heading is the camera's, not the seat's:
    // the hand's direction (not its place: the grips and the wheel stay about the seat) turned by the camera's heading minus the car's,
    // so a gun / turret aimed by the hand goes where it points in the picture (in 'Presa' the two headings are the same)
    if (!m_bulletCinema && m_warthogChaseOn && vrWarthogThirdHandsAtSeat() && vrRideSmoothAimRotate(hand.forward)) {
      vrRideSmoothAimRotate(hand.right);
      vrRideSmoothAimRotate(hand.up);
    }

    return hand;
  }


  // 13/11: a point of the tracking space (m) in the game world, as handInGame places a controller
  VrVector3 VrStereoRenderer::trackingPointInGame(const VrVector3& point) const {
    const VrGameCameraPose& camera = m_bulletCinema ? m_ownCameraPose : (m_warthogChaseOn && vrWarthogThirdHandsAtSeat()) ? m_warthogSeatPose : m_gameCameraPose;
    VrPose pose;
    pose.position = point;
    return vrComputeEyeCameraPose(camera, vrComputeEyeInReference(m_reference, pose), VrGameUnitsPerMetre).position;
  }


  void VrStereoRenderer::stimScripts() {
    if (m_stimScripts)
      return;

    m_stimScripts = true;
    m_stimCount = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to rWho.GetItemCount Stimpak\nSetFunctionValue iVal\nEnd\n");
    m_stimUse   = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.EquipItem Stimpak 0 1\nEnd\n");
    Logger::info(str::format("VR: Stimpak: the scripts ", m_stimCount && m_stimUse ? "compiled" : "not compiled (xNVSE's bridge missing?)"));
  }


  void VrStereoRenderer::updateStimGrips(VrInputState& input, VrGameStateKind state) {
    // 08/11 (user: the Stimpak at the neck; fnv-re/modwvr-exato-estimulante.md). The neck on the head's heading, from the
    // eyes (m): this far ahead (behind), this far under, this big
    constexpr float    NeckForward = -0.04f;
    constexpr float    NeckBelow   = 0.18f;
    // 08/11 (the log: a hand reaching the neck 16 cm from this point, the shoulder's holster drew the weapon): 18 cm for the
    // 12 read elsewhere; the shoulder holster's middle stays 26 cm off
    constexpr float    NeckRadiusDefault = 0.18f;
    constexpr uint32_t LogMax      = 40;
    // 14/11: resizable (the other hand's grip while it is carried), the real reach of the stab's zone too
    const float        NeckRadius  = vrBodySlotReach(VrBodySlot::Neck, NeckRadiusDefault);
    const bool         gripsNow[2] = { input.hasActions && input.actions.isPressed(VrAction::TwoHandGrip), input.hasActions && input.actions.isPressed(VrAction::Grab) };
    const bool         gripsWas[2] = { m_stimGripWas[0], m_stimGripWas[1] };

    const VrHand   hands[2]    = { VrHand::Left, VrHand::Right };
    const VrAction grips[2]    = { VrAction::TwoHandGrip, VrAction::Grab };
    const VrAction triggers[2] = { VrAction::Magazine, VrAction::Attack };

    uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    bool thirdPerson = pc && *reinterpret_cast<const uint8_t*>(pc + VrGame::PlayerThirdPerson);
    bool menus = (m_quickMenu && m_quickMenu->isOpen()) || (m_quickWheel && m_quickWheel->isOpen());
    bool able = state == VrGameStateKind::InGame && input.hasActions && input.isHeadTracked && m_hasReference && pc
      && !thirdPerson && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) == 0
      && !menus && !vrTitanModeActive() && !vrAircraftPiloting() && !vrCreatureRiding() && !vrCreatureRideOwnsGrips();

    if (m_stimHand >= 0 && (!able || !input.controllers[uint32_t(hands[m_stimHand])].isActive)) {
      m_stimHand = -1;

      if (m_stimLogs++ < LogMax)
        Logger::info("VR: Stimpak: put back (a menu, V.A.T.S., third person or a load), nothing used");
    }

    VrVector3 forward = vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    forward.y = 0.0f;
    float flat = vrLength(forward);
    forward = flat > 1e-4f ? forward * (1.0f / flat) : VrVector3 { 0.0f, 0.0f, -1.0f };
    VrVector3 neck = input.headPose.position + forward * NeckForward - VrVector3 { 0.0f, NeckBelow, 0.0f };

    // 13/11 (user: MODWVR 1.1.4's adjustable stim, SavedNeck 0x103D9370 / 0x103D9C10): FNVVR's
    // neck moved by the player's offset (forward, right, up on the head's heading; zero unless moved)
    VrVector3 neckRight   = { -forward.z, 0.0f, forward.x };
    VrVector3 neckDefault = neck;
    {
      VrVector3 o = vrBodySlotOffset(VrBodySlot::Neck);
      neck = neck + forward * o.x + neckRight * o.y + VrVector3 { 0.0f, o.z, 0.0f };
    }

    // 18/11 (user: the stim slot in the holsters' standard): on its bone once it has a [FnvvrBodySlots] record (vr_holsters8.h: bone x offset in body metres, the holsters'
    // frame, eased 0.25 s); FNVVR's place above until then and whenever the body is not drawn. Only where it sits: the stab below is unchanged
    {
      VrVector3 onBone;

      if (vrHolsters8ExtraPlace(0, input.headPose.position, onBone))
        neck = onBone;

      vrHolsters8ExtraReport(0, neck, input.headPose.position, vrBodySlotRadius(VrBodySlot::Neck, NeckRadiusDefault), vrBodySlotOn(VrBodySlot::Neck));
    }

    static auto neckTick = std::chrono::steady_clock::now();
    auto neckNow = std::chrono::steady_clock::now();
    float neckDt = std::min(std::chrono::duration<float>(neckNow - neckTick).count(), 0.1f);
    neckTick = neckNow;
    bool neckMoving = false;
    VrVector3 neckShown = neck;

    bool drawn      = !(m_weaponDrawn && m_weaponDrawn->playerHolstered());
    bool weaponLeft = m_modwvrHolster.weaponLeft();

    for (uint32_t i = 0; i < 2; i++) {
      const VrControllerState& controller = input.controllers[uint32_t(hands[i])];
      bool grip = input.hasActions && input.actions.isPressed(grips[i]);
      m_stimTrigger[i] = input.hasActions && input.actions.isPressed(triggers[i]);

      if (!grip) {
        m_stimTaken[i] = false;

        if (m_stimHand == int32_t(i)) {
          m_stimHand = -1;

          if (m_stimLogs++ < LogMax)
            Logger::info("VR: Stimpak: the grip let go, back at the neck, nothing used");
        }
      }

      // A hand not holding the weapon nor working it
      bool free = i == 0
        ? !(drawn && weaponLeft)
          && !(m_manualReload && m_manualReload->leftHandBusy()) && !(m_handThrow && m_handThrow->leftHandBusy())
        : !(drawn && !weaponLeft) && !m_rightHandAtPipBoy;

      // 14/11 (Filthy Casual TTR: a selected Stimpak keeps the native trigger-and-body stab): a Stimpak pulled out of a numbered
      // holster (vr_holsters8 -> vr_filthy_snacks) is taken by this stab as if at the neck; once per pull
      static bool fromHolsterTried[2] = { };
      bool fromHolster = grip && m_stimHand < 0 && able && controller.isActive && vrFilthySnacksStimWanted(i);

      if (!vrFilthySnacksStimWanted(i))
        fromHolsterTried[i] = false;

      if (fromHolster && fromHolsterTried[i])
        fromHolster = false;

      if ((grip && !m_stimGripWas[i] && m_stimHand < 0 && able && controller.isActive && free && !m_climbHand[i]
       && vrLength(controller.gripPose.position - neck) <= NeckRadius) || fromHolster) {
        fromHolsterTried[i] = fromHolsterTried[i] || fromHolster;

        if (fromHolster && m_stimLogs++ < LogMax)
          Logger::info(str::format("VR: Stimpak: pulled out of a numbered holster by the ", i ? "right" : "left", " hand: the stab takes it"));

        m_stimTaken[i] = true;
        stimScripts();

        double count = 0.0;

        if (m_stimCount && vrNvseNumber(m_stimCount, reinterpret_cast<void*>(pc), count) && count >= 1.0) {
          m_stimHand         = int32_t(i);
          m_stimArmed        = false;
          m_stimAway         = false;
          m_stimWasIn        = true;
          m_stimFar          = 0.0f;
          m_stimHistoryCount = 0;
          m_backend.applyHaptic(hands[i], 0.35f, 40'000'000);

          if (m_stimLogs++ < LogMax)
            Logger::info(str::format("VR: Stimpak: the ", i ? "right" : "left", " hand took one at the neck (", int(count), " in the inventory)"));
        } else {
          m_backend.applyHaptic(hands[i], 0.15f, 30'000'000);

          if (m_stimLogs++ < LogMax)
            Logger::info("VR: Stimpak: reached for at the neck, none in the inventory");
        }
      }

      // 13/11 (user: MODWVR 1.1.4's "adjustment points for the stims, the hold 3 s sequence"):
      // the grip pressed at the neck and held there 3 s (pulse 1.0, 0.25 s; the stim put back, nothing used), carried
      // and let go (pulse 0.6, 0.08 s): the neck's circle is where the hand let go, saved (SavedNeck)
      if (able && controller.isActive && !vrGripEdit()) {
        bool rise = grip && !m_stimGripWas[i];
        VrVector3 hand = controller.gripPose.position;
        float d = vrLength(hand - neck);
        VrSlotHold& hold = m_neckHold[i];
        int32_t before = hold.slot;
        bool canStart = d <= NeckRadius && free && !m_climbHand[i] && m_neckHold[i ^ 1].slot < 0;
        VrSlotHoldEvent event = vrSlotHoldStep(hold, rise, grip, canStart ? int32_t(VrBodySlot::Neck) : -1, d, NeckRadius, neckDt);
        const char* name = i ? "right" : "left";

        if (event == VrSlotHoldEvent::Armed) {
          m_backend.applyHaptic(hands[i], 1.0f, 250'000'000);

          if (m_stimHand == int32_t(i)) {
            m_stimHand = -1;

            if (m_stimLogs++ < LogMax)
              Logger::info("VR: Stimpak: put back, the circle at the neck is being moved (nothing used)");
          }
        } else if (event == VrSlotHoldEvent::Placed) {
          VrVector3 dv = hand - neckDefault;
          vrSetBodySlotOffset(VrBodySlot::Neck, { vrDot(dv, forward), vrDot(dv, neckRight), dv.y }, name);
          // 18/11: and bound to the nearest torso / leg bone there, as a holster let go (saved in holsters8.ini)
          vrHolsters8ExtraDrop(0, hand, input.headPose.position, name);
          hold = VrSlotHold();
          m_backend.applyHaptic(hands[i], 0.6f, 80'000'000);
        }

        if (hold.slot >= 0 || before >= 0)
          vrLogSlotHold(event, VrBodySlot::Neck, name);

        // 14/11: carried, the other hand's grip resizes the circle (vr_body_slots.h)
        {
          uint32_t o = i ^ 1;
          VrSlotResizeEvent re = vrSlotResizeStep(m_neckResize[i], VrBodySlot::Neck, NeckRadiusDefault, hold.armed && grip, gripsNow[o], gripsNow[o] && !gripsWas[o],
            vrLength(input.controllers[uint32_t(hands[o])].gripPose.position - hand));

          if (re == VrSlotResizeEvent::Started)
            m_backend.applyHaptic(hands[o], 0.5f, 50'000'000);
          else if (re == VrSlotResizeEvent::Tick)
            m_backend.applyHaptic(hands[o], 0.25f, 15'000'000);
        }

        // The grip is this move's while it times or carries: not the game's
        if (hold.slot >= 0)
          m_stimTaken[i] = true;

        if (hold.armed) {
          neckMoving = true;
          neckShown  = hand;
        }
      } else {
        m_neckHold[i] = VrSlotHold();
      }

      m_stimGripWas[i] = grip;

      if (m_stimTaken[i]) {
        input.actions.setPressed(grips[i], false);
        input.actions.setPressed(triggers[i], false);
      }
    }

    // 13/11: MODWVR's purple ball at the neck (shown with the others while a place is moved)
    if (able)
      vrSetSlotBall(VrBodySlot::Neck, trackingPointInGame(neckShown), vrBodySlotReach(VrBodySlot::Neck, NeckRadiusDefault) * VrGameUnitsPerMetre, neckMoving);
  }


  void VrStereoRenderer::updateCreatureRide(VrInputState& input, VrGameStateKind state) {
    // 14/11: Filthy Casual TTR's "Ride the wild side" (nikamigaming-create, MIT; vr_creature_ride.cpp): its tick runs on the main loop,
    // here the hands, grips, sticks and B it reads (MODWVR's in FC), and what it takes from the game
    VrRideInput in;
    in.live = state == VrGameStateKind::InGame && input.hasActions && input.isHeadTracked && m_hasReference
      && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) == 0 && !vrTitanModeActive() && !vrAircraftPiloting();
    // 18/11 (user: both hands on a creature's back, nothing): m_weaponDrawn->playerHolstered() is the older holster's "the player put it away"; with MODWVR's holsters the weapon is put away
    // by the holster and it is never true: the ride saw a weapon out always. The game's own weapon-out state is the rule (as the holsters' and the quick draw's)
    // 18/11 (user, nothing equipped: "weapon out 1" in the ride's diagnostic): the game's want-drawn flag is set for the fists too (and with nothing equipped); a weapon is out only when a real weapon (animation
    // type 1 or more: not the fists, not none) is equipped and drawn, and, with MODWVR's holsters, shown in a hand (the holster keeps the game's flag set while the gun is in it)
    {
      int32_t type = -1;
      const uint8_t* equipped = VrWeaponDrawn::equippedWeapon(type);
      bool out = VrWeaponDrawn::weaponOut() && equipped && type >= 1;

      if (out && vrModwvrHolsterEnabled() && !m_modwvrHolster.visible())
        out = false;

      in.weaponOut = out;
      in.weaponType = type;
      in.weaponForm = equipped ? *reinterpret_cast<const uint32_t*>(equipped + VrGame::FormId) : 0;
    }

    for (uint32_t h = 0; h < 2; h++) {
      const VrControllerState& c = input.controllers[h];
      in.tracked[h] = in.live && c.isActive && !vrPvpHandLost(h);

      if (in.tracked[h])
        in.hand[h] = handInGame(c).position;

      in.grip[h] = m_snackRawGrip[h];
      in.npcHold[h] = vrNpcTouchHolds(h);
      in.busy[h] = (m_physicsGrab && m_physicsGrab->holds(VrHand(h))) || m_holsters8.takesGrip(h);
    }

    if (input.hasActions) {
      in.stickY = input.actions.move.y;
      in.stickX = input.actions.turn.x;
      in.b      = input.actions.isPressed(VrAction::Jump);
    }

    vrCreatureRideInput(in);

    // 29/11 stage 5 (vr_warthog_diag; d3d9.vrWarthogWheelHands / vrWarthogTurretHands): the Warthog's wheel and gun held by the grips
    {
      static auto was = std::chrono::steady_clock::now();
      auto now = std::chrono::steady_clock::now();
      float step = std::clamp(std::chrono::duration<float>(now - was).count(), 0.0f, 0.1f);
      was = now;
      VrWarthogHandsInput wh;
      wh.live = state == VrGameStateKind::InGame && input.hasActions && m_hasReference;

      for (uint32_t h = 0; h < 2; h++) {
        const VrControllerState& c = input.controllers[h];
        wh.tracked[h] = wh.live && c.isActive;

        if (wh.tracked[h]) {
          VrGameCameraPose p = handInGame(c);
          wh.hand[h] = p.position;
          wh.aim[h]  = p.forward;
        }

        wh.grip[h] = m_snackRawGrip[h];
        wh.stick   = input.hasActions ? input.actions.turn : VrVector2 { };
      }

      bool takeGrips = false, takeTurn = false;
      vrWarthogHands(wh, step, takeGrips, takeTurn);

      if (takeGrips && input.hasActions) {
        input.actions.setPressed(VrAction::Grab, false);
        input.actions.setPressed(VrAction::TwoHandGrip, false);
      }

      if (takeTurn && input.hasActions)
        input.actions.turn = VrVector2 { };
    }

    // Mount ready or riding: the grips are the ride's (FC: vehicleOwns ... rideMountReady); riding, B and the sticks too
    if (input.hasActions && vrCreatureRideOwnsGrips()) {
      input.actions.setPressed(VrAction::Grab, false);
      input.actions.setPressed(VrAction::TwoHandGrip, false);

      if (vrCreatureRiding()) {
        input.actions.setPressed(VrAction::Jump, false);
        input.actions.move = VrVector2 { };
        input.actions.turn = VrVector2 { };
      }
    }

    std::string text;
    float pulse = 0.0f;

    if (vrCreatureRideTakeMessage(text, pulse)) {
      if (!text.empty())
        holsterHudMessage(text);

      if (pulse > 0.0f) {
        m_backend.applyHaptic(VrHand::Left, pulse, 120'000'000);
        m_backend.applyHaptic(VrHand::Right, pulse, 120'000'000);
      }
    }
  }


  void VrStereoRenderer::updateSnacks(const VrInputState& input, VrGameStateKind state) {
    // 14/11: Filthy Casual TTR's "Snacks within reach" and "Empty. Toss. Smash." (nikamigaming-create, MIT; vr_filthy_snacks.cpp)
    uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    bool thirdPerson = pc && *reinterpret_cast<const uint8_t*>(pc + VrGame::PlayerThirdPerson);

    VrSnacksInput in;
    in.active = state == VrGameStateKind::InGame && input.hasActions && input.isHeadTracked && m_hasReference && pc && !thirdPerson
      && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) == 0 && !vrTitanModeActive() && !vrAircraftPiloting();
    in.now = GetTickCount64();

    // FC: the mouth below and slightly forward of the eyes' midpoint (OpenXR: 11 cm down, 4 cm ahead in the head's frame)
    if (in.active) {
      in.mouthKnown = true;
      in.mouth = trackingPointInGame(input.headPose.position + vrRotate(input.headPose.orientation, VrVector3 { 0.0f, -0.11f, -0.04f }));
    }

    for (uint32_t h = 0; h < 2; h++) {
      const VrControllerState& c = input.controllers[h];
      in.tracked[h] = in.active && c.isActive && !vrPvpHandLost(h);

      if (in.tracked[h])
        in.hand[h] = handInGame(c);

      in.grip[h]          = m_snackRawGrip[h];
      in.key[h]           = m_holsterKey[h];
      in.heldRef[h]       = m_physicsGrab ? m_physicsGrab->heldRef(VrHand(h)) : 0;
      in.usedByHolster[h] = m_snackUsed[h];
      m_snackUsed[h]      = false;

      VrHotKeyItem key;
      int32_t slot = vrHolsters8Enabled() ? m_holsters8.itemSlot(h) : -1;

      if (slot >= 0 && vrHolsters8Key(slot, key)) {
        in.pulledSlot[h] = slot;
        in.pulledForm[h] = key.form;
        in.pulledType[h] = key.formType;
        in.pulledName[h] = key.name;
      }
    }

    in.stimHand = m_stimHand;

    VrSnacksOutput out = vrFilthySnacksUpdate(in);

    for (uint32_t h = 0; h < 2; h++) {
      if (out.itemUsed[h])
        m_holsters8.itemUsed(h);

      if (out.pulse[h] > 0.0f)
        m_backend.applyHaptic(VrHand(h), out.pulse[h], 60'000'000);

      m_snackGrip[h] = out.gripForGrab[h];
      m_snackFree[h] = out.freeForGrab[h];
    }

    if (!out.message.empty())
      holsterHudMessage(out.message);
  }


  void VrStereoRenderer::updateStimpak(const VrInputState& input, VrGameStateKind state, float dt) {
    // 08/11 (user: "held it and nothing happened"; the log: into the chest at 0.54 m/s, trigger held, never 15 cm away): softer
    // than the 1 m/s and 15 cm read elsewhere, and a hand slowing down as it reaches the body still counts. Driven in this
    // fast (m/s), the best speed of the last this long (s), each over this long (s), older samples forgotten (s); its point
    // away from the body by this first (m). The needle's point and the other end, from the fist along the hand (m)
    constexpr float    SlamSpeed   = 0.5f;
    constexpr float    SpeedPeak   = 0.15f;
    constexpr float    SpeedWindow = 0.05f;
    constexpr float    StaleAfter  = 0.15f;
    constexpr float    LeaveBody   = 0.05f;
    constexpr float    NeedleDown  = 13.0f / VrGameUnitsPerMetre;
    constexpr float    ArmLength   = 0.26f;
    constexpr float    ArmRadius   = 0.055f;
    constexpr float    HandRadius  = 0.05f;
    constexpr uint32_t LogMax      = 40;

    (void) state;

    m_stimClock += dt;

    if (m_stimHand < 0) {
      m_stimInjecting = false;

      if (m_weaponHand) {
        m_weaponHand->setStimpakPush(0.0f);
        m_weaponHand->setStimpakHand(-1);
      }

      return;
    }

    // 08/11 (user: "it should go into the skin"): used, it stays in the hand a moment, its needle going in, then it is gone
    if (m_stimInjecting) {
      constexpr float InjectIn    = 0.12f;
      constexpr float InjectDepth = 4.0f;
      constexpr float InjectFor   = 0.55f;

      m_stimInjectFor += dt;

      if (m_stimInjectFor >= InjectFor) {
        m_stimHand      = -1;
        m_stimInjecting = false;
      }

      if (m_weaponHand) {
        m_weaponHand->setStimpakPush(m_stimHand >= 0 ? std::min(m_stimInjectFor / InjectIn, 1.0f) * InjectDepth : 0.0f);
        m_weaponHand->setStimpakHand(m_stimHand);
      }

      return;
    }

    const VrHand hands[2] = { VrHand::Left, VrHand::Right };
    VrHand hand = hands[m_stimHand];
    const VrControllerState& held  = input.controllers[uint32_t(hand)];
    const VrControllerState& other = input.controllers[uint32_t(hands[1 - m_stimHand])];

    // The body from the eyes, on the head's heading: x ahead, y right, z up (m)
    VrVector3 forward = vrRotate(input.headPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    forward.y = 0.0f;
    float flat = vrLength(forward);
    forward = flat > 1e-4f ? forward * (1.0f / flat) : VrVector3 { 0.0f, 0.0f, -1.0f };
    VrVector3 sideways { -forward.z, 0.0f, forward.x };

    auto local = [&] (const VrVector3& point) {
      VrVector3 from = point - input.headPose.position;
      return VrVector3 { vrDot(from, forward), vrDot(from, sideways), from.y };
    };

    auto toSegment = [] (const VrVector3& point, const VrVector3& a, const VrVector3& b) {
      VrVector3 along = b - a;
      float     len   = vrDot(along, along);
      float     t     = len > 1e-8f ? std::clamp(vrDot(point - a, along) / len, 0.0f, 1.0f) : 0.0f;
      return vrLength(point - (a + along * t));
    };

    struct Zone {
      const char* name;
      VrVector3   a;
      VrVector3   b;
      float       radius;
    };

    static const Zone zones[] = {
      { "chest, belly or back", {  -0.09f,  0.00f, -0.25f }, { -0.09f,  0.00f, -0.85f }, 0.15f  },
      { "left thigh",           {  -0.07f, -0.10f, -0.85f }, { -0.05f, -0.11f, -1.18f }, 0.09f  },
      { "right thigh",          {  -0.07f,  0.10f, -0.85f }, { -0.05f,  0.11f, -1.18f }, 0.09f  },
      { "left shin",            {  -0.05f, -0.11f, -1.18f }, { -0.08f, -0.11f, -1.55f }, 0.065f },
      { "right shin",           {  -0.05f,  0.11f, -1.18f }, { -0.08f,  0.11f, -1.55f }, 0.065f },
      { "neck",                 {  -0.08f,  0.00f, -0.15f }, { -0.08f,  0.00f, -0.23f }, 0.065f },
    };

    // The other arm where it is drawn (the forearm and the hand; before it is known, back along its controller)
    VrVector3 elbowEnd, wristEnd, fingersEnd;
    bool      hasHandEnd = false;

    if (other.isActive) {
      VrVector3 elbowOff, wristOff, fingersOff;

      if (m_weaponHand && m_weaponHand->stimpakOtherArm(elbowOff, wristOff, fingersOff)) {
        elbowEnd   = local(other.gripPose.position + vrRotate(other.gripPose.orientation, elbowOff));
        wristEnd   = local(other.gripPose.position + vrRotate(other.gripPose.orientation, wristOff));
        fingersEnd = local(other.gripPose.position + vrRotate(other.gripPose.orientation, fingersOff));
        hasHandEnd = true;
      } else {
        wristEnd = local(other.gripPose.position);
        elbowEnd = local(other.gripPose.position + vrRotate(other.gripPose.orientation, VrVector3 { 0.0f, 0.0f, 1.0f }) * ArmLength);
      }
    }

    auto toBody = [&] (const VrVector3& point, const char*& name) {
      float nearest = 1e9f;

      for (const Zone& zone : zones) {
        float d = toSegment(point, zone.a, zone.b) - zone.radius;

        if (d < nearest) {
          nearest = d;
          name    = zone.name;
        }
      }

      if (other.isActive) {
        float d = toSegment(point, wristEnd, elbowEnd) - ArmRadius;

        if (d < nearest) {
          nearest = d;
          name    = "other arm";
        }

        if (hasHandEnd && (d = toSegment(point, wristEnd, fingersEnd) - HandRadius) < nearest) {
          nearest = d;
          name    = "other hand";
        }
      }

      return nearest;
    };

    // Where the model on the hand's bone has them (this before it has been hung)
    VrVector3 tipOffset  = { 0.0f, -NeedleDown, 0.0f };
    VrVector3 backOffset = { };

    if (m_weaponHand)
      m_weaponHand->stimpakPoints(tipOffset, backOffset);

    VrVector3 tip  = local(held.gripPose.position + vrRotate(held.gripPose.orientation, tipOffset));
    VrVector3 back = local(held.gripPose.position + vrRotate(held.gripPose.orientation, backOffset));

    const char* tipZone  = "";
    const char* backZone = "";
    float toTip  = toBody(tip, tipZone);
    float toBack = toBody(back, backZone);
    bool  in     = toTip <= 0.0f || toBack <= 0.0f;

    // Its speed, against the head (walking is not a stab)
    if (m_stimHistoryCount) {
      const VrStimSample& last = m_stimHistory[(m_stimHistoryNext + StimSamples - 1) % StimSamples];

      if (m_stimClock - last.at > StaleAfter)
        m_stimHistoryCount = 0;
    }

    auto speedOf = [&] (bool ofTip) {
      if (!m_stimHistoryCount)
        return 0.0f;

      const VrStimSample* sample = nullptr;

      for (uint32_t i = 1; i <= m_stimHistoryCount; i++) {
        sample = &m_stimHistory[(m_stimHistoryNext + StimSamples - i) % StimSamples];

        if (m_stimClock - sample->at >= SpeedWindow)
          break;
      }

      float age = m_stimClock - sample->at;
      return age > 1e-4f ? vrLength((ofTip ? tip : back) - (ofTip ? sample->tip : sample->back)) / age : 0.0f;
    };

    float tipSpeed  = speedOf(true);
    float backSpeed = speedOf(false);

    auto peakOf = [&] (bool ofTip) {
      float best = ofTip ? tipSpeed : backSpeed;

      for (uint32_t i = 1; i <= m_stimHistoryCount; i++) {
        const VrStimSample& sample = m_stimHistory[(m_stimHistoryNext + StimSamples - i) % StimSamples];

        if (m_stimClock - sample.at > SpeedPeak)
          break;

        best = std::max(best, ofTip ? sample.tipSpeed : sample.backSpeed);
      }

      return best;
    };

    if (m_stimTrigger[m_stimHand] && !m_stimArmed)
      m_backend.applyHaptic(hand, 0.2f, 20'000'000);

    m_stimArmed = m_stimTrigger[m_stimHand];

    m_stimFar = std::max(m_stimFar, toTip);

    if (!m_stimAway && toTip >= LeaveBody)
      m_stimAway = true;

    if (in && !m_stimWasIn) {
      bool  ofTip = toBack >= toTip;
      float speed = peakOf(ofTip);
      const char* zone = ofTip ? tipZone : backZone;

      if (m_stimArmed && m_stimAway && speed >= SlamSpeed) {
        void*  player = *reinterpret_cast<void* const*>(VrGame::Player);
        double count  = 0.0;

        using GetAvIntFn = int (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);
        uintptr_t values = reinterpret_cast<uintptr_t>(player) + VrGame::ActorValueOwnerBase;
        uintptr_t table  = *reinterpret_cast<const uintptr_t*>(values);
        int health = reinterpret_cast<GetAvIntFn>(*reinterpret_cast<const uintptr_t*>(table + VrGame::AvOwnerIntSlot))(values, nullptr, VrGame::AvHealth);
        int whole  = reinterpret_cast<GetAvIntFn>(*reinterpret_cast<const uintptr_t*>(table + VrGame::AvOwnerPermanentIntSlot))(values, nullptr, VrGame::AvHealth);

        if (!(m_stimCount && vrNvseNumber(m_stimCount, player, count) && count >= 1.0)) {
          m_stimHand = -1;
          m_backend.applyHaptic(hand, 0.15f, 30'000'000);

          if (m_stimLogs++ < LogMax)
            Logger::info("VR: Stimpak: none left at the stab, put away");
        } else if (health == whole) {
          // Stays in the hand
          m_backend.applyHaptic(hand, 0.2f, 30'000'000);

          using ShowHudMessageFn = uint32_t (__cdecl*)(const char* text, uint32_t emotion, const char* image, const char* sound, float time, uint32_t instant);
          static const bool canSay = VrGameMemory::matches(VrGame::ShowHudMessage, VrGame::ShowHudMessagePrologue, sizeof(VrGame::ShowHudMessagePrologue));

          if (canSay)
            reinterpret_cast<ShowHudMessageFn>(VrGame::ShowHudMessage)(vrOptionsMenuEnglish() ? "You are already at full health." : "Sua vida já está cheia.",
              VrGame::HudMessageSad, nullptr, nullptr, 2.0f, 0);

          if (m_stimLogs++ < LogMax)
            Logger::info(str::format("VR: Stimpak: into the ", zone, " at ", speed, " m/s, full health (", health, "), not used"));
        } else {
          bool used = m_stimUse && vrNvseRun(m_stimUse, player);
          // Its own sound (the Stimpak's consume sound in the game's data); the item used without a message makes none
          bool sounded = vrPlayInterfaceSound("NPCHumanUsingStimpak");
          m_stimInjecting = true;
          m_stimInjectFor = 0.0f;
          m_backend.applyHaptic(hand, 0.8f, 120'000'000);

          if (!sounded && m_stimLogs++ < LogMax)
            Logger::warn("VR: Stimpak: its sound NPCHumanUsingStimpak was not found");

          if (m_stimLogs++ < LogMax)
            Logger::info(str::format("VR: Stimpak: into the ", zone, " at ", speed, " m/s, health ", health, " of ", whole, ", ",
              used ? "used" : "not used (the script failed)"));
        }
      } else if (m_stimLogs++ < LogMax) {
        Logger::info(str::format("VR: Stimpak: touched the ", zone, " at ", speed, " m/s (needs ", SlamSpeed, "), trigger ",
          m_stimArmed ? "held" : "not held", ", its point ", m_stimFar, " m from the body at most (needs ", LeaveBody, "), nothing used"));
      }
    }

    m_stimWasIn = in;

    VrStimSample& sample = m_stimHistory[m_stimHistoryNext];
    sample.at   = m_stimClock;
    sample.tip  = tip;
    sample.back = back;
    sample.tipSpeed  = tipSpeed;
    sample.backSpeed = backSpeed;
    m_stimHistoryNext = (m_stimHistoryNext + 1) % StimSamples;
    m_stimHistoryCount = std::min(m_stimHistoryCount + 1, StimSamples);

    if (m_weaponHand)
      m_weaponHand->setStimpakHand(m_stimHand);
  }


  void VrStereoRenderer::updateNpcGaze() {
    if (!m_npcGaze)
      return;

    if (!m_hasReference || !m_hasHeadPose) {
      m_npcGaze->setHead(nullptr);
      return;
    }

    VrVector3 head = vrComputeEyeCameraPose(m_gameCameraPose,
      vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre).position;
    m_npcGaze->setHead(&head);
  }


  bool VrStereoRenderer::cullingView(VrGameCameraPose& pose, VrGameFrustum& frustum) {
    // The eyes are drawn on the same camera, see renderFrame
    if (!m_hasReference || !m_hasHeadPose || !m_hasCullingFov)
      return false;

    // 13/11: the eyes far from the game's camera (an aircraft's cockpit, a seat, a cinema camera): from where they are drawn
    if (m_cullFromEyes) {
      pose = vrComputeEyeCameraPose(m_cullPose,
        vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
      frustum = vrComputeGameFrustum(m_cullingFovWide);
      m_cullFromEyesPasses++;
      return true;
    }

    m_controls.adjustCamera(pose);

    pose = vrComputeEyeCameraPose(pose,
      vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
    frustum = vrComputeGameFrustum(m_cullingFov);
    return true;
  }


  bool VrStereoRenderer::sharedPassView(VrGameCameraPose& pose, VrGameFrustum& frustum) {
    // The head on the eyes' base camera, with the view of both eyes
    if (!m_hasReference || !m_hasHeadPose || !m_hasCullingFov)
      return false;

    pose = vrComputeEyeCameraPose(m_gameCameraPose,
      vrComputeEyeInReference(m_reference, m_headPose), VrGameUnitsPerMetre);
    frustum = vrComputeGameFrustum(m_cullingFov);
    return true;
  }


  void VrStereoRenderer::captureEye() {
    if (m_eye == NoEye || m_eyeCopied[m_eye])
      return;

    // The console's terminal belongs to the 3D image, drawn with the eye
    if (m_terminal)
      m_terminal->drawEye(*m_eyeView);

    logEyeCapture();

    m_eyeCopied[m_eye] = copyRenderTarget(m_eye);

    if (!m_eyeCopied[m_eye] && !m_loggedFailure) {
      Logger::err("VR: Failed to copy the rendered eye image");
      m_loggedFailure = true;
    }
  }


  void VrStereoRenderer::logGameFrustum() {
    constexpr float DegreesPerRadian = 57.2957795f;
    constexpr float Tolerance = 1e-4f;

    const float* frustum = m_gameCamera.frustum;
    bool changed = false;

    for (uint32_t i = 0; i < 4; i++)
      changed |= std::abs(frustum[i] - m_loggedGameFrustum[i]) > Tolerance;

    if (!changed || m_gameFrustumLogs > MaxGameFrustumLogs)
      return;

    std::copy(frustum, frustum + 4, m_loggedGameFrustum);

    if (m_gameFrustumLogs++ == MaxGameFrustumLogs) {
      Logger::info("VR: The game's camera frustum keeps changing, further changes are not logged");
      return;
    }

    // Left, right, top and bottom are tangents of the half angles
    Logger::info(str::format("VR: The game's camera frustum is left ", frustum[0], " right ", frustum[1],
      " top ", frustum[2], " bottom ", frustum[3], " (",
      (std::atan(frustum[1]) - std::atan(frustum[0])) * DegreesPerRadian, "x",
      (std::atan(frustum[2]) - std::atan(frustum[3])) * DegreesPerRadian, " degrees), near ",
      frustum[4], " far ", frustum[5]));
  }


  void VrStereoRenderer::logEyeCapture() {
    D3DSURFACE_DESC target = { };
    m_gameTarget->GetDesc(&target);

    if (target.Width != m_loggedTargetWidth || target.Height != m_loggedTargetHeight) {
      D3DVIEWPORT9 viewport = { };
      m_device->GetViewport(&viewport);

      D3DSURFACE_DESC eye = { };
      m_eyeTextures[m_eye]->GetLevelDesc(0, &eye);

      Logger::info(str::format("VR: Eye image copied from a ", target.Width, "x", target.Height,
        " game target (viewport ", viewport.X, ",", viewport.Y, " ", viewport.Width, "x", viewport.Height,
        ") into a ", eye.Width, "x", eye.Height, " eye texture"));

      m_loggedTargetWidth  = target.Width;
      m_loggedTargetHeight = target.Height;
    }

    // 19/11: with FSR temporal the frustum is moved by its jitter each frame
    if (m_warnedEyeFrustum || m_screenPass || vrFsr2Wanted())
      return;

    // The game may set its own field of view while it draws the frame
    VrGameFrustum written = eyeFrustum();
    const float expected[4] = { written.left, written.right, written.top, written.bottom };
    VrGameCameraState camera = m_renderCamera.save();
    const float* used = camera.frustum;

    for (uint32_t i = 0; i < 4; i++) {
      if (std::abs(used[i] - expected[i]) > 1e-4f) {
        Logger::warn(str::format("VR: The eye was drawn with the frustum left ", used[0], " right ", used[1],
          " top ", used[2], " bottom ", used[3], " instead of the headset's left ", expected[0],
          " right ", expected[1], " top ", expected[2], " bottom ", expected[3]));
        m_warnedEyeFrustum = true;
        return;
      }
    }

    if (!m_loggedEyeFrustum) {
      Logger::info("VR: The eye is drawn with the headset's frustum");
      m_loggedEyeFrustum = true;
    }
  }


  bool VrStereoRenderer::copyRenderTarget(uint32_t eye) {
    Com<IDirect3DSurface9> destination;

    if (FAILED(m_eyeTextures[eye]->GetSurfaceLevel(0, &destination)))
      return false;

    // 27/11: the copy's GPU time (d3d9.vrSubmitFullSize's cost)
    uint32_t timer = eyeCopyTimeBegin(m_device);
    const uint32_t gpuCopyPair = vrStatsGpuStageBegin(5);   // 05/12 round 8 (perf-0512): Stats gpu copy_ms

    bool temporalDone = false;   // 08/12 (fgfsr4-0812): this eye made by the temporal upscaler (its lenses for the frame gen)
    // 08/12 (asyncfix0812, d3d9.vrFsr2FallbackColumns): FSR 1 that frame under the temporal upscaler: only the eye's own columns of the
    // widened drawing, and their lenses for the frame gen (log 0016: the whole 3580 px drawing went into the eye - every frame, as the async
    // way never ran - and the frame gen refused every such frame: 'their lenses unknown')
    bool columnsDone = false;
    float colLens[3][4] = { };

    bool copied = [&] () -> bool {
      // 19/11: FSR temporal (the VR menu's Upscaler): from the eye's colour, its depth and the camera's motion; failing, FSR 1
      if (vrFsr2Wanted() && eye <= 1) {
        Com<IDirect3DSurface9> depth;
        m_device->GetDepthStencilSurface(&depth);
        VrFsr2View view = g_fsr2Views[eye];
        VrGameCameraState camera = m_renderCamera.save();
        view.nearPlane = camera.frustum[4];
        view.farPlane  = camera.frustum[5];

        const uint32_t gpuTemporal = g_vrGpuPassOn ? vrGpuPassPush("fsr_temporal", true) : ~0u;   // 10/12 (gpupass1012)
        const bool temporalOk = depth != nullptr && vrFsr2Upscale(m_device, eye, m_gameTarget.ptr(), depth.ptr(), destination.ptr(), view);

        if (gpuTemporal != ~0u)
          vrGpuPassPop(gpuTemporal);

        if (temporalOk) {
          temporalDone = true;
          VrGpuZone gpuZone("fsr_post_effects", true);   // 10/12 (gpupass1012)
          // 05/12 (d3d9.vrImageMode 1): what FSR 1's final pass draws over the eye (tunnel, rest frame, blink, thermal / night vision / marks)
          if (vrFsr2ModwvrWay()) {
            if (m_eyeView)
              vrFsrSetEyeFov(eye, m_eyeView->fov.angleLeft, m_eyeView->fov.angleRight, m_eyeView->fov.angleUp, m_eyeView->fov.angleDown);

            vrFsrSetThermalHeat(vrThermalHeatTexture(eye));
            vrFsrPostEffects(m_device, destination.ptr());
            vrFsrSetThermalHeat(nullptr);
          }

          return true;
        }
      }

      // 01/12 (MODWVR 1.2 Fov Render): the eye and its field of view, for FSR 1's window
      if (m_eyeView)
        vrFsrSetEyeFov(eye, m_eyeView->fov.angleLeft, m_eyeView->fov.angleRight, m_eyeView->fov.angleUp, m_eyeView->fov.angleDown);

      // 04/12 later (user: "people and creatures must glow"): this eye's warm bodies for the thermal view (null: none this frame)
      vrFsrSetThermalHeat(vrThermalHeatTexture(eye));

      // 08/12 (asyncfix0812): the eye's own columns when the drawing is widened (the temporal upscaler's way)
      uint32_t colX = 0, colW = 0;
      D3DSURFACE_DESC targetDesc = { };
      const bool columns = eye <= 1 && !m_screenPass && vrFsr2Wanted() && SUCCEEDED(m_gameTarget->GetDesc(&targetDesc))
        && vrFsr2ColumnsOf(g_fsr2Views[eye].frustum, targetDesc.Width, targetDesc.Height, colX, colW, colLens[0], colLens[1], colLens[2]);
      vrFsrSetSourceColumns(columns, colX, colW);

      // 27/10 (user: FSR 1): the game drawn smaller, enlarged as FSR 1 does
      const uint32_t gpuFsr1 = g_vrGpuPassOn ? vrGpuPassPush("fsr1", true) : ~0u;   // 10/12 (gpupass1012): FSR 1 (EASU, RCAS, its post effects)
      bool fsrDone = vrFsrUpscale(m_device, m_gameTarget.ptr(), destination.ptr());

      if (gpuFsr1 != ~0u)
        vrGpuPassPop(gpuFsr1);
      vrFsrSetThermalHeat(nullptr);
      vrFsrSetSourceColumns(false, 0, 0);

      if (fsrDone) {
        columnsDone = columns;
        return true;
      }

      RECT colRect = { LONG(colX), 0, LONG(colX + colW), LONG(targetDesc.Height) };
      VrGpuZone gpuZone("plain_copy", true);   // 10/12 (gpupass1012)
      const bool plain = SUCCEEDED(m_device->StretchRect(
        m_gameTarget.ptr(), columns ? &colRect : nullptr, destination.ptr(), nullptr, D3DTEXF_LINEAR));
      columnsDone = plain && columns;
      return plain;
    }();

    // 07/12 (heli0712, d3d9.vrSlotMotion; vr_slot_motion.cpp): the camera the eyes were drawn from, kept with the frame for 'VR: Stats slot_motion'
    // (SSW / plain: the same situations as the frame gen's capture below; the vehicle's own point: a seat, the helicopter's seat / cockpit eyes)
    if (copied && eye == 0 && !m_screenPass && vrSlotMotionOn()) {
      VrGameCameraPose seat, vehicle;
      bool third = false, hasVehicle = false;
      uint32_t bucket = 0;

      if (m_gameState.read() != VrGameStateKind::InGame) {
        bucket = 4;
      } else if (vrOwnCarSeat(seat, third)) {
        bucket = third ? 2 : 1;
        vehicle = seat;
        hasVehicle = true;
      } else if (vrWarthogSeated()) {
        bucket = m_warthogChaseOn ? 2 : 1;
        vehicle = m_warthogSeatPose;
        hasVehicle = true;
      } else if (vrAircraftPiloting() || vrTitanModeActive() || m_riding || m_aircraft.kind() == VrAircraft::Kind::Vertibird) {
        bucket = 3;

        if (m_heliChaseOn) {
          vehicle = m_heliSeatPose;
          hasVehicle = true;
        } else {
          hasVehicle = m_aircraft.cockpitPose(vehicle);
        }
      }

      vrSlotMotionNote(bucket, m_gameCameraPose, hasVehicle ? &vehicle : nullptr);
    }

    // 01/12 (Frame Gen L3, MODWVR 1.2's generator): the finished eye, the game's depth and the camera kept for the frames our OpenXR layer makes
    if (copied && eye <= 1 && (vrFrameGenLayerGenerate() || vrFrameGenVirtualGenerate() || vrOpenXrFrameGen()) && !m_screenPass) {
      VrFgEyeCapture capture;
      capture.camera = m_renderCamera.save();
      capture.base   = m_gameCameraPose;
      VrGameCameraPose seat;
      bool third = false;

      if (vrOwnCarSeat(seat, third))
        capture.situation = third ? VrFgSituation::Car3rd : VrFgSituation::Car1st;
      else if (vrWarthogSeated())
        capture.situation = m_warthogChaseOn ? VrFgSituation::Car3rd : VrFgSituation::Car1st;
      else if (vrAircraftPiloting() || vrTitanModeActive() || m_riding || m_aircraft.kind() == VrAircraft::Kind::Vertibird)
        capture.situation = VrFgSituation::Aircraft;
      else
        capture.situation = VrFgSituation::OnFoot;

      // 07/12 (fgveic0712, d3d9.vrFrameGenFollowVehicle): in a vehicle's third-person view the vehicle the camera follows: a point at its
      // middle (the seat's eye point, a helicopter's / plane's moved back along its heading) and a vertical cylinder round it (m)
      {
        uint32_t vrOwnCarSeatedKind();   // vr_own_car.cpp (06/12 round 12)
        VrGameCameraPose at;
        float radius = 0.0f, below = 0.0f, above = 0.0f, back = 0.0f;

        if (capture.situation == VrFgSituation::Car3rd) {
          const uint32_t carKind = vrOwnCarSeatedKind();
          const bool tank = carKind == 3 || carKind == 4;   // (tank_cannon, tank_aa)
          at = third ? seat : m_warthogSeatPose;
          radius = tank ? 3.6f : 2.6f;
          below  = tank ? 1.4f : 1.0f;
          above  = tank ? 1.6f : 1.3f;
        } else if (capture.situation == VrFgSituation::Aircraft && m_heliChaseOn) {
          at = m_heliSeatPose;
          radius = 7.0f; below = 2.5f; above = 3.0f; back = 3.0f;
        } else if (capture.situation == VrFgSituation::Aircraft && m_aircraft.piloting() && !m_aircraft.cockpit() && m_aircraft.seatPose(at)) {
          radius = 6.0f; below = 2.0f; above = 2.0f; back = 1.5f;
        }

        if (radius > 0.0f) {
          VrVector3 flat = { at.forward.x, at.forward.y, 0.0f };
          const float fl = std::hypot(flat.x, flat.y);

          if (fl > 1e-3f && back > 0.0f)
            at.position = at.position - flat * (back * VrGameUnitsPerMetre / fl);

          capture.follow       = true;
          capture.followSeat   = at;
          capture.followRadius = radius;
          capture.followBelow  = below;
          capture.followAbove  = above;
        }
      }

      capture.gameplay = m_gameState.read() == VrGameStateKind::InGame;

      // 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): under the temporal upscaler (the external one's FSR 4 or FSR 3.1) the game's depth
      // is the whole widened, jittered drawing and the picture the eye's own columns at the output size: their lenses for the generator
      capture.lensWanted = vrFsr2Wanted();
      if (temporalDone) {
        bool crop = false;
        capture.lensSet = vrFsr2LensOf(eye, capture.lens, capture.colourLens, capture.eyeLens, crop);
      } else if (columnsDone) {
        // 08/12 (asyncfix0812): FSR 1 drew the eye's own columns of the widened, jittered drawing: the same lenses as the upscaler's output
        std::memcpy(capture.lens, colLens[0], sizeof(capture.lens));
        std::memcpy(capture.colourLens, colLens[1], sizeof(capture.colourLens));
        std::memcpy(capture.eyeLens, colLens[2], sizeof(capture.eyeLens));
        capture.lensSet = true;
        capture.fsr1Columns = true;
      }

      VrGpuZone gpuZone("fg_capture", true);   // 10/12 (gpupass1012): depth copy, object-motion copy
      vrFrameGenCapture(m_device, eye, destination.ptr(), capture);
    }

    // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): this eye's depth (kept around its first-person pass since yawwarp2-1012: the one bound here
    // is not the world's, log 0057) handed on for the repeated slots' warp; not when the
    // eye's lens differs from the picture's (the temporal upscaler, FSR 1's widened columns): mapped through both lenses (yawwarp3-1012)
    if (copied && eye <= 1 && !m_screenPass && vrYawWarpWanted()) {
      VrGpuZone gpuZone("yawwarp_depth", true);
      // 10/12 (yawwarp3-1012): under the temporal upscaler (the external FSR 4, FSR 3.1) or FSR 1's columns the depth's lens and the
      // picture's handed on (log 0061: refused before as 'another lens' on every FSR 4 eye); FSR 1 as before (the same lens)
      float yawDepthLens[4] = { }, yawPictureLens[4] = { }, yawEyeLens[4] = { };
      bool yawCrop = false, yawLens = false;
      uint32_t yawPath = 0;

      if (temporalDone) {
        yawPath = vrUpscalerHostTemporalActive() ? 1u : 2u;
        yawLens = vrFsr2LensOf(eye, yawDepthLens, yawPictureLens, yawEyeLens, yawCrop);
      } else if (columnsDone) {
        yawPath = 3;
        std::memcpy(yawDepthLens, colLens[0], sizeof(yawDepthLens));
        std::memcpy(yawPictureLens, colLens[1], sizeof(yawPictureLens));
        yawLens = true;
      }

      vrYawWarpCaptureEye(m_device, eye, yawPath, yawLens ? yawDepthLens : nullptr, yawLens ? yawPictureLens : nullptr);
    }

    // 05/12 (d3d9.vrUpscalerHost 1, stage 0): the finished eye also goes to the 64-bit host and back (the picture NOT changed; logs only)
    vrMaskDiagSetDevice(m_device);   // 05/12: d3d9.vrMaskDiag's copies (measure only)

    if (copied && eye <= 1 && !m_screenPass && vrUpscalerHostMode() == 1) {
      VrGpuZone gpuZone("host_eye_stage0", true);   // 10/12 (gpupass1012)
      vrUpscalerHostEye(m_device, eye, destination.ptr());
    }

    eyeCopyTimeEnd(timer, m_gameTarget.ptr(), destination.ptr());
    vrStatsGpuStageEnd(gpuCopyPair);
    return copied;
  }



  VrStereoRenderer::InterfaceLayer VrStereoRenderer::chooseLayer(VrGameStateKind state) const {
    if (m_interfaceFailed)
      return InterfaceLayer::None;

    switch (state) {
      case VrGameStateKind::InGame:
        return m_hudAvailable ? InterfaceLayer::Hud : InterfaceLayer::None;
      case VrGameStateKind::Menu:
        return InterfaceLayer::Menu;
      case VrGameStateKind::PipBoy:
        return m_hudLayers.menusFound() ? InterfaceLayer::Menu : InterfaceLayer::None;
      default:
        return InterfaceLayer::None;
    }
  }


  VrStereoRenderer::InterfaceLayer VrStereoRenderer::eyeLayer() const {
    if (m_eye == 0)
      return m_layer;

    // The HUD that the game keeps over a menu, drawn without the menu
    if (m_eye == 1 && m_layer == InterfaceLayer::Menu && m_hudAvailable && m_hudLayers.menusFound())
      return InterfaceLayer::Hud;

    if (m_eye == 1 && m_layer == InterfaceLayer::Hud && m_handHudAvailable)
      return InterfaceLayer::HandHud;

    return InterfaceLayer::None;
  }


  bool VrStereoRenderer::renderLayer(
          void*                 interfaceManager,
          void*                 arg0,
          uint32_t              arg1) {
    InterfaceLayer layer = eyeLayer();

    if (layer == InterfaceLayer::None || !createInterfaceTextures())
      return false;

    IDirect3DTexture9* texture = m_menuTexture.ptr();

    if (layer == InterfaceLayer::Hud)
      texture = m_hudTexture.ptr();
    else if (layer == InterfaceLayer::HandHud)
      texture = m_handHudTexture.ptr();

    Com<IDirect3DSurface9> layerSurface;
    Com<IDirect3DSurface9> renderTarget;
    Com<IDirect3DSurface9> depthStencil;

    if (FAILED(texture->GetSurfaceLevel(0, &layerSurface))
     || FAILED(m_device->GetRenderTarget(0, &renderTarget)))
      return false;

    // The interface draws without depth, and the game's depth buffer may not
    // match the texture's sample count
    m_device->GetDepthStencilSurface(&depthStencil);
    m_device->SetDepthStencilSurface(nullptr);
    m_device->SetRenderTarget(0, layerSurface.ptr());

    if (layer == InterfaceLayer::Menu && m_menuScenes.isAnyOpen())
      renderMenuScenes();
    else
      m_device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0);

    // The other HUD groups were culled by isolateHud when the interface
    // was culled, which may run on a worker thread that this pass waits for
    g_originalRenderInterface(interfaceManager, nullptr, arg0, arg1);
    m_hudLayers.restore();

    Com<IDirect3DSurface9> usedTarget;
    m_device->GetRenderTarget(0, &usedTarget);
    bool kept = usedTarget == layerSurface;
    // Menus are shown even if the HUD could not be hidden: the game hides
    // most of it while a menu is open
    bool rendered = kept && (m_hudIsolated || layer == InterfaceLayer::Menu);

    if (layer == InterfaceLayer::Hud)
      m_hudRendered = rendered;
    else if (layer == InterfaceLayer::HandHud)
      m_handHudRendered = rendered;
    else
      m_menuRendered = rendered && m_menuDrawn;

    m_device->SetRenderTarget(0, renderTarget.ptr());
    m_device->SetDepthStencilSurface(depthStencil.ptr());

    if (!rendered && !m_loggedHudFailure) {
      Logger::err(kept
        ? "VR: The interface pass did not cull the HUD, the HUD is not shown in the headset"
        : "VR: The interface pass changed the render target, the HUD and menus are not shown in the headset");
      m_loggedHudFailure = true;
    }

    return true;
  }


  void VrStereoRenderer::renderMenuScenes() {
    // The panel stays transparent around the scene, so that the live world
    // is seen behind it as with the other menus
    m_device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0);

    if (!createMenuSceneResources())
      return;

    m_device->SetDepthStencilSurface(m_menuDepth.ptr());
    m_device->Clear(0, nullptr, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0, 1.0f, 0);
    m_menuScenes.render();

    Com<IDirect3DSurface9> usedDepth;
    m_device->GetDepthStencilSurface(&usedDepth);
    bool depthKept = usedDepth == m_menuDepth;

    if (!depthKept && !m_loggedMenuDepthChange) {
      Logger::warn("VR: A menu scene changed the depth buffer, it is shown on an opaque background");
      m_loggedMenuDepthChange = true;
    }

    m_device->SetDepthStencilSurface(m_menuDepth.ptr());
    makeMenuSceneOpaque(depthKept);
    m_device->SetDepthStencilSurface(nullptr);
  }


  void VrStereoRenderer::makeMenuSceneOpaque(bool depthTested) {
    // The alpha written by the scene's shaders is not usable, so it is set
    // to one wherever the scene wrote depth, with a quad at the far plane
    D3DSURFACE_DESC desc = { };
    m_menuTexture->GetLevelDesc(0, &desc);

    m_menuSceneState->Capture();

    D3DVIEWPORT9 viewport = { 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
    m_device->SetViewport(&viewport);
    m_device->SetVertexShader(nullptr);
    m_device->SetPixelShader(nullptr);
    m_device->SetTexture(0, nullptr);
    m_device->SetFVF(D3DFVF_XYZRHW);

    m_device->SetRenderState(D3DRS_ZENABLE,           depthTested ? D3DZB_TRUE : D3DZB_FALSE);
    m_device->SetRenderState(D3DRS_ZFUNC,             D3DCMP_GREATER);
    m_device->SetRenderState(D3DRS_ZWRITEENABLE,      FALSE);
    m_device->SetRenderState(D3DRS_STENCILENABLE,     FALSE);
    m_device->SetRenderState(D3DRS_ALPHABLENDENABLE,  FALSE);
    m_device->SetRenderState(D3DRS_ALPHATESTENABLE,   FALSE);
    m_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    m_device->SetRenderState(D3DRS_FOGENABLE,         FALSE);
    m_device->SetRenderState(D3DRS_LIGHTING,          FALSE);
    m_device->SetRenderState(D3DRS_CULLMODE,          D3DCULL_NONE);
    m_device->SetRenderState(D3DRS_COLORWRITEENABLE,  D3DCOLORWRITEENABLE_ALPHA);
    m_device->SetRenderState(D3DRS_TEXTUREFACTOR,     0xFFFFFFFF);

    m_device->SetTextureStageState(0, D3DTSS_COLOROP,   D3DTOP_SELECTARG1);
    m_device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    m_device->SetTextureStageState(0, D3DTSS_ALPHAOP,   D3DTOP_SELECTARG1);
    m_device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
    m_device->SetTextureStageState(1, D3DTSS_COLOROP,   D3DTOP_DISABLE);
    m_device->SetTextureStageState(1, D3DTSS_ALPHAOP,   D3DTOP_DISABLE);

    // Pre-transformed vertices, offset by half a pixel to cover whole pixels
    float right  = float(desc.Width)  - 0.5f;
    float bottom = float(desc.Height) - 0.5f;
    float quad[4][4] = {
      { -0.5f,  -0.5f,  1.0f, 1.0f },
      { right,  -0.5f,  1.0f, 1.0f },
      { -0.5f,  bottom, 1.0f, 1.0f },
      { right,  bottom, 1.0f, 1.0f },
    };

    m_device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));

    m_menuSceneState->Apply();
  }


  bool VrStereoRenderer::createMenuSceneResources() {
    if (m_menuDepth != nullptr)
      return true;

    if (m_menuDepthFailed)
      return false;

    D3DSURFACE_DESC desc = { };
    m_menuTexture->GetLevelDesc(0, &desc);

    if (FAILED(m_device->CreateDepthStencilSurface(desc.Width, desc.Height, D3DFMT_D24S8,
        D3DMULTISAMPLE_NONE, 0, TRUE, &m_menuDepth, nullptr))
     || FAILED(m_device->CreateStateBlock(D3DSBT_ALL, &m_menuSceneState))) {
      Logger::err(str::format("VR: Failed to create the ", desc.Width, "x", desc.Height,
        " menu depth buffer or its state block, the 3D scenes of menus are not shown in the headset"));
      m_menuDepth = nullptr;
      m_menuSceneState = nullptr;
      m_menuDepthFailed = true;
      return false;
    }

    return true;
  }


  void VrStereoRenderer::isolateHud() {
    // The flags stay set until the eye's interface pass is drawn, see
    // renderLayer. Menus are drawn without any HUD group, and the HUD
    // without the menus that are open.
    InterfaceLayer layer = eyeLayer();

    // The game culled the menus drawn on the Pip-Boy's screen before this
    if (layer == InterfaceLayer::Menu && m_overPipBoy)
      m_menuDrawn = m_hudLayers.isMenuDrawn();

    if (layer == InterfaceLayer::None || !m_hudAvailable || m_hudIsolated)
      return;

    if (layer == InterfaceLayer::Menu)
      m_hudIsolated = m_hudLayers.isolate(nullptr, 0);
    else if (layer == InterfaceLayer::HandHud)
      m_hudIsolated = m_hudLayers.isolate(HandHudGroups, std::size(HandHudGroups));
    else if (m_layer == InterfaceLayer::Menu)
      m_hudIsolated = m_hudLayers.isolateFromMenus(HeadHudGroups, std::size(HeadHudGroups));
    else
      m_hudIsolated = m_hudLayers.isolate(HeadHudGroups, std::size(HeadHudGroups));
  }


  bool VrStereoRenderer::createInterfaceTextures() {
    if (m_hudTexture != nullptr)
      return true;

    D3DSURFACE_DESC desc = { };
    m_gameTarget->GetDesc(&desc);

    // One texture per panel, since a panel keeps showing its last image.
    // The HUD is drawn into one texture and rearranged into the panel's,
    // and the hand HUD into another, which is cut out into the hand panels'.
    bool created = SUCCEEDED(m_device->CreateTexture(desc.Width, desc.Height, 1,
        D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_hudTexture, nullptr))
      && SUCCEEDED(m_device->CreateTexture(desc.Width, desc.Height, 1,
        D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_hudPanelTexture, nullptr))
      && SUCCEEDED(m_device->CreateTexture(desc.Width, desc.Height, 1,
        D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_handHudTexture, nullptr))
      && SUCCEEDED(m_device->CreateTexture(desc.Width, desc.Height, 1,
        D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_menuTexture, nullptr));

    if (!created) {
      Logger::err(str::format("VR: Failed to create the ", desc.Width, "x", desc.Height,
        " interface textures, the HUD and menus are not shown in the headset"));
      m_hudTexture  = nullptr;
      m_hudPanelTexture = nullptr;
      m_handHudTexture = nullptr;
      m_menuTexture = nullptr;
      m_interfaceFailed = true;
    }

    return created;
  }


  bool VrStereoRenderer::composeHud() {
    Com<IDirect3DSurface9> source;
    Com<IDirect3DSurface9> destination;

    if (FAILED(m_hudTexture->GetSurfaceLevel(0, &source))
     || FAILED(m_hudPanelTexture->GetSurfaceLevel(0, &destination)))
      return false;

    D3DSURFACE_DESC desc = { };
    source->GetDesc(&desc);

    VrVector2 imageSize = { float(desc.Width), float(desc.Height) };

    float shiftScale = m_panelConfig.hudWidth > 0.0f
      ? m_panelConfig.hudMessagesOffset / m_panelConfig.hudWidth : 0.0f;
    float shift = std::round(shiftScale * imageSize.x);

    // The crop of the meters placed in the top right corner
    VrInterfaceRect radiationGroup;
    VrInterfaceRect xpGroup;
    bool hasRadiation = m_hudMetersPlaced.radiation && m_hudLayers.groupRect(VrGame::HudRadiationMeter, radiationGroup);
    bool hasXp        = m_hudMetersPlaced.xp && m_hudLayers.groupRect(VrGame::HudXpMeter, xpGroup);

    VrVector2       size = vrComputeInterfaceSize(desc.Width, desc.Height);
    VrInterfaceRect metersGroup;
    VrInterfaceRect meters;
    bool hasMeters = vrComputeHudMetersCrop(hasRadiation ? &radiationGroup : nullptr,
      hasXp ? &xpGroup : nullptr, size, metersGroup);

    if (hasMeters)
      meters = pixelsToRect(interfaceToPixels(metersGroup, imageSize.x / size.x, desc));

    // The messages and objectives in the top left corner, which the meters
    // must not cover
    VrInterfaceRect messagesGroup;
    VrInterfaceRect objectivesGroup;
    bool hasMessages   = m_hudLayers.groupRect(VrGame::HudMessages, messagesGroup);
    bool hasObjectives = m_hudLayers.groupRect(VrGame::HudQuestReminder, objectivesGroup);

    float cornerRight = vrComputeHudCornerRight(hasMessages ? &messagesGroup : nullptr,
      hasObjectives ? &objectivesGroup : nullptr) * imageSize.x / size.x;

    VrHeadHudLayout layout = vrComputeHeadHudLayout(imageSize, shift,
      hasMeters ? &meters : nullptr, std::round(cornerRight));

    if (FAILED(m_device->ColorFill(destination.ptr(), nullptr, D3DCOLOR_ARGB(0, 0, 0, 0))))
      return false;

    for (uint32_t i = 0; i < layout.count; i++) {
      RECT from = rectToPixels(layout.copies[i].source);
      RECT to   = rectToPixels(layout.copies[i].target);

      if (from.right <= from.left || from.bottom <= from.top)
        continue;

      if (FAILED(m_device->StretchRect(source.ptr(), &from, destination.ptr(), &to, D3DTEXF_NONE)))
        return false;
    }

    return true;
  }


  void VrStereoRenderer::submitHud() {
    if (!composeHud()) {
      if (!m_loggedHudFailure) {
        Logger::err("VR: Failed to compose the HUD panel image");
        m_loggedHudFailure = true;
      }

      hideHud();
      return;
    }

    // In front of the eyes and slightly below them, facing the head
    VrPose pose;
    pose.position.y = m_panelConfig.hudHeight;
    pose.position.z = -m_panelConfig.hudDistance;

    m_hudShown = VrD3D9Bridge::submitPanel(m_device, m_backend, VrPanelId::HudHead,
      m_hudPanelTexture.ptr(), pose, m_panelConfig.hudWidth, VrPanelAnchor::Head);

    if (!m_hudShown && !m_loggedHudFailure) {
      Logger::err("VR: The backend rejected the HUD panel");
      m_loggedHudFailure = true;
    }
  }


  void VrStereoRenderer::submitMenu() {
    // Placed once when it appears, again once the head is known, and again
    // when a dialogue's speaker is first known or changes
    if (!m_panelShown || (!m_panelPlacedWithHead && m_hasHeadPose)
     || (m_dialogueSpeaker && m_dialogueSpeaker != m_panelSpeaker))
      placeMenuPanel();

    m_panelShowsMenu = true;

    m_panelShown = VrD3D9Bridge::submitPanel(m_device, m_backend, VrPanelId::Menu,
      m_menuTexture.ptr(), m_panelPose, m_panelConfig.hudWidth, VrPanelAnchor::Room);
    m_panelWidth = m_panelConfig.hudWidth;

    if (!m_panelShown && !m_loggedPanelFailure) {
      Logger::err("VR: The backend rejected the menu panel");
      m_loggedPanelFailure = true;
    }
  }


  void VrStereoRenderer::hideHud() {
    if (!m_hudShown)
      return;

    VrD3D9Bridge::hidePanel(m_backend, VrPanelId::HudHead);
    m_hudShown = false;
  }


  void VrStereoRenderer::submitHandHud(const VrInputState& input, float dt) {
    VrInterfaceRect hitPoints;
    VrInterfaceRect actionPoints;
    VrInterfaceRect info;

    if (!m_hudLayers.groupRect(VrGame::HudHitPoints, hitPoints)
     || !m_hudLayers.groupRect(VrGame::HudActionPoints, actionPoints)
     || !m_hudLayers.groupRect(VrGame::HudInfo, info)) {
      hideHandHud();
      return;
    }

    D3DSURFACE_DESC desc = { };
    m_handHudTexture->GetLevelDesc(0, &desc);

    VrVector2 size  = vrComputeInterfaceSize(desc.Width, desc.Height);
    float     scale = float(desc.Width) / size.x;

    VrHandHudCrops crops = vrComputeHandHudCrops(hitPoints, actionPoints, info, size);

    if (!m_loggedHandHudCrops) {
      Logger::info(str::format("VR: Hand HUD crops in interface units: health bar and compass ",
        crops.wrist.left, ",", crops.wrist.top, " to ", crops.wrist.right, ",", crops.wrist.bottom,
        ", action points and ammunition ", crops.actionPoints.left, ",", crops.actionPoints.top,
        " to ", crops.actionPoints.right, ",", crops.actionPoints.bottom,
        ", interaction prompt ", crops.prompt.left, ",", crops.prompt.top, " to ",
        crops.prompt.right, ",", crops.prompt.bottom));
      m_loggedHandHudCrops = true;
    }

    const VrPose* head = m_hasHeadPose ? &m_headPose : nullptr;

    // The health bar and compass, with the action points and ammunition
    // below them, while the back of the right hand is looked at. They are
    // stacked in pixels, so that each part is copied without scaling.
    RECT health = interfaceToPixels(crops.wrist, scale, desc);
    RECT weapon = interfaceToPixels(crops.actionPoints, scale, desc);
    VrWristStack stack = vrComputeWristStack(pixelsToRect(health), pixelsToRect(weapon));

    const HandPanelPart wristParts[] = {
      { health, rectToPixels(stack.health) },
      { weapon, rectToPixels(stack.actionPoints) } };

    float wristMetresPerPixel = VrHandHudLayout::WristMetresPerUnit / scale;

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    VrPose wristPose;

    if (right.isActive)
      wristPose = vrComputeWristPanelPose(right, stack.healthDrop() * wristMetresPerPixel);

    // 24/10 (user, with Titanfall's cockpit: its HUD is on the hatch's glass): piloting, the health bar, the
    // compass, the action points and the ammunition are on the glass, low in the middle, always shown
    VrVector3 cockpitEye, cockpitForward;

    if (m_weaponHand && m_hasReference && m_weaponHand->titanCockpitFrame(cockpitEye, cockpitForward)) {
      const float u = VrGameUnitsPerMetre;
      VrVector3 centre = cockpitEye + cockpitForward * (TitanHudForward * u) + VrVector3 { 0.0f, 0.0f, -TitanHudDrop * u };

      VrVector3 at  = vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, centre, u));
      VrVector3 eye = vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, cockpitEye, u));

      auto cross = [] (const VrVector3& a, const VrVector3& b) {
        return VrVector3 { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
      };
      auto unit = [] (const VrVector3& v) {
        float l = vrLength(v);
        return l > 1e-6f ? v * (1.0f / l) : VrVector3 { 0.0f, 0.0f, 1.0f };
      };

      // Its +Z back at the eyes, its X level (tracking space: +Y up)
      VrVector3 z = unit(eye - at);
      VrVector3 x = unit(cross(VrVector3 { 0.0f, 1.0f, 0.0f }, z));
      VrVector3 y = cross(z, x);

      VrGameRotation axes;
      const VrVector3 columns[3] = { x, y, z };

      for (uint32_t j = 0; j < 3; j++) {
        axes.m[0][j] = columns[j].x;
        axes.m[1][j] = columns[j].y;
        axes.m[2][j] = columns[j].z;
      }

      VrPose glassPose;
      glassPose.orientation = vrQuaternionFromGameRotation(axes);
      glassPose.position    = at;

      m_wristShown = showHandPanel(VrPanelId::HudWrist, wristParts, std::size(wristParts),
        wristMetresPerPixel * TitanHudSize, glassPose, m_wristTexture);

      if (m_wristShown && !m_loggedTitanHud) {
        Logger::info("VR: Titan: the health bar, compass, action points and ammunition are on the cockpit's glass");
        m_loggedTitanHud = true;
      }
    } else if (m_wristGaze.update(head, right.isActive ? &wristPose : nullptr, dt)) {
      m_wristShown = showHandPanel(VrPanelId::HudWrist, wristParts, std::size(wristParts),
        wristMetresPerPixel, wristPose, m_wristTexture);

      if (m_wristShown && !m_loggedWrist) {
        Logger::info("VR: The back of the right hand is looked at, the health bar, compass, action points and ammunition are shown on it");
        m_loggedWrist = true;
      }
    } else {
      hideHandPanel(VrPanelId::HudWrist, m_wristShown);
    }

    // The interaction prompt, at the hand nearest what the player would activate
    VrVector3 target;
    VrHand hand = VrHand::Right;

    if (!m_promptAvailable || !head || !m_hasReference || m_lootTakes || !m_activateTarget.find(target)) {
      hideHandPanel(VrPanelId::HudPrompt, m_promptShown);
      return;
    }

    target = vrTransformPoint(m_reference,
      vrComputeGamePointInReference(m_gameCameraPose, target, VrGameUnitsPerMetre));

    // The hand that pointed at the target, or the nearest one when the
    // game picked along the view
    if (m_handPick && m_handPick->pickedWithHands()) {
      hand = m_handPick->hand();

      if (!input.controllers[uint32_t(hand)].isActive) {
        hideHandPanel(VrPanelId::HudPrompt, m_promptShown);
        return;
      }
    } else if (!m_promptHand.update(input.controllers, target, hand)) {
      hideHandPanel(VrPanelId::HudPrompt, m_promptShown);
      return;
    }

    m_promptAt = hand;

    // The button that activates with this hand, from the next frame on
    m_promptIcon.show(hand);

    RECT prompt = interfaceToPixels(crops.prompt, scale, desc);
    const HandPanelPart promptPart = { prompt, { 0, 0, prompt.right - prompt.left, prompt.bottom - prompt.top } };

    m_promptShown = showHandPanel(VrPanelId::HudPrompt, &promptPart, 1,
      VrHandHudLayout::PromptMetresPerUnit / scale,
      vrComputePromptPanelPose(input.controllers[uint32_t(hand)], *head), m_promptTexture);

    if (m_promptShown && hand == VrHand::Left && !m_loggedLeftPrompt) {
      Logger::info("VR: The interaction prompt is at the left hand, the left hand's reload button activates");
      m_loggedLeftPrompt = true;
    }

    if (m_promptShown && !m_loggedPrompt) {
      Logger::info(str::format("VR: The interaction prompt is shown at the fingertip of the ",
        hand == VrHand::Left ? "left" : "right", " hand"));
      m_loggedPrompt = true;
    }
  }


  bool VrStereoRenderer::showHandPanel(
          VrPanelId             id,
    const HandPanelPart*        parts,
          size_t                count,
          float                 metresPerPixel,
    const VrPose&               pose,
          Com<IDirect3DTexture9>& texture) {
    UINT width  = 0;
    UINT height = 0;

    for (size_t i = 0; i < count; i++) {
      width  = std::max(width,  UINT(std::max(parts[i].target.right,  LONG(0))));
      height = std::max(height, UINT(std::max(parts[i].target.bottom, LONG(0))));
    }

    if (!width || !height)
      return false;

    // The crops only change with the game's resolution
    if (texture != nullptr) {
      D3DSURFACE_DESC current = { };
      texture->GetLevelDesc(0, &current);

      if (current.Width != width || current.Height != height)
        texture = nullptr;
    }

    if (texture == nullptr && FAILED(m_device->CreateTexture(width, height, 1,
        D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture, nullptr))) {
      texture = nullptr;

      if (!m_loggedHandHudFailure) {
        Logger::err(str::format("VR: Failed to create a ", width, "x", height, " hand HUD texture"));
        m_loggedHandHudFailure = true;
      }

      return false;
    }

    Com<IDirect3DSurface9> sourceSurface;
    Com<IDirect3DSurface9> panelSurface;

    // Parts narrower than the panel leave transparent space around them
    bool copied = SUCCEEDED(m_handHudTexture->GetSurfaceLevel(0, &sourceSurface))
      && SUCCEEDED(texture->GetSurfaceLevel(0, &panelSurface))
      && SUCCEEDED(m_device->ColorFill(panelSurface.ptr(), nullptr, D3DCOLOR_ARGB(0, 0, 0, 0)));

    for (size_t i = 0; i < count && copied; i++) {
      const HandPanelPart& part = parts[i];

      if (part.source.right <= part.source.left || part.source.bottom <= part.source.top)
        continue;

      copied = SUCCEEDED(m_device->StretchRect(sourceSurface.ptr(), &part.source,
        panelSurface.ptr(), &part.target, D3DTEXF_NONE));
    }

    bool shown = copied && VrD3D9Bridge::submitPanel(m_device, m_backend, id,
      texture.ptr(), pose, float(width) * metresPerPixel, VrPanelAnchor::Room);

    if (!shown && !m_loggedHandHudFailure) {
      Logger::err("VR: Failed to show a hand HUD panel");
      m_loggedHandHudFailure = true;
    }

    return shown;
  }


  void VrStereoRenderer::hideHandPanel(VrPanelId id, bool& shown) {
    if (!shown)
      return;

    VrD3D9Bridge::hidePanel(m_backend, id);
    shown = false;
  }


  void VrStereoRenderer::hideHandHud() {
    // The wrist display waits to be looked at again before it reappears
    m_wristGaze.reset();
    hideHandPanel(VrPanelId::HudWrist,  m_wristShown);
    hideHandPanel(VrPanelId::HudPrompt, m_promptShown);
  }


  void VrStereoRenderer::updatePanel(IDirect3DSwapChain9* swapchain) {
    // Other states are handled by renderFrame, which also runs when the
    // game draws a single frame in them; 28/10: a movie's frames shown too
    if (!(showsPanel(readGameState()) || vrMoviePlaying()) || m_panelFailed)
      return;

    // Placed again when it switches from a menu drawn in game to the whole frame
    if (m_panelShowsMenu)
      hidePanel();

    m_panelShowsMenu = false;

    Com<IDirect3DSurface9> backBuffer;

    if (FAILED(swapchain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &backBuffer))
     || !copyPanelImage(backBuffer.ptr())) {
      if (!m_loggedPanelFailure) {
        Logger::err("VR: Failed to copy the frame to the panel");
        m_loggedPanelFailure = true;
      }

      return;
    }

    // Placed when it appears, and again once the head is known; 28/10 (user: the main menu below my view, not
    // following the headset's height): then following the head
    if (!m_panelShown || (!m_panelPlacedWithHead && m_hasHeadPose)) {
      placePanel(m_panelConfig.distance);
      m_panelFollowTime = high_resolution_clock::now();
      m_panelTurning = false;
    } else {
      followPanel(m_panelConfig.distance);
    }

    m_panelShown = VrD3D9Bridge::submitPanel(m_device, m_backend, VrPanelId::Menu,
      m_panelTexture.ptr(), m_panelPose, m_panelConfig.width, VrPanelAnchor::Room);
    m_panelWidth = m_panelConfig.width;

    if (!m_panelShown && !m_loggedPanelFailure) {
      Logger::err("VR: The backend rejected the panel");
      m_loggedPanelFailure = true;
    }
  }


  const VrPanelPlacement* VrStereoRenderer::menuPanel() {
    Com<IDirect3DSurface9> backBuffer;
    D3DSURFACE_DESC desc = { };

    // 29/10: the Pip-Boy's screen in front of the player: pointed at as a menu, its frame grown right and down to the
    // target the cursor moves over (as on BT's console)
    if (!m_panelShown && m_overPipBoy && m_pipFrontShown) {
      VrVector2 share = m_titanMap ? m_titanMap->menuShare() : VrVector2 { 1.0f, 1.0f };
      share.x = std::max(share.x, 0.1f);
      share.y = std::max(share.y, 0.1f);

      float width  = PipBoyFrontWidth;
      float height = PipBoyFrontWidth * 0.75f;
      m_pipFrontPanel.pose   = m_pipFrontPose;
      m_pipFrontPanel.width  = width  / share.x;
      m_pipFrontPanel.height = height / share.y;
      m_pipFrontPanel.pose.position = m_pipFrontPose.position
        + vrRotate(m_pipFrontPose.orientation, VrVector3 { 0.5f * (m_pipFrontPanel.width - width),
                                                           -0.5f * (m_pipFrontPanel.height - height), 0.0f });
      return &m_pipFrontPanel;
    }

    // 25/10: the Pip-Boy open on BT's console: its menu's part of the map screen is pointed at as a menu
    if (!m_panelShown && m_overPipBoy && m_titanPipOnConsole && titanMapPanel(m_titanPipPanel)) {
      float width  = m_titanPipPanel.width  * VrTitanMapLayout::MenuWidth / float(VrTitanMapLayout::ImageWidth);
      float height = m_titanPipPanel.height * VrTitanMapLayout::MenuHeight / float(VrTitanMapLayout::ImageHeight);

      // The menu's frame shows only the top left of the target the cursor moves over: the lasers point at all of
      // it, the frame grown right and down to its size
      VrVector2 share = m_titanMap ? m_titanMap->menuShare() : VrVector2 { 1.0f, 1.0f };
      share.x = std::max(share.x, 0.1f);
      share.y = std::max(share.y, 0.1f);
      m_titanPipPanel.width  = width  / share.x;
      m_titanPipPanel.height = height / share.y;
      m_titanPipPanel.pose.position = m_titanPipPanel.pose.position
        + vrRotate(m_titanPipPanel.pose.orientation, VrVector3 { 0.5f * (m_titanPipPanel.width - width),
                                                                 -0.5f * (m_titanPipPanel.height - height), 0.0f });
      return &m_titanPipPanel;
    }

    if (!m_panelShown
     || FAILED(m_device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer))
     || FAILED(backBuffer->GetDesc(&desc)) || !desc.Width)
      return nullptr;

    // Both images of the panel are the size of the game's frame
    m_menuPanel.pose   = m_panelPose;
    m_menuPanel.width  = m_panelWidth;
    m_menuPanel.height = m_panelWidth * float(desc.Height) / float(desc.Width);
    return &m_menuPanel;
  }


  void VrStereoRenderer::updateTitanMap(VrGameStateKind state) {
    if (!m_titanMap)
      return;

    // Its Pip-Boy: the menu's image copied while it is open there
    bool menu = m_titanPipOnConsole && (state == VrGameStateKind::PipBoy || state == VrGameStateKind::Menu);
    // 29/10 (user: looking at the Pip-Boy, its screen in front of me instead): on a panel placed before the head when
    // it opens, fixed in the room; hidden under a menu opened over it (that one's panel is farther)
    // 12/11 (user: closing, the Pip-Boy's screen "keeps showing a moment"): not while it closes (the menus fading out)
    bool front = vrPipBoyInFront() && !m_titanPipOnConsole && state == VrGameStateKind::PipBoy && !m_pipBoyControl.closing();
    m_titanMap->captureMenu(menu || front);

    if (front && !m_menuOverPipBoy && m_hasHeadPose) {
      if (!m_pipFrontPlaced) {
        m_pipFrontPose = vrComputePanelPose(m_headPose, PipBoyFrontDistance);
        m_pipFrontPose.position.y -= PipBoyFrontDown;
        m_pipFrontPlaced = true;
        Logger::info("VR: The Pip-Boy opens on a panel in front of the head");
      }

      m_pipFrontShown = m_titanMap->showFront(m_pipFrontPose, PipBoyFrontWidth);
    } else if (m_pipFrontShown) {
      m_titanMap->hideFront();
      m_pipFrontShown = false;
    }

    if (!front)
      m_pipFrontPlaced = false;

    // 25/10 (user: the map just right and 3D in BT, not over its console): drawn into the cockpit's own screen,
    // which the cockpit hides and shows with itself
    VrTitanMapView view;

    bool hasView = m_weaponHand && m_weaponHand->titanMapView(view);

    // 08/11: in the Vertibird the panel's top screen, the same map, drawn a third of the frames unless pointed at
    if (!hasView && m_weaponHand && m_aircraft.vertibirdHasCabin() && state != VrGameStateKind::Loading) {
      VrVector3 eyes, right, forward, up;

      if (m_aircraft.vertibirdFrame(eyes, right, forward, up)) {
        forward.z = 0.0f;
        float length = vrLength(forward);
        hasView = m_weaponHand->mapViewFrom(view, eyes, length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 1.0f, 0.0f });
      }

      constexpr float Zooms[3] = { 0.14f, 0.3f, 1.0f };
      view.moving    = true;
      view.span      = Zooms[m_cabinMapZoom % 3];
      view.hasColour = true;
      view.colour    = { 0.24f, 0.86f, 0.46f, 1.0f };

      if (hasView && !menu && !m_titanMapPointed && (m_cabinMapFrame++ % 3) != 0)
        return;
    }

    if (!hasView) {
      m_titanMap->hide();
      return;
    }

    view.menu    = menu ? m_titanMap->menuImage() : nullptr;
    view.pointed = m_titanMapPointed;
    view.pointU  = m_titanMapPoint.x;
    view.pointV  = m_titanMapPoint.y;
    m_titanMap->draw(view);
  }


  void VrStereoRenderer::updateClimbGrips(VrInputState& input, VrGameStateKind state) {
    const VrHand   hands[2] = { VrHand::Left, VrHand::Right };
    const VrAction grips[2] = { VrAction::TwoHandGrip, VrAction::Grab };
    // 02/12 v5 (user: the weapon put away with the wheel's GUARDAR, yet the right hand "weapon drawn"; log 6270: "weapon out 0 ... equipped
    // type -1"): drawn = the game's own state, a weapon wanted out (GetWantWeaponDrawn) AND one equipped (fists / no weapon: free;
    // one worn on the fist, type 0: busy). Our holster's flag alone (playerHolstered) missed the wheel's put-away
    int32_t weaponType = -1;
    const uint8_t* weaponForm = VrWeaponDrawn::equippedWeapon(weaponType);
    bool weaponOut = VrWeaponDrawn::weaponOut();
    bool drawn = weaponOut && weaponForm && weaponType >= 0;

    bool able = state == VrGameStateKind::InGame && input.hasActions && input.isHeadTracked && m_hasReference
      && !vrTitanModeActive() && !vrAircraftPiloting() && m_stimHand < 0 && vrClimbAvailable();

    // 02/12 (climbing behaviour after a GPL add-on, reimplemented in vr_climb.cpp): the hands handed to vrClimbFrame each
    // frame: grip before the touch latches too, pulls move the body inside the game's movement step, opening the last
    // grip after pulling down onto a roof or a rail climbs over it, AP spent. The hands as before: free of the weapon,
    // the holster, the Pip-Boy, a reload, a throw, and now also of a held object, an NPC or the neck
    VrClimbFrameInput frame;
    frame.live = able && m_climbCameraLive;
    frame.weaponOut    = weaponOut;
    frame.weaponType   = weaponForm ? weaponType : -1;
    frame.ourHolstered = m_weaponDrawn && m_weaponDrawn->playerHolstered();
    // 02/12 v2 (user: "it doesn't climb"; the log had nothing after the start): which gate closed, for the diagnostic line
    frame.gates = (state != VrGameStateKind::InGame ? 1u : 0u) | (!input.hasActions ? 2u : 0u) | (!input.isHeadTracked ? 4u : 0u)
      | (!m_hasReference ? 8u : 0u) | (vrTitanModeActive() ? 16u : 0u) | (vrAircraftPiloting() ? 32u : 0u) | (m_stimHand >= 0 ? 64u : 0u)
      | (!vrClimbAvailable() ? 128u : 0u) | (!m_climbCameraLive ? 256u : 0u);

    if (m_hasReference)
      frame.eye = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, input.headPose), VrGameUnitsPerMetre).position;

    // 02/12 v4 (user: the right hand never grips; the log 6270: the weapon drawn the whole time, the right hand its hand;
    // d3d9.vrClimbAutoHolster): the right grip pressed with the weapon drawn, the hand doing nothing else and its palm on a
    // climbable surface (the latch's own probe), in the 0.3 s after the press: the weapon holstered as our holster does it
    // (VrWeaponDrawn::holster, the game's SetWantWeaponDrawn false), the hand free at once (no waiting for the animation)
    // and its hold not blocked. A grip in the open air does nothing; the weapon is not drawn again after the climb
    {
      static bool grippedWas = false;
      static std::chrono::steady_clock::time_point pressedAt;
      static std::chrono::steady_clock::time_point probeAt;
      const VrControllerState& rc = input.controllers[uint32_t(VrHand::Right)];
      bool gripped = input.hasActions && input.actions.isPressed(VrAction::Grab);
      auto now = std::chrono::steady_clock::now();

      if (gripped && !grippedWas)
        pressedAt = now;

      grippedWas = gripped;

      if (vrClimbAutoHolster() && frame.live && drawn && gripped && rc.isActive && m_weaponDrawn
       && now - pressedAt <= std::chrono::milliseconds(300) && now >= probeAt
       && !m_rightHandAtPipBoy && !handAtHolster(VrHand::Right) && !(m_physicsGrab && m_physicsGrab->holds(VrHand::Right))
       && !vrNpcTouchHolds(1) && m_neckHold[1].slot < 0 && !(m_quickWheel && m_quickWheel->isOpen()) && !vrLooseGunActive()) {
        probeAt = now + std::chrono::milliseconds(32);

        if (vrClimbSurfaceAt(frame.eye, handInGame(rc).position)) {
          m_weaponDrawn->holster();
          drawn = !m_weaponDrawn->playerHolstered() && VrWeaponDrawn::weaponOut();

          if (!drawn) {
            vrClimbUnblockHand(1);
            Logger::info("VR: Climbing: auto-holstered the weapon to climb with the right hand");
          } else {
            Logger::info("VR: Climbing: auto-holster asked, the game kept the weapon out");
          }
        }
      }
    }

    for (uint32_t i = 0; i < 2; i++) {
      const VrControllerState& controller = input.controllers[uint32_t(hands[i])];
      uint32_t busy = 0;

      if (i == 0) {
        // 02/12 v3 (the user's test of 4014ca1bd962: the left hand let go of the wall as it came within 45 cm of the gun hand): as the
        // add-on, only the weapon's own hand is busy when drawn; the left only while it really holds the weapon (two-hand grip on)
        busy |= drawn && m_weaponHand && m_weaponHand->heldByBothHands() ? 1u : 0u;
        busy |= m_manualReload && m_manualReload->leftHandBusy() ? 8u : 0u;
        busy |= m_handThrow && m_handThrow->leftHandBusy() ? 16u : 0u;
      } else {
        busy |= drawn ? 1u : 0u;
        busy |= m_rightHandAtPipBoy ? 2u : 0u;
        busy |= handAtHolster(VrHand::Right) ? 4u : 0u;
      }

      busy |= m_physicsGrab && m_physicsGrab->holds(hands[i]) ? 32u : 0u;
      busy |= vrNpcTouchHolds(i) ? 64u : 0u;
      busy |= m_neckHold[i].slot >= 0 ? 128u : 0u;

      VrClimbHandInput& hand = frame.hands[i];
      hand.tracked = controller.isActive;
      hand.grip    = input.hasActions && input.actions.isPressed(grips[i]);
      hand.free    = busy == 0;
      hand.busy    = busy;
      hand.rawGrip = controller.isActive && controller.hasFingers && controller.fingerCurl[2] > 0.6f;

      if (m_hasReference && controller.isActive)
        hand.at = handInGame(controller).position;
    }

    VrClimbFrameResult climb = vrClimbFrame(frame);

    for (uint32_t i = 0; i < 2; i++) {
      m_climbHand[i]    = climb.holds[i];
      m_climbGripWas[i] = frame.hands[i].grip;

      if (climb.latched[i])
        m_backend.applyHaptic(hands[i], 0.6f, 25'000'000);

      // The grip on the wall is not the game's (no grab, no holster, no weapon held with both hands, no Stimpak)
      if (m_climbHand[i])
        input.actions.setPressed(grips[i], false);
    }

    // 02/12: the body's legs take a climb as in the air (no ground steps or IK while hanging)
    vrBodySetClimbing(m_climbHand[0] || m_climbHand[1] || climb.vaulting);

    // Hanging or going over an edge, the left stick does not walk
    if (m_climbHand[0] || m_climbHand[1] || climb.vaulting)
      input.actions.move = VrVector2 { };
  }


  void VrStereoRenderer::updateClimb(const VrInputState& input, VrGameStateKind state, float dt) {
    // 02/12: the climb itself moved to vrClimbFrame (vr_climb.cpp, called from updateClimbGrips); here only whether the
    // game's camera is live for the next frame's hands
    m_climbCameraLive = state == VrGameStateKind::InGame && m_hasReference;
  }


  void VrStereoRenderer::updateNearStep(const VrInputState& input, VrGameStateKind state, float dt) {
    // 28/10 (user: an NPC against a wall or something, he cannot come as close to him as he wants): the player's
    // and the NPC's character controllers keep them apart (in the open the NPC is pushed back, against a wall he
    // is not). The move stick pushed on towards a person just ahead (his head or chest within NearStepLook, within
    // NearStepCone of the look) while the player hardly moves takes the eyes, the hands and the body on towards
    // him, at most NearStepMax, never nearer than NearStepGap; pulled back, walking free again or no one near any
    // more, they come back to the player. Nothing of the game's is moved.
    constexpr float NearStepLook    = 1.2f;   // m
    constexpr float NearStepCone    = 0.8f;   // radians
    // 10/11 (the user's A/B test: the slaps better in 1.0): 0.25 again, as in 1.0
    constexpr float NearStepGap     = 0.25f;  // m, across
    constexpr float NearStepMax     = 0.5f;   // m
    constexpr float NearStepSpeed   = 0.8f;   // m/s at the stick's full push
    constexpr float NearStepBack    = 1.0f;   // m/s
    constexpr float NearStepBlocked = 0.25f;  // m/s, the player's own speed below which he is blocked
    const float u = VrGameUnitsPerMetre;

    VrVector3 at = m_gameCameraPose.position;
    bool onFoot = m_hasReference && m_hasHeadPose && input.hasActions && state == VrGameStateKind::InGame
      && !vrTitanModeActive() && !vrAircraftPiloting() && !m_riding;
    float moved = m_hasNearLast && dt > 1e-4f
      ? vrLength(VrVector3 { at.x - m_nearLast.x, at.y - m_nearLast.y, 0.0f }) / u / dt : 0.0f;
    m_nearLast    = at;
    m_hasNearLast = onFoot;

    // 28/10 (PLANCK's): the player's and the people near him character controllers narrower
    // 30/10 (user: running, he went through people): only while walking slowly (narrowed below 1.5 m/s, back above 2.5)
    m_closeSlow = moved < (m_closeSlow ? 2.5f : 1.5f);
    vrNpcTouchCloseQuarters(onFoot && m_closeSlow);

    // 06/11 (user: in melee, face to face, he goes through them; the math: the controllers keep 41 cm at most, the head leans
    // on past that unstopped): the eyes, the hands and the body kept this far (across) from the nearest head or chest of a
    // person standing, eased at this speed; not while the hands hold someone, who is pulled to them
    constexpr float NearPushGap  = 0.30f;  // m
    constexpr float NearPushRate = 1.5f;   // m/s

    auto easePush = [&] (const VrVector3& wanted) {
      VrVector3 gap = wanted - m_nearPush;
      float length  = vrLength(gap);
      float most    = NearPushRate * u * std::min(dt, 0.1f);
      m_nearPush = length > most && length > 1e-4f ? m_nearPush + gap * (most / length) : wanted;
    };

    if (!onFoot || dt <= 0.0f) {
      m_nearStep = VrVector3 { };
      easePush(VrVector3 { });
      return;
    }

    VrGameCameraPose head = vrComputeEyeCameraPose(m_gameCameraPose, vrComputeEyeInReference(m_reference, m_headPose), u);
    VrVector3 eye  = head.position + m_nearStep;
    VrVector3 look = VrVector3 { head.forward.x, head.forward.y, 0.0f };
    float lookLength = vrLength(look);
    look = lookLength > 1e-4f ? look * (1.0f / lookLength) : VrVector3 { };

    VrVector3 person;
    bool someone = vrNpcTouchNearestPerson(eye, NearStepLook, person);
    VrVector3 to = VrVector3 { person.x - eye.x, person.y - eye.y, 0.0f };
    float distance = someone ? vrLength(to) / u : 0.0f;
    VrVector3 toward = distance > 1e-3f ? to * (1.0f / (distance * u)) : VrVector3 { };

    {
      VrVector3 wanted = { };
      bool holding = vrNpcTouchHolds(0) || vrNpcTouchHolds(1);

      // 10/11 (the user's A/B test: "the slaps on the NPCs were better in 1.0"): off as in 1.0; it took the eyes and the
      // hands back from a face within 30 cm, the slapping hand with them
      constexpr bool NearPushOn = false;

      if (NearPushOn && someone && !holding && distance < NearPushGap) {
        VrVector3 away = distance > 0.02f ? toward * -1.0f : look * -1.0f;
        wanted = away * ((NearPushGap - distance) * u);

        if (m_nearPushLogs < 10 && NearPushGap - distance > 0.05f) {
          m_nearPushLogs++;
          Logger::info(str::format("VR: Near push: a person ", distance * 100.0f, " cm from the eyes, across: kept at ", NearPushGap * 100.0f, " cm"));
        }
      }

      easePush(wanted);
    }

    float push    = input.actions.move.y;
    float stepped = vrLength(m_nearStep) / u;
    bool ahead    = someone && distance > 1e-3f && vrDot(toward, look) > std::cos(NearStepCone);

    if (ahead && push > 0.5f && moved < NearStepBlocked) {
      float advance = std::min(NearStepSpeed * push * dt, std::max(distance - NearStepGap, 0.0f));
      m_nearStep = m_nearStep + toward * (advance * u);

      if (!m_loggedNear && advance > 0.0f) {
        m_loggedNear = true;
        Logger::info(str::format("VR: Near step: blocked by a person ", distance, " m ahead, the eyes and the hands go on"));
      }
    } else {
      bool back = !someone || push < -0.3f || moved > 2.0f * NearStepBlocked;
      float shrink = back ? NearStepBack * dt : 0.0f;

      // Never nearer him than the gap
      if (someone && distance < NearStepGap)
        shrink = std::max(shrink, NearStepGap - distance);

      m_nearStep = stepped > 1e-4f ? m_nearStep * (std::max(stepped - shrink, 0.0f) / stepped) : VrVector3 { };
    }

    stepped = vrLength(m_nearStep) / u;

    if (stepped > NearStepMax)
      m_nearStep = m_nearStep * (NearStepMax / stepped);
  }


  void VrStereoRenderer::updateLootPanel(VrInputState& input, VrGameStateKind state) {
    // 07/11 (user, a print of MODWVR's: "the loot like this one"): the loot of the container or body pointed at, on a
    // panel at it (fnv-re/modwvr-exato-saque-deitar.md part A). While it is up it takes A (X with the left hand), B and the
    // right stick's height (not the game's activation, jump or crouch); the picker the stick across too (no turn)
    m_lootTakes = false;

    if (!m_lootPanel)
      return;

    bool menus = (m_quickMenu && m_quickMenu->isOpen()) || (m_quickWheel && m_quickWheel->isOpen());
    VrLootInput in;
    in.allowed = state == VrGameStateKind::InGame && input.hasActions && !menus && !vrTitanModeActive()
      && !vrAircraftPiloting() && !vrBulletTimeMarksActive();   // 06/12 b: A marks only in our bullet time, the add-on mode's A is the game's
    in.target  = in.allowed ? m_activateTarget.reference() : 0;
    in.hand    = m_handPick && m_handPick->pickedWithHands() ? m_handPick->hand() : VrHand::Right;
    bool left  = in.hand == VrHand::Left;
    in.take    = input.actions.isPressed(VrAction::Activate) || (left && input.actions.isPressed(VrAction::Reload));
    in.takeAll = input.actions.isPressed(VrAction::Jump);
    in.x       = input.actions.turn.x;
    in.y       = input.actions.turn.y;

    m_lootTakes = m_lootPanel->update(in);

    if (!m_lootTakes)
      return;

    input.actions.setPressed(VrAction::Activate, false);
    input.actions.setPressed(VrAction::Jump, false);

    if (left)
      input.actions.setPressed(VrAction::Reload, false);

    input.actions.turn.y = 0.0f;

    if (m_lootPanel->pickerOpen())
      input.actions.turn.x = 0.0f;

    // At the target, where the pointing hand's ray passes
    VrVector3 middle;

    if (m_hasHeadPose && m_hasReference && m_lootPanel->targetMiddle(middle)) {
      VrVector3 at = vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, middle, VrGameUnitsPerMetre));
      const VrControllerState& hand = input.controllers[uint32_t(in.hand)];
      m_lootPanel->show(m_headPose, at, hand.isActive ? &hand.aimPose : nullptr);
    } else {
      m_lootPanel->hide();
    }
  }


  void VrStereoRenderer::updateRightStickMoves(VrInputState& input, VrGameStateKind state, float dt) {
    // 07/11 (user: "running, crouching, jumping all on the right stick"; as MODWVR's: up jumps, down crouches, the sides
    // turn): up flicked (let go within FlickMost) jumps, up held while walking runs while held, down crouches (the real
    // crouch's mode lowers the view, in VrSneak; the button's toggles the game's sneak once a push). Not through a
    // scope (its zoom), nor in the grip and hold editors (their curls), nor in a Titan or an aircraft
    constexpr float StickPush = 0.7f, FlickMost = 0.25f, PressFor = 0.12f;
    bool editing = m_weaponHand && (m_weaponHand->editsGrip() || m_weaponHand->editsMeleeGrip());
    bool walking = !vrTitanModeActive() && !vrAircraftPiloting() && state == VrGameStateKind::InGame && input.hasActions
      && !vrScopeSighting() && !editing && !vrNpcTouchEditsHold()
      && !vrDrivablesSticksToGame();   // 02/12 b (the 52ba log: in the aeroplane the right stick down crouched and laid the player down): not in a ride
    float x = input.actions.turn.x, y = input.actions.turn.y;
    bool vertical = walking && std::abs(y) > StickPush && std::abs(y) > std::abs(x);
    bool up = vertical && y > 0.0f, down = vertical && y < 0.0f;
    VrVector2 move = input.actions.move;
    bool moving = walking && std::max(std::abs(move.x), std::abs(move.y)) > 0.5f;

    m_controls.setStickCrouchBlocked(vrScopeSighting() || editing || vrNpcTouchEditsHold());

    // pushed up or down, the view does not turn
    if (vertical)
      input.actions.turn.x = 0.0f;

    // 07/11 (user: "instead of lying down for real, push the right stick down twice"): two pushes down within
    // DoublePush lie down (the view goes down near the floor, the body lies with it), again or a flick up gets up
    constexpr float DoublePush = 0.4f;
    m_stickClock += std::clamp(dt, 0.0f, 0.1f);

    // 10/11 (user: "a VR menu option to lie down for real, or the right stick: one push crouches, the second lies
    // down"): with the stick's lying (the VR menu's Deitar), standing with the real crouch, each push down goes one
    // stage lower and stays: crouched, then lying; a flick up gets up (it jumps only standing)
    // 10/11 (the log: "lying down needs the real crouch" with the crouch on the stick's click, nothing seated): in any
    // crouch mode (the first push: the real crouch kept, seated the crouch kept, the click's mode the game's sneak on)
    bool staged = vrOptionsLieMode() != 1;

    if (!staged && m_stickStage) {
      m_stickStage = 0;
      m_stickLie   = false;
    }

    // Lying for real only: the stick lies no one down
    if (vrOptionsLieMode() == 1)
      m_stickLie = false;

    // 10/11 (user: "if I die crouched or lying, it has to go back to the right position, he is born inside the floor"):
    // dead (the player's life state, Actor +0x108, not 0), loading or at the main menu: the stick's crouch and lying
    // ended, the view's lowering taken back at once, standing again after the load
    {
      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      bool dead = self && VrGameMemory::readable(self + 0x108, sizeof(uint32_t)) && *reinterpret_cast<const uint32_t*>(self + 0x108) != 0;
      bool away = state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu;
      // 16/11 (user: in PvP the BT's and the Vertibird's cockpit view sits low; logs-1611 especiais L2623/L4584: the stick's
      // crouch kept, then boarding): piloting a Titan or an aircraft, or down in PvP (NVCoop keeps the life state 0), ends it too
      bool aboard = vrTitanModeActive() || vrAircraftPiloting();
      bool pvpDown = vrNvcoopOwnDowned() == 1;

      if (dead || away || aboard || pvpDown) {
        if (m_stickStage || m_stickLie)
          Logger::info(dead ? "VR: The player died: the stick's crouch and lying ended, the view back up"
                     : aboard ? "VR: Piloting (the Titan or the aircraft): the stick's crouch and lying ended, the cockpit's eyes at their height"
                     : pvpDown ? "VR: Down in PvP: the stick's crouch and lying ended, the view back up for the respawn"
                            : "VR: A load: the stick's crouch and lying ended, the view back up");

        m_stickStage = 0;
        m_stickLie   = false;
        m_sneakPressFor = 0.0f;
        m_controls.resetLow();
      }
    }

    if (staged && walking && down && !m_stickDownWas && m_stickStage < 2) {
      m_stickStage++;
      m_stickLie = m_stickStage == 2;

      if (m_stickStage == 1 && m_sneakButtonMode)
        m_sneakPressFor = PressFor;
      Logger::info(m_stickStage == 2 ? "VR: The right stick pushed down again: the player lies down"
                                     : "VR: The right stick pushed down: the player crouches (kept)");
    }

    if (!staged && vrOptionsLieMode() != 1 && down && !m_stickDownWas) {
      if (m_stickClock - m_lastDownPush < DoublePush) {
        if (m_controls.lieAvailable()) {
          m_stickLie = !m_stickLie;
          Logger::info(m_stickLie ? "VR: The right stick pushed down twice: the player lies down" : "VR: The right stick pushed down twice: the player gets up");
        } else if (m_stickMoveLogs++ < 20) {
          Logger::info("VR: The right stick pushed down twice: lying down needs the real crouch (the VR menu's Crouch)");
        }

        m_lastDownPush = -10.0f;
      } else {
        m_lastDownPush = m_stickClock;
      }
    }

    if (up) {
      m_stickUpFor += dt;

      if (m_stickUpFor >= FlickMost && moving && !m_stickSprint) {
        m_stickSprint = true;

        if (m_stickMoveLogs++ < 20)
          Logger::info("VR: The right stick held up while walking: the player runs");
      }
    } else {
      if (m_stickUpFor > 0.0f && m_stickUpFor < FlickMost && walking && (m_stickLie || m_stickStage)) {
        // the click's mode: the game's sneak put on by the first push taken off again
        if (m_sneakButtonMode && m_stickStage && staged)
          m_sneakPressFor = PressFor;

        m_stickLie   = false;
        m_stickStage = 0;
        Logger::info("VR: The right stick flicked up: the player gets up");
      } else if (m_stickUpFor > 0.0f && m_stickUpFor < FlickMost && walking) {
        m_jumpPressFor = PressFor;

        if (m_stickMoveLogs++ < 20)
          Logger::info("VR: The right stick flicked up: the player jumps");
      }

      m_stickUpFor  = 0.0f;
      m_stickSprint = false;
    }

    if (m_jumpPressFor > 0.0f) {
      if (walking)
        input.actions.setPressed(VrAction::Jump, true);

      m_jumpPressFor -= dt;
    }

    // the button's mode: a push down toggles the game's sneak
    m_sneakFromStick = false;

    if (m_sneakButtonMode) {
      if (!staged && down && !m_stickDownWas) {
        m_sneakPressFor = PressFor;

        if (m_stickMoveLogs++ < 20)
          Logger::info("VR: The right stick pushed down: the game's sneak toggled");
      }

      if (m_sneakPressFor > 0.0f) {
        if (walking) {
          input.actions.setPressed(VrAction::Sneak, true);
          m_sneakFromStick = true;
        }

        m_sneakPressFor -= dt;
      }
    }

    m_stickDownWas = down;

    // out of the game (a menu, a vehicle) it stays asked, the view down only in the game
    if (vrTitanModeActive() || vrAircraftPiloting()) {
      m_stickLie   = false;
      m_stickStage = 0;
    }

    m_controls.setStickCrouchKept(staged, m_stickStage >= 1);
    m_controls.setStickLie(m_stickLie);
    // 10/11: the body lies on its back with it, its legs ahead the way the player faced (not guessed from the eyes)
    vrBodySetStickLie(m_stickLie && staged);
  }


  void VrStereoRenderer::updatePlayerSprint(VrInputState& input, VrGameStateKind state, float dt) {
    // 25/10 (user: the pilot should run faster, as BT): out of the Titan, the left stick's click while it is pushed
    // toggles the sprint (still, it sneaks as the game's); the stick at rest a moment ends it
    // 12/11 (user: walking with the Pip-Boy open): with the right hand away it does not take the controls, the click of the left stick sprints as in game
    bool walking = !vrTitanModeActive() && !vrAircraftPiloting() && (state == VrGameStateKind::InGame || (state == VrGameStateKind::PipBoy && m_pipHandAway)) && input.hasActions;
    // 12/11 (user: lying down, "he must not run fast nor sprint, nor jump"): while lying the left stick is held to a crawl
    // (LieStickMax of its throw, the pace also capped in the weapon hand's per-frame step), no jump, no sprint; each frame
    // only, so standing up gives all of it back at once. AutoMove and the run toggle are the game's: the pace cap holds them
    constexpr float LieStickMax = 0.55f;
    bool lying = walking && (vrBodyLying() || m_stickLie);

    if (lying) {
      VrVector2& stick = input.actions.move;
      float length = std::sqrt(stick.x * stick.x + stick.y * stick.y);

      if (length > LieStickMax) {
        stick.x *= LieStickMax / length;
        stick.y *= LieStickMax / length;
      }

      input.actions.setPressed(VrAction::Jump, false);
      m_jumpPressFor = 0.0f;
      m_stickSprint  = false;
    }

    if (lying != m_lieCrawl) {
      m_lieCrawl = lying;

      if (lying)
        Logger::info(str::format("VR: Lying: crawl speed ", vrLieCrawlSpeed(), " m/s (d3d9.vrLieCrawlSpeed, stick held to ", int(LieStickMax * 100.0f),
          " %), jump blocked, no sprint, no run toggle"));
      else
        Logger::info("VR: Lying: up again, the pace, jump and sprint as before");
    }

    VrVector2 move = walking ? input.actions.move : VrVector2 { };
    bool moving = std::max(std::abs(move.x), std::abs(move.y)) > 0.5f;
    // 07/11: the right stick's sneak is no click of the left one
    bool click  = walking && input.actions.isPressed(VrAction::Sneak) && !m_sneakFromStick;

    // 09/12 (andar0912, d3d9.vrSprintModwvr; MODWVR 0x1088ee20 -> 0x10436610): the left stick's click, pushed (as ours: still, it
    // sneaks), toggles MODWVR's AP sprint when let go within 1 s (a let-go under 90 ms a bounce); the right stick held up sprints
    // while held; x1.35 in Actor::PickAnimations, AP drained (vr_modwvr_move.cpp). Our +4 m/s push stays off. Its walk lock (held
    // 1 s) not ported: its condition (S+0x334 < 0) not proven in the C
    vrModwvrMoveInit();

    if (vrModwvrSprintOn()) {
      bool can = walking && !lying && !vrBodySeated();

      if (click) {
        m_mwClickSince = 0.0f;

        if (m_mwClickHeld < 0.0f) {
          m_mwClickHeld      = 0.0f;
          m_mwClickCandidate = can && moving;
        } else {
          m_mwClickHeld += dt;
        }
      } else if (m_mwClickHeld >= 0.0f) {
        m_mwClickSince += dt;

        if (m_mwClickSince < 0.09f) {
          m_mwClickHeld += dt;
        } else {
          if (m_mwClickCandidate && can && m_mwClickHeld < 1.0f) {
            bool started = vrModwvrSprintToggle();

            if (started)
              m_backend.applyHaptic(VrHand::Left, 0.3f, 40'000'000);
          }

          m_mwClickHeld      = -1.0f;
          m_mwClickCandidate = false;
        }
      }

      if (m_mwClickCandidate)
        input.actions.setPressed(VrAction::Sneak, false);

      if (m_stickSprint && !m_mwStickSprintWas && can && !vrModwvrSprinting())
        m_mwStickSprint = vrModwvrSprintToggle();

      if (!m_stickSprint && m_mwStickSprintWas && m_mwStickSprint) {
        vrModwvrSprintStop("the right stick let go");
        m_mwStickSprint = false;
      }

      m_mwStickSprintWas = m_stickSprint;

      if (!can)
        vrModwvrSprintStop(lying ? "lying down" : "not walking on foot");

      m_sprintClick     = click;
      m_sprintSwallow   = false;
      m_sprintFromStick = false;
      m_playerSprint    = false;

      if (m_weaponHand)
        m_weaponHand->setPlayerSprint(false);

      return;
    }

    if (click && !m_sprintClick && moving) {
      m_playerSprint  = !m_playerSprint;
      m_sprintSwallow = true;
      Logger::info(m_playerSprint ? "VR: The player sprints (the left stick's click)" : "VR: The player stops sprinting");
    }

    m_sprintClick = click;

    if (m_sprintSwallow) {
      if (click)
        input.actions.setPressed(VrAction::Sneak, false);
      else
        m_sprintSwallow = false;
    }

    // 07/11: the right stick held up while walking runs while it is held
    if (m_stickSprint) {
      m_playerSprint    = true;
      m_sprintFromStick = true;
    } else if (m_sprintFromStick) {
      m_playerSprint    = false;
      m_sprintFromStick = false;
    }

    m_sprintRest = moving ? 0.0f : m_sprintRest + dt;

    if (!walking || m_sprintRest > 0.6f || lying)
      m_playerSprint = false;

    if (m_weaponHand)
      m_weaponHand->setPlayerSprint(m_playerSprint);
  }


  void VrStereoRenderer::updateTitanMapPointing(VrInputState& input, VrGameStateKind state) {
    // 25/10 (user: pick the Pip-Boy's map on the console clicking; then: with the right hand too): either hand's
    // laser on the map screen, its trigger opens the Pip-Boy there; a trigger pressed on the screen is the screen's
    // until it is let go, not a shot (right) nor the missile (left). The right hand's point is the one drawn.
    updateCabinButtons(input, state);

    bool titan = (vrTitanModeActive() || m_aircraft.vertibirdHasCabin()) && state == VrGameStateKind::InGame && input.hasActions;
    VrPanelPlacement panel;
    bool placed = titan && titanMapPanel(panel);

    m_titanMapPointed = false;

    const VrHand    hands[2]    = { VrHand::Right, VrHand::Left };
    const VrAction  triggers[2] = { VrAction::Attack, VrAction::Magazine };

    for (uint32_t i = 0; i < 2; i++) {
      const VrControllerState& controller = input.controllers[uint32_t(hands[i])];
      VrPanelHit hit;

      if (placed && controller.isActive)
        hit = vrIntersectPanel(controller.aimPose, panel);

      bool pressed = titan && input.actions.isPressed(triggers[i]);

      if (hit.hit && !m_titanMapPointed) {
        m_titanMapPointed = true;
        m_titanMapPoint   = hit.uv;
      }

      if (hit.hit && pressed && !m_titanMapTrigger[i]) {
        m_titanMapHeld[i] = true;

        if (m_pipBoyGazeAvailable && m_pipBoyControl.state() == VrPipBoyState::Closed) {
          m_titanPipOnConsole = true;
          m_titanPipTime      = 0.0f;
          m_pipBoyControl.open(VrPipBoyControl::MapMenuId);
          Logger::info(str::format("VR: Titan: the map screen is clicked with the ", i ? "left" : "right",
            " hand, the Pip-Boy opens on the left console"));
        }
      }

      if (!pressed)
        m_titanMapHeld[i] = false;

      m_titanMapTrigger[i] = pressed;

      if (m_titanMapHeld[i])
        input.actions.setPressed(triggers[i], false);
    }
  }


  void VrStereoRenderer::updateCabinPanel(VrGameStateKind state) {
    if (!m_cabinPanel)
      return;

    if (!m_aircraft.vertibirdHasCabin() || !m_weaponHand) {
      m_cabinPanel->hide();
      return;
    }

    if ((m_cabinFrame++ % 2) != 0)
      return;

    m_aircraft.vertibirdPanel(m_cabinView);
    m_cabinView.hovered = m_cabinHovered;
    m_cabinView.pressed = m_cabinPressedFrames ? m_cabinPressed : -1;

    if (m_cabinPressedFrames)
      m_cabinPressedFrames--;

    if ((m_cabinRadarFrame++ % 8) == 0) {
      VrVector3 eyes, right, forward, up;

      if (m_aircraft.vertibirdFrame(eyes, right, forward, up)) {
        forward.z = 0.0f;
        float length = vrLength(forward);
        m_weaponHand->radarAround(eyes, length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 1.0f, 0.0f }, 200.0f, m_cabinView.contacts);
      }
    }

    m_cabinPanel->draw(m_cabinView);
  }


  void VrStereoRenderer::pressCabinButton(int32_t index) {
    using namespace VertibirdKey;
    constexpr uint32_t PulseFrames = 8;
    std::string name = VrCabinLayout::Buttons[index].name;

    m_cabinPressed = index;
    m_cabinPressedFrames = 12;
    Logger::info(str::format("VR: Aircraft: the panel's button ", name, " is pressed"));

    if (name == "land") {
      m_vertibirdPanelLand = true;
    } else if (name == "light") {
      m_vertibirdPanelKeys[SearchLight] = PulseFrames;
    } else if (name == "weapon") {
      m_vertibirdPanelKeys[Weapon] = PulseFrames;
    } else if (name == "boost") {
      m_vertibirdPanelKeys[Boosters] = 30;
    } else if (name == "level") {
      m_aircraft.vertibirdAssist(true, false);
    } else if (name == "menu") {
      m_vertibirdPanelKeys[Menu] = PulseFrames;
    } else if (name == "leave") {
      if (m_aircraft.vertibirdLanding() == 3)
        m_vertibirdPanelKeys[Exit] = 60;
      else
        Logger::info("VR: Aircraft: out only on the ground");
    } else if (name == "hud") {
      m_aircraft.vertibirdToggleHud();
    } else if (name == "interior") {
      m_aircraft.vertibirdSetInterior(true);
    } else if (name == "map") {
      // The map runs by itself: this brings it nearer or farther
      m_cabinMapZoom = (m_cabinMapZoom + 1) % 3;
    }
  }


  void VrStereoRenderer::updateCabinButtons(VrInputState& input, VrGameStateKind state) {
    // 08/11 (user: "on the panel put some menu"): its buttons pressed by a finger, either hand, or from afar by the right hand's
    // aim and its trigger; not the left's, which holds the power with its trigger, and rests pointing at them
    constexpr float TouchFront = 0.05f, TouchBack = -0.12f, TouchLet = 0.08f, FingerAhead = 0.04f;
    using namespace VrCabinLayout;

    m_cabinHovered = -1;

    bool usable = state == VrGameStateKind::InGame && input.hasActions && m_aircraft.vertibirdHasCabin() && !m_aircraft.vertibirdInterior();
    VrPanelPlacement panel;
    VrVector3 centre, normal, side;
    float width = 0.0f, height = 0.0f;

    if (!usable || !m_aircraft.vertibirdScreen(false, centre, normal, side, width, height) || !gamePanel(centre, normal, side, width, height, panel)) {
      m_cabinTouching[0] = m_cabinTouching[1] = false;
      m_cabinLaserHeld = false;
      m_cabinLaserWas = false;
      return;
    }

    constexpr float FacePixels = 709.0f;

    auto buttonAt = [] (float u, float v) {
      float x = u * ImageWidth, y = v * FacePixels;
      int32_t index = 0;

      for (const Button& button : Buttons) {
        if (x >= button.x && x <= button.x + button.w && y >= button.y && y <= button.y + button.h)
          return index;

        index++;
      }

      return int32_t(-1);
    };

    VrPose toPanel = vrInverse(panel.pose);

    for (uint32_t i = 0; i < 2; i++) {
      VrHand hand = i ? VrHand::Left : VrHand::Right;
      const VrControllerState& controller = input.controllers[uint32_t(hand)];

      if (!controller.isActive) {
        m_cabinTouching[i] = false;
        continue;
      }

      VrVector3 ahead = vrRotate(controller.aimPose.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      VrVector3 local = vrTransformPoint(toPanel, controller.aimPose.position + ahead * FingerAhead);
      float u = local.x / panel.width + 0.5f;
      float v = 0.5f - local.y / panel.height;
      int32_t button = u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f ? buttonAt(u, v) : -1;

      if (button >= 0 && local.z < TouchFront && local.z > TouchBack) {
        m_cabinHovered = button;

        if (!m_cabinTouching[i]) {
          pressCabinButton(button);
          m_backend.applyHaptic(hand, 0.5f, 30'000'000);
        }

        m_cabinTouching[i] = true;
      } else if (button < 0 || local.z > TouchLet) {
        m_cabinTouching[i] = false;
      }
    }

    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    VrPanelHit hit;

    if (right.isActive)
      hit = vrIntersectPanel(right.aimPose, panel);

    int32_t aimed = hit.hit ? buttonAt(hit.uv.x, hit.uv.y) : -1;
    bool pressed = input.actions.isPressed(VrAction::Attack);

    if (aimed >= 0 && m_cabinHovered < 0)
      m_cabinHovered = aimed;

    if (aimed >= 0 && pressed && !m_cabinLaserWas) {
      m_cabinLaserHeld = true;
      pressCabinButton(aimed);
      m_backend.applyHaptic(VrHand::Right, 0.4f, 25'000'000);
    }

    if (!pressed)
      m_cabinLaserHeld = false;

    m_cabinLaserWas = pressed;

    if (m_cabinLaserHeld)
      input.actions.setPressed(VrAction::Attack, false);
  }


  bool VrStereoRenderer::titanMapPanel(VrPanelPlacement& panel) const {
    VrVector3 centre, normal, right;
    float width = 0.0f, height = 0.0f;

    if (!m_hasReference || !m_weaponHand)
      return false;

    if (!m_weaponHand->titanMapScreen(centre, normal, right, width) && !m_aircraft.vertibirdScreen(true, centre, normal, right, width, height))
      return false;

    return gamePanel(centre, normal, right, width, width * float(VrTitanMapLayout::ImageHeight) / float(VrTitanMapLayout::ImageWidth), panel);
  }


  bool VrStereoRenderer::gamePanel(const VrVector3& centre, const VrVector3& normal, const VrVector3& right, float width, float height, VrPanelPlacement& panel) const {
    if (!m_hasReference)
      return false;

    const float u = VrGameUnitsPerMetre;
    auto toTracking = [this, u] (const VrVector3& point) {
      return vrTransformPoint(m_reference, vrComputeGamePointInReference(m_gameCameraPose, point, u));
    };
    auto cross = [] (const VrVector3& a, const VrVector3& b) {
      return VrVector3 { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    };
    auto unit = [] (const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-6f ? v * (1.0f / l) : fallback;
    };

    // Its +Z the way the screen faces, its X along its width, in tracking space
    VrVector3 at    = toTracking(centre);
    VrVector3 z     = unit(toTracking(centre + normal * u) - at, { 0.0f, 0.0f, 1.0f });
    VrVector3 along = toTracking(centre + right * u) - at;
    VrVector3 x     = unit(along - z * vrDot(along, z), { 1.0f, 0.0f, 0.0f });
    VrVector3 y     = cross(z, x);

    VrGameRotation axes;
    const VrVector3 columns[3] = { x, y, z };

    for (uint32_t j = 0; j < 3; j++) {
      axes.m[0][j] = columns[j].x;
      axes.m[1][j] = columns[j].y;
      axes.m[2][j] = columns[j].z;
    }

    panel.pose.orientation = vrQuaternionFromGameRotation(axes);
    panel.pose.position    = at;
    panel.width            = width / u;
    panel.height           = height / u;
    return true;
  }


  void VrStereoRenderer::placePanel(float distance) {
    VrPose head;
    head.position.y = DefaultHeadHeight;

    if (m_hasHeadPose)
      head = m_headPose;

    m_panelPose = vrComputePanelPose(head, distance);
    m_panelPlacedWithHead = m_hasHeadPose;
  }


  void VrStereoRenderer::placeMenuPanel() {
    m_panelSpeaker = m_dialogueSpeaker;

    // The speaker can stand anywhere around the player, even behind, and
    // sit lower than the eyes. The middle of the dialogue menu is left
    // free for the speaker's face, so it is put on the line to the head.
    VrVector3 head;

    if (!m_dialogueSpeaker || !m_hasHeadPose || !m_hasReference
     || !vrFindActorHead(reinterpret_cast<uintptr_t>(m_dialogueSpeaker), head)) {
      placePanel(m_panelConfig.hudDistance);
      return;
    }

    VrVector3 target = vrTransformPoint(m_reference,
      vrComputeGamePointInReference(m_gameCameraPose, head, VrGameUnitsPerMetre));

    m_panelPose = vrComputePanelPoseTowards(m_headPose, target,
      m_panelConfig.hudDistance, MaxSpeakerPanelPitch);
    m_panelPlacedWithHead = true;

    if (!m_loggedSpeakerPanel) {
      Logger::info("VR: The dialogue panel is placed between the head and the speaker's head");
      m_loggedSpeakerPanel = true;
    }
  }


  void VrStereoRenderer::hidePanel() {
    m_panelSpeaker = nullptr;

    if (!m_panelShown)
      return;

    VrD3D9Bridge::hidePanel(m_backend, VrPanelId::Menu);
    m_panelShown = false;
  }


  bool VrStereoRenderer::createPanelTextures(const D3DSURFACE_DESC& desc) {
    if (m_panelTexture != nullptr) {
      D3DSURFACE_DESC current = { };
      m_panelTexture->GetLevelDesc(0, &current);

      if (current.Width == desc.Width && current.Height == desc.Height)
        return true;

      m_panelTexture = nullptr;
      m_panelStaging = nullptr;
    }

    bool created = SUCCEEDED(m_device->CreateTexture(desc.Width, desc.Height, 1,
      D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_panelTexture, nullptr));

    if (created && desc.Format != D3DFMT_X8R8G8B8) {
      created = SUCCEEDED(m_device->CreateTexture(desc.Width, desc.Height, 1,
        D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &m_panelStaging, nullptr));
    }

    if (!created) {
      Logger::err(str::format("VR: Failed to create the ", desc.Width, "x", desc.Height,
        " panel texture, menus are not shown in the headset"));
      m_panelTexture = nullptr;
      m_panelStaging = nullptr;
      m_panelFailed  = true;
    }

    return created;
  }


  bool VrStereoRenderer::copyPanelImage(IDirect3DSurface9* backBuffer) {
    D3DSURFACE_DESC desc = { };
    backBuffer->GetDesc(&desc);

    if (!createPanelTextures(desc))
      return false;

    Com<IDirect3DSurface9> panel;

    if (FAILED(m_panelTexture->GetSurfaceLevel(0, &panel)))
      return false;

    // The runtime blends the panel with its alpha channel, which the game
    // leaves undefined. DXVK reads the alpha of an X8R8G8B8 image as one
    // when it converts it, so an image with alpha is first copied into an
    // X8R8G8B8 texture.
    Com<IDirect3DSurface9> source = backBuffer;

    if (m_panelStaging != nullptr) {
      Com<IDirect3DSurface9> staging;

      if (FAILED(m_panelStaging->GetSurfaceLevel(0, &staging))
       || FAILED(m_device->StretchRect(backBuffer, nullptr, staging.ptr(), nullptr, D3DTEXF_NONE)))
        return false;

      source = staging;
    }

    return SUCCEEDED(m_device->StretchRect(
      source.ptr(), nullptr, panel.ptr(), nullptr, D3DTEXF_NONE));
  }


  // 16/11 (PvP killstreak items): a loaded plugin's load index for vr_net (-2 not loaded, -1 the list not read)
  int32_t vrLoadedPluginIndex(const char* file) {
    return loadedPluginIndex(file);
  }

}
