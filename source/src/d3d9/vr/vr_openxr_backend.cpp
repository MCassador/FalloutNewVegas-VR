#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../../util/config/config.h"
#include "../../util/log/log.h"
#include "../../util/util_env.h"
#include "../../util/util_string.h"
#include "../../dxvk/dxvk_device_info.h"

#define XR_NO_PROTOTYPES
#include "openxr/openxr.h"
#include "openxr/openxr_loader_negotiation.h"

#include "vr_body_tracking.h"
#include "vr_desktop_watch.h"
#include "vr_foreign_menu.h"
#include "vr_framegen.h"
#include "vr_hand_fingers.h"
#include "vr_math.h"
#include "vr_openxr_backend.h"
#include "vr_upscaler_host.h"
#include "vr_host_present.h"   // 08/12 (hostasync0812)
#include "vr_panel_compose.h"
#include "vr_slot_motion.h"   // 07/12 (heli0712)
#include "vr_frame_diag.h"   // 08/12 (framediag0812)
#include "vr_eye_fault.h"    // 08/12 (asyncfix0812): the submitted frame's lenses for its stereo check
#include "vr_trigger_hands.h"   // 07/12 (gatilho0712)
#include "vr_yaw_warp.h"   // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp)
#include "vr_modwvr_pacing.h"   // 10/12 (mwpace1012, d3d9.vrModwvrPacing)

// 01/12 (stage X1): the few structures of XR_KHR_vulkan_enable that live in openxr_platform.h, which this tree does not carry
// (same layout as the Khronos header's)
namespace {

  struct XrGraphicsBindingVulkanKHR_ {
    XrStructureType  type;
    const void*      next;
    VkInstance       instance;
    VkPhysicalDevice physicalDevice;
    VkDevice         device;
    uint32_t         queueFamilyIndex;
    uint32_t         queueIndex;
  };

  struct XrSwapchainImageVulkanKHR_ {
    XrStructureType  type;
    void*            next;
    VkImage          image;
  };

  struct XrGraphicsRequirementsVulkanKHR_ {
    XrStructureType  type;
    void*            next;
    XrVersion        minApiVersionSupported;
    XrVersion        maxApiVersionSupported;
  };

  typedef XrResult (XRAPI_PTR *PFN_xrGetVulkanInstanceExtensionsKHR_)(XrInstance, XrSystemId, uint32_t, uint32_t*, char*);
  typedef XrResult (XRAPI_PTR *PFN_xrGetVulkanDeviceExtensionsKHR_)(XrInstance, XrSystemId, uint32_t, uint32_t*, char*);
  typedef XrResult (XRAPI_PTR *PFN_xrGetVulkanGraphicsDeviceKHR_)(XrInstance, XrSystemId, VkInstance, VkPhysicalDevice*);
  typedef XrResult (XRAPI_PTR *PFN_xrGetVulkanGraphicsRequirementsKHR_)(XrInstance, XrSystemId, XrGraphicsRequirementsVulkanKHR_*);

}

namespace dxvk {

  // 08/12 (fgmodwvr0812, vr_game_timer.cpp): the display step offered to the game's timer, the window's lock sums
  void vrGameTimerOfferDisplayStep(int64_t ns, bool active);
  std::string vrGameTimerLockStatsTake();
  void vrGameTimerSetLockWide(bool on);       // 08/12 (fgfsr4-0812)
  bool vrGameTimerLockWide();
  std::string vrGameTimerWideStatsTake();
  void vrGameTimerSetPlanner(int64_t (*planner)());   // 08/12 (fgveicmont0812)
  // 10/12 (tempo1012, d3d9.vrLockFrameTimeNoFg): the game's step = the display step without the frame gen (vr_game_timer.cpp)
  void vrGameTimerSetNoFgLock(bool on, bool wide);
  void vrGameTimerSetPlainPlanner(int64_t (*planner)(int64_t*));
  void vrGameTimerNoteNoFgLabel(int how);
  double vrGameTimerLastUsedMs(uint64_t& seq);
  int64_t vrGameTimerLastQpc();
  std::string vrFrameGenTimeBaseStatsTake();   // 08/12 (fgveicmont0812, vr_framegen.cpp)

  // 07/12 (fgmenu0712): one of our menus / panels with pointers open (set by the renderer each frame; read by the fill thread)
  namespace { std::atomic<bool> g_fgOurMenu { false }; }

  void vrFrameGenNoteOurMenu(bool open) {
    g_fgOurMenu.store(open, std::memory_order_relaxed);
  }

  bool vrFrameGenOurMenuOpen() {
    return g_fgOurMenu.load(std::memory_order_relaxed);
  }

  extern std::atomic<bool> g_vrSswHalfRate;   // 06/12 round 14 (perf-0512)
  extern std::atomic<int32_t> g_vrSswDepthNow;   // 06/12 round 19 (perf-0512)

  // 03/12 (user: vehicles 'delayed frames'; vr_ride_comfort.cpp's vehicle performance line): every headset slot that showed a NEW game frame
  // and every one that showed the last frame AGAIN, counted since the start (read without the stats' lock)
  static std::atomic<uint64_t> g_xrSlotsFresh { 0 }, g_xrSlotsRepeat { 0 };

  void vrOpenXrSlotTotals(uint64_t& fresh, uint64_t& repeat) {
    fresh  = g_xrSlotsFresh.load(std::memory_order_relaxed);
    repeat = g_xrSlotsRepeat.load(std::memory_order_relaxed);
  }

  // 04/12 (user on d6f0: third person in the cars 'improved only a little'; the d6f0 log: 35 fps median, 50 % of the headset's slots the last
  // frame again; vr_ride_comfort.cpp vrRideReprojectFrame, d3d9.vrRideReproject): the vehicle camera's heading for the game frame being made
  // (game yaw, radians: atan2(forward.x, forward.y), growing to the right) and its turn rate, written by the renderer before the frame's
  // submission and taken (once) by submitFrame into the frame's ring slot. A frame shown again (or late) is then submitted with its views
  // turned by the camera's turn since it was drawn, so the runtime's reprojection also shows the camera's turn, not only the head's.
  // 04/12 e: 'vehicle' (a vehicle view, whatever the reprojection's setting) apart from 'on' (the reprojection turns this frame): the
  // cadence lock asked 'on', so with the row 'compensar quadros repetidos' Desligado the cadence lock never engaged in a vehicle
  struct RideNote {
    bool  on = false;
    bool  vehicle = false;
    float yaw = 0.0f, rate = 0.0f;   // radians, radians/s
    bool  flip = false;
    float mostDeg = 10.0f;
  };
  static std::mutex g_rideNoteMutex;
  static RideNote   g_rideNote;
  static bool       g_rideNoteFresh = false;

  void vrFsr2SetRiding(bool riding);   // vr_fsr2.cpp (06/12 round 9)

  void vrOpenXrRideNote(bool vehicle, bool on, float yaw, float rate, bool flip, float mostDeg) {
    vrFsr2SetRiding(vehicle);   // 06/12 round 9: the cabin rides with the camera (FSR temporal's vectors)
    std::lock_guard<std::mutex> lock(g_rideNoteMutex);
    g_rideNote.vehicle = vehicle;
    g_rideNote.on = on;
    g_rideNote.yaw = yaw;
    g_rideNote.rate = rate;
    g_rideNote.flip = flip;
    g_rideNote.mostDeg = mostDeg;
    g_rideNoteFresh = true;
  }

  // 04/12 d (user on 5dc7: "more improvements in the THIRD-PERSON cameras because of the frames"; the 5dc7 log at 90 Hz: the game
  // 38-57 fps, 37-58 % of the slots repeated, 34-130 new frames a slot or more late every 5 s: frames shown 1, 2, 1, 2, 3 slots apart):
  // d3d9.vrRideCadence / the row 'Ritmo fixo' (vr_ride_comfort.cpp): 0 off, 1 in vehicle views, 2 always. The fill thread shows new
  // frames on a grid of N slots (N from the game's own pace, with hysteresis): a frame ready earlier than N slots after the last one shown
  // waits, at most ONE slot, so the steps are even (2,2,2 / 3,3,3) and the latency added is never over a slot
  static std::atomic<int32_t> g_cadenceMode { 1 };

  void vrOpenXrCadenceMode(int32_t mode) {
    g_cadenceMode.store(std::clamp(mode, 0, 2), std::memory_order_relaxed);
  }

  // 05/12 round 4 (d3d9.vrUpscalerHostCadence36, default off): with the external upscaler drawing the eyes and the game under ~60 fps
  // (new frames over 1.2 slots apart on average), a fixed grid of 2 slots: a frame ready 1 slot after the last shown waits one slot,
  // so every frame is shown exactly twice (36 fps even at 72 Hz) instead of 1, 2, 2, 1, 2 slots; off at once outside those conditions
  static std::atomic<bool> g_cadenceHost36 { false };

  // 05/12 round 6b: Virtual Desktop SSW compatible (the VR menu's row, live; or d3d9.vrOpenXrSswCompatible): under SSW the next REAL frame
  // waited for up to 0.95 of the SSW period instead of d3d9.vrOpenXrSswWait (0.6)
  static std::atomic<bool> g_sswCompatible { false };

  // 06/12 (user: "the camera shook at some moments" with SSW; log 060134: 45 windows of 5 s at 161-162 slots where every slot waited
  // 30.7 ms for the frame the game began IN THAT SLOT, xrWaitFrame 0.00 ms (late every slot), the GPU 26 % idle and the learnt lateness
  // -0.59 periods = each frame shown in the slot it began in: the game's CPU and GPU in series, 32 real fps reaching the headset 2 or 3
  // display periods apart): with the compatible mode, ONE SLOT AHEAD (d3d9.vrOpenXrSswOneAhead, True): a frame begun in SSW slot k is drawn
  // for slot k+1's display time and shown there; the fill thread waits only for frames begun in earlier slots, woken by the GPU's own
  // signal (vkWaitSemaphores) or the game's submission, not by 1 ms sleeps (those overslept: 30.7 ms waited against a 26.4 ms limit)
  static std::atomic<bool> g_sswOneAhead { true };

  // 07/12 (f10fg0712; user: "opening the F10 menu, the picture with frame gen goes wrong"; log 1905-cavalo-f10 L6659-6755: New Vegas
  // Drivables' F10 panel open 1.2 s with the frame gen ON, 'not gameplay 0', generated 9 of the closing second's 16 slots): the panel is
  // drawn into the eyes AFTER their depth was copied for the generator (vr_framegen.cpp), so the generated frames moved its pixels with the
  // depth of what is behind it (the far world, the hands and gun under it) by the head's motion, a real frame putting them back.
  // d3d9.vrFrameGenForeignMenuHold (True): while that panel is up, no frame is generated: the last real frame again, as in the Pip-Boy
  // and the loads. False = generated as before. Logs 'VR: Frame Gen: another mod's menu ...' at each panel close
  static std::atomic<bool> g_fgForeignHold { true };

  // 08/12 (fgmenu2-0812; user, again: "with the frame gen on and SSW off, opening the console, a menu, the Pip-Boy or our Y+B menu, the WHOLE
  // picture shakes"; logs-0812 0008-fg-menu / 0005-previous-0126): in a menu the frame gen made nothing (0005 L7255/L7294/L7382: generated 0,
  // skip_not_gameplay 180-181 of 360 slots; 0008 L5206: 160) but its half rate went on: the game held to every other slot (real 176-180 a
  // window = 36/s) and EVERY slot between a repeat of the last real frame (real_apart_2 173-180), a strict 36 Hz real / repeat beat; with
  // the frame gen OFF the same menus are the plain path (0004 L13116-L13329, 0007 L26983: new 245-250 of 360, the game unpaced, 49-50 fps;
  // 0712 L6474/L6618: 227-230). Our Y+B menu and the F10 panel: the frame gen GENERATED with them up (0008 L5322 our_menu_slots 43,
  // generated 91), their panels having no depth of their own (f10fg0712). d3d9.vrFrameGenMenuPlain (True): while it is not gameplay
  // (vrFrameGenGameplay false: menus, console, Pip-Boy, loads, V.A.T.S.), one of our menus / panels with pointers is open, or another mod's
  // panel is up, the fill thread leaves the frame gen's path entirely (100 ms after it begins): the plain path as with the frame gen off
  // (the game paced each slot, the plain depth label, nothing generated); back 0.15 s after the last of them closes (the frames shown then
  // are gameplay frames, captured: no menu picture generated from). Lines 'VR: Frame Gen: menu -> plain' / 'plain -> FG'. False = as before
  static std::atomic<bool> g_fgMenuPlain { true };

  // 08/12 (fgveic24-0812; user: "faz a B": in a vehicle the game does not hold 36 real frames (two eyes at 12-16 ms + ~2 ms of the generated
  // pair > 27.8 ms; the 0005-previous-0126 hot rod at 29-32 fps: real frames at 2 OR 3 slots, shown_3 41-111, veh_late 34-111 a window), so
  // the generated frames went on from a wrong base): d3d9.vrFrameGenVehicleThird (True): with our frame gen on, SSW off, in a vehicle (the
  // shown frame's capture not on foot, as d3d9.vrFrameGenFollowVehicle / LateForwardVehicles: cars, New Vegas Drivables, the Warthog, the
  // helicopters, the aircraft, BT, a mount; 1st and 3rd person) for 0.5 s: the game every THIRD slot (41.7 ms at 72 Hz = 24 real frames) and
  // two generated between (+13.9 and +27.8 ms from the real one), the grid changed only at a game slot; out of it 0.5 s: back to the half
  // rate (36). On foot nothing changes. Lines 'VR: Frame Gen: vehicle 24 real (1+2)' / 'back to 36'; 'VR: Stats fg' third_on= ... False = 36
  static std::atomic<bool> g_fgVehThird { true };

  // 08/12 (fgmath0812; 0009-fg24-menu: third_rep 3-31 a window with third_held 0 and skip_gpu_busy 1-21): a generated slot refused because
  // the last pair was still on the GPU was refused AFTER its swapchain pictures were taken and given back unwritten, so genLastGood went
  // false and the +2 slot showed the REAL frame again (the world 13.9 ms BACK, then 41.7 ms forward: a back-and-forth 1-6 times a second).
  // d3d9.vrFrameGenBusyHold (True): the GPU asked BEFORE taking a picture; busy = nothing taken, the pair before shown again (held)
  static std::atomic<bool> g_fgBusyHold { true };

  // 08/12 (fgmath0812; user: after a menu / the console 'it shakes like the menu's box behind, all bugged, shaking, blurred'): our panels and
  // lasers are drawn into the eyes with NO depth (vr_panel_compose.cpp), so a generated frame moves their pixels as the world behind them.
  // d3d9.vrFrameGenMenuReturnClean (True): back from a menu's plain spell only once no menu-like panel / laser has been drawn into the eyes for
  // 150 ms (at most 3 s) and the menu closed d3d9.vrFrameGenMenuReturnMs ago (600); then the camera history and every frame captured before
  // forgotten (vrFrameGenForgetHistory). Line 'VR: Frame Gen: menu return clean: ...' and the first pair's 'first generated pair ... after'
  static std::atomic<bool>    g_fgMenuReturnClean { true };
  static std::atomic<int32_t> g_fgMenuReturnMs { 600 };

  // 08/12 (fgpanel0812) d3d9.vrFrameGenPanelsAfter (True): the generator's picture is the eyes as the game drew them (copied before our
  // panels and lasers) and the panels are composed again over each generated frame from an overlay set (vr_panel_compose.cpp: the head's
  // at their place on the screen, the others turned with the head); the real frames unchanged. With it the return from a menu's plain
  // spell no longer waits for the panels to leave the eyes (they are no longer in the generator's picture): 150 ms after the close.
  // d3d9.vrFrameGenForeignPlainNow (True): New Vegas Drivables' F10 panel takes the plain path at once (log 0010: 4 slots of the last
  // real frame again in the 100 ms before, 'closed after 1.4 s ... 4 slots held')
  static std::atomic<bool>    g_fgPanelsAfter { true };
  static std::atomic<bool>    g_fgForeignPlainNow { true };

  // 08/12 (fgpanel0812): the end of 'VR: Stats fg_err' (the window's sums reset)
  static std::string panelsAfterKeys() {
    double ms = 0.0, most = 0.0;
    uint32_t calls = 0, head = 0, other = 0;
    vrComposeAfterStatsTake(ms, most, calls, head, other);
    return str::format(" panels_after=", g_fgPanelsAfter.load() ? 1 : 0, vrFrameGenPanelsAfterStatsTake(), " pa_gpu_ms=", ms, " pa_gpu_ms_max=", most,
      " pa_frames=", calls, " pa_head_frames=", head, " pa_other_frames=", other);
  }

  // 06/12 round 2 (log 060219, Little Bird: 'late' 25 % = windows where EVERY frame was shown two slots after the slot it began in, evenly
  // spaced (real_apart_2 178 of 179) but drawn for one slot earlier: display_diff_ms 27.9 = one SSW period; GPU idle 0-4 %): the depth the
  // frames are really shown at is followed (3 frames in a row) and the game draws for THAT display time (d3d9.vrOpenXrSswDepthLabel, True)
  static std::atomic<bool> g_sswDepthLabel { true };

  // 06/12 round 3 (user: "fix the frame gen the way we improved SSW"; logs 060003 / 060246, frame gen on, SSW off, 72 Hz: real frames 2 OR 3
  // slots apart (helicopter 57-141 / 25-81 per 5 s), ~30 % of them shown a slot or more after the display time they were drawn for, the
  // learnt lateness 1.5-2.8 periods): with our frame gen on (and no SSW) the game paced at HALF the display rate like SSW, one slot ahead:
  // the game gets every other slot, a frame begun in one is drawn for the next such slot and shown there; the slot between is always a
  // generated one (d3d9.vrOpenXrFrameGenHalf, True). A real slot whose frame is not done within d3d9.vrOpenXrFrameGenHalfWait (0.5) of the
  // display period gets a generated frame instead of a repeat
  static std::atomic<bool>  g_fgHalf { true };
  static std::atomic<float> g_fgHalfWait { 0.5f };

  // 11/12 (mwpace1012b, d3d9.vrModwvrPacingHostGpu; with d3d9.vrModwvrPacing): MODWVR with the FSR 4 host and no frame gen (decomp
  // 0x108a36d0 -> 0x10612ab0 -> 0x10874d10, C:\src\modwvr-decomp/ritmo-openxr-modwvr.md 'host'): xrEndFrame N carries frame N's host
  // output and frame N's own pose, never waited for on the CPU (his CPU wait's limit 0x10aa2bb0 is 0.0 ms): the copy into the swapchain
  // waits for the host's fence on the GPU (ID3D11DeviceContext4::Wait, value = the frame). True = the same: the newest frame taken with its
  // game part posted, the copy waits for the host's OUT there (submitCmdB). False = only a host frame already done (else the last one again)
  static std::atomic<bool>  g_mwHostGpu { true };

  // 08/12 (fgmodwvr0812; user, after playing MODWVR 1.2: its Frame Gen 'perfect', ours trembles - 'tem que fazer exatamente igual o dele'):
  // d3d9.vrFrameGenModwvr (False in the code; one key back to the half rate above) = the frame gen as MODWVR 1.2's 'Fill' (modwvr-imagem-
  // desempenho.md 1.3, modwvr12-framegen.md 4; his menu line 'Frame Gen ON - every headset frame the game misses gets a generated one',
  // log MODWVR-0812-1211): the game runs free (no half rate, no grid of 3, no cadence lock); each frame is drawn for the slot the 85th
  // percentile of the last 48 frames were ready by (his 0x10849230: nth_element at n*85/100 of up to 48 samples, 8 at least); a real frame
  // is shown in that slot (one done earlier waits for it, d3d9.vrFrameGenModwvrHold), every other slot gets a generated pair; the game's
  // time step = the difference of its frames' display times (d3d9.vrFrameGenLockFrameTime, his bLockFrameTime); the hands' capsules move
  // with the controllers (d3d9.vrFrameGenHandCapsules). Menus, Pip-Boy, loads, V.A.T.S.: the plain path as before (d3d9.vrFrameGenMenuPlain)
  static std::atomic<bool>  g_fgModwvr { false };
  static std::atomic<bool>  g_fgModwvrHold { true };
  static std::atomic<bool>  g_fgLockFrameTime { true };
  // 10/12 (tempo1012, d3d9.vrLockFrameTimeNoFg, False): MODWVR's bLockFrameTime also WITHOUT the frame gen (his OpenXR poll 0x1087e5c0
  // feeds 0x101d3a40 every frame, his hook 0x101d35c0 tests only the option): on the plain path the label is planned at the game's time
  // update (plainPlanHook) and kept at waitFrame, the step = the label less the world's time (vr_game_timer.cpp; line 'VR: Stats timelock')
  static std::atomic<bool>  g_lockNoFg { false };
  static std::atomic<bool>  g_fgHandCapsules { true };
  // 08/12 (fgfix0812, d3d9.vrFrameGenFillPlan16): the fill label up to 16 display periods ahead, as MODWVR's plan 0x10846ce0 (its loop
  // k = 0..15, t = T0 + (k+1)P); before: at most 4 (55.6 ms at 72 Hz). The 0014 log: take -> done 50-56 ms at Fov Render 65 (85th percentile
  // 55-59 ms, the prediction 60-66 ms = 5 slots) and ~100 ms at Fov Render 5 (8 slots) with the label held at 4 in every window: 65-100 % of
  // the real frames shown 14-58 ms after the time they were drawn for, the generated slots before them already ahead (the world stepped back
  // at each real frame). False = 4 as before.
  static std::atomic<bool>  g_fgFillPlan16 { true };
  // 08/12 (fgfix0812, d3d9.vrFrameGenRealLens): a generated pair drawn through and submitted with the SHOWN real frame's own lens (MODWVR:
  // its request's gfr = the real eye's unjittered lens, 0x105fa230 dst[1..4] = realEye+0x34..+0x40; its generated blit 0x10875570 writes only
  // the pose, the fov stays the real frame's). Before: the new pose's located fov without d3d9.vrOpenXrFovMargin while the real frames are
  // drawn and submitted with it: in the 0014 log 'the generated view's' lens 1.19x narrower (416 output px apart) - every generated picture a
  // different zoom and pixel density than the real ones, no margin for the runtime's turn on the generated ones, and framediag's 'one eye
  // alone' events (the two eyes' lens centres on opposite sides). False = the located fov as before.
  static std::atomic<bool>  g_fgRealLens { true };
  // 08/12 (fgveicmont0812, d3d9.vrFrameGenPlanAtTimer): the fill label planned IN the game's time update (MODWVR: the plan 0x10846ce0 is
  // called from his time-update hook 0x1088cb94, the step = this frame's planned time - the last one's, 0x101d3a40). Before: the label was
  // set at our waitFrame (Main::Swap), AFTER the game's UpdateTimer of the same frame (Main::OnIdle), so the step offered moved the NEXT
  // frame: each frame moved by the interval before its own (log 0015: the step jumped 7.7-11 ms a frame against 3.4-4.5 ms of the real
  // intervals; fg_jolt in the car: a real frame one slot after another moved 51-72 cm at 16-20 m/s = the 3-slot interval before it).
  // False = the label at waitFrame as before
  static std::atomic<bool>  g_fgPlanAtTimer { true };
  // 06/12 round 4 (d3d9.vrOpenXrFrameGenDepth3): the half rate's depth label followed up to 3 of the game's slots (was 2); False = as 060335
  // 08/12 (fg0812): default back to FALSE (the approved 7f98b3b15f0f's 1-2). The 0004 log (Drivables car 3rd person, frame gen alone):
  // label 3 with shown_1 = 0 in every window, so all its 30-43 early frames a window (skip_before 31-42) were drawn for 3 and ready at 2:
  // shown a game slot early and the generated slot after them refused = a repeat (the world frozen, then a 28 ms jump)
  // 08/12 (fgmenu0812): default TRUE again (as ff264cc13805). The 01:18-01:26 log (ab6ca2cfd942, logs-0812\FalloutNV_d3d9-0005-previous-0126.log,
  // Drivables hot rod 3rd person, frame gen alone, game 29-32 fps): with the label kept at 2 the real frames still came at 3 (shown_3 41-111 a
  // window, display_late 41-113, veh_late 34-111) and each was turned into a generated pair forward to its slot (veh_late_forward 29-71):
  // 205-224 of ~350 slots generated, real on time 5-103, gen_dt_ms 37-43 (0004: 19-27), follow_px 78-116 (0004: 40-63), skip_gpu_busy 26-30
  // (0004: 11-20); 'generated -> repeat (the last generated pair still on the GPU) -> generated' 12 of 27 car fg_jolt. User: 'em terceira
  // pessoa o mundo la fora todo cagado dirigindo'. The early frames of the 0004 log are now taken by d3d9.vrFrameGenEarlyLead (kept on)
  static std::atomic<bool>  g_fgDepth3 { true };
  // 08/12 (fg0812, d3d9.vrFrameGenEarlyLead, True): a real frame shown EARLY (drawn for a later time than the slot it was shown in) gives
  // the generated slots after it from the time it was SHOWN at (its lead kept), not from the time it was drawn for (a negative dt: refused,
  // a repeat). The 0004 log: 13 of the 28 'VR: Event fg_jolt' were 'real-early -> repeat (drawn for a later time) -> real-early', the
  // camera's steps 0 / 27-34 ms for display steps 13.9 / 13.9 (124-198 px); veh_lag_early_cm 31-39 and veh_lag_rep_cm 27-39 against
  // on 13-20 / gen 15-24 in the car 3rd person windows; on foot skip_before 632 in 60 windows. Kept: the next real frame's camera is ~one
  // game step (27.8 ms) after the early one's, so the steps become 13.9 / 13.9. Only our frame gen (never with SSW: the generator is off then)
  static std::atomic<bool>  g_fgEarlyLead { true };

  // 06/12 round 5 (log 061251, neither SSW nor our frame gen, 72 Hz, the game at ~34 fps: 'shown a slot or more after their display time'
  // 21-26 % of the real frames): on the plain path the depth each frame is really READY at (slots after the slot it began in) is followed
  // (90 % of the last 36 frames ready by it) and the game draws for that slot; a frame ready earlier waits for its slot instead of showing
  // early (d3d9.vrOpenXrPlainDepthLabel, True; only with no SSW, no frame gen and the cadence lock off)
  static std::atomic<bool>  g_plainLabel { true };

  // 10/12 (latencia1012; xrprobe comparison: MODWVR locates its views at the wait's own display time, wait -> end 10-12 ms; ours ~55.8 ms
  // after the fill thread's newest slot, 'VR: Stats plain' depth=4 with ready_4plus 176 of 183 under the host's FSR 4 and ready_3 / 4 half
  // and half under FSR 1): d3d9.vrLatencyTrace (True, measurement only, nothing shown changes): every shown frame split on one clock (QPC)
  // into take offset in its slot | the game thread's take -> submitFrame | submitFrame -> its ring copy DONE on the GPU (the done-time thread)
  // | done -> the fill slot that saw it done | held to its label | shown; line 'VR: Stats latency' every 5 s
  static std::atomic<bool>  g_latTrace { true };
  // d3d9.vrPlainTimeLabel (False): the plain path's label from TIME, per frame: the first slot whose start (the fill thread's check) comes after
  // the take's own offset in its slot + the 90th percentile of the last 36 measured take -> done times (ms) + d3d9.vrPlainTimeLabelGuardMs;
  // 1..8 slots (the old label: the 90th percentile of the ready depths in whole slots, 1..4, the same for a frame taken at the start or the end
  // of its slot). d3d9.vrPlainEarlySubmit (False, needs the time label, forces it): a frame whose label slot came is put in the swapchains and
  // submitted even while its GPU work is still running (the fill thread's copy waits for it ON THE GPU, the runtime waits for the copy, as
  // MODWVR's xrEndFrame right after his queue submission); its label from 'done by the slot start + d3d9.vrPlainEarlySubmitSlackMs' (-1 =
  // MODWVR's 0.6 period - 2 ms). Only the plain path (no SSW, no frame gen), never a frame of the host's async way
  static std::atomic<bool>  g_plainTimeLabel { false };
  static std::atomic<bool>  g_plainEarly { false };
  static std::atomic<float> g_plainEarlySlackMs { -1.0f };
  static std::atomic<float> g_plainTimeGuardMs { 1.0f };

  // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad; MODWVR's decomp, C:\src\modwvr-decomp\ritmo-openxr-modwvr.md: his HUD is a quad layer of its own,
  // XR_TYPE_COMPOSITION_LAYER_QUAD in VIEW space (head-locked), layerFlags 6 = source alpha + unpremultiplied alpha, built by 0x1085d2b0 at
  // (0, y, -fHudDistance) with fHudWidth 0.85 m wide, fHudDistance 2.0 m, the picture's bottom row at fHudOffsetY -0.397 m, its upper half a
  // quad of its own ('hud-upper', the same swapchain's top rows) raised by fHudUpperRaise 0.15 x that half's height (0x10862d40), the picture
  // uploaded every iHudEveryFrames 4 (0x10869840)): the head-locked HUD panel (VrPanelId::HudHead) is not drawn into the eyes any more; its
  // picture goes into the ring with the eyes (every d3d9.vrModwvrHudQuadEvery frames), the fill thread uploads it to a quad swapchain and adds
  // the quad(s) to every xrEndFrame (the plain path and d3d9.vrModwvrPacing's alike; generated frames too). Body / wrist UI unchanged.
  // A frame the runtime refuses with the quad is ended again without it and the HUD goes back into the eyes (the old composition)
  static std::atomic<bool>     g_hudQuadKey { false };
  static std::atomic<bool>     g_hudQuadRefused { false };
  static std::atomic<float>    g_hudQuadWidth { 0.85f }, g_hudQuadDistance { 2.0f }, g_hudQuadOffsetY { -0.397f }, g_hudQuadUpperRaise { 0.15f };
  static std::atomic<uint32_t> g_hudQuadEvery { 4 };
  static std::atomic<uint64_t> g_hudQuadCopies { 0 }, g_hudQuadFails { 0 };

  bool vrHudQuadActive() {
    return g_hudQuadKey.load(std::memory_order_relaxed) && !g_hudQuadRefused.load(std::memory_order_relaxed);
  }

  // 07/12 (fgveic0712; user: "the frame gen is very bad ... all the frames late and shaking in the vehicles; perfect only with SSW on"; the
  // 1946 log, 79 'Stats fg' windows: display_early = skip_before in every window (8-58 a window), display_late 5-64, depth 1<->2<->3 switched
  // 2-27 times a window): the half rate's depth label followed the depth frames were SHOWN at (3 in a row), so a frame drawn for depth 3 that
  // was ready at 2 was shown a game slot EARLY (the world 27.8 ms ahead), the generated slot after it was refused ('drawn for a later time':
  // a repeat, the world frozen) and a frame drawn for 2 that came at 3 was shown raw a game slot LATE (the world 27.8 ms back):
  //  d3d9.vrFrameGenHoldEarly (True): a real frame drawn for a later slot waits for it (the slot meanwhile generated), the label = the depth
  //    d3d9.vrFrameGenReadyShare (0.9) of the last 36 frames were READY by (up at once, down after 12 frames asking);
  //  d3d9.vrFrameGenLateForward (True): a real frame shown a slot or more after the time it was drawn for is generated forward to this slot's
  //    time (its world moved on) instead of shown as it is
  // 08/12 (fg0812): both defaults back to FALSE (tested 07/12: 'ficou pior'; dxvk.conf already had them False; as the approved 7f98b3b15f0f)
  static std::atomic<bool>  g_fgHoldEarly { false };
  static std::atomic<bool>  g_fgLateForward { false };
  static std::atomic<float> g_fgReadyShare { 0.9f };
  // 07/12 (fgveic0712c; the 2138 log, 72 'VR: Event fg_jolt': in the car (1st and 3rd person) the most 'generated dt 41.7 ms -> real-late
  // shown 27.8 ms after its own time -> generated dt 41.7 ms', the camera's steps -14 / +41.7 ms: the late real frame put the world BACK
  // behind the generated one before it, 60-180 cm, up to 769 px; in the vehicle windows veh_lag_late_cm 33-127 against veh_lag_on_cm 4-41):
  // d3d9.vrFrameGenLateForwardVehicles (True): in a vehicle only (car 1st / 3rd person, aircraft) a late real frame is generated forward to
  // this slot's time (d3d9.vrFrameGenLateForward's way, that key off: on foot as it is); when it cannot be (the last pair still on the
  // GPU, asked BEFORE taking a generated picture) the generated pair before it is shown again (the world held, not back)
  static std::atomic<bool>  g_fgLateForwardVeh { true };
  static std::atomic<bool>  g_fgFillLateForward { true };   // 09/12 (fillate0912): MODWVR's fill never shows a real frame after its slot
  // 09/12 (fgmath0912, d3d9.vrFrameGenFillPlanModwvr, True): the fill label as MODWVR's plan 0x10846ce0: the first display slot k = 1..16
  // after the newest one (17 if none) whose 'slot start + 0.6 P [0x10aa2a48] - 2 ms [0x10aa2bb0]' is not before 'now + p85' (the frame's
  // predicted done time); then pushed (up to 8 slots) to at least the last label + P/2, and when pushed the planner (the game thread)
  // sleeps until 'that slot start + 0.6 P - 2 ms - p85 - 2 ms' (Sleep(1) / SwitchToThread under 2.5 ms [0x10c4ff10]); p85 before 8 samples:
  // one period (his fallback). No cut at 16 (the label as planned). False = ceil((take + p85) / P) as before
  static std::atomic<bool>  g_fgFillPlanModwvr { true };
  // 09/12 (fgmath0912, d3d9.vrFrameGenFillSlotWait, True): MODWVR's fill thread (0x108478a8..0x108478f2, 0x10847e34): after xrWaitFrame the
  // slot waits up to 0.75 P [0x10aa2a88] from the wait's return for the real frame labelled for this slot (drawn by the game or on the GPU);
  // not done by then: generated as before. False = decided at once as before
  static std::atomic<bool>  g_fgFillSlotWait { true };
  // 09/12 (fgmath0912, d3d9.vrFrameGenFillMotion, True): MODWVR's player motion for the generated slots (0x10897d90; see VrFgRequest)
  static std::atomic<bool>  g_fgFillMotion { true };
  // 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse, True): never a generated pair from a picture with a menu panel drawn into it (no
  // panels-after copy that frame: SSW on, the copy refused), the F10 panel counted as a menu, and the history forgotten when the frame gen
  // comes back on (from SSW or off). False = as before
  static std::atomic<bool>  g_fgBakedRefuse { true };

  void vrOpenXrSetSswCompatible(bool on) {
    if (g_sswCompatible.exchange(on, std::memory_order_relaxed) != on)
      Logger::info(on ? str::format("VR: OpenXR: Virtual Desktop SSW compatible ON: while SSW is on, the next real frame waited for up to 0.95 of its period "
                        "(a repeat only when the game misses it); ", g_sswOneAhead.load() ? "one slot ahead: a frame begun in an SSW slot is drawn for the next "
                        "slot's display time and shown there (d3d9.vrOpenXrSswOneAhead)" : "the frame begun in a slot may be shown in it (d3d9.vrOpenXrSswOneAhead off)",
                        "; lines 'VR: Stats ssw' every 5 s and 'VR: Event ssw_flip' after each switch")
                      : std::string("VR: OpenXR: Virtual Desktop SSW compatible off (the wait under SSW back to d3d9.vrOpenXrSswWait)"));
  }

  void vrOpenXrCadenceHost36(bool on) {
    g_cadenceHost36.store(on, std::memory_order_relaxed);
    Logger::info(on ? "VR: OpenXR: fixed 36 with the external upscaler ON (d3d9.vrUpscalerHostCadence36): only while the upscaler draws the eyes "
                      "and the game is under ~60 fps; each new frame shown for exactly 2 slots"
                    : "VR: OpenXR: fixed 36 with the external upscaler off (d3d9.vrUpscalerHostCadence36)");
  }

  // taken once: a frame submitted without a renderFrame note first (menus, panels, loads) is not a vehicle frame
  static RideNote takeRideNote() {
    std::lock_guard<std::mutex> lock(g_rideNoteMutex);
    RideNote n = g_rideNoteFresh ? g_rideNote : RideNote();
    g_rideNoteFresh = false;
    return n;
  }

  namespace {

    constexpr uint32_t RingSize   = 6;   // (most images; 3 used on DXVK's queue as 799d, 5 with the own queue: see ringCount)
    constexpr uint32_t CmdCount   = 8;
    constexpr float    HapticHz   = 160.0f;   // as the OpenVR backend asks (Touch's default)

    std::atomic<bool>  g_frameGen { false };

    // 05/12 stage 1b (the user: Frame Gen with the external upscaler = "all bugged"): the generator captures the game's whole depth target
    // (wider than the eye: the temporal way draws the eye's columns in a wider, jittered picture) against the upscaled eye's picture, so the
    // two do not match; held off while the external upscaler draws (it comes back by itself if the upscaler turns off)
    bool frameGenNow() {
      if (!g_frameGen)
        return false;
      if (vrUpscalerHostTemporalKind() == 0)
        return true;
      // 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): the generator reads the upscaled eyes through their own lenses (MODWVR runs his Frame
      // Gen with his FSR 4): not held off any more
      if (vrFrameGenTemporalLens()) {
        static std::atomic<bool> toldOn { false };
        if (!toldOn.exchange(true))
          Logger::info("VR: Frame Gen: ON with the 'Upscaler externo' (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): the depth read through the drawing's unjittered lens "
            "with its jitter, the picture = the eye's columns at the output size; 'VR: Stats fgfsr4' tl_*");
        return true;
      }
      static std::atomic<bool> told { false };
      if (!told.exchange(true))
        Logger::warn("VR: Frame Gen: held OFF while the 'Upscaler externo' draws the eyes (its depth and picture do not match the generator yet)");
      return false;
    }

    double qpcMs(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
      static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
      return double(b.QuadPart - a.QuadPart) * 1000.0 / double(freq.QuadPart);
    }

    LARGE_INTEGER qpcNow() {
      LARGE_INTEGER t;
      QueryPerformanceCounter(&t);
      return t;
    }

    VrPose toVr(const XrPosef& p) {
      VrPose r;
      r.orientation = { p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w };
      r.position    = { p.position.x, p.position.y, p.position.z };
      return r;
    }

    XrPosef toXr(const VrPose& p) {
      XrPosef r;
      r.orientation = { p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w };
      r.position    = { p.position.x, p.position.y, p.position.z };
      return r;
    }

    VrFov toVr(const XrFovf& f) {
      VrFov r;
      r.angleLeft = f.angleLeft; r.angleRight = f.angleRight; r.angleUp = f.angleUp; r.angleDown = f.angleDown;
      return r;
    }

    XrFovf toXr(const VrFov& f) {
      XrFovf r;
      r.angleLeft = f.angleLeft; r.angleRight = f.angleRight; r.angleUp = f.angleUp; r.angleDown = f.angleDown;
      return r;
    }

    // OpenComposite's SteamVR "raw" controller pose from the OpenXR grip pose (its OculusInteractionProfile.cpp, values from
    // SteamVR's oculus_quest2_controller render model, "openxr_grip"): raw = grip * inverse(T(origin) * Rx(20.6 deg)); and its
    // pose/tip component: raw * T(tip) * Rx(-37.4 deg). Left / right as in OpenComposite's code.
    VrPose ocGripInverse(VrHand hand) {
      VrPose grip;
      grip.orientation = vrQuaternionFromAxisAngle({ 1.0f, 0.0f, 0.0f }, 20.6f * 3.14159265f / 180.0f);
      grip.position    = { hand == VrHand::Left ? 0.007f : -0.007f, -0.00182941f, 0.1019482f };
      return vrInverse(grip);
    }

    VrPose ocTip(VrHand hand) {
      VrPose tip;
      tip.orientation = vrQuaternionFromAxisAngle({ 1.0f, 0.0f, 0.0f }, -37.4f * 3.14159265f / 180.0f);
      tip.position    = { hand == VrHand::Left ? 0.016694f : -0.016694f, -0.02522f, 0.024687f };
      return tip;
    }

    std::vector<std::string> splitSpaces(const std::string& s) {
      std::vector<std::string> out;
      std::string cur;

      for (char c : s) {
        if (c == ' ' || c == '\0') {
          if (!cur.empty())
            out.push_back(cur);
          cur.clear();
        } else {
          cur += c;
        }
      }

      if (!cur.empty())
        out.push_back(cur);

      return out;
    }

    std::string narrow(const std::wstring& w) {
      if (w.empty())
        return std::string();
      int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
      std::string s(size_t(std::max(n, 0)), '\0');
      WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
      return s;
    }

    std::wstring widen(const std::string& s) {
      if (s.empty())
        return std::wstring();
      int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
      std::wstring w(size_t(std::max(n, 0)), L'\0');
      MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
      return w;
    }

    const char* sessionStateName(XrSessionState s) {
      switch (s) {
        case XR_SESSION_STATE_IDLE:         return "IDLE";
        case XR_SESSION_STATE_READY:        return "READY";
        case XR_SESSION_STATE_SYNCHRONIZED: return "SYNCHRONIZED";
        case XR_SESSION_STATE_VISIBLE:      return "VISIBLE";
        case XR_SESSION_STATE_FOCUSED:      return "FOCUSED";
        case XR_SESSION_STATE_STOPPING:     return "STOPPING";
        case XR_SESSION_STATE_LOSS_PENDING: return "LOSS_PENDING";
        case XR_SESSION_STATE_EXITING:      return "EXITING";
        default:                            return "UNKNOWN";
      }
    }

    // The actions, as fnvvr's SteamVR bindings for the Touch controllers bind them (openvr/bindings_oculus_touch.json)
    struct BoolBinding {
      VrAction    action;
      const char* name;
      bool        menu;
      const char* path;
    };

    const BoolBinding BoolBindings[] = {
      { VrAction::Sneak,            "sneak",          false, "/user/hand/left/input/thumbstick/click" },
      { VrAction::Vats,             "vats",           false, "/user/hand/right/input/thumbstick/click" },
      { VrAction::Attack,           "attack",         false, "/user/hand/right/input/trigger/value" },
      { VrAction::Magazine,         "magazine",       false, "/user/hand/left/input/trigger/value" },
      { VrAction::Grab,             "grab",           false, "/user/hand/right/input/squeeze/value" },
      { VrAction::TwoHandGrip,      "two_hand_grip",  false, "/user/hand/left/input/squeeze/value" },
      { VrAction::Activate,         "activate",       false, "/user/hand/right/input/a/click" },
      { VrAction::Jump,             "jump",           false, "/user/hand/right/input/b/click" },
      { VrAction::Reload,           "reload",         false, "/user/hand/left/input/x/click" },
      { VrAction::PauseHold,        "pause_hold",     false, "/user/hand/left/input/y/click" },
      { VrAction::MenuSelect,       "select",         true,  "/user/hand/right/input/a/click" },
      { VrAction::MenuBack,         "back",           true,  "/user/hand/right/input/b/click" },
      { VrAction::MenuAlternate,    "alternate",      true,  "/user/hand/left/input/x/click" },
      { VrAction::MenuOption,       "option",         true,  "/user/hand/left/input/y/click" },
      { VrAction::MenuLeftTrigger,  "left_trigger",   true,  "/user/hand/left/input/trigger/value" },
      { VrAction::MenuRightTrigger, "right_trigger",  true,  "/user/hand/right/input/trigger/value" },
      { VrAction::MenuPrevious,     "previous",       true,  "/user/hand/left/input/squeeze/value" },
      { VrAction::MenuNext,         "next",           true,  "/user/hand/right/input/squeeze/value" },
    };

    constexpr uint32_t BoolBindingCount = sizeof(BoolBindings) / sizeof(BoolBindings[0]);

  }


  struct VrOpenXrBackend::Impl {

    // ---- the runtime ----
    HMODULE                     lib = nullptr;
    PFN_xrGetInstanceProcAddr   gipa = nullptr;
    // 02/12: implicit OpenXR API layers chained like the Khronos loader does (d3d9.vrOpenXrLayers; VRCapture, ReShade XR...)
    struct ApiLayer {
      std::string                   name;
      std::wstring                  path;
      HMODULE                       module = nullptr;
      PFN_xrGetInstanceProcAddr     gipa = nullptr;
      PFN_xrCreateApiLayerInstance  create = nullptr;
    };
    bool                          layersWanted = true;
    bool                          layersActive = false;
    PFN_xrGetInstanceProcAddr     rtGipa = nullptr;
    std::vector<ApiLayer>         layers;
    static inline PFN_xrCreateInstance sRtCreate = nullptr;
    bool                        initTried = false, initOk = false;
    XrInstance                  instance = XR_NULL_HANDLE;
    XrSystemId                  system = XR_NULL_SYSTEM_ID;
    std::string                 runtimeName;
    bool                        hasVisibilityMask = false, hasRefreshRate = false;
    XrViewConfigurationView     configViews[2] = { { XR_TYPE_VIEW_CONFIGURATION_VIEW }, { XR_TYPE_VIEW_CONFIGURATION_VIEW } };
    VrExtent                    recommended;
    std::string                 configRuntime;
    float                       fillWait = 0.0f;

#define XRFN(name) PFN_##name name = nullptr;
    XRFN(xrEnumerateInstanceExtensionProperties)
    XRFN(xrCreateInstance)
    XRFN(xrDestroyInstance)
    XRFN(xrGetInstanceProperties)
    XRFN(xrResultToString)
    XRFN(xrGetSystem)
    XRFN(xrGetSystemProperties)
    XRFN(xrEnumerateViewConfigurationViews)
    XRFN(xrEnumerateEnvironmentBlendModes)
    XRFN(xrCreateSession)
    XRFN(xrDestroySession)
    XRFN(xrBeginSession)
    XRFN(xrEndSession)
    XRFN(xrPollEvent)
    XRFN(xrCreateReferenceSpace)
    XRFN(xrDestroySpace)
    XRFN(xrLocateSpace)
    XRFN(xrLocateViews)
    XRFN(xrWaitFrame)
    XRFN(xrBeginFrame)
    XRFN(xrEndFrame)
    XRFN(xrEnumerateSwapchainFormats)
    XRFN(xrCreateSwapchain)
    XRFN(xrDestroySwapchain)
    XRFN(xrEnumerateSwapchainImages)
    XRFN(xrAcquireSwapchainImage)
    XRFN(xrWaitSwapchainImage)
    XRFN(xrReleaseSwapchainImage)
    XRFN(xrStringToPath)
    XRFN(xrPathToString)
    XRFN(xrCreateActionSet)
    XRFN(xrDestroyActionSet)
    XRFN(xrCreateAction)
    XRFN(xrSuggestInteractionProfileBindings)
    XRFN(xrAttachSessionActionSets)
    XRFN(xrCreateActionSpace)
    XRFN(xrSyncActions)
    XRFN(xrGetActionStateBoolean)
    XRFN(xrGetActionStateFloat)
    XRFN(xrGetActionStateVector2f)
    XRFN(xrApplyHapticFeedback)
    XRFN(xrGetCurrentInteractionProfile)
    XRFN(xrEnumerateBoundSourcesForAction)
    XRFN(xrGetInputSourceLocalizedName)
    XRFN(xrGetVisibilityMaskKHR)
    XRFN(xrEnumerateDisplayRefreshRatesFB)
    XRFN(xrGetDisplayRefreshRateFB)
    XRFN(xrCreateHandTrackerEXT)
    XRFN(xrDestroyHandTrackerEXT)
    XRFN(xrLocateHandJointsEXT)
#undef XRFN
    PFN_xrGetVulkanInstanceExtensionsKHR_    xrGetVulkanInstanceExtensionsKHR = nullptr;
    PFN_xrGetVulkanDeviceExtensionsKHR_      xrGetVulkanDeviceExtensionsKHR = nullptr;
    PFN_xrGetVulkanGraphicsDeviceKHR_        xrGetVulkanGraphicsDeviceKHR = nullptr;
    PFN_xrGetVulkanGraphicsRequirementsKHR_  xrGetVulkanGraphicsRequirementsKHR = nullptr;

    // ---- results logged (every non-success, the first 10 of each call then each 500th) ----
    std::mutex                                 logMutex;
    std::unordered_map<std::string, uint32_t>  logCounts;

    // ---- the session ----
    VrGraphicsBinding           binding;
    XrSession                   session = XR_NULL_HANDLE;
    XrSpace                     stage = XR_NULL_HANDLE, view = XR_NULL_HANDLE;
    std::atomic<uint32_t>       state { uint32_t(VrSessionState::Idle) };
    std::atomic<bool>           running { false }, exitEnded { false }, stop { false }, lost { false };
    XrSessionState              xrState = XR_SESSION_STATE_UNKNOWN;
    std::atomic<bool>           recentred { false };
    std::thread                 fillThread;

    // ---- the actions ----
    XrActionSet                 setGame = XR_NULL_HANDLE, setMenu = XR_NULL_HANDLE, setHands = XR_NULL_HANDLE;
    XrAction                    boolActions[BoolBindingCount] = { };
    XrAction                    move = XR_NULL_HANDLE, turn = XR_NULL_HANDLE, navigate = XR_NULL_HANDLE, secondary = XR_NULL_HANDLE;
    XrAction                    gripPose = XR_NULL_HANDLE, aimPose = XR_NULL_HANDLE, haptic = XR_NULL_HANDLE;
    XrAction                    triggerValue = XR_NULL_HANDLE, squeezeValue = XR_NULL_HANDLE, triggerTouch = XR_NULL_HANDLE;
    XrAction                    thumbTouchA = XR_NULL_HANDLE, thumbTouchB = XR_NULL_HANDLE, thumbTouchStick = XR_NULL_HANDLE;
    // 02/12: the Touch Plus's thumbrest (/input/thumbrest/touch), bound only if the runtime takes it
    XrAction                    thumbRest = XR_NULL_HANDLE;
    bool                        thumbRestBound = false;
    XrPath                      handPath[2] = { };
    XrSpace                     gripSpace[2] = { }, aimSpace[2] = { };
    bool                        actionsReady = false;
    std::atomic<uint32_t>       context { uint32_t(VrInputContext::Game) };
    std::mutex                  inputMutex;
    // 06/12 (perf; log 1536-1910: xrSyncActions 20-86 ms 31 times, 'back buffer taken' -> 'input polled' 5-15 ms 163 times): which runtime call
    // the fill thread is in (0 none, 1 xrWaitFrame, 2 xrBeginFrame, 3 xrEndFrame) and since when (QPC), read by pollInput around its sync
    std::atomic<uint32_t>       fillCall { 0 };
    std::atomic<int64_t>        fillCallAt { 0 };
    // 07/12 (perf0712c; d3d9.vrOpenXrInputNoWait, the VR menu's 'Controles: nao esperar o VD'): a poll that finds the fill thread inside
    // xrEndFrame keeps the last sync's buttons/sticks instead of syncing (never two polls in a row); head and hands still located fresh
    std::mutex                  endFrameMutex;
    int64_t                     endFrameFrom = 0, endFrameTo = 0;   // the fill thread's last xrEndFrame (QPC begun / ended)
    bool                        lastPollSkipped = false, haveLastActions = false;
    VrActionState               lastActions;
    float                       lastTrigger[2] = { }, lastGrip[2] = { };
    float                       lastTriggerRaw[2] = { };              // 07/12 (gatilho0712): the trigger's raw value and its isActive
    bool                        lastTriggerActive[2] = { };
    bool                        lastTriggerTouched[2] = { }, lastThumbTouched[2] = { };
    LARGE_INTEGER               lastSyncAt = { };
    int64_t                     skipFillFrom = 0;   // the xrEndFrame the last skip did not wait for (its fillCallAt; 0 = measured)
    LARGE_INTEGER               skipAt = { }, skipWindowAt = { };
    uint32_t                    skipPolls = 0, skipSkipped = 0, skipUnmeasured = 0;
    double                      skipAvoidedMost = 0.0, skipAgeMost = 0.0;
    // pollInput's own pieces over 60 s: syncs, those over 5 ms, their time, the fill thread's call when each began / ended (0..3)
    uint32_t                    syncCalls = 0, syncSlow = 0, syncSlowAtStart[4] = { }, syncSlowAtEnd[4] = { };
    double                      syncSlowMs = 0.0, syncMost = 0.0, handsMs = 0.0, handsMost = 0.0, pollMost = 0.0;
    LARGE_INTEGER               syncWindowAt = { };
    bool                        loggedBindings = false, loggedFirstPoses = false;
    float                       thumbTouchPct[2] = { }, triggerTouchPct[2] = { };
    LARGE_INTEGER               curlTime[2] = { };
    XrPosef                     rawGrip[2] = { };      // 02/12: the controllers' OpenXR grip this poll (for the hand tracking's comparison)
    bool                        rawGripValid[2] = { };
    // 08/12 (fgmodwvr0812, d3d9.vrFrameGenHandCapsules): this poll's aim (with the grip: a frame's hands for its capsules) and its display time
    XrPosef                     rawAim[2] = { };
    bool                        rawAimValid[2] = { };
    XrTime                      rawGripTime = 0;
    // 08/12 (fgmodwvr0812, d3d9.vrFrameGenModwvr): MODWVR's fill mode. fillNow (fill thread -> waitFrame), fillDepth (the 85th percentile
    // of the last 48 ready depths, slots), gameLabel (the display time the game's frame in progress is drawn for), lastGameLabel (game thread)
    std::atomic<bool>           fillNow { false };
    std::atomic<uint32_t>       fillDepth { 2 };
    uint64_t                    fgRealLensPairs = 0;   // 08/12 (fgfix0812): generated pairs through the real frame's lens (session)
    std::atomic<uint32_t>       fillLabelCap { 0 };   // 08/12 (fgfix0812): labels the cap cut (the time wanted more slots)
    uint64_t                    stFillReady5up = 0;     // 08/12 (fgfix0812): reals ready 5+ slots after their take
    std::atomic<int64_t>        gameLabel { 0 };
    XrTime                      lastGameLabel = 0;
    bool                        fillWas = false, fillSlotNow = false;
    uint32_t                    fillLines = 0;
    uint8_t                     fillHist[48] = { };
    uint32_t                    fillHistN = 0, fillHistAt = 0;
    // the shown real frame's grips / aims (fill thread)
    XrPosef                     shownGrip[2] = { }, shownAim[2] = { };
    bool                        shownGripValid[2] = { };
    // 'VR: Stats fg_fill' (statsMutex)
    uint64_t                    stFillSlots = 0, stFillReal = 0, stFillOnTime = 0, stFillLate = 0, stFillEarly = 0, stFillGen = 0, stFillGenDue = 0,
                                stFillGenBetween = 0, stFillGenHeld = 0, stFillRep = 0, stFillRepDue = 0, stFillDepthSwitches = 0;
    uint64_t                    stFillReady[5] = { }, stFillArr[5] = { }, stFillSeq[3][3] = { };
    uint64_t                    stFillCapAsked = 0, stFillCapNoPose = 0, stFillCapNoLocate = 0, stFillLateN = 0;
    uint64_t                    stFgFillLateFwd = 0, stFgFillLateFwdFail = 0;   // 09/12 (fillate0912)
    // 09/12 (fgmath0912): MODWVR's plan (labels planned, pushed by the last label + P/2, k = 17 (none of 16 fit), the planner's sleeps and
    // their ms, the label's slots ahead summed, labels raised to the current slot at the take); the in-slot wait (slots with a real frame
    // labelled for them not done at the slot's start, of those done within 0.75 P, missed, ms waited); pictures with a menu baked in
    uint64_t                    stMwPlanN = 0, stMwPlanPushed = 0, stMwPlanK17 = 0, stMwPlanSleeps = 0, stMwTakeRaised = 0;
    double                      stMwPlanSleepMs = 0.0, stMwPlanK = 0.0;
    uint64_t                    stFsWaitSlots = 0, stFsWaitGot = 0, stFsWaitMiss = 0, stBakedMarked = 0, stFgReturnForget = 0;
    double                      stFsWaitMs = 0.0;
    XrTime                      mwLastLabel = 0;     // (slotMutex) the last label MODWVR's plan made (his 0x120751a0)
    double                      planSleptMs = 0.0;   // (game thread) the planner's last sleep (taken off the update -> take time)
    double                      stFillLateMs = 0.0, stFillArrMs = 0.0, stFillLabelMs = 0.0;
    uint32_t                    fillPrevKind = 3;   // 0 real, 1 generated, 2 repeat, 3 none yet
    // 08/12 (fgmodwvr0812): when each frame is DONE on the GPU (a small thread waits on the timeline semaphore A for each submitted frame;
    // MODWVR's 48 samples are times to a fence, 0x10849d64): its time from the game taking its slot, the 85th percentile of the last 48
    // (fillWorkUs) sets the label: the first slot whose start comes after 'now + that time' (as his planner: now + P85 -> the slot)
    std::thread                 doneThread;
    std::atomic<bool>           doneStop { false };
    std::mutex                  doneMutex;
    std::condition_variable     doneCv;
    std::deque<uint64_t>        donePending;
    struct DoneRec { uint64_t signal = 0; int64_t qpc = 0; } doneRec[64];
    struct { uint64_t signal = 0, frame = 0; } doneHost[64];   // 08/12 (hostasync0812): A value -> the host frame (doneMutex)
    uint32_t                    doneHostAt = 0;
    uint32_t                    doneRecAt = 0;
    uint64_t                    doneErrors = 0, doneDropped = 0;
    float                       fillWorkHist[48] = { };
    uint32_t                    fillWorkN = 0, fillWorkAt = 0;
    std::atomic<int32_t>        fillWorkUs { 0 };
    double                      gamePredMs = 0.0;   // (game thread) the time the frame in progress was predicted done in, from its take
    double                      gameLateMs = 0.0;   // 08/12 (ghost0812): (game thread) how far into its slot the frame in progress was taken (ms)
    // 08/12 (ghost0812, measurement only: 'VR: Stats fgplan'): each shown real frame against MODWVR's plan 0x10846ce0 (his deadline: the
    // first display slot with 'now + p85 <= slot start + 0.6 period - 2 ms', 0x10846cb0 = period x 0.6 [0x10aa2a48], 2.0 ms [0x10aa2bb0],
    // slot start = the QPC right after xrWaitFrame paired with its display time: 0x1087e5c0 / 0x108989b0) and our label (ready by the slot's
    // start); fill thread, statsMutex
    uint64_t                    stPlN = 0, stPlHisEarlier = 0, stPlHisLater = 0, stPlHisOk = 0, stPlHisMiss = 0, stPlOursOk = 0, stPlFrac[5] = { };
    double                      stPlOursMs = 0.0, stPlHisMs = 0.0, stPlReadyMs = 0.0, stPlLateMs = 0.0, stPlP85Ms = 0.0, stPlHisMissMs = 0.0;
    uint64_t                    stFillDoneN = 0, stFillDoneMissing = 0, stFillOver = 0, stFillPredN = 0;
    double                      stFillWorkMs = 0.0, stFillWorkMost = 0.0, stFillPredMs = 0.0, stFillOverMs = 0.0;
    // 08/12 (fgveicmont0812, d3d9.vrFrameGenPlanAtTimer): the plan made at the game's time update (game thread: planner and waitFrame),
    // the time from the update to the take (EMA, ms); the labels before (world against display, 'VR: Stats fgveicmont', statsMutex)
    XrTime                      planNs = 0;
    bool                        planFresh = false;
    bool                        planPlain = false;   // 10/12 (tempo1012): the fresh plan is the plain path's (d3d9.vrLockFrameTimeNoFg)
    double                      planToTakeMs = 0.0;
    XrTime                      lastGameLabel2 = 0;
    uint64_t                    wtSeq = 0;
    uint64_t                    stPlanN = 0, stPlanUsed = 0, stPlanRaised = 0, stPlanCut = 0, stPlanNone = 0, stPlanOff = 0;
    double                      stPlanOffMs = 0.0;
    uint64_t                    stWtN = 0;
    double                      stWtSq = 0.0, stWtMost = 0.0, stWtOldSq = 0.0;
    // (fill thread) a real frame's submitted pose against its views located again for its display time when it is shown (the runtime's
    // prediction over the label's horizon, which the runtime turns away itself; the generated pairs' is head_deg of 'VR: Stats fg_err')
    uint64_t                    stRpN = 0, stRpLagN = 0;
    double                      stRpSq = 0.0, stRpMost = 0.0, stRpLagSum = 0.0, stRpPxSq = 0.0;
    double                      rpLastYaw = 0.0;
    XrTime                      rpLastAt = 0;
    static inline Impl*         s_plan = nullptr;

    // 08/12 (fgveicmont0812, d3d9.vrFrameGenPlanAtTimer): the game's time update asks (game thread) the display time the frame now begun
    // will be drawn for: waitFrame's label (the slot the game will take + the 85th percentile of take -> done, rounded up to a slot) with
    // the take predicted (now + the update -> take time); 0 = not planning (the label at waitFrame as before)
    // 10/12 (tempo1012, d3d9.vrLockFrameTimeNoFg): the plain path's plan, asked at the game's time update when the fill mode made none
    // (game thread): the slot the coming waitFrame will take (now + the update -> take time, the next slot if this one is taken) + the
    // plain depth label; *periodNs = the display period; 0 = not the plain path (SSW, frame gen, cadence lock, not running)
    static int64_t plainPlanHook(int64_t* periodNs) {
      Impl* self = s_plan;
      return self ? int64_t(self->planPlainAtTimer(periodNs)) : 0;
    }

    XrTime planPlainAtTimer(int64_t* periodNs) {
      planFresh = false;
      planPlain = false;
      planSleptMs = 0.0;

      // 10/12 (mwpace1012, d3d9.vrModwvrPacing): the next label is the slot already waited for (the game waited for it after its last
      // hand-over, as MODWVR's game thread in xrWaitFrame), not taken yet; none published yet: the one after the newest
      if (vrModwvrPacingOn()) {
        if (!g_lockNoFg.load(std::memory_order_relaxed) || !running || exitEnded || stop)
          return 0;

        XrTime mwPlan = 0;
        {
          std::lock_guard<std::mutex> lock(slotMutex);

          if (!slotDisplay)
            return 0;

          const XrDuration period = slotPeriod > 0 ? slotPeriod : 11111111;
          mwPlan = gameSlotSeq != slotSeq ? slotDisplay : slotDisplay + period;

          if (periodNs)
            *periodNs = int64_t(period);
        }

        planNs = mwPlan;
        planFresh = true;
        planPlain = true;
        return mwPlan;
      }

      if (!g_lockNoFg.load(std::memory_order_relaxed) || !plainNow.load(std::memory_order_relaxed) || fillNow.load(std::memory_order_relaxed)
       || !running || exitEnded || stop)
        return 0;

      XrTime plan = 0;
      {
        std::lock_guard<std::mutex> lock(slotMutex);

        if (!slotDisplay || !slotQpc.QuadPart)
          return 0;

        const XrDuration period = slotPeriod > 0 ? slotPeriod : 11111111;
        const double P = double(period) * 1e-6;
        double takeAt = qpcMs(slotQpc, qpcNow()) + planToTakeMs;   // (ms from the newest slot's start)

        if (gameSlotSeq == slotSeq)
          takeAt = std::max(takeAt, P);   // (that slot taken already: the game's next take waits for the next one)

        const int64_t takeSlots = std::max<int64_t>(0, int64_t(std::floor(takeAt / P)));
        const int64_t d = int64_t(std::clamp<uint32_t>(plainDepth.load(std::memory_order_relaxed), 1u, 4u));
        plan = slotDisplay + XrDuration(takeSlots + d) * period;

        // 10/12 (latencia1012, d3d9.vrPlainTimeLabel / vrPlainEarlySubmit): the slot from time: the expected take (ms from the newest
        // slot's start) + the 90th percentile of take -> done (+ guard / - slack), at least the slot after the take's own
        const int32_t p90Us = plainDoneP90Us.load(std::memory_order_relaxed);

        if ((g_plainTimeLabel.load(std::memory_order_relaxed) || g_plainEarly.load(std::memory_order_relaxed)) && p90Us > 0) {
          const int64_t k = int64_t(std::ceil((takeAt + double(p90Us) * 1e-3 + plainLabelAdjMs(P)) / P));
          plan = slotDisplay + XrDuration(std::clamp<int64_t>(k, takeSlots + 1, takeSlots + 8)) * period;
        }

        if (periodNs)
          *periodNs = int64_t(period);
      }

      planNs = plan;
      planFresh = true;
      planPlain = true;
      return plan;
    }

    // 10/12 (latencia1012): the time label's adjustment: + the guard (the fill thread's check right after its xrWaitFrame, its jitter); with
    // the early submit - the slack (the runtime takes a frame still on the GPU when it is done that long after the slot's start)
    double plainLabelAdjMs(double P) const {
      if (g_plainEarly.load(std::memory_order_relaxed)) {
        const float s = g_plainEarlySlackMs.load(std::memory_order_relaxed);
        return -(s < 0.0f ? std::max(0.0, 0.6 * P - 2.0) : double(s));
      }

      return double(g_plainTimeGuardMs.load(std::memory_order_relaxed));
    }

    // 10/12 (latencia1012, fill thread): the noted shown frames whose GPU end (A) the done-time thread has seen: split on the QPC clock
    // into the window ('VR: Stats latency'); the plain frames' take -> done times feed the time label's 90th percentile
    static double latMsOf(int64_t a, int64_t b) {
      LARGE_INTEGER x, y;
      x.QuadPart = a;
      y.QuadPart = b;
      return qpcMs(x, y);
    }

    void latResolve() {
      uint32_t keep = 0;

      for (uint32_t i = 0; i < latPendingN; i++) {
        LatRec rc = latPending[i];
        const int64_t done = doneQpcOf(rc.signal);

        if (!done) {
          if (++rc.age <= 90)
            latPending[keep++] = rc;
          else {
            std::lock_guard<std::mutex> lock(statsMutex);
            latWin.noDone++;
          }
          continue;
        }

        const int64_t prevDone = rc.prevSignal ? doneQpcOf(rc.prevSignal) : 0;
        const double P = rc.periodMs > 1.0 ? rc.periodMs : 13.889;
        const double work = latMsOf(rc.took, done);

        if (rc.plain && work > 0.0 && work < 250.0) {
          plainDoneHist[plainDoneAt] = float(work);
          plainDoneAt = (plainDoneAt + 1) % 36;
          plainDoneN = std::min(plainDoneN + 1, 36u);

          if (plainDoneN >= 12) {
            float sorted[36];
            std::copy(plainDoneHist, plainDoneHist + plainDoneN, sorted);
            const uint32_t at = std::min((plainDoneN - 1) * 9 / 10, plainDoneN - 1);
            std::nth_element(sorted, sorted + at, sorted + plainDoneN);
            plainDoneP90Us.store(int32_t(sorted[at] * 1000.0f), std::memory_order_relaxed);
          }
        }

        std::lock_guard<std::mutex> lock(statsMutex);
        LatWin& w = latWin;

        if (w.n >= 2000)
          continue;

        w.n++;
        if (rc.plain) w.plain++;
        if (rc.host)  w.host++;

        if (rc.slotQpc && rc.took)
          w.late.push_back(float(latMsOf(rc.slotQpc, rc.took)));
        if (rc.submit) {
          w.cpu.push_back(float(latMsOf(rc.took, rc.submit)));
          w.tail.push_back(float(latMsOf(rc.submit, done)));
        }
        w.sync.push_back(float(rc.syncMs));
        w.work.push_back(float(work));

        if (prevDone) {
          w.busyTake.push_back(float(std::max(0.0, latMsOf(rc.took, prevDone))));
          if (rc.submit)
            w.busySubmit.push_back(float(std::max(0.0, latMsOf(rc.submit, prevDone))));
          w.own.push_back(float(latMsOf(std::max(prevDone, rc.took), done)));
        }

        if (rc.seen) {
          w.seen.push_back(float(latMsOf(done, rc.seen)));
          w.held.push_back(float(std::max(0.0, latMsOf(rc.seen, rc.shown))));
        }

        if (rc.slotQpc) {
          const double ready = latMsOf(rc.slotQpc, done);   // done, in ms from the start of the slot it was taken in
          w.total.push_back(float(latMsOf(rc.slotQpc, rc.shown)));
          w.dSeenIdeal += std::max(1.0, std::ceil(ready / P));
          w.dEarly3    += std::max(1.0, std::ceil((ready - 3.0) / P));
          w.dEarlyMw   += std::max(1.0, std::ceil((ready - std::max(0.0, 0.6 * P - 2.0)) / P));
        }

        w.label    += double(rc.label);
        w.oldLabel += double(rc.oldLabel ? rc.oldLabel : rc.label);
        w.shownD   += double(rc.shownSlots);
        w.shownDHist[std::min<uint32_t>(rc.shownSlots, 8u)]++;

        if (rc.early) {
          w.early++;
          const double after = latMsOf(rc.shown, done);   // + = still on the GPU that long after this slot took it

          if (after > 0.0) {
            w.earlyAfterSlot++;
            w.earlyAfterMs += after;
          }
        }
      }

      latPendingN = keep;
    }

    // 10/12 (latencia1012): 'avg/p50/p90' of a window's samples (sorted in place)
    static std::string latAvgPct(std::vector<float>& v) {
      if (v.empty())
        return "-";

      double sum = 0.0;
      for (float x : v)
        sum += double(x);

      std::sort(v.begin(), v.end());
      auto at = [&] (double q) { return double(v[std::min<size_t>(size_t(q * double(v.size() - 1) + 0.5), v.size() - 1)]); };
      char text[64];
      std::snprintf(text, sizeof(text), "%.2f/%.2f/%.2f", sum / double(v.size()), at(0.5), at(0.9));
      return text;
    }

    static int64_t planHook() {
      Impl* self = s_plan;
      return self ? int64_t(self->planAtTimer()) : 0;
    }

    // 09/12 (fgmath0912, d3d9.vrFrameGenFillPlanModwvr): MODWVR's plan 0x10846ce0 on the newest slot (slotMutex held). readyMs = the frame's
    // predicted done time, nowMs = now, both in ms from the newest slot's start (slotQpc: right after its xrWaitFrame, his base pair)
    struct MwPlan { XrTime label = 0; int64_t k = 0, kFirst = 0; bool pushed = false; double sleepToMs = 0.0; };

    MwPlan modwvrPlan(double readyMs, double nowMs, XrDuration period) {
      MwPlan mp;
      const double P = double(period) * 1e-6;
      const double slack = 0.6 * P - 2.0;   // (0x10846cb0: P x 0.6 [0x10aa2a48]; 2.0 ms [0x10aa2bb0])
      int64_t k = 1;

      for (int i = 0; i < 16; i++) {   // (his loop: 16 tests, the 17th slot when none fits)
        if (readyMs <= double(k) * P + slack)
          break;
        k++;
      }

      const int64_t kFirst = k;
      XrTime label = slotDisplay + XrDuration(k) * period;

      if (mwLastLabel) {
        for (int i = 0; i < 8; i++) {   // (at least the last label + P/2, up to 8 more slots)
          if (mwLastLabel + period / 2 <= label)
            break;
          label += period;
          k++;
        }
      }

      mp.label = label;
      mp.k = k;
      mp.pushed = k > kFirst;
      // (pushed: the planner sleeps to 'slot start + 0.6 P - 2 ms - p85 - 2 ms', p85 = readyMs - nowMs)
      mp.sleepToMs = mp.pushed ? double(k) * P + slack - (readyMs - nowMs) - 2.0 : 0.0;
      mp.kFirst = kFirst;
      mwLastLabel = label;
      return mp;
    }

    // (its counts, with slotMutex NOT held)
    void noteMwPlan(const MwPlan& mp) {
      std::lock_guard<std::mutex> stats(statsMutex);
      stMwPlanN++;
      stMwPlanK += double(mp.k);
      if (mp.pushed) stMwPlanPushed++;
      if (mp.kFirst >= 17) stMwPlanK17++;
    }

    // (the planner's sleep: Sleep(1) while more than 2.5 ms [0x10c4ff10] is left, else SwitchToThread; never over 250 ms)
    double modwvrPlanSleep(LARGE_INTEGER base, double toMs) {
      const LARGE_INTEGER t0 = qpcNow();

      for (;;) {
        if (stop || exitEnded)
          break;
        const double left = toMs - qpcMs(base, qpcNow());
        if (left <= 0.0 || qpcMs(t0, qpcNow()) > 250.0)
          break;
        if (left > 2.5)
          Sleep(1);
        else
          SwitchToThread();
      }

      const double slept = qpcMs(t0, qpcNow());

      if (slept > 0.0) {
        std::lock_guard<std::mutex> stats(statsMutex);
        stMwPlanSleeps++;
        stMwPlanSleepMs += slept;
      }

      return slept;
    }

    XrTime planAtTimer() {
      planFresh = false;
      planPlain = false;   // 10/12 (tempo1012)
      planSleptMs = 0.0;

      if (!g_fgPlanAtTimer.load(std::memory_order_relaxed) || !g_fgLockFrameTime.load(std::memory_order_relaxed)
       || !fillNow.load(std::memory_order_relaxed) || !running || exitEnded || stop)
        return 0;

      const int32_t us = fillWorkUs.load(std::memory_order_relaxed);
      const bool mw = g_fgFillPlanModwvr.load(std::memory_order_relaxed);
      XrTime plan = 0;
      LARGE_INTEGER sleepBase = { };
      double sleepTo = 0.0;
      MwPlan mwNote;
      {
        std::lock_guard<std::mutex> lock(slotMutex);

        if (!slotDisplay || !slotQpc.QuadPart || (us <= 0 && !mw))
          return 0;

        const XrDuration period = slotPeriod > 0 ? slotPeriod : 11111111;
        const double P = double(period) * 1e-6;
        double takeAt = qpcMs(slotQpc, qpcNow()) + planToTakeMs;   // (ms from the newest slot's start)

        if (gameSlotSeq == slotSeq)
          takeAt = std::max(takeAt, P);   // (that slot taken already: the game's next take waits for the next one)

        if (mw) {
          // 09/12 (fgmath0912): MODWVR's plan; 'now + p85' = the predicted take + the 85th percentile of take -> done (one period before 8)
          mwNote = modwvrPlan(takeAt + (us > 0 ? double(us) * 1e-3 : P), qpcMs(slotQpc, qpcNow()), period);
          const MwPlan& mp = mwNote;
          plan = mp.label;

          if (mp.pushed) {
            sleepBase = slotQpc;
            sleepTo = mp.sleepToMs;
          }
        } else {
          const uint32_t dMax = g_fgFillPlan16.load(std::memory_order_relaxed) ? 16u : 4u;
          const int64_t takeSlots = int64_t(std::floor(takeAt / P));
          const int64_t d = std::clamp<int64_t>(int64_t(std::ceil((takeAt + double(us) * 1e-3) / P)), takeSlots + 1, takeSlots + int64_t(dMax));
          plan = slotDisplay + XrDuration(d) * period;
        }
      }

      if (mwNote.k)
        noteMwPlan(mwNote);

      if (sleepBase.QuadPart)
        planSleptMs = modwvrPlanSleep(sleepBase, sleepTo);

      planNs = plan;
      planFresh = true;
      std::lock_guard<std::mutex> stats(statsMutex);
      stPlanN++;
      return plan;
    }

    // ---- 02/12: real hand tracking (XR_EXT_hand_tracking; XR_EXT_hand_tracking_data_source tells real hands from controllers) ----
    bool                        hasHandExt = false, hasHandSourceExt = false, handSupported = false, handReady = false;
    struct HandTrack {
      XrHandTrackerEXT tracker = XR_NULL_HANDLE;
      float         bone[VrFingerBoneCount] = { };   // smoothed curls of the game's finger bones
      VrFingerCurls summary = { };                    // their per-finger mean
      bool          boneInit = false;
      float         weight = 0.0f;                    // 0 the controller path .. 1 the tracked hand (0.2 s fades)
      VrPose        lastCtrlGrip, lastHandGrip;       // the SteamVR-convention poses last seen of each path
      bool          haveCtrl = false, haveHand = false;
      double        sinceReal = 1e9;                  // s since the joints last came from a real hand
      bool          engaged = false;
      uint32_t      samples = 0;
      // the stats of the last period
      uint32_t      stFrames = 0, stValid = 0, stSrcHand = 0, stSrcCtrl = 0, stSrcNone = 0, stHandPath = 0, stCtrlPath = 0, stErrors = 0, stEngaged = 0;
      double        stCmpPos = 0.0, stCmpAngle = 0.0;
      uint32_t      stCmp = 0;
      VrVector3     stCmpOffset = { };
    };
    HandTrack                   hands[2];
    LARGE_INTEGER               handTime = { }, handStatsAt = { };
    uint32_t                    handStatsQuiet = 0;

    // ---- the slots of the fill thread ----
    std::mutex                  slotMutex;
    std::condition_variable     slotCv;
    uint64_t                    slotSeq = 0, gameSlotSeq = 0;
    XrTime                      slotDisplay = 0;
    XrDuration                  slotPeriod = 0;
    bool                        slotRender = false;
    LARGE_INTEGER               slotQpc = { };

    // ---- the game's frames (ring of our own images) and the swapchains ----
    struct RingImage {
      VkImage        image  = VK_NULL_HANDLE;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      bool           written = false;
    };

    std::mutex                  frameMutex;
    std::condition_variable     frameCv;
    RingImage                   ring[RingSize][2];
    // 02/12 (a398 log: 497 slots / 5 s with the newest frame still on the GPU, 276-358 frames overwritten before shown): with the own queue the
    // ring covers DXVK's GPU backlog (2-3 game frames) plus a completed frame and the one being read: 5 (2987x3215 x 4 bytes = 38 MB a picture,
    // 384 MB for 5 x 2 eyes); 3 on DXVK's queue (799d)
    uint32_t                    ringCount = 3;
    VkFormat                    ringFormat = VK_FORMAT_UNDEFINED;
    VrExtent                    ringExtent;
    uint32_t                    ringGen = 0;
    int32_t                     latest = -1, reading = -1;
    uint64_t                    frameSeq = 0, shownSeq = 0;
    std::array<VrEyeView, 2>    latestViews;
    uint32_t                    latestGen = 0;
    // 01/12 (X2): the frame's display time and its eyes' capture for the generator (0: none captured for it)
    XrTime                      latestDisplay = 0, shownDisplay = 0;
    uint64_t                    latestCapture = 0, shownCapture = 0, lastCapture = 0, shownSignal = 0;
    XrSwapchain                 genChain[2] = { XR_NULL_HANDLE, XR_NULL_HANDLE };
    std::vector<VkImage>        genImages[2];
    VrExtent                    genExtent;
    VkFormat                    genFormat = VK_FORMAT_UNDEFINED;
    bool                        genBroken = false;
    // 02/12 (d44c log: xrCreateSwapchain (generated) XR_ERROR_RUNTIME_FAILURE once, then 'repeats only this session'): tried again every 5 s
    uint32_t                    genChainTries = 0;
    LARGE_INTEGER               genChainFailedAt = { };

    XrSwapchain                 swapchain[2] = { XR_NULL_HANDLE, XR_NULL_HANDLE };
    std::vector<VkImage>        swapImages[2];
    VkFormat                    swapFormat = VK_FORMAT_UNDEFINED, swapFrom = VK_FORMAT_UNDEFINED;
    VrExtent                    swapExtent;
    bool                        swapHasImage = false, swapBroken = false;
    std::array<VrEyeView, 2>    shownViews;
    // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): the HUD's picture per ring slot (submitFrame copies it with the eyes), the quad swapchain
    // (fill thread), the serial uploaded, the shown frame's HUD and the 5 s stats (fill thread)
    RingImage                   ringHud[RingSize];
    VkFormat                    ringHudFormat = VK_FORMAT_UNDEFINED;
    VrExtent                    ringHudExtent;
    uint32_t                    ringHudGen = 0;
    uint64_t                    hudSerial = 0, hudCounter = 0, hudAppear = 0;
    bool                        hudWasShown = false, hudForceNext = false;
    XrSwapchain                 hudChain = XR_NULL_HANDLE;
    std::vector<VkImage>        hudImages;
    VkFormat                    hudChainFormat = VK_FORMAT_UNDEFINED, hudChainFrom = VK_FORMAT_UNDEFINED;
    VrExtent                    hudChainExtent;
    bool                        hudHasImage = false, hudBroken = false, hudVisible = false;
    uint64_t                    hudUploaded = 0, hudAppearShown = 0;
    LARGE_INTEGER               hudStatsAt = { };
    uint64_t                    stHudEnds = 0, stHudQuads = 0, stHudUploads = 0, stHudAcquireFails = 0, stHudSlots = 0, stHudHidden = 0;
    double                      stHudUploadMs = 0.0, stHudUploadMost = 0.0;
    std::vector<int64_t>        formats;

    // ---- Vulkan ----
    struct Vk {
      PFN_vkGetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties = nullptr;
      PFN_vkCreateImage            createImage = nullptr;
      PFN_vkDestroyImage           destroyImage = nullptr;
      PFN_vkGetImageMemoryRequirements getImageMemoryRequirements = nullptr;
      PFN_vkAllocateMemory         allocateMemory = nullptr;
      PFN_vkFreeMemory             freeMemory = nullptr;
      PFN_vkBindImageMemory        bindImageMemory = nullptr;
      PFN_vkCreateCommandPool      createCommandPool = nullptr;
      PFN_vkDestroyCommandPool     destroyCommandPool = nullptr;
      PFN_vkAllocateCommandBuffers allocateCommandBuffers = nullptr;
      PFN_vkResetCommandBuffer     resetCommandBuffer = nullptr;
      PFN_vkBeginCommandBuffer     beginCommandBuffer = nullptr;
      PFN_vkEndCommandBuffer       endCommandBuffer = nullptr;
      PFN_vkCmdPipelineBarrier     cmdPipelineBarrier = nullptr;
      PFN_vkCmdCopyImage           cmdCopyImage = nullptr;
      PFN_vkCreateFence            createFence = nullptr;
      PFN_vkDestroyFence           destroyFence = nullptr;
      PFN_vkWaitForFences          waitForFences = nullptr;
      PFN_vkGetFenceStatus         getFenceStatus = nullptr;
      PFN_vkResetFences            resetFences = nullptr;
      PFN_vkQueueSubmit            queueSubmit = nullptr;
      PFN_vkQueueWaitIdle          queueWaitIdle = nullptr;
    } vk;

    VkCommandPool               pool = VK_NULL_HANDLE;
    VkCommandBuffer             cmds[CmdCount] = { };
    VkFence                     fences[CmdCount] = { };
    bool                        fenceUsed[CmdCount] = { };
    uint32_t                    nextCmd = 0;
    // 02/12 (the 799d log: slots = the game's frames, our copy done 35-45 ms after its submission): the fill thread's own queue (DXVK's
    // graphics family, index 1), its own pool, and two timeline semaphores: A = the game's queue (ring copies), B = ours (swapchain copies,
    // generated pairs). A frame is shown once its copy into the ring is DONE on the GPU, so no slot waits behind the game's GPU work
    bool                        ownQueue = false, ownQueueWanted = false;
    // 02/12 (631b log: every new frame shown a slot or more after its display time): the measured lateness, in periods, added to the
    // display time the game renders for (so its pose is predicted for when the frame is really shown)
    std::atomic<double>         lateBias { 0.0 };
    // 02/12 (VD's SSW): VDXR doubles xrWaitFrame's predictedDisplayPeriod while the runtime's ASW/SSW runs (frame.cpp: AswIsActive ->
    // m_predictedFrameDuration = ideal x 2). In that mode no slot is a repeat if a game frame can be waited for (SSW extrapolates from
    // consecutive frames: a repeat is zero motion, then a jump), the frame gen is off, and the lateness is learnt apart
    std::atomic<bool>           ssw { false };
    double                      lateBiasMode[2] = { 0.0, 0.0 };
    float                       sswWait = 0.6f;
    XrDuration                  idealPeriod = 0;
    uint64_t                    stSswSlots = 0, stSswNew = 0, stSswRepeat = 0, stSswLate = 0, stSswWaited = 0;
    uint64_t                    stSswSwitches = 0;   // 05/12 round 6: the runtime's period doubled / back (VD's SSW Auto engaging, releasing)
    bool                        sswCandidate = false;   // 06/12 round 14 (perf-0512): the other mode's period seen, slots running
    uint32_t                    sswCandidateSlots = 0;
    uint64_t                    stSswBlips = 0;
    double                      stSswWaitMs = 0.0;
    // 06/12 (SSW shakes): the game's slot for the fill thread, its last submitted frame's slot (frameMutex), the GPU wait, the measures
    std::atomic<uint64_t>       gameSlotNow { 0 };
    uint64_t                    submittedSlot = 0;
    PFN_vkWaitSemaphores        waitSemaphores = nullptr;
    uint64_t                    stSswShownAfter[3] = { };   // real frames shown 0 / 1 / 2+ slots after the slot they were begun in
    uint64_t                    stSswRealApart[6] = { };    // consecutive real frames' submitted display times apart, display periods 1..4, 5+
    uint64_t                    stSswSlotApart[6] = { };    // consecutive SSW slots' display times apart (the runtime's own spacing)
    XrTime                      sswLastReal = 0, sswLastSlot = 0;
    uint64_t                    stSswTimeEarly = 0, stSswTimeLate = 0, stSswTimeN = 0;
    double                      stSswTimeDiffMs = 0.0;
    uint64_t                    stSswPoseN = 0;
    double                      stSswPoseMs = 0.0, stSswPoseMost = 0.0;
    double                      stSswOverMs = 0.0, stSswOverMost = 0.0;
    uint64_t                    stSswGaveUp = 0, stSswNothing = 0, stSswBlipsLogged = 0;
    std::atomic<uint32_t>       sswDepth { 1 };   // 06/12 round 2: slots between a frame's begin and its showing (1 or 2), as shown lately
    uint32_t                    depthRun = 0, depthLogs = 0;
    uint64_t                    stSswDepth2Slots = 0, stSswDepthSwitches = 0, stSswSkipped = 0;
    // 06/12 round 3 (frame gen at half rate; VR: Stats fg)
    std::atomic<bool>           fgHalfNow { false };
    bool                        fgWas = false, fgHalfWas = false;
    bool                        fgWantedWas = false, fgWantedHalfWas = false;   // 08/12 (fgmenu2-0812): the 'fg_switch' event (the user's on / off)
    // 08/12 (fgmenu2-0812, d3d9.vrFrameGenMenuPlain): a menu with the frame gen on = the plain path
    bool                        mpOn = false, mpWant = false;
    LARGE_INTEGER               mpSince = { }, mpFrom = { };
    uint64_t                    mpSlots = 0, mpNew = 0, mpRepeat = 0, stMenuPlainSlots = 0;
    uint32_t                    mpLines = 0;
    // 08/12 (fgmath0812, d3d9.vrFrameGenMenuReturnClean): the clean return's wait and its first generated pair
    LARGE_INTEGER               mpReturnAt = { };
    uint64_t                    mpReturnSlots = 0;
    // 08/12 (fgmath0812, 'VR: Stats fg_err'): this slot's generated phase; the pose sent against the pose warped to; the head's prediction
    // (the views located for a generated slot, located again for the same time a slot later); +1/+2 slots that showed the REAL again
    // after a generated one (the world back by that pair's dt); slots held by d3d9.vrFrameGenBusyHold
    uint32_t                    genPhaseNow = 0;
    double                      stErrPoseMm = 0.0, stErrPoseDeg = 0.0;
    uint64_t                    stErrPoseN = 0, stErrHeadN = 0, stErrRepBack = 0, stErrBusyHeld = 0, stErrPanelPairs = 0;
    double                      stErrHeadDegSq = 0.0, stErrHeadDegMost = 0.0, stErrHeadMmSq = 0.0, stErrRepBackMs = 0.0;
    uint64_t                    stErrPanelMask = 0;
    XrTime                      errHeadAt = 0;
    XrPosef                     errHeadPose = { };
    double                      lastGenDtMs = 0.0;
    // 08/12 (fgveic24-0812, d3d9.vrFrameGenVehicleThird): the game's grid at the frame gen's rate (2 = 36 real, 3 = 24 real in a vehicle)
    uint32_t                    fgGrid = 2, vtLines = 0;
    bool                        vtWant = false, vtState = false;
    LARGE_INTEGER               vtSince = { }, vtFrom = { };
    uint64_t                    vtSlots = 0, vtReal = 0, vtGen1 = 0, vtGen2 = 0, vtMiss = 0;
    uint64_t                    stFgThirdSlots = 0, stFgThirdReal = 0, stFgThirdMiss = 0, stFgThirdGen1 = 0, stFgThirdGen2 = 0, stFgThirdRep = 0, stFgThirdSwitches = 0, stFgThirdHeld = 0;
    uint32_t                    fgTick = 0;
    XrTime                      fgLastReal = 0;
    uint64_t                    stFgSlots = 0, stFgReal = 0, stFgGen = 0, stFgRepeat = 0, stFgGenGrid = 0, stFgGenMissing = 0, stFgRealMissing = 0;
    uint64_t                    stFgSkip[8] = { };   // gpu busy, not gameplay, snap turn, too old, no capture, other, drawn for later (round 4), too far (round 4)
    uint64_t                    stFgShown[4] = { };  // 06/12 round 4: real frames shown 1 / 2 / 3+ of the game's slots after their begin
    uint64_t                    stSswShown3 = 0;     // 06/12 round 4: under SSW, shown 3+ slots after their begin (part of shown_later)
    // 07/12 (fgmenu0712; user: "opening any menu of ours, the frame gen flickers after it closes"): the frame gen second by second, the last
    // 3 s written when one of our menus opens and each of the 10 s after it closes ('VR: FG menu watch'); the depth switches counted in
    // 'VR: Stats fg' (their lines stop at 40 a session: the 1654 log's last at L3514)
    struct MenuWatchSecond {
      uint32_t slots = 0, real = 0, gen = 0, rep = 0, shown[4] = { }, switches = 0, busy = 0, notPlay = 0, late = 0, early = 0;
      uint32_t depthMin = 9, depthMax = 0;
    };
    MenuWatchSecond             mwNow, mwRing[3];
    uint32_t                    mwRingN = 0;
    LARGE_INTEGER               mwSecondAt = { };
    bool                        mwMenuWas = false;
    int32_t                     mwAfterClose = 0;    // seconds still to write after a close
    uint32_t                    mwEvents = 0;        // lines written (at most 400 a session)
    uint64_t                    stFgDepthSwitches = 0, stFgMenuSlots = 0;
    // 07/12 (fgveic0712): early frames held, late ones generated forward, the ready depths (VR: Stats fg) and their last 36
    uint64_t                    stFgHeldEarly = 0, stFgLateFwd = 0, stFgLateFwdFail = 0, stFgReady[4] = { };
    uint8_t                     fgReadyHist[36] = { };
    uint32_t                    fgReadyHistN = 0, fgReadyHistAt = 0;
    bool                        genQuiet = false;   // (a late frame's forward try: its skip reasons not counted as slots' skips)
    // 07/12 (fgveic0712c): the last skip's reason (this slot's, for the fg_jolt lines); the last generated pair's views (its swapchains'
    // last released pictures are it while genLastGood); the slot before showed a generated pair; late real frames in a vehicle
    std::string                 genLastWhy;
    XrCompositionLayerProjectionView lastGenViews[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
    bool                        genLastGood = false, prevSlotGen = false;
    uint64_t                    stFgVehLate = 0, stFgVehLateFwd = 0, stFgVehLateHeld = 0, stFgVehLateFail = 0;
    std::unordered_map<std::string, uint32_t> stFgVehLateWhy;
    // 08/12 (fg0812, d3d9.vrFrameGenEarlyLead): the display time of the slot the shown real frame was shown in; generated slots made from
    // an EARLY one with its lead kept (VR: Stats fg early_lead=)
    XrTime                      shownAtDisplay = 0;
    uint64_t                    stFgEarlyLead = 0;
    // 07/12 (f10fg0712): a panel's time with the frame gen on, written at its close: another mod's (the F10) and ours (the VR menu and the
    // other panels with pointers): slots held / generated / skipped, and the head's motion between the shown frame and a generated slot
    // (what a generated frame moves the panel's pixels by, as the world behind them)
    struct PanelFg {
      uint32_t held = 0, generated = 0, skipped = 0, pairs = 0;
      double   moveSum = 0.0, moveMost = 0.0, turnSum = 0.0, turnMost = 0.0, pxPerDeg = 0.0;
      LARGE_INTEGER from = { };
    };
    PanelFg                     pfForeign, pfOurs;
    bool                        pfForeignWas = false, pfOursWas = false;
    uint32_t                    pfLines = 0;
    // 06/12 round 5 (the plain path's depth label; VR: Stats plain)
    std::atomic<bool>           plainNow { false };
    std::atomic<uint32_t>       plainDepth { 2 };
    uint32_t                    gameDepth = 0;   // (game thread) the depth the frame being drawn is for
    uint8_t                     readyHist[36] = { };
    uint32_t                    readyHistN = 0, readyHistAt = 0;
    uint64_t                    stPlainSlots = 0, stPlainNew = 0, stPlainRepeat = 0, stPlainLate = 0, stPlainEarly = 0, stPlainHeld = 0, stPlainDiffN = 0;
    uint64_t                    stPlainReady[5] = { };
    double                      stPlainDiffMs = 0.0;
    // 10/12 (latencia1012, d3d9.vrLatencyTrace / vrPlainTimeLabel / vrPlainEarlySubmit; 'VR: Stats latency')
    LARGE_INTEGER               gameTakeSlotQpc = { };   // (game thread) the start of the slot the frame in progress was taken in
    double                      gameTakePeriodMs = 0.0;  // (game thread) that slot's period
    uint32_t                    gameOldLabel = 0;        // (game thread) the label the old rule (whole-slot depth) gave it
    uint64_t                    latLastSignal = 0;       // (game thread) the previous submitted frame's A value
    struct LatRec {
      uint64_t signal = 0, prevSignal = 0;
      int64_t  slotQpc = 0, took = 0, submit = 0, seen = 0, shown = 0;
      double   syncMs = 0.0, periodMs = 0.0;
      uint32_t label = 0, shownSlots = 0, oldLabel = 0, age = 0;
      bool     early = false, plain = false, host = false;
    };
    LatRec                      latPending[24];          // (fill thread) shown frames waiting for their done time
    uint32_t                    latPendingN = 0;
    float                       plainDoneHist[36] = { };
    uint32_t                    plainDoneN = 0, plainDoneAt = 0;
    std::atomic<int32_t>        plainDoneP90Us { 0 };    // the plain path's 90th percentile of take -> done (us; 0 = not known yet)
    struct LatWin {
      std::vector<float> late, cpu, sync, tail, busyTake, busySubmit, own, seen, held, total, work;
      uint64_t n = 0, noDone = 0, plain = 0, host = 0, early = 0, earlyAfterSlot = 0, dropped = 0, timeLabelled = 0;
      double   label = 0.0, shownD = 0.0, oldLabel = 0.0, dSeenIdeal = 0.0, dEarly0 = 0.0, dEarly3 = 0.0, dEarlyMw = 0.0;
      double   earlyAfterMs = 0.0;
      uint64_t shownDHist[9] = { };
    } latWin;
    bool                        genPrewarmed = false;
    uint64_t                    stFgApart[6] = { };
    uint64_t                    stFgEarly = 0, stFgLate = 0, stFgTimeN = 0, stFgGenN = 0, stFgGpuN = 0;
    double                      stFgTimeDiffMs = 0.0, stFgGenDtMs = 0.0, stFgGenDtMost = 0.0, stFgGpuMs = 0.0;
    uint32_t                    flipWatch = 0;   // the first 36 slots after a switch (VR: Event ssw_flip)
    bool                        flipTo = false;
    uint64_t                    fwNew = 0, fwRepeat = 0, fwLate = 0, fwUneven = 0, fwBlips0 = 0;
    // 02/12: d3d9.vrOpenXrFovMargin, degrees added on each side of the eyes' field of view (rendered and submitted wider: no edge when a
    // repeated or generated frame is turned by the runtime)
    float                       fovMargin = 0.0f;
    bool                        loggedMargin = false;
    uint32_t                    ownQueueIndex = 0;
    LARGE_INTEGER               lastBSubmit = { };
    uint32_t                    failRow = 0;
    VkQueue                     queueB = VK_NULL_HANDLE;
    VkCommandPool               poolB = VK_NULL_HANDLE;
    VkCommandBuffer             cmdsB[CmdCount] = { };
    VkFence                     fencesB[CmdCount] = { };
    bool                        fenceUsedB[CmdCount] = { };
    uint32_t                    nextCmdB = 0;
    VkSemaphore                 semA = VK_NULL_HANDLE, semB = VK_NULL_HANDLE;
    uint64_t                    valueA = 0;
    std::atomic<uint64_t>       valueB { 0 };
    PFN_vkGetDeviceQueue        getDeviceQueue = nullptr;
    PFN_vkCreateSemaphore       createSemaphore = nullptr;
    PFN_vkDestroySemaphore      destroySemaphore = nullptr;
    PFN_vkGetSemaphoreCounterValue getSemaphoreCounterValue = nullptr;
    // 02/12: GPU time of the game-side copies (ring + the frame gen's picture), per frame
    PFN_vkCreateQueryPool       createQueryPool = nullptr;
    PFN_vkDestroyQueryPool      destroyQueryPool = nullptr;
    PFN_vkCmdResetQueryPool     cmdResetQueryPool = nullptr;
    PFN_vkCmdWriteTimestamp     cmdWriteTimestamp = nullptr;
    PFN_vkGetQueryPoolResults   getQueryPoolResults = nullptr;
    VkQueryPool                 queries = VK_NULL_HANDLE;
    bool                        queryUsed[CmdCount] = { };
    double                      timestampNs = 1.0;
    // per ring slot: the frame in it
    struct SlotMeta {
      uint64_t                 seq = 0, signal = 0, capture = 0;
      XrTime                   display = 0;
      std::array<VrEyeView, 2> views;
      uint32_t                 gen = 0;
      RideNote                 ride;   // 04/12: the vehicle camera's heading when it was drawn
      VrYawNote                yaw;    // 10/12 (yawwarp1012): the game camera's own yaw when it was drawn (d3d9.vrRepeatYawWarp)
      uint64_t                 slot = 0;      // 06/12 (SSW one ahead): the fill slot the game began it in
      LARGE_INTEGER            took = { };    // 06/12: when the game took that slot (its poses are read just after)
      uint64_t                 readySlot = 0; // 06/12 round 5: the first slot the fill thread saw it done on the GPU
      uint32_t                 depth = 0;     // 06/12 round 5: the plain label's depth it was drawn for (0 = none)
      VrSlotCam                cam;           // 07/12 (heli0712): the camera it was drawn from (vr_slot_motion.cpp)
      XrPosef                  grip[2] = { }, aim[2] = { };   // 08/12 (fgmodwvr0812): the controllers at its display time (hand capsules)
      bool                     gripValid[2] = { };
      double                   predMs = 0.0;   // 08/12 (fgmodwvr0812): the fill label's predicted time to done, from 'took' (0 = slot depth)
      double                   lateMs = 0.0;   // 08/12 (ghost0812): how far into its slot it was taken (ms; the fill label's 'late')
      // 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): drawn by the external upscaler the async way (MODWVR's): its host frame and slot
      // (the ring holds nothing of it yet: the fill thread composes the host's output into it when it shows it), the overlay set drawn for
      // it, the frame gen's picture the fill thread fills from the output (0: the old way, the eyes copied into the ring by submitFrame)
      uint64_t                 hostFrame = 0;
      uint32_t                 hostSlot = 0;
      int32_t                  overlaySet = -1;
      VkImage                  hostFinal[2] = { };
      // 10/12 (latencia1012): the start of the slot it was taken in, its submitFrame, flush-and-lock time, the previous frame's A value,
      // the first fill check that saw it done (QPC), the slot period and the old rule's label
      int64_t                  latSlotQpc = 0, latSubmit = 0, latSeen = 0;
      uint64_t                 latPrev = 0;
      double                   latSyncMs = 0.0, latPeriodMs = 0.0;
      uint32_t                 latOldLabel = 0;
      // 11/12 (hudquad1012): the HUD shown with this frame, a new picture in ringHud[slot] (its serial, 0: none), the serial of the picture
      // made when the HUD last appeared (the quad waits for it), the ringHud images it belongs to
      bool                     hudShown = false;
      uint64_t                 hudSerial = 0, hudAppear = 0;
      uint32_t                 hudGen = 0;
    } meta[RingSize];
    // 04/12 (d3d9.vrRideReproject): the newest frame's vehicle heading (written with frameMutex), the shown frame's (fill thread)
    RideNote                    rideLatest, rideShown;
    // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): the newest frame's yaw note (frameMutex) and the shown frame's, its picture kept or not (fill thread)
    VrYawNote                   yawLatest, yawShown;
    XrTime                      yawLatestDisplay = 0;
    bool                        yawSrcOk = false;
    VrSlotCam                   slotMotionShownCam;   // 07/12 (heli0712): the shown frame's camera (fill thread)
    XrTime                      rideLatestDisplay = 0;
    uint64_t                    stRideRepeat = 0, stRideLate = 0, stRideSkipped = 0, stRideFresh = 0;
    // 04/12 d (d3d9.vrRideCadence): the slot count, the newest frame's arrival (first slot it was ready), the last shown, the grid
    uint64_t                    cadSlot = 0, cadArrivedSeq = 0, cadArrivedSlot = 0, cadShownSlot = 0;
    uint32_t                    cadHeldFor = 0, cadN = 1, cadVotes = 0;
    bool                        cadHost36Was = false;   // 05/12 round 4 (d3d9.vrUpscalerHostCadence36)
    double                      cadGap = 1.0;   // the arrivals' spacing in slots, averaged
    uint64_t                    stCadHeld = 0, stCadArr[6] = { }, stCadShown[6] = { }, stCadOnSlots = 0;
    double                      stRideSum = 0.0, stRideMost = 0.0, stRideSigned = 0.0;
    VkPhysicalDeviceMemoryProperties memProps = { };
    bool                        vkReady = false;

    // ---- 5 s statistics (fill thread) ----
    LARGE_INTEGER               statsSince = { };
    uint64_t                    stSlots = 0, stFresh = 0, stRepeat = 0, stEmpty = 0, stNoRender = 0, stGameFrames = 0, stDropped = 0;
    uint64_t                    stWaitFail = 0, stEndFail = 0, stLateFrames = 0, stGameWaits = 0;
    double                      stWaitToEnd = 0.0, stWaitToEndMost = 0.0, stGameWaitMs = 0.0, stWaitFrameMs = 0.0;
    uint64_t                    stGenerated = 0, stGenBySit[4] = { }, stSkipBySit[4] = { }, stFinalMissed = 0;
    double                      stGpuMs = 0.0, stLockMs = 0.0, stLockMost = 0.0;
    double                      stPart[6] = { };
    uint64_t                    stParts = 0, lastPartsFrom = 0;
    // 02/12: the slot's steps (begin, generate, acquire + wait, record + submit, release, end), sum and longest; our copy's GPU finish
    static constexpr uint32_t   StepCount = 6;
    double                      stStepMs[StepCount] = { }, stStepMost[StepCount] = { };
    int32_t                     copyPending = -1;
    LARGE_INTEGER               copySubmitted = { };
    uint64_t                    stCopies = 0, stCopyLateSlot = 0, stGpuNotDone = 0, stCopyGpuCount = 0;
    double                      stCopyGpu = 0.0, stCopyGpuMost = 0.0;
    double                      stCopyDoneMs = 0.0, stCopyDoneMost = 0.0;
    double                      gameWorkEma = 0.0;
    LARGE_INTEGER               gameTook = { };
    uint64_t                    stLocks = 0;
    std::unordered_map<std::string, uint32_t> stSkipReasons;
    std::mutex                  statsMutex;

    // =================================================================================================================

    bool xrOk(XrResult r, const char* what) {
      if (r == XR_SUCCESS)
        return true;

      uint32_t n;
      {
        std::lock_guard<std::mutex> lock(logMutex);
        n = ++logCounts[what];
      }

      if (n <= 10 || n % 500 == 0) {
        char name[XR_MAX_RESULT_STRING_SIZE] = { };

        if (!xrResultToString || !instance || XR_FAILED(xrResultToString(instance, r, name)))
          std::snprintf(name, sizeof(name), "XrResult");

        std::string line = str::format("VR: OpenXR: ", what, " returned ", name, " (", int32_t(r), ")", n > 10 ? str::format(", ", n, " times so far") : std::string());

        if (XR_FAILED(r))
          Logger::err(line);
        else
          Logger::info(line);
      }

      return XR_SUCCEEDED(r);
    }

    template<typename T>
    void load(T& fn, const char* name) {
      fn = nullptr;
      PFN_xrVoidFunction p = nullptr;

      if (gipa && XR_SUCCEEDED(gipa(instance, name, &p)))
        fn = reinterpret_cast<T>(p);
    }

    // ---- the runtime's JSON: d3d9.vrOpenXrRuntime, XR_RUNTIME_JSON, the 32-bit registry's ActiveRuntime, VDXR's 32-bit ----
    std::vector<std::pair<std::wstring, const char*>> runtimeCandidates() {
      std::vector<std::pair<std::wstring, const char*>> list;

      if (!configRuntime.empty())
        list.push_back({ widen(configRuntime), "d3d9.vrOpenXrRuntime" });

      wchar_t env[MAX_PATH * 2] = { };
      if (GetEnvironmentVariableW(L"XR_RUNTIME_JSON", env, DWORD(std::size(env))) && env[0])
        list.push_back({ env, "XR_RUNTIME_JSON" });

      HKEY key = nullptr;
      if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", 0, KEY_READ | KEY_WOW64_32KEY, &key) == ERROR_SUCCESS) {
        wchar_t value[MAX_PATH * 2] = { };
        DWORD size = sizeof(value) - sizeof(wchar_t), type = 0;

        if (RegQueryValueExW(key, L"ActiveRuntime", nullptr, &type, reinterpret_cast<BYTE*>(value), &size) == ERROR_SUCCESS && type == REG_SZ && value[0])
          list.push_back({ value, "the 32-bit registry's ActiveRuntime" });

        RegCloseKey(key);
      }

      list.push_back({ L"C:\\Program Files\\Virtual Desktop Streamer\\OpenXR\\virtualdesktop-openxr-32.json", "Virtual Desktop's default path" });
      return list;
    }

    // The library_path of a runtime manifest (relative to the manifest's folder when not absolute)
    std::wstring libraryFromJson(const std::wstring& json) {
      HANDLE file = CreateFileW(json.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);

      if (file == INVALID_HANDLE_VALUE)
        return std::wstring();

      std::string text;
      char buffer[4096];
      DWORD read = 0;

      while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read)
        text.append(buffer, read);

      CloseHandle(file);

      size_t key = text.find("\"library_path\"");
      if (key == std::string::npos)
        return std::wstring();

      size_t colon = text.find(':', key + 14);
      size_t open  = colon == std::string::npos ? std::string::npos : text.find('"', colon);
      if (open == std::string::npos)
        return std::wstring();

      std::string value;
      for (size_t i = open + 1; i < text.size() && text[i] != '"'; i++) {
        if (text[i] == '\\' && i + 1 < text.size()) {
          i++;
          value += text[i] == '/' ? '/' : text[i];
        } else {
          value += text[i];
        }
      }

      std::wstring lib = widen(value);
      bool absolute = lib.size() > 2 && (lib[1] == L':' || (lib[0] == L'\\' && lib[1] == L'\\'));

      if (!absolute) {
        size_t slash = json.find_last_of(L"\\/");
        lib = (slash == std::wstring::npos ? std::wstring() : json.substr(0, slash + 1)) + lib;
      }

      return lib;
    }


    // ---- implicit API layers (what the Khronos loader would do) ----
    static std::string readFileText(const std::wstring& path) {
      std::string text;
      HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);

      if (file == INVALID_HANDLE_VALUE)
        return text;

      char buffer[4096];
      DWORD read = 0;

      while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read)
        text.append(buffer, read);

      CloseHandle(file);
      return text;
    }

    // The string value of "key" in a JSON text (first match from 'from'); found tells whether the key is there
    static std::string jsonString(const std::string& text, const char* key, bool& found, size_t from = 0) {
      found = false;
      size_t k = text.find(std::string("\"") + key + "\"", from);
      if (k == std::string::npos)
        return std::string();

      size_t colon = text.find(':', k + std::strlen(key) + 2);
      if (colon == std::string::npos)
        return std::string();

      size_t open = text.find_first_not_of(" \t\r\n", colon + 1);
      if (open == std::string::npos || text[open] != '"')
        return std::string();

      std::string value;
      for (size_t i = open + 1; i < text.size() && text[i] != '"'; i++) {
        if (text[i] == '\\' && i + 1 < text.size())
          i++;
        value += text[i];
      }

      found = true;
      return value;
    }

    static XrResult XRAPI_CALL layerTerminator(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo*, XrInstance* out) {
      return sRtCreate ? sRtCreate(info, out) : XR_ERROR_RUNTIME_FAILURE;
    }

    void discoverLayers() {
      layers.clear();

      if (!layersWanted) {
        Logger::info("VR: OpenXR: API layers off (d3d9.vrOpenXrLayers = False)");
        return;
      }

      char off[8] = { };
      if (GetEnvironmentVariableA("FNVVR_NO_XR_LAYERS", off, sizeof(off)) && off[0] && off[0] != '0') {
        Logger::info("VR: OpenXR: API layers off (environment FNVVR_NO_XR_LAYERS)");
        return;
      }

      struct Root { HKEY hive; const char* label; };
      const Root roots[] = { { HKEY_LOCAL_MACHINE, "HKLM" }, { HKEY_CURRENT_USER, "HKCU" } };

      for (const auto& root : roots) {
        HKEY key = nullptr;

        if (RegOpenKeyExW(root.hive, L"SOFTWARE\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit", 0, KEY_READ | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS)
          continue;

        for (DWORD index = 0; ; index++) {
          wchar_t valueName[MAX_PATH * 2] = { };
          DWORD nameLen = DWORD(std::size(valueName)), type = 0, data = 1, dataSize = sizeof(data);
          LONG r = RegEnumValueW(key, index, valueName, &nameLen, nullptr, &type, reinterpret_cast<BYTE*>(&data), &dataSize);

          if (r == ERROR_NO_MORE_ITEMS)
            break;
          if (r != ERROR_SUCCESS && r != ERROR_MORE_DATA)
            continue;

          std::wstring json = valueName;
          for (auto& c : json)
            if (c == L'/') c = L'\\';

          if (type != REG_DWORD || r != ERROR_SUCCESS) {
            Logger::info(str::format("VR: OpenXR: layer skipped (", root.label, " value is not a DWORD): '", narrow(json), "'"));
            continue;
          }

          if (data != 0) {
            Logger::info(str::format("VR: OpenXR: layer skipped (disabled in the registry, ", root.label, "): '", narrow(json), "'"));
            continue;
          }

          std::string text = readFileText(json);
          if (text.empty()) {
            Logger::warn(str::format("VR: OpenXR: layer skipped (manifest unreadable): '", narrow(json), "'"));
            continue;
          }

          bool f = false;
          std::string name = jsonString(text, "name", f);
          std::string lib  = jsonString(text, "library_path", f);

          if (!f || lib.empty()) {
            Logger::warn(str::format("VR: OpenXR: layer skipped (no library_path): '", narrow(json), "'"));
            continue;
          }

          if (name.empty())
            name = narrow(json);

          std::string disableEnv = jsonString(text, "disable_environment", f);
          if (f && !disableEnv.empty() && GetEnvironmentVariableA(disableEnv.c_str(), nullptr, 0)) {
            Logger::info(str::format("VR: OpenXR: layer skipped (", disableEnv, " is set): ", name, " '", narrow(json), "'"));
            continue;
          }

          std::string enableEnv = jsonString(text, "enable_environment", f);
          if (f && !enableEnv.empty() && !GetEnvironmentVariableA(enableEnv.c_str(), nullptr, 0)) {
            Logger::info(str::format("VR: OpenXR: layer skipped (", enableEnv, " is not set): ", name, " '", narrow(json), "'"));
            continue;
          }

          std::string negotiateName = "xrNegotiateLoaderApiLayerInterface";
          size_t fn = text.find("\"functions\"");
          if (fn != std::string::npos) {
            std::string renamed = jsonString(text, "xrNegotiateLoaderApiLayerInterface", f, fn);
            if (f && !renamed.empty())
              negotiateName = renamed;
          }

          std::wstring dll = widen(lib);
          for (auto& c : dll)
            if (c == L'/') c = L'\\';

          bool absolute = dll.size() > 2 && (dll[1] == L':' || (dll[0] == L'\\' && dll[1] == L'\\'));
          if (!absolute) {
            size_t slash = json.find_last_of(L"\\/");
            dll = (slash == std::wstring::npos ? std::wstring() : json.substr(0, slash + 1)) + dll;
          }

          bool dup = false;
          for (const auto& l : layers)
            dup |= (l.name == name);
          if (dup) {
            Logger::info(str::format("VR: OpenXR: layer skipped (already listed): ", name, " '", narrow(json), "'"));
            continue;
          }

          if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
            Logger::warn(str::format("VR: OpenXR: layer skipped (DLL missing): ", name, " '", narrow(dll), "'"));
            continue;
          }

          HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
          if (!module) {
            Logger::warn(str::format("VR: OpenXR: layer skipped (did not load, error ", GetLastError(), "; a 64-bit DLL cannot load here): ", name, " '", narrow(dll), "'"));
            continue;
          }

          auto negotiate = reinterpret_cast<PFN_xrNegotiateLoaderApiLayerInterface>(GetProcAddress(module, negotiateName.c_str()));
          if (!negotiate) {
            Logger::warn(str::format("VR: OpenXR: layer skipped (no ", negotiateName, "): ", name, " '", narrow(dll), "'"));
            FreeLibrary(module);
            continue;
          }

          XrNegotiateLoaderInfo info = { };
          info.structType          = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
          info.structVersion       = XR_LOADER_INFO_STRUCT_VERSION;
          info.structSize          = sizeof(info);
          info.minInterfaceVersion = 1;
          info.maxInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
          info.minApiVersion       = XR_MAKE_VERSION(1, 0, 0);
          info.maxApiVersion       = XR_MAKE_VERSION(1, 0x3ff, 0xfff);

          XrNegotiateApiLayerRequest request = { };
          request.structType    = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST;
          request.structVersion = XR_API_LAYER_INFO_STRUCT_VERSION;
          request.structSize    = sizeof(request);

          XrResult nr = negotiate(&info, name.c_str(), &request);
          if (XR_FAILED(nr) || !request.getInstanceProcAddr || !request.createApiLayerInstance) {
            Logger::warn(str::format("VR: OpenXR: layer skipped (negotiation failed, ", int32_t(nr), "): ", name, " '", narrow(dll), "'"));
            FreeLibrary(module);
            continue;
          }

          ApiLayer layer;
          layer.name   = name;
          layer.path   = dll;
          layer.module = module;
          layer.gipa   = request.getInstanceProcAddr;
          layer.create = request.createApiLayerInstance;
          layers.push_back(layer);
          Logger::info(str::format("VR: OpenXR: layer found and negotiated (", root.label, "): ", name, " '", narrow(dll), "', interface ",
            request.layerInterfaceVersion, ", API ", XR_VERSION_MAJOR(request.layerApiVersion), ".", XR_VERSION_MINOR(request.layerApiVersion)));
        }

        RegCloseKey(key);
      }

      if (!layers.empty()) {
        std::string order;
        for (const auto& l : layers)
          order += (order.empty() ? "" : " -> ") + l.name;
        Logger::info(str::format("VR: OpenXR: API layer chain (first called first): ", order, " -> runtime"));
      }
    }

    // xrCreateInstance through the layer chain (the first layer's createApiLayerInstance, the runtime last); any failure = the runtime directly
    XrResult createInstanceChained(const XrInstanceCreateInfo* create, XrInstance* out) {
      if (!layersActive || layers.empty())
        return xrCreateInstance(create, out);

      std::vector<XrApiLayerNextInfo> chain(layers.size() + 1);

      for (size_t i = 0; i <= layers.size(); i++) {
        XrApiLayerNextInfo& n = chain[i];
        n.structType    = XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO;
        n.structVersion = XR_API_LAYER_NEXT_INFO_STRUCT_VERSION;
        n.structSize    = sizeof(XrApiLayerNextInfo);
        n.next          = i < layers.size() ? &chain[i + 1] : nullptr;

        if (i < layers.size()) {
          std::strncpy(n.layerName, layers[i].name.c_str(), XR_MAX_API_LAYER_NAME_SIZE - 1);
          // each layer calls the NEXT entry's functions: entry i holds layer i+1's (or the runtime's)
          n.nextGetInstanceProcAddr    = i + 1 < layers.size() ? layers[i + 1].gipa : rtGipa;
          n.nextCreateApiLayerInstance = i + 1 < layers.size() ? layers[i + 1].create : &Impl::layerTerminator;
        } else {
          std::strncpy(n.layerName, "runtime", XR_MAX_API_LAYER_NAME_SIZE - 1);
          n.nextGetInstanceProcAddr    = rtGipa;
          n.nextCreateApiLayerInstance = &Impl::layerTerminator;
        }
      }

      XrApiLayerCreateInfo lci = { };
      lci.structType    = XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO;
      lci.structVersion = XR_API_LAYER_CREATE_INFO_STRUCT_VERSION;
      lci.structSize    = sizeof(lci);
      lci.nextInfo      = &chain[0];

      XrInstance made = XR_NULL_HANDLE;
      XrResult r = layers[0].create(create, &lci, &made);

      if (XR_SUCCEEDED(r) && made != XR_NULL_HANDLE) {
        *out = made;
        gipa = layers[0].gipa;
        Logger::info(str::format("VR: OpenXR: instance created through ", layers.size(), " API layer(s): all xr calls pass the layers"));
        return r;
      }

      Logger::warn(str::format("VR: OpenXR: the API layer chain refused the instance (", int32_t(r), "); falling back to the runtime directly, no layers"));
      layersActive = false;
      gipa = rtGipa;
      return xrCreateInstance(create, out);
    }

    bool loadRuntime() {
      for (const auto& candidate : runtimeCandidates()) {
        std::wstring dll = libraryFromJson(candidate.first);

        if (dll.empty()) {
          Logger::warn(str::format("VR: OpenXR: no runtime manifest readable at '", narrow(candidate.first), "' (", candidate.second, ")"));
          continue;
        }

        HMODULE module = LoadLibraryW(dll.c_str());

        if (!module) {
          Logger::warn(str::format("VR: OpenXR: the runtime '", narrow(dll), "' (", candidate.second, ") did not load, error ", GetLastError(),
            " (a 64-bit runtime cannot load into this 32-bit game)"));
          continue;
        }

        auto negotiate = reinterpret_cast<PFN_xrNegotiateLoaderRuntimeInterface>(GetProcAddress(module, "xrNegotiateLoaderRuntimeInterface"));

        if (!negotiate) {
          Logger::warn(str::format("VR: OpenXR: '", narrow(dll), "' has no xrNegotiateLoaderRuntimeInterface"));
          FreeLibrary(module);
          continue;
        }

        XrNegotiateLoaderInfo info = { };
        info.structType          = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
        info.structVersion       = XR_LOADER_INFO_STRUCT_VERSION;
        info.structSize          = sizeof(info);
        info.minInterfaceVersion = 1;
        info.maxInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
        info.minApiVersion       = XR_MAKE_VERSION(1, 0, 0);
        info.maxApiVersion       = XR_MAKE_VERSION(1, 0x3ff, 0xfff);

        XrNegotiateRuntimeRequest request = { };
        request.structType    = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST;
        request.structVersion = XR_RUNTIME_INFO_STRUCT_VERSION;
        request.structSize    = sizeof(request);

        XrResult r = negotiate(&info, &request);

        if (XR_FAILED(r) || !request.getInstanceProcAddr) {
          Logger::warn(str::format("VR: OpenXR: negotiating with '", narrow(dll), "' failed (", int32_t(r), ")"));
          FreeLibrary(module);
          continue;
        }

        lib    = module;
        gipa   = request.getInstanceProcAddr;
        rtGipa = request.getInstanceProcAddr;
        discoverLayers();
        layersActive = !layers.empty();
        Logger::info(str::format("VR: OpenXR: runtime '", narrow(dll), "' loaded (manifest '", narrow(candidate.first), "', from ", candidate.second,
          "), loader interface ", request.runtimeInterfaceVersion, ", API ", XR_VERSION_MAJOR(request.runtimeApiVersion), ".",
          XR_VERSION_MINOR(request.runtimeApiVersion), ".", XR_VERSION_PATCH(request.runtimeApiVersion), " (no Khronos loader: FNVVR chains the implicit API layers itself, ", layers.size(), " found)"));
        return true;
      }

      Logger::err("VR: OpenXR: no 32-bit OpenXR runtime could be loaded (is Virtual Desktop's streamer installed?)");
      return false;
    }

    bool initialize() {
      if (initTried)
        return initOk;

      initTried = true;

      if (!loadRuntime())
        return false;

      load(xrEnumerateInstanceExtensionProperties, "xrEnumerateInstanceExtensionProperties");
      load(xrCreateInstance, "xrCreateInstance");

      if (!xrEnumerateInstanceExtensionProperties || !xrCreateInstance) {
        Logger::err("VR: OpenXR: the runtime gives no xrCreateInstance");
        return false;
      }
      sRtCreate = xrCreateInstance;

      uint32_t count = 0;
      xrOk(xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr), "xrEnumerateInstanceExtensionProperties");
      std::vector<XrExtensionProperties> props(count, { XR_TYPE_EXTENSION_PROPERTIES });
      xrOk(xrEnumerateInstanceExtensionProperties(nullptr, count, &count, props.data()), "xrEnumerateInstanceExtensionProperties");

      std::string list;
      bool hasVulkan = false, hasVisibility = false, hasRefresh = false, hasHand = false, hasHandSource = false;
      bool hasQpcTime = false;   // 10/12 (mwpace1012): XR_KHR_win32_convert_performance_counter_time, the poses' age (only with d3d9.vrModwvrPacing)

      for (const auto& p : props) {
        list += str::format(list.empty() ? "" : ", ", p.extensionName, " v", p.extensionVersion);
        hasVulkan     |= !std::strcmp(p.extensionName, "XR_KHR_vulkan_enable");
        hasVisibility |= !std::strcmp(p.extensionName, "XR_KHR_visibility_mask");
        hasRefresh    |= !std::strcmp(p.extensionName, "XR_FB_display_refresh_rate");
        hasHand       |= !std::strcmp(p.extensionName, XR_EXT_HAND_TRACKING_EXTENSION_NAME);
        hasHandSource |= !std::strcmp(p.extensionName, XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);
        hasQpcTime    |= !std::strcmp(p.extensionName, "XR_KHR_win32_convert_performance_counter_time");
      }

      Logger::info(str::format("VR: OpenXR: the runtime's extensions (", count, "): ", list));

      if (!hasVulkan) {
        Logger::err("VR: OpenXR: the runtime has no XR_KHR_vulkan_enable, the OpenXR backend cannot work on DXVK's Vulkan device");
        return false;
      }

      std::vector<const char*> enabled = { "XR_KHR_vulkan_enable" };
      if (hasVisibility) enabled.push_back("XR_KHR_visibility_mask");
      if (hasRefresh)    enabled.push_back("XR_FB_display_refresh_rate");
      hasQpcTime = hasQpcTime && vrModwvrPacingOn();   // 10/12 (mwpace1012; before the hand tracking's: its retry pops only those)
      if (hasQpcTime)    enabled.push_back("XR_KHR_win32_convert_performance_counter_time");

      // 02/12: real hand tracking (d3d9.vrHandTracking): the joints when the controllers are put down
      hasHandExt       = hasHand && vrHandTrackingOn();
      hasHandSourceExt = hasHandExt && hasHandSource;
      if (hasHandExt)       enabled.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
      if (hasHandSourceExt) enabled.push_back(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);
      Logger::info(str::format("VR: Hand tracking: the runtime ", hasHand ? "offers" : "does NOT offer", " XR_EXT_hand_tracking, ",
        hasHandSource ? "offers" : "does NOT offer", " XR_EXT_hand_tracking_data_source; d3d9.vrHandTracking ", vrHandTrackingOn() ? "True" : "False",
        hasHandExt ? str::format(": enabled", hasHandSourceExt ? " (with the data source: real hands told from controllers)" : " (no data source: real hands = controllers not tracked)")
                   : std::string(": not enabled (controllers only)")));

      XrInstanceCreateInfo create = { XR_TYPE_INSTANCE_CREATE_INFO };
      std::strncpy(create.applicationInfo.applicationName, "Fallout New Vegas (FNVVR)", XR_MAX_APPLICATION_NAME_SIZE - 1);
      create.applicationInfo.applicationVersion = 1;
      std::strncpy(create.applicationInfo.engineName, "FNVVR DXVK", XR_MAX_ENGINE_NAME_SIZE - 1);
      create.applicationInfo.engineVersion = 1;
      create.applicationInfo.apiVersion    = XR_MAKE_VERSION(1, 0, 0);
      create.enabledExtensionCount = uint32_t(enabled.size());
      create.enabledExtensionNames = enabled.data();

      if (!xrOk(createInstanceChained(&create, &instance), "xrCreateInstance")) {
        if (!hasHandExt)
          return false;

        // 02/12: never lose VR to the hand tracking: the instance again without its extensions
        Logger::warn("VR: Hand tracking: the instance was refused with the hand tracking extensions; again without them (controllers only)");
        while (!enabled.empty() && (!std::strcmp(enabled.back(), XR_EXT_HAND_TRACKING_EXTENSION_NAME) || !std::strcmp(enabled.back(), XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME)))
          enabled.pop_back();
        hasHandExt = hasHandSourceExt = false;
        create.enabledExtensionCount = uint32_t(enabled.size());

        if (!xrOk(createInstanceChained(&create, &instance), "xrCreateInstance"))
          return false;
      }

#define XRLOAD(name) load(name, #name);
      XRLOAD(xrDestroyInstance) XRLOAD(xrGetInstanceProperties) XRLOAD(xrResultToString) XRLOAD(xrGetSystem) XRLOAD(xrGetSystemProperties)
      XRLOAD(xrEnumerateViewConfigurationViews) XRLOAD(xrEnumerateEnvironmentBlendModes) XRLOAD(xrCreateSession) XRLOAD(xrDestroySession)
      XRLOAD(xrBeginSession) XRLOAD(xrEndSession) XRLOAD(xrPollEvent) XRLOAD(xrCreateReferenceSpace) XRLOAD(xrDestroySpace)
      XRLOAD(xrLocateSpace) XRLOAD(xrLocateViews) XRLOAD(xrWaitFrame) XRLOAD(xrBeginFrame) XRLOAD(xrEndFrame)
      XRLOAD(xrEnumerateSwapchainFormats) XRLOAD(xrCreateSwapchain) XRLOAD(xrDestroySwapchain) XRLOAD(xrEnumerateSwapchainImages)
      XRLOAD(xrAcquireSwapchainImage) XRLOAD(xrWaitSwapchainImage) XRLOAD(xrReleaseSwapchainImage) XRLOAD(xrStringToPath)
      XRLOAD(xrPathToString) XRLOAD(xrCreateActionSet) XRLOAD(xrDestroyActionSet) XRLOAD(xrCreateAction)
      XRLOAD(xrSuggestInteractionProfileBindings) XRLOAD(xrAttachSessionActionSets) XRLOAD(xrCreateActionSpace) XRLOAD(xrSyncActions)
      XRLOAD(xrGetActionStateBoolean) XRLOAD(xrGetActionStateFloat) XRLOAD(xrGetActionStateVector2f) XRLOAD(xrApplyHapticFeedback)
      XRLOAD(xrGetCurrentInteractionProfile) XRLOAD(xrEnumerateBoundSourcesForAction) XRLOAD(xrGetInputSourceLocalizedName)
#undef XRLOAD
      load(xrGetVulkanInstanceExtensionsKHR, "xrGetVulkanInstanceExtensionsKHR");
      load(xrGetVulkanDeviceExtensionsKHR, "xrGetVulkanDeviceExtensionsKHR");
      load(xrGetVulkanGraphicsDeviceKHR, "xrGetVulkanGraphicsDeviceKHR");
      load(xrGetVulkanGraphicsRequirementsKHR, "xrGetVulkanGraphicsRequirementsKHR");

      if (hasVisibility)
        load(xrGetVisibilityMaskKHR, "xrGetVisibilityMaskKHR");

      if (vrModwvrPacingOn()) {   // 10/12 (mwpace1012)
        PFN_xrVoidFunction qpcFn = nullptr;
        if (!hasQpcTime || !gipa || XR_FAILED(gipa(instance, "xrConvertWin32PerformanceCounterToTimeKHR", &qpcFn)))
          qpcFn = nullptr;
        vrModwvrPacingSetConvert(reinterpret_cast<void*>(qpcFn), uint64_t(instance));
      }

      if (hasRefresh) {
        load(xrEnumerateDisplayRefreshRatesFB, "xrEnumerateDisplayRefreshRatesFB");
        load(xrGetDisplayRefreshRateFB, "xrGetDisplayRefreshRateFB");
      }

      if (hasHandExt) {
        load(xrCreateHandTrackerEXT, "xrCreateHandTrackerEXT");
        load(xrDestroyHandTrackerEXT, "xrDestroyHandTrackerEXT");
        load(xrLocateHandJointsEXT, "xrLocateHandJointsEXT");

        if (!xrCreateHandTrackerEXT || !xrLocateHandJointsEXT) {
          Logger::err("VR: Hand tracking: the runtime gives no xrCreateHandTrackerEXT / xrLocateHandJointsEXT: controllers only");
          hasHandExt = hasHandSourceExt = false;
        }
      }

      hasVisibilityMask = xrGetVisibilityMaskKHR != nullptr;
      hasRefreshRate    = xrEnumerateDisplayRefreshRatesFB && xrGetDisplayRefreshRateFB;

      if (!xrGetSystem || !xrCreateSession || !xrWaitFrame || !xrBeginFrame || !xrEndFrame || !xrCreateSwapchain || !xrSyncActions
       || !xrGetVulkanInstanceExtensionsKHR || !xrGetVulkanDeviceExtensionsKHR || !xrGetVulkanGraphicsDeviceKHR || !xrGetVulkanGraphicsRequirementsKHR) {
        Logger::err("VR: OpenXR: the runtime is missing core or Vulkan functions");
        return false;
      }

      XrInstanceProperties ip = { XR_TYPE_INSTANCE_PROPERTIES };
      if (xrGetInstanceProperties && xrOk(xrGetInstanceProperties(instance, &ip), "xrGetInstanceProperties")) {
        runtimeName = ip.runtimeName;
        Logger::info(str::format("VR: OpenXR: instance created, runtime '", ip.runtimeName, "' ", XR_VERSION_MAJOR(ip.runtimeVersion), ".",
          XR_VERSION_MINOR(ip.runtimeVersion), ".", XR_VERSION_PATCH(ip.runtimeVersion), "; enabled: XR_KHR_vulkan_enable",
          hasVisibilityMask ? ", XR_KHR_visibility_mask" : "", hasRefreshRate ? ", XR_FB_display_refresh_rate" : ""));
      }

      XrSystemGetInfo sys = { XR_TYPE_SYSTEM_GET_INFO };
      sys.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;

      if (!xrOk(xrGetSystem(instance, &sys, &system), "xrGetSystem")) {
        Logger::err("VR: OpenXR: no headset (is Virtual Desktop connected?)");
        return false;
      }

      XrSystemProperties sp = { XR_TYPE_SYSTEM_PROPERTIES };
      XrSystemHandTrackingPropertiesEXT handProps = { XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT };
      if (hasHandExt)
        sp.next = &handProps;
      bool spOk = xrGetSystemProperties && xrOk(xrGetSystemProperties(instance, system, &sp), "xrGetSystemProperties");

      if (hasHandExt) {
        handSupported = spOk && handProps.supportsHandTracking;
        Logger::info(str::format("VR: Hand tracking: the system ", handSupported ? "supports" : "does NOT support", " hand tracking (XrSystemHandTrackingPropertiesEXT.supportsHandTracking = ",
          spOk ? (handProps.supportsHandTracking ? "1" : "0") : "unread", ")", handSupported ? "" : ": controllers only (in the Quest, Settings > Movement tracking > Hand tracking on)"));
      }

      if (spOk)
        Logger::info(str::format("VR: OpenXR: system '", sp.systemName, "' (vendor ", sp.vendorId, "), largest swapchain ", sp.graphicsProperties.maxSwapchainImageWidth,
          "x", sp.graphicsProperties.maxSwapchainImageHeight, ", ", sp.graphicsProperties.maxLayerCount, " layers, orientation tracked ",
          sp.trackingProperties.orientationTracking ? "yes" : "no", ", position tracked ", sp.trackingProperties.positionTracking ? "yes" : "no"));

      uint32_t viewCount = 0;
      if (xrOk(xrEnumerateViewConfigurationViews(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount, nullptr), "xrEnumerateViewConfigurationViews")
       && viewCount == 2
       && xrOk(xrEnumerateViewConfigurationViews(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &viewCount, configViews), "xrEnumerateViewConfigurationViews")) {
        recommended.width  = configViews[0].recommendedImageRectWidth;
        recommended.height = configViews[0].recommendedImageRectHeight;
        Logger::info(str::format("VR: OpenXR: recommended eye size ", configViews[0].recommendedImageRectWidth, "x", configViews[0].recommendedImageRectHeight,
          " (right ", configViews[1].recommendedImageRectWidth, "x", configViews[1].recommendedImageRectHeight, "), largest ",
          configViews[0].maxImageRectWidth, "x", configViews[0].maxImageRectHeight));
      } else {
        Logger::err(str::format("VR: OpenXR: the stereo view configuration has ", viewCount, " views"));
      }

      if (xrEnumerateEnvironmentBlendModes) {
        uint32_t n = 0;
        XrEnvironmentBlendMode modes[8] = { };
        if (xrOk(xrEnumerateEnvironmentBlendModes(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &n, modes), "xrEnumerateEnvironmentBlendModes")) {
          std::string m;
          for (uint32_t i = 0; i < n; i++)
            m += str::format(i ? ", " : "", int32_t(modes[i]));
          Logger::info(str::format("VR: OpenXR: environment blend modes: ", m, " (OPAQUE = 1 used)"));
        }
      }

      initOk = true;
      return true;
    }

    // ---- Vulkan helpers ----
    bool loadVulkan() {
      auto gipaVk = binding.getInstanceProcAddr;
      if (!gipaVk)
        return false;

      auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipaVk(binding.instance, "vkGetDeviceProcAddr"));
      vk.getPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipaVk(binding.instance, "vkGetPhysicalDeviceMemoryProperties"));

      if (!gdpa || !vk.getPhysicalDeviceMemoryProperties)
        return false;

      auto ld = [&] (auto& target, const char* name) {
        target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(gdpa(binding.device, name));
        return target != nullptr;
      };

      bool ok = ld(vk.createImage, "vkCreateImage") & ld(vk.destroyImage, "vkDestroyImage")
        & ld(vk.getImageMemoryRequirements, "vkGetImageMemoryRequirements") & ld(vk.allocateMemory, "vkAllocateMemory")
        & ld(vk.freeMemory, "vkFreeMemory") & ld(vk.bindImageMemory, "vkBindImageMemory")
        & ld(vk.createCommandPool, "vkCreateCommandPool") & ld(vk.destroyCommandPool, "vkDestroyCommandPool")
        & ld(vk.allocateCommandBuffers, "vkAllocateCommandBuffers") & ld(vk.resetCommandBuffer, "vkResetCommandBuffer")
        & ld(vk.beginCommandBuffer, "vkBeginCommandBuffer") & ld(vk.endCommandBuffer, "vkEndCommandBuffer")
        & ld(vk.cmdPipelineBarrier, "vkCmdPipelineBarrier") & ld(vk.cmdCopyImage, "vkCmdCopyImage")
        & ld(vk.createFence, "vkCreateFence") & ld(vk.destroyFence, "vkDestroyFence") & ld(vk.waitForFences, "vkWaitForFences") & ld(vk.getFenceStatus, "vkGetFenceStatus")
        & ld(vk.resetFences, "vkResetFences") & ld(vk.queueSubmit, "vkQueueSubmit") & ld(vk.queueWaitIdle, "vkQueueWaitIdle");

      if (!ok)
        return false;

      vk.getPhysicalDeviceMemoryProperties(binding.physicalDevice, &memProps);

      VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
      poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      poolInfo.queueFamilyIndex = binding.queueFamilyIndex;

      if (vk.createCommandPool(binding.device, &poolInfo, nullptr, &pool) != VK_SUCCESS)
        return false;

      VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      alloc.commandPool = pool;
      alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      alloc.commandBufferCount = CmdCount;

      if (vk.allocateCommandBuffers(binding.device, &alloc, cmds) != VK_SUCCESS)
        return false;

      for (uint32_t i = 0; i < CmdCount; i++) {
        VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (vk.createFence(binding.device, &fenceInfo, nullptr, &fences[i]) != VK_SUCCESS)
          return false;
      }

      // the fill thread's pool (its own queue, or DXVK's under the lock)
      alloc.commandPool = VK_NULL_HANDLE;

      if (vk.createCommandPool(binding.device, &poolInfo, nullptr, &poolB) != VK_SUCCESS)
        return false;

      alloc.commandPool = poolB;

      if (vk.allocateCommandBuffers(binding.device, &alloc, cmdsB) != VK_SUCCESS)
        return false;

      for (uint32_t i = 0; i < CmdCount; i++) {
        VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (vk.createFence(binding.device, &fenceInfo, nullptr, &fencesB[i]) != VK_SUCCESS)
          return false;
      }

      if (ld(createQueryPool, "vkCreateQueryPool") & ld(destroyQueryPool, "vkDestroyQueryPool") & ld(cmdResetQueryPool, "vkCmdResetQueryPool")
        & ld(cmdWriteTimestamp, "vkCmdWriteTimestamp") & ld(getQueryPoolResults, "vkGetQueryPoolResults")) {
        auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipaVk(binding.instance, "vkGetPhysicalDeviceProperties"));
        VkPhysicalDeviceProperties dp = { };
        if (props)
          props(binding.physicalDevice, &dp);
        timestampNs = dp.limits.timestampPeriod > 0.0f ? dp.limits.timestampPeriod : 1.0;
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = CmdCount * 2;
        if (!dp.limits.timestampComputeAndGraphics || createQueryPool(binding.device, &qi, nullptr, &queries) != VK_SUCCESS)
          queries = VK_NULL_HANDLE;
      }

      bool semOk = ld(getDeviceQueue, "vkGetDeviceQueue") & ld(createSemaphore, "vkCreateSemaphore") & ld(destroySemaphore, "vkDestroySemaphore");
      if (!ld(getSemaphoreCounterValue, "vkGetSemaphoreCounterValue"))
        ld(getSemaphoreCounterValue, "vkGetSemaphoreCounterValueKHR");

      if (!ld(waitSemaphores, "vkWaitSemaphores"))   // 06/12 (SSW one ahead): the fill thread woken by the GPU itself
        ld(waitSemaphores, "vkWaitSemaphoresKHR");

      if (!semOk || !getSemaphoreCounterValue)
        return false;

      for (VkSemaphore* sem : { &semA, &semB }) {
        VkSemaphoreTypeCreateInfo type = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        type.initialValue = 0;
        VkSemaphoreCreateInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type };

        if (createSemaphore(binding.device, &info, nullptr, sem) != VK_SUCCESS)
          return false;
      }

      uint32_t family = 0, index = 0;
      ownQueue = ownQueueWanted && dxvkVrExtraQueue(family, index) && family == binding.queueFamilyIndex && index != binding.queueIndex;
      ownQueueIndex = index;

      if (ownQueue)
        getDeviceQueue(binding.device, family, index, &queueB);

      ownQueue = ownQueue && queueB;
      vrFrameGenSetQueue(ownQueue ? queueB : VK_NULL_HANDLE, semA, semB);

      if (!ownQueue)
        queueB = binding.queue;

      // 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): the async way needs this thread's own queue (the host's output composed into the
      // ring here, never by the game's thread) and the compose pass; told to the host side before it starts (else the old way)
      if (vrUpscalerHostAsyncWanted()) {
        std::string why = ownQueue ? std::string() : std::string("no own queue for the fill thread (d3d9.vrOpenXrOwnQueue)");
        const bool presenter = ownQueue && vrHostPresentInit(binding.device, family, CmdCount, memProps, why);
        vrUpscalerHostAsyncSetPresenter(presenter);
        Logger::info(presenter
          ? std::string("VR: hostasync: the fill thread's compose pass is ready (the host's output + the frame's overlays into the ring, read when shown)")
          : str::format("VR: hostasync: NO presenter (", why, "): the external upscaler stays in the old way (same-frame wait + copy back)"));
      }

      Logger::info(ownQueue
        ? str::format("VR: OpenXR: the fill thread has its OWN queue (family ", family, ", index ", index, "): the runtime's frames never wait behind the game's GPU work")
        : std::string(ownQueueWanted ? "VR: OpenXR: no second queue in the graphics family: the fill thread shares DXVK's queue (799d's path, no semaphores)"
                                     : "VR: OpenXR: the fill thread shares DXVK's queue, locked (799d's path, no semaphores; d3d9.vrOpenXrOwnQueue off)"));

      vkReady = true;
      return true;
    }

    // 06/12 (perf): pollInput's sync noted; one line every 60 s: how many syncs were slow and what the fill thread was in then
    void noteSync(double ms, uint32_t atStart, uint32_t atEnd) {
      LARGE_INTEGER now = qpcNow();

      if (!syncWindowAt.QuadPart)
        syncWindowAt = now;

      syncCalls++;
      syncMost = std::max(syncMost, ms);

      if (ms > 5.0) {
        syncSlow++;
        syncSlowMs += ms;
        syncSlowAtStart[atStart & 3]++;
        syncSlowAtEnd[atEnd & 3]++;
      }

      if (qpcMs(syncWindowAt, now) < 60000.0)
        return;

      static uint32_t lines = 0;

      if (lines++ < 300)
        Logger::info(str::format("VR: OpenXR: input over 60 s: ", syncCalls, " syncs, ", syncSlow, " over 5 ms (", syncSlow ? syncSlowMs / syncSlow : 0.0,
          " ms avg, the longest ", syncMost, " ms); the fill thread when those began: none ", syncSlowAtStart[0], ", xrWaitFrame ", syncSlowAtStart[1],
          ", xrBeginFrame ", syncSlowAtStart[2], ", xrEndFrame ", syncSlowAtStart[3], "; when they ended: none ", syncSlowAtEnd[0], ", xrWaitFrame ",
          syncSlowAtEnd[1], ", xrBeginFrame ", syncSlowAtEnd[2], ", xrEndFrame ", syncSlowAtEnd[3], "; hand tracking ", syncCalls ? handsMs / syncCalls : 0.0,
          " ms a poll (the longest ", handsMost, "), the whole poll at most ", pollMost, " ms"));

      syncWindowAt = now;
      syncCalls = syncSlow = 0;
      std::fill(std::begin(syncSlowAtStart), std::end(syncSlowAtStart), 0u);
      std::fill(std::begin(syncSlowAtEnd), std::end(syncSlowAtEnd), 0u);
      syncSlowMs = syncMost = handsMs = handsMost = pollMost = 0.0;
    }

    // The fill thread's queue: no lock with its own queue, DXVK's lock otherwise
    void lockFill() {
      if (!ownQueue)
        lockTimed();
    }

    void unlockFill() {
      if (!ownQueue)
        binding.unlockQueue();
    }

    bool counterAtLeast(VkSemaphore sem, uint64_t value) {
      if (!ownQueue)
        return true;

      uint64_t now = 0;
      return !value || (getSemaphoreCounterValue(binding.device, sem, &now) == VK_SUCCESS && now >= value);
    }

    // 08/12 (hostasync0812): a ring slot's frame done: the game's queue (A) and, drawn by the host the async way, the host's output too
    // (OUT seen on the CPU: the fill thread never waits for the host; MODWVR's presenter takes the newest frame whose fence is done)
    bool slotDone(int32_t k) {
      if (!counterAtLeast(semA, meta[k].signal))
        return false;

      return !meta[k].hostFrame || vrUpscalerHostAsyncOutDone(meta[k].hostFrame, meta[k].hostSlot);
    }

    // The fill thread's command buffer (its own pool)
    VkCommandBuffer beginCmdB(uint32_t& index) {
      index = nextCmdB;
      nextCmdB = (nextCmdB + 1) % CmdCount;

      if (int32_t(index) == copyPending)
        copyPending = -1;

      if (fenceUsedB[index]) {
        if (vk.waitForFences(binding.device, 1, &fencesB[index], VK_TRUE, 1'000'000'000ull) != VK_SUCCESS)
          Logger::warn("VR: OpenXR: a fill copy's command buffer was still busy after 1 s");
        vk.resetFences(binding.device, 1, &fencesB[index]);
        fenceUsedB[index] = false;
      }

      vk.resetCommandBuffer(cmdsB[index], 0);
      VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
      begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vk.beginCommandBuffer(cmdsB[index], &begin);
      return cmdsB[index];
    }

    // Submitted on the fill thread's queue: waits A >= waitA (the frame's ring copy, already done), signals B (the next value)
    bool submitCmdB(uint32_t index, uint64_t waitA, VkSemaphore waitOther = VK_NULL_HANDLE, uint64_t waitOtherValue = 0) {
      vk.endCommandBuffer(cmdsB[index]);

      if (!ownQueue) {
        // (799d's way: DXVK's queue, locked by the fill thread, no semaphores)
        VkSubmitInfo plain = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        plain.commandBufferCount = 1;
        plain.pCommandBuffers = &cmdsB[index];
        VkResult r = vk.queueSubmit(binding.queue, 1, &plain, fencesB[index]);
        fenceUsedB[index] = r == VK_SUCCESS;
        if (r != VK_SUCCESS)
          Logger::err(str::format("VR: OpenXR: vkQueueSubmit of a fill copy failed (", int32_t(r), ")"));
        return r == VK_SUCCESS;
      }

      // (hang guard: a wait only on a value not yet reached; B only ever waits on A values seen DONE on the host)
      if (waitA && counterAtLeast(semA, waitA))
        waitA = 0;

      uint64_t signal = valueB + 1;
      // 08/12 (hostasync0812): with the host's output read, its OUT value waited on the GPU too (already reached: no stall; the
      // host's writes made visible, as MODWVR's presenter waits his helper's fence)
      VkSemaphore waitSems[2] = { };
      uint64_t waitValues[2] = { };
      VkPipelineStageFlags stages[2] = { };
      uint32_t waits = 0;

      if (waitA) {
        // (10/12 latencia1012: every stage - the early submit's frame is still on the GPU here and the yaw warp's keep / the frame diagnostics
        //  read the ring with shaders; before, a value not reached yet never came here)
        waitSems[waits] = semA;
        waitValues[waits] = waitA;
        stages[waits++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      }

      if (waitOther && waitOtherValue) {
        waitSems[waits] = waitOther;
        waitValues[waits] = waitOtherValue;
        stages[waits++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      }

      VkTimelineSemaphoreSubmitInfo timeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
      timeline.waitSemaphoreValueCount = waits;
      timeline.pWaitSemaphoreValues = waitValues;
      timeline.signalSemaphoreValueCount = 1;
      timeline.pSignalSemaphoreValues = &signal;
      VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline };
      submit.waitSemaphoreCount = waits;
      submit.pWaitSemaphores = waitSems;
      submit.pWaitDstStageMask = stages;
      submit.commandBufferCount = 1;
      submit.pCommandBuffers = &cmdsB[index];
      submit.signalSemaphoreCount = 1;
      submit.pSignalSemaphores = &semB;
      VkResult r = vk.queueSubmit(queueB, 1, &submit, fencesB[index]);
      fenceUsedB[index] = r == VK_SUCCESS;

      if (r == VK_SUCCESS) {
        valueB = signal;
        lastBSubmit = qpcNow();
      } else {
        Logger::err(str::format("VR: OpenXR: vkQueueSubmit of a fill copy failed (", int32_t(r), ")"));
      }

      return r == VK_SUCCESS;
    }

    // A command buffer to record (its last use waited for). Called with DXVK's queue locked only, so one pool serves both threads.
    VkCommandBuffer beginCmd(uint32_t& index) {
      index = nextCmd;
      nextCmd = (nextCmd + 1) % CmdCount;

      if (fenceUsed[index]) {
        if (vk.waitForFences(binding.device, 1, &fences[index], VK_TRUE, 1'000'000'000ull) != VK_SUCCESS)
          Logger::warn("VR: OpenXR: a copy's command buffer was still busy after 1 s");
        vk.resetFences(binding.device, 1, &fences[index]);
        fenceUsed[index] = false;
      }

      if (queries && queryUsed[index]) {
        uint64_t stamps[2] = { };
        if (getQueryPoolResults(binding.device, queries, index * 2, 2, sizeof(stamps), stamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
          double ms = double(stamps[1] - stamps[0]) * timestampNs * 1e-6;
          std::lock_guard<std::mutex> lock(statsMutex);
          stCopyGpu += ms;
          stCopyGpuMost = std::max(stCopyGpuMost, ms);
          stCopyGpuCount++;
        }
        queryUsed[index] = false;
      }

      vk.resetCommandBuffer(cmds[index], 0);
      VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
      begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vk.beginCommandBuffer(cmds[index], &begin);

      if (queries) {
        cmdResetQueryPool(cmds[index], queries, index * 2, 2);
        cmdWriteTimestamp(cmds[index], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, index * 2);
      }

      return cmds[index];
    }

    // On DXVK's queue (locked by the caller): waits B (all of the fill thread's reads of the ring so far), signals A (returned in signalOut)
    bool submitCmd(uint32_t index, uint64_t* signalOut = nullptr) {
      if (queries) {
        cmdWriteTimestamp(cmds[index], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, index * 2 + 1);
        queryUsed[index] = true;
      }

      vk.endCommandBuffer(cmds[index]);

      if (!ownQueue) {
        // (799d's way: one queue, no semaphores)
        VkSubmitInfo plain = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        plain.commandBufferCount = 1;
        plain.pCommandBuffers = &cmds[index];
        VkResult r = vk.queueSubmit(binding.queue, 1, &plain, fences[index]);
        fenceUsed[index] = r == VK_SUCCESS;
        if (r != VK_SUCCESS)
          Logger::err(str::format("VR: OpenXR: vkQueueSubmit of a copy failed (", int32_t(r), ")"));
        if (signalOut)
          *signalOut = 0;
        return r == VK_SUCCESS;
      }

      uint64_t waitB = valueB;

      // (hang guard: no wait on a value already reached; a B value still pending after 500 ms is logged and not waited for)
      if (waitB && counterAtLeast(semB, waitB)) {
        waitB = 0;
      } else if (waitB && lastBSubmit.QuadPart && qpcMs(lastBSubmit, qpcNow()) > 500.0) {
        static uint32_t told = 0;
        if (told++ < 10)
          Logger::warn(str::format("VR: OpenXR: own queue: the fill thread's value ", waitB, " still pending 500 ms after its last submission: the game's copy does not wait for it"));
        waitB = 0;
      }

      uint64_t signal = valueA + 1;
      VkTimelineSemaphoreSubmitInfo timeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
      timeline.waitSemaphoreValueCount = waitB ? 1 : 0;
      timeline.pWaitSemaphoreValues = &waitB;
      timeline.signalSemaphoreValueCount = 1;
      timeline.pSignalSemaphoreValues = &signal;
      VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
      VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline };
      submit.waitSemaphoreCount = waitB ? 1 : 0;
      submit.pWaitSemaphores = &semB;
      submit.pWaitDstStageMask = &stage;
      submit.commandBufferCount = 1;
      submit.pCommandBuffers = &cmds[index];
      submit.signalSemaphoreCount = 1;
      submit.pSignalSemaphores = &semA;
      VkResult r = vk.queueSubmit(binding.queue, 1, &submit, fences[index]);
      fenceUsed[index] = r == VK_SUCCESS;

      if (r == VK_SUCCESS) {
        valueA = signal;
        if (signalOut)
          *signalOut = signal;
      }

      if (r != VK_SUCCESS)
        Logger::err(str::format("VR: OpenXR: vkQueueSubmit of a copy failed (", int32_t(r), ")"));

      return r == VK_SUCCESS;
    }

    // 11/12 (hudquad1012): one image of our own for the HUD's picture (transfer only, device local)
    bool makeHudImage(VkFormat format, VrExtent extent, RingImage& img) {
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType   = VK_IMAGE_TYPE_2D;
      info.format      = format;
      info.extent      = { extent.width, extent.height, 1 };
      info.mipLevels   = 1;
      info.arrayLayers = 1;
      info.samples     = VK_SAMPLE_COUNT_1_BIT;
      info.tiling      = VK_IMAGE_TILING_OPTIMAL;
      info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (vk.createImage(binding.device, &info, nullptr, &img.image) != VK_SUCCESS)
        return false;

      VkMemoryRequirements req;
      vk.getImageMemoryRequirements(binding.device, img.image, &req);
      uint32_t type = UINT32_MAX;

      for (uint32_t i = 0; i < memProps.memoryTypeCount && type == UINT32_MAX; i++) {
        if ((req.memoryTypeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
          type = i;
      }

      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = req.size;
      alloc.memoryTypeIndex = type;

      return type != UINT32_MAX && vk.allocateMemory(binding.device, &alloc, nullptr, &img.memory) == VK_SUCCESS
        && vk.bindImageMemory(binding.device, img.image, img.memory, 0) == VK_SUCCESS;
    }

    void destroyRingHud() {
      for (auto& img : ringHud) {
        if (img.image)  vk.destroyImage(binding.device, img.image, nullptr);
        if (img.memory) vk.freeMemory(binding.device, img.memory, nullptr);
        img = RingImage();
      }

      ringHudFormat = VK_FORMAT_UNDEFINED;
      ringHudExtent = VrExtent();
    }

    // With DXVK's queue locked (the game thread's submitFrame): the HUD's ring images for a new picture size / format (the old ones freed once
    // the GPU is done with them; the fill thread never reads a frame of the old ones: their gen differs)
    bool createRingHud(VkFormat format, VrExtent extent) {
      if (ringHud[0].image) {
        vk.queueWaitIdle(binding.queue);

        for (int i = 0; i < 1000 && !counterAtLeast(semB, valueB); i++)
          Sleep(1);
      }

      destroyRingHud();
      ringHudGen++;

      for (uint32_t k = 0; k < RingSize; k++) {
        if (!makeHudImage(format, extent, ringHud[k])) {
          Logger::err("VR: HUD quad: the HUD's ring images could not be made: the HUD stays drawn into the eyes");
          destroyRingHud();
          g_hudQuadRefused = true;
          return false;
        }
      }

      ringHudFormat = format;
      ringHudExtent = extent;
      Logger::info(str::format("VR: HUD quad: the HUD's ring made: ", RingSize, " images ", extent.width, "x", extent.height, ", format ", int32_t(format)));
      return true;
    }

    // 11/12 (hudquad1012): fill thread, DXVK's queue locked
    void destroyHudChain() {
      if (hudChain)
        xrOk(xrDestroySwapchain(hudChain), "xrDestroySwapchain (HUD quad)");

      hudChain = XR_NULL_HANDLE;
      hudImages.clear();
      hudChainFormat = hudChainFrom = VK_FORMAT_UNDEFINED;
      hudChainExtent = VrExtent();
      hudHasImage = false;
      hudUploaded = 0;
    }

    void hudQuadRefuse(const std::string& why) {
      if (!g_hudQuadRefused.exchange(true))
        Logger::warn(str::format("VR: HUD quad: ", why, ": the HUD goes back to being drawn into the eyes (the old composition) for this session"));
    }

    bool ensureHudChain(VkFormat from, VrExtent extent) {
      if (hudChain && hudChainFrom == from && hudChainExtent.width == extent.width && hudChainExtent.height == extent.height)
        return true;

      if (hudBroken || formats.empty())
        return false;

      destroyHudChain();
      VkFormat format = swapchainFormatFor(from);

      if (format == VK_FORMAT_UNDEFINED) {
        hudBroken = true;
        hudQuadRefuse(str::format("the runtime takes no swapchain format for the HUD's format ", int32_t(from)));
        return false;
      }

      XrSwapchainCreateInfo info = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
      info.usageFlags  = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
      info.format      = int64_t(format);
      info.sampleCount = 1;
      info.width       = extent.width;
      info.height      = extent.height;
      info.faceCount   = 1;
      info.arraySize   = 1;
      info.mipCount    = 1;
      XrResult r = xrCreateSwapchain(session, &info, &hudChain);

      if (XR_FAILED(r)) {
        hudChain = XR_NULL_HANDLE;
        hudBroken = true;
        hudQuadRefuse(str::format("xrCreateSwapchain of the HUD quad failed (", int32_t(r), ")"));
        return false;
      }

      uint32_t n = 0;
      xrEnumerateSwapchainImages(hudChain, 0, &n, nullptr);
      std::vector<XrSwapchainImageVulkanKHR_> images(n, { XrStructureType(XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR), nullptr, VK_NULL_HANDLE });

      if (!n || XR_FAILED(xrEnumerateSwapchainImages(hudChain, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())))) {
        destroyHudChain();
        hudBroken = true;
        hudQuadRefuse("the HUD quad swapchain's images could not be listed");
        return false;
      }

      for (const auto& img : images)
        hudImages.push_back(img.image);

      hudChainFormat = format;
      hudChainFrom   = from;
      hudChainExtent = extent;
      Logger::info(str::format("VR: HUD quad: swapchain made: ", extent.width, "x", extent.height, ", format ", int32_t(format), " for the HUD's ",
        int32_t(from), format != from ? " (its sRGB twin, copied bit for bit as the eyes)" : "", ", ", hudImages.size(), " images"));
      return true;
    }

    // 11/12 (hudquad1012): the quad(s) for this xrEndFrame (MODWVR's 0x1085d2b0: a band of the picture's rows, VIEW space, identity turn,
    // (0, y, -distance), the bands' y from the picture's bottom row at the offset; the upper half raised by its height x the raise). 0: none
    uint32_t buildHudQuads(XrCompositionLayerQuad q[2]) {
      if (!vrHudQuadActive() || !hudVisible || !hudHasImage || !hudChain || hudUploaded < hudAppearShown || !this->view)
        return 0;

      const int32_t w = int32_t(hudChainExtent.width), h = int32_t(hudChainExtent.height);

      if (w < 8 || h < 8)
        return 0;

      const float width = g_hudQuadWidth.load(std::memory_order_relaxed);
      const float dist  = g_hudQuadDistance.load(std::memory_order_relaxed);
      const float offY  = g_hudQuadOffsetY.load(std::memory_order_relaxed);
      const float raise = g_hudQuadUpperRaise.load(std::memory_order_relaxed);
      const float mpp   = width / float(w);
      const int32_t mid = h / 2;

      auto make = [&] (XrCompositionLayerQuad& l, int32_t top, int32_t bottom, float lift) {
        l = { XR_TYPE_COMPOSITION_LAYER_QUAD };
        l.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        l.space = this->view;
        l.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        l.subImage.swapchain = hudChain;
        l.subImage.imageRect = { { 0, top }, { w, bottom - top } };
        l.subImage.imageArrayIndex = 0;
        l.pose.orientation = { 0.0f, 0.0f, 0.0f, 1.0f };
        l.pose.position = { 0.0f, (float(h) - float(top + bottom) * 0.5f) * mpp + offY + lift, -dist };
        l.size = { width, float(bottom - top) * mpp };
      };

      if (raise > 0.0f) {
        make(q[0], mid, h, 0.0f);                        // 'hud'
        make(q[1], 0, mid, float(mid) * raise * mpp);    // 'hud-upper'
        return 2;
      }

      make(q[0], 0, h, 0.0f);
      return 1;
    }

    // 11/12 (hudquad1012): 'VR: Stats hudquad' every 5 s (fill thread)
    void hudStatsTick() {
      if (!g_hudQuadKey.load(std::memory_order_relaxed))
        return;

      LARGE_INTEGER now = qpcNow();

      if (!hudStatsAt.QuadPart) {
        hudStatsAt = now;
        return;
      }

      if (qpcMs(hudStatsAt, now) < 5000.0)
        return;

      Logger::info(str::format("VR: Stats hudquad: ", g_hudQuadRefused.load() ? "REFUSED (HUD drawn into the eyes)" : "on",
        " slots=", stHudSlots, " ends_with_quad=", stHudEnds, " quads=", stHudQuads, " hidden_slots=", stHudHidden,
        " game_copies=", g_hudQuadCopies.exchange(0), " uploads=", stHudUploads,
        " upload_ms_avg=", stHudUploads ? stHudUploadMs / double(stHudUploads) : 0.0, " upload_ms_most=", stHudUploadMost,
        " acquire_fails=", stHudAcquireFails, " fails=", g_hudQuadFails.exchange(0),
        " every=", g_hudQuadEvery.load(), " size=", hudChainExtent.width, "x", hudChainExtent.height, " swapchain=", hudChain ? 1 : 0));
      hudStatsAt = now;
      stHudSlots = stHudEnds = stHudQuads = stHudHidden = stHudUploads = stHudAcquireFails = 0;
      stHudUploadMs = stHudUploadMost = 0.0;
    }

    void destroyRing() {
      destroyRingHud();   // 11/12 (hudquad1012)

      for (auto& slot : ring) {
        for (auto& img : slot) {
          if (img.image)  vk.destroyImage(binding.device, img.image, nullptr);
          if (img.memory) vk.freeMemory(binding.device, img.memory, nullptr);
          img = RingImage();
        }
      }

      ringFormat = VK_FORMAT_UNDEFINED;
      ringExtent = VrExtent();
    }

    // With DXVK's queue locked
    bool createRing(VkFormat format, VrExtent extent) {
      if (ringImagesExist()) {
        vk.queueWaitIdle(binding.queue);

        // (the fill thread's reads on its own queue: done once B reaches its last value)
        for (int i = 0; i < 1000 && !counterAtLeast(semB, valueB); i++)
          Sleep(1);

        for (auto& mt : meta)
          mt = SlotMeta();
      }

      destroyRing();

      ringCount = ownQueue ? 5u : 3u;

      for (uint32_t k = 0; k < ringCount; k++) {
        auto& slot = ring[k];
        for (auto& img : slot) {
          VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
          info.imageType   = VK_IMAGE_TYPE_2D;
          info.format      = format;
          info.extent      = { extent.width, extent.height, 1 };
          info.mipLevels   = 1;
          info.arrayLayers = 1;
          info.samples     = VK_SAMPLE_COUNT_1_BIT;
          info.tiling      = VK_IMAGE_TILING_OPTIMAL;
          info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
          info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
          info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

          if (vk.createImage(binding.device, &info, nullptr, &img.image) != VK_SUCCESS) {
            Logger::err("VR: OpenXR: creating the eye ring's image failed");
            destroyRing();
            return false;
          }

          VkMemoryRequirements req;
          vk.getImageMemoryRequirements(binding.device, img.image, &req);
          uint32_t type = UINT32_MAX;

          for (uint32_t i = 0; i < memProps.memoryTypeCount && type == UINT32_MAX; i++) {
            if ((req.memoryTypeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
              type = i;
          }

          VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
          alloc.allocationSize  = req.size;
          alloc.memoryTypeIndex = type;

          if (type == UINT32_MAX || vk.allocateMemory(binding.device, &alloc, nullptr, &img.memory) != VK_SUCCESS
           || vk.bindImageMemory(binding.device, img.image, img.memory, 0) != VK_SUCCESS) {
            Logger::err("VR: OpenXR: the eye ring's memory could not be allocated");
            destroyRing();
            return false;
          }
        }
      }

      ringFormat = format;
      ringExtent = extent;
      ringGen++;
      Logger::info(str::format("VR: OpenXR: the eye ring made: ", ringCount, " x 2 images ", extent.width, "x", extent.height, ", format ", int32_t(format),
        ownQueue ? " (own queue: the newest frame DONE on the GPU is shown; the game overwrites shown or oldest frames first)" : ""));
      return true;
    }

    bool ringImagesExist() const {
      return ring[0][0].image != VK_NULL_HANDLE;
    }

    // The swapchain format for the game's eye format: the game writes display values, so 8-bit UNORM goes to its sRGB twin
    // (copied bit for bit, as OpenComposite's ColorSpace_Gamma does)
    VkFormat swapchainFormatFor(VkFormat eye) const {
      VkFormat want = eye;

      if (eye == VK_FORMAT_B8G8R8A8_UNORM) want = VK_FORMAT_B8G8R8A8_SRGB;
      if (eye == VK_FORMAT_R8G8B8A8_UNORM) want = VK_FORMAT_R8G8B8A8_SRGB;

      for (int64_t f : formats) {
        if (f == int64_t(want))
          return want;
      }

      for (int64_t f : formats) {
        if (f == int64_t(eye))
          return eye;
      }

      return VK_FORMAT_UNDEFINED;
    }

    void destroySwapchains() {
      for (uint32_t i = 0; i < 2; i++) {
        if (swapchain[i])
          xrOk(xrDestroySwapchain(swapchain[i]), "xrDestroySwapchain");
        swapchain[i] = XR_NULL_HANDLE;
        swapImages[i].clear();
      }

      swapFormat = VK_FORMAT_UNDEFINED;
      swapExtent = VrExtent();
      swapHasImage = false;
      destroyGenChains();
      destroyHudChain();   // 11/12 (hudquad1012)
    }

    void step(uint32_t i, LARGE_INTEGER& mark) {
      LARGE_INTEGER now = qpcNow();
      double ms = qpcMs(mark, now);
      mark = now;
      std::lock_guard<std::mutex> lock(statsMutex);
      stStepMs[i] += ms;
      stStepMost[i] = std::max(stStepMost[i], ms);
    }

    // DXVK's queue locked, the wait measured (the fill thread's)
    void lockTimed() {
      LARGE_INTEGER a = qpcNow();
      binding.lockQueue();
      double ms = qpcMs(a, qpcNow());
      std::lock_guard<std::mutex> lock(statsMutex);
      stLockMs += ms;
      stLockMost = std::max(stLockMost, ms);
      stLocks++;
    }

    void destroyGenChains() {
      genLastGood = false;   // 07/12 (fgveic0712c)
      for (uint32_t i = 0; i < 2; i++) {
        if (genChain[i])
          xrOk(xrDestroySwapchain(genChain[i]), "xrDestroySwapchain (generated)");
        genChain[i] = XR_NULL_HANDLE;
        genImages[i].clear();
      }

      genExtent = VrExtent();
      genFormat = VK_FORMAT_UNDEFINED;
    }

    // X2: the generated pair's swapchains (the half mode's size, the main ones' format); with DXVK's queue locked
    bool ensureGenChains(uint32_t width, uint32_t height) {
      if (genChain[0] && genExtent.width == width && genExtent.height == height && genFormat == swapFormat)
        return true;

      destroyGenChains();

      for (uint32_t i = 0; i < 2; i++) {
        XrSwapchainCreateInfo info = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        info.usageFlags  = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT
          | (vrFrameDiagOn() ? XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT : 0);   // 08/12 (framediag0812): read by the frame diagnostics' blits
        info.format      = int64_t(swapFormat);
        info.sampleCount = 1;
        info.width       = width;
        info.height      = height;
        info.faceCount   = info.arraySize = info.mipCount = 1;

        // 08/12 (framediag0812): refused with TRANSFER_SRC: made as before (no generated thumbnails)
        if ((info.usageFlags & XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT) && XR_FAILED(xrCreateSwapchain(session, &info, &genChain[i]))) {
          genChain[i] = XR_NULL_HANDLE;
          info.usageFlags &= ~XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
          vrFrameDiagGenReadable(false);
        }

        if (!genChain[i] && !xrOk(xrCreateSwapchain(session, &info, &genChain[i]), "xrCreateSwapchain (generated)")) {
          Logger::warn(str::format("VR: OpenXR Frame Gen: the generated swapchain asked: ", width, "x", height, ", format ", int32_t(swapFormat)));
          genChain[i] = XR_NULL_HANDLE;
          destroyGenChains();
          return false;
        }

        uint32_t n = 0;
        xrOk(xrEnumerateSwapchainImages(genChain[i], 0, &n, nullptr), "xrEnumerateSwapchainImages (generated)");
        std::vector<XrSwapchainImageVulkanKHR_> images(n, { XrStructureType(XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR), nullptr, VK_NULL_HANDLE });

        if (!n || !xrOk(xrEnumerateSwapchainImages(genChain[i], n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())), "xrEnumerateSwapchainImages (generated)")) {
          destroyGenChains();
          return false;
        }

        for (const auto& img : images)
          genImages[i].push_back(img.image);
      }

      genExtent = { width, height };
      genFormat = swapFormat;
      Logger::info(str::format("VR: OpenXR Frame Gen: the generated pair's swapchains made: ", width, "x", height, " (half mode), format ", int32_t(swapFormat),
        ", ", genImages[0].size(), " images each"));
      return true;
    }

    void genSkip(const char* why, VrFgSituation situation) {
      genLastWhy = why ? why : "?";   // 07/12 (fgveic0712c)

      if (genQuiet)
        return;   // 07/12 (fgveic0712): a late real frame's forward try failed; the slot shows that frame (late_forward_failed)

      std::lock_guard<std::mutex> lock(statsMutex);
      {
        // 06/12 round 3: by kind for VR: Stats fg
        const std::string w = why ? why : "";
        const uint32_t kind = w.find("still on the GPU") != std::string::npos ? 0u : w.find("not gameplay") != std::string::npos ? 1u
          : w.find("snap turn") != std::string::npos ? 2u : w.find("drawn for a later time") != std::string::npos ? 6u
          : w.find("over 100 ms before") != std::string::npos ? 7u : w.find("too old") != std::string::npos ? 3u
          : w.find("no captured eyes") != std::string::npos ? 4u : 5u;
        stFgSkip[kind]++;
        if (kind == 0) mwNow.busy++;          // 07/12 (fgmenu0712)
        else if (kind == 1) mwNow.notPlay++;
      }
      stSkipBySit[uint32_t(situation) & 3]++;
      stSkipReasons[why ? why : "?"]++;
    }

    // X2: an empty slot filled with MODWVR's generated pair (half mode) from the shown frame; called WITHOUT DXVK's queue locked
    // (the generator locks it for its own submission)
    // 07/12 (f10fg0712): a panel's time with the frame gen on, written when it closes (at most 200 lines a session)
    void panelFgWatch(bool foreignUp, bool oursUp) {
      LARGE_INTEGER now = qpcNow();

      auto closeOne = [&] (PanelFg& p, const char* what) {
        if (pfLines < 200) {
          pfLines++;
          const uint32_t moved = p.pairs;
          const double moveAvg = moved ? p.moveSum / moved : 0.0, turnAvg = moved ? p.turnSum / moved : 0.0;
          // (a panel 1.2 m away, its pixels moved as the far world: off by the head's move seen from 1.2 m)
          const double slipDeg = std::atan2(p.moveMost * 0.001, 1.2) * 57.29578;
          Logger::info(str::format("VR: Frame Gen: ", what, " closed after ", int(qpcMs(p.from, now) / 100.0) / 10.0, " s with the frame gen ON: ",
            p.held, " slots held (the last real frame again", &p == &pfForeign ? (g_fgForeignHold.load() ? "; d3d9.vrFrameGenForeignMenuHold ON" : "; d3d9.vrFrameGenForeignMenuHold off")
              : "", "), ", p.generated, " generated, ", p.skipped, " skipped for other reasons; the head from the shown frame to a generated slot (",
            moved, " pairs): moved ", moveAvg, " mm on average (most ", p.moveMost, "), turned ", turnAvg, " deg (most ", p.turnMost,
            "); a panel 1.2 m away, its pixels moved as the far world behind it, off by up to ", slipDeg, " deg (", slipDeg * p.pxPerDeg,
            " pixels of the eye's picture) in a generated frame", p.held ? " (held slots: the pairs are the held slots, the picture turned by the "
            "runtime with the head, the move in mm not followed)" : ""));
        }
        p = PanelFg();
      };

      if (foreignUp && !pfForeignWas) { pfForeign = PanelFg(); pfForeign.from = now; }
      if (!foreignUp && pfForeignWas) closeOne(pfForeign, "another mod's menu (New Vegas Drivables' F10 panel)");
      if (oursUp && !pfOursWas) { pfOurs = PanelFg(); pfOurs.from = now; }
      if (!oursUp && pfOursWas) closeOne(pfOurs, "our menu / panel with pointers (the VR menu, the quick wheel, ...)");
      pfForeignWas = foreignUp;
      pfOursWas = oursUp;
    }

    // 08/12 (fgmenu2-0812, d3d9.vrFrameGenMenuPlain; see g_fgMenuPlain): true while this slot takes the plain path for a menu, with the
    // frame gen on (fgWanted: on and no SSW). In after 100 ms of a menu (a one-frame blip changes nothing), out 0.15 s after it closes
    bool menuPlainStep(bool fgWanted, LARGE_INTEGER now) {
      if (!fgWanted || !g_fgMenuPlain.load(std::memory_order_relaxed)) {
        if (mpOn && mpLines < 300) {
          mpLines++;
          Logger::info(str::format("VR: Frame Gen: plain (menu) ended after ", int(qpcMs(mpFrom, now) / 100.0) / 10.0, " s: ",
            fgWanted ? "d3d9.vrFrameGenMenuPlain turned off" : "the frame gen off or SSW on", " (", mpSlots, " slots: new ", mpNew, ", repeated ", mpRepeat, ")"));
        }

        mpOn = mpWant = false;
        mpSince = now;
        return false;
      }

      const bool foreign = vrForeignMenuPanelUp();
      const bool ours = vrFrameGenOurMenuOpen();
      const bool game = !vrFrameGenGameplay();
      const bool want = foreign || ours || game;

      if (want != mpWant || !mpSince.QuadPart) {
        mpWant = want;
        mpSince = now;
      }

      const double heldMs = qpcMs(mpSince, now);

      // 08/12 (fgpanel0812, d3d9.vrFrameGenForeignPlainNow): the F10 panel at once (opened on purpose; no blip to filter out)
      const bool foreignNow = foreign && g_fgForeignPlainNow.load(std::memory_order_relaxed);

      if (!mpOn && want && (heldMs >= 100.0 || foreignNow)) {
        mpOn = true;
        mpFrom = now;
        mpReturnAt.QuadPart = 0;   // 08/12 (fgmath0812)
        mpSlots = mpNew = mpRepeat = 0;

        if (mpLines < 300) {
          mpLines++;
          std::string why;
          if (game)    why = vrFrameGenGameplayWhy();
          if (ours)    why += std::string(why.empty() ? "" : "; ") + "our menu / panel with pointers (the VR menu, the quick wheel, ...)";
          if (foreign) why += std::string(why.empty() ? "" : "; ") + "another mod's menu on a panel (New Vegas Drivables' F10)";
          Logger::info(str::format("VR: Frame Gen: menu -> plain (d3d9.vrFrameGenMenuPlain): ", why, "; the frame gen's half rate left: the game paced "
            "each slot and its frames sent as with the frame gen off (nothing generated) until 0.15 s after it closes"));
        }
      } else if (mpOn && !want && heldMs >= 150.0) {
        // 08/12 (fgmath0812, d3d9.vrFrameGenMenuReturnClean): not before the menu-like panels and lasers are gone from the eyes and the
        // menu closed d3d9.vrFrameGenMenuReturnMs ago
        const bool clean = g_fgMenuReturnClean.load(std::memory_order_relaxed);
        double sincePanel = 1e9;
        const uint64_t mask = vrComposeLastMask();

        if (clean) {
          const int64_t drawnAt = vrComposeMenuDrawnAt();

          if (drawnAt) {
            LARGE_INTEGER d;
            d.QuadPart = drawnAt;
            sincePanel = std::max(0.0, qpcMs(d, now));
          }

          // 08/12 (fgpanel0812): with the panels composed after the generator none of them is in its picture: 150 ms after the close
          // (log 0010 L10270 + L10317: after the F10 closed, 0.6 s more in plain at depth 4, 42 of 96 slots repeated)
          const bool after = g_fgPanelsAfter.load(std::memory_order_relaxed) && vrComposeAfterWanted();
          const double minMs = after ? 150.0 : double(std::clamp(g_fgMenuReturnMs.load(std::memory_order_relaxed), 150, 5000));

          if (heldMs < minMs || (!after && sincePanel < 150.0 && heldMs < 3000.0))
            return mpOn;
        }

        mpOn = false;
        uint32_t refused = 0;

        if (clean) {
          refused = vrFrameGenForgetHistory();
          mpReturnAt = now;
          mpReturnSlots = 0;
        }

        if (mpLines < 300) {
          mpLines++;
          Logger::info(str::format("VR: Frame Gen: plain -> FG after ", int(qpcMs(mpFrom, now) / 100.0) / 10.0, " s in plain (", mpSlots, " slots: new ",
            mpNew, ", repeated ", mpRepeat, "): gameplay for ", int(heldMs) / 1000.0, " s, the half rate and the generated slots back"));

          char hexMask[24];
          std::snprintf(hexMask, sizeof(hexMask), "%llx", (unsigned long long) mask);

          if (clean)
            Logger::info(str::format("VR: Frame Gen: menu return clean (d3d9.vrFrameGenMenuReturnClean): the menu closed ", int(heldMs), " ms ago, the last menu-like panel / laser drawn into the eyes ",
              sincePanel >= 1e8 ? std::string("never") : str::format(int(sincePanel), " ms ago"), sincePanel < 150.0 ? " (STILL DRAWN: gave up waiting after 3 s)" : "",
              "; drawn now: panels 0x", hexMask, "; the camera history forgotten and ", refused, " captured frames refused as a source (made before now)"));
        }
      }

      return mpOn;
    }

    // 08/12 (fgmodwvr0812): the done-time thread (see doneThread): waits for each pending value of semaphore A, notes when it was reached
    void doneLoop() {
      while (!doneStop.load()) {
        uint64_t v = 0;
        {
          std::unique_lock<std::mutex> l(doneMutex);
          doneCv.wait_for(l, std::chrono::milliseconds(50), [this] { return doneStop.load() || !donePending.empty(); });

          if (doneStop.load())
            break;

          if (donePending.empty())
            continue;

          v = donePending.front();
        }

        VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
        wi.semaphoreCount = 1;
        wi.pSemaphores = &semA;
        wi.pValues = &v;
        const VkResult r = waitSemaphores(binding.device, &wi, 50'000'000ull);
        LARGE_INTEGER q = qpcNow();

        // 08/12 (hostasync0812): a frame drawn by the host the async way is done when its output is (this thread only: never the game's
        // nor the fill thread's wait); the time from A to OUT noted (the stats' fence_wait_ms)
        if (r == VK_SUCCESS) {
          uint64_t hostFrame = 0;
          {
            std::lock_guard<std::mutex> l(doneMutex);

            for (uint32_t k = 0; k < 64; k++) {
              if (doneHost[k].signal == v)
                hostFrame = doneHost[k].frame;
            }
          }

          const VkSemaphore out = hostFrame ? vrUpscalerHostAsyncOutSemaphore() : VK_NULL_HANDLE;

          if (out) {
            VkSemaphoreWaitInfo wo = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
            wo.semaphoreCount = 1;
            wo.pSemaphores = &out;
            wo.pValues = &hostFrame;
            waitSemaphores(binding.device, &wo, 50'000'000ull);
            const LARGE_INTEGER q2 = qpcNow();
            vrUpscalerHostAsyncNote(0, qpcMs(q, q2));
            q = q2;
          }
        }

        std::lock_guard<std::mutex> l(doneMutex);

        if (r == VK_SUCCESS) {
          doneRec[doneRecAt].signal = v;
          doneRec[doneRecAt].qpc = q.QuadPart;
          doneRecAt = (doneRecAt + 1) % 64;

          while (!donePending.empty() && donePending.front() <= v)
            donePending.pop_front();
        } else if (r != VK_TIMEOUT) {
          doneErrors++;   // (a lost device: the value given up, no spin)
          donePending.pop_front();
        }
      }
    }

    // the QPC frame 'signal' was seen done at (0 = not known)
    int64_t doneQpcOf(uint64_t signal) {
      std::lock_guard<std::mutex> l(doneMutex);

      for (uint32_t k = 0; k < 64; k++) {
        if (doneRec[k].signal == signal)
          return doneRec[k].qpc;
      }

      return 0;
    }

    bool generate(const XrFrameState& fs, XrCompositionLayerProjectionView pv[2]) {
      const bool foreignUp = vrForeignMenuPanelUp();
      const bool oursUp = !foreignUp && vrFrameGenOurMenuOpen();
      panelFgWatch(foreignUp, oursUp);
      pfSlot = foreignUp ? &pfForeign : oursUp ? &pfOurs : nullptr;
      pfHeldSlot = false;
      bool made = generateSlot(fs, pv, foreignUp);

      if (pfSlot && !pfHeldSlot)
        (made ? pfSlot->generated : pfSlot->skipped)++;

      pfSlot = nullptr;
      return made;
    }

    PanelFg* pfSlot = nullptr;
    bool     pfHeldSlot = false;

    // 07/12 (f10fg0712; fgveic0712: held slots too): the left eye's motion from the shown frame to this slot, into the open panel's sums
    void panelHeadMove(const XrView& located) {
      const VrPose a = shownViews[0].pose, b = toVr(located.pose);
      const double dx = b.position.x - a.position.x, dy = b.position.y - a.position.y, dz = b.position.z - a.position.z;
      const double mm = std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0;
      const double dot = std::fabs(double(a.orientation.x) * b.orientation.x + double(a.orientation.y) * b.orientation.y
        + double(a.orientation.z) * b.orientation.z + double(a.orientation.w) * b.orientation.w);
      const double deg = 2.0 * std::acos(std::min(1.0, dot)) * 57.29578;
      const double span = std::tan(double(shownViews[0].fov.angleRight)) - std::tan(double(shownViews[0].fov.angleLeft));
      pfSlot->pairs++;
      pfSlot->moveSum += mm;
      pfSlot->moveMost = std::max(pfSlot->moveMost, mm);
      pfSlot->turnSum += deg;
      pfSlot->turnMost = std::max(pfSlot->turnMost, deg);

      if (span > 1e-3 && genExtent.width)
        pfSlot->pxPerDeg = double(genExtent.width) / span / 57.29578;   // (at the picture's centre)
    }

    bool generateSlot(const XrFrameState& fs, XrCompositionLayerProjectionView pv[2], bool foreignUp) {
      VrFgSituation situation = vrFrameGenStats().situation;

      if (!fs.shouldRender || !swapHasImage || swapBroken || genBroken || swapFormat == VK_FORMAT_UNDEFINED)
        return false;

      // 07/12 (f10fg0712, d3d9.vrFrameGenForeignMenuHold): another mod's menu on our panel: the last real frame again (counted as not gameplay)
      if (foreignUp && g_fgForeignHold.load(std::memory_order_relaxed)) {
        if (pfSlot) {
          pfSlot->held++;
          // 07/12 (fgveic0712): the head's motion in a held slot too (the runtime turns the held picture with the head, rotation only: the
          // move in mm is not followed by anything in it); the close line's 'pairs' are then the held slots
          XrViewLocateInfo li = { XR_TYPE_VIEW_LOCATE_INFO };
          li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
          li.displayTime = fs.predictedDisplayTime;
          li.space = stage;
          XrViewState vs = { XR_TYPE_VIEW_STATE };
          XrView lv[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
          uint32_t lc = 0;

          if (XR_SUCCEEDED(xrLocateViews(session, &li, &vs, 2, &lc, lv)) && lc == 2 && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)
           && (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT))
            panelHeadMove(lv[0]);
        }
        pfHeldSlot = true;
        genSkip("not gameplay: another mod's menu on a panel (New Vegas Drivables' F10; d3d9.vrFrameGenForeignMenuHold: the last real frame again)", situation);
        return false;
      }

      if (!vrFrameGenGameplay()) {
        genSkip(vrFrameGenGameplayWhy(), situation);
        return false;
      }

      if (!shownCapture) {
        genSkip("the shown frame has no captured eyes", situation);
        return false;
      }

      uint32_t width = 0, height = 0;
      VkFormat eyeFormat = VK_FORMAT_UNDEFINED;

      if (!vrFrameGenEyeImage(width, height, eyeFormat)) {
        genSkip("no finished eye captured yet", situation);
        return false;
      }

      if (genChainFailedAt.QuadPart && qpcMs(genChainFailedAt, qpcNow()) < 5000.0) {
        genSkip("the generated pair's swapchains failed: tried again after 5 s", situation);
        return false;
      }

      lockFill();
      bool chains = ensureGenChains(width, height);
      unlockFill();

      if (!chains) {
        genChainTries++;
        genChainFailedAt = qpcNow();
        Logger::warn(str::format("VR: OpenXR Frame Gen: the generated pair's swapchains could not be made (try ", genChainTries,
          "): tried again in 5 s; meanwhile the slots repeat"));
        genSkip("the generated pair's swapchains could not be made", situation);
        return false;
      }

      if (genChainFailedAt.QuadPart) {
        genChainFailedAt.QuadPart = 0;
        Logger::info(str::format("VR: OpenXR Frame Gen: the generated pair's swapchains made at try ", genChainTries + 1));
      }

      // 08/12 (fgmath0812, d3d9.vrFrameGenBusyHold): the last pair still on the GPU: refused BEFORE a picture is taken (taken and given back
      // unwritten, the pair before could not be shown again and the slot went back to the real frame: the world stepped back)
      if (g_fgBusyHold.load(std::memory_order_relaxed) && vrFrameGenPairOnGpu()) {
        {
          std::lock_guard<std::mutex> lock(statsMutex);
          stErrBusyHeld++;
        }
        genSkip("the last generated pair is still on the GPU", situation);
        return false;
      }

      XrViewLocateInfo locate = { XR_TYPE_VIEW_LOCATE_INFO };
      locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
      locate.displayTime = fs.predictedDisplayTime;
      locate.space = stage;
      XrViewState viewState = { XR_TYPE_VIEW_STATE };
      XrView located[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
      uint32_t count = 0;

      if (!xrOk(xrLocateViews(session, &locate, &viewState, 2, &count, located), "xrLocateViews (generated)") || count != 2
       || !(viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) || !(viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
        genSkip("the headset's views at the new display time are not known", situation);
        return false;
      }

      // 08/12 (fgfix0812, d3d9.vrFrameGenRealLens; MODWVR 0x105fa230 gfr = the real eye's lens, 0x10875570 the fov not written): the new
      // pose, the shown real frame's own fov (with d3d9.vrOpenXrFovMargin as it was drawn and submitted): drawn and submitted through it
      if (g_fgRealLens.load(std::memory_order_relaxed)) {
        for (uint32_t i = 0; i < 2; i++)
          located[i].fov = toXr(shownViews[i].fov);
        fgRealLensPairs++;
      }

      VrFgRequest request;
      auto fill = [] (VrFgView& v, const VrPose& pose, const VrFov& fov) {
        v.orientation[0] = pose.orientation.x; v.orientation[1] = pose.orientation.y; v.orientation[2] = pose.orientation.z; v.orientation[3] = pose.orientation.w;
        v.position[0] = pose.position.x; v.position[1] = pose.position.y; v.position[2] = pose.position.z;
        v.fov[0] = fov.angleLeft; v.fov[1] = fov.angleRight; v.fov[2] = fov.angleUp; v.fov[3] = fov.angleDown;
      };

      for (uint32_t i = 0; i < 2; i++) {
        fill(request.oldViews[i], shownViews[i].pose, shownViews[i].fov);
        fill(request.newViews[i], toVr(located[i].pose), toVr(located[i].fov));
      }

      // 07/12 (f10fg0712): with a panel up, the left eye's motion from the shown frame to this slot (measurement only)
      if (pfSlot)
        panelHeadMove(located[0]);

      request.dtNs  = int64_t(fs.predictedDisplayTime - shownDisplay);
      request.modwvrMotion = fillSlotNow && g_fgFillMotion.load(std::memory_order_relaxed);   // 09/12 (fgmath0912)

      // 08/12 (fg0812, d3d9.vrFrameGenEarlyLead): the shown real frame was shown half a display period or more BEFORE the time it was
      // drawn for (early): every generated slot made from it goes on from the slot it was shown in (its lead kept), not back to the time
      // it was drawn for (negative: refused = a repeat; positive: a step back from the slot before)
      bool earlyLead = false;

      if (g_fgEarlyLead.load(std::memory_order_relaxed) && shownAtDisplay && shownDisplay && idealPeriod
       && shownDisplay - shownAtDisplay >= idealPeriod / 2 && fs.predictedDisplayTime > shownAtDisplay) {
        request.dtNs = int64_t(fs.predictedDisplayTime - shownAtDisplay);
        earlyLead = true;
      }
      // 02/12 (the X2 log: 0 generated, 'the swapchain's size is not the eye's' x200+/5 s): the target's size and format were never
      // filled in (0x0 against the generator's 1493x1607): now our generated swapchains' own
      // 08/12 (fgmath0812, measure only): for 'VR: Stats fg_err'
      request.displayNs = int64_t(fs.predictedDisplayTime);
      request.fromNs    = int64_t(shownDisplay);
      request.phase     = genPhaseNow;
      request.waitValue    = shownSignal;
      request.signalValue  = ownQueue ? valueB + 1 : 0;
      request.targetFormat = genFormat;
      request.targetWidth  = genExtent.width;
      request.targetHeight = genExtent.height;
      request.frame = shownCapture;

      // 08/12 (fgmodwvr0812, d3d9.vrFrameGenHandCapsules): the fill mode's hand capsules: each controller at the shown frame's display time
      // (polled for it) and at this slot's (located now)
      if (fillSlotNow && g_fgHandCapsules.load(std::memory_order_relaxed)) {
        uint32_t asked = 0, noPose = 0, noLocate = 0;

        for (uint32_t h = 0; h < 2; h++) {
          if (!shownGripValid[h]) {
            noPose++;
            continue;
          }

          XrSpaceLocation now = { XR_TYPE_SPACE_LOCATION };
          constexpr XrSpaceLocationFlags both = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;

          if (!gripSpace[h] || XR_FAILED(xrLocateSpace(gripSpace[h], stage, fs.predictedDisplayTime, &now)) || (now.locationFlags & both) != both) {
            noLocate++;
            continue;
          }

          auto put = [] (VrFgView& v, const XrPosef& p) {
            v.orientation[0] = p.orientation.x; v.orientation[1] = p.orientation.y; v.orientation[2] = p.orientation.z; v.orientation[3] = p.orientation.w;
            v.position[0] = p.position.x; v.position[1] = p.position.y; v.position[2] = p.position.z;
          };

          put(request.oldGrip[h], shownGrip[h]);
          put(request.oldAim[h], shownAim[h]);
          put(request.newGrip[h], now.pose);
          request.hands[h] = true;
          asked++;
        }

        std::lock_guard<std::mutex> lock(statsMutex);
        if (asked) stFillCapAsked++;
        stFillCapNoPose += noPose;
        stFillCapNoLocate += noLocate;
      }

      uint32_t index[2] = { };
      bool acquired[2] = { };
      bool ok = true;

      for (uint32_t i = 0; i < 2 && ok; i++) {
        XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        acquired[i] = xrOk(xrAcquireSwapchainImage(genChain[i], &ai, &index[i]), "xrAcquireSwapchainImage (generated)");
        XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
        wi.timeout = 100'000'000;
        XrResult w = acquired[i] ? xrWaitSwapchainImage(genChain[i], &wi) : XR_ERROR_RUNTIME_FAILURE;
        ok = acquired[i] && xrOk(w, "xrWaitSwapchainImage (generated)") && w != XR_TIMEOUT_EXPIRED && index[i] < genImages[i].size();

        if (acquired[i] && (!ok)) {
          acquired[i] = false;
          genBroken = true;   // (not waited: it cannot be released; the swapchains are made again with the main ones)
        }

        if (ok)
          request.targets[i] = genImages[i][index[i]];
      }

      const char* reason = nullptr;
      bool made = ok && vrFrameGenRender(request, reason);

      if (made && request.signalValue)
        valueB = request.signalValue;
      situation = vrFrameGenStats().situation;

      // (released either way: a skipped one is not shown)
      lockFill();
      if (made)
        vrFrameDiagGenPair(queueB, request);   // 08/12 (framediag0812): its thumbnails, before the release (read only)
      for (uint32_t i = 0; i < 2; i++) {
        if (acquired[i] && !made)
          genLastGood = false;   // 07/12 (fgveic0712c): its last released picture is no longer the last generated pair

        if (acquired[i]) {
          XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
          xrOk(xrReleaseSwapchainImage(genChain[i], &ri), "xrReleaseSwapchainImage (generated)");
        }
      }
      unlockFill();

      if (!made) {
        genSkip(ok ? (reason ? reason : "the generator said no") : "our swapchain's picture was not given in time", situation);
        return false;
      }

      for (uint32_t i = 0; i < 2; i++) {
        pv[i].pose = located[i].pose;
        pv[i].fov  = located[i].fov;
        pv[i].subImage.swapchain = genChain[i];
        pv[i].subImage.imageRect = { { 0, 0 }, { int32_t(genExtent.width), int32_t(genExtent.height) } };
        pv[i].subImage.imageArrayIndex = 0;
      }

      // 08/12 (fgmath0812, measure only): the pose sent against the pose the picture was warped to (must be 0: else the runtime turns the
      // head twice); the head's prediction for the last generated slot (its views located again now, for that slot's time)
      double poseMm = 0.0, poseDeg = 0.0, headDeg = -1.0, headMm = 0.0;

      for (uint32_t i = 0; i < 2; i++) {
        const VrFgView& w = request.newViews[i];
        const XrPosef& p = pv[i].pose;
        const double dx = p.position.x - w.position[0], dy = p.position.y - w.position[1], dz = p.position.z - w.position[2];
        poseMm = std::max(poseMm, std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0);
        const double dot = std::fabs(double(p.orientation.x) * w.orientation[0] + double(p.orientation.y) * w.orientation[1]
          + double(p.orientation.z) * w.orientation[2] + double(p.orientation.w) * w.orientation[3]);
        poseDeg = std::max(poseDeg, 2.0 * std::acos(std::min(1.0, dot)) * 57.29578);
      }

      if (errHeadAt && errHeadAt < fs.predictedDisplayTime) {
        XrViewLocateInfo again = { XR_TYPE_VIEW_LOCATE_INFO };
        again.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        again.displayTime = errHeadAt;
        again.space = stage;
        XrViewState avs = { XR_TYPE_VIEW_STATE };
        XrView av[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
        uint32_t an = 0;

        if (XR_SUCCEEDED(xrLocateViews(session, &again, &avs, 2, &an, av)) && an == 2 && (avs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
          const XrPosef& a = av[0].pose;
          const XrPosef& b = errHeadPose;
          const double dot = std::fabs(double(a.orientation.x) * b.orientation.x + double(a.orientation.y) * b.orientation.y
            + double(a.orientation.z) * b.orientation.z + double(a.orientation.w) * b.orientation.w);
          headDeg = 2.0 * std::acos(std::min(1.0, dot)) * 57.29578;
          const double dx = a.position.x - b.position.x, dy = a.position.y - b.position.y, dz = a.position.z - b.position.z;
          headMm = std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0;
        }
      }

      errHeadAt = fs.predictedDisplayTime;
      errHeadPose = located[0].pose;
      lastGenDtMs = double(request.dtNs) * 1e-6;
      const uint64_t panelMask = vrComposeLastMask();

      if (mpReturnAt.QuadPart && mpLines < 300) {
        mpLines++;
        Logger::info(str::format("VR: Frame Gen: menu return clean: the first generated pair ", int(qpcMs(mpReturnAt, qpcNow())), " ms after the return (",
          mpReturnSlots, " slots between, frames from before the return refused)"));
        mpReturnAt.QuadPart = 0;
      }

      VrFgStats stats = vrFrameGenStats();
      std::lock_guard<std::mutex> lock(statsMutex);
      stErrPoseN++;
      stErrPoseMm  = std::max(stErrPoseMm, poseMm);
      stErrPoseDeg = std::max(stErrPoseDeg, poseDeg);

      if (headDeg >= 0.0) {
        stErrHeadN++;
        stErrHeadDegSq += headDeg * headDeg;
        stErrHeadDegMost = std::max(stErrHeadDegMost, headDeg);
        stErrHeadMmSq += headMm * headMm;
      }

      if (panelMask) {
        stErrPanelPairs++;
        stErrPanelMask |= panelMask;
      }
      stGenerated++;
      stGenBySit[uint32_t(stats.situation) & 3]++;
      stGpuMs = stats.gpuMs;
      stFgGpuMs += stats.gpuMs;   // 06/12 round 3
      stFgGpuN++;
      if (earlyLead) stFgEarlyLead++;   // 08/12 (fg0812)

      if (stats.partsFrom != lastPartsFrom) {
        lastPartsFrom = stats.partsFrom;
        for (uint32_t k = 0; k < 6; k++)
          stPart[k] += stats.partMs[k];
        stParts++;
      }

      static bool told = false;
      if (!told) {
        told = true;
        Logger::info(str::format("VR: OpenXR Frame Gen: the first generated pair made (", vrFrameGenSituationName(stats.situation), ", ",
          double(request.dtNs) * 1e-6, " ms after the shown frame, camera ", stats.speed, " m/s, turning ", stats.yawRate, " deg/s)"));
      }

      return true;
    }

    // On the fill thread, with DXVK's queue locked
    bool ensureSwapchains(VkFormat eyeFormat, VrExtent extent) {
      if (swapchain[0] && !swapBroken && swapFrom == eyeFormat && swapExtent.width == extent.width && swapExtent.height == extent.height)
        return true;

      destroySwapchains();
      swapBroken = false;

      if (formats.empty()) {
        uint32_t n = 0;
        xrOk(xrEnumerateSwapchainFormats(session, 0, &n, nullptr), "xrEnumerateSwapchainFormats");
        formats.resize(n);
        xrOk(xrEnumerateSwapchainFormats(session, n, &n, formats.data()), "xrEnumerateSwapchainFormats");
        std::string list;
        for (int64_t f : formats)
          list += str::format(list.empty() ? "" : ", ", int32_t(f));
        Logger::info(str::format("VR: OpenXR: swapchain formats (VkFormat, the runtime's order): ", list));
      }

      VkFormat format = swapchainFormatFor(eyeFormat);

      if (format == VK_FORMAT_UNDEFINED) {
        Logger::err(str::format("VR: OpenXR: the runtime takes no swapchain format for the game's eye format ", int32_t(eyeFormat)));
        swapBroken = true;
        return false;
      }

      for (uint32_t i = 0; i < 2; i++) {
        XrSwapchainCreateInfo info = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        info.usageFlags  = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format      = int64_t(format);
        info.sampleCount = 1;
        info.width       = extent.width;
        info.height      = extent.height;
        info.faceCount   = 1;
        info.arraySize   = 1;
        info.mipCount    = 1;

        if (!xrOk(xrCreateSwapchain(session, &info, &swapchain[i]), "xrCreateSwapchain")) {
          destroySwapchains();
          swapBroken = true;
          return false;
        }

        uint32_t n = 0;
        xrOk(xrEnumerateSwapchainImages(swapchain[i], 0, &n, nullptr), "xrEnumerateSwapchainImages");
        std::vector<XrSwapchainImageVulkanKHR_> images(n, { XrStructureType(XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR), nullptr, VK_NULL_HANDLE });

        if (!n || !xrOk(xrEnumerateSwapchainImages(swapchain[i], n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())), "xrEnumerateSwapchainImages")) {
          destroySwapchains();
          swapBroken = true;
          return false;
        }

        for (const auto& img : images)
          swapImages[i].push_back(img.image);
      }

      swapFormat = format;
      swapFrom   = eyeFormat;
      swapExtent = extent;
      Logger::info(str::format("VR: OpenXR: eye swapchains made: ", extent.width, "x", extent.height, ", format ", int32_t(format), " for the game's ",
        int32_t(eyeFormat), format != eyeFormat ? " (its sRGB twin, copied bit for bit: the game's display values shown as they are)" : "",
        ", ", swapImages[0].size(), " images each"));
      return true;
    }

    // ---- events (fill thread) ----
    void pollEvents() {
      XrEventDataBuffer event = { XR_TYPE_EVENT_DATA_BUFFER };

      while (xrPollEvent && xrPollEvent(instance, &event) == XR_SUCCESS) {
        switch (event.type) {
          case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
            auto& e = *reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
            XrSessionState was = xrState;
            xrState = e.state;
            Logger::info(str::format("VR: OpenXR: session state ", sessionStateName(was), " -> ", sessionStateName(e.state)));

            if (e.state == XR_SESSION_STATE_READY) {
              XrSessionBeginInfo begin = { XR_TYPE_SESSION_BEGIN_INFO };
              begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;

              if (xrOk(xrBeginSession(session, &begin), "xrBeginSession")) {
                running = true;
                state = uint32_t(VrSessionState::Running);
                Logger::info("VR: OpenXR: session begun: the fill thread runs the frame loop now");
              }
            } else if (e.state == XR_SESSION_STATE_STOPPING) {
              running = false;
              xrOk(xrEndSession(session), "xrEndSession");
              state = uint32_t(VrSessionState::Ready);
              slotCv.notify_all();
            } else if (e.state == XR_SESSION_STATE_EXITING) {
              running = false;
              state = uint32_t(VrSessionState::Stopping);
              slotCv.notify_all();
            } else if (e.state == XR_SESSION_STATE_LOSS_PENDING) {
              running = false;
              lost = true;
              state = uint32_t(VrSessionState::Lost);
              slotCv.notify_all();
            }

            if (e.state == XR_SESSION_STATE_FOCUSED || was == XR_SESSION_STATE_FOCUSED) {
              vrDesktopNoteFocus(e.state == XR_SESSION_STATE_FOCUSED);
            }
            break;
          }

          case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING: {
            auto& e = *reinterpret_cast<XrEventDataReferenceSpaceChangePending*>(&event);
            Logger::info(str::format("VR: OpenXR: the runtime moves reference space ", int32_t(e.referenceSpaceType), " (recentre; STAGE = 3)"));
            if (e.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE)
              recentred = true;
            break;
          }

          case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
            logProfiles();
            break;

          case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
            Logger::err("VR: OpenXR: the runtime is going away (instance loss pending)");
            running = false;
            lost = true;
            state = uint32_t(VrSessionState::Lost);
            slotCv.notify_all();
            break;

          case XR_TYPE_EVENT_DATA_EVENTS_LOST:
            Logger::warn(str::format("VR: OpenXR: ", reinterpret_cast<XrEventDataEventsLost*>(&event)->lostEventCount, " events lost"));
            break;

          default:
            break;
        }

        event = { XR_TYPE_EVENT_DATA_BUFFER };
      }
    }

    void vrDesktopNoteFocus(bool focused);

    std::string pathString(XrPath path) {
      if (!path || !xrPathToString)
        return "none";
      char buffer[XR_MAX_PATH_LENGTH] = { };
      uint32_t n = 0;
      if (XR_FAILED(xrPathToString(instance, path, XR_MAX_PATH_LENGTH, &n, buffer)))
        return "?";
      return buffer;
    }

    void logProfiles() {
      if (!xrGetCurrentInteractionProfile)
        return;

      for (uint32_t i = 0; i < 2; i++) {
        XrInteractionProfileState profile = { XR_TYPE_INTERACTION_PROFILE_STATE };
        if (xrOk(xrGetCurrentInteractionProfile(session, handPath[i], &profile), "xrGetCurrentInteractionProfile"))
          Logger::info(str::format("VR: OpenXR: ", i ? "right" : "left", " hand's interaction profile: ", pathString(profile.interactionProfile)));
      }

      loggedBindings = false;
    }

    // ---- actions ----
    XrPath path(const char* s) {
      XrPath p = XR_NULL_PATH;
      xrOk(xrStringToPath(instance, s, &p), "xrStringToPath");
      return p;
    }

    XrAction makeAction(XrActionSet set, const char* name, XrActionType type, bool perHand) {
      XrActionCreateInfo info = { XR_TYPE_ACTION_CREATE_INFO };
      std::strncpy(info.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
      std::strncpy(info.localizedActionName, name, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
      info.actionType = type;

      if (perHand) {
        info.countSubactionPaths = 2;
        info.subactionPaths = handPath;
      }

      XrAction action = XR_NULL_HANDLE;
      xrOk(xrCreateAction(set, &info, &action), "xrCreateAction");
      return action;
    }

    XrActionSet makeSet(const char* name) {
      XrActionSetCreateInfo info = { XR_TYPE_ACTION_SET_CREATE_INFO };
      std::strncpy(info.actionSetName, name, XR_MAX_ACTION_SET_NAME_SIZE - 1);
      std::strncpy(info.localizedActionSetName, name, XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE - 1);
      XrActionSet set = XR_NULL_HANDLE;
      xrOk(xrCreateActionSet(instance, &info, &set), "xrCreateActionSet");
      return set;
    }

    bool createActions() {
      handPath[0] = path("/user/hand/left");
      handPath[1] = path("/user/hand/right");

      setGame  = makeSet("fnvvr_game");
      setMenu  = makeSet("fnvvr_menu");
      setHands = makeSet("fnvvr_hands");

      if (!setGame || !setMenu || !setHands)
        return false;

      std::vector<XrActionSuggestedBinding> suggested;

      for (uint32_t i = 0; i < BoolBindingCount; i++) {
        boolActions[i] = makeAction(BoolBindings[i].menu ? setMenu : setGame, BoolBindings[i].name, XR_ACTION_TYPE_BOOLEAN_INPUT, false);
        suggested.push_back({ boolActions[i], path(BoolBindings[i].path) });
      }

      move      = makeAction(setGame, "move", XR_ACTION_TYPE_VECTOR2F_INPUT, false);
      turn      = makeAction(setGame, "turn", XR_ACTION_TYPE_VECTOR2F_INPUT, false);
      navigate  = makeAction(setMenu, "navigate", XR_ACTION_TYPE_VECTOR2F_INPUT, false);
      secondary = makeAction(setMenu, "secondary", XR_ACTION_TYPE_VECTOR2F_INPUT, false);
      suggested.push_back({ move,      path("/user/hand/left/input/thumbstick") });
      suggested.push_back({ turn,      path("/user/hand/right/input/thumbstick") });
      suggested.push_back({ navigate,  path("/user/hand/left/input/thumbstick") });
      suggested.push_back({ secondary, path("/user/hand/right/input/thumbstick") });

      gripPose        = makeAction(setHands, "grip_pose", XR_ACTION_TYPE_POSE_INPUT, true);
      aimPose         = makeAction(setHands, "aim_pose", XR_ACTION_TYPE_POSE_INPUT, true);
      haptic          = makeAction(setHands, "haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, true);
      triggerValue    = makeAction(setHands, "trigger_value", XR_ACTION_TYPE_FLOAT_INPUT, true);
      squeezeValue    = makeAction(setHands, "squeeze_value", XR_ACTION_TYPE_FLOAT_INPUT, true);
      triggerTouch    = makeAction(setHands, "trigger_touch", XR_ACTION_TYPE_BOOLEAN_INPUT, true);
      thumbTouchA     = makeAction(setHands, "thumb_touch_ax", XR_ACTION_TYPE_BOOLEAN_INPUT, true);
      thumbTouchB     = makeAction(setHands, "thumb_touch_by", XR_ACTION_TYPE_BOOLEAN_INPUT, true);
      thumbTouchStick = makeAction(setHands, "thumb_touch_stick", XR_ACTION_TYPE_BOOLEAN_INPUT, true);
      thumbRest       = makeAction(setHands, "thumb_touch_rest", XR_ACTION_TYPE_BOOLEAN_INPUT, true);

      const char* side[2] = { "/user/hand/left", "/user/hand/right" };

      for (uint32_t h = 0; h < 2; h++) {
        std::string s = side[h];
        suggested.push_back({ gripPose,        path((s + "/input/grip/pose").c_str()) });
        suggested.push_back({ aimPose,         path((s + "/input/aim/pose").c_str()) });
        suggested.push_back({ haptic,          path((s + "/output/haptic").c_str()) });
        suggested.push_back({ triggerValue,    path((s + "/input/trigger/value").c_str()) });
        suggested.push_back({ squeezeValue,    path((s + "/input/squeeze/value").c_str()) });
        suggested.push_back({ triggerTouch,    path((s + "/input/trigger/touch").c_str()) });
        suggested.push_back({ thumbTouchA,     path((s + (h ? "/input/a/touch" : "/input/x/touch")).c_str()) });
        suggested.push_back({ thumbTouchB,     path((s + (h ? "/input/b/touch" : "/input/y/touch")).c_str()) });
        suggested.push_back({ thumbTouchStick, path((s + "/input/thumbstick/touch").c_str()) });
      }

      XrInteractionProfileSuggestedBinding profile = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
      profile.interactionProfile = path("/interaction_profiles/oculus/touch_controller");

      // 02/12: the thumbrest (Touch Plus, /input/thumbrest/touch of the oculus/touch_controller profile) tried first with the rest;
      // a runtime that refuses that path refuses the whole set, so then the set is suggested again without it
      thumbRestBound = false;

      if (thumbRest) {
        std::vector<XrActionSuggestedBinding> withRest = suggested;
        XrPath restPath[2] = { path("/user/hand/left/input/thumbrest/touch"), path("/user/hand/right/input/thumbrest/touch") };

        if (restPath[0] && restPath[1]) {
          withRest.push_back({ thumbRest, restPath[0] });
          withRest.push_back({ thumbRest, restPath[1] });
          profile.countSuggestedBindings = uint32_t(withRest.size());
          profile.suggestedBindings = withRest.data();
          XrResult r = xrSuggestInteractionProfileBindings(instance, &profile);
          thumbRestBound = XR_SUCCEEDED(r);

          if (thumbRestBound)
            suggested = withRest;
          else
            xrOk(r, "xrSuggestInteractionProfileBindings (Touch with the thumbrest)");
        }

        Logger::info(str::format("VR: Thumbrest: /input/thumbrest/touch ", thumbRestBound ? "accepted by the runtime with the Touch bindings"
          : "REFUSED by the runtime: the Touch bindings suggested again without it (no thumbrest)", "; d3d9.vrThumbrestTouch ", vrThumbrestTouchOn() ? "True" : "False"));
      }

      if (!thumbRestBound) {
        profile.countSuggestedBindings = uint32_t(suggested.size());
        profile.suggestedBindings = suggested.data();

        if (!xrOk(xrSuggestInteractionProfileBindings(instance, &profile), "xrSuggestInteractionProfileBindings (Touch)"))
          return false;
      }

      Logger::info(str::format("VR: OpenXR: ", suggested.size(), " Touch bindings suggested (fnvvr's SteamVR Touch bindings: left stick move / sneak, right stick turn / V.A.T.S., "
        "right trigger attack, left trigger magazine, right grip grab, left grip two-hand grip, A activate, B jump, X reload, Y pause; the menu set as its own)"));

      XrActionSet sets[3] = { setGame, setMenu, setHands };
      XrSessionActionSetsAttachInfo attach = { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
      attach.countActionSets = 3;
      attach.actionSets = sets;

      if (!xrOk(xrAttachSessionActionSets(session, &attach), "xrAttachSessionActionSets"))
        return false;

      for (uint32_t h = 0; h < 2; h++) {
        XrActionSpaceCreateInfo info = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
        info.action = gripPose;
        info.subactionPath = handPath[h];
        info.poseInActionSpace.orientation.w = 1.0f;
        xrOk(xrCreateActionSpace(session, &info, &gripSpace[h]), "xrCreateActionSpace (grip)");
        info.action = aimPose;
        xrOk(xrCreateActionSpace(session, &info, &aimSpace[h]), "xrCreateActionSpace (aim)");
      }

      return true;
    }

    void logBindings() {
      if (loggedBindings || !xrEnumerateBoundSourcesForAction)
        return;

      loggedBindings = true;
      std::string list;
      uint32_t bound = 0;

      auto add = [&] (XrAction action, const char* name) {
        XrBoundSourcesForActionEnumerateInfo info = { XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO };
        info.action = action;
        XrPath sources[8] = { };
        uint32_t n = 0;

        if (!xrOk(xrEnumerateBoundSourcesForAction(session, &info, 8, &n, sources), "xrEnumerateBoundSourcesForAction"))
          return;

        list += str::format(list.empty() ? "" : "; ", name, " =");
        for (uint32_t i = 0; i < n; i++)
          list += " " + pathString(sources[i]);
        if (!n)
          list += " (NOT BOUND)";
        bound += n ? 1 : 0;
      };

      for (uint32_t i = 0; i < BoolBindingCount; i++)
        add(boolActions[i], BoolBindings[i].name);

      add(move, "move"); add(turn, "turn"); add(navigate, "navigate"); add(secondary, "secondary");
      add(gripPose, "grip_pose"); add(aimPose, "aim_pose"); add(triggerValue, "trigger_value"); add(squeezeValue, "squeeze_value");
      if (thumbRestBound) add(thumbRest, "thumb_touch_rest");
      Logger::info(str::format("VR: OpenXR: input bindings found (", bound, " actions bound): ", list));
    }

    // ---- 02/12: real hand tracking ----
    // Finger Tracking add-on 0.3 (logic used with permission): its options (smoothing 0.5, strength, the thumb's base following only 35 %, the palm's
    // sign flip) taken as ours; the joints read from OpenXR's XR_EXT_hand_tracking with the predicted display time of the input poll.
    void createHandTrackers() {
      handReady = false;

      if (!hasHandExt || !handSupported || !session)
        return;

      for (uint32_t h = 0; h < 2; h++) {
        XrHandTrackerCreateInfoEXT info = { XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT };
        info.hand = h ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
        info.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;

        // Both sources asked for: the joints come with the source they came from (a real hand, or made from a held controller)
        XrHandTrackingDataSourceEXT sources[2] = { XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT, XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT };
        XrHandTrackingDataSourceInfoEXT sourceInfo = { XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT };
        sourceInfo.requestedDataSourceCount = 2;
        sourceInfo.requestedDataSources = sources;

        if (hasHandSourceExt)
          info.next = &sourceInfo;

        XrResult r = xrCreateHandTrackerEXT(session, &info, &hands[h].tracker);

        if (XR_FAILED(r) && hasHandSourceExt) {
          xrOk(r, "xrCreateHandTrackerEXT (with the data sources)");
          info.next = nullptr;
          r = xrCreateHandTrackerEXT(session, &info, &hands[h].tracker);
        }

        if (!xrOk(r, "xrCreateHandTrackerEXT")) {
          hands[h].tracker = XR_NULL_HANDLE;
          Logger::err(str::format("VR: Hand tracking: the ", h ? "right" : "left", " hand's tracker was refused: that hand stays on its controller"));
          continue;
        }

        Logger::info(str::format("VR: Hand tracking: the ", h ? "right" : "left", " hand's tracker created", info.next ? " (data sources: real hand and controller)" : " (no data source)"));
      }

      handReady = hands[0].tracker || hands[1].tracker;
      const VrHandTrackingTuning& tune = vrHandTrackingTuning();
      Logger::info(str::format("VR: Hand tracking: ", handReady ? "ready" : "OFF (no tracker)", "; smoothing ", tune.smoothing, ", strength ", tune.strength,
        ", thumb base ", tune.thumbBase, ", flip palm ", tune.flipPalm ? 1 : 0, ", palm offset ", tune.palmOffset, " m, pitch ", tune.pitch,
        " deg (d3d9.vrHandTrackingSmoothing / Strength / ThumbBase / FlipPalm / PalmOffset / Pitch)"));
    }

    // The flexion of a child bone on its parent, toward the palm (OpenXR's joints: -Z along the bone to the tip, +Y out of the back / the nail)
    static float jointFlex(const XrPosef& parent, const XrPosef& child, float sign, float* spread = nullptr) {
      VrQuaternion qp = { parent.orientation.x, parent.orientation.y, parent.orientation.z, parent.orientation.w };
      VrQuaternion qc = { child.orientation.x, child.orientation.y, child.orientation.z, child.orientation.w };
      VrVector3 pf = vrRotate(qp, { 0.0f, 0.0f, -1.0f });
      VrVector3 pu = vrRotate(qp, { 0.0f, 1.0f, 0.0f });
      VrVector3 px = vrRotate(qp, { 1.0f, 0.0f, 0.0f });
      VrVector3 cf = vrRotate(qc, { 0.0f, 0.0f, -1.0f });

      if (spread)
        *spread = std::atan2(vrDot(cf, px), vrDot(cf, pf)) * 57.29578f;

      return sign * std::atan2(-vrDot(cf, pu), vrDot(cf, pf)) * 57.29578f;
    }

    // The joints' curls for the game's 19 finger bones (vr_hand_fingers.cpp's order), raw; the degrees kept for the log
    static void jointsToBones(const XrHandJointLocationEXT* j, float sign, float thumbBase, float* out, float* degrees, float* spreads) {
      // Real ranges taken as the game's fist (degrees): fingers' MCP 80, PIP 100, DIP 70; the thumb's MCP 55, IP 75
      auto curl = [] (float deg, float range) { return std::clamp(deg / range, -0.2f, 1.0f); };

      // Thumb: Thumb1 (its base on the palm) follows the MCP's curl only thumbBase of the way, Thumb11 the MCP, Thumb12 the IP
      float tMcp = jointFlex(j[XR_HAND_JOINT_THUMB_METACARPAL_EXT].pose, j[XR_HAND_JOINT_THUMB_PROXIMAL_EXT].pose, sign, &spreads[0]);
      float tIp  = jointFlex(j[XR_HAND_JOINT_THUMB_PROXIMAL_EXT].pose, j[XR_HAND_JOINT_THUMB_DISTAL_EXT].pose, sign);
      degrees[0] = tMcp; degrees[1] = tIp; degrees[2] = 0.0f;
      out[1] = curl(tMcp, 55.0f);
      out[2] = curl(tIp, 75.0f);
      out[0] = thumbBase * out[1];

      // Index .. little: Hand0N (the metacarpal) and FingerN with the MCP, FingerN1 the PIP, FingerN2 the DIP
      for (uint32_t f = 0; f < 4; f++) {
        uint32_t m = XR_HAND_JOINT_INDEX_METACARPAL_EXT + 5 * f;
        float mcp = jointFlex(j[m].pose, j[m + 1].pose, sign, &spreads[1 + f]);
        float pip = jointFlex(j[m + 1].pose, j[m + 2].pose, sign);
        float dip = jointFlex(j[m + 2].pose, j[m + 3].pose, sign);
        degrees[3 + 3 * f] = mcp; degrees[4 + 3 * f] = pip; degrees[5 + 3 * f] = dip;
        uint32_t b = 3 + 4 * f;
        out[b + 1] = curl(mcp, 80.0f);
        out[b + 2] = curl(pip, 100.0f);
        out[b + 3] = curl(dip, 70.0f);
        out[b]     = out[b + 1];
      }
    }

    // The OpenXR grip pose a controller held by this hand would have (the grip's axes from the palm joint: -Z along the fingers,
    // +X the palm's normal, out of the back for the right hand and out of the palm for the left; its centre palmOffset into the palm)
    static XrPosef gripFromPalm(const XrPosef& palm, uint32_t h, const VrHandTrackingTuning& tune) {
      VrPose p = toVr(palm);
      VrQuaternion axes = vrQuaternionFromAxisAngle({ 0.0f, 0.0f, 1.0f }, (h ? 90.0f : -90.0f) * 3.14159265f / 180.0f);
      VrQuaternion pitch = vrQuaternionFromAxisAngle({ 1.0f, 0.0f, 0.0f }, tune.pitch * 3.14159265f / 180.0f);
      VrPose grip;
      grip.orientation = vrNormalize(p.orientation * axes * pitch);
      grip.position = p.position + vrRotate(p.orientation, { 0.0f, -tune.palmOffset, 0.0f });
      return toXr(grip);
    }

    void updateHands(VrInputState& input, XrTime t) {
      LARGE_INTEGER now = qpcNow();
      float dt = handTime.QuadPart ? float(std::min(qpcMs(handTime, now) / 1000.0, 0.1)) : 0.0f;
      handTime = now;

      if (!handStatsAt.QuadPart)
        handStatsAt = now;

      const VrHandTrackingTuning& tune = vrHandTrackingTuning();
      bool wanted = vrHandTrackingOn();
      float sign = tune.flipPalm ? -1.0f : 1.0f;
      bool anyHand = false;

      for (uint32_t h = 0; h < 2; h++) {
        HandTrack& ht = hands[h];
        VrControllerState& c = input.controllers[h];
        bool ctrlActive = c.isActive;
        ht.stFrames++;

        bool valid = false, real = false;
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT] = { };

        if (handReady && ht.tracker && wanted) {
          XrHandTrackingDataSourceStateEXT source = { XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT };
          XrHandJointLocationsEXT locations = { XR_TYPE_HAND_JOINT_LOCATIONS_EXT };
          locations.next = hasHandSourceExt ? &source : nullptr;
          locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
          locations.jointLocations = joints;
          XrHandJointsLocateInfoEXT info = { XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT };
          info.baseSpace = stage;
          info.time = t;

          if (!xrOk(xrLocateHandJointsEXT(ht.tracker, &info, &locations), "xrLocateHandJointsEXT")) {
            ht.stErrors++;
          } else if (locations.isActive) {
            constexpr XrSpaceLocationFlags both = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
            valid = true;

            for (uint32_t i = 0; i < XR_HAND_JOINT_COUNT_EXT && valid; i++)
              valid = (joints[i].locationFlags & both) == both;

            if (valid) {
              ht.stValid++;

              if (hasHandSourceExt && source.isActive) {
                real = source.dataSource == XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
                (real ? ht.stSrcHand : ht.stSrcCtrl)++;
              } else {
                // no source told: a real hand when its controller is not tracked
                real = !ctrlActive;
                ht.stSrcNone++;
              }
            }
          }
        }

        // The controller's own pose kept for the fades
        if (ctrlActive && !real) {
          ht.lastCtrlGrip = c.gripPose;
          ht.haveCtrl = true;
        }

        // Joints from a held controller: how far our grip made from the palm is from the controller's (the log's check of the grip made)
        if (valid && !real && rawGripValid[h]) {
          VrPose made = toVr(gripFromPalm(joints[XR_HAND_JOINT_PALM_EXT].pose, h, tune));
          VrPose ctrl = toVr(rawGrip[h]);
          VrPose rel = vrCompose(vrInverse(made), ctrl);
          float w = std::clamp(std::abs(rel.orientation.w), 0.0f, 1.0f);
          ht.stCmpPos += vrLength(rel.position);
          ht.stCmpAngle += 2.0 * std::acos(w) * 57.29578;
          ht.stCmpOffset = ht.stCmpOffset + rel.position;
          ht.stCmp++;
        }

        ht.sinceReal = real ? 0.0 : ht.sinceReal + dt;
        // a real hand lost for a moment (out of the cameras' view) is held 0.4 s, unless its controller came back
        bool useHand = wanted && (real || (ht.haveHand && ht.sinceReal < 0.4 && !ctrlActive));

        if (real) {
          float raw[VrFingerBoneCount], degrees[15], spreads[5];
          jointsToBones(joints, sign, tune.thumbBase, raw, degrees, spreads);
          float a = ht.boneInit ? 1.0f - std::pow(tune.smoothing, dt * 90.0f) : 1.0f;

          for (uint32_t i = 0; i < VrFingerBoneCount; i++)
            ht.bone[i] += (tune.strength * raw[i] - ht.bone[i]) * a;

          ht.boneInit = true;
          // the per-finger mean of the phalanges (the thumb: its two outer bones)
          ht.summary[uint32_t(VrFinger::Thumb)] = 0.5f * (ht.bone[1] + ht.bone[2]);

          for (uint32_t f = 0; f < 4; f++) {
            uint32_t b = 3 + 4 * f;
            ht.summary[1 + f] = (ht.bone[b + 1] + ht.bone[b + 2] + ht.bone[b + 3]) / 3.0f;
          }

          VrPose made = vrCompose(toVr(gripFromPalm(joints[XR_HAND_JOINT_PALM_EXT].pose, h, tune)), ocGripInverse(VrHand(h)));
          float ap = ht.haveHand ? 1.0f - std::pow(tune.smoothing * 0.5f, dt * 90.0f) : 1.0f;
          ht.lastHandGrip = ht.haveHand ? vrLerp(ht.lastHandGrip, made, ap) : made;
          ht.haveHand = true;

          if (!ht.engaged && ht.samples < 3) {
            ht.samples++;
            const XrPosef& palm = joints[XR_HAND_JOINT_PALM_EXT].pose;
            std::string line = str::format("VR: Hand tracking: the ", h ? "right" : "left", " hand engaged (sample ", ht.samples, "): palm at (",
              palm.position.x, ", ", palm.position.y, ", ", palm.position.z, "); ");
            static const char* const Names[5] = { "thumb", "index", "middle", "ring", "little" };
            line += str::format("thumb MCP ", int(degrees[0]), " IP ", int(degrees[1]), " deg spread ", int(spreads[0]), " -> Thumb1 ", raw[0], " Thumb11 ", raw[1], " Thumb12 ", raw[2]);

            for (uint32_t f = 0; f < 4; f++) {
              uint32_t b = 3 + 4 * f;
              line += str::format("; ", Names[1 + f], " MCP ", int(degrees[3 + 3 * f]), " PIP ", int(degrees[4 + 3 * f]), " DIP ", int(degrees[5 + 3 * f]),
                " deg spread ", int(spreads[1 + f]), " -> ", raw[b + 1], " / ", raw[b + 2], " / ", raw[b + 3]);
            }

            if (ht.haveCtrl)
              line += str::format("; the made grip ", vrLength(made.position - ht.lastCtrlGrip.position) * 100.0f, " cm from the controller's last pose");

            Logger::info(line);
          }
        }

        if (useHand != ht.engaged) {
          ht.engaged = useHand;
          ht.stEngaged++;
          Logger::info(str::format("VR: Hand tracking: the ", h ? "right" : "left", useHand ? " hand: real hand tracking (controller put down)" : " hand: back to its controller",
            " (fade 0.2 s)"));
        }

        float target = useHand && ht.haveHand ? 1.0f : 0.0f;
        ht.weight = dt > 0.0f ? (target > ht.weight ? std::min(target, ht.weight + dt * 5.0f) : std::max(target, ht.weight - dt * 5.0f)) : target;
        (useHand ? ht.stHandPath : ht.stCtrlPath)++;

        if (ht.weight > 0.0f && ht.haveHand) {
          VrPose ctrlPose = ctrlActive && !useHand ? c.gripPose : ht.haveCtrl ? ht.lastCtrlGrip : ht.lastHandGrip;
          VrFingerCurls ctrlCurls = ctrlActive && c.hasFingers ? c.fingerCurl : VrFingerCurls();
          c.isActive  = true;
          c.gripPose  = ht.weight >= 1.0f ? ht.lastHandGrip : vrLerp(ctrlPose, ht.lastHandGrip, ht.weight);
          c.aimPose   = vrCompose(c.gripPose, ocTip(VrHand(h)));
          c.hasFingers = true;

          for (uint32_t f = 0; f < VrFingerCount; f++)
            c.fingerCurl[f] = std::clamp(ctrlCurls[f] + (ht.summary[f] - ctrlCurls[f]) * ht.weight, 0.0f, 1.0f);

          vrSetTrackedFingerBones(VrHand(h), ht.weight, ht.bone, ht.summary);
          anyHand = true;
        } else {
          vrSetTrackedFingerBones(VrHand(h), 0.0f, nullptr, VrFingerCurls());
        }
      }

      if (anyHand)
        input.hasActions = true;

      // The stats: every 5 s while a hand was seen or something failed, else every 60 s
      if (qpcMs(handStatsAt, now) >= 5000.0) {
        bool busy = false;

        for (const HandTrack& ht : hands)
          busy |= ht.stValid || ht.stErrors || ht.stHandPath || ht.stEngaged;

        if (busy || ++handStatsQuiet >= 12) {
          handStatsQuiet = 0;
          std::string line = str::format("VR: Hand tracking: last ", int(qpcMs(handStatsAt, now) / 1000.0 + 0.5), " s", handReady ? "" : " (no tracker)",
            wanted ? "" : " (d3d9.vrHandTracking off)");

          for (uint32_t h = 0; h < 2; h++) {
            HandTrack& ht = hands[h];
            line += str::format("; ", h ? "right" : "left", ": polls ", ht.stFrames, ", valid joints ", ht.stValid, " (real hand ", ht.stSrcHand,
              ", from controller ", ht.stSrcCtrl, ", source not told ", ht.stSrcNone, "), hand path ", ht.stHandPath, ", controller path ", ht.stCtrlPath,
              ", switches ", ht.stEngaged, ", xr errors ", ht.stErrors);

            if (ht.stCmp) {
              VrVector3 o = ht.stCmpOffset * (100.0f / float(ht.stCmp));
              line += str::format(", grip made from the palm vs the controller's: ", ht.stCmpPos * 100.0 / ht.stCmp, " cm (", o.x, ", ", o.y, ", ", o.z,
                " cm in the made grip) and ", ht.stCmpAngle / ht.stCmp, " deg");
            }

            ht.stFrames = ht.stValid = ht.stSrcHand = ht.stSrcCtrl = ht.stSrcNone = ht.stHandPath = ht.stCtrlPath = ht.stErrors = ht.stEngaged = 0;
            ht.stCmp = 0; ht.stCmpPos = ht.stCmpAngle = 0.0; ht.stCmpOffset = { };
          }

          Logger::info(line);
        } else {
          for (HandTrack& ht : hands) {
            ht.stFrames = ht.stHandPath = ht.stCtrlPath = 0;
          }
        }

        handStatsAt = now;
      }
    }

    // ---- the fill thread ----
    void fillLoop();
    void fillSlot();
    void logStats();
  };


  void VrOpenXrBackend::Impl::vrDesktopNoteFocus(bool focused) {
    // (the desktop watcher's headset state as OpenVR's activity levels: 2 = in use, 1 = idle)
    vrDesktopNoteHeadset(focused ? 2 : 1, true, state.load());
    vrDesktopNoteInteraction(focused);
  }


  void VrOpenXrBackend::Impl::fillLoop() {
    Logger::info(str::format("VR: OpenXR: the fill thread ", GetCurrentThreadId(), " owns the frame loop (xrWaitFrame / xrBeginFrame / xrEndFrame and the swapchains) "
      "from the first frame; a slot waits for the game's new frame up to ", fillWait, " of the period (d3d9.vrOpenXrFillWait)"));
    statsSince = qpcNow();

    while (!stop) {
      pollEvents();

      if (!running) {
        Sleep(10);
        continue;
      }

      fillSlot();
    }

    Logger::info("VR: OpenXR: the fill thread ends");
  }


  void VrOpenXrBackend::Impl::fillSlot() {
    XrFrameWaitInfo waitInfo = { XR_TYPE_FRAME_WAIT_INFO };
    XrFrameState fs = { XR_TYPE_FRAME_STATE };
    LARGE_INTEGER before = qpcNow();
    fillCallAt.store(before.QuadPart);
    fillCall.store(1);   // 06/12 (perf): seen by pollInput
    XrResult r = xrWaitFrame(session, &waitInfo, &fs);
    fillCall.store(0);
    LARGE_INTEGER waited = qpcNow();

    if (!xrOk(r, "xrWaitFrame (fill thread)")) {
      std::lock_guard<std::mutex> lock(statsMutex);
      stWaitFail++;
      Sleep(5);
      return;
    }

    // 02/12: our last copy into the swapchains, finished on the GPU by now? (queued behind the game's own work on the same queue)
    if (copyPending >= 0) {
      bool done = vk.getFenceStatus(binding.device, fencesB[copyPending]) == VK_SUCCESS;
      std::lock_guard<std::mutex> lock(statsMutex);

      if (done) {
        double ms = qpcMs(copySubmitted, waited);
        stCopyDoneMs += ms;
        stCopyDoneMost = std::max(stCopyDoneMost, ms);
        stCopies++;
        copyPending = -1;
      } else {
        stCopyLateSlot++;
      }
    }

    const XrDuration rawPeriod = fs.predictedDisplayPeriod > 0 ? fs.predictedDisplayPeriod : 11111111;

    // 02/12: SSW / half rate: the period twice the display's own
    {
      float hz = 0.0f;

      if (!idealPeriod || rawPeriod < idealPeriod) {
        if (hasRefreshRate && XR_SUCCEEDED(xrGetDisplayRefreshRateFB(session, &hz)) && hz > 1.0f)
          idealPeriod = XrDuration(1e9 / double(hz));
        else
          idealPeriod = rawPeriod;
      }

      bool half = rawPeriod > idealPeriod * 3 / 2;

      // 06/12 round 14 (perf-0512; 060055: 158 flips in ~400 s, most 'off' spells one or two slots): the new mode only after its period
      // held 2 slots (on) / 6 slots (off); the shorter ones counted as blips, the mode (its display-time bias) kept
      if (half != ssw) {
        if (half != sswCandidate || !sswCandidateSlots)
          sswCandidateSlots = 0;

        sswCandidate = half;
        sswCandidateSlots++;

        if (sswCandidateSlots < (half ? 2u : 6u))
          half = ssw;
      } else if (sswCandidateSlots) {
        std::lock_guard<std::mutex> s(statsMutex);
        stSswBlips++;
        sswCandidateSlots = 0;
      }

      if (half != ssw) {
        sswCandidateSlots = 0;
        // the lateness of each mode kept apart: this mode's last value back
        lateBiasMode[ssw ? 1 : 0] = lateBias;
        lateBias = lateBiasMode[half ? 1 : 0];
        ssw = half;
        {
          std::lock_guard<std::mutex> s(statsMutex);
          stSswSwitches++;
        }
        // 06/12: the share really used (the compatible mode's 0.95, not d3d9.vrOpenXrSswWait's 0.6 as this line said before)
        const bool compatNow = g_sswCompatible.load(std::memory_order_relaxed);
        Logger::info(str::format("VR: OpenXR: ", half ? "SSW / HALF RATE ON" : "SSW / half rate off", ": the runtime's period ", double(rawPeriod) * 1e-6,
          " ms (the display's ", double(idealPeriod) * 1e-6, " ms); ", half ? "no repeats while a game frame can be waited for (up to " : "",
          half ? str::format(compatNow ? 0.95f : sswWait, " of the period", compatNow && g_sswOneAhead.load(std::memory_order_relaxed)
            ? "; one slot ahead: a frame begun in a slot is shown in the next" : "", "), frame gen off" ) : std::string("repeats and frame gen as before"),
          "; the display time pushed ", lateBias.load(), " periods (this mode's); ", stSswBlips, " short blips ignored so far"));
        g_vrSswHalfRate = half;   // 06/12 round 14: the menu's estimate

        // 06/12: the first 36 slots after the switch measured (VR: Event ssw_flip); spacing across the switch not counted
        {
          std::lock_guard<std::mutex> s(statsMutex);
          flipWatch = 36;
          flipTo = half;
          fwNew = fwRepeat = fwLate = fwUneven = 0;
          fwBlips0 = stSswBlips;
        }
        sswLastReal = sswLastSlot = 0;
      }
    }

    // 06/12 (log 060134: 1171 single-slot 'blips' of the runtime's period, the mode held): with the compatible mode a blip slot takes the
    // HELD mode's period (the SSW period while SSW is held, the display's while it is not) for the wait, the game's display time and the counts
    const bool compatOn = g_sswCompatible.load(std::memory_order_relaxed);
    const bool blipSlot = idealPeriod && ((rawPeriod > idealPeriod * 3 / 2) != bool(ssw));
    const XrDuration period = compatOn && blipSlot ? (ssw ? idealPeriod * 2 : idealPeriod) : rawPeriod;
    // 06/12 round 3: our frame gen at half rate (see g_fgHalf): every other slot is the game's (real), the one between generated
    // 08/12 (fgmenu2-0812, d3d9.vrFrameGenMenuPlain): in a menu the plain path, as with the frame gen off (fgWanted = the user's frame gen)
    // 10/12 (mwpace1012, d3d9.vrModwvrPacing): MODWVR's lockstep (vr_modwvr_pacing.h): no frame gen, no SSW label, no plain hold
    const bool mwOn = vrModwvrPacingOn();
    const bool fgWanted = frameGenNow() && !ssw && !mwOn;
    vrComposeSetAfterWanted((fgWanted && g_fgPanelsAfter.load(std::memory_order_relaxed)) || vrUpscalerHostAsyncOn());   // 08/12 (fgpanel0812; hostasync0812: the overlay set is what the fill thread composes over the host's output)
    const bool menuPlain = menuPlainStep(fgWanted, waited);
    const bool fgOn = fgWanted && !menuPlain;
    // 06/12 round 5: the plain path (no SSW, no frame gen) and its depth label (not with the cadence lock, which holds frames itself)
    const bool plainMode = !ssw && !fgOn;
    // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): only on the plain path with the frame gen not wanted at all (its menus' plain path excluded)
    const bool yawPath = !ssw && !frameGenNow();
    vrYawWarpSetPathOk(yawPath);
    const bool plainOn = plainMode && !mwOn && g_plainLabel.load(std::memory_order_relaxed) && g_cadenceMode.load(std::memory_order_relaxed) == 0
      && !g_cadenceHost36.load(std::memory_order_relaxed);
    plainNow.store(plainOn, std::memory_order_relaxed);
    bool plainHeld = false;
    // 10/12 (latencia1012): the trace's checks; the early submit only on the plain path with its label on (no SSW, no frame gen)
    const bool latOn = g_latTrace.load(std::memory_order_relaxed) || g_plainTimeLabel.load(std::memory_order_relaxed) || g_plainEarly.load(std::memory_order_relaxed);
    const bool earlyOn = plainOn && g_plainEarly.load(std::memory_order_relaxed) && ownQueue;
    bool takenEarly = false;
    // 08/12 (fgmodwvr0812, d3d9.vrFrameGenModwvr): MODWVR's fill mode in place of the half rate (see g_fgModwvr)
    const bool fgFill = fgOn && g_fgModwvr.load(std::memory_order_relaxed);
    const bool fgHalf = fgOn && !fgFill && g_fgHalf.load(std::memory_order_relaxed);
    fillNow.store(fgFill, std::memory_order_relaxed);
    fillSlotNow = fgFill;
    std::string fgEvent;
    std::string fillEvent;

    if (fgFill != fillWas) {
      fillWas = fgFill;

      if (fillLines < 300) {
        fillLines++;
        fillEvent = fgFill
          ? str::format("VR: Frame Gen fill (MODWVR, d3d9.vrFrameGenModwvr) ON (fgmath0912: plan ", g_fgFillPlanModwvr.load() ? "MODWVR 0.6P-2ms" : "ceil",
              ", slot wait ", g_fgFillSlotWait.load() ? "0.75P" : "off", ", motion ", g_fgFillMotion.load() ? "MODWVR" : "ours", ", baked refuse ",
              g_fgBakedRefuse.load() ? "on" : "off", "): the game free, each frame drawn for depth ", fillDepth.load(),
              " (the 85th percentile of the last ", fillHistN, " ready depths), a real frame shown in its slot",
              g_fgModwvrHold.load() ? " (held to it when done earlier)" : " (shown when done, d3d9.vrFrameGenModwvrHold off)", ", every other slot generated; game step ",
              g_fgLockFrameTime.load() ? "= the display step (d3d9.vrFrameGenLockFrameTime)" : "measured (d3d9.vrFrameGenLockFrameTime off)", "; hand capsules ",
              g_fgHandCapsules.load() ? "ON" : "off", " (d3d9.vrFrameGenHandCapsules); 'VR: Stats fg_fill'")
          : std::string("VR: Frame Gen fill (MODWVR) off: ") + (!frameGenNow() ? "the frame gen off" : ssw ? "SSW on" : menuPlain ? "a menu (plain path)" : "?");
      }
    }

    // (08/12 fgmenu2-0812: the event follows the user's frame gen and SSW, not the menus' plain spells: those have their own lines)
    {
      const bool wantedHalf = fgWanted && !g_fgModwvr.load(std::memory_order_relaxed) && g_fgHalf.load(std::memory_order_relaxed);

      if (fgWanted != fgWantedWas || wantedHalf != fgWantedHalfWas) {
        fgEvent = str::format("VR: Event fg_switch: to=", fgWanted ? "on" : "off", " half=", wantedHalf ? 1 : 0, " ssw=", ssw ? 1 : 0,
          " fill=", fgWanted && g_fgModwvr.load(std::memory_order_relaxed) ? 1 : 0);

        // 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse): back on (from SSW or off): the captures made meanwhile may hold our panels
        // (no panels-after copy while it was off) and the camera history is old: forgotten, as the menu return does
        if (fgWanted && !fgWantedWas && g_fgBakedRefuse.load(std::memory_order_relaxed)) {
          const uint32_t forgot = vrFrameGenForgetHistory();
          fgEvent += str::format(" forgot=", forgot, " (d3d9.vrFrameGenBakedPanelRefuse)");
          std::lock_guard<std::mutex> s(statsMutex);
          stFgReturnForget++;
        }
        fgWantedWas = fgWanted;
        fgWantedHalfWas = wantedHalf;
      }
    }

    if (fgOn != fgWas || fgHalf != fgHalfWas) {
      fgWas = fgOn;
      fgHalfWas = fgHalf;
      fgTick = 0;
      fgLastReal = 0;
      fgGrid = 2;   // 08/12 (fgveic24-0812): set again below in this very slot (a game slot) when in a vehicle
    }

    // 08/12 (fgveic24-0812, d3d9.vrFrameGenVehicleThird): in a vehicle 0.5 s in a row (the shown frame's capture) the grid of 3; the state kept
    // while the half rate is off (a menu's plain spell in the car: back at 24 at once); the grid changed only at a game slot (fgTick 0)
    std::string thirdEvent;

    if (!g_fgVehThird.load(std::memory_order_relaxed)) {
      vtWant = vtState = false;
    } else if (fgHalf) {
      const bool inVeh = shownCapture && vrFrameGenCaptureInVehicle(shownCapture);

      if (inVeh != vtWant || !vtSince.QuadPart) {
        vtWant = inVeh;
        vtSince = waited;
      }

      if (vtState != vtWant && qpcMs(vtSince, waited) >= 500.0)
        vtState = vtWant;
    }

    if (fgHalf && fgTick == 0) {
      const uint32_t want = vtState ? 3u : 2u;

      if (want != fgGrid) {
        // the depth label carried over in time (game slots of 27.8 <-> 41.7 ms), then followed as before
        const uint32_t d = std::max(1u, sswDepth.load(std::memory_order_relaxed));
        const uint32_t nd = want == 3u ? std::clamp((d * 2u + 1u) / 3u, 1u, 2u) : std::clamp((d * 3u + 1u) / 2u, 1u, g_fgDepth3.load(std::memory_order_relaxed) ? 3u : 2u);
        sswDepth.store(nd, std::memory_order_relaxed);
        depthRun = 0;
        const LARGE_INTEGER now = qpcNow();

        if (vtLines < 200) {
          vtLines++;
          thirdEvent = want == 3u
            ? str::format("VR: Frame Gen: vehicle 24 real (1+2) (d3d9.vrFrameGenVehicleThird): in a vehicle for 0.5 s: the game every 3rd slot (",
                double(period) * 3e-6, " ms), 2 generated between (+1 and +2 slots from the real one); depth label ", d, " -> ", nd, " (game slots)")
            : str::format("VR: Frame Gen: back to 36 (1+1): ", vtState ? "?" : "out of the vehicle for 0.5 s", " after ", int(qpcMs(vtFrom, now) / 100.0) / 10.0,
                " s at 24 (", vtSlots, " slots: real on the grid ", vtReal, ", missed ", vtMiss, ", generated +1 ", vtGen1, " / +2 ", vtGen2, "); depth label ", d, " -> ", nd);
        }

        if (want == 3u) {
          vtFrom = now;
          vtSlots = vtReal = vtGen1 = vtGen2 = vtMiss = 0;
        }

        fgGrid = want;
        std::lock_guard<std::mutex> s(statsMutex);
        stFgThirdSwitches++;
      }
    }

    const uint32_t fgPhase = fgHalf ? fgTick : 0;   // 0 = the game's slot, 1..fgGrid-1 generated
    const bool fgOdd = fgHalf && fgPhase != 0;
    const bool fgThird = fgHalf && fgGrid == 3u;
    fgTick = fgHalf ? (fgTick + 1) % fgGrid : 0;
    fgHalfNow.store(fgHalf, std::memory_order_relaxed);
    const bool oneAhead = !mwOn && ((ssw && compatOn && g_sswOneAhead.load(std::memory_order_relaxed)) || fgHalf);   // (10/12 mwpace1012: never with it)
    // 07/12 (fgveic0712, d3d9.vrFrameGenHoldEarly): at the frame gen's half rate a real frame waits for the slot it was drawn for
    const bool holdEarlyNow = fgHalf && g_fgHoldEarly.load(std::memory_order_relaxed);
    bool fgHeldNow = false;
    uint64_t mySlot = 0;

    // 10/12 (mwpace1012, d3d9.vrModwvrPacing): xrBeginFrame right after xrWaitFrame, before the slot goes to the game (MODWVR's poll
    // 0x1087e5c0: wait, begin, then the poses for that display time); the begin below is then skipped
    bool mwBegun = false;
    XrResult mwBeginResult = XR_SUCCESS;

    if (mwOn) {
      lockFill();
      XrFrameBeginInfo mwBegin = { XR_TYPE_FRAME_BEGIN_INFO };
      fillCallAt.store(qpcNow().QuadPart);
      fillCall.store(2);
      mwBeginResult = xrBeginFrame(session, &mwBegin);
      fillCall.store(0);
      unlockFill();
      mwBegun = true;
    }

    // The slot for the game's waitFrame (06/12 round 3: at half rate only every other slot, with twice the period)
    {
      std::lock_guard<std::mutex> lock(slotMutex);

      if (!fgFill)
        mwLastLabel = 0;   // 09/12 (fgmath0912): MODWVR's last label forgotten out of the fill mode

      if (!fgOdd) {
        slotSeq++;
        slotDisplay = fs.predictedDisplayTime;
        slotPeriod  = fgHalf ? period * fgGrid : period;   // (08/12 fgveic24-0812: 3 in a vehicle)
        slotRender  = fs.shouldRender;
        slotQpc     = waited;
      }

      mySlot = slotSeq;
    }
    if (!fgOdd)
      slotCv.notify_all();

    if (mwOn)
      vrModwvrPacingPublished(mySlot);   // 10/12 (mwpace1012): the game thread, waiting after its last hand-over, goes on (MODWVR's xrWaitFrame returned)

    // 10/12 (mwpace1012, d3d9.vrModwvrPacing): the game's frame for this slot waited for (MODWVR ends a frame only when his game's Present
    // comes: no repeats from us while it draws); a frame not shown yet is enough (a late one of an earlier slot too), as is the game
    // saying it has none for this slot; the async FSR 4 host's output up to d3d9.vrModwvrPacingHostWaitMs; the guard
    // d3d9.vrModwvrPacingMaxWaitMs (a load, a hitch) then the slot repeats the last frame as before
    double mwGameWaitMs = 0.0;
    bool mwTimedOut = false, mwEmpty = false;

    if (mwOn && !stop && XR_SUCCEEDED(mwBeginResult)) {
      std::unique_lock<std::mutex> lock(frameMutex);
      const LARGE_INTEGER mwFrom = qpcNow();
      const double capMs = vrModwvrPacingMaxWaitMs();
      const double hostCapMs = vrModwvrPacingHostWaitMs();
      double hostFromMs = -1.0;

      while (!stop && running) {
        int32_t unseen = -1;

        for (int32_t k = 0; k < int32_t(ringCount); k++)
          if (meta[k].seq > shownSeq && (unseen < 0 || meta[k].seq > meta[unseen].seq))
            unseen = k;

        const double el = qpcMs(mwFrom, qpcNow());

        if (unseen >= 0) {
          if (!meta[unseen].hostFrame || hostCapMs <= 0.0 || slotDone(unseen))   // (11/12 mwpace1012b: HostWaitMs 0 = never)
            break;

          if (hostFromMs < 0.0)
            hostFromMs = el;

          if (el - hostFromMs >= hostCapMs)
            break;

          frameCv.wait_for(lock, std::chrono::milliseconds(1));
          continue;
        }

        if (submittedSlot >= mySlot) {
          mwEmpty = true;
          break;
        }

        if (el >= capMs) {
          mwTimedOut = true;
          break;
        }

        frameCv.wait_for(lock, std::chrono::microseconds(int64_t(std::min(5.0, capMs - el) * 1000.0) + 1));
      }

      mwGameWaitMs = qpcMs(mwFrom, qpcNow());
    }


    // 02/12 (the X1 log: 84-93 slots/s at 120 Hz, the slot's 0.8-period wait for a new frame made the thread miss display slots): the
    // newest frame AT ONCE (d3d9.vrOpenXrFillWait now 0 by default; the game's display time is the next slot's, see waitFrame), then
    // begin, copy and end without waiting
    bool fresh = false;
    int32_t index = -1;
    uint32_t gen = 0;
    std::array<VrEyeView, 2> views;
    XrTime takenDisplay = 0;
    uint64_t takenCapture = 0, takenSignal = 0;
    uint64_t takenSlot = 0;          // 06/12 (SSW measures)
    uint64_t takenSkipped = 0;       // 06/12 round 2: frames passed over (never shown) by this one
    uint64_t takenReady = 0;         // 06/12 round 5
    SlotMeta takenLat;               // 10/12 (latencia1012): the taken frame's record (its lat* fields)
    int64_t takenAtQpc = 0;          // 10/12 (latencia1012): when this slot took it (QPC)
    LARGE_INTEGER takenTook = { };
    bool waitingGpu = false;
    RideNote takenRide, rideNewest;
    VrYawNote takenYaw, yawNewest;   // 10/12 (yawwarp1012)
    XrTime yawNewestDisplay = 0;
    bool yawKeptNow = false;
    VrSlotCam takenCam;              // 07/12 (heli0712)
    XrTime rideNewestDisplay = 0;
    // 08/12 (fgmodwvr0812): fill mode: a done frame held for a later slot; a frame due by this slot not done yet (or still drawn by the
    // game); the taken frame's label depth and controllers
    bool fillHeld = false, fillDue = false;
    uint32_t takenDepth = 0;
    double takenPredMs = 0.0;
    double takenLateMs = 0.0;   // 08/12 (ghost0812)
    XrPosef takenGrip[2] = { }, takenAim[2] = { };
    bool takenGripValid[2] = { };
    // 08/12 (hostasync0812): the taken frame's host frame (0: the ring holds its eyes already), overlay set, frame gen picture
    uint64_t takenHostFrame = 0;
    uint32_t takenHostSlot = 0;
    int32_t takenOverlaySet = -1;
    VkImage takenHostFinal[2] = { };
    bool hostNotYet = false;
    {
      std::unique_lock<std::mutex> lock(frameMutex);

      if (fillWait > 0.0f) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(int64_t(double(period) * double(fillWait)));
        frameCv.wait_until(lock, deadline, [this] { return frameSeq != shownSeq || stop; });
      }

      // 09/12 (fgmath0912, d3d9.vrFrameGenFillSlotWait): MODWVR's fill thread waits up to 0.75 P from the wait's return (0x108478a8: QPC
      // after the wait + max(P x 0.75 [0x10aa2a88], P x 0.6)) for the real frame labelled for THIS slot (0x10847e34 -> 0x106020b0, timeout
      // in ms): the game still drawing it (not submitted) or the GPU still on it. Done in time: shown below as a real one; else generated
      if (fgFill && g_fgFillSlotWait.load(std::memory_order_relaxed) && !stop) {
        const double limitMs = double(period) * 1e-6 * 0.75;
        const XrTime pdt = fs.predictedDisplayTime;
        auto forThisSlot = [&] (XrTime label) { return label > 0 && label + period / 2 >= pdt && label <= pdt + period / 2; };
        bool expected = false, got = false;
        const LARGE_INTEGER began = qpcNow();

        while (!stop) {
          bool ready = false, hostPending = false;
          uint64_t pendingSignal = 0;

          for (int32_t k = 0; k < int32_t(ringCount); k++) {
            if (meta[k].seq > shownSeq && forThisSlot(meta[k].display)) {
              if (slotDone(k))
                ready = true;
              else if (meta[k].hostFrame && counterAtLeast(semA, meta[k].signal))
                hostPending = true;
              else if (!pendingSignal || meta[k].signal < pendingSignal)
                pendingSignal = meta[k].signal;
            }
          }

          const uint64_t gs = gameSlotNow.load(std::memory_order_relaxed);
          const bool drawing = gs && submittedSlot < gs && forThisSlot(XrTime(gameLabel.load(std::memory_order_relaxed)));

          if (ready) {
            got = expected;
            break;
          }

          if (!pendingSignal && !drawing && !hostPending)
            break;

          expected = true;
          const double leftMs = limitMs - qpcMs(waited, qpcNow());

          if (leftMs <= 0.0)
            break;

          if (pendingSignal && waitSemaphores && !hostPending) {
            VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
            wi.semaphoreCount = 1;
            wi.pSemaphores = &semA;
            wi.pValues = &pendingSignal;
            lock.unlock();
            waitSemaphores(binding.device, &wi, uint64_t(leftMs * 1e6));
            lock.lock();
          } else if (pendingSignal || hostPending) {
            frameCv.wait_for(lock, std::chrono::milliseconds(1));
          } else {
            frameCv.wait_for(lock, std::chrono::nanoseconds(int64_t(leftMs * 1e6)));
          }
        }

        if (expected) {
          std::lock_guard<std::mutex> s(statsMutex);
          stFsWaitSlots++;
          stFsWaitMs += qpcMs(began, qpcNow());
          (got ? stFsWaitGot : stFsWaitMiss)++;
        }
      }

      // 02/12 (SSW): a new frame DONE on the GPU waited for, up to d3d9.vrOpenXrSswWait of the period (checked each ms: the GPU's own
      // completion is not signalled to this thread)
      const float sswWaitNow = compatOn ? 0.95f : sswWait;   // 05/12 round 6b

      if (oneAhead && !fgOdd) {
        // 06/12: only a frame begun in an EARLIER slot is waited for (the one begun in this slot is drawn for the next); the GPU's own
        // signal wakes this thread (vkWaitSemaphores, the lock let go meanwhile), the game's submission the condition variable
        // (06/12 round 3: at the frame gen's half rate up to d3d9.vrOpenXrFrameGenHalfWait of the display period, then a generated frame)
        LARGE_INTEGER began = qpcNow();
        const double waitShare = fgHalf ? double(g_fgHalfWait.load(std::memory_order_relaxed)) : double(sswWaitNow);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(int64_t(double(period) * waitShare));
        bool waitedAny = false, expected = false, gotOlder = false;

        while (!stop) {
          bool ready = false, hostPending = false;
          uint64_t pendingSignal = 0;

          for (int32_t k = 0; k < int32_t(ringCount); k++) {
            if (meta[k].seq > shownSeq && meta[k].slot < mySlot && !(holdEarlyNow && meta[k].display > fs.predictedDisplayTime + period / 2)) {
              if (slotDone(k))
                ready = true;
              else if (meta[k].hostFrame && counterAtLeast(semA, meta[k].signal))
                hostPending = true;   // 08/12 (hostasync0812): the game's part done, the host's output not yet (looked at each ms)
              else if (!pendingSignal || meta[k].signal < pendingSignal)
                pendingSignal = meta[k].signal;
            }
          }

          // the game still drawing a frame it began in an earlier slot (taken, not submitted yet)
          const uint64_t gameSlot = gameSlotNow.load(std::memory_order_relaxed);
          const bool drawing = gameSlot && gameSlot < mySlot && submittedSlot < gameSlot
            && !(holdEarlyNow && gameSlot + sswDepth.load(std::memory_order_relaxed) > mySlot);   // 07/12 (fgveic0712): drawn for a later slot

          if (ready) {
            gotOlder = true;
            break;
          }

          if (!pendingSignal && !drawing && !hostPending)
            break;

          expected = true;
          const auto now = std::chrono::steady_clock::now();

          if (now >= deadline)
            break;

          waitedAny = true;

          if (pendingSignal && waitSemaphores && !hostPending) {
            const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count());
            VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
            wi.semaphoreCount = 1;
            wi.pSemaphores = &semA;
            wi.pValues = &pendingSignal;
            lock.unlock();
            waitSemaphores(binding.device, &wi, ns);
            lock.lock();
          } else if (pendingSignal || hostPending) {
            frameCv.wait_for(lock, std::chrono::milliseconds(1));
          } else {
            frameCv.wait_until(lock, deadline);
          }
        }

        const double waitedMs = qpcMs(began, qpcNow());
        std::lock_guard<std::mutex> s(statsMutex);

        if (waitedAny) {
          stSswWaited++;
          stSswWaitMs += waitedMs;
          const double over = waitedMs - double(period) * waitShare * 1e-6;

          if (over > 0.0) {
            stSswOverMs += over;
            stSswOverMost = std::max(stSswOverMost, over);
          }
        }

        if (expected && !gotOlder)
          stSswGaveUp++;
        else if (!expected && !gotOlder)
          stSswNothing++;
      } else if (ssw && sswWaitNow > 0.0f && !mwOn) {   // (10/12 mwpace1012: not with it, the frame is taken still on the GPU)
        auto readyNew = [this] {
          for (int32_t k = 0; k < int32_t(ringCount); k++) {
            if (meta[k].seq > shownSeq && slotDone(k))
              return true;
          }
          return false;
        };

        LARGE_INTEGER began = qpcNow();
        auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(int64_t(double(period) * double(sswWaitNow)));
        bool waitedAny = false;

        while (!readyNew() && !stop && std::chrono::steady_clock::now() < deadline) {
          waitedAny = true;
          frameCv.wait_for(lock, std::chrono::milliseconds(1));
        }

        if (waitedAny) {
          std::lock_guard<std::mutex> s(statsMutex);
          stSswWaited++;
          stSswWaitMs += qpcMs(began, qpcNow());
        }
      }

      // 09/12 (hostgpuwait0912): this pick looks at every host frame whose OUT is done (the game's ring keeps such a frame until then):
      // the oldest not shown yet whose game part (counter A) is not done is not looked at yet
      {
        uint64_t notReady = 0;

        for (int32_t k = 0; k < int32_t(ringCount); k++)
          if (meta[k].hostFrame && meta[k].seq > shownSeq && !counterAtLeast(semA, meta[k].signal) && (!notReady || meta[k].hostFrame < notReady))
            notReady = meta[k].hostFrame;

        vrUpscalerHostAsyncFillPass(notReady);
      }

      // 02/12: the newest frame not shown yet whose copy into the ring is DONE on the GPU (counter A); a newer one still on the GPU waits
      // for a later slot (this one repeats or generates: never a slot held behind the game's GPU work)
      int32_t best = -1;
      bool bestEarly = false;   // 10/12 (latencia1012)

      for (int32_t k = 0; k < int32_t(ringCount); k++) {
        // 08/12 (hostasync0812): a host frame whose slot a newer frame took (never shown, 3 frames old) is dropped: its slot empty
        if (meta[k].hostFrame && meta[k].seq > shownSeq && vrUpscalerHostAsyncGone(meta[k].hostFrame, meta[k].hostSlot)) {
          vrUpscalerHostAsyncNoteSlot(3);   // 10/12 (hostasync1012): counted (gone_unseen)
          meta[k].seq = 0;
          meta[k].hostFrame = 0;
          continue;
        }

        // 10/12 (latencia1012): when this check first saw it done (QPC)
        if (latOn && meta[k].seq > shownSeq && !meta[k].latSeen && slotDone(k))
          meta[k].latSeen = qpcNow().QuadPart;

        // 06/12 round 5: the plain path notes when each frame is first seen done, and holds one done before the slot it was drawn for
        if (plainMode && meta[k].seq > shownSeq && !meta[k].readySlot && slotDone(k))
          meta[k].readySlot = mySlot;

        const bool heldPlain = plainOn && meta[k].depth && meta[k].seq > shownSeq && meta[k].slot + meta[k].depth > mySlot;

        if (heldPlain && meta[k].readySlot)
          plainHeld = true;

        // 07/12 (fgveic0712): at the frame gen's half rate, the game's (even) slot a frame is first seen done = its ready depth; one drawn
        // for a later slot waits for it (d3d9.vrFrameGenHoldEarly)
        if (fgHalf && !fgOdd && meta[k].seq > shownSeq && !meta[k].readySlot && slotDone(k))
          meta[k].readySlot = mySlot;

        const bool heldFg = holdEarlyNow && !fgOdd && meta[k].seq > shownSeq && meta[k].display > fs.predictedDisplayTime + period / 2;

        if (heldFg && meta[k].readySlot)
          fgHeldNow = true;

        // 08/12 (fgmodwvr0812, d3d9.vrFrameGenModwvr): the fill mode notes the slot each frame is first seen done (its ready depth: the
        // label's percentile), holds a done frame drawn for a later slot to it (d3d9.vrFrameGenModwvrHold; never more than 5 periods), and
        // notes a frame due by this slot that is not done yet (the game missed its slot: this slot generated)
        bool heldFill = false;

        if (fgFill && meta[k].seq > shownSeq) {
          const bool done = slotDone(k);

          if (done && !meta[k].readySlot)
            meta[k].readySlot = mySlot;

          heldFill = g_fgModwvrHold.load(std::memory_order_relaxed) && meta[k].display > fs.predictedDisplayTime + period / 2
            && meta[k].display <= fs.predictedDisplayTime + period * (g_fgFillPlanModwvr.load(std::memory_order_relaxed) ? 26
               : g_fgFillPlan16.load(std::memory_order_relaxed) ? 17 : 5);   // (fgfix0812: the label up to 16; fgmath0912: MODWVR's 17 + 8)

          if (heldFill && done)
            fillHeld = true;

          if (!done && meta[k].display <= fs.predictedDisplayTime + period / 2)
            fillDue = true;
        }

        // (06/12, SSW one ahead: never the frame begun in this very slot, it is drawn for the next one)
        // (06/12 round 3: the frame gen's half-rate in-between slot never shows a real frame: it is always generated)
        if (meta[k].seq > shownSeq && !fgOdd && !heldPlain && !heldFg && !heldFill && !(oneAhead && meta[k].slot >= mySlot) && (best < 0 || meta[k].seq > meta[best].seq)) {
          if (slotDone(k)) {
            best = k;
            bestEarly = false;
          } else if (earlyOn && !meta[k].hostFrame && meta[k].signal && meta[k].depth && meta[k].slot + meta[k].depth <= mySlot) {
            // 10/12 (latencia1012, d3d9.vrPlainEarlySubmit): its label slot came: taken while still on the GPU (the copy waits for it there)
            best = k;
            bestEarly = true;
          } else {
            waitingGpu = true;
            if (meta[k].hostFrame && counterAtLeast(semA, meta[k].signal))
              hostNotYet = true;   // 08/12 (hostasync0812)
          }
        }
      }

      // 08/12 (fgmodwvr0812): the game still drawing (not submitted) a frame drawn for this slot or before = due too
      if (fgFill) {
        const uint64_t gs = gameSlotNow.load(std::memory_order_relaxed);
        const int64_t gl = gameLabel.load(std::memory_order_relaxed);

        if (gs && submittedSlot < gs && gl > 0 && XrTime(gl) <= fs.predictedDisplayTime + period / 2)
          fillDue = true;
      }

      // 04/12 d (d3d9.vrRideCadence): the cadence lock (see g_cadenceMode)
      {
        cadSlot++;
        int32_t cadMode = g_cadenceMode.load(std::memory_order_relaxed);
        bool cadOn = !ssw && !fgHalf && !fgFill && (cadMode == 2 || (cadMode == 1 && rideLatest.vehicle));   // (06/12 round 3: not with the half rate; 08/12 fgmodwvr0812: nor the fill mode)
        // 05/12 round 4: the external upscaler's fixed 36 (its own grid of 2, no votes; off at once when the host is off or the game >= ~60 fps)
        bool host36 = !ssw && !fgHalf && !fgFill && g_cadenceHost36.load(std::memory_order_relaxed) && vrUpscalerHostTemporalActive() && cadGap >= 1.2;

        if (host36 != cadHost36Was) {
          cadHost36Was = host36;
          Logger::info(str::format("VR: OpenXR: fixed 36 with the external upscaler ", host36 ? "ENGAGED" : "released", " (new frames ", cadGap,
            " slots apart on average)"));
        }

        if (best >= 0 && meta[best].seq != cadArrivedSeq) {
          uint64_t gap = cadSlot - cadArrivedSlot;

          if (cadArrivedSeq && gap < 30) {
            cadGap += (double(gap) - cadGap) * 0.1;
            std::lock_guard<std::mutex> lock(statsMutex);
            stCadArr[std::min<uint64_t>(gap, 5)]++;
          }

          cadArrivedSeq = meta[best].seq;
          cadArrivedSlot = cadSlot;
          cadHeldFor = 0;

          // the grid (up after 15 arrivals asking, down after 60): from the average spacing (04/12 f, below; 04/12 e tried the most common)
          // 04/12 e (user on fdd8 inside 73de: "the cameras are still not good"; the 1919 log): it was the average rounded up
          // (ceil(gap - 0.05)), so at 36-41 fps (2.0-2.5 slots apart, mostly 2: e.g. 5/122/57/4) the grid was 3, which one slot of
          // hold cannot reach from 2: 175-206 of ~200 new frames every 5 s held a slot (11 ms later) and still shown 2 and 3 apart
          // (0/113/70/0). With the most common spacing (2) only the frames that came 1 slot apart wait
          // 04/12 f (the 1959 log, 72 Hz): the most common spacing chose 1 slot at 50-58 fps (1.3-1.5 slots apart: e.g. 197/80/1), so
          // nothing was held and the frames came 1 and 2 slots apart (29-47 % twos), while the windows on a 2 grid showed 0/180 (an
          // even 36 fps). The grid now from the average spacing: under 1.2 slots 1, under 2.75 slots 2 (at 2.0-2.5 the 1919 case: the
          // newer frame replaces a held one, so a 2 grid stays even with no hold; a 3 grid needed holds of 2), under 3.75 slots 3, else 4
          // 04/12 g (the 2044 log, 72 Hz, the game at 55-64 fps, frames 1.08-1.5 slots apart: the 1.2 line put the grid on 2 in most
          // windows, so only 180 of ~300 new frames a 5 s were shown (36 fps, 'shown 0/180') - the buggy, the bikes and the truck in
          // first person; the hover bike, the user's best ride, had the lock OFF: 230-310 shown): a grid of 2 only from 1.75 slots apart
          // (the game under ~41 fps at 72 Hz), where it drops no more than the game already misses
          uint32_t want = cadGap < 1.75 ? 1u : cadGap < 2.75 ? 2u : cadGap < 3.75 ? 3u : 4u;

          if (want != cadN) {
            if (++cadVotes >= (want > cadN ? 15u : 60u)) {
              cadN = want;
              cadVotes = 0;
            }
          } else {
            cadVotes = 0;
          }
        }

        if (cadOn) {
          std::lock_guard<std::mutex> lock(statsMutex);
          stCadOnSlots++;
        }

        if (best >= 0 && host36 && cadSlot - cadShownSlot < 2 && cadHeldFor < 1) {
          cadHeldFor++;
          best = -1;   // 05/12 round 4: held to the 2-slot grid (this slot shows the last frame again)
          std::lock_guard<std::mutex> lock(statsMutex);
          stCadHeld++;
        } else if (best >= 0 && cadOn && cadN > 1 && cadSlot - cadShownSlot < cadN && cadHeldFor < 1) {
          cadHeldFor++;
          best = -1;   // held to its grid slot (this slot shows the last frame again)
          std::lock_guard<std::mutex> lock(statsMutex);
          stCadHeld++;
        }

        if (best >= 0) {
          std::lock_guard<std::mutex> lock(statsMutex);
          stCadShown[std::min<uint64_t>(cadSlot - cadShownSlot, 5)]++;
          cadShownSlot = cadSlot;
        }
      }

      // 10/12 (mwpace1012, d3d9.vrModwvrPacing): the game's newest frame not shown yet, done or still on the GPU (the copy below waits for
      // it there, its counter A, as MODWVR's xrEndFrame right after his Present's flush); a host frame only with its output done; the
      // cadence lock never holds it
      if (mwOn) {
        const bool mwHostGpu = g_mwHostGpu.load(std::memory_order_relaxed);   // 11/12 (mwpace1012b)
        int32_t mw = -1;

        for (int32_t k = 0; k < int32_t(ringCount); k++)
          if (meta[k].seq > shownSeq && (mw < 0 || meta[k].seq > meta[mw].seq)
              && (slotDone(k) || (meta[k].signal && (!meta[k].hostFrame || mwHostGpu))))   // (11/12 mwpace1012b: + host, its OUT on the GPU)
            mw = k;

        if (mw >= 0) {
          best = mw;
          bestEarly = !slotDone(mw);
        }
      }

      if (best >= 0) {
        fresh    = true;
        index    = best;
        reading  = best;
        gen      = meta[best].gen;
        views    = meta[best].views;
        takenSkipped = meta[best].seq > shownSeq + 1 ? meta[best].seq - shownSeq - 1 : 0;
        shownSeq = meta[best].seq;
        takenDisplay = meta[best].display;
        takenCapture = meta[best].capture;
        takenSignal  = meta[best].signal;
        takenRide    = meta[best].ride;
        takenYaw     = meta[best].yaw;   // 10/12 (yawwarp1012)
        takenCam     = meta[best].cam;   // 07/12 (heli0712)
        takenSlot    = meta[best].slot;
        takenTook    = meta[best].took;
        takenReady   = meta[best].readySlot;   // 06/12 round 5
        takenEarly   = bestEarly;              // 10/12 (latencia1012)
        takenLat     = meta[best];
        takenAtQpc   = qpcNow().QuadPart;
        takenDepth   = meta[best].depth;       // 08/12 (fgmodwvr0812)
        takenPredMs  = meta[best].predMs;
        takenLateMs  = meta[best].lateMs;      // 08/12 (ghost0812)
        takenHostFrame  = meta[best].hostFrame;    // 08/12 (hostasync0812)
        takenHostSlot   = meta[best].hostSlot;
        takenOverlaySet = meta[best].overlaySet;
        takenHostFinal[0] = meta[best].hostFinal[0];
        takenHostFinal[1] = meta[best].hostFinal[1];
        for (uint32_t h = 0; h < 2; h++) {
          takenGrip[h] = meta[best].grip[h];
          takenAim[h] = meta[best].aim[h];
          takenGripValid[h] = meta[best].gripValid[h];
        }
      }

      rideNewest = rideLatest;
      rideNewestDisplay = rideLatestDisplay;
      yawNewest = yawLatest;   // 10/12 (yawwarp1012)
      yawNewestDisplay = yawLatestDisplay;
    }

    if (waitingGpu && !fresh) {
      std::lock_guard<std::mutex> lock(statsMutex);
      stGpuNotDone++;
    }

    if (hostNotYet && !fresh)
      vrUpscalerHostAsyncNote(1, 0.0);   // 08/12 (hostasync0812): a slot with no frame because the host's output was not done

    bool lateNow = false;   // 06/12 (VR: Event ssw_flip)

    if (fresh && takenDisplay && fs.predictedDisplayTime > takenDisplay + period / 2) {
      lateNow = true;
      std::lock_guard<std::mutex> lock(statsMutex);
      stLateFrames++;
      if (ssw)
        stSswLate++;
    }

    // xrBeginFrame may use the queue (VDXR's GPU timer): with DXVK's queue locked, as all the calls below. X2: no new frame in this slot:
    // MODWVR's generated pair, made between the begin and the end with the queue UNLOCKED (the generator locks it itself)
    XrCompositionLayerProjectionView genViews[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
    // 06/12 round 4: our frame gen on while SSW runs: its swapchains made once now, not at the hand-over when VD's Auto turns SSW off
    if (ssw && frameGenNow() && !genPrewarmed && !genChain[0] && swapFormat != VK_FORMAT_UNDEFINED && !swapBroken && !genBroken) {
      uint32_t pw = 0, ph = 0;
      VkFormat pf = VK_FORMAT_UNDEFINED;

      if (vrFrameGenEyeImage(pw, ph, pf)) {
        genPrewarmed = true;
        LARGE_INTEGER t0 = qpcNow();
        lockFill();
        bool made = ensureGenChains(pw, ph);
        unlockFill();
        Logger::info(str::format("VR: OpenXR Frame Gen: its swapchains made ahead while SSW runs (", made ? "made" : "NOT made", ", ", qpcMs(t0, qpcNow()),
          " ms): the first generated frames after SSW turns off need no set-up"));
      }
    }

    bool wantGen = !fresh && fgOn;   // (08/12 fgmenu2-0812: was frameGenNow() && !ssw = fgOn without the menus' plain path)
    lockFill();
    LARGE_INTEGER mark = qpcNow();
    XrFrameBeginInfo beginInfo = { XR_TYPE_FRAME_BEGIN_INFO };
    fillCallAt.store(mark.QuadPart);
    fillCall.store(2);
    r = mwBegun ? mwBeginResult : xrBeginFrame(session, &beginInfo);   // (10/12 mwpace1012: begun right after the wait)
    fillCall.store(0);
    step(0, mark);

    if (!xrOk(r, "xrBeginFrame (fill thread)")) {
      unlockFill();

      // (10d3: a lost device made this repeat 1.8 million times: backed off, and after 200 in a row the session is taken as lost)
      if (++failRow >= 200) {
        if (failRow == 200)
          Logger::err("VR: OpenXR: xrBeginFrame failed 200 times in a row: the session is taken as lost (no more frame calls)");
        running = false;
        lost = true;
        state = uint32_t(VrSessionState::Lost);
        slotCv.notify_all();
      }

      Sleep(failRow > 5 ? 50 : 5);
      {
        std::lock_guard<std::mutex> lock(frameMutex);
        reading = -1;
      }
      return;
    }

    bool generated = false;

    if (wantGen) {
      unlockFill();
      genPhaseNow = fgPhase;   // 08/12 (fgmath0812)
      generated = generate(fs, genViews);
      lockFill();
      step(1, mark);
    }

    bool copied = false;
    // 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): a frame drawn by the host the async way: its output read now (the slot kept from the
    // game's next claim until the copy below is done on the GPU), composed with the frame's overlays into the ring the swapchain copy
    // reads, the frame gen's picture filled from it (MODWVR's helper writes the swapchain itself and his presenter waits its fence on the
    // GPU, 0x10874d10 / helper 0x1400042b0; our swapchains are the runtime's: this queue does the write, waiting the host's OUT on the GPU)
    VkImage hostOut[2] = { };
    bool hostRead = false;

    if (fresh && takenHostFrame && fs.shouldRender && gen == ringGen && ringImagesExist())
      hostRead = vrUpscalerHostAsyncBeginRead(takenHostFrame, takenHostSlot, hostOut);

    const bool hostSkip = fresh && takenHostFrame && !hostRead;   // (gone meanwhile: the last picture shown again)

    if (fresh && !hostSkip && fs.shouldRender && gen == ringGen && ringImagesExist() && ensureSwapchains(ringFormat, ringExtent)) {
      uint32_t images[2] = { };
      bool acquired[2] = { };
      bool ok = true;

      for (uint32_t i = 0; i < 2 && ok; i++) {
        XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        ok = xrOk(xrAcquireSwapchainImage(swapchain[i], &ai, &images[i]), "xrAcquireSwapchainImage");
        acquired[i] = ok;

        if (ok) {
          XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
          wi.timeout = 100'000'000;
          XrResult w = xrWaitSwapchainImage(swapchain[i], &wi);
          ok = xrOk(w, "xrWaitSwapchainImage") && w != XR_TIMEOUT_EXPIRED;
          if (!ok)
            acquired[i] = false;   // (not waited: it cannot be released, the swapchain is made again)
        }
      }

      // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): a new HUD picture in this ring slot: the quad swapchain's image acquired with the eyes'
      // (MODWVR's 0x10869840: acquire, wait, copy, release, every iHudEveryFrames)
      const LARGE_INTEGER hudT0 = qpcNow();
      bool hudAcquired = false, hudDone = false;
      uint32_t hudIndex = 0;

      if (ok && takenLat.hudShown && takenLat.hudSerial > hudUploaded && takenLat.hudGen == ringHudGen && ringHud[index].image
       && ringHud[index].written && vrHudQuadActive() && ensureHudChain(ringHudFormat, ringHudExtent)) {
        XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        hudAcquired = XR_SUCCEEDED(xrAcquireSwapchainImage(hudChain, &ai, &hudIndex)) && hudIndex < hudImages.size();

        if (hudAcquired) {
          XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
          wi.timeout = 50'000'000;
          XrResult w = xrWaitSwapchainImage(hudChain, &wi);

          if (XR_FAILED(w) || w == XR_TIMEOUT_EXPIRED) {
            hudAcquired = false;   // (not waited: cannot be released; made again for the next picture)
            destroyHudChain();
          }
        }

        if (!hudAcquired) {
          stHudAcquireFails++;
          g_hudQuadFails++;
        }
      }

      double hudMs = hudAcquired ? qpcMs(hudT0, qpcNow()) : 0.0;

      step(2, mark);

      if (ok) {
        uint32_t c = 0;
        VkCommandBuffer cmd = beginCmdB(c);
        uint32_t hostHow = 0;

        if (hostRead) {
          VrHostPresentArgs ha;

          for (uint32_t i = 0; i < 2; i++) {
            ha.hostOut[i] = hostOut[i];
            ha.ring[i] = ring[index][i].image;
            ha.ringWritten[i] = ring[index][i].written;
            ha.finalColour[i] = takenHostFinal[i];
          }

          ha.width = ringExtent.width;
          ha.height = ringExtent.height;
          ha.overlaySet = takenOverlaySet;
          ha.cmdIndex = c;
          ha.colourOn = vrUpscalerHostAsyncColourOf(takenHostSlot, ha.colour);   // 08/12 (asyncfix0812): the frame's menu colour (its slot read now)
          std::string why;

          if (vrHostPresentRecord(cmd, ha, hostHow, why)) {
            ring[index][0].written = ring[index][1].written = true;
            if (takenHostFinal[0])
              vrUpscalerHostAsyncNote(2, 0.0);
          } else {
            hostHow = 0;
            takenCapture = 0;   // 08/12 (asyncfix0812): its frame gen picture was not filled: never generated from (a stale picture with this frame's depth)
            static uint32_t hostFailLogs = 0;
            if (hostFailLogs < 5) {
              hostFailLogs++;
              Logger::warn(str::format("VR: hostasync: the host's output could not be composed into the ring (", why, "): this frame shows the ring as it was"));
            }
          }
        }

        for (uint32_t i = 0; i < 2; i++) {
          VkImage dst = swapImages[i][images[i]];
          VkImageMemoryBarrier toDst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
          toDst.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
          toDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          toDst.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
          toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
          toDst.srcQueueFamilyIndex = toDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          toDst.image = dst;
          toDst.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

          VkMemoryBarrier ringRead = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
          ringRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          ringRead.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

          vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &ringRead, 0, nullptr, 1, &toDst);

          VkImageCopy region = { };
          region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
          region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
          region.extent = { ringExtent.width, ringExtent.height, 1 };
          vk.cmdCopyImage(cmd, ring[index][i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

          VkImageMemoryBarrier back = toDst;
          back.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          back.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
          back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
          back.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
          vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &back);
        }

        // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): the shown frame's picture and classes kept for the slots that repeat it (the ring slot is
        // the game's again once this copy is done)
        if (yawPath && vrYawWarpWanted())
          yawKeptNow = vrYawWarpKeep(cmd, uint32_t(index), ring[index][0].image, ring[index][1].image, ringFormat, ringExtent.width, ringExtent.height);

        {   // 08/12 (asyncfix0812): the shown frame's lenses and poses for the eyefault stereo check ('no_lens_submit' was every pair)
          float efFov[2][4], efPose[2][7];
          for (uint32_t i = 0; i < 2; i++) {
            efFov[i][0] = views[i].fov.angleLeft; efFov[i][1] = views[i].fov.angleRight; efFov[i][2] = views[i].fov.angleUp; efFov[i][3] = views[i].fov.angleDown;
            efPose[i][0] = views[i].pose.orientation.x; efPose[i][1] = views[i].pose.orientation.y; efPose[i][2] = views[i].pose.orientation.z;
            efPose[i][3] = views[i].pose.orientation.w; efPose[i][4] = views[i].pose.position.x; efPose[i][5] = views[i].pose.position.y;
            efPose[i][6] = views[i].pose.position.z;
          }
          vrEyeFaultSubmitLens(efFov, efPose);
        }
        vrFrameDiagRecordReal(cmd, ring[index][0].image, ring[index][1].image, ringExtent.width, ringExtent.height, ringFormat);   // 08/12 (framediag0812): thumbnails (read only)

        // 11/12 (hudquad1012): this slot's HUD picture into the quad swapchain's image (bit for bit; B waits for the game's copy, A)
        if (hudAcquired) {
          const LARGE_INTEGER h0 = qpcNow();
          VkImage dst = hudImages[hudIndex];
          VkImageMemoryBarrier toDst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
          toDst.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
          toDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          toDst.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
          toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
          toDst.srcQueueFamilyIndex = toDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          toDst.image = dst;
          toDst.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

          VkMemoryBarrier hudRead = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
          hudRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          hudRead.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
          vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &hudRead, 0, nullptr, 1, &toDst);

          VkImageCopy region = { };
          region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
          region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
          region.extent = { ringHudExtent.width, ringHudExtent.height, 1 };
          vk.cmdCopyImage(cmd, ringHud[index].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

          VkImageMemoryBarrier back = toDst;
          back.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          back.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
          back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
          back.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
          vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &back);
          hudMs += qpcMs(h0, qpcNow());
        }

        const bool submitted = submitCmdB(c, takenSignal, hostRead ? vrUpscalerHostAsyncOutSemaphore() : VK_NULL_HANDLE, hostRead ? takenHostFrame : 0);

        if (hostRead) {   // 08/12 (hostasync0812): the slot free for the game again once this copy is done on the GPU (B's value)
          vrUpscalerHostAsyncEndRead(takenHostSlot, submitted ? semB : VK_NULL_HANDLE, submitted ? uint64_t(valueB.load()) : uint64_t(0), submitted ? hostHow : 0u);
          hostRead = false;
        }

        if (submitted && copyPending < 0) {
          copyPending = int32_t(c);
          copySubmitted = qpcNow();
        }

        hudDone = hudAcquired && submitted;   // 11/12 (hudquad1012)
      }

      step(3, mark);

      // 11/12 (hudquad1012): the HUD's image released with the eyes' (the runtime reads it from the next xrEndFrame on)
      if (hudAcquired) {
        const LARGE_INTEGER h0 = qpcNow();
        XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };

        if (XR_SUCCEEDED(xrReleaseSwapchainImage(hudChain, &ri)) && hudDone) {
          hudHasImage = true;
          hudUploaded = takenLat.hudSerial;
          hudMs += qpcMs(h0, qpcNow());
          stHudUploads++;
          stHudUploadMs += hudMs;
          stHudUploadMost = std::max(stHudUploadMost, hudMs);
        } else {
          g_hudQuadFails++;
        }
      }

      for (uint32_t i = 0; i < 2; i++) {
        if (acquired[i]) {
          XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
          xrOk(xrReleaseSwapchainImage(swapchain[i], &ri), "xrReleaseSwapchainImage");
        }
      }

      step(4, mark);

      if (ok) {
        copied = true;
        swapHasImage = true;
        shownViews = views;
        shownDisplay = takenDisplay;
        shownAtDisplay = fs.predictedDisplayTime;   // 08/12 (fg0812)

        // 08/12 (fgveicmont0812): the real frame's submitted pose (predicted at its take for its label, ~70-80 ms ahead) against the views
        // located again now for the same display time (the runtime turns the difference away itself: the generated frames, located for their
        // own slot, show the pose the reals are turned to); signed along the head's turn: + = the submitted one behind the turn
        if (fgFill && takenDisplay) {
          XrViewLocateInfo rl = { XR_TYPE_VIEW_LOCATE_INFO };
          rl.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
          rl.displayTime = takenDisplay;
          rl.space = stage;
          XrViewState rs = { XR_TYPE_VIEW_STATE };
          XrView rv[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
          uint32_t rn = 0;

          if (XR_SUCCEEDED(xrLocateViews(session, &rl, &rs, 2, &rn, rv)) && rn == 2 && (rs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
            const XrPosef a = rv[0].pose;
            const XrPosef b = toXr(shownViews[0].pose);
            const double dot = std::fabs(double(a.orientation.x) * b.orientation.x + double(a.orientation.y) * b.orientation.y
              + double(a.orientation.z) * b.orientation.z + double(a.orientation.w) * b.orientation.w);
            const double deg = 2.0 * std::acos(std::min(1.0, dot)) * 57.29578;
            auto yawOf = [](const XrQuaternionf& q) {   // (forward = -Z, its heading about +Y)
              const double fx = -2.0 * (double(q.x) * q.z + double(q.w) * q.y);
              const double fz = -(1.0 - 2.0 * (double(q.x) * q.x + double(q.y) * q.y));
              return std::atan2(fx, fz);
            };
            auto wrap = [](double r) { while (r > 3.14159265) r -= 6.2831853; while (r < -3.14159265) r += 6.2831853; return r; };
            const double yawA = yawOf(a.orientation);
            const double dYaw = wrap(yawA - yawOf(b.orientation));   // (located - submitted, rad)
            const float tl = std::tan(shownViews[0].fov.angleLeft), tr = std::tan(shownViews[0].fov.angleRight);
            const double px64 = tr - tl > 0.1f ? dYaw * 64.0 / double(tr - tl) : 0.0;
            double rate = 0.0;   // (deg/s, the located heading's)
            if (rpLastAt && takenDisplay > rpLastAt && takenDisplay - rpLastAt < 200000000)
              rate = wrap(yawA - rpLastYaw) * 57.29578 / (double(takenDisplay - rpLastAt) * 1e-9);
            rpLastYaw = yawA;
            rpLastAt = takenDisplay;

            std::lock_guard<std::mutex> stats(statsMutex);
            stRpN++;
            stRpSq += deg * deg;
            stRpMost = std::max(stRpMost, deg);
            stRpPxSq += px64 * px64;
            if (std::fabs(rate) > 20.0) {
              stRpLagN++;
              stRpLagSum += (rate > 0.0 ? dYaw : -dYaw) * 57.29578;
            }
          }
        }
        shownCapture = takenCapture;
        shownSignal  = takenSignal;
        hudVisible     = takenLat.hudShown && takenLat.hudGen == ringHudGen;   // 11/12 (hudquad1012)
        hudAppearShown = takenLat.hudAppear;
        rideShown    = takenRide;
        yawShown     = takenYaw;     // 10/12 (yawwarp1012)
        yawSrcOk     = yawKeptNow;
        slotMotionShownCam = takenCam;   // 07/12 (heli0712)

        for (uint32_t h = 0; h < 2; h++) {   // 08/12 (fgmodwvr0812)
          shownGrip[h] = takenGrip[h];
          shownAim[h] = takenAim[h];
          shownGripValid[h] = takenGripValid[h];
        }

        // the shown frame's capture kept for the frame gen; the lateness learnt
        if (takenCapture)
          vrFrameGenProtect(takenCapture);

        if (takenDisplay) {
          double residual = double(fs.predictedDisplayTime - takenDisplay) / double(period);
          // (02/12: learnt fast when the lateness drops, e.g. d3d9.maxFrameLatency = 1: 0.35 down, 0.1 up)
          lateBias = std::clamp(lateBias.load() + (residual < 0.0 ? 0.35 : 0.1) * residual, ssw ? -1.0 : 0.0, 6.0);
        }
      } else {
        swapBroken = true;
      }
    }

    if (hostRead)   // 08/12 (hostasync0812): read begun, never copied (the swapchain not acquired)
      vrUpscalerHostAsyncEndRead(takenHostSlot, VK_NULL_HANDLE, 0, 0);

    // 10/12 (hostasync1012): this headset slot with the async way on: a new host frame, a new frame not from the host (FSR 1 fallback) or the
    // last picture again ('VR: Stats hostasync' slots_host / slots_fb / slots_rep)
    if (vrUpscalerHostAsyncOn())
      vrUpscalerHostAsyncNoteSlot(copied ? (takenHostFrame ? 1u : 2u) : 0u);

    {
      std::lock_guard<std::mutex> lock(frameMutex);
      reading = -1;
    }

    // 07/12 (fgveic0712, d3d9.vrFrameGenLateForward): a real frame shown a slot or more after the time it was drawn for (copied above: the
    // repeats after it are right) is generated forward to this slot's time (dt = its lateness) and that pair shown, not the frame as it is
    // (its world 27.8 ms back between two generated frames carried forward); not with a panel up (the F10 held, our menus as they are)
    // 07/12 (fgveic0712c, d3d9.vrFrameGenLateForwardVehicles): the same in a vehicle only (the key above off); not generated: the generated
    // pair before shown again (heldGen) when its pictures are still the last released, else the late frame as it is (counted, its reason)
    bool heldGen = false;
    const bool panelsUp = vrForeignMenuPanelUp() || vrFrameGenOurMenuOpen();
    const bool lateVeh = copied && lateNow && fgHalf && !generated && !panelsUp && !g_fgLateForward.load(std::memory_order_relaxed)
      && g_fgLateForwardVeh.load(std::memory_order_relaxed) && vrFrameGenCaptureInVehicle(shownCapture);

    // 09/12 (fillate0912, d3d9.vrFrameGenFillLateForward): in the fill mode too, as MODWVR's fill thread (0x10847ff7: a real frame shown only in
    // the slot it was labelled for; late, the slot is generated from it): the late real copied above becomes the capture, the pair generated to this slot
    const bool fillLate = copied && lateNow && fgFill && !generated && !panelsUp && g_fgFillLateForward.load(std::memory_order_relaxed);
    if ((copied && lateNow && fgHalf && !generated && g_fgLateForward.load(std::memory_order_relaxed) && !panelsUp) || fillLate) {
      unlockFill();
      genQuiet = true;
      genPhaseNow = 0;   // 08/12 (fgmath0812)
      generated = generate(fs, genViews);
      genQuiet = false;
      lockFill();
      std::lock_guard<std::mutex> lock(statsMutex);
      (generated ? stFgLateFwd : stFgLateFwdFail)++;
      if (fillLate)
        (generated ? stFgFillLateFwd : stFgFillLateFwdFail)++;
    } else if (lateVeh) {
      genLastWhy.clear();

      if (vrFrameGenPairOnGpu()) {
        genLastWhy = "the last generated pair is still on the GPU (asked before taking a picture)";
      } else {
        unlockFill();
        genQuiet = true;
        genPhaseNow = 0;   // 08/12 (fgmath0812)
        generated = generate(fs, genViews);
        genQuiet = false;
        lockFill();
      }

      if (!generated && prevSlotGen && genLastGood && genChain[0] && genChain[1]) {
        heldGen = true;
        genViews[0] = lastGenViews[0];
        genViews[1] = lastGenViews[1];
      }

      std::lock_guard<std::mutex> lock(statsMutex);
      stFgVehLate++;
      (generated ? stFgVehLateFwd : heldGen ? stFgVehLateHeld : stFgVehLateFail)++;

      if (!generated)
        stFgVehLateWhy[std::string(heldGen ? "held: " : "shown as it is: ") + (genLastWhy.empty() ? "?" : genLastWhy)
          + (heldGen ? "" : !prevSlotGen ? " (the slot before was not generated)" : !genLastGood ? " (the generated pictures were taken since)" : "")]++;
    }

    // 08/12 (fgveic24-0812): at 24 (grid of 3) a slot with no new real frame and no generated pair after a generated one shows that pair
    // again (the world held at +1 slot), not the real frame two slots back (a step back)
    bool thirdHeld = false;

    if (fgThird && !copied && !generated && !heldGen && prevSlotGen && genLastGood && genChain[0] && genChain[1]) {
      heldGen = thirdHeld = true;
      genViews[0] = lastGenViews[0];
      genViews[1] = lastGenViews[1];
    }

    // 08/12 (fgmath0812, 'VR: Stats fg_err' rep_back): a slot after a generated one that shows the REAL frame again (the world back by
    // that pair's dt); with mpReturnAt the slots of a clean return before its first generated pair
    if (fgOn) {
      std::lock_guard<std::mutex> lock(statsMutex);

      if (!copied && !generated && !heldGen && prevSlotGen) {
        stErrRepBack++;
        stErrRepBackMs += lastGenDtMs;
      }

      if (mpReturnAt.QuadPart)
        mpReturnSlots++;
    }

    // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp; vr_yaw_warp.cpp): a slot that shows the last frame AGAIN (no new frame, none generated). As
    // before this the layer below submits the main swapchains' last released pictures with the shown frame's own pose (the runtime turns
    // them with the head only). Now, if the game camera turned by itself since that frame was drawn (its yaw note, the newest frame's
    // carried on by its rate to this slot's display time), a new picture of it goes into the main swapchains first: the world beyond the
    // cut turned by that yaw, the near things and our panels as they were; the layer below is unchanged (the same pose: a repeat).
    bool yawDiagWarped = false;   // 10/12 (yawwarp4-1012): for the timing diagnosis below
    double yawDiagApplied = 0.0;
    const uint32_t yawKeptPath = vrYawWarpWanted() ? vrYawWarpKeptPath() : ~0u;

    if (vrYawWarpWanted() && fs.shouldRender && swapHasImage && !swapBroken && swapchain[0] && swapchain[1] && !copied && !generated && !heldGen) {
      if (!yawPath) {
        vrYawWarpCount(5, 0.0, 0.0, ssw ? "SSW / the runtime's half rate is on (the key acts only without SSW and the frame gen)"
          : "the frame gen is on (the key acts only without SSW and the frame gen)");
      } else {
        vrYawWarpCount(0);
        const LARGE_INTEGER yawT0 = qpcNow();
        const char* why = nullptr;
        uint32_t kind = 4;
        double turnDeg = 0.0;
        const double since = double(fs.predictedDisplayTime - shownDisplay) * 1e-9;

        if (yawKeptPath == 1 && !vrYawWarpHostOn()) {
          // 10/12 (yawwarp4-1012): the external upscaler's frames left as before until the cause of 'worse with FSR 4' is proven
          kind = 5;
          why = "the shown frame was drawn by the external upscaler's host (FSR 4): d3d9.vrRepeatYawWarpHost False (repeated as before; the timing diagnosis still measures)";
        } else if (!yawShown.valid || !yawNewest.valid) {
          kind = 2;   // (no turn of the game camera to follow: on foot without the smooth turn, a menu, a load)
        } else if (!yawSrcOk) {
          kind = 3;   // (the shown frame was not classified or not kept: its depth or panel copy missing, refused)
        } else if (yawNewest.source != yawShown.source) {
          why = "the view changed since the shown frame (first / third person, vehicle / on foot)";
        } else if (!(since >= 0.0 && since < 0.15)) {
          why = "the shown frame was drawn for a time over 150 ms before this slot";
        } else if (swapExtent.width != ringExtent.width || swapExtent.height != ringExtent.height) {
          why = "the swapchains' size is not the eyes'";
        } else {
          const double ahead = std::clamp(double(fs.predictedDisplayTime - yawNewestDisplay) * 1e-9, -0.1, 0.1);
          double d = double(yawNewest.yaw) + double(yawNewest.rate) * ahead - double(yawShown.yaw);

          while (d > 3.14159265) d -= 6.2831853;
          while (d < -3.14159265) d += 6.2831853;

          turnDeg = d * 57.2957795;

          if (!std::isfinite(d)) {
            why = "the turn is not a number";
          } else if (std::fabs(turnDeg) < double(vrYawWarpMinDeg())) {
            kind = 2;
          } else if (std::fabs(turnDeg) > double(vrYawWarpMostDeg())) {
            why = "a turn over d3d9.vrRepeatYawWarpMostDeg since the shown frame (a jump: a reposition, a load, a switch of view)";
          } else {
            uint32_t images[2] = { };
            bool acquired[2] = { };
            bool ok = true;

            for (uint32_t i = 0; i < 2 && ok; i++) {
              XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
              ok = xrOk(xrAcquireSwapchainImage(swapchain[i], &ai, &images[i]), "xrAcquireSwapchainImage (yaw warp)");
              acquired[i] = ok;

              if (ok) {
                XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
                wi.timeout = 100'000'000;
                XrResult w = xrWaitSwapchainImage(swapchain[i], &wi);
                ok = xrOk(w, "xrWaitSwapchainImage (yaw warp)") && w != XR_TIMEOUT_EXPIRED && images[i] < swapImages[i].size();
                if (!ok)
                  acquired[i] = false;   // (not waited: it cannot be released, the swapchain is made again)
              }
            }

            bool recorded = false, submitted = false;

            if (ok) {
              uint32_t cb = 0;
              VkCommandBuffer cmd = beginCmdB(cb);
              const VkImage dst[2] = { swapImages[0][images[0]], swapImages[1][images[1]] };
              recorded = vrYawWarpRecord(cmd, cb, dst, shownViews.data(), float(d), yawShown.source);
              submitted = submitCmdB(cb, 0);
            }

            for (uint32_t i = 0; i < 2; i++) {
              if (acquired[i]) {
                XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
                xrOk(xrReleaseSwapchainImage(swapchain[i], &ri), "xrReleaseSwapchainImage (yaw warp)");
              }
            }

            if (!ok) {
              swapBroken = true;   // (as the frame's own copy: the swapchains made again)
              why = "a swapchain picture was not given in time";
            } else if (!recorded || !submitted) {
              // the released pictures hold nothing of this frame: nothing shown until the next new frame
              swapHasImage = false;
              why = !recorded ? "the warp could not be recorded (its pictures changed size meanwhile?): the slot left empty"
                : "the warp's submission failed: the slot left empty";
            } else {
              kind = 1;
              yawDiagWarped = true;
              yawDiagApplied = d;
            }
          }
        }

        vrYawWarpCount(kind, turnDeg, qpcMs(yawT0, qpcNow()), why);
      }
    }

    // 10/12 (yawwarp4-1012): the timing diagnosis, every plain slot (a new frame or the last again; measure only)
    if (vrYawWarpWanted() && yawPath && fs.shouldRender && !generated && !heldGen && (copied || (swapHasImage && !swapBroken))) {
      VrYawSlotDiag yd;
      yd.slotTime = int64_t(fs.predictedDisplayTime);
      yd.shownMeant = int64_t(shownDisplay);
      yd.shownAt = int64_t(shownAtDisplay);
      yd.newestDisplay = int64_t(yawNewestDisplay);
      yd.shownSeq = shownSeq;
      yd.fresh = copied;
      yd.repeat = !copied;
      yd.warped = yawDiagWarped;
      yd.applied = yawDiagApplied;
      yd.shown = yawShown;
      yd.newest = yawNewest;
      yd.path = copied && yawSrcOk ? vrYawWarpKeptPath() : yawKeptPath;
      vrYawWarpSlotDiag(yd);
    }

    XrCompositionLayerProjectionView pv[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
    XrCompositionLayerProjection layer = { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    const XrCompositionLayerBaseHeader* layers[3] = { reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer), nullptr, nullptr };   // (11/12 hudquad1012: + the HUD's quads)
    double slotRideTurnDeg = 0.0;   // 08/12 (trep0812): the vehicle reprojection's turn of this slot's picture, for 'VR: Stats slot_motion'
    bool show = fs.shouldRender && swapHasImage && !swapBroken && swapchain[0] && swapchain[1];

    if (generated || heldGen) {
      layer.space = stage;
      layer.viewCount = 2;
      layer.views = genViews;
      show = true;

      // 07/12 (fgveic0712c): the generated pair kept (its swapchains' last released pictures)
      if (generated) {
        lastGenViews[0] = genViews[0];
        lastGenViews[1] = genViews[1];
        genLastGood = true;
      }
    } else if (show) {
      for (uint32_t i = 0; i < 2; i++) {
        pv[i].pose = toXr(shownViews[i].pose);
        pv[i].fov  = toXr(shownViews[i].fov);
        pv[i].subImage.swapchain = swapchain[i];
        pv[i].subImage.imageRect = { { 0, 0 }, { int32_t(swapExtent.width), int32_t(swapExtent.height) } };
        pv[i].subImage.imageArrayIndex = 0;
      }

      // 04/12 (d3d9.vrRideReproject): the shown frame was drawn with the vehicle camera at heading rideShown.yaw (for its display time
      // shownDisplay); now (this slot's display time) the camera is at the newest frame's heading carried on by its rate. The world in
      // the picture belongs where the camera looked then: the views are submitted turned by the camera's turn since (about the stage's up
      // axis, round the middle of the eyes), so the runtime, reprojecting from the submitted pose to the head's, shows it there.
      // A game turn to the RIGHT by d (its yaw growing) is a stage rotation about +Y by -d (-Z forward, +X right, +Y up; the reference's
      // axes are the base's right / up / -forward, vr_game_space.cpp); the old picture is then submitted rotated by +d (the inverse).
      // Only the pose: the head's own tracking is the runtime's, untouched. Rotation only (no depth: a translation would be wrong).
      if (rideShown.on && rideNewest.on && !ssw) {
        double ahead = double(fs.predictedDisplayTime - rideNewestDisplay) * 1e-9;
        double since = double(fs.predictedDisplayTime - shownDisplay) * 1e-9;
        float now = rideNewest.yaw + rideNewest.rate * float(std::clamp(ahead, -0.1, 0.1));
        float d = now - rideShown.yaw;

        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;

        float dDeg = std::fabs(d) * 57.2957795f;
        bool ok = since >= 0.0 && since < 0.15 && dDeg <= rideNewest.mostDeg && std::isfinite(d);
        std::lock_guard<std::mutex> lock(statsMutex);

        // a new frame shown for the time it was drawn for (within half a period) is left as it is
        bool onTime = copied && since * 1e9 < double(period) * 0.5;

        if (!ok) {
          stRideSkipped++;
        } else if (!onTime && dDeg > 0.01f) {
          float a = rideNewest.flip ? -d : d;
          XrQuaternionf q = { 0.0f, std::sin(a * 0.5f), 0.0f, std::cos(a * 0.5f) };
          XrVector3f c = { (pv[0].pose.position.x + pv[1].pose.position.x) * 0.5f, (pv[0].pose.position.y + pv[1].pose.position.y) * 0.5f,
                           (pv[0].pose.position.z + pv[1].pose.position.z) * 0.5f };
          float ca = std::cos(a), sa = std::sin(a);

          for (uint32_t i = 0; i < 2; i++) {
            const XrQuaternionf& o = pv[i].pose.orientation;
            // q * o
            pv[i].pose.orientation = { q.w * o.x + q.x * o.w + q.y * o.z - q.z * o.y, q.w * o.y - q.x * o.z + q.y * o.w + q.z * o.x,
                                       q.w * o.z + q.x * o.y - q.y * o.x + q.z * o.w, q.w * o.w - q.x * o.x - q.y * o.y - q.z * o.z };
            // the position turned round c about +Y: (x, z) -> (x cos a + z sin a, -x sin a + z cos a)
            float x = pv[i].pose.position.x - c.x, z = pv[i].pose.position.z - c.z;
            pv[i].pose.position.x = c.x + x * ca + z * sa;
            pv[i].pose.position.z = c.z - x * sa + z * ca;
          }

          (copied ? stRideLate : stRideRepeat)++;
          slotRideTurnDeg = double(a) * 57.2957795;   // 08/12 (trep0812)
          stRideSum += dDeg;
          stRideSigned += d * 57.2957795f;
          stRideMost = std::max(stRideMost, double(dDeg));
        } else if (copied) {
          stRideFresh++;
        }
      }

      layer.space = stage;
      layer.viewCount = 2;
      layer.views = pv;
    }

    // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): the head-locked HUD's quad(s) over the projection (MODWVR's 'hud' + 'hud-upper'), on every
    // slot with a picture shown (real, repeated or generated): the HUD is never reprojected nor generated with the world
    XrCompositionLayerQuad hudQuads[2] = { { XR_TYPE_COMPOSITION_LAYER_QUAD }, { XR_TYPE_COMPOSITION_LAYER_QUAD } };
    const uint32_t hudCount = show ? buildHudQuads(hudQuads) : 0;

    for (uint32_t k = 0; k < hudCount; k++)
      layers[1 + k] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&hudQuads[k]);

    if (g_hudQuadKey.load(std::memory_order_relaxed)) {
      stHudSlots++;
      if (show && !hudCount)
        stHudHidden++;
    }

    XrFrameEndInfo end = { XR_TYPE_FRAME_END_INFO };
    end.displayTime = fs.predictedDisplayTime;
    end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    end.layerCount = show ? 1 + hudCount : 0;
    end.layers = show ? layers : nullptr;
    mark = qpcNow();
    fillCallAt.store(mark.QuadPart);
    fillCall.store(3);
    r = xrEndFrame(session, &end);

    // 11/12 (hudquad1012): refused with the HUD's quad: ended again without it; if that one is taken, the quad was the cause (the HUD goes
    // back into the eyes from the next frame on)
    if (XR_FAILED(r) && hudCount) {
      const XrResult first = r;
      end.layerCount = 1;
      r = xrEndFrame(session, &end);
      g_hudQuadFails++;

      if (XR_SUCCEEDED(r)) {
        hudQuadRefuse(str::format("the runtime refused xrEndFrame with the HUD quad (", int32_t(first), ") and took it without"));
      } else {
        Logger::warn(str::format("VR: HUD quad: xrEndFrame failed with the HUD quad (", int32_t(first), ") and without it (", int32_t(r), "): not the quad's fault, kept"));
      }
    } else if (hudCount) {
      stHudEnds++;
      stHudQuads += hudCount;
    }

    fillCall.store(0);
    {   // 07/12 perf0712c: when this xrEndFrame ended (the wait a skipped xrSyncActions did not take)
      std::lock_guard<std::mutex> done(endFrameMutex);
      endFrameFrom = mark.QuadPart;
      endFrameTo = qpcNow().QuadPart;
    }
    step(5, mark);
    unlockFill();

    bool endOk = xrOk(r, "xrEndFrame (fill thread)");
    hudStatsTick();   // 11/12 (hudquad1012)

    // 10/12 (mwpace1012, d3d9.vrModwvrPacing): this slot for 'VR: Stats modwvrpace'; a shown frame's eye pose against the one located
    // again now (after xrEndFrame) for the same display time
    if (mwOn) {
      VrMwSlotNote mwNote;
      mwNote.waitMs = qpcMs(before, waited);
      mwNote.waitToEndMs = qpcMs(waited, qpcNow());
      mwNote.gameWaitMs = mwGameWaitMs;
      mwNote.timedOut = mwTimedOut;
      mwNote.emptyByGame = mwEmpty;
      mwNote.fresh = copied;
      mwNote.early = copied && takenEarly;
      mwNote.late = copied && lateNow;
      mwNote.endOk = endOk;
      mwNote.skipped = copied ? takenSkipped : 0;
      mwNote.display = int64_t(fs.predictedDisplayTime);
      mwNote.period = int64_t(period);
      mwNote.takenDisplay = copied ? int64_t(takenDisplay) : 0;

      if (copied && takenDisplay) {
        XrViewLocateInfo rl = { XR_TYPE_VIEW_LOCATE_INFO };
        rl.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        rl.displayTime = takenDisplay;
        rl.space = stage;
        XrViewState rs = { XR_TYPE_VIEW_STATE };
        XrView rv[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
        uint32_t rn = 0;

        if (XR_SUCCEEDED(xrLocateViews(session, &rl, &rs, 2, &rn, rv)) && rn == 2 && (rs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
          const XrPosef a = rv[0].pose;
          const XrPosef b = toXr(shownViews[0].pose);
          const double dot = std::fabs(double(a.orientation.x) * b.orientation.x + double(a.orientation.y) * b.orientation.y
            + double(a.orientation.z) * b.orientation.z + double(a.orientation.w) * b.orientation.w);
          mwNote.poseDeg = 2.0 * std::acos(std::min(1.0, dot)) * 57.29578;
          mwNote.poseValid = true;
        }
      }

      vrModwvrPacingSlotEnded(mwNote);
    }
    vrYawWarpStatsTick();   // 10/12 (yawwarp1012): 'VR: Stats yawwarp' every 5 s

    if (endOk) {
      failRow = 0;
    } else if (++failRow >= 5) {
      Sleep(failRow > 50 ? 50 : 5);   // (no tight loop on a broken runtime)
    }
    double ms = qpcMs(waited, qpcNow());
    double waitMs = qpcMs(before, waited);
    std::string flipEvent;   // 06/12
    std::string depthEvent;  // 06/12 round 2
    std::string menuEvent;   // 07/12 (fgmenu0712)
    std::string secondEvent; // 07/12 (fgmenu0712)

    // 07/12 (fgveic0712): the slot's world for 'VR: Stats fg_motion' (outside the stats lock: the generator's own lock)
    if (fgOn && show)
      // 08/12 (fg0812, measure only): a held slot shows the generated pair before again: counted as a repeat of it (was the late real
      // frame's camera: the 0004 log's 'generated dt 41.7 -> real-late shown 0 ms -> generated dt 41.7' and veh_cam_back_late were those)
      vrFrameGenSlotShown(heldGen ? VrFgSlotKind::Repeated : copied ? (generated ? VrFgSlotKind::Generated : lateNow ? VrFgSlotKind::RealLate : VrFgSlotKind::Real)
        : generated ? VrFgSlotKind::Generated : VrFgSlotKind::Repeated, shownCapture, int64_t(fs.predictedDisplayTime),
        vrFrameGenOurMenuOpen() || vrForeignMenuPanelUp(), copied && !generated && !heldGen ? int64_t(shownDisplay) : 0,
        heldGen ? "held: the generated pair before again, a late real frame not generated forward" : genLastWhy.empty() ? nullptr : genLastWhy.c_str());   // (07/12 fgveic0712b/c)

    // 07/12 (heli0712, vr_slot_motion.cpp; d3d9.vrSlotMotion): the same without our frame gen (SSW, plain): the shown camera slot by slot
    if (!fgOn && show && !generated && !heldGen && vrSlotMotionOn()) {
      const double span = double(shownViews[0].fov.angleRight - shownViews[0].fov.angleLeft) * 57.29578;
      vrSlotMotionShown(copied, slotMotionShownCam, int64_t(fs.predictedDisplayTime), copied ? int64_t(takenDisplay) : 0,
        copied ? uint32_t(mySlot - std::min(mySlot, takenSlot)) : 0u, copied ? takenSkipped : 0, span > 1.0 ? double(swapExtent.width) / span : 0.0,
        slotRideTurnDeg);
    }

    // 08/12 (framediag0812, vr_frame_diag.cpp, d3d9.vrFrameDiag): this slot for the frame diagnostics (read only: nothing shown changes)
    if (vrFrameDiagOn()) {
      VrFdSlot fd;
      fd.slot = mySlot;
      fd.displayNs = int64_t(fs.predictedDisplayTime);
      fd.periodNs = int64_t(period);
      fd.drawnForNs = int64_t(copied ? takenDisplay : shownDisplay);
      fd.tookQpc = copied ? int64_t(takenTook.QuadPart) : 0;
      fd.slotQpc = int64_t(waited.QuadPart);
      fd.origin = !show ? VrFdOrigin::None : heldGen ? VrFdOrigin::Held : generated ? (genPhaseNow == 2 ? VrFdOrigin::Gen2 : copied ? VrFdOrigin::GenForward : VrFdOrigin::Gen1)
        : copied ? VrFdOrigin::Real : VrFdOrigin::Repeat;
      fd.mode = fgOn ? (fgFill ? VrFdMode::Fill : fgThird ? VrFdMode::Grid3 : VrFdMode::Fg36) : menuPlain ? VrFdMode::Menu : ssw ? VrFdMode::Ssw : VrFdMode::Plain;   // (08/12 fgmodwvr0812: Fill)
      fd.fgOn = fgOn && show;
      fd.copied = copied;
      fd.late = lateNow;
      fd.menu = menuPlain || vrFrameGenOurMenuOpen() || vrForeignMenuPanelUp();
      fd.show = show;
      fd.depth = copied ? uint32_t(mySlot - std::min(mySlot, takenSlot)) : 0u;
      fd.skipped = copied ? takenSkipped : 0;
      fd.cam = slotMotionShownCam;
      fd.rideTurnDeg = slotRideTurnDeg;
      fd.genDtMs = lastGenDtMs;
      fd.cpuMs = ms;
      fd.waitMs = waitMs;
      static_assert(sizeof(XrPosef) == sizeof(fd.sent[0]), "XrPosef: 7 floats");
      for (uint32_t i = 0; i < 2 && show && layer.views; i++) {
        const XrPosef img = toXr(shownViews[i].pose);
        std::memcpy(fd.sent[i], &layer.views[i].pose, sizeof(fd.sent[i]));
        std::memcpy(fd.image[i], &img, sizeof(fd.image[i]));
      }
      vrFrameDiagSlot(fd);
    }

    // 10/12 (latencia1012, d3d9.vrLatencyTrace): the shown real frame noted, then every noted frame whose GPU end is known now measured
    if (latOn) {
      if (copied && !generated && takenTook.QuadPart && takenSignal && latPendingN < 24) {
        LatRec& rc = latPending[latPendingN++];
        rc = LatRec();
        rc.signal = takenSignal;
        rc.prevSignal = takenLat.latPrev;
        rc.slotQpc = takenLat.latSlotQpc;
        rc.took = takenTook.QuadPart;
        rc.submit = takenLat.latSubmit;
        rc.seen = takenLat.latSeen;
        rc.shown = takenAtQpc;
        rc.syncMs = takenLat.latSyncMs;
        rc.periodMs = takenLat.latPeriodMs > 0.0 ? takenLat.latPeriodMs : double(period) * 1e-6;
        rc.label = takenDepth;
        rc.shownSlots = uint32_t(mySlot - std::min(mySlot, takenSlot));
        rc.oldLabel = takenLat.latOldLabel;
        rc.early = takenEarly;
        rc.plain = plainOn;
        rc.host = takenHostFrame != 0;
      }

      latResolve();
    }

    prevSlotGen = show && (generated || heldGen);   // 07/12 (fgveic0712c)
    genLastWhy.clear();

    {
      std::lock_guard<std::mutex> lock(statsMutex);
      stSlots++;
      stWaitFrameMs += waitMs;
      if (!endOk) stEndFail++;
      // 08/12 (fgmenu2-0812): the menus' plain slots with the frame gen on ('VR: Stats plain' menu_plain=, the 'plain -> FG' line)
      if (menuPlain) {
        stMenuPlainSlots++;
        mpSlots++;
        if (copied) mpNew++;
        else if (show && !generated) mpRepeat++;
      }
      if (ssw) {
        stSswSlots++;
        if (copied) stSswNew++;
        else if (show && !generated) stSswRepeat++;
        if (sswDepth.load(std::memory_order_relaxed) == 2) stSswDepth2Slots++;
        g_vrSswDepthNow = int32_t(sswDepth.load(std::memory_order_relaxed));   // 06/12 round 19 (perf-0512): for the aircraft reach
      }

      if (!oneAhead) {
        sswDepth.store(1, std::memory_order_relaxed);
        depthRun = 0;
      }

      // 06/12 round 5 (VR: Stats plain): the plain path's frames; the depth they are ready at sets the next frames' label
      if (plainMode) {
        stPlainSlots++;
        if (copied) stPlainNew++;
        else if (show && !generated) stPlainRepeat++;
        if (plainHeld && !copied) stPlainHeld++;

        if (copied) {
          if (takenDisplay) {
            const double diff = double(fs.predictedDisplayTime - takenDisplay) * 1e-6;
            stPlainDiffMs += diff;
            stPlainDiffN++;

            if (idealPeriod && std::fabs(diff) * 1e6 >= double(idealPeriod) * 0.5)
              (diff < 0.0 ? stPlainEarly : stPlainLate)++;
          }

          const uint64_t ready = takenReady ? takenReady : mySlot;
          const uint32_t rd = uint32_t(std::clamp<uint64_t>(ready - std::min(ready, takenSlot), 1, 4));
          stPlainReady[rd]++;
          readyHist[readyHistAt] = uint8_t(rd);
          readyHistAt = (readyHistAt + 1) % 36;
          readyHistN = std::min(readyHistN + 1, 36u);

          if (readyHistN >= 12) {
            uint8_t sorted[36];
            std::copy(readyHist, readyHist + readyHistN, sorted);
            std::sort(sorted, sorted + readyHistN);
            plainDepth.store(std::clamp<uint32_t>(sorted[(readyHistN - 1) * 9 / 10], 1, 4), std::memory_order_relaxed);
          }
        }
      } else {
        readyHistN = readyHistAt = 0;
      }

      // 08/12 (fgmodwvr0812, d3d9.vrFrameGenModwvr): the fill mode's slots ('VR: Stats fg_fill') and its label depth: the 85th percentile
      // of the last 48 ready depths (MODWVR 0x10849230: nth_element at n*85/100, at most n-1; 8 samples at least), changed at once
      if (fgFill) {
        stFillSlots++;
        const uint32_t kind = copied && !generated ? 0u : generated ? 1u : 2u;   // 0 real, 1 generated, 2 repeat / nothing

        if (kind == 0) {
          stFillReal++;

          if (takenDisplay) {
            const double diff = double(fs.predictedDisplayTime - takenDisplay) * 1e-6;
            const double half = double(idealPeriod ? idealPeriod : period) * 0.5e-6;

            if (diff >= half) {
              stFillLate++;
              stFillLateMs += diff;
              stFillLateN++;
            } else if (diff <= -half) {
              stFillEarly++;
            } else {
              stFillOnTime++;
            }
          }

          const uint64_t ready = takenReady ? takenReady : mySlot;
          // (08/12 fgfix0812, d3d9.vrFrameGenFillPlan16: the depth up to 16; the ready_N counters stay 1..4, 4 = 4 and more)
          const uint32_t rdMax = g_fgFillPlan16.load(std::memory_order_relaxed) ? 16u : 4u;
          const uint32_t rd = uint32_t(std::clamp<uint64_t>(ready - std::min(ready, takenSlot), 1, rdMax));
          stFillReady[std::min(rd, 4u)]++;

          if (rd >= 5)
            stFillReady5up++;

          // the time from the take to done (the done-time thread), its 85th percentile of the last 48 = the next labels' prediction
          const int64_t doneQ = takenSignal && takenTook.QuadPart ? doneQpcOf(takenSignal) : 0;

          if (doneQ) {
            LARGE_INTEGER dq;
            dq.QuadPart = doneQ;
            const double work = qpcMs(takenTook, dq);

            if (work > 0.0 && work < 250.0) {
              stFillDoneN++;
              stFillWorkMs += work;
              stFillWorkMost = std::max(stFillWorkMost, work);

              // 08/12 (ghost0812, measurement only): this real against MODWVR's plan (0x10846ce0) with the same 85th percentile it was
              // labelled with: his slot = the first d >= 1 with late + p85 + 2 ms <= d P + 0.6 P (his slot start = the QPC after xrWaitFrame);
              // ready = late + work from the start of the slot it was taken in; ours = the label used (ready by that slot's start)
              const double plP = double(idealPeriod ? idealPeriod : period) * 1e-6;

              if (takenPredMs > 0.0 && takenDepth && plP > 1.0) {
                const double p85 = std::max(takenPredMs - takenLateMs, 0.0);
                const double ready = takenLateMs + work;
                const int64_t dHis = std::clamp<int64_t>(int64_t(std::ceil((takenLateMs + p85 + 2.0 - 0.6 * plP) / plP)), 1, 16);
                const double inSlot = ready / plP - std::floor(ready / plP);
                stPlN++;
                stPlOursMs += double(takenDepth) * plP;
                stPlHisMs += double(dHis) * plP;
                stPlReadyMs += ready;
                stPlLateMs += takenLateMs;
                stPlP85Ms += p85;
                stPlFrac[std::clamp(int(inSlot * 5.0), 0, 4)]++;

                if (dHis < int64_t(takenDepth)) stPlHisEarlier++;
                if (dHis > int64_t(takenDepth)) stPlHisLater++;
                if (ready <= double(takenDepth) * plP) stPlOursOk++;

                if (ready + 2.0 <= (double(dHis) + 0.6) * plP) {
                  stPlHisOk++;
                } else {
                  stPlHisMiss++;
                  stPlHisMissMs += ready + 2.0 - (double(dHis) + 0.6) * plP;
                }
              }

              if (takenPredMs > 0.0) {
                stFillPredN++;
                stFillPredMs += takenPredMs;

                if (work > takenPredMs) {
                  stFillOver++;
                  stFillOverMs += work - takenPredMs;
                }
              }

              fillWorkHist[fillWorkAt] = float(work);
              fillWorkAt = (fillWorkAt + 1) % 48;
              fillWorkN = std::min(fillWorkN + 1, 48u);

              if (fillWorkN >= 8) {
                float sortedW[48];
                std::copy(fillWorkHist, fillWorkHist + fillWorkN, sortedW);
                const uint32_t at = std::min(fillWorkN * 85 / 100, fillWorkN - 1);
                std::nth_element(sortedW, sortedW + at, sortedW + fillWorkN);
                fillWorkUs.store(int32_t(sortedW[at] * 1000.0f), std::memory_order_relaxed);
              }
            }
          } else {
            stFillDoneMissing++;
          }

          if (takenDepth) {
            // the arrival against the prediction: + = done after the slot it was drawn for, - = before it (held)
            const int32_t a = int32_t(rd) - int32_t(takenDepth);
            stFillArr[std::clamp(a + 2, 0, 4)]++;
            stFillArrMs += double(a) * double(period) * 1e-6;
            stFillLabelMs += double(takenDepth) * double(period) * 1e-6;
          }

          fillHist[fillHistAt] = uint8_t(rd);
          fillHistAt = (fillHistAt + 1) % 48;
          fillHistN = std::min(fillHistN + 1, 48u);

          if (fillHistN >= 8) {
            uint8_t sorted[48];
            std::copy(fillHist, fillHist + fillHistN, sorted);
            const uint32_t at = std::min(fillHistN * 85 / 100, fillHistN - 1);
            std::nth_element(sorted, sorted + at, sorted + fillHistN);
            const uint32_t want = std::clamp<uint32_t>(sorted[at], 1, rdMax);
            const uint32_t cur = fillDepth.load(std::memory_order_relaxed);

            if (want != cur) {
              fillDepth.store(want, std::memory_order_relaxed);
              stFillDepthSwitches++;

              if (fillLines++ < 300)
                depthEvent = str::format("VR: Frame Gen fill (MODWVR): depth ", cur, " -> ", want, ": the 85th percentile of the last ", fillHistN,
                  " frames' ready depths (slots after the slot each began in); the game now draws for that slot");
            }
          }
        } else if (kind == 1) {
          stFillGen++;

          if (fillDue) {
            stFillGenDue++;
          } else {
            stFillGenBetween++;
            if (fillHeld) stFillGenHeld++;
          }
        } else {
          stFillRep++;
          if (fillDue) stFillRepDue++;
        }

        if (fillPrevKind < 3)
          stFillSeq[fillPrevKind][kind]++;

        fillPrevKind = kind;
      } else {
        fillPrevKind = 3;
      }

      // 06/12 round 3 (VR: Stats fg): our frame gen's slots, its real frames' spacing and display times, the generated frames' reach
      if (fgOn) {
        stFgSlots++;
        if (copied) stFgReal++;
        else if (generated) stFgGen++;
        else if (show) stFgRepeat++;
        // 07/12 (fgmenu0712): the same, second by second (VR: FG menu watch)
        mwNow.slots++;
        if (copied) mwNow.real++;
        else if (generated) mwNow.gen++;
        else if (show) mwNow.rep++;
        if (vrFrameGenOurMenuOpen()) stFgMenuSlots++;
        {
          const uint32_t d = sswDepth.load(std::memory_order_relaxed);
          mwNow.depthMin = std::min(mwNow.depthMin, d);
          mwNow.depthMax = std::max(mwNow.depthMax, d);
        }

        // 07/12 (fgveic0712): an even slot whose due frame was held (a done frame drawn for a later slot)
        if (fgHeldNow && !copied) stFgHeldEarly++;

        if (fgHalf) {
          if (fgOdd) {
            if (generated) stFgGenGrid++;
          } else if (!copied) {
            stFgRealMissing++;
            if (generated) stFgGenMissing++;
          }
        }

        // 08/12 (fgveic24-0812): the grid of 3 (vehicle, 24 real)
        if (fgThird) {
          stFgThirdSlots++;
          vtSlots++;

          if (!fgOdd) {
            if (copied) { stFgThirdReal++; vtReal++; }
            else { stFgThirdMiss++; vtMiss++; }
          } else if (generated && !copied) {
            if (fgPhase == 1) { stFgThirdGen1++; vtGen1++; }
            else { stFgThirdGen2++; vtGen2++; }
          } else if (thirdHeld) {
            stFgThirdHeld++;
          } else if (show) {
            stFgThirdRep++;
          }
        }

        if (copied) {
          if (fgLastReal)
            stFgApart[std::clamp<int64_t>(idealPeriod ? (int64_t(fs.predictedDisplayTime - fgLastReal) + idealPeriod / 2) / idealPeriod : 1, 1, 5)]++;

          fgLastReal = fs.predictedDisplayTime;

          if (takenDisplay) {
            const double diff = double(fs.predictedDisplayTime - takenDisplay) * 1e-6;
            stFgTimeDiffMs += diff;
            stFgTimeN++;

            if (idealPeriod && std::fabs(diff) * 1e6 >= double(idealPeriod) * 0.5) {
              (diff < 0.0 ? stFgEarly : stFgLate)++;
              (diff < 0.0 ? mwNow.early : mwNow.late)++;   // 07/12 (fgmenu0712)
            }
          }

          // the depth the real frames are shown at, as with SSW (in the game's slots)
          if (fgHalf && !ssw) {
            // 06/12 round 4 (060335: frame-gen windows at label depth 2 with display_late 113-131 of 146-164 and display_diff 18-27 ms = one
            // game slot more: the GPU (game + generated pairs) queued a third frame): depths 1-3 followed
            // (08/12 fgveic24-0812: at 24 at most 2 game slots = 83 ms; a later one is late, generated forward in the vehicle)
            uint32_t d = uint32_t(std::clamp<uint64_t>(mySlot - std::min(mySlot, takenSlot), 1, !fgThird && g_fgDepth3.load(std::memory_order_relaxed) ? 3 : 2));
            stFgShown[std::min<uint64_t>(mySlot - std::min(mySlot, takenSlot), 3)]++;
            mwNow.shown[std::min<uint64_t>(mySlot - std::min(mySlot, takenSlot), 3)]++;   // 07/12 (fgmenu0712)

            // 07/12 (fgveic0712, d3d9.vrFrameGenHoldEarly): the label from the depth the frames were READY at (the share
            // d3d9.vrFrameGenReadyShare of the last 36), up at once, down after 12 frames asking; off: the shown depth, 3 in a row (as before)
            bool switchNow = false;

            if (holdEarlyNow) {
              const uint64_t ready = takenReady ? takenReady : mySlot;
              const uint32_t rdep = uint32_t(std::clamp<uint64_t>(ready - std::min(ready, takenSlot), 1, g_fgDepth3.load(std::memory_order_relaxed) ? 3 : 2));
              stFgReady[rdep]++;
              fgReadyHist[fgReadyHistAt] = uint8_t(rdep);
              fgReadyHistAt = (fgReadyHistAt + 1) % 36;
              fgReadyHistN = std::min(fgReadyHistN + 1, 36u);
              const uint32_t cur = sswDepth.load(std::memory_order_relaxed);
              uint32_t want = cur;

              if (fgReadyHistN >= 12) {
                uint8_t sorted[36];
                std::copy(fgReadyHist, fgReadyHist + fgReadyHistN, sorted);
                std::sort(sorted, sorted + fgReadyHistN);
                const double share = std::clamp(double(g_fgReadyShare.load(std::memory_order_relaxed)), 0.5, 1.0);
                const uint32_t at = std::min(fgReadyHistN - 1, uint32_t(std::max(1.0, std::ceil(share * fgReadyHistN))) - 1);
                want = sorted[at];
              }

              if (want > cur) {
                switchNow = true;
              } else if (want < cur) {
                switchNow = ++depthRun >= 12;
              } else {
                depthRun = 0;
              }

              d = want;
            } else if (d == sswDepth.load(std::memory_order_relaxed)) {
              depthRun = 0;
            } else if (++depthRun >= 3) {
              switchNow = true;
            }

            if (switchNow) {
              depthRun = 0;
              sswDepth.store(d, std::memory_order_relaxed);
              stSswDepthSwitches++;
              stFgDepthSwitches++;   // 07/12 (fgmenu0712)
              mwNow.switches++;

              if (depthLogs++ < 40)
                depthEvent = str::format("VR: OpenXR: frame gen half rate, depth ", d, ": the real frames shown ", d, " of the game's slots",
                  " after their begin; the game now draws for that display time");
            }
          }
        }

        if (generated && shownDisplay) {
          const double dt = double(fs.predictedDisplayTime - shownDisplay) * 1e-6;
          stFgGenDtMs += dt;
          stFgGenDtMost = std::max(stFgGenDtMost, dt);
          stFgGenN++;
        }
      } else {
        fgLastReal = 0;
      }

      // 06/12 (SSW shakes): the display times' spacing in display periods (1..4, 5+), the slot each shown frame began in, its display time
      // drawn for against the one submitted, and its poses' age at the end of the slot (from the game taking its slot)
      auto apart = [&] (XrTime a, XrTime b) {
        return size_t(std::clamp<int64_t>(idealPeriod ? (int64_t(a - b) + idealPeriod / 2) / idealPeriod : 1, 1, 5));
      };
      const size_t slotGap = sswLastSlot ? apart(fs.predictedDisplayTime, sswLastSlot) : 0;
      sswLastSlot = fs.predictedDisplayTime;

      if (ssw) {
        if (slotGap)
          stSswSlotApart[slotGap]++;

        if (copied) {
          if (sswLastReal)
            stSswRealApart[apart(fs.predictedDisplayTime, sswLastReal)]++;

          sswLastReal = fs.predictedDisplayTime;
          stSswShownAfter[std::min<uint64_t>(mySlot - std::min(mySlot, takenSlot), 2)]++;
          if (mySlot >= takenSlot + 3) stSswShown3++;   // 06/12 round 4 (measure only: SSW keeps depths 1-2)
          stSswSkipped += takenSkipped;

          // 06/12 round 2: the depth frames are shown at (1 = the next slot, 2 = two slots after their begin), switched after 3 in a row
          if (oneAhead) {
            const uint32_t d = mySlot > takenSlot + 1 ? 2u : 1u;

            if (d == sswDepth.load(std::memory_order_relaxed)) {
              depthRun = 0;
            } else if (++depthRun >= 3) {
              depthRun = 0;
              sswDepth.store(d, std::memory_order_relaxed);
              stSswDepthSwitches++;

              if (depthLogs++ < 40)
                depthEvent = str::format("VR: OpenXR: SSW depth ", d, ": the frames shown ", d == 2 ? "TWO slots after the slot they began in (the GPU "
                  "finishing them just after the next slot)" : "in the slot after the one they began in", g_sswDepthLabel.load() ? "; the game now draws "
                  "for that display time" : "; the game still draws for the next slot (d3d9.vrOpenXrSswDepthLabel off)");
            }
          }

          if (takenDisplay) {
            const double diff = double(fs.predictedDisplayTime - takenDisplay) * 1e-6;
            stSswTimeDiffMs += diff;
            stSswTimeN++;

            if (idealPeriod && std::fabs(diff) * 1e6 >= double(idealPeriod) * 0.5)
              (diff < 0.0 ? stSswTimeEarly : stSswTimeLate)++;
          }

          if (takenTook.QuadPart) {
            const double age = qpcMs(takenTook, qpcNow());
            stSswPoseMs += age;
            stSswPoseMost = std::max(stSswPoseMost, age);
            stSswPoseN++;
          }
        }
      } else {
        sswLastReal = 0;
      }

      if (flipWatch) {
        if (copied) fwNew++;
        else if (show && !generated) fwRepeat++;
        if (lateNow) fwLate++;
        if (slotGap && slotGap != (ssw ? 2u : 1u)) fwUneven++;

        if (--flipWatch == 0)
          flipEvent = str::format("VR: Event ssw_flip: to=", flipTo ? "on" : "off", " slots=36 new=", fwNew, " repeated=", fwRepeat, " late=", fwLate,
            " uneven=", fwUneven, " blips=", stSswBlips - fwBlips0, " compat=", compatOn ? 1 : 0, " one_ahead=", oneAhead ? 1 : 0);
      }

      // 07/12 (fgmenu0712): our menu opened / closed, and the frame gen each second (the 3 s before an opening, the 10 s after a closing)
      {
        auto second = [&] (const MenuWatchSecond& s) {
          return str::format("slots ", s.slots, " real ", s.real, " generated ", s.gen, " repeated ", s.rep, ", real shown 1/2/3+ slots after their begin ",
            s.shown[1], "/", s.shown[2], "/", s.shown[3], ", depth ", s.depthMax ? s.depthMin : 0, "-", s.depthMax, " (", s.switches, " switches), late ",
            s.late, " early ", s.early, ", skipped: GPU busy ", s.busy, " not gameplay ", s.notPlay);
        };
        const bool menuNow = vrFrameGenOurMenuOpen();
        const LARGE_INTEGER now = qpcNow();

        if (!mwSecondAt.QuadPart)
          mwSecondAt = now;

        if (menuNow != mwMenuWas) {
          mwMenuWas = menuNow;

          if (mwEvents < 400) {
            mwEvents++;
            menuEvent = str::format("VR: FG menu watch: our menu ", menuNow ? "OPENED" : "CLOSED", "; frame gen ", fgOn ? (fgHalf ? "ON (half)" : "ON") : menuPlain ? "ON, plain in a menu (d3d9.vrFrameGenMenuPlain)" : "off",
              ", depth now ", sswDepth.load(std::memory_order_relaxed), "; this second so far: ", second(mwNow));

            if (menuNow) {
              for (uint32_t i = 0; i < mwRingN; i++)
                menuEvent += str::format(" | ", mwRingN - i, " s before: ", second(mwRing[i]));
            }
          }

          mwAfterClose = menuNow ? 0 : 10;
        }

        if (qpcMs(mwSecondAt, now) >= 1000.0) {
          mwSecondAt = now;

          if (mwAfterClose > 0 && mwEvents < 400) {
            mwEvents++;
            const std::string line = str::format("VR: FG menu watch: ", 11 - mwAfterClose, " s after the close: frame gen ", fgOn ? "ON" : menuPlain ? "ON, plain in a menu" : "off", ", ", second(mwNow));
            secondEvent = line;
          }

          if (mwAfterClose > 0)
            mwAfterClose--;

          // the last 3 seconds, oldest first
          if (mwRingN < 3) {
            mwRing[mwRingN++] = mwNow;
          } else {
            mwRing[0] = mwRing[1];
            mwRing[1] = mwRing[2];
            mwRing[2] = mwNow;
          }

          mwNow = MenuWatchSecond();
        }
      }

      if (!fs.shouldRender) stNoRender++;
      else if (copied) { stFresh++; g_xrSlotsFresh.fetch_add(1, std::memory_order_relaxed); }
      else if (generated) { }
      else if (show) { stRepeat++; g_xrSlotsRepeat.fetch_add(1, std::memory_order_relaxed); }
      else stEmpty++;
      stWaitToEnd += ms;
      stWaitToEndMost = std::max(stWaitToEndMost, ms);
    }

    if (!flipEvent.empty())
      Logger::info(flipEvent);

    if (!depthEvent.empty())
      Logger::info(depthEvent);

    if (!menuEvent.empty())     // 07/12 (fgmenu0712)
      Logger::info(menuEvent);

    if (!secondEvent.empty())
      Logger::info(secondEvent);

    if (!fgEvent.empty())
      Logger::info(fgEvent);

    if (!fillEvent.empty())   // 08/12 (fgmodwvr0812)
      Logger::info(fillEvent);

    if (!thirdEvent.empty())   // 08/12 (fgveic24-0812)
      Logger::info(thirdEvent);

    if (qpcMs(statsSince, qpcNow()) >= 5000.0)
      logStats();
  }


  void VrOpenXrBackend::Impl::logStats() {
    std::lock_guard<std::mutex> lock(statsMutex);
    double secs = qpcMs(statsSince, qpcNow()) / 1000.0;
    double periodMs = double(slotPeriod) * 1e-6;
    std::string rate;

    if (hasRefreshRate) {
      float hz = 0.0f;
      if (XR_SUCCEEDED(xrGetDisplayRefreshRateFB(session, &hz)))
        rate = str::format(", display ", hz, " Hz");
    }

    Logger::info(str::format("VR: OpenXR: in ", secs, " s: headset slots ", stSlots, " (", double(stSlots) / secs, "/s, period ", periodMs, " ms", rate,
      "): new frame ", stFresh, ", last frame again ", stRepeat, ", nothing to show ", stEmpty, ", not to render ", stNoRender,
      "; game frames ", stGameFrames, " (", double(stGameFrames) / secs, "/s), overwritten before shown ", stDropped, ", shown a slot or more after their display time ", stLateFrames,
      "; game waitFrame blocked ", stGameWaits, " times, ", stGameWaits ? stGameWaitMs / double(stGameWaits) : 0.0, " ms average; xrWaitFrame ",
      stSlots ? stWaitFrameMs / double(stSlots) : 0.0, " ms average; fill wait -> end ", stSlots ? stWaitToEnd / double(stSlots) : 0.0, " ms average (longest ",
      stWaitToEndMost, ")", stSswSwitches ? str::format("; SSW switched on/off ", stSswSwitches, " times (VD's SSW Auto; 'Always' keeps it steady)") : std::string(),
      stSswSlots ? str::format("; SSW / half rate: ", stSswSlots, " slots, new ", stSswNew, ", repeated ", stSswRepeat, ", late ", stSswLate,
        ", waited for a frame in ", stSswWaited, " slots (", stSswWaited ? stSswWaitMs / double(stSswWaited) : 0.0, " ms average)") : std::string(),
      "; DXVK queue lock wait ", stLocks ? stLockMs / double(stLocks) : 0.0, " ms average (longest ", stLockMost, "); failures: wait ", stWaitFail, ", end ", stEndFail));

    // 06/12 (SSW shakes): one line per window while SSW ran or switched (format: fnv-re/perf-0512/STATS-FORMATO.md, family 'ssw')
    if (stSswSlots || stSswSwitches) {
      auto avg = [] (double sum, uint64_t n) { return n ? sum / double(n) : 0.0; };
      Logger::info(str::format("VR: Stats ssw: win=", secs, " compat=", g_sswCompatible.load() ? 1 : 0, " one_ahead=", g_sswOneAhead.load() ? 1 : 0,
        " slots=", stSswSlots, " new=", stSswNew, " repeated=", stSswRepeat, " late=", stSswLate, " flips=", stSswSwitches, " blips=", stSswBlips - stSswBlipsLogged,
        " shown_same_slot=", stSswShownAfter[0], " shown_next_slot=", stSswShownAfter[1], " shown_later=", stSswShownAfter[2],
        " real_apart_1=", stSswRealApart[1], " real_apart_2=", stSswRealApart[2], " real_apart_3=", stSswRealApart[3], " real_apart_4=", stSswRealApart[4],
        " real_apart_5plus=", stSswRealApart[5], " slot_apart_1=", stSswSlotApart[1], " slot_apart_2=", stSswSlotApart[2],
        " slot_apart_3plus=", stSswSlotApart[3] + stSswSlotApart[4] + stSswSlotApart[5],
        " display_early=", stSswTimeEarly, " display_late=", stSswTimeLate, " display_diff_ms=", avg(stSswTimeDiffMs, stSswTimeN),
        " pose_age_ms=", avg(stSswPoseMs, stSswPoseN), " pose_age_ms_max=", stSswPoseMost,
        " waits=", stSswWaited, " wait_ms=", avg(stSswWaitMs, stSswWaited), " wait_over_ms=", avg(stSswOverMs, stSswWaited), " wait_over_ms_max=", stSswOverMost,
        " gave_up=", stSswGaveUp, " nothing_coming=", stSswNothing, " depth=", sswDepth.load(), " depth2_slots=", stSswDepth2Slots,
        " depth_switches=", stSswDepthSwitches, " skipped=", stSswSkipped, " depth_label=", g_sswDepthLabel.load() ? 1 : 0, " shown_3plus=", stSswShown3));
    }

    // 06/12 round 5: the plain path (no SSW, no frame gen) and its depth label (family 'plain')
    if (stPlainSlots) {
      Logger::info(str::format("VR: Stats plain: win=", secs, " label=", g_plainLabel.load() ? 1 : 0, " depth=", plainDepth.load(), " slots=", stPlainSlots,
        " new=", stPlainNew, " repeated=", stPlainRepeat, " late=", stPlainLate, " early=", stPlainEarly, " held=", stPlainHeld,
        " ready_1=", stPlainReady[1], " ready_2=", stPlainReady[2], " ready_3=", stPlainReady[3], " ready_4plus=", stPlainReady[4],
        " display_diff_ms=", stPlainDiffN ? stPlainDiffMs / double(stPlainDiffN) : 0.0, " menu_plain=", stMenuPlainSlots));
    }

    // 10/12 (latencia1012, d3d9.vrLatencyTrace): each shown real frame split on the QPC clock (avg/p50/p90 ms): late = its take into its
    // slot; cpu = take -> submitFrame (sync = the flush-and-lock part of it); tail = submitFrame -> its ring copy done on the GPU;
    // gpu_busy_at_take / _at_submit = the previous frame still on the GPU after this one's take / submit; gpu_own = from the GPU free of the
    // previous frame (or the take) to done; seen = done -> the fill check that saw it; held = that check -> the slot that took it; total =
    // the start of its take slot -> the slot that took it; take_done = take -> done. Depths in slots: label (drawn for), old_label (the
    // whole-slot rule), shown (really), if_done (the first slot starting after done = no hold, no check delay), if_early3 / if_early_mw (done
    // by the slot start + 3 ms / + MODWVR's 0.6 P - 2 ms: the early submit with that slack)
    if (latWin.n || latWin.noDone) {
      LatWin& w = latWin;
      const double n = w.n ? double(w.n) : 1.0;
      std::string hist;

      for (uint32_t d = 1; d <= 8; d++)
        hist += str::format(" shown_", d, d == 8 ? "plus=" : "=", w.shownDHist[d]);

      Logger::info(str::format("VR: Stats latency: win=", secs, " n=", w.n, " plain=", w.plain, " host=", w.host, " early=", w.early, " no_done=", w.noDone,
        " late_ms=", latAvgPct(w.late), " cpu_ms=", latAvgPct(w.cpu), " sync_ms=", latAvgPct(w.sync), " tail_ms=", latAvgPct(w.tail),
        " gpu_busy_at_take_ms=", latAvgPct(w.busyTake), " gpu_busy_at_submit_ms=", latAvgPct(w.busySubmit), " gpu_own_ms=", latAvgPct(w.own),
        " seen_ms=", latAvgPct(w.seen), " held_ms=", latAvgPct(w.held), " total_ms=", latAvgPct(w.total), " take_done_ms=", latAvgPct(w.work),
        " | label_d=", w.label / n, " old_label_d=", w.oldLabel / n, " shown_d=", w.shownD / n, hist,
        " if_done_d=", w.dSeenIdeal / n, " if_early3_d=", w.dEarly3 / n, " if_early_mw_d=", w.dEarlyMw / n,
        " | time_label=", (g_plainTimeLabel.load() || g_plainEarly.load()) ? 1 : 0, " early_submit=", g_plainEarly.load() ? 1 : 0,
        " p90_take_done_ms=", double(plainDoneP90Us.load()) * 1e-3, " adj_ms=", plainLabelAdjMs(periodMs > 1.0 ? periodMs : 13.889),
        " early_after_slot=", w.earlyAfterSlot, " early_after_ms=", w.earlyAfterSlot ? w.earlyAfterMs / double(w.earlyAfterSlot) : 0.0));
      latWin = LatWin();
    }

    // 07/12 (heli0712, vr_slot_motion.cpp): the shown camera slot by slot without our frame gen (family 'slot_motion'; its jolts first)
    {
      const std::string sm = vrSlotMotionStatsTake(stSswSlots ? "ssw" : stPlainSlots ? "plain" : "other");

      if (!sm.empty())
        Logger::info(str::format("VR: Stats slot_motion: win=", secs, sm));
    }

    // 06/12 round 3 (frame gen): one line per window while our frame gen ran (format: fnv-re/perf-0512/STATS-FORMATO.md, family 'fg')
    if (stFgSlots) {
      auto avgFg = [] (double sum, uint64_t n) { return n ? sum / double(n) : 0.0; };
      Logger::info(str::format("VR: Stats fg: win=", secs, " half=", fgHalfNow.load() ? 1 : 0, " slots=", stFgSlots, " real=", stFgReal, " generated=", stFgGen,
        " repeated=", stFgRepeat, " gen_on_grid=", stFgGenGrid, " gen_for_missing=", stFgGenMissing, " real_missing=", stFgRealMissing,
        " skip_gpu_busy=", stFgSkip[0], " skip_not_gameplay=", stFgSkip[1], " skip_snap_turn=", stFgSkip[2], " skip_too_old=", stFgSkip[3],
        " skip_no_capture=", stFgSkip[4], " skip_other=", stFgSkip[5], " skip_before=", stFgSkip[6], " skip_too_far=", stFgSkip[7],
        " shown_1=", stFgShown[1], " shown_2=", stFgShown[2], " shown_3=", stFgShown[3],
        " real_apart_1=", stFgApart[1], " real_apart_2=", stFgApart[2], " real_apart_3=", stFgApart[3], " real_apart_4=", stFgApart[4], " real_apart_5plus=", stFgApart[5],
        " display_early=", stFgEarly, " display_late=", stFgLate, " display_diff_ms=", avgFg(stFgTimeDiffMs, stFgTimeN),
        " gen_dt_ms=", avgFg(stFgGenDtMs, stFgGenN), " gen_dt_ms_max=", stFgGenDtMost, " gen_gpu_ms=", avgFg(stFgGpuMs, stFgGpuN),
        " depth=", sswDepth.load(), " waits=", stSswWaited, " wait_ms=", avgFg(stSswWaitMs, stSswWaited), " gave_up=", stSswGaveUp,
        " game_fps=", double(stGameFrames) / secs, " depth_switches=", stFgDepthSwitches, " our_menu_slots=", stFgMenuSlots,
        " held_early=", stFgHeldEarly, " late_forward=", stFgLateFwd, " late_forward_failed=", stFgLateFwdFail,
        " ready_1=", stFgReady[1], " ready_2=", stFgReady[2], " ready_3=", stFgReady[3],   // 07/12 (fgveic0712)
        " veh_late=", stFgVehLate, " veh_late_forward=", stFgVehLateFwd, " veh_late_held=", stFgVehLateHeld, " veh_late_failed=", stFgVehLateFail,   // 07/12 (fgveic0712c)
        " early_lead=", stFgEarlyLead,   // 08/12 (fg0812)
        " third_on=", stFgThirdSlots, " real_on_grid3=", stFgThirdReal, " gen1=", stFgThirdGen1, " gen2=", stFgThirdGen2, " misses=", stFgThirdMiss,
        " third_rep=", stFgThirdRep, " third_held=", stFgThirdHeld, " third_switches=", stFgThirdSwitches));   // 08/12 (fgveic24-0812)

      // 07/12 (fgveic0712c): why a late real frame in a vehicle was not generated forward
      if (!stFgVehLateWhy.empty()) {
        std::string why;
        for (const auto& w : stFgVehLateWhy)
          why += str::format(why.empty() ? "" : "; ", w.first, " x", w.second);
        Logger::info(str::format("VR: Frame Gen: in a vehicle a late real frame not generated forward (d3d9.vrFrameGenLateForwardVehicles): ", why));
      }
      // 07/12 (fgveic0712): the world's shake slot to slot by situation, the slots' kinds, the followed vehicle (STATS-FORMATO 'fg_motion')
      Logger::info(str::format("VR: Stats fg_motion: win=", secs, vrFrameGenMotionStatsTake()));
      // 08/12 (fgmath0812): the generated pairs' prediction error against the camera between the two real frames round them, the pose
      // sent against the pose warped to, the head's prediction, slots back to the real frame after a generated one (STATS-FORMATO 'fg_err')
      char panels[24];
      std::snprintf(panels, sizeof(panels), "%llx", (unsigned long long) stErrPanelMask);
      const double hn = std::max<double>(double(stErrHeadN), 1.0);
      Logger::info(str::format("VR: Stats fg_err: win=", secs, vrFrameGenErrStatsTake(),
        " pose_n=", stErrPoseN, " pose_sent_mm_max=", stErrPoseMm, " pose_sent_deg_max=", stErrPoseDeg,
        " head_n=", stErrHeadN, " head_deg=", std::sqrt(stErrHeadDegSq / hn), " head_deg_max=", stErrHeadDegMost, " head_mm=", std::sqrt(stErrHeadMmSq / hn),
        " rep_back=", stErrRepBack, " rep_back_ms=", stErrRepBack ? stErrRepBackMs / double(stErrRepBack) : 0.0,
        " busy_refused=", stErrBusyHeld, " third_held=", stFgThirdHeld, " panel_pairs=", stErrPanelPairs, " panel_mask=", panels,
        " busy_hold=", g_fgBusyHold.load() ? 1 : 0, " menu_return_clean=", g_fgMenuReturnClean.load() ? 1 : 0, panelsAfterKeys()));
    }

    // 08/12 (fgmodwvr0812): MODWVR's fill mode (format: fnv-re/perf-0512/STATS-FORMATO.md, fgmodwvr0812, family 'fg_fill')
    if (stFillSlots) {
      const double nr = stFillReal ? double(stFillReal) : 1.0;
      static const char* const K[3] = { "r", "g", "p" };
      std::string seq;
      for (uint32_t a = 0; a < 3; a++)
        for (uint32_t b = 0; b < 3; b++)
          seq += str::format(" seq_", K[a], K[b], "=", stFillSeq[a][b]);
      Logger::info(str::format("VR: Stats fg_fill: win=", secs, " fill=1 hold=", g_fgModwvrHold.load() ? 1 : 0, " lock=", g_fgLockFrameTime.load() ? 1 : 0,
        " capsules=", g_fgHandCapsules.load() ? 1 : 0, " depth=", fillDepth.load(), " depth_switches=", stFillDepthSwitches, " hist_n=", fillHistN,
        " slots=", stFillSlots, " real=", stFillReal, " real_on_time=", stFillOnTime, " real_late=", stFillLate, " real_early=", stFillEarly,
        " real_late_ms=", stFillLateN ? stFillLateMs / double(stFillLateN) : 0.0, " late_fwd=", stFgFillLateFwd, " late_fwd_fail=", stFgFillLateFwdFail,
        " gen=", stFillGen, " gen_due=", stFillGenDue, " gen_between=", stFillGenBetween, " gen_held=", stFillGenHeld, " rep=", stFillRep, " rep_due=", stFillRepDue,
        " ready_1=", stFillReady[1], " ready_2=", stFillReady[2], " ready_3=", stFillReady[3], " ready_4=", stFillReady[4],
        " arr_early2=", stFillArr[0], " arr_early1=", stFillArr[1], " arr_on=", stFillArr[2], " arr_late1=", stFillArr[3], " arr_late2=", stFillArr[4],
        " arr_ms=", stFillArrMs / nr, " label_ms=", stFillLabelMs / nr, seq,
        " p85_ms=", double(fillWorkUs.load()) * 1e-3, " work_n=", fillWorkN, " done_n=", stFillDoneN, " done_missing=", stFillDoneMissing,
        " work_ms=", stFillDoneN ? stFillWorkMs / double(stFillDoneN) : 0.0, " work_ms_max=", stFillWorkMost,
        " pred_n=", stFillPredN, " pred_ms=", stFillPredN ? stFillPredMs / double(stFillPredN) : 0.0, " pred_over=", stFillOver,
        " pred_over_ms=", stFillOver ? stFillOverMs / double(stFillOver) : 0.0, " done_errors=", doneErrors, " done_dropped=", doneDropped,
        " game_fps=", double(stGameFrames) / secs, vrGameTimerLockStatsTake(),
        " cap_asked=", stFillCapAsked, " cap_no_pose=", stFillCapNoPose, " cap_no_locate=", stFillCapNoLocate, vrFrameGenCapsuleStatsTake(),
        " depth_max=", g_fgFillPlan16.load() ? 16 : 4, " ready_5up=", stFillReady5up, " label_cap=", fillLabelCap.exchange(0),
        // 09/12 (fgmath0912)
        " mw_plan=", g_fgFillPlanModwvr.load() ? 1 : 0, " mw_plan_n=", stMwPlanN, " mw_plan_k=", stMwPlanN ? stMwPlanK / double(stMwPlanN) : 0.0,
        " mw_plan_pushed=", stMwPlanPushed, " mw_plan_k17=", stMwPlanK17, " mw_plan_sleeps=", stMwPlanSleeps,
        " mw_plan_sleep_ms=", stMwPlanSleeps ? stMwPlanSleepMs / double(stMwPlanSleeps) : 0.0, " mw_take_raised=", stMwTakeRaised,
        " slot_wait=", g_fgFillSlotWait.load() ? 1 : 0, " slot_wait_n=", stFsWaitSlots, " slot_wait_got=", stFsWaitGot, " slot_wait_miss=", stFsWaitMiss,
        " slot_wait_ms=", stFsWaitSlots ? stFsWaitMs / double(stFsWaitSlots) : 0.0, " mw_motion=", g_fgFillMotion.load() ? 1 : 0,
        " baked_marked=", stBakedMarked, " fg_return_forget=", stFgReturnForget));
    }

    // 08/12 (fgfsr4-0812): the frame gen with the temporal upscaler, the vignette after the generator, the game step's band
    // (format: fnv-re/perf-0512/STATS-FORMATO.md, fgfsr4-0812, family 'fgfsr4')
    if (g_frameGen) {
      Logger::info(str::format("VR: Stats fgfsr4: win=", secs, " fg_now=", frameGenNow() ? 1 : 0, " host=", vrUpscalerHostTemporalKind(), " fill=", stFillSlots ? 1 : 0,
        vrFrameGenTemporalStatsTake(), vrComposeVignetteStatsTake(), vrGameTimerWideStatsTake(),
        " real_lens=", g_fgRealLens.load() ? 1 : 0, " real_lens_pairs=", fgRealLensPairs));   // 08/12 (fgfix0812; the pairs: session)
    }

    // 08/12 (fgveicmont0812): the plan at the game's time update, the world's step against its display step, the reals' long prediction
    // against the runtime's again at their display time (format: fnv-re/perf-0512/STATS-FORMATO.md, fgveicmont0812, family 'fgveicmont')
    if (stFillSlots || stPlanN || stRpN) {
      const double wn = stWtN ? double(stWtN) : 1.0, rn = stRpN ? double(stRpN) : 1.0;
      Logger::info(str::format("VR: Stats fgveicmont: win=", secs, " plan=", g_fgPlanAtTimer.load() ? 1 : 0, " plan_n=", stPlanN, " plan_used=", stPlanUsed,
        " plan_raised=", stPlanRaised, " plan_cut=", stPlanCut, " plan_none=", stPlanNone, " plan_off=", stPlanOff,
        " plan_off_ms=", stPlanOff ? stPlanOffMs / double(stPlanOff) : 0.0, " to_take_ms=", planToTakeMs,
        " wt_n=", stWtN, " wt_ms=", std::sqrt(stWtSq / wn), " wt_ms_max=", stWtMost, " wt_old_ms=", std::sqrt(stWtOldSq / wn),
        " rp_n=", stRpN, " rp_deg=", std::sqrt(stRpSq / rn), " rp_deg_max=", stRpMost, " rp_px64=", std::sqrt(stRpPxSq / rn),
        " rp_lag_deg=", stRpLagN ? stRpLagSum / double(stRpLagN) : 0.0, " rp_lag_n=", stRpLagN, vrFrameGenTimeBaseStatsTake()));
    }

    // 08/12 (ghost0812, measurement only): the shown reals' labels against MODWVR's plan 0x10846ce0 (STATS-FORMATO ghost0812, 'fgplan')
    if (stPlN) {
      const double pn = double(stPlN);
      Logger::info(str::format("VR: Stats fgplan: win=", secs, " n=", stPlN, " ours_ms=", stPlOursMs / pn, " his_ms=", stPlHisMs / pn,
        " his_earlier=", stPlHisEarlier, " his_later=", stPlHisLater, " ours_ok=", stPlOursOk, " his_ok=", stPlHisOk, " his_miss=", stPlHisMiss,
        " his_miss_ms=", stPlHisMiss ? stPlHisMissMs / double(stPlHisMiss) : 0.0, " ready_ms=", stPlReadyMs / pn, " late_ms=", stPlLateMs / pn,
        " p85_ms=", stPlP85Ms / pn, " in_slot_0=", stPlFrac[0], " in_slot_20=", stPlFrac[1], " in_slot_40=", stPlFrac[2], " in_slot_60=", stPlFrac[3],
        " in_slot_80=", stPlFrac[4]));
    }

    {
      static const char* const Names[StepCount] = { "begin", "generate", "acquire+wait", "record+submit", "release", "end" };
      std::string steps;
      for (uint32_t k = 0; k < StepCount; k++)
        steps += str::format(k ? ", " : "", Names[k], " ", stSlots ? stStepMs[k] / double(stSlots) : 0.0, " (longest ", stStepMost[k], ")");
      Logger::info(str::format("VR: OpenXR: slot steps, ms a slot: ", steps, "; our copy done on the GPU ", stCopies ? stCopyDoneMs / double(stCopies) : 0.0,
        " ms after its submission (longest ", stCopyDoneMost, ", still running at the next slot ", stCopyLateSlot, " times); slots where the newest frame was still on the GPU ",
        stGpuNotDone, ownQueue ? " (own queue)" : " (DXVK's queue)", "; the game-side copies (ring", g_frameGen ? " + the frame gen's picture" : "", ") ",
        stCopyGpuCount ? stCopyGpu / double(stCopyGpuCount) : 0.0, " ms GPU a frame (longest ", stCopyGpuMost, ")", "; display time pushed ", lateBias.load(), " periods later (learnt lateness)",
        "; the game's frame (waitFrame -> submit) ",
        gameWorkEma, " ms"));
    }

    if (frameGenNow()) {
      std::string split, reasons;
      for (uint32_t k = 0; k < 4; k++) {
        if (stGenBySit[k] || stSkipBySit[k])
          split += str::format(" | ", vrFrameGenSituationName(VrFgSituation(k)), ": generated ", double(stGenBySit[k]) / secs, "/s, skips ", stSkipBySit[k]);
      }
      for (const auto& r : stSkipReasons)
        reasons += str::format(reasons.empty() ? "" : "; ", r.first, " x", r.second);

      Logger::info(str::format("VR: OpenXR Frame Gen: per second new ", double(stFresh) / secs, ", generated ", double(stGenerated) / secs, ", repeated ",
        double(stRepeat) / secs, "; GPU ", stGpuMs, " ms per pair", stParts ? str::format(" (average by part, both eyes: depth copy + raw ", stPart[0] / stParts,
        ", clears + key ", stPart[1] / stParts, ", disp ", stPart[2] / stParts, ", gen ", stPart[3] / stParts, ", blit ", stPart[4] / stParts, ", copy out ", stPart[5] / stParts,
        "; GPU ms a second ", (stPart[0] + stPart[1] + stPart[2] + stPart[3] + stPart[4] + stPart[5]) / stParts * double(stGenerated) / secs, ")") : std::string(),
        "; frames whose submitted picture could not be given to the generator ", stFinalMissed, split, reasons.empty() ? std::string() : std::string("; skip reasons: ") + reasons,
        vrFrameGenMotionSummary()));
    }

    // 04/12 (d3d9.vrRideReproject)
    if (stRideRepeat + stRideLate + stRideSkipped + stRideFresh) {
      uint64_t n = stRideRepeat + stRideLate;
      Logger::info(str::format("VR: OpenXR: vehicle reprojection in ", secs, " s: ", stRideRepeat, " repeated slots and ", stRideLate,
        " late new frames submitted turned by the camera's turn since they were drawn (", n ? stRideSum / double(n) : 0.0, " deg average, most ",
        stRideMost, ", signed average ", n ? stRideSigned / double(n) : 0.0, " (+ = the camera turned right)); ", stRideFresh, " new frames on time (no turn); ",
        stRideSkipped, " skipped (over the most degrees, or the frame over 150 ms old)"));
    }

    // 04/12 d (d3d9.vrRideCadence)
    {
      auto hist = [] (const uint64_t* h) { return str::format(h[1], "/", h[2], "/", h[3], "/", h[4], "/", h[5]); };
      int32_t mode = g_cadenceMode.load(std::memory_order_relaxed);
      Logger::info(str::format("VR: OpenXR: cadence lock (", mode == 0 ? "off" : mode == 1 ? "vehicles" : "always", ") in ", secs, " s: on in ", stCadOnSlots,
        " slots, grid every ", cadN, " slot(s) (from the game's frames ", cadGap, " slots apart averaged: under 1.75 -> 1, under 2.75 -> 2), ", stCadHeld,
        " new frames held one slot for the grid; ",
        "slots between frames 1/2/3/4/5+: as they came from the game ", hist(stCadArr), ", as shown ", hist(stCadShown)));
      stCadHeld = stCadOnSlots = 0;

      for (uint32_t k = 0; k < 6; k++)
        stCadArr[k] = stCadShown[k] = 0;
    }

    stRideRepeat = stRideLate = stRideSkipped = stRideFresh = 0;
    stRideSum = stRideMost = stRideSigned = 0.0;
    statsSince = qpcNow();
    stSlots = stFresh = stRepeat = stEmpty = stNoRender = stGameFrames = stDropped = stWaitFail = stEndFail = stLateFrames = stGameWaits = 0;
    stWaitToEnd = stWaitToEndMost = stGameWaitMs = stWaitFrameMs = 0.0;
    stGenerated = 0;
    stFinalMissed = 0;
    stParts = 0;
    for (uint32_t k = 0; k < 6; k++)
      stPart[k] = 0.0;
    stLockMs = stLockMost = 0.0;
    stLocks = 0;
    stSswSlots = stSswNew = stSswRepeat = stSswLate = stSswWaited = 0;
    stSswSwitches = 0;
    stSswWaitMs = 0.0;
    for (uint32_t k = 0; k < 6; k++)
      stSswRealApart[k] = stSswSlotApart[k] = 0;
    stSswShownAfter[0] = stSswShownAfter[1] = stSswShownAfter[2] = 0;
    stSswTimeEarly = stSswTimeLate = stSswTimeN = stSswPoseN = stSswGaveUp = stSswNothing = 0;
    stSswDepth2Slots = stSswDepthSwitches = stSswSkipped = 0;
    stFgSlots = stFgReal = stFgGen = stFgRepeat = stFgGenGrid = stFgGenMissing = stFgRealMissing = 0;
    stFgDepthSwitches = stFgMenuSlots = 0;   // 07/12 (fgmenu0712)
    stFgHeldEarly = stFgLateFwd = stFgLateFwdFail = 0;   // 07/12 (fgveic0712)
    stFgVehLate = stFgVehLateFwd = stFgVehLateHeld = stFgVehLateFail = 0;   // 07/12 (fgveic0712c)
    stFgEarlyLead = 0;   // 08/12 (fg0812)
    // 08/12 (fgmodwvr0812)
    stFillSlots = stFillReal = stFillOnTime = stFillLate = stFillEarly = stFillGen = stFillGenDue = stFillGenBetween = stFillGenHeld = 0;
    stFillRep = stFillRepDue = stFillDepthSwitches = stFillCapAsked = stFillCapNoPose = stFillCapNoLocate = stFillLateN = 0;
    stFgFillLateFwd = stFgFillLateFwdFail = 0;   // 09/12 (fillate0912)
    stMwPlanN = stMwPlanPushed = stMwPlanK17 = stMwPlanSleeps = stMwTakeRaised = 0;   // 09/12 (fgmath0912)
    stMwPlanSleepMs = stMwPlanK = 0.0;
    stFsWaitSlots = stFsWaitGot = stFsWaitMiss = stBakedMarked = stFgReturnForget = 0;
    stFsWaitMs = 0.0;
    stFillLateMs = stFillArrMs = stFillLabelMs = 0.0;
    stFillDoneN = stFillDoneMissing = stFillOver = stFillPredN = 0;
    stFillReady5up = 0;   // 08/12 (fgfix0812)
    stPlanN = stPlanUsed = stPlanRaised = stPlanCut = stPlanNone = stPlanOff = stWtN = stRpN = stRpLagN = 0;   // 08/12 (fgveicmont0812)
    stPlanOffMs = stWtSq = stWtMost = stWtOldSq = stRpSq = stRpMost = stRpLagSum = stRpPxSq = 0.0;
    stFillWorkMs = stFillWorkMost = stFillPredMs = stFillOverMs = 0.0;
    stPlN = stPlHisEarlier = stPlHisLater = stPlHisOk = stPlHisMiss = stPlOursOk = 0;   // 08/12 (ghost0812)
    std::fill(std::begin(stPlFrac), std::end(stPlFrac), uint64_t(0));
    stPlOursMs = stPlHisMs = stPlReadyMs = stPlLateMs = stPlP85Ms = stPlHisMissMs = 0.0;
    for (uint32_t k = 0; k < 5; k++)
      stFillReady[k] = stFillArr[k] = 0;
    for (uint32_t a = 0; a < 3; a++)
      for (uint32_t b = 0; b < 3; b++)
        stFillSeq[a][b] = 0;
    stErrPoseMm = stErrPoseDeg = stErrHeadDegSq = stErrHeadDegMost = stErrHeadMmSq = stErrRepBackMs = 0.0;   // 08/12 (fgmath0812)
    stErrPoseN = stErrHeadN = stErrRepBack = stErrBusyHeld = stErrPanelPairs = stErrPanelMask = 0;
    stFgVehLateWhy.clear();
    for (uint32_t k = 0; k < 4; k++)
      stFgReady[k] = 0;
    stFgEarly = stFgLate = stFgTimeN = stFgGenN = stFgGpuN = 0;
    stFgTimeDiffMs = stFgGenDtMs = stFgGenDtMost = stFgGpuMs = 0.0;
    for (uint32_t k = 0; k < 6; k++)
      stFgApart[k] = 0;
    for (uint32_t k = 0; k < 8; k++)
      stFgSkip[k] = 0;
    for (uint32_t k = 0; k < 4; k++)
      stFgShown[k] = 0;
    stSswShown3 = 0;
    stPlainSlots = stPlainNew = stPlainRepeat = stPlainLate = stPlainEarly = stPlainHeld = stPlainDiffN = 0;
    stMenuPlainSlots = 0;   // 08/12 (fgmenu2-0812)
    stFgThirdSlots = stFgThirdReal = stFgThirdMiss = stFgThirdGen1 = stFgThirdGen2 = stFgThirdRep = stFgThirdSwitches = stFgThirdHeld = 0;   // 08/12 (fgveic24-0812)
    stPlainDiffMs = 0.0;
    for (uint32_t k = 0; k < 5; k++)
      stPlainReady[k] = 0;
    stSswTimeDiffMs = stSswPoseMs = stSswPoseMost = stSswOverMs = stSswOverMost = 0.0;
    stSswBlipsLogged = stSswBlips;
    for (uint32_t k = 0; k < StepCount; k++)
      stStepMs[k] = stStepMost[k] = 0.0;
    stCopies = stCopyLateSlot = stGpuNotDone = stCopyGpuCount = 0;
    stCopyGpu = stCopyGpuMost = 0.0;
    stCopyDoneMs = stCopyDoneMost = 0.0;
    for (uint32_t k = 0; k < 4; k++)
      stGenBySit[k] = stSkipBySit[k] = 0;
    stSkipReasons.clear();
  }


  // =====================================================================================================================


  void vrSetOpenXrFrameGen(bool on, const char* by) {
    g_frameGen = on;
    Logger::info(str::format("VR: OpenXR Frame Gen ", on ? "ON" : "off", " (", by, "): MODWVR 1.2's generated pair (half mode) in the fill thread's slots "
      "with no new game frame, gameplay only (menus, Pip-Boy, loads, V.A.T.S.: the last frame again); the eyes' depth is copied for it ", on ? "(no CPU wait)" : "NOT AT ALL (off: no eye capture)"));
  }


  bool vrOpenXrFrameGen() {
    return frameGenNow();   // 05/12 stage 1b (the eyes' capture stops too)
  }


  VrOpenXrBackend::VrOpenXrBackend()
  : m(std::make_unique<Impl>()) {
    Config config = Config::getUserConfig();
    config.merge(Config::getAppConfig(env::getExePath()));
    m->configRuntime = config.getOption<std::string>("d3d9.vrOpenXrRuntime", "");
    m->layersWanted = config.getOption<bool>("d3d9.vrOpenXrLayers", true);
    m->fillWait = std::clamp(config.getOption<float>("d3d9.vrOpenXrFillWait", 0.0f), 0.0f, 0.95f);
    m->fovMargin = std::clamp(config.getOption<float>("d3d9.vrOpenXrFovMargin", 0.0f), 0.0f, 15.0f);
    vrFrameGenSetFull(config.getOption<bool>("d3d9.vrOpenXrFrameGenFull", false));
    vrFrameGenSetMotion(config.getOption<bool>("d3d9.vrFrameGenVehicleTurn", true), config.getOption<bool>("d3d9.vrFrameGenGameStep", true),
      config.getOption<bool>("d3d9.vrFrameGenFastJump", true));
    vrFrameGenSetVehicleSmooth(config.getOption<bool>("d3d9.vrFrameGenVehicleSmooth", true));
    // 08/12 (fgmarks0812): the hands' capsules as MODWVR's; a thing's own motion from the object-motion picture (vr_framegen.cpp)
    vrFrameGenSetMarksFixes(config.getOption<bool>("d3d9.vrFrameGenCapsulesModwvr", true), config.getOption<bool>("d3d9.vrFrameGenObjectMotion", true));
    vrFrameGenSetNearDraw(config.getOption<bool>("d3d9.vrFrameGenNearDraw", true));   // 08/12 (marks1649-0812)
    m->sswWait = std::clamp(config.getOption<float>("d3d9.vrOpenXrSswWait", 0.6f), 0.0f, 0.9f);
    g_sswOneAhead = config.getOption<bool>("d3d9.vrOpenXrSswOneAhead", true);   // 06/12 (SSW shakes; only with the compatible mode)
    g_sswDepthLabel = config.getOption<bool>("d3d9.vrOpenXrSswDepthLabel", true);   // 06/12 round 2 (the Little Bird's late frames)
    g_fgHalf = config.getOption<bool>("d3d9.vrOpenXrFrameGenHalf", true);   // 06/12 round 3 (only while our frame gen is on and SSW is not)
    // 08/12 (fgmodwvr0812): MODWVR's fill mode (see g_fgModwvr; False = the half rate etc. exactly as before)
    g_fgModwvr = config.getOption<bool>("d3d9.vrFrameGenModwvr", false);
    g_fgModwvrHold = config.getOption<bool>("d3d9.vrFrameGenModwvrHold", true);
    g_fgLockFrameTime = config.getOption<bool>("d3d9.vrFrameGenLockFrameTime", true);
    g_fgHandCapsules = config.getOption<bool>("d3d9.vrFrameGenHandCapsules", true);
    Logger::info(str::format("VR: Frame Gen MODWVR fill (fgmodwvr0812): ", g_fgModwvr.load()
      ? "ON (d3d9.vrFrameGenModwvr): the game free (no half rate / grid of 3 / cadence lock), each frame drawn for the slot the 85th percentile "
        "of the last 48 frames were ready by, the real frame shown there, every other slot generated (a slot the game missed too)"
      : "off (d3d9.vrFrameGenModwvr): the half rate below as before",
      "; a done frame held to its slot ", g_fgModwvrHold.load() ? "ON" : "off", " (d3d9.vrFrameGenModwvrHold); the game's step = the display step ",
      g_fgLockFrameTime.load() ? "ON" : "off", " (d3d9.vrFrameGenLockFrameTime, 0.6x-1.6x of the measured interval, MODWVR's bLockFrameTime)",
      "; hand capsules ", g_fgHandCapsules.load() ? "ON" : "off", " (d3d9.vrFrameGenHandCapsules, on foot); all only in the fill mode; line 'VR: Stats fg_fill'"));
    // 08/12 (fgfix0812)
    g_fgFillPlan16 = config.getOption<bool>("d3d9.vrFrameGenFillPlan16", true);
    g_fgRealLens = config.getOption<bool>("d3d9.vrFrameGenRealLens", true);
    Logger::info(str::format("VR: Frame Gen fix (fgfix0812): the fill label up to ", g_fgFillPlan16.load() ? 16 : 4,
      " display periods ahead (d3d9.vrFrameGenFillPlan16", g_fgFillPlan16.load() ? ", MODWVR's plan 0x10846ce0" : " off: 4 as before",
      "); generated pairs through the shown real frame's own lens and fov ", g_fgRealLens.load() ? "ON" : "off (the new pose's located fov as before)",
      " (d3d9.vrFrameGenRealLens, MODWVR 0x105fa230 / 0x10875570); 'VR: Stats fg_fill' ready_4= counts 4 and more, new at its end: depth_max= ready_5up= label_cap="));
    // 08/12 (fgveicmont0812)
    g_fgPlanAtTimer = config.getOption<bool>("d3d9.vrFrameGenPlanAtTimer", true);
    Impl::s_plan = m.get();
    vrGameTimerSetPlanner(&Impl::planHook);
    Logger::info(str::format("VR: Frame Gen plan (fgveicmont0812): the fill label planned in the game's time update ",
      g_fgPlanAtTimer.load() ? "ON (d3d9.vrFrameGenPlanAtTimer; MODWVR's plan in his time-update hook: the game's step = this frame's display time - "
        "the time its world stands at, so each frame moves by its OWN interval)" : "off (d3d9.vrFrameGenPlanAtTimer: the label at waitFrame, the step offered for the next frame as before)",
      "; with the fill mode and d3d9.vrFrameGenLockFrameTime only; line 'VR: Stats fgveicmont' every 5 s (plan, world against display, the real "
      "frames' pose prediction, the vehicle's time base)"));
    // 10/12 (tempo1012)
    g_lockNoFg = config.getOption<bool>("d3d9.vrLockFrameTimeNoFg", false);
    {
      const bool wide = config.getOption<bool>("d3d9.vrLockFrameTimeNoFgWide", false);
      vrGameTimerSetNoFgLock(g_lockNoFg.load(), wide);
      vrGameTimerSetPlainPlanner(g_lockNoFg.load() ? &Impl::plainPlanHook : nullptr);
      Logger::info(str::format("VR: Time lock without the frame gen (tempo1012): ", g_lockNoFg.load()
        ? "ON (d3d9.vrLockFrameTimeNoFg; MODWVR's bLockFrameTime as he runs it with the frame gen off): on the plain path each frame's label "
          "planned at the game's time update and kept, the game's step = that display time less the world's"
        : "off (d3d9.vrLockFrameTimeNoFg: the measured step as before)",
        ", accepted at ", wide ? "0.3x-4x (d3d9.vrLockFrameTimeNoFgWide)" : "0.6x-1.6x", " of the measured interval and under 0.25 s; measured in a menu, "
        "V.A.T.S., slow motion / bullet time, a load; our car's physics on the same step; line 'VR: Stats timelock' every 5 s"));
    }
    vrFrameGenSetBackStep(config.getOption<bool>("d3d9.vrFrameGenBackStep", false));   // 06/12 round 4 (test, off)
    g_fgDepth3 = config.getOption<bool>("d3d9.vrOpenXrFrameGenDepth3", true);   // 06/12 round 4; 08/12 (fg0812): default False; 08/12 (fgmenu0812): True again
    g_fgEarlyLead = config.getOption<bool>("d3d9.vrFrameGenEarlyLead", true);   // 08/12 (fg0812)
    Logger::info(str::format("VR: Frame Gen half rate: depth label 1-", g_fgDepth3.load() ? 3 : 2, " (d3d9.vrOpenXrFrameGenDepth3); a real frame shown early: the generated slots after it from the slot it was shown in ",
      g_fgEarlyLead.load() ? "ON" : "off (from the time it was drawn for: the slot after it a repeat)", " (d3d9.vrFrameGenEarlyLead; 'VR: Stats fg' early_lead=)"));
    g_fgForeignHold = config.getOption<bool>("d3d9.vrFrameGenForeignMenuHold", true);   // 07/12 (f10fg0712)
    vrFrameDiagConfigure(config);   // 08/12 (framediag0812, vr_frame_diag.cpp): d3d9.vrFrameDiag / d3d9.vrFrameDiagDump (read only)
    g_fgMenuPlain = config.getOption<bool>("d3d9.vrFrameGenMenuPlain", true);   // 08/12 (fgmenu2-0812)
    g_fgVehThird = config.getOption<bool>("d3d9.vrFrameGenVehicleThird", true);   // 08/12 (fgveic24-0812)
    Logger::info(str::format("VR: Frame Gen in a vehicle (cars, Drivables, Warthog, helicopters, aircraft, BT, mounts; 1st and 3rd person): ",
      g_fgVehThird.load() ? "24 REAL (1+2) (d3d9.vrFrameGenVehicleThird): the game every 3rd slot, 2 generated between, after 0.5 s in it; back to 36 after 0.5 s out; "
        "lines 'VR: Frame Gen: vehicle 24 real (1+2)' / 'back to 36', 'VR: Stats fg' third_on= real_on_grid3= gen1= gen2= misses= third_rep= third_switches="
      : "36 real (1+1) as on foot (d3d9.vrFrameGenVehicleThird off)"));
    Logger::info(str::format("VR: Frame Gen in menus (console, the game's menus, Pip-Boy, loads, V.A.T.S., our Y+B menu / quick wheel, the F10 panel): ",
      g_fgMenuPlain.load() ? "PLAIN (d3d9.vrFrameGenMenuPlain): the frame gen's half rate left 100 ms after one opens, the frames paced and sent as with the "
        "frame gen off, back 0.15 s after it closes; lines 'VR: Frame Gen: menu -> plain' / 'plain -> FG', 'VR: Stats plain' menu_plain="
      : "half rate kept (d3d9.vrFrameGenMenuPlain off): the last real frame again in every other slot (our menu: generated)"));
    // 08/12 (fgpanel0812)
    g_fgPanelsAfter = config.getOption<bool>("d3d9.vrFrameGenPanelsAfter", true);
    g_fgForeignPlainNow = config.getOption<bool>("d3d9.vrFrameGenForeignPlainNow", true);
    Logger::info(str::format("VR: Frame Gen panels after (fgpanel0812): our panels and lasers ",
      g_fgPanelsAfter.load() ? "COMPOSED AGAIN over each generated frame (d3d9.vrFrameGenPanelsAfter): the generator's picture = the eyes copied before the panels; "
        "on the head at their place on the screen, the others turned with the head; back from a menu 150 ms after the close"
      : "in the generator's picture as before (d3d9.vrFrameGenPanelsAfter off: moved as the world behind them)",
      "; the F10 panel to the plain path ", g_fgForeignPlainNow.load() ? "at once (d3d9.vrFrameGenForeignPlainNow)" : "after 100 ms as the other menus (d3d9.vrFrameGenForeignPlainNow off)",
      "; 'VR: Stats fg_err' ends with panels_after= pa_pairs= pa_head_pairs= pa_other_pairs= pa_missing= pa_gpu_ms= pa_gpu_ms_max= pa_frames= pa_head_frames= pa_other_frames="));
    // 08/12 (fgfsr4-0812): the frame gen with the temporal upscaler, the vignette after the generator, the game step's wide band
    vrFrameGenSetTemporalLens(config.getOption<bool>("d3d9.vrFrameGenTemporalLens", true));
    vrComposeSetVignetteAfter(config.getOption<bool>("d3d9.vrFrameGenVignetteAfter", true));
    vrGameTimerSetLockWide(config.getOption<bool>("d3d9.vrFrameGenLockWide", true));
    Logger::info(str::format("VR: Frame Gen + FSR 4 (fgfsr4-0812): with the temporal upscaler (the external FSR 4 / FSR 3.1) ",
      vrFrameGenTemporalLens() ? "ON, each eye through its own lenses (d3d9.vrFrameGenTemporalLens)" : "held OFF while the external upscaler draws (d3d9.vrFrameGenTemporalLens off)",
      "; the vehicle / ride tunnel (vignette) ", vrComposeVignetteAfter() ? "drawn AFTER the generator: on the real eyes after the frame gen's copy, in the head overlay of each "
        "generated pair (d3d9.vrFrameGenVignetteAfter)" : "in the picture as before (moved with the world in a generated pair; d3d9.vrFrameGenVignetteAfter off)",
      "; the game step locked to the display step within ", vrGameTimerLockWide() ? "0.3x-4x of the measured interval (MODWVR's other band, d3d9.vrFrameGenLockWide)"
        : "0.6x-1.6x (d3d9.vrFrameGenLockWide off)", "; line 'VR: Stats fgfsr4' every 5 s"));
    // 08/12 (fgmath0812)
    g_fgBusyHold = config.getOption<bool>("d3d9.vrFrameGenBusyHold", true);
    g_fgMenuReturnClean = config.getOption<bool>("d3d9.vrFrameGenMenuReturnClean", true);
    g_fgMenuReturnMs = std::clamp(config.getOption<int32_t>("d3d9.vrFrameGenMenuReturnMs", 600), 150, 5000);
    Logger::info(str::format("VR: Frame Gen math (fgmath0812): last pair still on the GPU ",
      g_fgBusyHold.load() ? "refused BEFORE taking a picture, the pair before held (d3d9.vrFrameGenBusyHold)" : "refused after taking a picture (as before: the real frame again, a step back; d3d9.vrFrameGenBusyHold off)",
      "; back from a menu ", g_fgMenuReturnClean.load() ? str::format("CLEAN (d3d9.vrFrameGenMenuReturnClean): no menu panel / laser in the eyes for 150 ms (3 s at most), ",
        g_fgMenuReturnMs.load(), " ms after the close (d3d9.vrFrameGenMenuReturnMs), the camera history and older captures forgotten")
        : std::string("as before (0.15 s; d3d9.vrFrameGenMenuReturnClean off)"), "; line 'VR: Stats fg_err' (prediction error of the generated pairs)"));
    // 07/12 (fgveic0712)
    g_fgHoldEarly = config.getOption<bool>("d3d9.vrFrameGenHoldEarly", false);   // 08/12 (fg0812): default False (as 7f98b3b15f0f)
    g_fgLateForward = config.getOption<bool>("d3d9.vrFrameGenLateForward", false);   // 08/12 (fg0812): default False (as 7f98b3b15f0f)
    g_fgLateForwardVeh = config.getOption<bool>("d3d9.vrFrameGenLateForwardVehicles", true);   // 07/12 (fgveic0712c)
    g_fgFillLateForward = config.getOption<bool>("d3d9.vrFrameGenFillLateForward", true);   // 09/12 (fillate0912)
    // 09/12 (fgmath0912)
    g_fgFillPlanModwvr = config.getOption<bool>("d3d9.vrFrameGenFillPlanModwvr", true);
    g_fgFillSlotWait = config.getOption<bool>("d3d9.vrFrameGenFillSlotWait", true);
    g_fgFillMotion = config.getOption<bool>("d3d9.vrFrameGenFillMotion", true);
    g_fgBakedRefuse = config.getOption<bool>("d3d9.vrFrameGenBakedPanelRefuse", true);
    vrComposeSetForeignIsMenu(g_fgBakedRefuse.load());
    Logger::info(str::format("VR: Frame Gen fill (fgmath0912): d3d9.vrFrameGenFillPlanModwvr ", g_fgFillPlanModwvr.load() ? "ON" : "off",
      " (MODWVR's plan 0x10846ce0: first slot with now + p85 <= slot start + 0.6P - 2 ms, up to 16, >= last label + P/2, the planner sleeps when pushed)",
      "; d3d9.vrFrameGenFillSlotWait ", g_fgFillSlotWait.load() ? "ON" : "off", " (the slot waits up to 0.75P for its own real frame, 0x108478a8)",
      "; d3d9.vrFrameGenFillMotion ", g_fgFillMotion.load() ? "ON" : "off", " (0x10897d90: ratio capped 4.0, move < 64 units and turn < 0.15 rad or the head alone, misc.x to 4.0)",
      "; d3d9.vrFrameGenBakedPanelRefuse ", g_fgBakedRefuse.load() ? "ON" : "off", " (no pair from a picture with a menu drawn in; F10 a menu; history forgotten when the frame gen comes back)",
      "; d3d9.vrFrameGenFillFullGrid: see 'VR: Frame Gen (fgmath0912)'; 'VR: Stats fg_fill' mw_* slot_wait_* mwm_* baked_* fill_full_grid="));
    Logger::info(str::format("VR: Frame Gen fill (fillate0912): a real frame shown after its slot generated forward to this slot (MODWVR's fill: a real frame only in its own slot) ",
      g_fgFillLateForward.load() ? "ON" : "off (shown as it is)", " (d3d9.vrFrameGenFillLateForward); 'VR: Stats fg_fill' late_fwd= late_fwd_fail="));
    Logger::info(str::format("VR: Frame Gen half rate: in a vehicle (car 1st / 3rd person, aircraft) a real frame shown after its time generated forward to the slot ",
      g_fgLateForward.load() ? "(d3d9.vrFrameGenLateForward is ON: everywhere)" : g_fgLateForwardVeh.load() ? "ON" : "off (shown as it is, the world back behind the generated one before)",
      " (d3d9.vrFrameGenLateForwardVehicles); not generated: the generated pair before again; 'VR: Stats fg' veh_late*, 'VR: Stats fg_motion' veh_cam_back*"));
    g_fgReadyShare = std::clamp(config.getOption<float>("d3d9.vrFrameGenReadyShare", 0.9f), 0.5f, 1.0f);
    Logger::info(str::format("VR: Frame Gen half rate pacing: a real frame drawn for a later slot held to it ", g_fgHoldEarly.load() ? "ON" : "off (shown early, as before)",
      " (d3d9.vrFrameGenHoldEarly; the game draws for the depth ", g_fgReadyShare.load(), " of the last 36 frames were ready by, d3d9.vrFrameGenReadyShare);"
      " a real frame shown after its time generated forward to the slot ", g_fgLateForward.load() ? "ON" : "off (shown as it is)",
      " (d3d9.vrFrameGenLateForward); 'VR: Stats fg' held_early / late_forward / ready_*, 'VR: Stats fg_motion'"));
    vrFrameGenSetFollow(config.getOption<bool>("d3d9.vrFrameGenFollowVehicle", true), config.getOption<float>("d3d9.vrFrameGenFollowScale", 1.0f));
    Logger::info(str::format("VR: Frame Gen with another mod's menu (New Vegas Drivables' F10 panel): ", g_fgForeignHold.load()
      ? "HELD (d3d9.vrFrameGenForeignMenuHold): no frame generated while the panel is up, the last real frame again (as the Pip-Boy, the loads); "
        "the panel has no depth of its own, generated frames moved it as the world behind it"
      : "generated as before (d3d9.vrFrameGenForeignMenuHold off)", "; 'VR: Frame Gen: ... closed after' lines at each panel close"));
    g_plainLabel = config.getOption<bool>("d3d9.vrOpenXrPlainDepthLabel", true);   // 06/12 round 5
    Logger::info(str::format("VR: OpenXR: plain path depth label ", g_plainLabel.load() ? "ON" : "off", " (d3d9.vrOpenXrPlainDepthLabel; with no SSW, no frame gen, "
      "the cadence lock off): each frame drawn for the slot 90 % of the last frames were ready by, a frame ready earlier waits for that slot; 'VR: Stats plain'"));
    // 10/12 (latencia1012)
    g_latTrace         = config.getOption<bool>("d3d9.vrLatencyTrace", true);
    g_plainTimeLabel   = config.getOption<bool>("d3d9.vrPlainTimeLabel", false);
    g_plainEarly       = config.getOption<bool>("d3d9.vrPlainEarlySubmit", false);
    g_plainEarlySlackMs = std::clamp(config.getOption<float>("d3d9.vrPlainEarlySubmitSlackMs", -1.0f), -1.0f, 12.0f);
    g_plainTimeGuardMs = std::clamp(config.getOption<float>("d3d9.vrPlainTimeLabelGuardMs", 1.0f), 0.0f, 10.0f);
    Logger::info(str::format("VR: OpenXR latency (latencia1012): trace ", g_latTrace.load() ? "ON" : "off", " (d3d9.vrLatencyTrace; measurement only: each shown frame's ",
      "take -> submit -> GPU done -> seen -> shown on one clock, 'VR: Stats latency'); plain time label ", (g_plainTimeLabel.load() || g_plainEarly.load()) ? "ON" : "off",
      " (d3d9.vrPlainTimeLabel: the slot from the take's offset + the 90th percentile of take -> done in ms + ", g_plainTimeGuardMs.load(),
      " ms guard, d3d9.vrPlainTimeLabelGuardMs; 1..8 slots; off = the whole-slot depth 1..4); early submit ", g_plainEarly.load() ? "ON" : "off",
      " (d3d9.vrPlainEarlySubmit: a frame whose label slot came goes to the runtime while still on the GPU, the copy waits for it there; label with ",
      g_plainEarlySlackMs.load() < 0.0f ? std::string("MODWVR's 0.6 period - 2 ms") : str::format(g_plainEarlySlackMs.load(), " ms"),
      " of slack, d3d9.vrPlainEarlySubmitSlackMs; needs the own queue; only the plain path)"));
    // 10/12 (mwpace1012): MODWVR's pacing (vr_modwvr_pacing.h)
    vrModwvrPacingConfigure(config.getOption<bool>("d3d9.vrModwvrPacing", false), config.getOption<bool>("d3d9.vrModwvrPacingGameWait", true),
      config.getOption<float>("d3d9.vrModwvrPacingMaxWaitMs", 100.0f), config.getOption<float>("d3d9.vrModwvrPacingGameWaitMs", 50.0f),
      config.getOption<float>("d3d9.vrModwvrPacingHostWaitMs", 0.0f), config.getOption<bool>("d3d9.vrModwvrHudQuad", false));
    // 11/12 (mwpace1012b): HostWaitMs now 0 by default (the CPU wait for this frame's host output in the slot made game -> host -> submit ->
    // next wait run in series: log 0069-tudoigual, 31 fps); the host's output waited for on the GPU instead (g_mwHostGpu)
    g_mwHostGpu = config.getOption<bool>("d3d9.vrModwvrPacingHostGpu", true);
    if (vrModwvrPacingOn())
      Logger::info(str::format("VR: modwvrpace host (mwpace1012b): ", g_mwHostGpu.load()
        ? "d3d9.vrModwvrPacingHostGpu True: the newest frame with its game part posted, the copy waits for the host's OUT on the GPU (MODWVR 0x10874d10)"
        : "d3d9.vrModwvrPacingHostGpu False: only a host frame already done, with its own pose (else the last frame again)",
        "; CPU wait for the host in the slot ", vrModwvrPacingHostWaitMs(), " ms (d3d9.vrModwvrPacingHostWaitMs)"));
    // 11/12 (hudquad1012): the head-locked HUD as an OpenXR quad layer of its own (MODWVR's), see g_hudQuadKey
    g_hudQuadKey      = config.getOption<bool>("d3d9.vrModwvrHudQuad", false);
    g_hudQuadRefused  = false;
    g_hudQuadWidth    = std::clamp(config.getOption<float>("d3d9.vrModwvrHudQuadWidth", 0.85f), 0.1f, 5.0f);
    g_hudQuadDistance = std::clamp(config.getOption<float>("d3d9.vrModwvrHudQuadDistance", 2.0f), 0.2f, 20.0f);
    g_hudQuadOffsetY  = std::clamp(config.getOption<float>("d3d9.vrModwvrHudQuadOffsetY", -0.397f), -5.0f, 5.0f);
    g_hudQuadUpperRaise = std::clamp(config.getOption<float>("d3d9.vrModwvrHudQuadUpperRaise", 0.15f), 0.0f, 1.0f);
    g_hudQuadEvery    = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrModwvrHudQuadEvery", 4), 1, 60));
    Logger::info(str::format("VR: HUD quad (hudquad1012): ", g_hudQuadKey.load()
      ? str::format("ON (d3d9.vrModwvrHudQuad): the head-locked HUD as an OpenXR quad layer of its own, as MODWVR's (VIEW space, source alpha + "
          "unpremultiplied, identity turn), NOT drawn into the eyes; ", g_hudQuadWidth.load(), " m wide (d3d9.vrModwvrHudQuadWidth) at ",
          g_hudQuadDistance.load(), " m (d3d9.vrModwvrHudQuadDistance), its bottom ", g_hudQuadOffsetY.load(), " m from the eyes' height ",
          "(d3d9.vrModwvrHudQuadOffsetY); upper half ", g_hudQuadUpperRaise.load() > 0.0f ? str::format("its own quad raised by ", g_hudQuadUpperRaise.load(),
          " of its height") : std::string("not split"), " (d3d9.vrModwvrHudQuadUpperRaise, 0 = one quad); a new picture every ", g_hudQuadEvery.load(),
          " game frames (d3d9.vrModwvrHudQuadEvery); the Pip-Boy, wrist and other panels as before; refused by the runtime = back into the eyes; "
          "line 'VR: Stats hudquad' every 5 s")
      : std::string("off (d3d9.vrModwvrHudQuad: the HUD drawn into the eyes as before)")));
    g_fgHalfWait = std::clamp(config.getOption<float>("d3d9.vrOpenXrFrameGenHalfWait", 0.5f), 0.0f, 0.8f);
    Logger::info(str::format("VR: OpenXR Frame Gen half rate ", g_fgHalf.load() ? "ON" : "off", " (d3d9.vrOpenXrFrameGenHalf; acts only while the frame gen is on and "
      "SSW is not): the game every other slot, drawn for its next one, a generated frame always between; a real frame waited for up to ",
      g_fgHalfWait.load(), " of the display period (d3d9.vrOpenXrFrameGenHalfWait), then generated; lines 'VR: Stats fg' and 'VR: Event fg_switch'"));

    // 05/12 round 6 (user: VD's SSW showed delayed pictures and artifacts; Qualcomm: VD's SSW extrapolates from the last two REAL frames
    // when no new frame is received, so a resubmitted picture is a "new frame" with zero motion): d3d9.vrOpenXrSswCompatible (False) =
    // while SSW is on, the game's next real frame waited for up to 0.95 of the SSW period before the last one is shown again
    if (config.getOption<bool>("d3d9.vrOpenXrSswCompatible", false))
      vrOpenXrSetSswCompatible(true);   // (05/12 round 6b: the VR menu's row can change it live; vr_options.ini SswCompatible wins when set)
    // 02/12: d3d9.vrOpenXrOwnQueue (False): a second queue of the graphics family asked for before DXVK makes its device (the fill thread's
    // own, with the timeline semaphores). False = 799dbba492bb's path exactly (DXVK's queue, locked; no semaphores)
    m->ownQueueWanted = config.getOption<bool>("d3d9.vrOpenXrOwnQueue", false);
    dxvkVrRequestExtraQueue(m->ownQueueWanted);
    Logger::info(str::format("VR: OpenXR: own queue for the fill thread ", m->ownQueueWanted ? "WANTED" : "off", " (d3d9.vrOpenXrOwnQueue)"));
    Logger::info(str::format("VR: OpenXR backend (stage X1): runtime manifest ", m->configRuntime.empty() ? std::string("found by itself") : m->configRuntime,
      " (d3d9.vrOpenXrRuntime), fill wait ", m->fillWait, " of the period (d3d9.vrOpenXrFillWait)"));
  }


  VrOpenXrBackend::~VrOpenXrBackend() {
    vrGameTimerSetPlanner(nullptr);   // 08/12 (fgveicmont0812)
    vrGameTimerSetPlainPlanner(nullptr);   // 10/12 (tempo1012)
    Impl::s_plan = nullptr;
    endSession();

    if (m->instance && m->xrDestroyInstance && !m->exitEnded)
      m->xrOk(m->xrDestroyInstance(m->instance), "xrDestroyInstance");

    m->instance = XR_NULL_HANDLE;
    // (the runtime's DLL stays loaded: its threads may still be ending)
  }


  const char* VrOpenXrBackend::name() const {
    return "OpenXR";
  }


  VrVulkanRequirements VrOpenXrBackend::queryVulkanRequirements() {
    VrVulkanRequirements req;

    if (!m->initialize())
      return req;

    uint32_t n = 0;
    m->xrOk(m->xrGetVulkanInstanceExtensionsKHR(m->instance, m->system, 0, &n, nullptr), "xrGetVulkanInstanceExtensionsKHR");
    std::string buffer(n, '\0');

    if (n && m->xrOk(m->xrGetVulkanInstanceExtensionsKHR(m->instance, m->system, n, &n, buffer.data()), "xrGetVulkanInstanceExtensionsKHR"))
      req.instanceExtensions = splitSpaces(buffer);

    std::string list;
    for (const auto& e : req.instanceExtensions)
      list += (list.empty() ? "" : ", ") + e;

    Logger::info(str::format("VR: OpenXR: Vulkan instance extensions the runtime needs: ", list));
    return req;
  }


  std::vector<std::string> VrOpenXrBackend::queryDeviceExtensions(VkPhysicalDevice physicalDevice) {
    if (!m->initOk)
      return { };

    uint32_t n = 0;
    m->xrOk(m->xrGetVulkanDeviceExtensionsKHR(m->instance, m->system, 0, &n, nullptr), "xrGetVulkanDeviceExtensionsKHR");
    std::string buffer(n, '\0');
    std::vector<std::string> result;

    if (n && m->xrOk(m->xrGetVulkanDeviceExtensionsKHR(m->instance, m->system, n, &n, buffer.data()), "xrGetVulkanDeviceExtensionsKHR"))
      result = splitSpaces(buffer);

    std::string list;
    for (const auto& e : result)
      list += (list.empty() ? "" : ", ") + e;

    Logger::info(str::format("VR: OpenXR: Vulkan device extensions the runtime needs: ", list));
    return result;
  }


  VkPhysicalDevice VrOpenXrBackend::selectPhysicalDevice(VkInstance instance) {
    if (!m->initOk)
      return VK_NULL_HANDLE;

    VkPhysicalDevice device = VK_NULL_HANDLE;
    m->xrOk(m->xrGetVulkanGraphicsDeviceKHR(m->instance, m->system, instance, &device), "xrGetVulkanGraphicsDeviceKHR");
    return device;
  }


  bool VrOpenXrBackend::beginSession(const VrGraphicsBinding& binding) {
    if (!m->initialize())
      return false;

    m->binding = binding;

    if (!binding.lockQueue || !binding.unlockQueue) {
      Logger::err("VR: OpenXR: the DXVK queue's lock is not available, the fill thread cannot run");
      return false;
    }

    if (!m->loadVulkan()) {
      Logger::err("VR: OpenXR: Vulkan functions or the copy's command buffers unavailable");
      return false;
    }

    vrFrameDiagInit(binding.getInstanceProcAddr, binding.instance, binding.physicalDevice, binding.device, binding.queueFamilyIndex);   // 08/12 (framediag0812)
    vrYawWarpVkInit(binding.getInstanceProcAddr, binding.instance, binding.physicalDevice, binding.device);   // 10/12 (yawwarp1012)

    XrGraphicsRequirementsVulkanKHR_ gr = { XrStructureType(XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR), nullptr, 0, 0 };
    if (m->xrOk(m->xrGetVulkanGraphicsRequirementsKHR(m->instance, m->system, &gr), "xrGetVulkanGraphicsRequirementsKHR"))
      Logger::info(str::format("VR: OpenXR: Vulkan API ", XR_VERSION_MAJOR(gr.minApiVersionSupported), ".", XR_VERSION_MINOR(gr.minApiVersionSupported),
        " to ", XR_VERSION_MAJOR(gr.maxApiVersionSupported), ".", XR_VERSION_MINOR(gr.maxApiVersionSupported), " supported"));

    VkPhysicalDevice wanted = selectPhysicalDevice(binding.instance);
    if (wanted && wanted != binding.physicalDevice)
      Logger::warn("VR: OpenXR: the runtime wants another GPU than DXVK's (the session may fail)");

    XrGraphicsBindingVulkanKHR_ gb = { XrStructureType(XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR), nullptr,
      binding.instance, binding.physicalDevice, binding.device, binding.queueFamilyIndex, m->ownQueue ? m->ownQueueIndex : binding.queueIndex };
    // 02/12 (10d3 GPU hang): with the own queue the RUNTIME must get it too (it submits at xrBeginFrame / xrEndFrame / swapchain calls);
    // 10d3 gave it DXVK's queue index 0 while the fill thread no longer held DXVK's lock: two threads submitting to one VkQueue unsynchronised

    XrSessionCreateInfo create = { XR_TYPE_SESSION_CREATE_INFO };
    create.next = &gb;
    create.systemId = m->system;

    if (!m->xrOk(m->xrCreateSession(m->instance, &create, &m->session), "xrCreateSession"))
      return false;

    Logger::info(str::format("VR: OpenXR: session created on DXVK's Vulkan device (queue family ", binding.queueFamilyIndex, ", index ", binding.queueIndex, ")"));

    XrReferenceSpaceCreateInfo space = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    space.poseInReferenceSpace.orientation.w = 1.0f;
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    bool stageOk = m->xrOk(m->xrCreateReferenceSpace(m->session, &space, &m->stage), "xrCreateReferenceSpace (STAGE)");

    if (!stageOk) {
      // (as standing in OpenVR: the floor; LOCAL only if the runtime has no stage)
      space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
      m->xrOk(m->xrCreateReferenceSpace(m->session, &space, &m->stage), "xrCreateReferenceSpace (LOCAL)");
    }

    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    m->xrOk(m->xrCreateReferenceSpace(m->session, &space, &m->view), "xrCreateReferenceSpace (VIEW)");
    Logger::info(str::format("VR: OpenXR: tracking space ", stageOk ? "STAGE (the floor, as OpenComposite's standing space)" : "LOCAL (no STAGE!)"));

    m->actionsReady = m->createActions();
    if (!m->actionsReady)
      Logger::err("VR: OpenXR: the controller actions could not be set up: no controller input");

    m->createHandTrackers();

    if (m->hasRefreshRate) {
      uint32_t n = 0;
      float rates[16] = { };
      float current = 0.0f;
      if (m->xrOk(m->xrEnumerateDisplayRefreshRatesFB(m->session, 16, &n, rates), "xrEnumerateDisplayRefreshRatesFB")) {
        std::string list;
        for (uint32_t i = 0; i < n; i++)
          list += str::format(i ? ", " : "", rates[i]);
        m->xrOk(m->xrGetDisplayRefreshRateFB(m->session, &current), "xrGetDisplayRefreshRateFB");
        Logger::info(str::format("VR: OpenXR: display refresh rates ", list, " Hz; now ", current, " Hz (the rate is left as Virtual Desktop sets it)"));
      }
    }

    m->stop = false;
    m->state = uint32_t(VrSessionState::Ready);
    m->fillThread = std::thread([this] { m->fillLoop(); });
    return true;
  }


  void VrOpenXrBackend::endSession() {
    if (m->fillThread.joinable()) {
      m->stop = true;
      m->slotCv.notify_all();
      m->frameCv.notify_all();
      m->fillThread.join();
    }

    // 08/12 (fgmodwvr0812): the done-time thread (it waits on semaphore A: ended before it is destroyed)
    if (m->doneThread.joinable()) {
      m->doneStop = true;
      m->doneCv.notify_all();
      m->doneThread.join();
      m->doneStop = false;
      m->donePending.clear();
    }

    m->running = false;
    m->state = uint32_t(VrSessionState::Idle);

    if (!m->session)
      return;

    if (m->binding.lockQueue) {
      m->binding.lockQueue();
      m->destroySwapchains();

      if (m->vkReady) {
        m->vk.queueWaitIdle(m->binding.queue);
        m->destroyRing();

        for (uint32_t i = 0; i < CmdCount; i++) {
          if (m->fences[i])
            m->vk.destroyFence(m->binding.device, m->fences[i], nullptr);
          m->fences[i] = VK_NULL_HANDLE;
        }

        for (int i = 0; i < 1000 && !m->counterAtLeast(m->semB, m->valueB); i++)
          Sleep(1);

        vrFrameDiagShutdown();   // 08/12 (framediag0812): after the fill thread's GPU work

        for (uint32_t i = 0; i < CmdCount; i++) {
          if (m->fencesB[i])
            m->vk.destroyFence(m->binding.device, m->fencesB[i], nullptr);
          m->fencesB[i] = VK_NULL_HANDLE;
        }

        if (m->poolB)
          m->vk.destroyCommandPool(m->binding.device, m->poolB, nullptr);
        m->poolB = VK_NULL_HANDLE;

        if (m->queries && m->destroyQueryPool)
          m->destroyQueryPool(m->binding.device, m->queries, nullptr);
        m->queries = VK_NULL_HANDLE;

        for (VkSemaphore* sem : { &m->semA, &m->semB }) {
          if (*sem && m->destroySemaphore)
            m->destroySemaphore(m->binding.device, *sem, nullptr);
          *sem = VK_NULL_HANDLE;
        }

        if (m->pool)
          m->vk.destroyCommandPool(m->binding.device, m->pool, nullptr);
        m->pool = VK_NULL_HANDLE;
        m->vkReady = false;
      }

      m->xrOk(m->xrDestroySession(m->session), "xrDestroySession");
      m->binding.unlockQueue();
    } else {
      m->xrOk(m->xrDestroySession(m->session), "xrDestroySession");
    }

    m->session = XR_NULL_HANDLE;
    m->stage = m->view = XR_NULL_HANDLE;
    m->gripSpace[0] = m->gripSpace[1] = m->aimSpace[0] = m->aimSpace[1] = XR_NULL_HANDLE;
    m->actionsReady = false;
    // 02/12: the hand trackers went with the session (its children)
    m->hands[0].tracker = m->hands[1].tracker = XR_NULL_HANDLE;
    m->handReady = false;
    vrSetTrackedFingerBones(VrHand::Left, 0.0f, nullptr, VrFingerCurls());
    vrSetTrackedFingerBones(VrHand::Right, 0.0f, nullptr, VrFingerCurls());
    Logger::info("VR: OpenXR: session ended");
  }


  void VrOpenXrBackend::endForExit() {
    if (m->exitEnded.exchange(true))
      return;

    auto began = std::chrono::steady_clock::now();
    endSession();

    if (m->instance && m->xrDestroyInstance)
      m->xrOk(m->xrDestroyInstance(m->instance), "xrDestroyInstance");

    m->instance = XR_NULL_HANDLE;
    Logger::info(str::format("VR: Exit: the OpenXR session and instance ended in ",
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(), " ms"));
  }


  VrSessionState VrOpenXrBackend::sessionState() const {
    return VrSessionState(m->state.load());
  }


  VrExtent VrOpenXrBackend::recommendedEyeExtent() const {
    if (!m->initialize() || m->exitEnded)
      return VrExtent();

    return m->recommended;
  }


  VrFrameTiming VrOpenXrBackend::waitFrame() {
    VrFrameTiming timing;
    timing.predictedPeriod = m->slotPeriod > 0 ? m->slotPeriod : 11111111;

    if (m->exitEnded || !m->session)
      return timing;

    if (!m->running) {
      // (not begun yet, or stopped: the game is not paced by the headset meanwhile, so it is slowed here)
      Sleep(10);
      return timing;
    }

    LARGE_INTEGER began = qpcNow();
    std::unique_lock<std::mutex> lock(m->slotMutex);
    bool blocked = m->slotSeq == m->gameSlotSeq;

    // Faster than the headset (the last slot taken already): until the fill thread's next slot. A slot not taken yet: at once.
    if (blocked)
      m->slotCv.wait_for(lock, std::chrono::milliseconds(100), [this] { return m->slotSeq != m->gameSlotSeq || m->stop || !m->running; });

    if (m->slotSeq == m->gameSlotSeq)
      return timing;

    m->gameSlotSeq = m->slotSeq;
    m->gameSlotNow.store(m->slotSeq, std::memory_order_relaxed);   // 06/12 (SSW one ahead)
    XrDuration period = m->slotPeriod > 0 ? m->slotPeriod : 11111111;
    double late = qpcMs(m->slotQpc, qpcNow());
    int64_t skipped = std::max<int64_t>(0, int64_t(late / (double(period) * 1e-6)));
    m->gameTakeSlotQpc = m->slotQpc;              // 10/12 (latencia1012)
    m->gameTakePeriodMs = double(period) * 1e-6;
    m->gameOldLabel = 0;

    timing.shouldRender         = m->slotRender;
    timing.paced                = true;
    timing.predictedPeriod      = period;
    // 02/12: without the fill wait the frame is taken at the first slot whose wait returns after its submission: the game's own frame time
    // (waitFrame -> submitFrame, averaged) after the slot it began in (the X2 log: 300 of 310 frames shown a slot or more late with +1)
    m->gameDepth = 0;   // 06/12 round 5 (set again below on the plain path's depth label)
    m->gamePredMs = 0.0;   // 08/12 (fgmodwvr0812: set again below in the fill mode)
    int    noFgHow = 0;        // 10/12 (tempo1012): the plain plan's label 1 kept, 2 raised, 3 cut
    int    planHow = 0;        // 08/12 (fgveicmont0812): 1 the timer's plan kept, 2 raised, 3 cut, 4 none made
    double planOffMs = 0.0;
    // 09/12 (fgmath0912): MODWVR's plan made at this take (no plan at the time update) and its sleep
    VrOpenXrBackend::Impl::MwPlan mwPlanMade;
    LARGE_INTEGER mwSleepBase = { };
    double mwSleepTo = 0.0;
    bool mwRaised = false;
    // 06/12 (SSW one ahead): a frame begun in this slot is shown in the next one: drawn for its display time
    // (06/12 round 3: also our frame gen at half rate: the game's slots are every other one, period = two display periods)
    if (vrModwvrPacingOn()) {
      // 10/12 (mwpace1012, d3d9.vrModwvrPacing): MODWVR's label: the predictedDisplayTime of the wait this slot came from (his poll 0x1087e5c0
      // hands the game the frame state of the xrWaitFrame just returned; his xrEndFrame 0x10862d40 submits that same time), no depth, never
      // held; the plan made at the time update (d3d9.vrLockFrameTimeNoFg) is that same slot when the game waited for it after its hand-over
      m->gameDepth = 0;
      timing.predictedDisplayTime = m->slotDisplay;

      if (m->planFresh && m->planPlain && m->planNs > 0)
        noFgHow = XrTime(m->planNs) == m->slotDisplay ? 1 : XrTime(m->planNs) < m->slotDisplay ? 2 : 3;
    } else if ((m->ssw && g_sswCompatible.load(std::memory_order_relaxed) && g_sswOneAhead.load(std::memory_order_relaxed)) || m->fgHalfNow.load(std::memory_order_relaxed)) {
      // (06/12 round 2: two slots ahead while the frames are shown two slots after their begin, d3d9.vrOpenXrSswDepthLabel)
      const XrDuration depth = g_sswDepthLabel.load(std::memory_order_relaxed) ? XrDuration(m->sswDepth.load(std::memory_order_relaxed)) : 1;
      timing.predictedDisplayTime = m->slotDisplay + depth * period;
    } else if (m->fillNow.load(std::memory_order_relaxed)) {
      // 08/12 (fgmodwvr0812, d3d9.vrFrameGenModwvr): drawn for the slot the 85th percentile of the last 48 frames were ready by (the fill
      // thread holds a frame done earlier to it; the slots before it generated)
      // (the time-based label: the frame's take 'late' ms into its slot + the 85th percentile of the last 48 times to done, rounded up to
      //  the next slot's start; the slot depth's percentile when no times are known yet)
      const int32_t us = m->fillWorkUs.load(std::memory_order_relaxed);
      const double P = double(period) * 1e-6;
      // (08/12 fgfix0812, d3d9.vrFrameGenFillPlan16: up to 16 as MODWVR's 0x10846ce0; 4 before)
      const uint32_t dMax = g_fgFillPlan16.load(std::memory_order_relaxed) ? 16u : 4u;
      uint32_t d = std::clamp<uint32_t>(m->fillDepth.load(std::memory_order_relaxed), 1u, dMax);
      m->gamePredMs = 0.0;
      m->gameLateMs = late;   // 08/12 (ghost0812)

      if (us > 0 && P > 1.0) {
        const double want = std::ceil((late + double(us) * 1e-3) / P);
        d = uint32_t(std::clamp(want, 1.0, double(dMax)));
        m->gamePredMs = late + double(us) * 1e-3;

        if (want > double(dMax))
          m->fillLabelCap.fetch_add(1, std::memory_order_relaxed);
      }

      // 09/12 (fgmath0912, d3d9.vrFrameGenFillPlanModwvr): MODWVR's label: the one planned at the time update as it is (only raised to the
      // slot in progress if a slot passed meanwhile: never drawn for a time already shown; no cut at 16); no plan made: his plan here (his
      // 'planned at the Present'), 'now' = this take, the planner's sleep after the slot lock is let go
      if (g_fgFillPlanModwvr.load(std::memory_order_relaxed) && P > 1.0) {
        int64_t dm = 0;

        if (m->planFresh && m->planNs > 0) {
          dm = std::llround(double(int64_t(m->planNs - m->slotDisplay)) / double(period));
          planHow = 1;

          if (dm < 0) {
            dm = 0;
            planHow = 2;
            mwRaised = true;
          }
        } else {
          mwPlanMade = m->modwvrPlan(late + (us > 0 ? double(us) * 1e-3 : P), late, period);
          dm = mwPlanMade.k;

          if (g_fgPlanAtTimer.load(std::memory_order_relaxed) && g_fgLockFrameTime.load(std::memory_order_relaxed))
            planHow = 4;

          if (mwPlanMade.pushed) {
            mwSleepBase = m->slotQpc;
            mwSleepTo = mwPlanMade.sleepToMs;
          }
        }

        m->gameDepth = uint32_t(std::max<int64_t>(dm, 1));
        timing.predictedDisplayTime = m->slotDisplay + XrDuration(dm) * period;
        m->mwLastLabel = timing.predictedDisplayTime;
        m->gamePredMs = late + (us > 0 ? double(us) * 1e-3 : 0.0);
      } else {
      // 08/12 (fgveicmont0812, d3d9.vrFrameGenPlanAtTimer): the label planned at this frame's time update (the step its world moved by
      // was taken from it): kept, within 1..dMax slots after the slot taken (outside: raised / cut, counted)
      if (m->planFresh && m->planNs > 0 && P > 1.0) {
        const double dp = double(int64_t(m->planNs - m->slotDisplay)) / double(period);
        const int64_t dr = std::llround(dp);
        const int64_t dc = std::clamp<int64_t>(dr, 1, int64_t(dMax));
        planHow = dr < 1 ? 2 : dr > int64_t(dMax) ? 3 : 1;
        planOffMs = std::fabs(dp - double(dc)) * P;
        d = uint32_t(dc);
      } else if (g_fgPlanAtTimer.load(std::memory_order_relaxed) && g_fgLockFrameTime.load(std::memory_order_relaxed)) {
        planHow = 4;
      }

      m->gameDepth = d;
      timing.predictedDisplayTime = m->slotDisplay + XrDuration(d) * period;
      }   // (09/12 fgmath0912: the label before, d3d9.vrFrameGenFillPlanModwvr off)
    } else if (m->plainNow.load(std::memory_order_relaxed)) {
      // 06/12 round 5: the plain path's depth label (the slot the frames are ready by), the fill thread holds it to that slot
      const uint32_t d = m->plainDepth.load(std::memory_order_relaxed);
      m->gameDepth = d;
      m->gameOldLabel = d;   // 10/12 (latencia1012)
      timing.predictedDisplayTime = m->slotDisplay + XrDuration(d) * period;

      // 10/12 (latencia1012, d3d9.vrPlainTimeLabel / vrPlainEarlySubmit): the label from this take's own offset in its slot + the 90th
      // percentile of the measured take -> done times (+ the guard; with the early submit - the slack), 1..8 slots
      const bool timeLabel = g_plainTimeLabel.load(std::memory_order_relaxed) || g_plainEarly.load(std::memory_order_relaxed);
      const int32_t p90Us = m->plainDoneP90Us.load(std::memory_order_relaxed);

      if (timeLabel && p90Us > 0 && period > 0) {
        const double P = double(period) * 1e-6;
        const int64_t dt = std::clamp<int64_t>(int64_t(std::ceil((late + double(p90Us) * 1e-3 + m->plainLabelAdjMs(P)) / P)), 1, 8);
        m->gameDepth = uint32_t(dt);
        timing.predictedDisplayTime = m->slotDisplay + XrDuration(dt) * period;
      }

      // 10/12 (tempo1012, d3d9.vrLockFrameTimeNoFg): the label planned at this frame's time update (its world already moved to it) kept,
      // 1..5 slots after the slot taken (under 1: raised, the world a slot ahead of its display; over 5: cut; both counted in
      // 'VR: Stats timelock'); the fill thread holds the frame to it as to the depth label
      // (10/12 latencia1012: 1..8 with the time label: the host's FSR 4 frames need 5-6)
      if (m->planFresh && m->planPlain && m->planNs > 0 && period > 0) {
        const int64_t dMax = timeLabel && p90Us > 0 ? 8 : 5;
        const int64_t dp = std::llround(double(int64_t(m->planNs - m->slotDisplay)) / double(period));
        const int64_t dc = std::clamp<int64_t>(dp, 1, dMax);
        noFgHow = dp < 1 ? 2 : dp > dMax ? 3 : 1;
        m->gameDepth = uint32_t(dc);
        timing.predictedDisplayTime = m->slotDisplay + XrDuration(dc) * period;
      }
    } else if (m->fillWait > 0.0f) {
      timing.predictedDisplayTime = m->slotDisplay + skipped * period;
    } else {
      double P = double(period) * 1e-6;
      double work = m->gameWorkEma > 0.0 ? m->gameWorkEma : P;
      // (SSW: a frame done within the slot's wait is shown in the slot it began in: n may be 0)
      int64_t n = std::max<int64_t>(m->ssw ? 0 : 1, int64_t(std::ceil((late + work) / P)) + int64_t(std::llround(m->lateBias.load())));
      timing.predictedDisplayTime = m->slotDisplay + n * period;
    }

    double wtMs = 0.0, wtOldMs = 0.0;   // 08/12 (fgveicmont0812)
    bool   wtHave = false;
    // 08/12 (fgmodwvr0812, d3d9.vrFrameGenLockFrameTime; MODWVR's bLockFrameTime): the difference of the game's last two display times offered
    // to the game's next timer update (vr_game_timer.cpp: used when 0.6x..1.6x of the measured interval); only in the fill mode
    {
      const bool fill = m->fillNow.load(std::memory_order_relaxed);
      const XrTime label = timing.predictedDisplayTime;
      const int64_t step = fill && m->lastGameLabel && label > m->lastGameLabel ? int64_t(label - m->lastGameLabel) : 0;
      // 08/12 (fgveicmont0812): the world's step (used at this frame's time update, just before) against its display step; the old way's
      // (the step before) for the same frames
      uint64_t usedSeq = 0;
      const double usedMs = vrGameTimerLastUsedMs(usedSeq);
      if (fill && step > 0 && usedMs > 0.0 && usedSeq == m->wtSeq + 1 && m->lastGameLabel2 && m->lastGameLabel > m->lastGameLabel2) {
        wtMs = double(step) * 1e-6 - usedMs;
        wtOldMs = double(step - int64_t(m->lastGameLabel - m->lastGameLabel2)) * 1e-6;
        wtHave = true;
      }
      m->wtSeq = usedSeq;
      m->lastGameLabel2 = fill ? m->lastGameLabel : 0;

      m->lastGameLabel = label;
      m->gameLabel.store(int64_t(label), std::memory_order_relaxed);
      vrGameTimerOfferDisplayStep(step, fill && g_fgLockFrameTime.load(std::memory_order_relaxed));

      // (the time from the update to this take, for the next plan; EMA of 1/8)
      const int64_t upd = vrGameTimerLastQpc();
      if ((fill || (g_lockNoFg.load(std::memory_order_relaxed) && m->plainNow.load(std::memory_order_relaxed))) && upd > 0) {   // (10/12 tempo1012: the plain plan too)
        LARGE_INTEGER u; u.QuadPart = upd;
        const double toTake = qpcMs(u, qpcNow()) - m->planSleptMs;   // (09/12 fgmath0912: the planner's own sleep left out)
        if (toTake >= 0.0 && toTake < 100.0)
          m->planToTakeMs = m->planToTakeMs > 0.0 ? m->planToTakeMs + (toTake - m->planToTakeMs) * 0.125 : toTake;
      }
      m->planFresh = false;
    }

    if (vrModwvrPacingOn())
      vrModwvrPacingTook(m->gameSlotSeq);   // 10/12 (mwpace1012)

    m->gameTook = qpcNow();
    lock.unlock();

    if (noFgHow)
      vrGameTimerNoteNoFgLabel(noFgHow);   // 10/12 (tempo1012)

    // 09/12 (fgmath0912): MODWVR's plan pushed the label: the planner (this game thread) sleeps, then the take is counted from after it
    // (his p85 samples start at the plan's 'now' after the sleep, 0x120751b0)
    if (mwPlanMade.k)
      m->noteMwPlan(mwPlanMade);

    if (mwSleepBase.QuadPart && m->modwvrPlanSleep(mwSleepBase, mwSleepTo) > 0.0) {
      std::lock_guard<std::mutex> again(m->slotMutex);
      m->gameTook = qpcNow();
    }

    // 06/12 (SSW one ahead): the fill thread, maybe waiting for a frame of an earlier slot, told that the game took a new one (the frame
    // lock taken first: no lost wake-up between its check and its wait)
    if (m->ssw || m->fgHalfNow.load(std::memory_order_relaxed)) {
      { std::lock_guard<std::mutex> frame(m->frameMutex); }
      m->frameCv.notify_all();
    }

    if (planHow || wtHave) {
      std::lock_guard<std::mutex> stats(m->statsMutex);
      if (mwRaised) m->stMwTakeRaised++;   // 09/12 (fgmath0912)
      if (planHow == 1) m->stPlanUsed++;
      else if (planHow == 2) m->stPlanRaised++;
      else if (planHow == 3) m->stPlanCut++;
      else if (planHow == 4) m->stPlanNone++;
      if (planHow >= 1 && planHow <= 3 && planOffMs > 0.05) { m->stPlanOff++; m->stPlanOffMs += planOffMs; }
      if (wtHave) {
        m->stWtN++;
        m->stWtSq += wtMs * wtMs;
        m->stWtMost = std::max(m->stWtMost, std::fabs(wtMs));
        m->stWtOldSq += wtOldMs * wtOldMs;
      }
    }

    if (blocked) {
      std::lock_guard<std::mutex> stats(m->statsMutex);
      m->stGameWaits++;
      m->stGameWaitMs += qpcMs(began, qpcNow());
    }

    return timing;
  }


  void VrOpenXrBackend::beginFrame() {
    // (the fill thread begins each slot itself)
  }


  // 06/12 round 14 (perf-0512): VD's SSW half rate on now (for the menu's estimate)
  std::atomic<bool> g_vrSswHalfRate { false };
  std::atomic<int32_t> g_vrSswDepthNow { 0 };   // 06/12 round 19 (perf-0512): VD's SSW depth now (0 none, 1, 2)

  int32_t vrOpenXrSswDepth() {
    return g_vrSswHalfRate.load() ? g_vrSswDepthNow.load() : 0;
  }

  bool vrOpenXrSswHalfRate() {
    return g_vrSswHalfRate.load();
  }


  // 07/12 (perf0712c; user: "pode fazer a opcao dos controles"): d3d9.vrOpenXrInputNoWait (default off), the VR menu's Movimento >
  // 'Controles: nao esperar o VD', vr_options.ini's InputNoWait. Proven 07/12: VDXR holds xrSyncActions until the fill thread's xrEndFrame
  // ends (73 of 73 slow syncs began in it, 20-30 ms); on, such a poll skips the sync and keeps the last one's buttons/sticks
  namespace {
    std::atomic<bool>    g_inputNoWait { false };
    std::atomic<int32_t> g_inputNoWaitSaid { -1 };
  }

  void vrSetOpenXrInputNoWait(bool on, const char* by) {
    g_inputNoWait.store(on);

    if (g_inputNoWaitSaid.exchange(on ? 1 : 0) != (on ? 1 : 0))
      Logger::info(str::format("VR: Input skip: ", on ? "ON" : "off", " (", by ? by : "?", "): ", on
        ? "a poll that finds the fill thread inside xrEndFrame does not call xrSyncActions and keeps the last sync's buttons/sticks/trigger/grip (one poll old, never two in a row); head and hand poses located fresh"
        : "every poll calls xrSyncActions (as before)"));
  }

  bool vrOpenXrInputNoWait() {
    return g_inputNoWait.load();
  }


  VrInputState VrOpenXrBackend::pollInput(int64_t displayTime) {
    std::lock_guard<std::mutex> lock(m->inputMutex);
    VrInputState input;
    input.recentred = m->recentred.exchange(false);

    if (m->exitEnded || !m->session || !m->running)
      return input;

    XrTime t = displayTime;

    if (t <= 0) {
      std::lock_guard<std::mutex> slot(m->slotMutex);
      t = m->slotDisplay;
    }

    if (t <= 0)
      return input;

    XrSpaceLocation head = { XR_TYPE_SPACE_LOCATION };
    const auto locateFrom = std::chrono::steady_clock::now();   // 06/12 round 13 (perf-0512): the poll's calls timed
    const XrResult locateResult = m->xrLocateSpace(m->view, m->stage, t, &head);
    const double locateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - locateFrom).count();

    if (m->xrOk(locateResult, "xrLocateSpace (head)")) {
      constexpr XrSpaceLocationFlags valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
      input.isHeadTracked = (head.locationFlags & valid) == valid;
      if (input.isHeadTracked)
        input.headPose = toVr(head.pose);
    }

    if (!m->actionsReady)
      return input;

    XrActiveActionSet active[3] = { { m->setGame, XR_NULL_PATH }, { m->setMenu, XR_NULL_PATH }, { m->setHands, XR_NULL_PATH } };
    XrActionsSyncInfo sync = { XR_TYPE_ACTIONS_SYNC_INFO };
    sync.countActiveActionSets = 3;
    sync.activeActionSets = active;
    // 06/12 (perf): the fill thread's runtime call when the sync begins and ends (is the sync waiting for its xrWaitFrame / xrEndFrame?)
    const uint32_t fillAtStart = m->fillCall.load();
    const int64_t  fillSinceStart = m->fillCallAt.load();
    const LARGE_INTEGER syncQpc = qpcNow();

    // 07/12 (perf0712c): the previous skip's avoided wait, once its xrEndFrame has ended (the sync would have returned about then)
    if (m->skipFillFrom) {
      std::lock_guard<std::mutex> done(m->endFrameMutex);

      if (m->endFrameFrom == m->skipFillFrom) {
        LARGE_INTEGER to = { };
        to.QuadPart = m->endFrameTo;
        m->skipAvoidedMost = std::max(m->skipAvoidedMost, std::max(0.0, qpcMs(m->skipAt, to)));
        m->skipFillFrom = 0;
      } else if (m->endFrameFrom > m->skipFillFrom) {
        m->skipUnmeasured++;   // a later xrEndFrame already ended: that one's end not kept
        m->skipFillFrom = 0;
      }
    }

    // On: the fill thread inside xrEndFrame now, the previous poll synced and its state kept: no sync this poll (a change of any button
    // reaches the game at the next poll, which always syncs)
    const bool skipSync = g_inputNoWait.load() && m->haveLastActions && !m->lastPollSkipped && fillAtStart == 3;
    XrResult syncResult = XR_SUCCESS;
    double syncMs = 0.0;
    uint32_t fillAtEnd = fillAtStart;
    int64_t  fillSinceEnd = fillSinceStart;

    m->skipPolls++;

    if (skipSync) {
      m->skipSkipped++;
      m->skipAt = syncQpc;
      m->skipFillFrom = fillSinceStart;
      m->skipAgeMost = std::max(m->skipAgeMost, qpcMs(m->lastSyncAt, syncQpc));
      m->lastPollSkipped = true;
    } else {
      const auto syncFrom = std::chrono::steady_clock::now();
      syncResult = m->xrSyncActions(m->session, &sync);
      syncMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - syncFrom).count();
      fillAtEnd = m->fillCall.load();
      fillSinceEnd = m->fillCallAt.load();
      m->noteSync(syncMs, fillAtStart, fillAtEnd);
      m->lastPollSkipped = false;
      m->lastSyncAt = qpcNow();
    }

    if (!m->skipWindowAt.QuadPart)
      m->skipWindowAt = syncQpc;

    if (qpcMs(m->skipWindowAt, syncQpc) >= 60000.0) {
      static uint32_t skipLines = 0;

      if ((g_inputNoWait.load() || m->skipSkipped) && skipLines++ < 300)
        Logger::info(str::format("VR: Input skip: ", m->skipSkipped, " polls skipped of ", m->skipPolls, ", longest wait avoided ", m->skipAvoidedMost,
          " ms, oldest buttons ", m->skipAgeMost, " ms (", g_inputNoWait.load() ? "on" : "off", "; avoided wait not measured ", m->skipUnmeasured, ")"));

      m->skipWindowAt = syncQpc;
      m->skipPolls = m->skipSkipped = m->skipUnmeasured = 0;
      m->skipAvoidedMost = m->skipAgeMost = 0.0;
    }

    // 06/12 round 13 (perf-0512; 060021: 'back buffer taken' -> 'input polled' 20-208 ms): which of the runtime's calls held the frame
    if (locateMs + syncMs > 20.0) {
      static uint32_t slowLogs = 0;
      static const char* const Calls[4] = { "no runtime call", "xrWaitFrame", "xrBeginFrame", "xrEndFrame" };
      LARGE_INTEGER began = { }, ended = { };
      began.QuadPart = fillSinceStart;
      ended.QuadPart = fillSinceEnd;

      if (slowLogs++ < 60)
        Logger::info(str::format("VR: OpenXR: input poll slow: xrLocateSpace ", locateMs, " ms, xrSyncActions ", syncMs, " ms; the fill thread at its start: ",
          Calls[fillAtStart & 3], fillAtStart ? str::format(" (in it ", qpcMs(began, syncQpc), " ms)") : std::string(""), ", at its end: ", Calls[fillAtEnd & 3],
          fillAtEnd ? str::format(" (begun ", qpcMs(syncQpc, ended), " ms from the sync's start; negative = before it)") : std::string("")));
    }

    if (syncResult != XR_SESSION_NOT_FOCUSED)
      m->xrOk(syncResult, "xrSyncActions");

    if (XR_FAILED(syncResult))
      return input;

    m->rawGripTime = t;   // 08/12 (fgmodwvr0812)

    for (uint32_t h = 0; h < 2; h++) {
      VrControllerState& c = input.controllers[h];
      XrSpaceLocation grip = { XR_TYPE_SPACE_LOCATION };
      m->rawGripValid[h] = false;
      m->rawAimValid[h] = false;   // 08/12 (fgmodwvr0812)

      if (!m->xrOk(m->xrLocateSpace(m->gripSpace[h], m->stage, t, &grip), "xrLocateSpace (grip)"))
        continue;

      // As OpenComposite: a pose with a valid orientation and position
      constexpr XrSpaceLocationFlags valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
      c.isActive = (grip.locationFlags & valid) == valid;

      if (!c.isActive)
        continue;

      m->rawGrip[h] = grip.pose;
      m->rawGripValid[h] = true;

      c.gripPose = vrCompose(toVr(grip.pose), ocGripInverse(VrHand(h)));
      c.aimPose  = vrCompose(c.gripPose, ocTip(VrHand(h)));
      // 08/12 (fgmodwvr0812): the game's aim (its -Z = where the gun points) kept with the grip for the frame gen's hand capsules
      m->rawAim[h] = toXr(c.aimPose);
      m->rawAimValid[h] = true;

      if (!m->loggedFirstPoses) {
        XrSpaceLocation aim = { XR_TYPE_SPACE_LOCATION };
        m->xrLocateSpace(m->aimSpace[h], m->stage, t, &aim);
        Logger::info(str::format("VR: OpenXR: ", h ? "right" : "left", " controller: OpenXR grip at (", grip.pose.position.x, ", ", grip.pose.position.y, ", ",
          grip.pose.position.z, "), the SteamVR pose made from it (OpenComposite's Touch offset) at (", c.gripPose.position.x, ", ", c.gripPose.position.y, ", ",
          c.gripPose.position.z, "), pose/tip at (", c.aimPose.position.x, ", ", c.aimPose.position.y, ", ", c.aimPose.position.z, "); OpenXR aim at (",
          aim.pose.position.x, ", ", aim.pose.position.y, ", ", aim.pose.position.z, ")"));

        if (h == 1)
          m->loggedFirstPoses = true;
      }
    }

    input.hasActions = input.controllers[0].isActive || input.controllers[1].isActive;

    if (input.hasActions && syncResult == XR_SUCCESS)
      m->logBindings();

    bool menu = m->context == uint32_t(VrInputContext::Menu);

    for (uint32_t i = 0; i < BoolBindingCount && !skipSync; i++) {
      if (BoolBindings[i].menu != menu)
        continue;

      XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
      get.action = m->boolActions[i];
      XrActionStateBoolean s = { XR_TYPE_ACTION_STATE_BOOLEAN };

      if (m->xrOk(m->xrGetActionStateBoolean(m->session, &get, &s), "xrGetActionStateBoolean"))
        input.actions.setPressed(BoolBindings[i].action, s.isActive && s.currentState);
    }

    auto stick = [&] (XrAction action) {
      XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
      get.action = action;
      XrActionStateVector2f s = { XR_TYPE_ACTION_STATE_VECTOR2F };
      VrVector2 v;
      if (m->xrOk(m->xrGetActionStateVector2f(m->session, &get, &s), "xrGetActionStateVector2f") && s.isActive)
        v = { s.currentState.x, s.currentState.y };
      return v;
    };

    if (skipSync) {
      input.actions = m->lastActions;   // 07/12 perf0712c: the last sync's (one poll old)
    } else {
      input.actions.move = stick(menu ? m->navigate : m->move);
      input.actions.turn = stick(menu ? m->secondary : m->turn);
      m->lastActions = input.actions;
      m->haveLastActions = true;
    }

    // Finger curls as OpenComposite estimates them for the Touch controllers (its BaseInput_Hand.cpp getEstimatedSkeletalSummary)
    LARGE_INTEGER now = qpcNow();

    for (uint32_t h = 0; h < 2; h++) {
      VrControllerState& c = input.controllers[h];

      auto getFloat = [&] (XrAction action) {
        XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
        get.action = action;
        get.subactionPath = m->handPath[h];
        XrActionStateFloat s = { XR_TYPE_ACTION_STATE_FLOAT };
        bool ok = m->xrOk(m->xrGetActionStateFloat(m->session, &get, &s), "xrGetActionStateFloat");
        return ok && s.currentState >= 0.08f ? s.currentState : 0.0f;
      };

      auto getBool = [&] (XrAction action) {
        XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
        get.action = action;
        get.subactionPath = m->handPath[h];
        XrActionStateBoolean s = { XR_TYPE_ACTION_STATE_BOOLEAN };
        return m->xrOk(m->xrGetActionStateBoolean(m->session, &get, &s), "xrGetActionStateBoolean") && s.currentState;
      };

      // 07/12 (gatilho0712, vr_trigger_hands.cpp, d3d9.vrTriggerHysteresis): the trigger read once with its isActive, its raw value for our own
      // break / reset (the finger's curl below keeps the 0.08 floor as before)
      if (!skipSync) {
        XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
        get.action = m->triggerValue;
        get.subactionPath = m->handPath[h];
        XrActionStateFloat s = { XR_TYPE_ACTION_STATE_FLOAT };
        bool ok = m->xrOk(m->xrGetActionStateFloat(m->session, &get, &s), "xrGetActionStateFloat");
        m->lastTriggerRaw[h]    = ok ? s.currentState : 0.0f;
        m->lastTriggerActive[h] = ok && s.isActive;
      }

      vrTriggerNoteAnalog(h, m->lastTriggerActive[h], m->lastTriggerRaw[h]);
      float trigger = skipSync ? m->lastTrigger[h] : (m->lastTriggerRaw[h] >= 0.08f ? m->lastTriggerRaw[h] : 0.0f);
      float grip    = skipSync ? m->lastGrip[h] : getFloat(m->squeezeValue);
      bool triggerTouched = skipSync ? m->lastTriggerTouched[h] : getBool(m->triggerTouch) || trigger != 0.0f;
      // 02/12: the thumb resting on the Touch Plus's thumbrest is a thumb down as on the buttons (d3d9.vrThumbrestTouch)
      bool thumbTouched   = skipSync ? m->lastThumbTouched[h] : getBool(m->thumbTouchB) || getBool(m->thumbTouchA) || getBool(m->thumbTouchStick)
                         || (m->thumbRestBound && vrThumbrestTouchOn() && getBool(m->thumbRest));

      if (!skipSync) {   // 07/12 perf0712c: kept for a skipped poll
        m->lastTrigger[h] = trigger;
        m->lastGrip[h] = grip;
        m->lastTriggerTouched[h] = triggerTouched;
        m->lastThumbTouched[h] = thumbTouched;
      }

      float dt = m->curlTime[h].QuadPart ? float(qpcMs(m->curlTime[h], now) / 1000.0) : 0.0f;
      m->curlTime[h] = now;
      constexpr float speed = 8.0f;
      m->thumbTouchPct[h]   = std::clamp(m->thumbTouchPct[h]   + (thumbTouched   ? dt * speed : -dt * speed), 0.0f, 1.0f);
      m->triggerTouchPct[h] = std::clamp(m->triggerTouchPct[h] + (triggerTouched ? dt * speed : -dt * speed), 0.0f, 1.0f);

      c.hasFingers = c.isActive;
      VrFingerCurls curl = { };
      curl[uint32_t(VrFinger::Thumb)]  = m->thumbTouchPct[h];
      curl[uint32_t(VrFinger::Index)]  = 0.4f * m->triggerTouchPct[h];
      curl[uint32_t(VrFinger::Middle)] = 0.2f * m->triggerTouchPct[h];
      curl[uint32_t(VrFinger::Ring)]   = 0.1f * m->triggerTouchPct[h];
      curl[uint32_t(VrFinger::Little)] = 0.0f;

      if (trigger != 0.0f)
        curl[uint32_t(VrFinger::Index)] = std::max(curl[uint32_t(VrFinger::Index)], trigger);

      if (grip != 0.0f) {
        curl[uint32_t(VrFinger::Middle)] = std::max(curl[uint32_t(VrFinger::Middle)], grip);
        curl[uint32_t(VrFinger::Ring)]   = std::max(curl[uint32_t(VrFinger::Ring)], grip);
        curl[uint32_t(VrFinger::Little)] = std::max(curl[uint32_t(VrFinger::Little)], grip);
      }

      for (uint32_t f = 0; f < VrFingerCount; f++)
        c.fingerCurl[f] = std::clamp(curl[f], 0.0f, 1.0f);
    }

    // 02/12: real hand tracking (controllers put down): the fingers bone by bone and the hand where the real one is; any failure leaves the controllers
    if (m->hasHandExt) {
      const LARGE_INTEGER handsFrom = qpcNow();
      m->updateHands(input, t);
      const double ms = qpcMs(handsFrom, qpcNow());
      m->handsMs += ms;
      m->handsMost = std::max(m->handsMost, ms);
    }

    m->pollMost = std::max(m->pollMost, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - locateFrom).count());
    return input;
  }


  void VrOpenXrBackend::setInputContext(VrInputContext context) {
    m->context = uint32_t(context);
  }


  std::array<VrEyeView, VrEyeCount> VrOpenXrBackend::locateViews(int64_t displayTime) {
    std::array<VrEyeView, VrEyeCount> views;

    if (m->exitEnded || !m->session || !m->running)
      return views;

    XrTime t = displayTime;

    if (t <= 0) {
      std::lock_guard<std::mutex> slot(m->slotMutex);
      t = m->slotDisplay;
    }
    vrModwvrPacingNoteLocate(int64_t(t));   // 10/12 (mwpace1012): the eyes' locate time, for the poses' age

    XrViewLocateInfo info = { XR_TYPE_VIEW_LOCATE_INFO };
    info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    info.displayTime = t;
    info.space = m->stage;

    XrViewState state = { XR_TYPE_VIEW_STATE };
    XrView located[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
    uint32_t n = 0;

    if (!m->xrOk(m->xrLocateViews(m->session, &info, &state, 2, &n, located), "xrLocateViews") || n != 2)
      return views;

    for (uint32_t i = 0; i < 2; i++) {
      views[i].pose = toVr(located[i].pose);
      views[i].fov  = toVr(located[i].fov);

      if (m->fovMargin > 0.0f) {
        float r = m->fovMargin * 3.14159265f / 180.0f;
        VrFov wide = views[i].fov;
        wide.angleLeft  = std::max(views[i].fov.angleLeft - r, -1.45f);
        wide.angleRight = std::min(views[i].fov.angleRight + r, 1.45f);
        wide.angleUp    = std::min(views[i].fov.angleUp + r, 1.45f);
        wide.angleDown  = std::max(views[i].fov.angleDown - r, -1.45f);

        if (!m->loggedMargin && i == 1) {
          m->loggedMargin = true;
          const VrFov& f = views[i].fov;
          double w0 = std::tan(f.angleRight) - std::tan(f.angleLeft), h0 = std::tan(f.angleUp) - std::tan(f.angleDown);
          double w1 = std::tan(wide.angleRight) - std::tan(wide.angleLeft), h1 = std::tan(wide.angleUp) - std::tan(wide.angleDown);
          Logger::info(str::format("VR: OpenXR: field of view ", m->fovMargin, " degrees wider on each side (d3d9.vrOpenXrFovMargin): the same eye pictures cover ",
            (w1 / w0 - 1.0) * 100.0, "% more width and ", (h1 / h0 - 1.0) * 100.0, "% more height (that much fewer pixels per degree at the centre; "
            "the same pixels drawn): no picture edge when a repeated or generated frame is turned"));
        }

        views[i].fov = wide;
      }

      // As OpenComposite: sane values when the runtime gives none
      if (!(state.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT))
        views[i].pose.orientation = VrQuaternion();
      if (!(state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT))
        views[i].pose.position = { 0.0f, 1.75f, 0.0f };
    }

    return views;
  }


  bool VrOpenXrBackend::submitFrame(const VrFrameSubmission& frame) {
    // (DXVK's queue is locked by the caller)
    if (m->exitEnded || !m->session || !m->running || !m->vkReady)
      return false;

    const LARGE_INTEGER latSubmitQpc = qpcNow();   // 10/12 (latencia1012): the game thread hands the frame over (after its flush and lock)
    const VrEyeImage& e0 = frame.images[0];
    const VrEyeImage& e1 = frame.images[1];

    if (!e0.image || !e1.image || e0.format != e1.format || e0.extent.width != e1.extent.width || e0.extent.height != e1.extent.height
     || e0.layout == VK_IMAGE_LAYOUT_UNDEFINED || e1.layout == VK_IMAGE_LAYOUT_UNDEFINED)
      return false;

    if (m->ringFormat != e0.format || m->ringExtent.width != e0.extent.width || m->ringExtent.height != e0.extent.height) {
      if (!m->createRing(e0.format, e0.extent))
        return false;
    }

    // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): the HUD's picture this frame (its ring images made for its size / format)
    const VrEyeImage& hudImg = frame.hud;
    bool hudShownNow = frame.hudShown && hudImg.image && hudImg.layout != VK_IMAGE_LAYOUT_UNDEFINED && hudImg.extent.width >= 8 && hudImg.extent.height >= 8
      && vrHudQuadActive();

    if (hudShownNow && (m->ringHudFormat != hudImg.format || m->ringHudExtent.width != hudImg.extent.width || m->ringHudExtent.height != hudImg.extent.height))
      hudShownNow = m->createRingHud(hudImg.format, hudImg.extent);

    int32_t slot = 0;
    bool overwrote = false;
    {
      std::lock_guard<std::mutex> lock(m->frameMutex);

      if (!m->ownQueue) {
        while (slot == m->latest || slot == m->reading)
          slot++;
      } else {
        // 02/12: never the slot being read, nor (unless nothing else) the newest frame done on the GPU and not shown yet (the next to show).
        // First an empty or already shown slot, then the oldest frame not shown, the newest pending last
        int32_t ready = -1;

        for (int32_t k = 0; k < int32_t(m->ringCount); k++) {
          const Impl::SlotMeta& mt = m->meta[k];
          if (mt.seq > m->shownSeq && m->slotDone(k) && (ready < 0 || mt.seq > m->meta[ready].seq))
            ready = k;
        }

        auto rank = [&] (int32_t k) -> uint64_t {
          const Impl::SlotMeta& mt = m->meta[k];
          if (k == m->reading) return UINT64_MAX;
          if (k == ready)      return UINT64_MAX - 1;
          if (k == m->latest)  return UINT64_MAX - 2;
          if (mt.seq <= m->shownSeq) return mt.seq;          // empty (0) or shown: oldest first
          return (uint64_t(1) << 62) + mt.seq;               // not shown: oldest first
        };

        slot = 0;
        for (int32_t k = 1; k < int32_t(m->ringCount); k++) {
          if (rank(k) < rank(slot))
            slot = k;
        }

        if (slot == m->reading) {
          slot = (slot + 1) % int32_t(m->ringCount);   // (cannot happen with 5 slots; kept safe)
        }
      }

      // (the frame in it is dropped before it is overwritten: the fill thread never reads a slot being written)
      overwrote = m->meta[slot].seq > m->shownSeq;

      if (overwrote && m->meta[slot].hudSerial)   // 11/12 (hudquad1012): a new HUD picture never shown: the next frame makes one again
        m->hudForceNext = true;

      m->meta[slot] = Impl::SlotMeta();
    }

    // 02/12 (X2: menus flickered between real and generated frames): the generator's picture of this frame replaced by the eyes as they are
    // submitted (our panels, HUD and lasers drawn into them after the eye was captured); without it the frame is not generated from
    uint64_t newCapture = 0;
    VkImage finalColour[2] = { };
    bool copyFinal = false;
    bool useWorld = false;
    // 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): drawn by the host the async way: the eyes hold nothing of it (the host's output is
    // composed into the ring by the fill thread when it shows it); this submission only signals A (the game's part done)
    const bool hostAsync = frame.hostFrame != 0;

    if (frameGenNow()) {
      uint64_t capture = vrFrameGenCompleteFrame();
      newCapture = capture && capture != m->lastCapture ? capture : 0;
      VkFormat colourFormat = VK_FORMAT_UNDEFINED;
      uint32_t cw = 0, ch = 0;
      // 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter): the eyes as the game drew them (copied before our panels) when there are some, and
      // the overlay set the panels went into (composed again over each generated frame)
      useWorld = frame.hasWorld && frame.world[0].image && frame.world[1].image && frame.world[0].format == e0.format && frame.world[1].format == e0.format
        && frame.world[0].extent.width == e0.extent.width && frame.world[0].extent.height == e0.extent.height
        && frame.world[1].extent.width == e0.extent.width && frame.world[1].extent.height == e0.extent.height
        && frame.world[0].layout != VK_IMAGE_LAYOUT_UNDEFINED && frame.world[1].layout != VK_IMAGE_LAYOUT_UNDEFINED;
      // 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse): the picture copied from the eyes themselves (no panels-after copy) with a menu
      // panel drawn into them: marked -2, the generator never makes a pair from it (the menu would be warped as the world: a trail)
      const bool baked = g_fgBakedRefuse.load(std::memory_order_relaxed) && newCapture && !useWorld && !hostAsync
        && (frame.panelMask & vrComposeMenuBits()) != 0;
      copyFinal = newCapture && vrFrameGenFinalColour(newCapture, finalColour, colourFormat, cw, ch, (useWorld || hostAsync) ? frame.overlaySet : baked ? -2 : -1)
        && colourFormat == e0.format && cw == e0.extent.width && ch == e0.extent.height;

      if (baked) {
        std::lock_guard<std::mutex> stats(m->statsMutex);
        m->stBakedMarked++;
      }

      if (newCapture && !copyFinal) {
        std::lock_guard<std::mutex> stats(m->statsMutex);
        m->stFinalMissed++;
      }
    }

    // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): the game camera's own yaw for this frame (taken every frame, as the ride note)
    const VrYawNote yawNote = vrYawWarpTakeNote();

    uint32_t c = 0;
    VkCommandBuffer cmd = m->beginCmd(c);

    for (uint32_t i = 0; i < 2; i++) {
      const VrEyeImage& eye = frame.images[i];
      Impl::RingImage& dst = m->ring[slot][i];

      if (hostAsync)
        continue;   // 08/12 (hostasync0812): the ring and the frame gen's picture filled by the fill thread from the host's output

      VkImageMemoryBarrier pre[2] = { { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }, { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER } };
      pre[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      pre[0].oldLayout = eye.layout;
      pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      pre[0].srcQueueFamilyIndex = pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      pre[0].image = eye.image;
      pre[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, eye.arrayLayer, 1 };

      pre[1].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      pre[1].oldLayout = dst.written ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
      pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      pre[1].srcQueueFamilyIndex = pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      pre[1].image = dst.image;
      pre[1].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

      m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, pre);

      VkImageCopy region = { };
      region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, eye.arrayLayer, 1 };
      region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.extent = { eye.extent.width, eye.extent.height, 1 };
      m->vk.cmdCopyImage(cmd, eye.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

      if (copyFinal) {
        VkImageMemoryBarrier fb = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        fb.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        fb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        fb.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        fb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        fb.srcQueueFamilyIndex = fb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        fb.image = finalColour[i];
        fb.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &fb);

        if (useWorld) {
          // 08/12 (fgpanel0812): from the copy made before our panels (its own layout, put back after)
          const VrEyeImage& wd = frame.world[i];
          VkImageMemoryBarrier wb = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
          wb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
          wb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
          wb.oldLayout = wd.layout;
          wb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
          wb.srcQueueFamilyIndex = wb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          wb.image = wd.image;
          wb.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, wd.arrayLayer, 1 };
          m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &wb);
          VkImageCopy wr = region;
          wr.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, wd.arrayLayer, 1 };
          m->vk.cmdCopyImage(cmd, wd.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, finalColour[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &wr);
          wb.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
          wb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
          wb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
          wb.newLayout = wd.layout;
          m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &wb);
        } else {
          m->vk.cmdCopyImage(cmd, eye.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, finalColour[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        }
        fb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        fb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        fb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        fb.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &fb);
      }

      VkImageMemoryBarrier post[2] = { pre[0], pre[1] };
      post[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      post[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      post[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      post[0].newLayout = eye.layout;
      post[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      post[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      post[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      post[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, post);
      dst.written = true;
    }

    // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): the HUD's picture into this ring slot's HUD image every d3d9.vrModwvrHudQuadEvery frames (MODWVR:
    // iHudEveryFrames 4), at once when it appears or when a slot with a new one was overwritten before shown; the fill thread uploads it to the
    // quad swapchain when it shows this slot
    uint64_t hudSerialNow = 0;

    if (hudShownNow && m->ringHud[slot].image) {
      const uint32_t every = std::max(1u, g_hudQuadEvery.load(std::memory_order_relaxed));
      const bool due = !m->hudWasShown || m->hudForceNext || (m->hudCounter % every) == 0;
      m->hudCounter++;

      if (due) {
        Impl::RingImage& dst = m->ringHud[slot];
        VkImageMemoryBarrier pre[2] = { { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }, { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER } };
        pre[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        pre[0].oldLayout = hudImg.layout;
        pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        pre[0].srcQueueFamilyIndex = pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[0].image = hudImg.image;
        pre[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, hudImg.arrayLayer, 1 };

        pre[1].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        pre[1].oldLayout = dst.written ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        pre[1].srcQueueFamilyIndex = pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[1].image = dst.image;
        pre[1].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, pre);

        VkImageCopy region = { };
        region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, hudImg.arrayLayer, 1 };
        region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.extent = { hudImg.extent.width, hudImg.extent.height, 1 };
        m->vk.cmdCopyImage(cmd, hudImg.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        VkImageMemoryBarrier post[2] = { pre[0], pre[1] };
        post[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        post[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        post[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        post[0].newLayout = hudImg.layout;
        post[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        post[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        post[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        post[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        m->vk.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, post);
        dst.written = true;
        hudSerialNow = ++m->hudSerial;

        if (!m->hudWasShown)
          m->hudAppear = hudSerialNow;

        m->hudForceNext = false;
        g_hudQuadCopies++;
      }
    }

    if (!hudShownNow)
      m->hudCounter = 0;

    m->hudWasShown = hudShownNow && m->ringHud[slot].image;

    // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): the eyes classified (near / our panels) into this ring slot's class pictures, in the same
    // command buffer after the copy (the fill thread keeps them with the picture when it shows the frame); never with the frame gen or the host
    {
      const bool yawClass = vrYawWarpWanted() && !frameGenNow() && !hostAsync
        && vrYawWarpClassify(cmd, c, uint32_t(slot), frame.images.data(), yawNote);

      if (!yawClass)
        vrYawWarpSlotNoClass(uint32_t(slot));
    }

    uint64_t signal = 0;

    if (!m->submitCmd(c, &signal))
      return false;

    {
      std::lock_guard<std::mutex> slotLock(m->slotMutex);
      if (m->gameTook.QuadPart) {
        double work = qpcMs(m->gameTook, qpcNow());
        if (work > 0.0 && work < 200.0)
          m->gameWorkEma = m->gameWorkEma > 0.0 ? m->gameWorkEma + (work - m->gameWorkEma) * 0.1 : work;
      }
    }
    {
      std::lock_guard<std::mutex> lock(m->frameMutex);
      bool dropped = overwrote;   // 02/12: a frame never shown actually overwritten (the own queue keeps pending frames on purpose)
      m->latest = slot;
      m->latestGen = m->ringGen;
      m->latestViews = frame.views;
      m->latestDisplay = frame.displayTime;
      Impl::SlotMeta& meta = m->meta[slot];
      meta.seq     = m->frameSeq + 1;
      meta.signal  = signal;
      meta.display = frame.displayTime;
      meta.views   = frame.views;
      meta.gen     = m->ringGen;
      meta.capture = copyFinal ? newCapture : 0;
      meta.ride    = takeRideNote();   // 04/12 (d3d9.vrRideReproject)
      meta.yaw     = yawNote;          // 10/12 (yawwarp1012)
      m->yawLatest = yawNote;
      m->yawLatestDisplay = frame.displayTime;
      meta.slot    = m->gameSlotSeq;   // 06/12 (SSW one ahead; submitFrame runs on the game's thread, as waitFrame)
      meta.took    = m->gameTook;
      meta.depth   = m->gameDepth;   // 06/12 round 5
      meta.predMs  = m->gamePredMs;  // 08/12 (fgmodwvr0812)
      meta.lateMs  = m->gameLateMs;  // 08/12 (ghost0812)
      meta.readySlot = 0;   // 07/12 (fgveic0712): this frame's own (it was the ring slot's previous frame's, never reset)
      meta.cam     = vrSlotMotionTakeNote();   // 07/12 (heli0712)
      meta.hostFrame  = frame.hostFrame;   // 08/12 (hostasync0812)
      meta.hostSlot   = frame.hostSlot;
      meta.overlaySet = hostAsync ? frame.overlaySet : -1;
      meta.hostFinal[0] = hostAsync && copyFinal ? finalColour[0] : VK_NULL_HANDLE;
      meta.hostFinal[1] = hostAsync && copyFinal ? finalColour[1] : VK_NULL_HANDLE;
      // 10/12 (latencia1012)
      meta.latSlotQpc  = m->gameTakeSlotQpc.QuadPart;
      meta.latSubmit   = latSubmitQpc.QuadPart;
      meta.latSeen     = 0;
      meta.latPrev     = m->latLastSignal;
      meta.latSyncMs   = frame.syncMs;
      meta.latPeriodMs = m->gameTakePeriodMs;
      meta.latOldLabel = m->gameOldLabel;
      m->latLastSignal = signal;
      // 11/12 (hudquad1012)
      meta.hudShown  = m->hudWasShown;
      meta.hudSerial = hudSerialNow;
      meta.hudAppear = m->hudAppear;
      meta.hudGen    = m->ringHudGen;

      // 08/12 (fgmodwvr0812): the controllers polled for this frame's display time (the game thread polls and submits; same thread)
      for (uint32_t h = 0; h < 2; h++) {
        meta.gripValid[h] = m->rawGripTime == frame.displayTime && m->rawGripValid[h] && m->rawAimValid[h];
        meta.grip[h] = m->rawGrip[h];
        meta.aim[h]  = m->rawAim[h];
      }
      m->submittedSlot = m->gameSlotSeq;
      m->rideLatest = meta.ride;
      m->rideLatestDisplay = frame.displayTime;
      // X2: the eyes the generator captured for THIS frame (a new complete pair since the last submission, its final picture copied; else none)
      m->latestCapture = copyFinal ? newCapture : 0;
      m->lastCapture = frameGenNow() ? vrFrameGenCompleteFrame() : 0;
      m->frameSeq++;

      std::lock_guard<std::mutex> stats(m->statsMutex);
      m->stGameFrames++;
      if (dropped)
        m->stDropped++;
    }

    m->frameCv.notify_all();

    // 08/12 (fgmodwvr0812): in the fill mode the time this frame is done on the GPU is noted by the done-time thread
    // (10/12 latencia1012: also for d3d9.vrLatencyTrace / the plain path's time label; the thread only waits and notes the time)
    const bool doneWanted = m->fillNow.load(std::memory_order_relaxed) || g_latTrace.load(std::memory_order_relaxed)
      || g_plainTimeLabel.load(std::memory_order_relaxed) || g_plainEarly.load(std::memory_order_relaxed);

    if (doneWanted && m->waitSemaphores && m->semA && signal && !m->doneStop.load()) {
      if (!m->doneThread.joinable()) {
        m->doneThread = std::thread([this] { m->doneLoop(); });
        Logger::info(str::format("VR: OpenXR: the done-time thread started (each frame's GPU end noted on the CPU clock) for ",
          m->fillNow.load() ? "the frame gen fill (MODWVR: the label's 85th percentile in ms)" : "d3d9.vrLatencyTrace / the plain path's time label"));
      }

      {
        std::lock_guard<std::mutex> l(m->doneMutex);

        if (m->donePending.size() >= 16) {
          m->donePending.pop_front();
          m->doneDropped++;
        }

        m->donePending.push_back(signal);

        if (hostAsync) {   // 08/12 (hostasync0812)
          m->doneHost[m->doneHostAt].signal = signal;
          m->doneHost[m->doneHostAt].frame = frame.hostFrame;
          m->doneHostAt = (m->doneHostAt + 1) % 64;
        }
      }

      m->doneCv.notify_all();
    }

    static bool logged = false;
    if (!logged) {
      logged = true;
      Logger::info(str::format("VR: OpenXR: the first stereo frame copied into the eye ring (", e0.extent.width, "x", e0.extent.height, ", format ", int32_t(e0.format),
        ", layout ", int32_t(e0.layout), "); the fill thread puts it in the swapchains"));
    }

    return true;
  }


  void VrOpenXrBackend::submitEmptyFrame(int64_t displayTime) {
    // (the fill thread shows the last frame again)
    // 06/12 (SSW one ahead): no frame for the slot the game took (menus, loads): the fill thread not kept waiting for one
    {
      std::lock_guard<std::mutex> lock(m->frameMutex);
      m->submittedSlot = m->gameSlotSeq;
    }
    m->frameCv.notify_all();
  }


  bool VrOpenXrBackend::submitPanel(VrPanelId id, const VrPanelSubmission& panel) {
    // (panels are drawn into the eyes: composesPanels)
    return true;
  }


  void VrOpenXrBackend::hidePanel(VrPanelId id) {
  }


  void VrOpenXrBackend::showPointer(VrHand hand, const VrPointerSubmission& pointer) {
    vrComposeSetPointer(hand, pointer);
  }


  void VrOpenXrBackend::hidePointer(VrHand hand) {
    vrComposeHidePointer(hand);
  }


  void VrOpenXrBackend::applyHaptic(VrHand hand, float amplitude, int64_t durationNs) {
    if (m->exitEnded || !m->session || !m->actionsReady)
      return;

    float strength = std::clamp(amplitude, 0.0f, 1.0f);

    if (durationNs <= 0 || strength <= 0.0f)
      return;

    XrHapticActionInfo info = { XR_TYPE_HAPTIC_ACTION_INFO };
    info.action = m->haptic;
    info.subactionPath = m->handPath[uint32_t(hand)];

    XrHapticVibration vibration = { XR_TYPE_HAPTIC_VIBRATION };
    vibration.duration  = durationNs;
    vibration.frequency = HapticHz;
    vibration.amplitude = strength;
    m->xrOk(m->xrApplyHapticFeedback(m->session, &info, reinterpret_cast<const XrHapticBaseHeader*>(&vibration)), "xrApplyHapticFeedback");
  }


  std::vector<VrVector2> VrOpenXrBackend::hiddenArea(VrEye eye) const {
    std::vector<VrVector2> triangles;

    if (!m->hasVisibilityMask || !m->session || m->exitEnded)
      return triangles;

    uint32_t index = uint32_t(eye);
    XrVisibilityMaskKHR mask = { XR_TYPE_VISIBILITY_MASK_KHR };

    if (!m->xrOk(m->xrGetVisibilityMaskKHR(m->session, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, index, XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR, &mask), "xrGetVisibilityMaskKHR")
     || !mask.vertexCountOutput || !mask.indexCountOutput || mask.indexCountOutput > 65536 * 3)
      return triangles;

    std::vector<XrVector2f> vertices(mask.vertexCountOutput);
    std::vector<uint32_t> indices(mask.indexCountOutput);
    mask.vertexCapacityInput = uint32_t(vertices.size());
    mask.vertices = vertices.data();
    mask.indexCapacityInput = uint32_t(indices.size());
    mask.indices = indices.data();

    if (!m->xrOk(m->xrGetVisibilityMaskKHR(m->session, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, index, XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR, &mask), "xrGetVisibilityMaskKHR"))
      return triangles;

    // The mask is in the view's tangent plane (z = -1); the image's 0..1 coordinates from the eye's field of view
    std::array<VrEyeView, VrEyeCount> views = const_cast<VrOpenXrBackend*>(this)->locateViews(0);
    const VrFov& fov = views[index].fov;
    float l = std::tan(fov.angleLeft), r = std::tan(fov.angleRight), u = std::tan(fov.angleUp), d = std::tan(fov.angleDown);

    if (r - l <= 0.0f || u - d <= 0.0f)
      return triangles;

    for (uint32_t i = 0; i < mask.indexCountOutput; i++) {
      uint32_t k = indices[i];
      if (k >= vertices.size())
        return { };
      triangles.push_back({ (vertices[k].x - l) / (r - l), (u - vertices[k].y) / (u - d) });
    }

    Logger::info(str::format("VR: OpenXR: the ", index ? "right" : "left", " eye's hidden area: ", triangles.size() / 3, " triangles (XR_KHR_visibility_mask)"));
    return triangles;
  }

}
