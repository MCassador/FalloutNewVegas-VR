#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cwctype>
#include <memory>
#include <utility>

#include "../../dxvk/dxvk_instance.h"

#include "../../util/config/config.h"
#include "../../util/log/log.h"
#include "../../util/thread.h"
#include "../../util/util_env.h"
#include "../../util/util_string.h"

#include "vr_desktop_watch.h"
#include "vr_chamber_round.h"
#include "vr_net.h"
#include "vr_pvp_hits.h"
#include "vr_pvp_feedback.h"
#include "vr_render_passes.h"
#include "vr_repeated_passes.h"
#include "vr_occlusion_grid.h"   // 10/12 (cpu1012)
#include "vr_water_reflection.h"
#include "vr_loader_queue.h"
#include "vr_fast_math.h"
#include "vr_engine_patches.h"
#include "vr_actor_shadows.h"
#include "vr_game_settings.h"
#include "vr_pipboy_render.h"
#include "vr_melee_object_hit.h"
#include "vr_npc_voice.h"
#include "vr_melee_swing.h"
#include "vr_perf_probe.h"
#include "vr_item_scripts.h"
#include "vr_stats.h"   // 05/12 (perf-0512 round 2)
#include "vr_backend_factory.h"
#include "vr_d3d9_bridge.h"
#include "vr_emulator_backend.h"
#include "vr_emulator_keyboard.h"
#include "vr_extension_provider.h"
#include "vr_game_console.h"
#include "vr_game_ini.h"
#include "vr_lens_mask.h"
#include "vr_device_probe.h"
#include "vr_game_space.h"
#include "vr_gamepad_head.h"
#include "vr_gamepad_hook.h"
#include "vr_menu_cursor.h"
#include "vr_openvr_backend.h"
#include "vr_openxr_backend.h"
#include "vr_hand_fingers.h"
#include "vr_options_file.h"
#include "vr_options_menu.h"
#include "vr_power_armor.h"
#include "vr_pa_helmet.h"
#include "vr_climb.h"
#include "vr_stereo_renderer.h"
#include "vr_body.h"
#include "vr_hdr_scrub.h"
#include "vr_npc_touch.h"
#include "vr_melee_swing.h"
#include "vr_magazine.h"
#include "vr_pipboy_gaze.h"
#include "vr_holsters8.h"
#include "vr_vis_holsters.h"
#include "vr_offhand.h"
#include "vr_havok_fire_lock.h"
#include "vr_filthy_snacks.h"
#include "vr_creature_ride.h"
#include "vr_wounds.h"
#include "vr_growth_diag.h"
#include "vr_settings_dump.h"
#include "vr_bleeding.h"
#include "vr_system.h"
#include "vr_bullet_time.h"
#include "vr_body_match.h"
#include "vr_seated_stand.h"   // 06/12 (seated -> standing)
#include "vr_live_pipboy.h"
#include "vr_pipboy_glass.h"
#include "vr_pipboy_always_on.h"
#include "vr_fsr.h"
#include "vr_fog.h"
#include "vr_fsr2.h"
#include "vr_fsr3.h"   // 11/12 (fsr31shaders-1112): vrFsr3SetNativeShadersModwvr
#include "vr_actor_mask.h"   // 05/12 round 3
#include "vr_gpu_pass.h"   // 10/12 (gpupass1012)
#include "vr_upscaler_host.h"
#include "vr_mask_diag.h"
#include "vr_grab.h"
#include "vr_body_slots.h"
#include "vr_crash_log.h"
#include "vr_teammate_guard.h"
#include "vr_titan_sounds.h"
#include "vr_scope.h"
#include "vr_weapon_tables.h"
#include "vr_aircraft.h"
#include "vr_jet.h"
#include "vr_weapon_hand.h"
#include "vr_body_tracking.h"
#include "vr_weapon_types.h"
#include "vr_manual_reload.h"
#include "vr_reload_styles.h"
#include "vr_decals.h"
#include "vr_self_hit.h"
#include "vr_head_look.h"
#include "vr_warthog_diag.h"
#include "vr_car_model.h"
#include "vr_own_car.h"
#include "vr_own_tank.h"   // 05/12: the personal tanks
#include "vr_drivables.h"
#include "vr_ride_comfort.h"
#include "vr_thermal.h"
#include "vr_door_gun.h"
#include "vr_thermal_heat.h"
#include "vr_plane_physics.h"
#include "vr_controller_pad.h"
#include "vr_flashlight.h"
#include "vr_gun_rattle.h"
#include "vr_titan_jump.h"
#include "vr_trigger_hands.h"   // 07/12 (gatilho0712)
#include "vr_gun_loose.h"       // 07/12 (armasolta0712)
#include "vr_punch_feel.h"      // 07/12 (spidy0712)
#include "vr_melee_ai.h"         // 07/12 (npcfrente0712)
#include "vr_slot_motion.h"   // 07/12 (heli0712)
#include "vr_second_eye_replay.h"   // 10/12 (replay1012)
#include "vr_yaw_warp.h"   // 10/12 (yawwarp1012)

namespace dxvk {

  void vrSetParachutePipBoyFirst(bool on);
  void vrOffscreenUiSplitConfigure(bool on);   // vr_console_screen.cpp (07/12 perf0712b)
  void vrGrowthOursConfigure(bool on);         // vr_growth_diag.cpp (07/12 perf0712b)
  void vrBlockHitchRuntimeBudget(int32_t lines);   // vr_stereo_renderer.cpp (07/12 perf0712b)
  void vrSetOpenXrInputNoWait(bool on, const char* by);   // vr_openxr_backend.cpp (07/12 perf0712c)
  void vrSetArmsShoulderNearHand(bool on);
  // 04/12: vr_weapon_hand.cpp (d3d9.vrArmsAircraftBodyShoulders)
  void vrSetArmsAircraftBodyShoulders(bool on);
  // 13/11: vr_titan_grant.cpp (d3d9.vrCallItemsRecheck)
  void vrTitanGrantRecheck(bool on);
  // 13/11: vr_titan_wheel.cpp (d3d9.vrTitanWheel, d3d9.vrTitanWheelRange)
  void vrTitanWheelConfigure(bool on, float range);
  // 14/11: B near our BT (d3d9.vrTitanWheelButton, ButtonRange, Hint, MenuRow)
  void vrTitanWheelConfigureButton(bool button, float range, bool hint, bool menuRow);
  // 30/11: vr_vehicle_menu.cpp (d3d9.vrVehicleMenu, d3d9.vrVehicleMenuChord, d3d9.vrVehicleMenuAhead)
  void vrVehicleMenuConfigure(bool on, bool chord, float ahead);
  // 04/12: the vehicle menu's and the VR menu's terminal look (vr_term_style.cpp): d3d9.vrVehicleMenuStyle, d3d9.vrOptionsMenuStyle
  void vrVehicleMenuSetStyle(bool terminal);
  void vrQuickMenuSetStyle(bool terminal);
  // 02/12: vr_foreign_menu.cpp (d3d9.vrForeignMenuPanel, d3d9.vrForeignMenuInput, d3d9.vrForeignMenuDistance, d3d9.vrForeignMenuWidth)
  void vrForeignMenuConfigure(bool panel, bool input, float distance, float width);
  // 05/12: vr_foreign_menu.cpp, Y + right stick click opens New Vegas Drivables' F10 menu (d3d9.vrDrivablesMenuChord)
  void vrForeignMenuConfigureChord(bool on);

  extern float g_vrActorLodBias;   // d3d9_device.cpp
  extern bool g_vrComfortEffects;  // vr_render_passes.cpp
  void vrMeleeSetDamage(uint32_t percent);   // vr_melee_swing.cpp


  // 29/10: the game's depth bias multiplier (d3d9_device.cpp)
  extern float g_vrDepthBiasScale;
  extern bool  g_vrForceAlphaToCoverage;

  // d3d9.vrRenderScale, read with the other VR options
  static float g_vrRenderScale = 1.0f;
  // 19/11: FSR 3.1's output per side over the headset's eye (the menu's Resolution, a percentage of the area)
  static float g_vrOutputScale = 1.0f;
  // 08/12 (fsr4-0812): "Imagem: como o MODWVR (FSR 4)" chosen for this start (its % a side is of MODWVR's base eye, made area-equivalent in chooseResolution)
  static bool  g_vrMwImage = false;
  static std::string g_vrMwBase = "2987 2240";   // d3d9.vrModwvrImageBase
  // 08/12 (eyeshape0812): d3d9.vrModwvrEyeShape wanted (only with the MODWVR image mode through the external host); chooseResolution decides
  static bool  g_vrMwEyeShape = false;
  // 11/12 (fsr31nativo-1112): d3d9.vrFsr31Native: MODWVR's native FSR 3.1.4 in the game; his base eye for the output's HEIGHT
  static bool  g_vrFsr31Native = false;
  static std::string g_vrFsr31NativeBase = "2960 2220";   // d3d9.vrFsr31NativeBase (his 160 %: 2368x1776 drawn, 4736x3552 out)
  // 27/11 (user: "faça igual o MODWVR, manda a imagem grande"; MODWVR hands the runtime its eye pictures at the size it makes
  // them, modwvr-INDICE.md 27/11): d3d9.vrSubmitFullSize, and whether FSR 1's eye images are made larger than the headset's
  static bool g_vrSubmitFullSize = true;
  static bool g_vrFsr1FullSize = false;


  // 27/10 (the game's threads switched on in Fallout.ini, and the file found put back after): what the game was given
  // at its start, from the files in My Games
  static void logGameThreadSettings() {
    const char* profile = std::getenv("USERPROFILE");

    if (!profile)
      return;

    const char* keys[] = { "bUseThreadedAI", "bUseThreadedMorpher", "bUseThreadedBlood", "bUseThreadedParticleSystem",
      "bUseThreadedTempEffects", "bMultiThreadAudio", "iNumHavokThreads", "bUseBackgroundFileLoader", "bBackgroundLoadLipFiles" };

    for (const char* file : { "Fallout.ini", "FalloutPrefs.ini" }) {
      std::string path = std::string(profile) + "\\Documents\\My Games\\FalloutNV\\" + file;
      FILE* f = std::fopen(path.c_str(), "rb");

      if (!f)
        continue;

      std::string found;
      char line[512];

      while (std::fgets(line, sizeof(line), f)) {
        for (const char* key : keys) {
          size_t length = std::strlen(key);

          if (!std::strncmp(line, key, length) && line[length] == '=') {
            std::string value = line + length + 1;
            value.erase(value.find_last_not_of("\r\n ") + 1);
            found += str::format(found.empty() ? "" : ", ", key, " ", value);
          }
        }
      }

      std::fclose(f);
      Logger::info(str::format("VR: The game's threads in ", file, ": ", found.empty() ? std::string("none set") : found));
    }
  }


  void vrSetCarryWeightBase(float base);  // vr_weapon_hand.cpp

  static std::unique_ptr<VrSystem> g_vrSystem;
  static bool                      g_vrInitialized = false;


  namespace {

    std::wstring lowercase(std::wstring text) {
      for (wchar_t& c : text)
        c = wchar_t(std::towlower(c));
      return text;
    }

    /**
     * \brief Logs the modules loaded from outside the Windows folder
     *
     * Script extenders, plugins and other graphics wrappers (ENB, ReShade)
     * can change the camera or the image, so their presence is part of
     * what a distortion report needs.
     */
    void logLoadedModules() {
      WCHAR windows[MAX_PATH] = { };
      UINT length = GetSystemWindowsDirectoryW(windows, MAX_PATH);
      std::wstring windowsPath = lowercase(std::wstring(windows, length < MAX_PATH ? length : 0));

      HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);

      if (snapshot == INVALID_HANDLE_VALUE)
        return;

      std::string list;
      MODULEENTRY32W entry = { };
      entry.dwSize = sizeof(entry);

      for (BOOL found = Module32FirstW(snapshot, &entry); found; found = Module32NextW(snapshot, &entry)) {
        std::wstring path = lowercase(entry.szExePath);

        if (!windowsPath.empty() && path.compare(0, windowsPath.size(), windowsPath) == 0)
          continue;

        if (!list.empty())
          list += ", ";

        list += str::fromws(entry.szExePath);
      }

      CloseHandle(snapshot);
      Logger::info(str::format("VR: Modules loaded outside the Windows folder: ", list));
    }

  }


  namespace {

    // 12/11 (a game that would not close kept the VR session and the next launch had no VR): another FalloutNV.exe alive
    // is logged at the start with its window (never ended here)
    BOOL CALLBACK windowOfProcess(HWND window, LPARAM param) {
      auto* wanted = reinterpret_cast<std::pair<DWORD, bool>*>(param);
      DWORD pid = 0;
      GetWindowThreadProcessId(window, &pid);

      if (pid == wanted->first && IsWindowVisible(window))
        wanted->second = true;

      return TRUE;
    }

    void noteOtherGameProcess() {
      HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);

      if (snapshot == INVALID_HANDLE_VALUE)
        return;

      PROCESSENTRY32 entry = { };
      entry.dwSize = sizeof(entry);
      DWORD own = GetCurrentProcessId();

      for (BOOL more = Process32First(snapshot, &entry); more; more = Process32Next(snapshot, &entry)) {
        if (entry.th32ProcessID == own || _stricmp(entry.szExeFile, "FalloutNV.exe"))
          continue;

        std::pair<DWORD, bool> found(entry.th32ProcessID, false);
        EnumWindows(windowOfProcess, reinterpret_cast<LPARAM>(&found));
        Logger::warn(str::format("VR: Another FalloutNV.exe is running (pid ", entry.th32ProcessID, ", window ", found.second ? "yes" : "no",
          ") - VR may not start until it is closed"));
      }

      CloseHandle(snapshot);
    }

  }


  VrSystem::VrSystem(std::unique_ptr<IVRBackend> backend, bool showPreview,
    const VrPanelConfig& panel, const VrTurnConfig& turn, bool weaponInHand, bool headsetResolution,
    const VrGameTimerConfig& timer, const VrRenderPassConfig& passes, const VrDeveloperConfig& developer,
    const VrSwingConfig& swing)
  : m_backend(std::move(backend)),
    m_extensionProvider(std::make_unique<VrExtensionProvider>(*m_backend)),
    m_showPreview(showPreview),
    m_panelConfig(panel),
    m_turnConfig(turn),
    m_weaponInHand(weaponInHand),
    m_timerConfig(timer),
    m_passConfig(passes),
    m_developerConfig(developer),
    m_swingConfig(swing),
    m_headsetResolution(headsetResolution) {
    noteOtherGameProcess();
    vrInstallCrashLog();
    vrInstallTeammateGuard();
    vrInstallLimbSlotGuard();
  }


  VrSystem::~VrSystem() {
    // 12/11 (the game stays alive after closing, holding the VR session): at the DLL's detachment (the loader's lock held)
    // nothing of the VR session is torn down (and nothing is logged: the log's own lock may be held by a thread already gone): its threads and the runtime are gone or cannot be waited for (as d3d9_device.cpp)
    if (this_thread::isInModuleDetachment()) {
      return;
    }

    detachDevice();
  }


  namespace {

    // 28/10: the player's body from the options' profile
    void applyBodyMatch(const VrOptions& options) {
      const VrOptions::Profile& profile = options.profiles[std::min(options.profile, VrProfileCount - 1)];
      VrBodyMatch match;
      match.calibrated     = profile.calibrated && profile.eyeHeight > 1.0f;

      if (match.calibrated && profile.eyeHeight < 1.45f) {
        static float said = 0.0f;

        if (std::abs(said - profile.eyeHeight) > 0.001f) {
          said = profile.eyeHeight;
          Logger::warn(str::format("VR: Body: this player's saved eyes are ", profile.eyeHeight, " m, under 1.45 m (a seated take saved as a standing one): the calibration is not used (no 10 % scale-up, the view's height from the head); "
            "calibrate again standing"));
        }
      }

      match.seated         = options.seated;
      match.eyeHeight      = profile.eyeHeight;
      match.shoulderHeight = profile.shoulderHeight;
      match.span           = profile.span;
      match.aimPitch       = VrAimAngleValues[std::min(profile.aimAngle, VrAimAngleSteps - 1)];
      match.worldSize      = VrWorldSizeValues[std::min(profile.worldSize, VrWorldSizeSteps - 1)];
      vrSetBodyMatch(match);
    }

  }


  void VrSystem::initialize() {
    if (g_vrInitialized)
      return;

    g_vrInitialized = true;

    Config config = Config::getUserConfig();
    config.merge(Config::getAppConfig(env::getExePath()));

    std::string name = env::getEnvVar("DXVK_VR_BACKEND");

    if (name.empty())
      name = config.getOption<std::string>("d3d9.vrBackend", "off");

    if (name == "off" || name.empty())
      return;

    // 29/10 (user, Quest 3: the shoulders tracked for real): the headset's body tracking through our OpenXR layer,
    // asked before OpenComposite's loader starts
    // 22/11: the same layer suggests Touch's bindings for the Steam Frame's controllers, remapped (d3d9.vrSteamFrame)
    // 01/12 (Frame Gen below OpenComposite, stage L1: the layer passes the frame calls through and logs them)
    vrSetFrameGenLayer(name == "openvr" && config.getOption<bool>("d3d9.vrFrameGenLayer", false));
    vrSetFrameGenLayerGenerate(config.getOption<bool>("d3d9.vrFrameGenLayerGenerate", false), "d3d9.vrFrameGenLayerGenerate");
    vrSetFrameGenLayerTint(config.getOption<bool>("d3d9.vrFrameGenLayerTint", false));
    vrSetFrameGenLayerGenerated(config.getOption<bool>("d3d9.vrFrameGenLayerGenerated", true));
    vrSetFrameGenVirtual(config.getOption<bool>("d3d9.vrFrameGenVirtual", false));
    vrSetFrameGenVirtualGenerate(config.getOption<bool>("d3d9.vrFrameGenVirtualGenerate", false), "d3d9.vrFrameGenVirtualGenerate");
    // 01/12 (X2): MODWVR's frame gen on the OpenXR backend's fill thread (d3d9.vrBackend = openxr only)
    vrSetOpenXrFrameGen(name == "openxr" && config.getOption<bool>("d3d9.vrOpenXrFrameGen", false), "d3d9.vrOpenXrFrameGen");
    // 02/12: the OpenXR backend's real hand tracking (controllers put down: the fingers and the hand from XR_EXT_hand_tracking) and the Touch's thumbrest
    vrSetHandTrackingOn(config.getOption<bool>("d3d9.vrHandTracking", true), "d3d9.vrHandTracking");
    vrSetThumbrestTouchOn(config.getOption<bool>("d3d9.vrThumbrestTouch", true), "d3d9.vrThumbrestTouch");
    {
      VrHandTrackingTuning& ht = vrHandTrackingTuning();
      ht.smoothing  = std::clamp(config.getOption<float>("d3d9.vrHandTrackingSmoothing", 0.5f), 0.0f, 0.95f);
      ht.strength   = std::clamp(config.getOption<float>("d3d9.vrHandTrackingStrength", 1.0f), 0.0f, 1.0f);
      ht.thumbBase  = std::clamp(config.getOption<float>("d3d9.vrHandTrackingThumbBase", 0.35f), 0.0f, 1.0f);
      ht.flipPalm   = config.getOption<bool>("d3d9.vrHandTrackingFlipPalm", false);
      ht.palmOffset = std::clamp(config.getOption<float>("d3d9.vrHandTrackingPalmOffset", 0.03f), -0.1f, 0.1f);
      ht.pitch      = std::clamp(config.getOption<float>("d3d9.vrHandTrackingPitch", 0.0f), -90.0f, 90.0f);
    }
    vrBodyTrackingPrepare(name == "openvr" && config.getOption<bool>("d3d9.vrBodyTracking", true),
      name == "openvr" && config.getOption<bool>("d3d9.vrSteamFrame", true));

    std::unique_ptr<IVRBackend> backend = vrCreateBackend(name);

    if (!backend) {
      Logger::err(str::format("VR: Backend '", name, "' is unknown or not available, VR is disabled"));
      return;
    }

    Logger::info(str::format("VR: Using backend '", backend->name(), "'"));

    // The emulator has no headset to look through, so it shows a window by default
    bool showPreview = config.getOption<bool>("d3d9.vrPreviewWindow", name == "emulator");

    VrPanelConfig panel;
    panel.distance = config.getOption<float>("d3d9.vrPanelDistance", panel.distance);
    panel.width    = config.getOption<float>("d3d9.vrPanelWidth",    panel.width);
    panel.hudDistance = config.getOption<float>("d3d9.vrHudDistance", panel.hudDistance);
    panel.hudWidth    = config.getOption<float>("d3d9.vrHudWidth",    panel.hudWidth);
    panel.hudHeight   = config.getOption<float>("d3d9.vrHudHeight",   panel.hudHeight);
    panel.hudMessagesOffset = config.getOption<float>("d3d9.vrHudMessagesOffset", panel.hudMessagesOffset);

    VrTurnConfig turn;
    turn.smooth      = config.getOption<bool>("d3d9.vrSmoothTurn", turn.smooth);
    turn.snapAngle   = config.getOption<float>("d3d9.vrSnapTurnAngle", turn.snapAngle);
    turn.smoothSpeed = config.getOption<float>("d3d9.vrSmoothTurnSpeed", turn.smoothSpeed);

    // What the player picked on the options page overrides dxvk.conf
    VrOptions options;
    options.smoothTurn      = turn.smooth;
    options.smoothTurnSpeed = turn.smoothSpeed;
    options.pipBoyScale     = std::min(std::max(config.getOption<float>("d3d9.vrPipBoyScale", options.pipBoyScale),
      VrPipBoyScaleMin), vrPipBoyStepToScale(VrPipBoyScaleSteps - 1));
    options.manualReload    = config.getOption<bool>("d3d9.vrManualReload", options.manualReload);
    options.physicalSneak   = config.getOption<bool>("d3d9.vrPhysicalSneak", options.physicalSneak);
    VrOptionsFile::load(options);
    turn.smooth      = options.smoothTurn;
    turn.smoothSpeed = options.smoothTurnSpeed;
    vrYawWarpSetSmoothTurn(turn.smooth);   // 10/12 (yawwarp1012)

    if (auto* emulator = dynamic_cast<VrEmulatorBackend*>(backend.get())) {
      VrEmulatorKeyboard keyboard;
      emulator->setInputSource([keyboard] {
        return vrMergeInput(keyboard.sample(), VrGamepadHook::headInput());
      });

      VrGamepadHook::Options gamepad;
      gamepad.virtualPad  = config.getOption<bool>("d3d9.vrVirtualGamepad", true);
      gamepad.headControl = config.getOption<bool>("d3d9.vrGamepadHead", true);

      if (gamepad.virtualPad || gamepad.headControl)
        VrGamepadHook::install(gamepad);
    } else {
      // A headset session can come with a gamepad the player never touches
      // (Steam's virtual controllers), which takes the mouse cursor away.
      // The VR controllers take its place while they are in use.
      VrGamepadHook::Options gamepad;
      gamepad.hidePad     = config.getOption<bool>("d3d9.vrHideGamepad", true);
      gamepad.controllers = config.getOption<bool>("d3d9.vrControllers", true);

      // The controllers point at the menu panel with the game's cursor
      if ((gamepad.hidePad || gamepad.controllers) && VrGamepadHook::install(gamepad) && gamepad.controllers)
        VrMenuCursor::install();
    }

    bool weaponInHand = config.getOption<bool>("d3d9.vrWeaponInHand", true);

    // 26/10: the player's own body under the headset (VRIK, Titanfall 2 VR)
    vrSetBodyEnabled(config.getOption<bool>("d3d9.vrBody", true));
    // 01/12 (MODWVR 1.2 "Camera Tracking"): False = the body from the headset and the controllers only (the tracked body left out)
    vrSetBodyCameraTracking(config.getOption<bool>("d3d9.vrBodyCameraTracking", true), "d3d9.vrBodyCameraTracking");
    vrSetBodyBehind(config.getOption<float>("d3d9.vrBodyBehind", 12.0f) / 100.0f);
    // 29/11 (log ff40-corpo: seated, the head 1.304 m over the flat 1.30 m line for 3 s = 'standing', the eyes 36 cm under the game camera)
    vrSetPostureStandGuard(config.getOption<bool>("d3d9.vrPostureStandGuard", true));
    // 29/11 (same log: 'Visao acima do corpo' -10 cm -> 40 cm by one more press of <): the body rows stop at their ends
    vrSetMenuBodyNoWrap(config.getOption<bool>("d3d9.vrMenuBodyNoWrap", true));
    vrSetBodyFreeNeck(config.getOption<bool>("d3d9.vrBodyFreeNeck", false));
    // 01/12 (MODWVR 1.2's full body: the head turns alone, the torso late and slowly; modwvr12-corpo.md stage 1): code default False
    vrSetBodyTurnModwvrTune(config.getOption<float>("d3d9.vrBodyTurnHardDeg", 85.0f), config.getOption<float>("d3d9.vrBodyTurnMaxDegS", 100.0f),
      config.getOption<float>("d3d9.vrBodyTurnRecenterSec", 1.5f), config.getOption<float>("d3d9.vrBodyTurnRecenterDeg", 25.0f),
      config.getOption<float>("d3d9.vrBodyTurnStopShortDeg", 20.0f));
    vrSetBodyTurnModwvr(config.getOption<bool>("d3d9.vrBodyTurnModwvr", false), "d3d9.vrBodyTurnModwvr");
    // 01/12 (MODWVR 1.2 stage 2): the pelvis and legs behind the torso, planted feet and steps (needs vrBodyTurnModwvr)
    vrSetBodyLegSteps(config.getOption<bool>("d3d9.vrBodyLegSteps", false), "d3d9.vrBodyLegSteps");
    // 01/12 (user: the neck's hole seen on steps and falls): the body's head held under the eyes on foot, every frame
    vrSetBodyNeckLock(config.getOption<bool>("d3d9.vrBodyNeckLock", false), "d3d9.vrBodyNeckLock");
    // 06/12 (user, seated: standing up raised the character): the view held at the character's standing eyes when he stands (vr_seated_stand.h)
    vrSetSeatedStandAuto(config.getOption<bool>("d3d9.vrSeatedStandAuto", true), config.getOption<float>("d3d9.vrSeatedStandRiseCm", 20.0f));
    // 02/12 (user: the legs' delay walking and jumping; log 6307: 313 switches of the legs' mode from the in-air test): see vr_body.h
    vrSetBodyLegsTune(config.getOption<bool>("d3d9.vrBodyAirFilter", true), config.getOption<float>("d3d9.vrBodyAirDelay", 0.15f),
      config.getOption<bool>("d3d9.vrBodyLegBlend", true), config.getOption<bool>("d3d9.vrBodyLegsFollowWalk", true),
      config.getOption<bool>("d3d9.vrBodyLegsStickTurn", true));
    vrSetBodyLieNeck(config.getOption<float>("d3d9.vrLieNeckDeg", 55.0f));
    // 13/11 (user: a new game, the body bugged out of Doc Mitchell's house until a dialogue): the game's camera pulled toward a stale Camera3rd
    vrSetCameraStaleFix(config.getOption<bool>("d3d9.vrCameraStaleFix", true));
    // 13/11 (user: lying in Doc Mitchell's bed / sleeping: the body must lie on the bed; the clothes black or missing after a new game)
    vrSetBedLie(config.getOption<bool>("d3d9.vrBedLie", true));
    // 14/11 (online: spikes from the hands after a revive; the skeleton left where the ragdoll lay, 12-63 m away)
    vrSetBodyHideStray(config.getOption<bool>("d3d9.vrBodyHideStray", true));
    // 14/11: the root of it: the game's get-up run for him (its knock machine skips the player in first person)
    vrSetBodyStrayGetUp(config.getOption<bool>("d3d9.vrBodyStrayGetUp", true));
    vrSetBodyPartsRefresh(config.getOption<bool>("d3d9.vrBodyPartsRefresh", true));
    vrSetBodyPartsCensus(config.getOption<bool>("d3d9.vrBodyPartsCensus", false));   // 06/12 (perf): 62-87 ms each census
    vrSetLieCrawlSpeed(config.getOption<float>("d3d9.vrLieCrawlSpeed", 0.75f));
    vrSetPipBoyFaceAssist(config.getOption<bool>("d3d9.vrPipBoyFaceAssist", false));
    vrSetPipBoyOpenPresent(config.getOption<bool>("d3d9.vrPipBoyOpenPresent", false));
    // 13/11 (user: on the parachute, the Pip-Boy opened, the hand goes off and stretches): its view from behind put aside while it is up
    vrSetParachutePipBoyFirst(config.getOption<bool>("d3d9.vrParachutePipBoyFirst", true));
    // 13/11 (user: the hand out of place and stretched on the parachute / out of the Vertibird): the body's shoulders by the hands
    vrSetArmsShoulderNearHand(config.getOption<bool>("d3d9.vrArmsShoulderNearHand", true));
    // 04/12 (user: "ao abrir o Pip-Boy no helicoptero minha MAO buga"; the arm from the game's shoulder 1.2 m off, stretched): piloting our
    // aircraft the arms always from the body's shoulders. False = the 1.2 m rule as before
    vrSetArmsAircraftBodyShoulders(config.getOption<bool>("d3d9.vrArmsAircraftBodyShoulders", true));
    // 13/11 11:49 (hang, Pip-Boy open and walking, 12 AI threads): the main thread in the rendered menu's path
    // (0x8707C0 -> 0x871A50 -> InterfaceManager LastMinuteUpdate 0x713C70) waited for the AI threads forever (0x8C7A70,
    // only when the setting at 0x11C3EA8 > 1); one AI thread spun on a renderer lock (0x40FBF0 from 0xE71E40). The
    // 28/10 hangs again: back to True (False = the 12/11 perf test, the AI's own thread count)
    vrSetLivePipBoyOneAiThread(config.getOption<bool>("d3d9.vrLivePipBoyOneAiThread", true));
    // 22/11 (crashes 14:32 / 14:35 applying a weapon mod, Weapons of the New Millenia): FNVVR's inventory list rebuild
    // freed the Item Mod menu's entry (0x011D9F58); it waits while that menu (or Repair) holds one. False: as before
    vrSetItemModGuard(config.getOption<bool>("d3d9.vrItemModGuard", true));
    // 14/11 (user: "I can't raise my arm without it already activating"; MODWVR never opens it by the arm): the Pip-Boy opens only with the
    // right hand within ...OpenReach (m) of the left wrist's screen AND the right trigger pressed. False: the 12/11 ways (wrist / look / hand alone)
    vrSetPipBoyOpenButton(config.getOption<bool>("d3d9.vrPipBoyOpenNeedsButton", true), config.getOption<float>("d3d9.vrPipBoyOpenReach", 0.15f));
    vrSetPipBoyNoFire(config.getOption<bool>("d3d9.vrPipBoyNoFire", true));
    // 14/11 (user: "copy it"): MODWVR 1.1.5's eight numbered holsters (fnvvr\holsters8.ini) and hold A / X to use what is pulled out
    vrSetSlotBallOptions(config.getOption<bool>("d3d9.vrSlotBallsPerEye", false), config.getOption<bool>("d3d9.vrSlotBallsDiag", false));
    vrSetHolsters8BodyYaw(config.getOption<bool>("d3d9.vrHolsters8BodyYaw", true));
    // 20/11: the holsters' purple spheres off (their numbers and names stay)
    vrSetHolsterSpheres(config.getOption<bool>("d3d9.vrHolsterSpheres", false));
    // 01/12 (MODWVR 1.2 "Fov Render"): FSR 1's EASU only inside a window round the eye's middle (0 = off, the code default; his own default is 65; angles his 30 each)
    {
      std::string angles = config.getOption<std::string>("d3d9.vrFovRenderAngles", "30 30 30 30");
      float a[4] = { 30.0f, 30.0f, 30.0f, 30.0f };
      std::sscanf(angles.c_str(), "%f %f %f %f", &a[0], &a[1], &a[2], &a[3]);
      vrFsrSetFovRenderAngles(a[0], a[1], a[2], a[3]);
      vrFsrSetFovRender(config.getOption<int32_t>("d3d9.vrFovRender", 0), "d3d9.vrFovRender");
      vrFsrSetSightFovRender(config.getOption<int32_t>("d3d9.vrFovRenderSight", 50));   // 08/12 (marks1649-0812)
    }
    // 01/12 (MODWVR 1.2): a hand inside a numbered holster / the backpack zone buzzes (0.04 for 0.1 s every 90 ms, his fn 0x10262a60)
    vrSetHolsterInsideHaptic(config.getOption<bool>("d3d9.vrHolsterInsideHaptic", true), config.getOption<float>("d3d9.vrHolsterInsideHapticAmp", 0.04f));
    vrOffhandConfigure(config.getOption<bool>("d3d9.vrDualWield", true));
    // 08/12 (crash0812b): our own Fire calls (second gun, hand throw) hold the game's Havok update section (crash 0x00CFE112)
    vrHavokFireLockConfigure(config.getOption<bool>("d3d9.vrHavokFireLock", true));
    // 19/11 (MODWVR 1.1.6): a melee weapon as the second weapon, in the left hand
    vrDualMeleeConfigure(config.getOption<bool>("d3d9.vrDualMelee", true));
    // 19/11 (MODWVR 1.1.6): the left hand on a gun exactly as MODWVR puts it
    vrLeftHandExactConfigure(config.getOption<bool>("d3d9.vrLeftHandModwvrExact", true));
    {
      // 17/11: a nudge on the second gun in the left hand, in the controller's axes: "pitch yaw roll" degrees and "x y z" cm (quoted in d3d9.conf)
      std::string leftRotText    = config.getOption<std::string>("d3d9.vrOffhandLeftRot", "0 0 0");
      std::string leftOffsetText = config.getOption<std::string>("d3d9.vrOffhandLeftOffset", "0 0 0");
      VrVector3 leftRot = { }, leftOffset = { };
      std::sscanf(leftRotText.c_str(), "%f %f %f", &leftRot.x, &leftRot.y, &leftRot.z);
      std::sscanf(leftOffsetText.c_str(), "%f %f %f", &leftOffset.x, &leftOffset.y, &leftOffset.z);
      vrOffhandLeftTune(leftRot, leftOffset);
      vrLeftGunMirrorConfigure(config.getOption<bool>("d3d9.vrLeftGunMirror", true));
      vrLeftGunPoseConfigure(config.getOption<bool>("d3d9.vrLeftGunMirrorPose", true), config.getOption<bool>("d3d9.vrLeftGunReload", true));
    }
    vrHolsters8Configure(config.getOption<bool>("d3d9.vrHolsters8", true), config.getOption<bool>("d3d9.vrHoldUseItems", true));

    // 07/12 (user: the add-on Visible Holsters v1.0.3 written again in FNVVR): the weapons kept on the body shown where they are kept
    // (vr_vis_holsters.cpp). d3d9.vrVisHolster<Name>, the add-on's INI defaults; the VR menu's "Armas no corpo" rows win (fnvvrr_visholsters_saved.ini)
    for (uint32_t i = 0; i < vrVisHolsterSettingCount(); i++) {
      std::string key = std::string("d3d9.vrVisHolster") + vrVisHolsterSettingName(i);
      float fallback = vrVisHolsterSettingDefault(i);
      float v = vrVisHolsterSettingIsBool(i) ? (config.getOption<bool>(key.c_str(), fallback >= 0.5f) ? 1.0f : 0.0f)
                                             : config.getOption<float>(key.c_str(), fallback);
      vrVisHolstersConfigureValue(i, v);
    }

    vrVisHolstersConfigured();
    // 14/11: Filthy Casual TTR (nikamigaming-create, MIT; vr_filthy_snacks.cpp): a holster's pulled item drawn in the hand, food / drink to
    // the mouth, a pulled Stimpak to the neck's stab, empty bottles left in the hand, bottles breaking on hard hits
    vrFilthySnacksConfigure(config.getOption<bool>("d3d9.vrHolsterItemModel", true), config.getOption<bool>("d3d9.vrSnacksMouth", true),
      config.getOption<bool>("d3d9.vrSnacksStimHandoff", true), config.getOption<bool>("d3d9.vrEmptyBottles", true),
      config.getOption<bool>("d3d9.vrBottleSmash", true));
    // 14/11: Filthy Casual TTR's "Ride the wild side" (vr_creature_ride.cpp): Bighorner / Deathclaw, FC's challenge seconds (0 = steer at once)
    vrCreatureRideConfigure(config.getOption<bool>("d3d9.vrRideCreatures", true), config.getOption<float>("d3d9.vrRideBighornerSeconds", 30.0f),
      config.getOption<float>("d3d9.vrRideDeathclawSeconds", 60.0f));
    vrCreatureRideSeatConfigure(config.getOption<float>("d3d9.vrRideEyeHeight", 0.78f), config.getOption<float>("d3d9.vrRideSeatForward", 0.0f));
    // 02/12 (user: the climbing add-on's features in ours; reimplemented in vr_climb.cpp): AP per second hanging and pulling,
    // the roof mantle / rail pull-up, the player moved by velocity inside the game's movement step (False: SetPosEx as before)
    vrClimbConfigure(config.getOption<float>("d3d9.vrClimbHangAP", 0.575f), config.getOption<float>("d3d9.vrClimbPullAP", 5.75f),
      config.getOption<bool>("d3d9.vrClimbMantle", true), config.getOption<bool>("d3d9.vrClimbVelocity", true),
      // 02/12 v2 (user: "I want to climb ANYTHING"; seated, the arm short of the wall): any solid surface, and how far past the hand (cm)
      config.getOption<bool>("d3d9.vrClimbAnySurface", true), config.getOption<float>("d3d9.vrClimbReachCm", 35.0f),
      // 02/12 v4 (user: the right hand never grips, the weapon drawn): a right grip on a surface holsters the weapon to climb
      config.getOption<bool>("d3d9.vrClimbAutoHolster", true));
    // 18/11 (user: Fallout 4's power armor in New Vegas, stage 2): the game's power armour got out of stands in the world; both grips at its chest get in
    vrPowerArmorConfigure(config.getOption<bool>("d3d9.vrPowerArmorEnter", true), config.getOption<float>("d3d9.vrPowerArmorReach", 0.7f),
      config.getOption<float>("d3d9.vrPowerArmorHoldSeconds", 1.0f), config.getOption<float>("d3d9.vrPowerArmorExitBehind", 1.0f));
    // 18/11 stage 2b (user: "click and it opens to get in"): its back opens on a hinge; walking in closes it and wears it
    vrPowerArmorOpenConfigure(config.getOption<bool>("d3d9.vrPowerArmorOpen", true), config.getOption<float>("d3d9.vrPowerArmorOpenDegrees", 155.0f),
      config.getOption<float>("d3d9.vrPowerArmorOpenSeconds", 0.6f), config.getOption<float>("d3d9.vrPowerArmorCloseSeconds", 0.4f),
      config.getOption<bool>("d3d9.vrPowerArmorWalkIn", true), config.getOption<float>("d3d9.vrPowerArmorWalkInSeconds", 0.5f),
      config.getOption<bool>("d3d9.vrPowerArmorTwoHandEnter", true), config.getOption<float>("d3d9.vrPowerArmorCloseAwaySeconds", 3.0f));
    // 18/11 stage 2c (user: "out and in with A, no menu; a better animation")
    vrPowerArmorMoveConfigure(config.getOption<bool>("d3d9.vrPowerArmorAButton", true), config.getOption<float>("d3d9.vrPowerArmorExitHoldSeconds", 1.0f),
      config.getOption<float>("d3d9.vrPowerArmorGlideSeconds", 0.6f), config.getOption<float>("d3d9.vrPowerArmorExitPush", 1.0f),
      config.getOption<float>("d3d9.vrPowerArmorArmsDegrees", 12.0f), config.getOption<float>("d3d9.vrPowerArmorLegsDegrees", 6.0f),
      config.getOption<float>("d3d9.vrPowerArmorHelmetLift", 0.0f), config.getOption<bool>("d3d9.vrPowerArmorSounds", true),
      config.getOption<float>("d3d9.vrPowerArmorGazeRange", 1.5f));
    // 18/11 (user: "third person in the power armour as with BT")
    vrPowerArmorThirdConfigure(config.getOption<bool>("d3d9.vrPowerArmorThirdPerson", true), config.getOption<float>("d3d9.vrPowerArmorThirdBack", 2.4f),
      config.getOption<float>("d3d9.vrPowerArmorThirdUp", 1.9f));
    // 18/11 (test of d699: the camera turned with the body, late frames, no aim, the camera off)
    vrPowerArmorThirdTuning(config.getOption<float>("d3d9.vrPowerArmorThirdYawSlack", 45.0f), config.getOption<float>("d3d9.vrPowerArmorThirdYawRate", 60.0f),
      config.getOption<bool>("d3d9.vrPowerArmorThirdAim", true), config.getOption<bool>("d3d9.vrPowerArmorThirdReticle", true),
      config.getOption<bool>("d3d9.vrPowerArmorThirdFaceAim", true));
    // 18/11 (test of daa2: shots off the dot, holsters, reload, the left stick)
    vrPowerArmorThirdControls(config.getOption<bool>("d3d9.vrPowerArmorThirdNoSpread", true), config.getOption<bool>("d3d9.vrPowerArmorThirdHolsters", true),
      config.getOption<bool>("d3d9.vrPowerArmorThirdGameReload", true), config.getOption<bool>("d3d9.vrPowerArmorThirdStickMove", true),
      config.getOption<float>("d3d9.vrPowerArmorThirdShoulder", 0.35f));
    // 18/11 (test of 1b85: the camera bobbed with bumps and steps; lie down in the third person)
    vrPowerArmorThirdCameraRules(config.getOption<bool>("d3d9.vrPowerArmorThirdSteadyCamera", false), config.getOption<float>("d3d9.vrPowerArmorThirdFloorStep", 0.6f),
      config.getOption<float>("d3d9.vrPowerArmorThirdFloorSpeed", 0.8f), config.getOption<bool>("d3d9.vrPowerArmorThirdLie", true),
      config.getOption<float>("d3d9.vrPowerArmorThirdLieBelow", 0.6f));
    // 18/11 stage 2d (user: "it opens whole", walk in / out in the third person, a dark fade in the first, the scope in the third)
    vrPowerArmorExtraConfigure(config.getOption<float>("d3d9.vrPowerArmorLimbOpenDegrees", 65.0f), config.getOption<bool>("d3d9.vrPowerArmorThirdWalk", true),
      config.getOption<bool>("d3d9.vrPowerArmorFade", true), config.getOption<bool>("d3d9.vrPowerArmorThirdScopeHold", false));
    // 18/11 (user: the game's scope in the third person, print 308)
    vrPowerArmorThirdScopeConfigure(config.getOption<bool>("d3d9.vrPowerArmorThirdScope", true), config.getOption<float>("d3d9.vrPowerArmorThirdScopeDistance", 1.6f),
      config.getOption<float>("d3d9.vrPowerArmorThirdScopeDegrees", 24.0f));
    // 18/11 (test of 3ac6: crouched or lying the character shot sideways)
    // 18/11 (PvP test of 8faa: "it walks sideways and shoots sideways"): off by default, the body faces the aim itself
    vrPowerArmorThirdGunConfigure(config.getOption<bool>("d3d9.vrPowerArmorThirdGunFace", false));
    // 06/12 (the Titans of the New West's ideas, our code; C:\src\fnv-re\titans-tnw2-analise.md): the armour's weight (vrPowerArmorWeight)
    vrPowerArmorWeightConfigure(config.getOption<bool>("d3d9.vrPowerArmorNoFallDamage", true), config.getOption<bool>("d3d9.vrPowerArmorImpact", true),
      config.getOption<bool>("d3d9.vrPowerArmorStepRumble", true), config.getOption<float>("d3d9.vrPowerArmorImpactMinDrop", 5.0f),
      config.getOption<float>("d3d9.vrPowerArmorImpactRadius", 5.0f), config.getOption<float>("d3d9.vrPowerArmorImpactDamage", 65.0f),
      config.getOption<float>("d3d9.vrPowerArmorImpactForce", 16.0f), config.getOption<bool>("d3d9.vrPowerArmorImpactBurst", false));
    // 06/12: the power armour helmet's inside (vr_pa_helmet.cpp; the add-on's defaults)
    vrPaHelmetConfigure(config.getOption<bool>("d3d9.vrPaHelmet", true), config.getOption<bool>("d3d9.vrPaHelmetGlass", true),
      config.getOption<float>("d3d9.vrPaHelmetScale", 2.0f), config.getOption<float>("d3d9.vrPaHelmetOffsetRight", 0.0f),
      config.getOption<float>("d3d9.vrPaHelmetOffsetForward", -8.0f), config.getOption<float>("d3d9.vrPaHelmetOffsetUp", 1.5f),
      config.getOption<float>("d3d9.vrPaHelmetPitch", -7.0f), config.getOption<float>("d3d9.vrPaHelmetYaw", 0.0f), config.getOption<float>("d3d9.vrPaHelmetRoll", 0.0f),
      config.getOption<bool>("d3d9.vrPaHelmetLookLimits", true), config.getOption<float>("d3d9.vrPaHelmetLookDown", 40.0f),
      config.getOption<float>("d3d9.vrPaHelmetLookUp", 40.0f), config.getOption<float>("d3d9.vrPaHelmetLookSide", 60.0f),
      config.getOption<bool>("d3d9.vrPaHelmetInertia", true), config.getOption<float>("d3d9.vrPaHelmetInertiaLag", 0.06f),
      config.getOption<float>("d3d9.vrPaHelmetInertiaMax", 3.0f), config.getOption<float>("d3d9.vrPaHelmetCompassHalf", 60.0f),
      config.getOption<bool>("d3d9.vrPaHelmetCompassFollowHead", true), config.getOption<int32_t>("d3d9.vrPaHelmetForceModel", 0),
      config.getOption<bool>("d3d9.vrPaHelmetEnclaveClean", true));
    // 06/12: the power armour's dashboard (vrPowerArmorDash)
    // 06/12 (user, on seeing it: "ta horrivel nao ta igual do mod original"): OFF by default; the menu row stays to try it
    vrPowerArmorDashConfigure(config.getOption<bool>("d3d9.vrPowerArmorDash", false), config.getOption<float>("d3d9.vrPowerArmorDashAhead", 0.50f),
      config.getOption<float>("d3d9.vrPowerArmorDashBelow", 0.20f), config.getOption<float>("d3d9.vrPowerArmorDashWidth", 0.95f));
    // 13/11 (crash 0x8D5E90 in the Vertibird after a save's load: a freed teammate left in the followers' bark list)
    vrInstallFollowerBarkGuard(config.getOption<bool>("d3d9.vrFollowerBarkGuard", true));
    // 13/11 (crash 0x4596D3 x3 loading autosave.fos in the Online instance: saved with grids 9, loaded with 7)
    vrInstallGridLoadGuard(config.getOption<bool>("d3d9.vrGridLoadGuard", true));
    // 13/11 (the friend's co-op crash 0.5 s after his Pip-Boy closed: a queued SetAngle's form id named a weapon)
    vrInstallQueuedTaskGuard(config.getOption<bool>("d3d9.vrQueuedTaskGuard", true));
    // 13/11 20:24 (crash after leaving the Vertibird: a flying projectile's shooter freed, Projectile::Update called it)
    vrInstallProjectileShooterGuard(config.getOption<bool>("d3d9.vrProjectileShooterGuard", true));
    vrSetPipBoyFrameDiag(config.getOption<bool>("d3d9.vrPipBoyFrameDiag", false));
    // 13/11 (user: the open Pip-Boy's screen washed out next to the closed glass; the Pip-Boy 2500's menu floating apart)
    vrPipBoyGlassConfigure(config.getOption<bool>("d3d9.vrPipBoyOpenScreenOpaque", true),
      config.getOption<bool>("d3d9.vrPipBoyOpenScreenMatchGlass", true),
      config.getOption<bool>("d3d9.vrPipBoyNewScreenOnHeld", false));
    vrSetPipBoyHeldScreenFollow(config.getOption<bool>("d3d9.vrPipBoyHeldScreenFollow", true));
    // 14/11 (online: the other player's two-handed gun drawn by his right controller alone, pointing up): sent as drawn
    vrSetNetTwoHandAim(config.getOption<bool>("d3d9.vrNetTwoHandAim", true));
    vrSetFreelookLean(config.getOption<bool>("d3d9.vrFreelookLean", true));
    // 13/11 (user: flying the Vertibird online, parts of the map vanish): the visibility pass from the eyes' base, not the game's camera
    // 18/11 (the friend: headset off, the PC's mouse frozen, then a close): the desktop's watcher; the mouse released off the head
    vrDesktopKeepAwakeInput(config.getOption<bool>("d3d9.vrKeepAwakeInput", false));   // 05/12 round 10 (perf-0512): before the watcher starts
    vrDesktopWatchStart(config.getOption<bool>("d3d9.vrReleaseMouseOffHead", true));
    vrDesktopUnfocusForHost(config.getOption<bool>("d3d9.vrUpscalerHostUnfocus", true));   // 09/12 (unfocus0912)
    vrSetCullFromEyes(config.getOption<bool>("d3d9.vrCullFromEyes", true),
      config.getOption<float>("d3d9.vrCullFromEyesMargin", 5.0f));
    vrSetTitanFollowDist(config.getOption<float>("d3d9.vrTitanFollowDist", 1000.0f));
    vrSetTitanFollowJump(config.getOption<bool>("d3d9.vrTitanFollowJump", false));
    vrSetTitanFollowRunSpeed(config.getOption<float>("d3d9.vrTitanFollowRunSpeed", 7.0f));
    // 13/11: 0 by default now that the movement rate fix gives TitanFallout's own run back (the push put the steps out of time)
    vrSetTitanPilotRunSpeed(config.getOption<float>("d3d9.vrTitanPilotRunSpeed", 0.0f));
    vrSetTitanSettle(config.getOption<bool>("d3d9.vrTitanSettle", true));
    vrSetTitanLegsOnCockpit(config.getOption<bool>("d3d9.vrTitanLegsOnCockpit", true));
    vrSetTitanLegsBelowHip(config.getOption<bool>("d3d9.vrTitanPilotLegsBelowHip", true));
    vrSetTitanFirstPersonGuard(config.getOption<bool>("d3d9.vrTitanFirstPersonGuard", true));
    vrSetTitanPipBoyDraw(config.getOption<bool>("d3d9.vrTitanPipBoyDraw", true));
    vrSetTitanFirstPersonAlpha(config.getOption<bool>("d3d9.vrTitanFirstPersonAlpha", true));
    vrSetTitanInstantSwap(config.getOption<bool>("d3d9.vrTitanInstantSwap", true));
    vrSetTitanThirdShooting(config.getOption<bool>("d3d9.vrTitanThirdShots", true), config.getOption<float>("d3d9.vrTitanFireArc", 100.0f),
      config.getOption<bool>("d3d9.vrTitanThirdAimPose", true), config.getOption<bool>("d3d9.vrTitanThirdReticleSmooth", true),
      config.getOption<float>("d3d9.vrTitanThirdReticleFar", 60.0f));
    vrSetTitanThirdGun(config.getOption<bool>("d3d9.vrTitanThirdGunAim", true), config.getOption<float>("d3d9.vrTitanThirdGunAimMax", 20.0f),
      config.getOption<bool>("d3d9.vrTitanShotClear", true), config.getOption<bool>("d3d9.vrTitanThirdReload", true));
    vrSetTitanThirdBody(config.getOption<bool>("d3d9.vrTitanThirdTorso", true), config.getOption<float>("d3d9.vrTitanThirdTorsoMax", 60.0f),
      config.getOption<bool>("d3d9.vrTitanThirdHideHands", true), config.getOption<bool>("d3d9.vrTitanThirdPipFront", true));
    vrSetTitanThirdGunShow(config.getOption<bool>("d3d9.vrTitanThirdGunShow", true));
    vrSetTitanThirdPerson(config.getOption<bool>("d3d9.vrTitanThirdPerson", true));
    vrSetTitanHideJiggle(config.getOption<bool>("d3d9.vrTitanHideJiggle", true));
    vrSetTitanThirdExtras(config.getOption<bool>("d3d9.vrTitanThirdReticle", true), config.getOption<bool>("d3d9.vrTitanStrafeRun", true));
    vrSetTitanWalkDiag(config.getOption<bool>("d3d9.vrTitanWalkDiag", true));
    vrSetTitanMenuHold(config.getOption<bool>("d3d9.vrTitanMenuHold", true), config.getOption<bool>("d3d9.vrTitanThirdSmoothHeight", true));
    vrSetTitanPushBtAxes(config.getOption<bool>("d3d9.vrTitanPushBtAxes", true));
    vrSetNetTitanDropSync(config.getOption<bool>("d3d9.vrNetTitanDropSync", true));
    vrSetTitanGameSoundVolume(config.getOption<float>("d3d9.vrTitanGameSoundVolume", 0.5f));
    vrSetTitanShotSoundAlways(config.getOption<bool>("d3d9.vrTitanShotSoundAlways", true));
    vrSetTitanThirdModel(config.getOption<bool>("d3d9.vrTitanThirdSmoothModel", true), config.getOption<bool>("d3d9.vrTitanSettleThirdFast", true));
    // 06/12 (vr_titan_jump.cpp; user: "pulos cagados em terceira pessoa"): the third-person camera rides with BT in the air, no sink
    // at the landing, a line per jump and 'VR: Stats titan'
    vrTitanJumpConfigure(config.getOption<bool>("d3d9.vrTitanThirdCameraLock", true), config.getOption<bool>("d3d9.vrTitanThirdLandNoSink", true),
      config.getOption<bool>("d3d9.vrTitanJumpSummary", true));
    // 06/12 round 2 (the f517 log 060523): third-person follow by velocity across; the cockpit's eyes on BT's height in the air
    vrTitanAirConfigure(config.getOption<bool>("d3d9.vrTitanThirdFollowVelocity", true), config.getOption<bool>("d3d9.vrTitanAirEyesOnBt", true));
    vrSetTitanMenuRestore(config.getOption<bool>("d3d9.vrTitanMenuRestore", true));
    // 14/11 (user: "bugs when I die and respawn, and leaving a conversation"; log 1411 esferas-morte-dialogo): the weapon kept through a
    // dialogue, no Pip-Boy asked while dead, no parachute / move back into the air on a dead player
    vrSetDeathMenuResets(config.getOption<bool>("d3d9.vrHolsterKeepThroughMenu", true), config.getOption<bool>("d3d9.vrPipBoyNoOpenDead", true),
      config.getOption<bool>("d3d9.vrChuteNoDead", true));
    vrSetTitanPartsGuards(config.getOption<bool>("d3d9.vrTitanPartsGuard", true), config.getOption<bool>("d3d9.vrTitanCasingsFromBT", true));
    vrSetTitanPilotSteady(config.getOption<bool>("d3d9.vrTitanLegsFrameLock", true), config.getOption<bool>("d3d9.vrTitanCockpitPersist", true),
      config.getOption<bool>("d3d9.vrTitanSteadyAim", true));
    vrSetTitanPilotRateMin(config.getOption<float>("d3d9.vrTitanPilotRateMin", 0.9f));
    vrSetTitanZoom(config.getOption<bool>("d3d9.vrTitanZoom", false));
    vrSetTitanJumpAir(config.getOption<float>("d3d9.vrTitanJumpForward", 2.5f), config.getOption<bool>("d3d9.vrTitanJumpQuietSteps", true),
      config.getOption<float>("d3d9.vrTitanRunJumpDistance", 10.0f));
    vrSetTitanPilotMoveFixes(config.getOption<bool>("d3d9.vrTitanPilotRateFix", true), config.getOption<bool>("d3d9.vrTitanRaySkipSelf", true),
      config.getOption<bool>("d3d9.vrTitanJumpLandFix", true));
    // 13/11 (user, piloting BT: "pulled upward, jumping, it hitches"; "the weapon in front of the camera looks weird")
    // 13/11 (user: piloted BT no longer runs, "stuck to the ground", since 0a8c25c59ceb): both off by default, as in
    // 433c3d0aa0a9 (not proven to be the cause; True turns each back on for an A/B test)
    vrSetTitanPilotFixes(config.getOption<bool>("d3d9.vrTitanHideWorldArms", false), config.getOption<bool>("d3d9.vrTitanPutDownCheck", false));
    vrSetTitanCameraGlide(config.getOption<bool>("d3d9.vrTitanCameraGlide", true), config.getOption<bool>("d3d9.vrTitanPilotDiag", true));
    vrSetTitanCameraSteady(config.getOption<float>("d3d9.vrTitanCameraDeadBandCm", 35.0f), config.getOption<float>("d3d9.vrTitanCameraSmoothS", 0.5f),
      config.getOption<float>("d3d9.vrTitanCameraRecentreS", 3.0f));
    vrNpcTouchConfigure(config.getOption<bool>("d3d9.vrNpcTouch", true));
    vrNpcTouchDeathReactions(config.getOption<bool>("d3d9.vrDeathReactions", true));
    // 10/11 (the log: held, he moved by himself towards the player, the drag put him back each loop: the shaking, the
    // double): his walk played while dragged moved him; off by default
    // 10/11 (the user's A/B test: in 1.0 he comes walking with his legs moving): on again, as in 1.0
    vrNpcTouchDragWalk(config.getOption<bool>("d3d9.vrNpcDragWalk", true));
    // 22/11 (user: "holding him, his animations must be cancelled; pulled, he must not come into my camera"): one held shown
    // still as he was taken (and not walked when dragged); kept out of the eyes and the body
    vrNpcTouchHeldStill(config.getOption<bool>("d3d9.vrNpcHeldFreeze", true), config.getOption<bool>("d3d9.vrNpcHeldKeepOut", true),
      config.getOption<float>("d3d9.vrNpcHeldHeadApart", 0.50f), config.getOption<float>("d3d9.vrNpcHeldEyeSkin", 0.25f),
      config.getOption<float>("d3d9.vrNpcHeldBodySkin", 0.18f));
    vrNpcTouchNailPins(config.getOption<bool>("d3d9.vrNailPins", true));
    // 19/11 (MODWVR's [Stab]): the blade goes in more easily
    vrNpcTouchEasyStab(config.getOption<bool>("d3d9.vrEasyStab", true));
    // 19/11: the blade in a wound buzzes the hand by its depth
    vrSetStabDepthHaptic(config.getOption<bool>("d3d9.vrStabDepthHaptic", true));
    // 19/11: a blade pulled out fast tugs him (MODWVR's fTug)
    vrNpcTouchStabTug(config.getOption<bool>("d3d9.vrStabTug", true));
    // 03/11 (user, prints: flat red ovals over the clothes): the drawn holes off again (the game's marks stay)
    vrWoundsConfigure(config.getOption<bool>("d3d9.vrWounds", false));
    vrWoundsBruises(config.getOption<bool>("d3d9.vrNpcBruises", false));   // 05/12 (user: remove the bruises on NPCs)
    vrBleedConfigure(config.getOption<bool>("d3d9.vrBleeding", false));   // 30/10 (user: "remove this blood"): off
    vrDecalsConfigure(config.getOption<bool>("d3d9.vrDecals", true));
    vrDecalsBloodDrips(config.getOption<bool>("d3d9.vrBloodDrips", false));
    vrDecalsBloodSpurt(config.getOption<bool>("d3d9.vrBloodSpurt", true));
    vrHdrScrubConfigure(config.getOption<bool>("d3d9.vrHdrScrub", true));
    vrDecalsSkinMarks(config.getOption<bool>("d3d9.vrSkinDecals", true));
    vrWoundsDebug(config.getOption<bool>("d3d9.vrWoundsDebug", false));
    // 22/11 (MODWVR 1.1.7): our own shots and blades hurt us, a shot into our own head kills; our body takes the hits' gore;
    // the right stick turns the view in a dialogue
    vrSelfHitConfigure(config.getOption<bool>("d3d9.vrSelfHit", true), config.getOption<bool>("d3d9.vrSelfGore", true));
    // 23/11: MODWVR's mesh mode (its fallback) instead of its body map
    vrSelfHitGoreMesh(config.getOption<bool>("d3d9.vrSelfGoreMesh", false));
    // 23/11: MODWVR's body map on the NPCs we shoot
    vrSelfHitNpcBodyMap(config.getOption<bool>("d3d9.vrNpcBodyMap", true));
    vrSetDialogueTurn(config.getOption<bool>("d3d9.vrDialogueTurn", true));
    // 05/12 (user: going down the Pip-Boy's items the right stick changed its tab): the menus' stick dominant-axis lock, 0 off 1 normal 2 strong
    // (the VR menu's 'Menus: travar eixo do analógico' wins once chosen; applyOptions)
    vrPadSetMenuStickLock(config.getOption<int32_t>("d3d9.vrMenuStickLock", 1), -1);
    // 13/11 (FPS 66 -> 38 over a session): every 30 s a 'VR: Growth:' line of what may grow
    vrGrowthConfigure(config.getOption<bool>("d3d9.vrGrowthLog", true));
    // 10/12 (settingsdump1012): the game's settings in memory + renderer + modules in the log (vr_settings_dump.cpp)
    vrSettingsDumpConfigure(config.getOption<bool>("d3d9.vrSettingsDump", true));
    vrSetFirstPersonDepth(config.getOption<bool>("d3d9.vrFirstPersonDepth", true));
    vrSetArmIk(config.getOption<bool>("d3d9.vrArms", true));
    vrSetViewHeight(config.getOption<float>("d3d9.vrViewHeight", 0.05f));
    vrScopeSetEnabled(config.getOption<bool>("d3d9.vrScopes", true), config.getOption<float>("d3d9.vrScopeZoomMax", 6.0f),
      config.getOption<bool>("d3d9.vrScopeDebug", false));
    // 02/11 (user: with the eye at the scope, glows over the world outside it; its own view is a third drawing of the
    // world that leaves the game's state for the eyes): off by default, the scope magnifies the eye's own picture
    // 03/11 (user: the magnified eye's picture too poor): on again, its shadows' clip planes no longer left to the eyes
    // (vr_render_passes.cpp beginEye)
    vrScopeSetViewEnabled(config.getOption<bool>("d3d9.vrScopeView", true));
    // 16/11 (user: "replace our scope with MODWVR's, exactly"; modwvr-exato-luneta.md): False = the scope as before
    vrScopeSetModwvr(config.getOption<bool>("d3d9.vrScopeModwvr", true));
    // 01/12 (MODWVR 1.2): his 1.2 lens rows (Red Glare, laser rifles: rectangular glass; binoculars: two eyepieces, no reticle)
    vrScopeSetModwvr12(config.getOption<bool>("d3d9.vrScopeModwvr12", true), "d3d9.vrScopeModwvr12");
    // 02/12 (user: "the weapon pack has several wrong scopes"; wotnm-scopes.md): FNVVR's own lens rows for Another Millenia's guns (False = as before)
    vrScopeSetOwnRows(config.getOption<bool>("d3d9.vrScopeOwnRows", true));
    // 05/12 (user: "take these modifications and do them in our mod"; weapon-extender-analise.md): the MODWVR Weapon Extender's per-weapon
    // tables of weapon pack patches (weapons.d: scopereticle=, scopecone=, scopehideopen=; scopes.d: lens rows); each row applied is logged
    // once per weapon ('VR: Weapon tables:'), so a bad table can be seen and switched off here
    vrWeaponTablesConfigure(config.getOption<bool>("d3d9.vrWeaponTables", true), config.getOption<bool>("d3d9.vrScopeTableReticle", true),
      config.getOption<bool>("d3d9.vrScopeFileRows", true));
    // 05/12 (user: "aiming with the RED DOT, the shot does NOT go where I'm aiming with it"): the painted red dot made a collimated one
    // (drawn per eye at infinity along the shot line, only through the sight's window) and the shot along that line
    vrCollimatorConfigure(config.getOption<bool>("d3d9.vrCollimator", true), config.getOption<float>("d3d9.vrCollimatorWindow", 1.2f));
    // 20/11 (user: "can you check how it holds melee weapons and do the same in mine?"; modwvr-exato-armas-brancas.md):
    // False = the melee weapons in the hand as before
    vrSetMeleeGripModwvr(config.getOption<bool>("d3d9.vrMeleeGripModwvr", true));
    // 02/12 (user: "many melee weapons are held wrong in the hand"; melee-grips.md): False = as before
    vrSetMeleeOwnRows(config.getOption<bool>("d3d9.vrMeleeOwnRows", true), config.getOption<bool>("d3d9.vrMeleeTwoHandModwvrHold", true));
    // 20/11 (user: with the gun in the LEFT hand the RIGHT hand neither takes the magazine out nor puts one in; MODWVR's reserve near the magazine)
    vrReloadLeftHandGunConfigure(config.getOption<bool>("d3d9.vrReloadLeftHandGun", true));
    // 22/11 (user approved: the wheel's gun in the LEFT hand reloaded by the RIGHT hand): False = refilled only by putting it back and drawing it again
    vrSecondGunReloadConfigure(config.getOption<bool>("d3d9.vrSecondGunReload", true));
    // 20/11 (user: a weapon picked from the Pip-Boy or the wheel moves the arm; MODWVR's equip speed 20 every frame, 0x1019E300 / 0x1019E0F0)
    vrSetEquipNoAnim(config.getOption<bool>("d3d9.vrEquipNoAnim", true));
    vrScopeSetDumpImage(config.getOption<bool>("d3d9.vrScopeDumpImage", false));
    vrScopeSetCleanPass(config.getOption<bool>("d3d9.vrScopeCleanPass", true));
    vrScopeSetFirst(config.getOption<bool>("d3d9.vrScopeFirst", true));
    // 20/11 (test of f4b49906f44c, logs-2011\luneta-cura.log: the left eye as dark with it): off by default
    vrScopeSetHealPass(config.getOption<bool>("d3d9.vrScopeHealPass", false));
    vrScopeSetRunFirstPerson(config.getOption<bool>("d3d9.vrScopeRunFirstPerson", false));
    vrScopeSetLightReset(config.getOption<bool>("d3d9.vrScopeLightReset", true));
    vrAircraftSetHandStick(config.getOption<bool>("d3d9.vrAircraftHandStick", true));
    vrAircraftSetStartCockpit(config.getOption<bool>("d3d9.vrAircraftStartCockpit", true));
    vrAircraftSetStearman(config.getOption<bool>("d3d9.vrAircraftStearman", true));
    vrBodySetPlaneSeatParentBound(config.getOption<bool>("d3d9.vrPlaneSeatParentBound", true));
    // 20/11 (user: "the camera must not leave the body"): the neck ~10 cm behind the eyes, not the Vertibird's ~42
    // 20/11 later (user: "before it was much better": a3b9160865e9's seat, the body in the Maule's seat): its numbers back
    vrBodySetPlaneSeat(config.getOption<float>("d3d9.vrPlaneSeatUp", -0.13f), config.getOption<float>("d3d9.vrPlaneSeatForward", 0.04f),
      config.getOption<float>("d3d9.vrPlaneSeatRecline", 30.0f), config.getOption<float>("d3d9.vrPlaneSeatThigh", 10.0f),
      config.getOption<float>("d3d9.vrPlaneSeatShin", 75.0f));
    vrAircraftSetTracers(config.getOption<bool>("d3d9.vrAircraftTracers", true));
    vrAircraftSetStickRate(config.getOption<float>("d3d9.vrAircraftStickRate", 450.0f));
    vrAircraftSetDirectStick(config.getOption<bool>("d3d9.vrAircraftDirectStick", true));
    // 05/12: the personal helicopters 12 (Little Bird) and 13 (Apache), only with their files (MO2's 'FNVVR Helis PESSOAL (NAO PUBLICAR)')
    vrAircraftSetHeliPersonal(config.getOption<bool>("d3d9.vrHeliProfiles", true), config.getOption<bool>("d3d9.vrHeliStickAnim", true),
                              config.getOption<float>("d3d9.vrHeliPersonalSeatBack", 0.25f));
    // 05/12 B3: the Apache's rockets' blast as the game's (5 m)
    vrAircraftSetHeliBlast(config.getOption<bool>("d3d9.vrHeliRocketBlast", false), config.getOption<float>("d3d9.vrHeliRocketRadius", 5.0f));
    // 05/12 C: the personal helicopters' own hull (the game's per model; XRE's damage and collision off in them), our rounds clear of XRE's
    // collider, an enemy hit's share; the game's HUD's size and height (the VR menu's rows win)
    // 05/12: the personal VTOL jet (model 14): our flight (wings + hover), its stick and throttle in the hands, the automatic VTOL, a speed cap
    vrJetConfigure(config.getOption<bool>("d3d9.vrJetFlightModel", true), config.getOption<bool>("d3d9.vrJetStickFlying", true),
                   config.getOption<int32_t>("d3d9.vrJetStickSensitivity", 100), config.getOption<bool>("d3d9.vrJetInvertPitch", false),
                   config.getOption<bool>("d3d9.vrJetAutoVtol", true), config.getOption<float>("d3d9.vrJetVtolSpeed", 40.0f),
                   config.getOption<float>("d3d9.vrJetVtolHeight", 15.0f), config.getOption<float>("d3d9.vrJetTopSpeed", 120.0f),
                   config.getOption<bool>("d3d9.vrJetAnimations", true));
    // 05/12 jet B: its flight arcade (the game's feel, default) or physical; its HUD (on), its size (%) and height (degrees under the sight line)
    vrJetConfigureControls(config.getOption<bool>("d3d9.vrJetHoverLeftStick", true));   // 06/12: the hover on the left stick
    vrJetConfigureMore(config.getOption<bool>("d3d9.vrJetArcade", true), config.getOption<bool>("d3d9.vrJetHud", true),
                       config.getOption<int32_t>("d3d9.vrJetHudSize", 100), config.getOption<int32_t>("d3d9.vrJetHudDrop", 0));
    vrAircraftSetHeliHull(config.getOption<bool>("d3d9.vrHeliOwnHull", true), config.getOption<float>("d3d9.vrHeliShotClearance", 5.0f),
                          config.getOption<float>("d3d9.vrHeliEnemyHitShare", 0.0132f), config.getOption<int32_t>("d3d9.vrHeliHudSize", 100),
                          config.getOption<int32_t>("d3d9.vrHeliHudDrop", 0));
    // 05/12 guns: our own rounds (Forefront's ballistics, swept hits), their cone (mrad), fall, splash (m), impacts, the Apache cannon's blast,
    // the sight where they land, the collider's hits next to a crew member's round not counted
    vrAircraftSetHeliGunSpeed(config.getOption<int32_t>("d3d9.vrHeliGunSpeed", 0));   // 06/12: 0 Forefront's, 1 fast, 2 instant
    vrAircraftSetHeliGunSim(config.getOption<bool>("d3d9.vrHeliGunSim", true), config.getOption<float>("d3d9.vrHeliGunSpread", 3.0f),
                            config.getOption<bool>("d3d9.vrHeliGunDrop", true), config.getOption<float>("d3d9.vrHeliGunSplash", 0.75f),
                            config.getOption<bool>("d3d9.vrHeliGunImpacts", true), config.getOption<float>("d3d9.vrHeliCannonBlastRadius", 3.0f),
                            config.getOption<float>("d3d9.vrHeliCannonBlastDamage", 40.0f), config.getOption<bool>("d3d9.vrHeliGunCcip", true),
                            config.getOption<bool>("d3d9.vrHeliCrewFireSafe", true));
    // 05/12 B2: our own rounds at the game's rate / speed / spread (the FalloutNV.esm weapons fired), its sounds, soft touchdowns
    vrAircraftSetHeliShots(config.getOption<bool>("d3d9.vrHeliOwnShots", true), uint32_t(config.getOption<int32_t>("d3d9.vrHeliMinigunForm", 0x433F)),
                           uint32_t(config.getOption<int32_t>("d3d9.vrHeliCannonForm", 0x8F21C)), uint32_t(config.getOption<int32_t>("d3d9.vrHeliRocketForm", 0x4340)),
                           config.getOption<bool>("d3d9.vrHeliSounds", true), config.getOption<bool>("d3d9.vrHeliSoftLandings", true));
    // 05/12 build B: their weapons as in the game, the Apache's chin cannon by the head, the small weapons HUD
    vrAircraftSetHeliWeapons(config.getOption<bool>("d3d9.vrHeliWeapons", true), config.getOption<bool>("d3d9.vrHeliCannonHeadAim", true),
                             config.getOption<bool>("d3d9.vrHeliWeaponHud", true));
    // 05/12 A2: their levelling with the stick let go (0 off = the attitude held, as in the game)
    vrAircraftSetHeliAutoLevel(config.getOption<int32_t>("d3d9.vrHeliAutoLevel", 0));
    // 05/12 build A: their force model, their stick in the hands, the assists; the helicopters' (8-13) stick sensitivity / inverted nose
    vrAircraftSetHeliFlight(config.getOption<int32_t>("d3d9.vrHeliFlightModel", 1), config.getOption<bool>("d3d9.vrHeliStickFlying", true),
                            config.getOption<float>("d3d9.vrHeliAssist", 1.0f), config.getOption<float>("d3d9.vrHeliHoverComp", 0.8f),
                            config.getOption<int32_t>("d3d9.vrHeliStickSensitivity", 100), config.getOption<bool>("d3d9.vrHeliInvertPitch", false));
    // 04/12 (user: "pull some physics into OUR planes copying from New Vegas Drivables: COLLISION, LANDING the plane, the WHEELS coming
    // out of the plane to land"): vr_plane_physics.cpp (fnv-revioes-comparacao.md)
    vrPlanePhysicsConfigure(config.getOption<bool>("d3d9.vrPlaneLandingRules", true), config.getOption<bool>("d3d9.vrPlaneLookAhead", true),
      config.getOption<bool>("d3d9.vrPlaneGearAnim", true), config.getOption<bool>("d3d9.vrPlaneGearWarning", true),
      config.getOption<bool>("d3d9.vrPlaneBrakeTrigger", true), config.getOption<bool>("d3d9.vrPlaneGearChord", true),
      config.getOption<float>("d3d9.vrPlaneCrashSinkMs", 7.0f), config.getOption<float>("d3d9.vrPlaneWreckKnots", 60.0f));
    vrAircraftSetMissileSpeedScale(config.getOption<float>("d3d9.vrMissileSpeedScale", 6.0f));
    vrAircraftSetArmsBound(config.getOption<bool>("d3d9.vrAircraftArmsBound", true));
    vrAircraftSetFreeHands(config.getOption<bool>("d3d9.vrAircraftFreeHands", true));
    vrAircraftSetPlaneBody(config.getOption<bool>("d3d9.vrPlaneBody", true));
    // 22/11: the body seated in the airplane's chase view too, its head shown (as the helicopters' third-person view)
    vrAircraftSetPlaneChaseBody(config.getOption<bool>("d3d9.vrPlaneChaseBody", true));
    vrAircraftSetNeedleSign(config.getOption<float>("d3d9.vrPlaneNeedleSign", 1.0f));
    vrAircraftSetOwnHands(config.getOption<bool>("d3d9.vrAircraftOwnHands", false));
    vrAircraftSetArmsFade(config.getOption<bool>("d3d9.vrAircraftArmsFade", true));
    vrScopeSetCloseFrame(config.getOption<bool>("d3d9.vrScopeCloseFrame", false));
    vrScopeSetSkinKey(config.getOption<bool>("d3d9.vrScopeSkinKey", true));
    vrSetHandOffThread(config.getOption<bool>("d3d9.vrHandOffThread", true));
    // 01/12 (MODWVR 1.2 "Frame Gen", stage 1: our pacer thread owns the compositor's frame calls; nothing generated yet; code default False)
    vrSetFrameGen(config.getOption<bool>("d3d9.vrFrameGen", false), "d3d9.vrFrameGen");
    vrSetFrameGenGenerate(config.getOption<bool>("d3d9.vrFrameGenGenerate", false));
    // 29/10: the game's muzzle flash shown (False hides its fire, glow and light)
    vrSetMuzzleFlash(config.getOption<bool>("d3d9.vrMuzzleFlash", true));
    // 29/10: a magazine the reload animation holds far from the hand slid this far into it (cm)
    vrSetMagazineInward(config.getOption<float>("d3d9.vrMagazineInward", 5.0f) / 100.0f);
    // 30/10: a round in the chamber and partial magazines (False: the game refills every magazine, as before)
    vrSetMagazineRounds(config.getOption<bool>("d3d9.vrMagazineRounds", true));
    // 22/11 (user: "eject the magazines by pressing A"): False = A and X as before (the renderer's vrReloadTakesEjectButton then takes nothing)
    vrEjectMagazineButtonConfigure(config.getOption<bool>("d3d9.vrEjectMagazineButton", true));
    // 29/11 (user: the Halo Warthog in VR, stage 1): DIAGNOSTIC ONLY, near (15 m) or in Halo4Warthog.esp's Warthog: "VR: Warthog:" lines
    vrWarthogDiagConfigure(config.getOption<bool>("d3d9.vrWarthogDiag", true));
    // 29/11 stage 2 (the b7e0 log: the mod's scripts saw none of our controllers): near / in the Warthog only, our pad into JIP's
    // gamepad copy (sticks, triggers, IsButtonPressed) and A's Activate keyboard key held (IsControlPressed 5: boarding, getting out)
    vrWarthogInputConfigure(config.getOption<bool>("d3d9.vrWarthogPadToScripts", true), config.getOption<bool>("d3d9.vrWarthogActivateKey", true));
    // 29/11 stage 3 (the 806d log): seated, the triggers are the mod's pedals; the eyes on the seat; the left stick's click third person
    vrWarthogSeatConfigure(config.getOption<bool>("d3d9.vrWarthogTriggers", true), config.getOption<bool>("d3d9.vrWarthogSeatEyes", true),
      config.getOption<bool>("d3d9.vrWarthogThirdPerson", true), config.getOption<float>("d3d9.vrWarthogEyeAboveSeat", 0.70f),
      config.getOption<float>("d3d9.vrWarthogEyeAboveSeatGunner", 0.65f));
    // 29/11 stage 4 (the ad48 test): our seated body alone (the mod's posing of the player off), third person without the arms at the
    // camera, the gunner's eyes on the turret's yaw axis
    vrWarthogBodyConfigure(config.getOption<bool>("d3d9.vrWarthogOwnBody", true), config.getOption<bool>("d3d9.vrWarthogThirdBody", true),
      config.getOption<bool>("d3d9.vrWarthogTurretAxisEye", true), config.getOption<float>("d3d9.vrWarthogTurretEyeAbove", 1.32f));
    // 29/11 stage 5 (the 17c6 test): the wheel and the gun by hand, standing at the gun, one body
    vrWarthogHandsConfigure(config.getOption<bool>("d3d9.vrWarthogWheelHands", true), config.getOption<float>("d3d9.vrWarthogWheelDegrees", 90.0f),
      config.getOption<bool>("d3d9.vrWarthogTurretHands", true), config.getOption<bool>("d3d9.vrWarthogTurretStand", true),
      config.getOption<bool>("d3d9.vrWarthogOneBody", true));
    // 29/11 stage 6 (the e861 test): no view fight with the mod (the flicker), the gun dragged by the hands
    // 29/11 stage 7 (the c9aa test: left in the mod's third person we looked at our own back): KeepModView off by default, the switch to
    // third person refused at its source while the seat is ours, the driver's eyes fitted to the seated body
    vrWarthogViewConfigure(config.getOption<bool>("d3d9.vrWarthogKeepModView", false), config.getOption<bool>("d3d9.vrWarthogTurretDrag", true));
    vrWarthogViewGuardInstall(config.getOption<bool>("d3d9.vrWarthogBlockThirdPerson", true));
    // 02/12 (user, New Vegas Drivables: "a camera ficou muito ruim, o corpo ficou sem braco; tem que ser igual ao sistema que usamos nos nossos
    // carros"): its rides detected by its DrvState quest, the eyes on the seat in the ride's frame, the game kept in first person (our body
    // and arms), our own chase view on the left stick's click (vr_drivables.cpp; after the Warthog's view guard: same SetFirstPerson hook)
    vrDrivablesConfigure(config.getOption<bool>("d3d9.vrDrivables", true), config.getOption<bool>("d3d9.vrDrivablesSeatEyes", true),
      config.getOption<bool>("d3d9.vrDrivablesFirstPerson", true), config.getOption<bool>("d3d9.vrDrivablesThirdPerson", true),
      config.getOption<bool>("d3d9.vrDrivablesTilt", false), config.getOption<bool>("d3d9.vrDrivablesAirTilt", true),
      config.getOption<bool>("d3d9.vrDrivablesStraddle", true), config.getOption<float>("d3d9.vrDrivablesEyeOverHeadCm", 9.0f),
      config.getOption<float>("d3d9.vrDrivablesEyeAheadOfHeadCm", 8.0f), config.getOption<float>("d3d9.vrDrivablesPollSeconds", 0.25f));
    // 02/12 b (the 52ba test: the view sideways on the motorcycle / aeroplane, the seat moving, the horse not turned by the right stick)
    vrDrivablesConfigureMore(config.getOption<bool>("d3d9.vrDrivablesSticksToGame", true), config.getOption<bool>("d3d9.vrDrivablesSeatRefix", false),
      config.getOption<bool>("d3d9.vrDrivablesForwardFromNodes", true), config.getOption<bool>("d3d9.vrDrivablesInputDiag", true));
    // 02/12 c (the d910 test: big rides' chase too near, seats, getting out by A switched the power armour's third person, the mod's buttons)
    vrDrivablesConfigureC(config.getOption<bool>("d3d9.vrDrivablesNoArmorTap", true), config.getOption<bool>("d3d9.vrDrivablesDefaultForwardX", true),
      config.getOption<bool>("d3d9.vrDrivablesSeatCache", true), config.getOption<bool>("d3d9.vrDrivablesStanding", true),
      config.getOption<bool>("d3d9.vrDrivablesChaseSize", true), config.getOption<bool>("d3d9.vrDrivablesButtons", true));
    // 02/12 d (the 9736 test: the body twisted by the right stick in cars, the eyes high in some cars)
    // 03/12 a: SeatFromIni False (the 5b9a log: the fire engine's fSeat1stZ put the eyes 4 cm under the rider's feet; the eyes over the
    // feet from the head bone are 80-115 cm in every seated ride: the head is the reference, fSeat1stZ means something else there)
    vrDrivablesConfigureD(config.getOption<bool>("d3d9.vrDrivablesSeatFromIni", false), config.getOption<bool>("d3d9.vrDrivablesRightStickMountOnly", true));
    // 02/12 e (the 41e5 test: no arms in cars, the head gone in third person, the horse not walking, the aeroplane's seat aside)
    vrDrivablesConfigureE(config.getOption<bool>("d3d9.vrDrivablesYokeForward", false), config.getOption<bool>("d3d9.vrDrivablesShowArms", true),
      config.getOption<bool>("d3d9.vrDrivablesMountMoveKeys", true), config.getOption<bool>("d3d9.vrDrivablesShowHead", true));
    // 03/12 a (the 5b9a test: the head gone in third person, motorbikes, the hands on the bars, getting out; "copy the mod's poses")
    vrDrivablesConfigureF(config.getOption<bool>("d3d9.vrDrivablesCopyPose", true), config.getOption<bool>("d3d9.vrDrivablesGripHands", true),
      config.getOption<bool>("d3d9.vrDrivablesExitHold", true), config.getOption<bool>("d3d9.vrDrivablesStandFromLegs", true),
      config.getOption<bool>("d3d9.vrDrivablesBikeCentre", true));
    // 03/12 b (the offline sweep and the code review)
    vrDrivablesConfigureG(config.getOption<bool>("d3d9.vrDrivablesCameraNode", true), config.getOption<bool>("d3d9.vrDrivablesEyeGlide", true));
    // 03/12 d (user: "I still can't drive"; the 5b9a log: the throttle is the pad's RT)
    vrDrivablesConfigureH(config.getOption<bool>("d3d9.vrDrivablesTriggers", true));
    // 03/12 d (the user in the battle tank: "no cockpit, third person only; turn the cannon with the stick")
    vrDrivablesConfigureI(config.getOption<bool>("d3d9.vrDrivablesNoCockpitThird", true), config.getOption<bool>("d3d9.vrDrivablesTurretStick", true));
    // 03/12 f (the 9ff4 test: the gunship not flying, slow motion, bikes, motion sickness in the chase)
    vrDrivablesConfigureJ(config.getOption<bool>("d3d9.vrDrivablesAirKeys", true), config.getOption<bool>("d3d9.vrDrivablesAutoIgnition", false),
      config.getOption<bool>("d3d9.vrDrivablesBikeFollowHead", true), config.getOption<bool>("d3d9.vrDrivablesNoBulletTime", true),
      config.getOption<bool>("d3d9.vrDrivablesTurnVignette", true));
    // 03/12 g (the 56b2 aircraft test: "fix ALL the air ones, NONE of them flies"): the aircraft on the mod's own pad layouts
    vrDrivablesConfigureK(config.getOption<bool>("d3d9.vrDrivablesAirPad", true), config.getOption<bool>("d3d9.vrDrivablesChaseFromSeat", true));
    // 03/12 h (the 8aa3 test: body / hands off in the aircraft, the flickering camera, the hand stretched getting out)
    vrDrivablesConfigureL(config.getOption<bool>("d3d9.vrDrivablesAirBodyFollow", true), config.getOption<bool>("d3d9.vrDrivablesNoPadBack", true),
      config.getOption<bool>("d3d9.vrDrivablesExitMarks", true));
    // 03/12 i (the 3e0f test: the hand left on the horse; "aiming reticles in the tanks and vehicles")
    vrDrivablesConfigureM(config.getOption<bool>("d3d9.vrDrivablesReticle", true));
    // 03/12 j (the 1c8d test: "I can't aim the alien craft's reticle downward")
    vrDrivablesConfigureN(config.getOption<bool>("d3d9.vrDrivablesVtolAimStick", true));
    // 04/12 (the d6f0 test: "on the SKATEBOARD my HEAD doesn't stay fixed on the body, it goes UP and DOWN"; the MARK's chord pressed the handbrake)
    vrDrivablesConfigureO(config.getOption<bool>("d3d9.vrDrivablesHeadUnderEyes", true), config.getOption<bool>("d3d9.vrDrivablesBankAirOnly", true),
      config.getOption<bool>("d3d9.vrDrivablesBothGripsNoBrake", true));
    // 04/12 b (the 88c8 test: "jumping out of a car the camera is not correct while falling, getting up my body bugs"; "on the horse my body
    // more forward on the saddle"; the hoverbike's eyes behind its seat)
    vrDrivablesConfigureP(config.getOption<bool>("d3d9.vrDrivablesFallView", true), config.getOption<bool>("d3d9.vrDrivablesMountOnSaddle", true),
      config.getOption<float>("d3d9.vrDrivablesMountBehindCm", 10.0f), config.getOption<bool>("d3d9.vrDrivablesHoverSeatNode", true));
    // 04/12 c (user: "on the skateboard the body gets all TWISTED depending on the tricks")
    vrDrivablesConfigureQ(config.getOption<bool>("d3d9.vrDrivablesSkateStable", true));
    // 04/12 d (user: "when in THIRD PERSON, keep the MOD's body, not my VR body")
    vrDrivablesConfigureR(config.getOption<bool>("d3d9.vrDrivablesThirdModPose", true));
    // 04/12 e (user: "in FIRST person on the skateboard keep the mod's REAL hand and arm")
    vrDrivablesConfigureS(config.getOption<bool>("d3d9.vrDrivablesSkateModArms", true));
    // 04/12 f (user: "on motorcycles and bicycles the mod's rider holding the handlebar in first person too, but the RIGHT hand able to shoot")
    vrDrivablesConfigureT(config.getOption<bool>("d3d9.vrDrivablesBikeModRider", true), config.getOption<float>("d3d9.vrDrivablesBikeLeftBarCm", 45.0f),
      config.getOption<bool>("d3d9.vrDrivablesBikeFireLmb", false));
    // 04/12 h (user: "riding the HORSE I'm too close to its head; jumping, its head goes INTO my camera")
    vrDrivablesConfigureU(config.getOption<bool>("d3d9.vrDrivablesMountSeatAtRest", true), config.getOption<float>("d3d9.vrDrivablesMountHeadHideCm", 25.0f));
    // 06/12 (the 060446 session: "mounting the horse: the camera moves, goes inside the body")
    vrDrivablesConfigureMountBoarding(config.getOption<bool>("d3d9.vrDrivablesMountHoldView", true), config.getOption<bool>("d3d9.vrDrivablesMountNeckFromSeat", true));
    // 07/12 (the saddle horse: "my body keeps going forward and back with the terrain's height")
    vrDrivablesConfigureSaddle(config.getOption<bool>("d3d9.vrDrivablesMountSaddleCarry", true), config.getOption<bool>("d3d9.vrDrivablesMountSaddleEyes", true),
      config.getOption<float>("d3d9.vrDrivablesMountSaddleEyeSec", 0.4f));
    vrDrivablesConfigureV(config.getOption<bool>("d3d9.vrDrivablesTransitionHands", true), config.getOption<float>("d3d9.vrDrivablesTransitionReachCm", 60.0f),
      config.getOption<bool>("d3d9.vrDrivablesBoardingEase", false));   // 04/12 k: off (the 2246 log: it held the body back on boarding)
    // 04/12 j (user: "I want to SHOOT while riding motorcycles, and cars")
    vrDrivablesConfigureW(config.getOption<bool>("d3d9.vrDrivablesRideFire", true));
    // 04/12 l (user: "the DEATH camera is juddering everything"; draw on bikes / cars by the wheel; the camera agent's boarding scan)
    vrDrivablesConfigureX(config.getOption<bool>("d3d9.vrDeathCamCalm", true), config.getOption<float>("d3d9.vrDeathCamBackM", 1.5f),
      config.getOption<float>("d3d9.vrDeathCamOverM", 1.9f), config.getOption<float>("d3d9.vrDeathCamDriftS", 1.5f),
      config.getOption<bool>("d3d9.vrFallViewSmooth", true), config.getOption<float>("d3d9.vrFallViewSmoothS", 0.3f),
      config.getOption<bool>("d3d9.vrDrivablesWheelDraw", true), config.getOption<float>("d3d9.vrDrivablesWheelStopSpeed", 1.5f),
      config.getOption<bool>("d3d9.vrDrivablesBoardHeadingHold", true), config.getOption<bool>("d3d9.vrDrivablesSeatGlide", true),
      config.getOption<bool>("d3d9.vrDrivablesRideFireFresh", true));
    // 05/12 (user: "on the MOTORCYCLE the HAND is positioned wrong"): the mod's hand turn on the grip, not the one our spine lean gave it
    vrDrivablesConfigureBikeHands(config.getOption<bool>("d3d9.vrDrivablesBikeHandFromBike", true));
    // 05/12 (user: "the mod's MOTORCYCLES are very STIFF to turn"): the mod's two-wheeler yaw feedback gain and cap, 0 its own, 1 x2.5, 2 x4
    vrDrivablesConfigureBikeTurnAssist(config.getOption<int32_t>("d3d9.vrDrivablesBikeTurnAssist", 1));
    // 06/12 (the 052146 session: the corpse fell from the destroyed helicopter, the calm death view left 12 m behind and juddered chasing it)
    vrDrivablesConfigureDeathFollow(config.getOption<bool>("d3d9.vrDeathCamFollow", true));
    // 06/12 (the 060003 sweep): the death view following a fast body at its speed; the torso turning with a snap of the view's heading; the
    // Warthog turret's handles one a hand
    vrDrivablesConfigureDeathFollowFast(config.getOption<bool>("d3d9.vrDeathCamFollowFast", true));
    // 06/12 b (user: "still buggy when dying"; the 060523 / 060420 deaths: the falling corpse 5-27 m ahead of the view, 4 re-anchors)
    vrDrivablesConfigureDeathLead(config.getOption<bool>("d3d9.vrDeathCamLead", true));
    vrSetBodyTurnSnapReset(config.getOption<bool>("d3d9.vrBodyTurnSnapReset", true));
    vrWarthogGripBySideConfigure(config.getOption<bool>("d3d9.vrWarthogGripBySide", true));
    // 03/12 (user: "a MARK button: when I see something wrong I press it and the log gets a block"): both grips held, then Y
    vrMarkConfigure(config.getOption<bool>("d3d9.vrMarkButton", true));
    vrWarthogSeatFitConfigure(config.getOption<bool>("d3d9.vrWarthogSeatFit", true));
    // 29/11 stage 8 (the 1749 test): the eyes steady on the car; third person with the hands at the seat
    vrWarthogSteadyConfigure(config.getOption<bool>("d3d9.vrWarthogSeatSteady", true), config.getOption<bool>("d3d9.vrWarthogThirdHandsAtSeat", true));
    // 29/11 stage 10: the turret's red dot
    vrWarthogSightConfigure(config.getOption<bool>("d3d9.vrWarthogTurretSight", true), config.getOption<float>("d3d9.vrWarthogTurretSightDistance", 25.0f));
    // 29/11 stage 13: out of the Warthog at once (the mod's exit animation skipped)
    vrWarthogQuickExitConfigure(config.getOption<bool>("d3d9.vrWarthogQuickExit", true));
    // 29/11: the Warthog drawn as another car (the VR menu's 'Warthog: modelo'); the seat point moved (m)
    vrCarModelConfigure(config.getOption<bool>("d3d9.vrCarModel", true), config.getOption<float>("d3d9.vrCarModelSeatForward", -0.10f),
      config.getOption<float>("d3d9.vrCarModelSeatUp", 0.10f));
    vrCarModelGroundConfigure(config.getOption<bool>("d3d9.vrCarModelGroundFit", true));
    // 29/11 stage 14: the car's suspension height glided, its sway zeroed (the ceb2 bursts: the body jumping 14 cm a frame)
    // 29/11 stage 16: the drawn car's WORLD height glided (render-only), T in s; our third person: the body's own arms
    vrWarthogBodyGlideConfigure(config.getOption<bool>("d3d9.vrWarthogBodyGlide", true), config.getOption<float>("d3d9.vrWarthogGlideSeconds", 0.25f));
    vrWarthogThirdArmsConfigure(config.getOption<bool>("d3d9.vrWarthogThirdArms", true));
    // 29/11 stage 17: the glide's step response; grip = boost, B = handbrake, the assisted donut; the Barbie car's size
    vrWarthogGlideMaxSpeedConfigure(config.getOption<float>("d3d9.vrWarthogGlideMaxSpeed", 3.0f));
    vrWarthogDriveConfigure(config.getOption<bool>("d3d9.vrWarthogGripBoost", true), config.getOption<bool>("d3d9.vrWarthogBHandbrake", true),
      config.getOption<bool>("d3d9.vrWarthogDonut", true), config.getOption<float>("d3d9.vrWarthogDonutRate", 150.0f),
      config.getOption<float>("d3d9.vrWarthogDonutMaxSpeed", 8.0f));
    vrCarModelScaleConfigure(config.getOption<float>("d3d9.vrCarModelScale", 1.25f));
    // 30/11: the buggy and each car's engine sound
    vrCarModelBuggyConfigure(config.getOption<float>("d3d9.vrCarModelBuggyScale", 1.15f), config.getOption<float>("d3d9.vrCarModelBuggySeatForward", -0.056f),
      config.getOption<float>("d3d9.vrCarModelBuggySeatUp", 0.09f), config.getOption<bool>("d3d9.vrCarModelSounds", true));
    vrWarthogDonutSpeedConfigure(config.getOption<float>("d3d9.vrWarthogDonutSpeed", 4.0f));
    vrWarthogDonutTuneConfigure(config.getOption<float>("d3d9.vrWarthogDonutStart", 0.25f), config.getOption<float>("d3d9.vrWarthogDriftRate", 70.0f),
      config.getOption<float>("d3d9.vrWarthogTurnVignetteDonut", 0.3f));
    // 29/11 stage 19: the crests' rise; the gunner's feet behind the grips
    vrWarthogAirConfigure(config.getOption<bool>("d3d9.vrWarthogAirLift", false), config.getOption<float>("d3d9.vrWarthogAirGravity", 12.0f));
    // 30/11 stage A0: the driving diagnostic (hits, bounces, the air), reads only
    vrWarthogDriveDiagConfigure(config.getOption<bool>("d3d9.vrWarthogDriveDiag", true));
    // 30/11 stages A1 / A2 and the smooth third person
    vrWarthogRamConfigure(config.getOption<bool>("d3d9.vrWarthogRam", true), config.getOption<float>("d3d9.vrWarthogRamForce", 3.0f),
      config.getOption<float>("d3d9.vrWarthogRamDamage", 1.5f), config.getOption<float>("d3d9.vrWarthogRamThrow", 0.9f),
      config.getOption<float>("d3d9.vrWarthogRamKeep", 0.88f));
    vrWarthogJumpConfigure(config.getOption<bool>("d3d9.vrWarthogJump", true), config.getOption<float>("d3d9.vrWarthogFallGravity", 9.81f),
      config.getOption<float>("d3d9.vrWarthogLaunchMax", 8.0f), config.getOption<float>("d3d9.vrWarthogAirTimerCap", 1.6f),
      config.getOption<bool>("d3d9.vrWarthogAirVelocitySync", false));
    vrWarthogChaseConfigure(config.getOption<bool>("d3d9.vrWarthogChaseSmooth", true), config.getOption<float>("d3d9.vrWarthogChaseYawOmega", 3.5f));
    vrCarChaseConfigure(config.getOption<bool>("d3d9.vrCarChaseSpeed", true), config.getOption<float>("d3d9.vrCarChaseBackFast", 10.0f),
      config.getOption<float>("d3d9.vrCarChaseOverFast", 3.8f), config.getOption<float>("d3d9.vrCarChaseSpeedFull", 90.0f));
    // 03/12 (user: in vehicles 'delayed frames' and sickness, worst in third person fast and turning; vr_ride_comfort.cpp): the lazy chase
    // camera, the horizon lock 0-100 %, the rest frame in third person, the vehicle performance mode (the VR menu's 'Conforto no veiculo'
    // rows win once chosen there)
    vrRideComfortConfigure(config.getOption<bool>("d3d9.vrRideLazyChase", true), config.getOption<float>("d3d9.vrRideLazyRadius", 2.0f),
      config.getOption<int32_t>("d3d9.vrRideHorizonGround", 100), config.getOption<int32_t>("d3d9.vrRideHorizonAir", 0),
      config.getOption<float>("d3d9.vrRideHorizonFilterGround", 0.35f), config.getOption<float>("d3d9.vrRideHorizonFilterAir", 0.0f),
      config.getOption<int32_t>("d3d9.vrRideRestFrame", 0), config.getOption<int32_t>("d3d9.vrRidePerf", 1));
    // 04/12 (user on 339d: "the camera is still not good in THIRD PERSON"): the chase's camera mode (0 as before, 1 smooth, 2 reposition),
    // its heading's band / time / most rate, the reposition's distance / angle, the vignette by the camera's own turning
    vrRideChaseConfigure(config.getOption<int32_t>("d3d9.vrRideCameraMode", 1), config.getOption<float>("d3d9.vrRideChaseYawSeconds", 1.0f),
      config.getOption<float>("d3d9.vrRideChaseYawBand", 10.0f), config.getOption<float>("d3d9.vrRideChaseYawMost", 40.0f),
      config.getOption<float>("d3d9.vrRideSnapDistance", 30.0f), config.getOption<float>("d3d9.vrRideSnapAngle", 45.0f),
      config.getOption<int32_t>("d3d9.vrRideChaseVignette", 50));
    // 08/12 (camsuave0812): chase mode 6 'Presa suave (rumo pela cabeca)': the dead zone (deg), the heading spring's time (s), its most
    // turn (deg/s) and change (deg/s2) (vr_ride_comfort.h vrRideSmoothYaw)
    vrRideSmoothConfigure(config.getOption<float>("d3d9.vrRideSmoothDeadZone", 35.0f), config.getOption<float>("d3d9.vrRideSmoothSeconds", 0.8f),
      config.getOption<float>("d3d9.vrRideSmoothMost", 45.0f), config.getOption<float>("d3d9.vrRideSmoothAccel", 60.0f));
    // 04/12 (user on d6f0: "improved only a little"; 50 % of the slots repeated): a repeated frame in a vehicle view submitted turned by
    // the camera's turn since it was drawn (vr_openxr_backend.cpp)
    vrRideReprojectConfigure(config.getOption<bool>("d3d9.vrRideReproject", true), config.getOption<float>("d3d9.vrRideReprojectMost", 10.0f),
      config.getOption<bool>("d3d9.vrRideReprojectFlip", false));
    // 10/12 (yawwarp1012): a slot with no new game frame shows the last one with the world beyond a cut turned by the game camera's own yaw
    // since it was drawn (vehicles in first and third person, the stick's smooth turn), the near things and our panels still (vr_yaw_warp.cpp)
    vrYawWarpConfigure(config.getOption<bool>("d3d9.vrRepeatYawWarp", false), config.getOption<float>("d3d9.vrRepeatYawWarpNearM", 3.5f),
      config.getOption<float>("d3d9.vrRepeatYawWarpNearThirdM", 10.0f), config.getOption<float>("d3d9.vrRepeatYawWarpNearFootM", 1.5f),
      config.getOption<float>("d3d9.vrRepeatYawWarpMostDeg", 10.0f),
      config.getOption<float>("d3d9.vrRepeatYawWarpMinDeg", 0.05f), config.getOption<bool>("d3d9.vrRepeatYawWarpFlip", false));
    // 10/12 (yawwarp4-1012): the warp on the external upscaler's (FSR 4) frames only when asked, until 'worse with FSR 4' is proven
    if (config.getOption<bool>("d3d9.vrRepeatYawWarp", false))
      vrYawWarpSetHost(config.getOption<bool>("d3d9.vrRepeatYawWarpHost", false));
    // 04/12 b (cdec: the race track flickering): in a vehicle seat the visibility pass never switches back to the game's camera
    vrRideCullConfigure(config.getOption<bool>("d3d9.vrRideCullFromEyes", true));
    // 04/12 d (5dc7: frames shown 1, 2, 1, 2, 3 slots apart at 90 Hz): new frames on an even grid of slots (0 off, 1 vehicles, 2 always)
    // 04/12 g (the 2044 log: with the lock on, 36 fps shown of a game at 55-64; the user's best ride, the hover bike, had it off): off by default
    vrRideCadenceConfigure(config.getOption<int32_t>("d3d9.vrRideCadence", 0));
    // 04/12 e (73de: "turns need to be smoothed MORE in first AND third person"): the first-person turn smoothing (0 off, 1 normal, 2 strong,
    // 3 most) and vignette (%), the chase camera's turn smoothing (1 normal, 2 strong, 3 most) (vr_ride_comfort.h)
    vrRideTurnConfigure(config.getOption<int32_t>("d3d9.vrRideFirstYaw", 2), config.getOption<int32_t>("d3d9.vrRideFirstVignette", 60),
      config.getOption<int32_t>("d3d9.vrRideChaseYaw", 2));
    // 04/12 f (user on 812f: "an option BY STEPS, like walking on foot"): the vehicle's turn by steps (d3d9.vrRideFirstYaw 4 / d3d9.vrRideCameraMode 3);
    // the step defaults to the on-foot snap turn's (d3d9.vrSnapTurnAngle), a short blink at each step (seconds, 0 none)
    vrRideStepConfigure(config.getOption<float>("d3d9.vrRideStepDegrees", config.getOption<float>("d3d9.vrSnapTurnAngle", 30.0f)),
      config.getOption<float>("d3d9.vrRideStepBlink", 0.12f));
    // 04/12 g (user: "the Hover Bike in FIRST person is almost perfect"): the bikes' / cars' seat jolts absorbed in first person (off until tested)
    vrRideFirstSwayConfigure(config.getOption<bool>("d3d9.vrRideFirstSway", false));
    // 04/12 (user: New Vegas Drivables' thermal vision and door minigun for OUR Vertibird): X held + Y cycles the thermal view (vr_thermal.cpp,
    // drawn in FSR 1's last pass); the vanilla minigun at its jump door, taken by a grip, fired by the right trigger (vr_door_gun.cpp)
    vrThermalConfigure(config.getOption<bool>("d3d9.vrVertibirdThermal", true));
    // 04/12 later (user: "people and creatures must glow: copy it completely"): the living actors hot in it, the dead cooling (s)
    vrThermalHeatConfigure(config.getOption<bool>("d3d9.vrVertibirdThermalBodies", true), config.getOption<float>("d3d9.vrVertibirdThermalCoolSeconds", 45.0f));
    // 05/12 (user: "the mod's NIGHT VISION that marks NPCs or cars in GREEN"): its vehicles and fires in the same mask (the thermal views' and the
    // scopes' marking, only while one is on): New Vegas Drivables' vehicles and our own cars hot while moving, the mod's fire names
    vrThermalHeatConfigureMore(config.getOption<bool>("d3d9.vrThermalVehicles", true), config.getOption<bool>("d3d9.vrThermalFires", true));
    vrDoorGunConfigure(config.getOption<bool>("d3d9.vrVertibirdDoorGun", true));
    // 30/11 (driving smoothness, the c097 log): the glide follows jumps; the per-frame bursts off; the car model out of the activation pick
    vrWarthogGlideAirConfigure(config.getOption<bool>("d3d9.vrWarthogGlideAirFollow", true));
    vrWarthogFrameBurstsConfigure(config.getOption<bool>("d3d9.vrWarthogFrameBursts", false));
    vrCarModelNoPickConfigure(config.getOption<bool>("d3d9.vrCarModelNoPick", true));
    // 30/11 own cars, stage 1 (vr_own_car.cpp; FNVVR - Veiculos.esp, no Halo Warthog)
    vrOwnCarConfigure(config.getOption<bool>("d3d9.vrOwnCar", true), config.getOption<bool>("d3d9.vrOwnCarDiag", true),
      config.getOption<float>("d3d9.vrOwnCarGravity", 9.81f), config.getOption<float>("d3d9.vrOwnCarSpeedScale", 1.0f),
      config.getOption<float>("d3d9.vrOwnCarGrip", 1.0f), config.getOption<float>("d3d9.vrOwnCarEyeAboveSeat", 0.70f),
      config.getOption<float>("d3d9.vrOwnCarWheelDegrees", 90.0f), config.getOption<bool>("d3d9.vrOwnCarHits", true),
      config.getOption<float>("d3d9.vrOwnCarHitForce", 3.0f), config.getOption<float>("d3d9.vrOwnCarHitDamage", 1.5f),
      config.getOption<float>("d3d9.vrOwnCarHitThrow", 0.9f), config.getOption<bool>("d3d9.vrOwnCarSounds", true));
    // 30/11 later: the horn, the followers in the free seats
    vrOwnCarConfigureMore(config.getOption<bool>("d3d9.vrOwnCarHorn", true), config.getOption<bool>("d3d9.vrOwnCarFollowers", true),
      config.getOption<float>("d3d9.vrOwnCarFollowerRange", 25.0f), config.getOption<float>("d3d9.vrOwnCarRiderSitDown", 43.0f),
      config.getOption<float>("d3d9.vrOwnCarSize", 1.15f));
    // 01/12: the cars' life
    vrOwnCarConfigureLife(config.getOption<bool>("d3d9.vrOwnCarMovingCollision", true), config.getOption<bool>("d3d9.vrOwnCarHealth", true),
      config.getOption<float>("d3d9.vrOwnCarMaxHP", 400.0f), config.getOption<bool>("d3d9.vrOwnCarWreck", true),
      config.getOption<int32_t>("d3d9.vrOwnCarReplaceCost", 200), config.getOption<bool>("d3d9.vrOwnCarHeal", true),
      config.getOption<float>("d3d9.vrOwnCarHealPerSecond", 0.5f), config.getOption<float>("d3d9.vrOwnCarRepairCapsPerHp", 0.5f),
      config.getOption<bool>("d3d9.vrOwnCarFuel", true), config.getOption<float>("d3d9.vrOwnCarFuelRate", 1.0f),
      config.getOption<float>("d3d9.vrOwnCarFuelPerFlamerFuel", 2.5f));
    // 05/12 E (crash-0512-cfe112.md): the riding box keyframed and moved by velocity while it rides (off: FIXED, put on the car each frame)
    vrOwnCarConfigureRideBox(config.getOption<bool>("d3d9.vrOwnCarRideBoxKeyframed", false));
    // 06/12 (combate, painel 'explosao-sem-xp'): our blast / ram damage counted as the player's, so the game's kill XP comes
    vrOwnCarConfigureBlastCredit(config.getOption<bool>("d3d9.vrBlastCreditsPlayer", true));
    vrOwnCarConfigureStage2(config.getOption<bool>("d3d9.vrOwnCarMapMarker", true), config.getOption<bool>("d3d9.vrOwnCarDelivery", true));
    vrOwnCarConfigureDecals(config.getOption<bool>("d3d9.vrOwnCarBulletDecals", true));
    vrOwnCarConfigureBoxRetry(config.getOption<bool>("d3d9.vrOwnCarBoxRetryLimit", true));
    // 04/12 (user approved items 1 and 2 of fnv-re\carros-comparacao.md): our cars' impact sounds (the game's own) and the controllers' pulses / engine rumble
    // 05/12 (the personal tanks; user: drive "as in the game", aim with the HEAD, B the next seat): d3d9.vrOwnTanks (turrets, guns,
    // tracks), vrOwnTankAim (0 head, 1 right hand, 2 head + right stick smooth, 3 snap), vrOwnTankTraverse / Elevate (deg/s),
    // vrOwnTankStickMode (0 the game's: toward where the left stick points in the view, 1 classic), vrOwnTankDiag
    vrOwnTankConfigure(config.getOption<bool>("d3d9.vrOwnTanks", true), config.getOption<int32_t>("d3d9.vrOwnTankAim", 2),
      config.getOption<float>("d3d9.vrOwnTankTraverse", 40.0f), config.getOption<float>("d3d9.vrOwnTankElevate", 20.0f),
      config.getOption<bool>("d3d9.vrOwnTankDiag", true));
    // 05/12 B: the tanks' stick mode, boarding into third person, the next seat's button, the crew dies, the HUD (size %, height under
    // the gaze), their sounds, the AA's missiles steered to the lock; the VR menu's rows rule over these
    vrOwnTankConfigureMore(config.getOption<int32_t>("d3d9.vrOwnTankStickMode", 0), config.getOption<bool>("d3d9.vrOwnTankThirdPerson", false),
      config.getOption<int32_t>("d3d9.vrOwnTankSeatButton", 0), config.getOption<bool>("d3d9.vrOwnTankCrewDies", true),
      config.getOption<bool>("d3d9.vrOwnTankHud", true), config.getOption<int32_t>("d3d9.vrOwnTankHudSize", 100),
      config.getOption<int32_t>("d3d9.vrOwnTankHudDrop", 0), config.getOption<bool>("d3d9.vrOwnTankSounds", true),
      config.getOption<bool>("d3d9.vrOwnTankHoming", true));
    // 05/12 C: how high in the hatch (0 inside: the eyes 0.30 m over its rim; 1 head out: 0.60 m)
    vrOwnTankConfigureSeat(config.getOption<int32_t>("d3d9.vrOwnTankSeatHeight", 0));
    // 05/12 D: our body hidden in the tanks (d3d9.vrOwnTankHideBody), firing only with the barrel on the aim point (vrOwnTankFireAligned),
    // the cannon shell's fall in g for its elevation (vrOwnTankShellDrop)
    vrOwnTankConfigureAim(config.getOption<bool>("d3d9.vrOwnTankHideBody", true), config.getOption<int32_t>("d3d9.vrOwnTankFireAligned", 0),
      config.getOption<float>("d3d9.vrOwnTankShellDrop", 1.5f));
    // 05/12 E: the right stick's turn of the view and the turret (deg/s; by steps when the player's turning is by steps)
    vrOwnTankConfigureStick(config.getOption<int32_t>("d3d9.vrOwnTankStickSpeed", 60));
    // 05/12 E: our blast where a shell / missile of the tanks goes off (m, HP at its middle)
    vrOwnTankConfigureBlast(config.getOption<float>("d3d9.vrOwnTankShellBlastRadius", 15.0f), config.getOption<float>("d3d9.vrOwnTankShellBlastDamage", 600.0f),
      config.getOption<float>("d3d9.vrOwnTankMissileBlastRadius", 10.0f), config.getOption<float>("d3d9.vrOwnTankMissileBlastDamage", 300.0f));
    // 06/12: the right stick turns the hull (0) / only the view and turret (1) / nothing (2); the shell's blast rows (m, HP)
    vrOwnTankConfigureRightStick(config.getOption<int32_t>("d3d9.vrOwnTankRightStick", 0), config.getOption<int32_t>("d3d9.vrOwnTankBlastRadius", 15),
      config.getOption<int32_t>("d3d9.vrOwnTankBlastDamage", 600));
    vrOwnCarConfigureFeel(config.getOption<bool>("d3d9.vrOwnCarImpactSounds", true), config.getOption<bool>("d3d9.vrOwnCarHaptics", true),
      config.getOption<float>("d3d9.vrOwnCarHapticsAmp", 1.0f), config.getOption<float>("d3d9.vrOwnCarHapticsRumble", 1.0f));
    // 04/12 later (user: "e os PNEUS, da para furar?"): our cars' tyres burst by shots near a wheel
    vrOwnCarConfigureTyres(config.getOption<bool>("d3d9.vrOwnCarTyres", true), config.getOption<int32_t>("d3d9.vrOwnCarTyreHits", 2));
    // 04/12 later b (user: the flat tyre not seen; "nao pega FOGO"; "nao tem MARCA DE PNEU"): our cars' effects
    vrOwnCarConfigureEffects(config.getOption<bool>("d3d9.vrOwnCarTyreVisible", true), config.getOption<bool>("d3d9.vrOwnCarFire", true),
      config.getOption<float>("d3d9.vrOwnCarFireSeconds", 8.0f), config.getOption<float>("d3d9.vrOwnCarFireHurt", 5.0f),
      config.getOption<int32_t>("d3d9.vrOwnCarFxMethod", 2), config.getOption<bool>("d3d9.vrOwnCarFxDiag", false),
      config.getOption<bool>("d3d9.vrOwnCarTyreSmoke", true), config.getOption<bool>("d3d9.vrOwnCarSkidMarks", true),
      config.getOption<float>("d3d9.vrOwnCarMarkSeconds", 40.0f), config.getOption<bool>("d3d9.vrOwnCarWreckFlight", true),
      config.getOption<int32_t>("d3d9.vrOwnCarWreckExplosion", 1));
    vrWarthogTurretBackConfigure(config.getOption<float>("d3d9.vrWarthogTurretBack", 0.45f));
    vrWarthogTurretGrabConfigure(config.getOption<float>("d3d9.vrWarthogTurretGrabCm", 70.0f));
    vrWarthogSkeletonResetConfigure(config.getOption<bool>("d3d9.vrWarthogSkeletonReset", true));
    // 30/11 stage 27: the mod's exit idle (gunner_exit / driver_exit) freed once past its ease-in, after a quick exit
    vrWarthogExitIdleClearConfigure(config.getOption<bool>("d3d9.vrWarthogExitIdleClear", true));
    // 30/11 stage 28: the vehicles' review (fnv-re/veiculos-bugs-revisao.md), each item its key
    vrWarthogStage28Configure(config.getOption<bool>("d3d9.vrWarthogNodeGuard", true), config.getOption<bool>("d3d9.vrWarthogGlideLeakProof", true),
      config.getOption<bool>("d3d9.vrWarthogGlideRestore", false), config.getOption<bool>("d3d9.vrWarthogOwnBodyResend", true),
      config.getOption<bool>("d3d9.vrWarthogLoadReset", true), config.getOption<bool>("d3d9.vrWarthogSkeletonStandOnly", true),
      config.getOption<bool>("d3d9.vrWarthogRamSkipPeers", true), config.getOption<bool>("d3d9.vrWarthogSeatViewReset", true),
      config.getOption<bool>("d3d9.vrWarthogPrecompile", true), config.getOption<bool>("d3d9.vrWarthogNoTurretWithModel", true),
      config.getOption<bool>("d3d9.vrWarthogNetTurretBody", true), config.getOption<bool>("d3d9.vrWarthogGateOtherVehicles", true),
      config.getOption<float>("d3d9.vrWarthogDiagEvery", 0.5f));
    // 30/11 stage 29: the mod's exit clips not started with our quick exit (ExitRequest / TurretExitStart.gek)
    vrWarthogSkipExitClipConfigure(config.getOption<bool>("d3d9.vrWarthogSkipExitClip", true));
    // 30/11 stage 30: the controls given back / the player freed after leaving a Warthog seat (the naoanda log)
    vrWarthogUnstickConfigure(config.getOption<bool>("d3d9.vrWarthogUnstick", true));
    // 30/11 stage 24: the inventory click with no item selected (the 1e6d crash)
    vrInventorySelectGuardInstall(config.getOption<bool>("d3d9.vrInventorySelectGuard", true));
    // 30/11 stage 25: the driver's eye gimbal, over the wheel
    vrWarthogEyeGimbalConfigure(config.getOption<bool>("d3d9.vrWarthogEyeGimbal", false), config.getOption<float>("d3d9.vrWarthogEyeGimbalSeconds", 0.35f),
      config.getOption<float>("d3d9.vrWarthogEyeGimbalRangeCm", 12.0f), config.getOption<float>("d3d9.vrWarthogEyeOverWheelCm", 15.0f));
    vrWarthogEyeFixedConfigure(config.getOption<bool>("d3d9.vrWarthogEyeFixed", true), config.getOption<bool>("d3d9.vrWarthogEyeFollowPitch", true));
    // 30/11: first person, the view's orientation from the car smoothed
    vrWarthogEyeSmoothConfigure(config.getOption<bool>("d3d9.vrWarthogEyeSmooth", true), config.getOption<float>("d3d9.vrWarthogEyeSmoothSeconds", 0.2f));
    // 30/11: first person turning comfort: the steady yaw and the vignette
    vrWarthogTurnComfortConfigure(config.getOption<bool>("d3d9.vrWarthogEyeYawSteady", true), config.getOption<float>("d3d9.vrWarthogEyeYawRateSeconds", 0.25f),
      config.getOption<float>("d3d9.vrWarthogEyeYawAccel", 360.0f), config.getOption<bool>("d3d9.vrWarthogTurnVignette", true),
      config.getOption<float>("d3d9.vrWarthogTurnVignetteStrength", 0.6f), config.getOption<float>("d3d9.vrWarthogTurnVignetteFrom", 20.0f));
    // 14/11 (online: BT dismissed, the Drop Marker then could not call another: its empty clip's reload refused for the hands)
    vrSetCallItemsGameReload(config.getOption<bool>("d3d9.vrCallItemsGameReload", true));
    // 14/11: 'BT: Dispensar' in the VR menu asks for a second press (it was given from the Vehicles tab by a slip)
    vrSetTitanDismissConfirm(config.getOption<bool>("d3d9.vrTitanDismissConfirm", true));
    // 14/11 (online: a called Vertibird could not be boarded, no activation of it): its door knob healed once landed
    {
      void vrSetVertibirdCallHealKnob(bool on);  // vr_aircraft.h
      vrSetVertibirdCallHealKnob(config.getOption<bool>("d3d9.vrVertibirdCallHealKnob", true));
    }
    // 13/11: the clip held to the inventory (infinite ammo of tube shotguns); MODWVR's tube guns
    {
      VrReloadStyles styles;
      styles.ammoGuard           = config.getOption<bool>("d3d9.vrAmmoGuard", true);
      styles.tubeWorkEachShot    = config.getOption<bool>("d3d9.vrTubeWorkEachShot", true);
      styles.tubeEjectsLive      = config.getOption<bool>("d3d9.vrTubeEjectsLive", true);
      styles.tubeOneRoundPerGrab = config.getOption<bool>("d3d9.vrTubeOneRoundPerGrab", true);
      vrSetReloadStyles(styles);
    }
    // 30/10 (user: the magazine must sit a little above the hand): raised along itself out of the hand (cm)
    vrSetMagazineGripRaise(config.getOption<float>("d3d9.vrMagazineGripRaise", 4.5f) / 100.0f);
    vrLensMaskEllipse(config.getOption<float>("d3d9.vrLensMaskEllipse", 1.15f));
    vrLensMaskBlack(config.getOption<bool>("d3d9.vrLensMaskBlack", false));
    g_vrHoldExposureRightEye = config.getOption<bool>("d3d9.vrHoldExposureRightEye", false);
    g_vrComfortEffects = config.getOption<bool>("d3d9.vrComfortEffects", true);
    // 05/11: people's textures a finer mip than the world's (negative: sharper; 0 off)
    g_vrActorLodBias = std::clamp(config.getOption<float>("d3d9.vrActorLodBias", -0.75f), -2.0f, 0.0f);
    Logger::info(str::format("VR: Skinned draws (people, the arms) sample ", g_vrActorLodBias, " mips finer than the world (d3d9.vrActorLodBias)"));
    vrLensMaskConfigure(config.getOption<bool>("d3d9.vrLensMask", true), config.getOption<bool>("d3d9.vrLensMaskDebug", false));
    // 29/10: the game's depth bias (decals) multiplied, 1 as the game does
    g_vrDepthBiasScale = std::clamp(config.getOption<float>("d3d9.vrDepthBiasScale", 1.0f), 0.0f, 64.0f);
    // 29/10: alpha to coverage on every alpha-tested draw on a multisampled target
    g_vrForceAlphaToCoverage = config.getOption<bool>("d3d9.vrForceAlphaToCoverage", false);
    Logger::info(str::format("VR: Alpha to coverage on every alpha-tested draw (d3d9.vrForceAlphaToCoverage): ",
      g_vrForceAlphaToCoverage ? "on" : "off"));
    Logger::info(str::format("VR: The game's depth bias (its decals') is drawn ", g_vrDepthBiasScale, " times (d3d9.vrDepthBiasScale)"));
    vrFsrConfigure(config.getOption<bool>("d3d9.vrFsr", true), config.getOption<float>("d3d9.vrFsrSharpness", 1.0f),
      config.getOption<float>("d3d9.vrFsrContrast", -2.0f));
    vrSetPhysicsGrabWanted(config.getOption<bool>("d3d9.vrPhysicsGrab", true));
    {
      // 13/11: MODWVR 1.1.4's adjustable places on the body and their purple balls
      VrBodySlotSettings slots;
      slots.adjust      = config.getOption<bool>("d3d9.vrBodySlotAdjust", slots.adjust);
      slots.holdSeconds = std::clamp(config.getOption<float>("d3d9.vrBodySlotHoldSeconds", slots.holdSeconds), 0.5f, 10.0f);
      slots.balls       = config.getOption<bool>("d3d9.vrBodySlotBalls", slots.balls);
      slots.useSaved    = config.getOption<bool>("d3d9.vrBodySlotUseSaved", slots.useSaved);
      slots.pipBoy      = config.getOption<bool>("d3d9.vrBodySlotPipBoy", slots.pipBoy);
      vrSetBodySlotSettings(slots);
      Logger::info(str::format("VR: Body slots (MODWVR): hold-to-move ", slots.adjust ? "on" : "off", " (", slots.holdSeconds,
        " s), purple balls ", slots.balls ? "on" : "off", ", saved places ", slots.useSaved ? "used" : "NOT used",
        ", the held Pip-Boy's place ", slots.pipBoy ? "movable" : "fixed (d3d9.vrBodySlotPipBoy = False)"));
    }
    {
      // 13/11: world objects held as MODWVR 1.1.4 holds them
      VrGrabModwvrSettings grab;
      grab.palm              = config.getOption<bool>("d3d9.vrGrabModwvrPalm", grab.palm);
      grab.palmGap           = std::clamp(config.getOption<float>("d3d9.vrGrabPalmGap", grab.palmGap), 0.0f, 0.1f);
      grab.palmShiftMost     = std::clamp(config.getOption<float>("d3d9.vrGrabPalmShiftMost", grab.palmShiftMost), 0.0f, 0.3f);
      grab.wrapFingers       = config.getOption<bool>("d3d9.vrGrabWrapFingers", grab.wrapFingers);
      grab.fingerRadius      = std::clamp(config.getOption<float>("d3d9.vrGrabFingerRadius", grab.fingerRadius), 0.0f, 0.03f);
      grab.skinClearance     = std::clamp(config.getOption<float>("d3d9.vrGrabSkinClearance", grab.skinClearance), 0.0f, 0.03f);
      grab.wrapOverTracking  = config.getOption<bool>("d3d9.vrGrabWrapOverTracking", grab.wrapOverTracking);
      grab.throwHandVelocity = config.getOption<bool>("d3d9.vrGrabThrowHandVelocity", grab.throwHandVelocity);
      vrSetGrabModwvrSettings(grab);
      Logger::info(str::format("VR: Grab (MODWVR): palm on the surface ", grab.palm ? "on" : "off", " (gap ", grab.palmGap * 100.0f,
        " cm, slide up to ", grab.palmShiftMost * 100.0f, " cm), finger capsules ", grab.wrapFingers ? "on" : "off", " (",
        (grab.fingerRadius + grab.skinClearance) * 100.0f, " cm), over the finger sensors ", grab.wrapOverTracking ? "on" : "off",
        ", throw with the hand's velocity ", grab.throwHandVelocity ? "on" : "off"));
    }
    logGameThreadSettings();
    vrLogGameIni();
    bool headsetResolution = config.getOption<bool>("d3d9.vrHeadsetResolution", true);
    // Fraction of the headset's eye size the game renders at (both directions); the eye copy scales it back up.
    // 1 = the headset's size. Lower = fewer pixels per frame, the 4:3 target still keeps the width above the eye's.
    // 29/10 (user: the render resolution a bit higher, 1.05): up to 1.5, drawn larger than the eye and shrunk to it
    g_vrRenderScale = std::clamp(config.getOption<float>("d3d9.vrRenderScale", 1.0f), 0.5f, 1.5f);

    // 05/11 (user: the render resolution in the VR menu): the menu's choice over dxvk.conf's
    if (options.renderScale)
      g_vrRenderScale = std::clamp(float(options.renderScale) / 100.0f, 0.5f, 1.5f);

    // 19/11 (user: the resolution as MODWVR's, a percentage of the AREA): with FSR 1 the game drawn at the square root of the
    // menu's area per side, the eye image the headset's size (FSR 1 enlarges, or the copy shrinks above 100 %)
    if (!vrGameIniFsr3() && options.fsr3AreaSet) {
      float area = float(VrFsr3AreaPercents[std::min(options.fsr3Area, VrFsr3AreaSteps - 1)]);
      g_vrRenderScale = std::clamp(std::sqrt(area / 100.0f), 0.5f, 1.5f);
      Logger::info(str::format("VR: Resolution (FSR 1): ", area, " % of the eye's area (the VR menu), drawn at ", g_vrRenderScale, " a side"));
    }

    // 05/12 round 9 (perf-0512): where the resolution comes from, in one line (052325: RenderScale edited by hand, Fsr3Area won)
    Logger::info(str::format("VR: Resolution source: ", vrGameIniFsr3() ? std::string("FSR 3.1's rows")
      : options.fsr3AreaSet ? str::format("the VR menu's '% da area' row (Fsr3Area=", options.fsr3Area, " = ",
          VrFsr3AreaPercents[std::min(options.fsr3Area, VrFsr3AreaSteps - 1)], " % of the eye's area); RenderScale in vr_options.ini is written from it and not read")
      : options.renderScale ? str::format("RenderScale=", options.renderScale, " in vr_options.ini (no '% da area' row chosen)")
      : std::string("dxvk.conf's d3d9.vrRenderScale"), "; drawn at ", g_vrRenderScale, " a side"));

    // 19/11: the VR menu's Upscaler = FSR temporal: drawn at its quality's size (per side), enlarged by FSR 2 with the
    // depth and the camera's motion; anything failing goes back to FSR 1
    {
      // 19/11 (user: FSR 3.1 approved): FSR 3.1 for everyone, its mode from the VR menu (FSR 1 only if it fails, or with
      // d3d9.vrFsr3 = False in dxvk.conf)
      // 19/11 (user back on FSR 1, 4c4d2b2e8912): FSR 3.1 only with d3d9.vrFsr3 = True, while its wobble is found
      // 05/12 (fsr-certo-0512): d3d9.vrImageMode 1 / the VR menu's "Imagem: modo" = FSR 3.1 temporal the MODWVR way (test): this path
      // with the game's MSAA off (vr_game_ini.cpp), real jitter, the eye's own columns, the scene's depth, the hands' capsules reactive,
      // MODWVR's ratios (Quality 1.5, Balanced 1.7, Performance 2.0 a side) under the menu's resolution (% of the area, as today)
      bool modwvrWay = vrGameIniImageMode() == 1;
      bool temporal = config.getOption<bool>("d3d9.vrFsr3", false) || modwvrWay;
      vrFsr2SetVersion(3);
      vrFsr2SetGameMsaa(modwvrWay ? 1u : temporal ? (options.fsr3Msaa == 2 ? 4u : options.fsr3Msaa == 1 ? 2u : 1u) : 1u);

      if (temporal) {
        g_vrOutputScale = std::sqrt(float(VrFsr3AreaPercents[std::min(options.fsr3Area, VrFsr3AreaSteps - 1)]) / 100.0f);
        g_vrRenderScale = g_vrOutputScale * VrFsr3Scales[std::min(options.fsr3Quality, VrFsr3QualitySteps - 1)];
      }

      // 08/12 (fsr4-0812): "Imagem: como o MODWVR (FSR 4)": his resolution row (% a side, 150 = his default) instead of the menu's % of the area;
      // chooseResolution makes it area-equivalent to his eye (d3d9.vrModwvrImageBase) once the headset's eye size is known
      g_vrMwImage = vrGameIniModwvrImage() && modwvrWay;
      if (g_vrMwImage) {
        g_vrOutputScale = float(vrGameIniModwvrImageRes()) / 100.0f;
        g_vrMwBase = config.getOption<std::string>("d3d9.vrModwvrImageBase", "2987 2240");
        g_vrFsr31NativeBase = config.getOption<std::string>("d3d9.vrFsr31NativeBase", "2960 2220");
      }

      // 05/12 stage 1 (the external upscaler): its output capped so its cost fits (FSR 4 measured 9.1 ms for both eyes at 2987x3215,
      // 4.9 ms at 2240x2412): automatic = 0.84 a side of the headset's eye (~70 % of the area), or the eye's size, or the menu's Resolution
      const int upscalerHost = vrGameIniUpscalerHost();
      // 11/12 (fsr31nativo-1112): MODWVR's Upscaler=FSR: FSR 3.1 made in the game (MODWVR 0x1060a660: native when FSR is chosen and the
      // Vulkan side started), no host; the descriptor pool of the FFX backend cut (d3d9.vrFsr31NativePoolPerSet, 64; 0 = AMD's 512)
      g_vrFsr31Native = vrGameIniFsr31Native() && modwvrWay && upscalerHost == 0;
      const uint32_t fsr31NativePool = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrFsr31NativePoolPerSet", 64), 0, 512));

      // 06/12 round 9: the in-game FSR 3.1: the cabin's distance riding; the memory guard (a size step inside his mode, never a mode switch)
      vrFsr2SetVehicleAttached(config.getOption<float>("d3d9.vrFsr2VehicleAttachedMetres", 3.0f));

      if (upscalerHost == 0 && modwvrWay) {
        std::string why;

        // 06/12 round 10: one step down a time - 1: 125 % of the area (1.118 a side) at most, 2: 100 %
        const int step = vrFsr2MemoryStep();
        const float cap = step >= 2 ? 1.0f : 1.11803f;

        if (g_vrFsr31Native && fsr31NativePool > 0 && vrFsr2MemoryLowLastTime(why) && step > 0) {
          Logger::info(str::format("VR: FSR 3.1 native: the memory guard's file (", why, ") came from AMD's descriptor pool (~500 MB a context); "
            "with the pool cut to ", fsr31NativePool, " a set its output cap is NOT applied (the in-session guard still watches)"));
        } else if (vrFsr2MemoryLowLastTime(why) && step > 0 && g_vrOutputScale > cap) {
          Logger::warn(str::format("VR: FSR 3.1: memory guard: the 32-bit address space ran low in this mode before (", why,
            "); this start FSR 3.1's output is held at ", step >= 2 ? "100" : "125", " % of the headset's area (", g_vrOutputScale, " -> ", cap,
            " a side); the image mode is unchanged; the file fnvvr\\fsr3-memoria-baixa.txt goes after 10 minutes with over 400 MB free"));
          g_vrOutputScale = cap;
        }
      }

      if (upscalerHost > 0) {
        const int output = vrGameIniUpscalerHostOutput();
        const float wanted = g_vrOutputScale;
        if (output == 0)
          g_vrOutputScale = std::min(g_vrOutputScale, 0.84f);
        else if (output == 1)
          g_vrOutputScale = std::min(g_vrOutputScale, 1.0f);
        Logger::info(str::format("VR: Upscaler host (the VR menu): ", upscalerHost == 1 ? "FSR 4 (AMD)" : upscalerHost == 3 ? "FSR 3.1 (AMD)" : "DLSS (NVIDIA)", ", output ",
          output == 0 ? "automatic" : output == 1 ? "the eye's size" : "the menu's Resolution", ": ", g_vrOutputScale, " a side of the headset's eye (the menu's Resolution asks ",
          wanted, ")"));
      }

      vrFsr2SetHostWay(upscalerHost > 0);
      // 08/12 (eyeshape0812): the game's target 4:3 with the eye's drawn area, the eye's own frustum over all of it (MODWVR's eye shape:
      // nothing drawn and thrown away), FSR / the host given the whole target; False = the widened drawing and its columns, as before
      g_vrMwEyeShape = g_vrMwImage && upscalerHost > 0 && config.getOption<bool>("d3d9.vrModwvrEyeShape", true);
      // 11/12 (fsr31nativo-1112): MODWVR's native FSR takes a CROP of the drawing ("eye %d's crop %ux%u", MODWVR 0x10641b20): the widened
      // drawing and the eye's columns by default; d3d9.vrFsr31NativeEyeShape True = the eye shape of the FSR 4 mode
      if (g_vrFsr31Native)
        g_vrMwEyeShape = config.getOption<bool>("d3d9.vrFsr31NativeEyeShape", false);
      // 05/12 round 5: what draws the eyes, said once at start (the dashboard reads this, not the FSR 3.1 path's own lines)
      Logger::info(upscalerHost > 0
        ? str::format("VR: Image path at start: EXTERNAL ", upscalerHost == 1 ? "FSR 4 (AMD)" : upscalerHost == 3 ? "FSR 3.1 (AMD)" : "DLSS (NVIDIA)", " through the 64-bit host (FSR 1 for the first frames while it starts; "
                      "'VR: Image path now:' when it draws)")
        : g_vrFsr31Native ? std::string("VR: Image path at start: FSR 3.1 NATIVE IN THE GAME as MODWVR (d3d9.vrFsr31Native; 'VR: Stats fsr31native' every 5 s)")
        : vrGameIniImageMode() == 1 ? std::string("VR: Image path at start: FSR 3.1 IN THE GAME (the MODWVR way, d3d9.vrImageModeAllow)")
        : std::string("VR: Image path at start: FSR 1 + MSAA (the game's MSAA, FSR 1 enlarging)"));
      vrUpscalerHostSetDebugView(upscalerHost > 0 && config.getOption<bool>("d3d9.vrUpscalerHostDebugView", false));   // 05/12 stage 1b
      // 05/12 round 3 (vr_actor_mask.cpp): the people's / creatures' pixels reactive for the external upscaler; 0 = off (default), else the value
      vrActorMaskConfigure(upscalerHost > 0 && !g_vrMwImage ? config.getOption<float>("d3d9.vrUpscalerHostActorMask", 0.0f) : 0.0f);   // 08/12: the MODWVR mode: no mask
      // 05/12 round 3 step 2: the people's / creatures' pixels with their own (rigid) motion vectors; False = off (default)
      // 08/12 (fsr4-0812): ON in the MODWVR mode (his bObjectMotion / bRigidMotion; d3d9.vrModwvrImageActorVectors False turns it off)
      vrActorMaskConfigureVectors((upscalerHost > 0 || g_vrFsr31Native) && (g_vrMwImage ? config.getOption<bool>("d3d9.vrModwvrImageActorVectors", true)
                                                                   : config.getOption<bool>("d3d9.vrUpscalerHostActorVectors", false)));
      // 08/12 (objmv0812, vr_object_motion.cpp): per-object motion vectors - the game's own vertex shaders run again with the frame before's
      // constants into the actor mask (as MODWVR's "object motion"), used by vr_fsr2's motion pass in place of the camera's; False = off (default)
      // 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1, default True): with FSR 1 (no external upscaler, not the in-game FSR 3.1) the same
      // per-object motion, ONLY for the Frame Gen's own motion (MODWVR's velIn): drawn only while the Frame Gen captures eyes, with the
      // game's MSAA too; FSR 1 never reads it and no reactive mask is made (vrActorMaskConfigure above stays 0). False = as before
      const bool objMvFsr1Key = config.getOption<bool>("d3d9.vrObjectMotionFsr1", true);
      const bool objMvFsr1 = upscalerHost == 0 && !modwvrWay && objMvFsr1Key;
      // 11/12 (fsr31nativo-1112): MODWVR's bObjectMotion with his native FSR: ON (d3d9.vrFsr31NativeObjectMotion)
      vrActorMaskConfigureObjectMotion((upscalerHost > 0 && config.getOption<bool>("d3d9.vrObjectMotionVectors", false)) || objMvFsr1
        || (g_vrFsr31Native && config.getOption<bool>("d3d9.vrFsr31NativeObjectMotion", true)),
        uint32_t(std::max(16, config.getOption<int32_t>("d3d9.vrObjectMotionMaxDraws", 1024))));
      vrActorMaskConfigureFsr1(objMvFsr1);
      Logger::info(objMvFsr1 && vrActorMaskFsr1On()
        ? std::string("VR: Object motion for the Frame Gen with FSR 1 ON (npcfg1012, d3d9.vrObjectMotionFsr1): the people's, creatures', hands' and gun's own "
                      "motion drawn into the mask only while the Frame Gen captures eyes (MSAA too), for its velIn; nothing for FSR 1; needs "
                      "d3d9.vrFrameGenObjectMotion; 'vel_eyes' / 'objmv_fsr1' in 'VR: Stats fgmarks'")
        : str::format("VR: Object motion for the Frame Gen with FSR 1 off (npcfg1012): ", !objMvFsr1Key ? "d3d9.vrObjectMotionFsr1 False"
                      : upscalerHost > 0 ? "the external upscaler draws (its own: d3d9.vrObjectMotionVectors)"
                      : modwvrWay ? "the in-game FSR 3.1 image mode" : "the pass hook could not be taken"));
      // 05/12 round 4: the fixed 36 with the external upscaler (only while it draws and the game is under ~60 fps); False = off (default)
      void vrOpenXrCadenceHost36(bool on);   // vr_openxr_backend.cpp
      vrOpenXrCadenceHost36(upscalerHost > 0 && config.getOption<bool>("d3d9.vrUpscalerHostCadence36", false));
      // 05/12 round 6b: the VR menu's 'Virtual Desktop SSW: compatível' (any image path); never chosen = dxvk.conf's key (the backend reads it)
      if (options.sswCompatible >= 0)
        vrOpenXrSetSswCompatible(options.sswCompatible > 0);
      if (upscalerHost > 0)   // 05/12 quality round: FSR on the host's async compute queue - a TEST, off by default (self-tests: same picture, the cost
        vrUpscalerHostSetComputeQueue(config.getOption<bool>("d3d9.vrUpscalerHostComputeQueue", false));   // the same at 1974 out, not proven cheaper)
      vrUpscalerHostSetGpuTimes(config.getOption<bool>("d3d9.vrUpscalerHostGpuTimes", true));   // 08/12 (fgfix0812, measurement only)
      // 08/12 (hostslow0812, a test): the host's D3D12 queue priority - -1 the host's own (NORMAL with the async way, HIGH the old way: as
      // before), 0 NORMAL, 1 HIGH; the host's FNVVR_HOST_QUEUE_PRIORITY=normal|high wins
      vrUpscalerHostSetQueuePriority(config.getOption<int32_t>("d3d9.vrUpscalerHostQueuePriority", -1));
      // 08/12 (hostasync0812): MODWVR's async way (no same-frame wait, one post with both eyes, the output composed by the fill thread,
      // DIRECT queue NORMAL priority, the FFX context made once at full size). False: the old way, as it was
      vrUpscalerHostSetAsync(upscalerHost > 0 && config.getOption<bool>("d3d9.vrUpscalerHostAsync", true));
      // 08/12 (asyncfix0812): the menu's colour on the host's output by the fill thread's compose (False: such frames go to FSR 1, as the
      // 0016 log's every frame did); FSR 1 under the temporal upscaler only on the eye's own columns of the widened drawing
      vrUpscalerHostAsyncSetColourWanted(config.getOption<bool>("d3d9.vrUpscalerHostAsyncColour", true));
      // 09/12 (hostgpuwait0912): with the async way, the game's queue waits ON THE GPU for the host's OUT of the post `depth` back (1..3)
      // right after each post, so the host gets its turn whatever window is in front (logs 0029/0032); False = as hostasync0812
      vrUpscalerHostSetAsyncGpuWait(config.getOption<bool>("d3d9.vrUpscalerHostAsyncGpuWait", true),
        config.getOption<int32_t>("d3d9.vrUpscalerHostAsyncGpuWaitDepth", 1));
      // 10/12 (hostasync1012): the async way without the Frame Gen / the GPU wait - the ring keeps the newest done host frame for the fill
      // thread's one look (logs 0029: taken back the instant OUT came = frozen headset); the game posts at most Depth frames ahead of the
      // host's OUT (CPU check, 3 = as before), then FSR 1 for that frame after SlotWaitMs (12 = as before). Keep False = as hostasync0812
      vrUpscalerHostSetAsyncKeep(config.getOption<bool>("d3d9.vrUpscalerHostAsyncKeep", true),
        config.getOption<int32_t>("d3d9.vrUpscalerHostAsyncDepth", 3), config.getOption<float>("d3d9.vrUpscalerHostAsyncSlotWaitMs", 12.0f));
      vrFsr2SetFallbackColumns(config.getOption<bool>("d3d9.vrFsr2FallbackColumns", true));
      vrUpscalerHostSetTemporal(uint32_t(std::max(0, upscalerHost)), uint32_t(std::clamp(vrGameIniUpscalerHostQuality(), 0, 4)));

      if (modwvrWay) {
        // 05/12 quality round: the external upscaler also at native AA 1.0 and ultra quality 1.3 (FSR 4's cost follows the OUTPUT, not the
        // drawn size: self-test 2987x3215 out 6.06 / 5.81 / 5.94 / 5.77 / 5.61 ms an eye at 1.0 / 1.3 / 1.5 / 1.7 / 2.0)
        const float ratios[5] = { 1.5f, 1.7f, 2.0f, 1.0f, 1.3f };
        const char* const names[5] = { "Quality 1.5", "Balanced 1.7", "Performance 2.0", "Native AA 1.0", "Ultra Quality 1.3" };
        uint32_t q = upscalerHost > 0 ? uint32_t(std::clamp(vrGameIniUpscalerHostQuality(), 0, 4)) : uint32_t(std::clamp(vrGameIniImageQuality(), 0, 2));
        g_vrRenderScale = g_vrOutputScale / ratios[q];
        vrFsr2SetModwvrWay(true, g_vrMwImage ? 0.0f : upscalerHost > 0 ? config.getOption<float>("d3d9.vrUpscalerHostHandReactive", 0.25f)
                                                  : config.getOption<float>("d3d9.vrTemporalHandReactive", 0.8f),
          std::min(1.0f, VrFsrSharpnessValues[std::min(options.fsrSharpness, VrFsrSharpnessSteps - 1)]) * 0.5f, ratios[q], names[q]);
        // 05/12 quality round: the host's own sharpening (FSR 4's RCAS) from its row; never chosen = 0.5 as before
        if (upscalerHost > 0 && options.upscalerHostSharpness >= 0) {
          const float hostSharp[5] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
          vrFsr2SetHostSharpness(hostSharp[std::clamp(options.upscalerHostSharpness, 0, 4)]);
        }

        if (g_vrFsr31Native) {
          // 11/12 (fsr31nativo-1112): his native FSR 3.1.4: Sharpness 25 % (MODWVR.ini) -> FSR's RCAS (d3d9.vrFsr31NativeSharpness), no extra CAS,
          // no reactive (hands, near, transparency), no soft foliage, the object motion; the 5 s line 'VR: Stats fsr31native'
          const float sharp = std::clamp(config.getOption<float>("d3d9.vrFsr31NativeSharpness", 0.25f), 0.0f, 1.0f);
          vrFsr2SetModwvrImage(true);
          vrFsr2SetNative(true, sharp, fsr31NativePool);
          // 11/12 (fsr31shaders-1112): the passes from MODWVR's own SPIR-V (AMD's FFX 3.1.4, out of his MODWVR.dll) instead of ours
          // (FFX 3.1.6 HLSL through glslang); False = ours. Log 'VR: FSR 3.1: eye N's shaders:'
          vrFsr3SetNativeShadersModwvr(config.getOption<bool>("d3d9.vrFsr31NativeShadersModwvr", true));
          vrFsr2SetNativeDump(config.getOption<bool>("d3d9.vrFsr31NativeDump", false));   // 11/12 (fsr31onda-1112)
          vrFsr2SetNativeDumpFrames(config.getOption<std::string>("d3d9.vrFsr31NativeDumpFrames", "300 900 1800"));   // 11/12 (fsr31dumpcedo-1112)
          // 11/12 (fsr31igual-1112): the line-by-line audit against MODWVR's native FSR (MUDANCAS 11/12 fsr31igual): each difference its own key,
          // all True = his way; False = the first build's (f11e135a7599)
          vrFsr2SetNativeParity(config.getOption<bool>("d3d9.vrFsr31NativeOutputSharpen", true),
            config.getOption<bool>("d3d9.vrFsr31NativeNoAttached", true), config.getOption<bool>("d3d9.vrFsr31NativeFov", true),
            config.getOption<bool>("d3d9.vrFsr31NativeReactive", true), config.getOption<bool>("d3d9.vrFsr31NativeBodyMotion", true));
          vrActorMaskConfigureNative(config.getOption<bool>("d3d9.vrFsr31NativeReactive", true), config.getOption<bool>("d3d9.vrFsr31NativeAnimated", true),
            config.getOption<bool>("d3d9.vrFsr31NativeBodyMotion", true), config.getOption<bool>("d3d9.vrFsr31NativeAlphaTest", true));
          // his textures: one LOD bias for every sampler (log2(1/ratio) - 1, MODWVR 0x1060a050); ours also took skinned draws 0.75 finer
          if (config.getOption<bool>("d3d9.vrFsr31NativeActorLodBias", true) && g_vrActorLodBias != 0.0f) {
            Logger::info(str::format("VR: FSR 3.1 native as MODWVR: the skinned draws' extra LOD bias ", g_vrActorLodBias, " -> 0 (his one bias for all; d3d9.vrFsr31NativeActorLodBias)"));
            g_vrActorLodBias = 0.0f;
          }
          Logger::info(str::format("VR: Image mode at start: FSR 3.1 NATIVE as MODWVR: ", vrGameIniModwvrImageRes(), " % a side of his base eye ", g_vrFsr31NativeBase,
            ", ", names[q], " (output / ", ratios[q], "), FSR 3.1 contexts with DYNAMIC_RESOLUTION only, RCAS ", sharp, ", extra CAS 0, reactive 0 (hands, near, "
            "transparency), soft foliage off, object motion ", config.getOption<bool>("d3d9.vrFsr31NativeObjectMotion", true) ? "on" : "off",
            ", the FFX descriptor pool ", fsr31NativePool ? str::format(fsr31NativePool, " a type a set") : std::string("AMD's (512)"),
            ", eye shape ", g_vrMwEyeShape ? "on" : "off (his crop)", ", Fov Render NOT applied (FSR on the whole crop, his fallback)"));
        } else if (g_vrMwImage) {
          // 08/12 (fsr4-0812): his RCAS 0.65 (fnv-re/modwvr-imagem-desempenho.md), the window of Fov Render through the host, its edges
          vrFsr2SetHostSharpness(std::clamp(config.getOption<float>("d3d9.vrModwvrImageSharpness", 0.65f), 0.0f, 1.0f));
          vrFsr2SetModwvrImage(true);
          vrUpscalerHostSetEdges(true, config.getOption<float>("d3d9.vrModwvrEdgeSharpen", 0.0f));
          // 08/12 (edges0812): the edges steadied by depth + the camera as MODWVR's psPeriA (True); False = by the motion vectors (the old way)
          vrUpscalerHostSetEdgesDepth(config.getOption<bool>("d3d9.vrUpscalerHostEdgesDepth", true));
          Logger::info(str::format("VR: Image mode at start: 'Imagem: como o MODWVR (FSR 4)': ", vrGameIniModwvrImageRes(), " % a side of MODWVR's base eye, ",
            names[q], " (output / ", ratios[q], "), FSR 4 through the 64-bit host, the game's MSAA off, actor vectors ",
            config.getOption<bool>("d3d9.vrModwvrImageActorVectors", true) ? "on" : "off", ", actor mask off, extra CAS 0, hand reactive 0, RCAS ",
            config.getOption<float>("d3d9.vrModwvrImageSharpness", 0.65f), ", Fov Render ", vrFsrFovRender(), " (the window through the host)"));
        }

        Logger::info(str::format("VR: Image mode: FSR 3.1 the MODWVR way, ", names[q], ": output ", int(g_vrOutputScale * g_vrOutputScale * 100.0f + 0.5f),
          " % of the headset eye's area (the menu's Resolution), the game drawn at ", int(g_vrRenderScale * 100.0f + 0.5f), " % a side (",
          int(g_vrRenderScale * g_vrRenderScale * 100.0f + 0.5f), " % of the area)"));
      }

      // 27/11 (user: "faça igual o MODWVR, manda a imagem grande"): with FSR 1 above 100 % the eye images are the size drawn
      // (the game's height, the eye's aspect), handed to the runtime unshrunk; at or below 100 % as before (FSR 1 enlarges
      // to the headset's size). FSR 3.1 already hands its output (g_vrOutputScale above)
      g_vrSubmitFullSize = config.getOption<bool>("d3d9.vrSubmitFullSize", true);

      if (!temporal) {
        g_vrFsr1FullSize = g_vrSubmitFullSize && g_vrRenderScale > 1.0f;
        g_vrOutputScale  = g_vrFsr1FullSize ? g_vrRenderScale : 1.0f;
        Logger::info(str::format("VR: Submit full size (d3d9.vrSubmitFullSize): ", g_vrSubmitFullSize ? "on" : "off",
          ", the game drawn at ", g_vrRenderScale, " a side: ", g_vrFsr1FullSize
            ? "the eye images made at that size and handed to the runtime unshrunk"
            : "the eye images the headset's size (FSR 1 enlarges below 100 %, the copy shrinks above it with the option off)"));
      }

      vrFsr2Configure(temporal, std::min(1.0f, VrFsrSharpnessValues[std::min(options.fsrSharpness, VrFsrSharpnessSteps - 1)]) * 0.5f);

      // 05/12 (dlss-helper-analise.md, stage 0): the 64-bit upscaler host (fnvvr\upscaler\fnvvr_upscaler_host.exe, a separate MIT program);
      // 0 off (default) / 1 round trip only (the picture not changed, logs only)
      vrUpscalerHostConfigure(uint32_t(std::max(0, config.getOption<int32_t>("d3d9.vrUpscalerHost", 0))),
        config.getOption<float>("d3d9.vrUpscalerHostRatio", 1.7f));
      // 05/12 (dlss-helper-analise.md 4): MEASURE ONLY - FSR 3.1's transparency mask split by the game's post-resolve pass groups
      vrMaskDiagConfigure(config.getOption<bool>("d3d9.vrMaskDiag", false),
        uint32_t(std::max(1, config.getOption<int32_t>("d3d9.vrMaskDiagEvery", 90))));

      // 19/11 (user: the picture trembles with FSR temporal): what is tried, from dxvk.conf
      if (temporal)
        vrFsr2SetDiagnosis(config.getOption<float>("d3d9.vrFsr2Jitter", 1.0f),
          config.getOption<std::string>("d3d9.vrFsr2JitterTell", "same"),
          config.getOption<std::string>("d3d9.vrFsr2MotionVectors", "on") == "zero",
          config.getOption<bool>("d3d9.vrFsr2SquarePixels", true));
      if (temporal) {
        std::string mv = config.getOption<std::string>("d3d9.vrFsr3MvScale", "1 1");
        float mvX = 1.0f, mvY = 1.0f;

        if (std::sscanf(mv.c_str(), "%f %f", &mvX, &mvY) < 2)
          mvY = mvX;

        vrFsr2SetFsr3Diagnosis(config.getOption<bool>("d3d9.vrFsr3DebugView", false), mvX, mvY,
          config.getOption<bool>("d3d9.vrFsr3DepthInverted", false), config.getOption<bool>("d3d9.vrFsr3DepthInfinite", false),
          config.getOption<bool>("d3d9.vrFsr3SwapNearFar", false));
        vrFsr2SetDump(config.getOption<bool>("d3d9.vrFsr3Dump", false));
        vrFsr2SetKeepSceneDepth(config.getOption<bool>("d3d9.vrFsr3KeepSceneDepth", true));
      }
      if (temporal)
        vrFsr2SetNear(config.getOption<float>("d3d9.vrFsr2NearReactive", 1.0f), config.getOption<bool>("d3d9.vrFsr2Check", true));
      if (temporal)
        vrFsr2SetCrop(config.getOption<bool>("d3d9.vrFsr2Crop", true));
      if (temporal && config.getOption<bool>("d3d9.vrFsr2LodBias", true)) {
        // 05/12: the MODWVR way: always AMD's log2(drawn / output) - 1, the drawn size against the OUTPUT
        if (options.fsr3MipBias == 0 || modwvrWay)
          vrFsr2SetLodBias(modwvrWay ? g_vrRenderScale / std::max(g_vrOutputScale, 0.01f) : g_vrRenderScale);
        else
          vrFsr2SetLodBiasValue(VrFsr3MipBiases[std::min(options.fsr3MipBias, VrFsr3MipBiasSteps - 1)]);
      }

      if (temporal)
        Logger::info(str::format("VR: FSR temporal: chosen in the VR menu, the game drawn at ", int(g_vrRenderScale * 100.0f + 0.5f),
          " % a side (", options.temporalQuality == 0 ? "Quality" : options.temporalQuality == 1 ? "Balanced" : "Performance",
          "), the game's MSAA off"));
    }

    // TitanFallout's cockpit (Meshes\fnvvr\titan_cockpit.nif): size, and offset from the eyes in cm "right forward up"
    {
      float cockpitScale = config.getOption<float>("d3d9.vrTitanCockpitScale", 1.0f);
      std::string cockpitOffset = config.getOption<std::string>("d3d9.vrTitanCockpitOffset", "0 0 0");
      VrVector3 offset = { 0.0f, 0.0f, 0.0f };
      std::sscanf(cockpitOffset.c_str(), "%f %f %f", &offset.x, &offset.y, &offset.z);
      vrSetTitanCockpitConfig(cockpitScale, offset);
      Logger::info(str::format("VR: Titan cockpit scale ", cockpitScale, ", offset ", offset.x, " ", offset.y, " ", offset.z, " cm"));
      // 13/11 (user: "inside the Titan, looking down, it looks like I'm on the ground; I can't see its legs"): the eyes at
      // Titanfall's cockpit eye (-1 auto, m over BT's feet, 0 = as before) and the outside BT's hip and legs drawn while piloting
      // 13/11 later: the floor closed (Titanfall 2's look): the outside BT's legs off by default; the player's own body seated in the cockpit
      vrSetTitanEyeConfig(config.getOption<float>("d3d9.vrTitanEyeHeight", 0.0f), config.getOption<bool>("d3d9.vrTitanPilotLegs", false),
        config.getOption<bool>("d3d9.vrTitanPilotBody", false));
      vrSetTitanArms(config.getOption<bool>("d3d9.vrTitanArms", false));
      // 13/11 (option B): the seated body's seat in the Titan only (the cockpit stays at its size): metres and degrees
      vrBodySetTitanSeat(config.getOption<float>("d3d9.vrTitanSeatUp", 0.0f), config.getOption<float>("d3d9.vrTitanSeatForward", 0.0f),
        config.getOption<float>("d3d9.vrTitanSeatRecline", 35.0f), config.getOption<float>("d3d9.vrTitanSeatThigh", 12.0f),
        config.getOption<float>("d3d9.vrTitanSeatShin", 25.0f));
      // 13/11 (the 81d7 diag): the seated body's parent bound (1 km away, 1 cm round) grown to hold it while the eyes draw
      vrBodySetSeatParentBound(config.getOption<bool>("d3d9.vrTitanSeatParentBound", false), config.getOption<bool>("d3d9.vrBodySeatDiag", false));

      // The Titan's gun outside the cockpit: the hand's reach scaled, and moved in cm "right forward up"
      float armScale = config.getOption<float>("d3d9.vrTitanArmScale", 2.5f);
      std::string armOffsetText = config.getOption<std::string>("d3d9.vrTitanArmOffset", "0 60 30");
      VrVector3 armOffset = { 0.0f, 60.0f, 30.0f };
      std::sscanf(armOffsetText.c_str(), "%f %f %f", &armOffset.x, &armOffset.y, &armOffset.z);
      vrSetTitanArmConfig(armScale, armOffset);

      // 09/11: the test pilot from dxvk.conf or from the VR menu (vr_options.ini's TestPilot)
      VrOptions saved;
      bool menuPilot = VrOptionsFile::load(saved) && saved.testPilot;
      vrNetConfigure(config.getOption<bool>("d3d9.vrNet", true), config.getOption<bool>("d3d9.vrNetMirror", false), config.getOption<bool>("d3d9.vrNetBot", false) || menuPilot);
      vrNetMatchSetEnabled(config.getOption<bool>("d3d9.vrMatchModes", true));
      vrNetPvpMedalsConfigure(config.getOption<bool>("d3d9.vrPvpMedals", true));
      vrNetPvpPerfConfigure(config.getOption<bool>("d3d9.vrPvpPerf", true));
      // 16/11: the shadows only in PvP: "off" (default), "low" (the 2 nearest actors keep theirs), "on" (unchanged)
      vrRenderPvpShadowsConfigure(config.getOption<std::string>("d3d9.vrPvpShadows", "off"));
      vrNetPvpQuietConfigure(config.getOption<bool>("d3d9.vrPvpNoHudMessages", true));
      vrSetInstantDraw(config.getOption<bool>("d3d9.vrPvpInstantDraw", false), config.getOption<bool>("d3d9.vrInstantDraw", false));
      vrNetPvpRespawnFixConfigure(config.getOption<bool>("d3d9.vrPvpRespawnFix", true));
      // 16/11 (vr_pvp_feedback): hit/kill markers, the death card, the teammates' outline
      vrPvpFeedbackConfigure(config.getOption<bool>("d3d9.vrPvpHitMarkers", true), config.getOption<float>("d3d9.vrPvpHitMarkerVolume", 0.5f),
        config.getOption<bool>("d3d9.vrPvpDeathCam", true), config.getOption<bool>("d3d9.vrPvpTeamOutline", true),
        uint32_t(config.getOption<int32_t>("d3d9.vrPvpTeamOutlineShader", 0x146)));
      vrPvpFeedbackWhizConfigure(config.getOption<bool>("d3d9.vrPvpBulletWhiz", true));
      vrPvpFeedbackBackstabConfigure(config.getOption<bool>("d3d9.vrPvpBackstab", true));
      // 17/11 (ASSISTIR O ALIADO): down in a match, the view follows a living teammate
      vrSetPvpSpectate(config.getOption<bool>("d3d9.vrPvpSpectate", true));
      // 11/11 (passo 8): our VR hits by New Vegas Co-op's own hits (its bridge), or our channel's acts as before
      vrNetHitsViaCoop(config.getOption<bool>("d3d9.vrNetHitsViaCoop", true));
      // 13/11 (co-op: "friendly fire is on but it doesn't show the damage; tear off each other's limbs"): hits between
      // players shown on both sides, limbs torn off (vr_pvp_hits.cpp)
      vrPvpConfigure(config.getOption<bool>("d3d9.vrNetPvpHits", true), config.getOption<bool>("d3d9.vrNetPvpDismember", true),
        config.getOption<float>("d3d9.vrNetPvpTearDamage", 100.0f), config.getOption<bool>("d3d9.vrNetPvpTearOnDown", true));
      // 13/11 (follow-up): the torn limb's piece thrown, our own lost arm/leg felt (first person, hand, limp)
      vrPvpConfigureLimbs(config.getOption<bool>("d3d9.vrNetPvpGore", true), config.getOption<bool>("d3d9.vrNetPvpOwnLimbs", true),
        config.getOption<float>("d3d9.vrNetPvpLimpSpeed", 1.3f));
      vrPvpSetLimbSweep(config.getOption<bool>("d3d9.vrNetPvpLimbSweep", true));
      // 13/11 (online: "do the correct sync of the BT; jumping is kind of buggy"): the BT's jump curve (FNB3), his BT on our
      // ground, the co-op's copy of his BT hidden while his is a picture
      vrNetTitanSync(config.getOption<bool>("d3d9.vrTitanNetJump", true), config.getOption<bool>("d3d9.vrTitanNetGround", true),
        config.getOption<bool>("d3d9.vrTitanNetHideCopy", true));
      // 13/11 (online BT-7274, "everything synchronized"): the BT-7274 model's bones and following shots between the players
      vrNetTitanBt7274(config.getOption<bool>("d3d9.vrTitanNetBt7274", true));
      // 11/11 (passo 5): the other player's character walked by New Vegas Co-op's puppet toward our target, or as before
      vrNetPuppetViaCoop(config.getOption<bool>("d3d9.vrNetPuppetViaCoop", true));
      // 12/11: one owner per NPC and piece by epochs (False: the old timing); the bodies' faults counted in the log
      vrNetNpcEpochs(config.getOption<bool>("d3d9.vrNetNpcEpochs", true));
      vrNetAnimCheck(config.getOption<bool>("d3d9.vrNetAnimCheck", true));
      // 14/11 (online: NPCs out of frame; a corpse the friend killed not grabbed): the host's streamed NPC set kept (fewer
      // swaps between his bones and the co-op's copy); a dead NPC drawn from our physics 3 s after his last bones
      vrNetNpcAmbientSticky(config.getOption<bool>("d3d9.vrNetNpcAmbientSticky", true));
      vrNetCorpseGrabLocal(config.getOption<bool>("d3d9.vrNetCorpseGrabLocal", true));
      // 13/11: riding (menus keep the seat, his poses out of our cabin held) and the other player's Pip-Boy (held in his hand's frame, full sleeve)
      vrNetRideFix(config.getOption<bool>("d3d9.vrNetRideFix", true));
      // 14/11 (riding standing in the other's cabin: our body sent 1.6-7 m low, on/off each frame): its root on the cabin's floor
      vrSetBodyRideStandFloor(config.getOption<bool>("d3d9.vrNetRideStandFloor", true));
      vrNetRemotePipFix(config.getOption<bool>("d3d9.vrNetRemotePipFix", true));
      // 18/11: the other player's right hand as heard, his gun where he sent it (not his hand turned onto our copy's grip)
      vrBodyRemoteGunAsHeld(config.getOption<bool>("d3d9.vrNetRemoteGunAsHeld", true));
      // 13/11: the BT's and the Vertibird's call items looked at every minute (a co-op guest's new character gets them)
      vrTitanGrantRecheck(config.getOption<bool>("d3d9.vrCallItemsRecheck", true));
      // 13/11: the game's Companion Commands wheel for TitanFallout's BT (vr_titan_wheel.cpp, FNVVR - BT Comandos.esp)
      vrTitanWheelConfigure(config.getOption<bool>("d3d9.vrTitanWheel", true), config.getOption<float>("d3d9.vrTitanWheelRange", 60.0f));
      vrVehicleMenuConfigure(config.getOption<bool>("d3d9.vrVehicleMenu", true), config.getOption<bool>("d3d9.vrVehicleMenuChord", true),
        config.getOption<float>("d3d9.vrVehicleMenuAhead", 7.0f));
      // 04/12 (user: both menus "like New Vegas Drivables' F10 menu", the vehicle menu with a CONTROLES tab): True the terminal look, False the old
      vrVehicleMenuSetStyle(config.getOption<bool>("d3d9.vrVehicleMenuStyle", true));
      vrQuickMenuSetStyle(config.getOption<bool>("d3d9.vrOptionsMenuStyle", true));
      // 02/12 (user: New Vegas Drivables' F10 menu only on the PC's window): another module's late menu on a panel, used with the lasers
      vrForeignMenuConfigure(config.getOption<bool>("d3d9.vrForeignMenuPanel", false), config.getOption<bool>("d3d9.vrForeignMenuInput", false),
        config.getOption<float>("d3d9.vrForeignMenuDistance", 1.2f), config.getOption<float>("d3d9.vrForeignMenuWidth", 1.6f));
      // 05/12 (user: "a button on the controller that opens the mod's F10 menu"): Y held + the right stick's click, and the vehicle menu's row
      vrForeignMenuConfigureChord(config.getOption<bool>("d3d9.vrDrivablesMenuChord", true));
      // 14/11 (user: "I want that clicking B near it opens the wheel")
      vrTitanWheelConfigureButton(config.getOption<bool>("d3d9.vrTitanWheelButton", true), config.getOption<float>("d3d9.vrTitanWheelButtonRange", 4.0f),
        config.getOption<bool>("d3d9.vrTitanWheelHint", true), config.getOption<bool>("d3d9.vrTitanWheelMenuRow", false));

      float jumpHeight = config.getOption<float>("d3d9.vrTitanJumpHeight", 5.0f);
      vrSetTitanJumpHeight(jumpHeight);
      Logger::info(str::format("VR: Titan jumps ", jumpHeight, " m high (B tapped)"));

      bool gunFixed = config.getOption<bool>("d3d9.vrTitanGunFixed", false);
      vrSetTitanGunFixed(gunFixed);
      Logger::info(gunFixed ? "VR: Titan: BT's gun held steady by the cockpit's side, aimed by the controller"
                            : "VR: Titan: BT's gun follows the controller");

      float titanSounds = config.getOption<float>("d3d9.vrTitanSoundVolume", 0.8f);
      vrSetTitanSoundVolume(titanSounds);
      Logger::info(str::format("VR: Titan: Titanfall's sounds at ", titanSounds, "x"));

      float titanShake = config.getOption<float>("d3d9.vrTitanShake", 1.0f);
      vrSetTitanShake(titanShake);
      Logger::info(str::format("VR: Titan: the cockpit shakes ", titanShake, "x (hits, steps, landing, shots)"));

      bool cockpitLit = config.getOption<bool>("d3d9.vrTitanCockpitLit", true);
      vrSetTitanCockpitLit(cockpitLit);
      Logger::info(str::format("VR: Titan cockpit drawn ", cockpitLit ? "in the game's light" : "without the game's light"));

      float hideRadius = config.getOption<float>("d3d9.vrTitanHideRadius", 2.5f);
      vrSetTitanHideRadius(hideRadius);
      Logger::info(str::format("VR: Titan body parts hidden within ", hideRadius, " m of the head"));
      // 13/11 (user: "that dark shadow on the ground doesn't even show; remove it, also when I'm not inside")
      vrSetTitanNoShadow(config.getOption<bool>("d3d9.vrTitanNoShadow", true));
      // 13/11 (user: a new BT, BT7274Summon.esp): its companion keeps its own AI and animations; no shadow, never a Vertibird passenger
      vrSetTitanNativeConfig(config.getOption<bool>("d3d9.vrTitanNativeNoShadow", true),
                             config.getOption<bool>("d3d9.vrTitanNativeNoAircraft", true));
      // 13/11 (user: "the pilotable TitanFallout BT with the new BT-7274's model and animations"): only when BT7274Summon.esp is loaded
      vrSetTitanBt7274Model(config.getOption<bool>("d3d9.vrTitanUseBt7274Model", false),
                            config.getOption<bool>("d3d9.vrTitanBt7274Gun", true));  // ef11: back on (LMG + its 2ha type has no BT-7274 clip: it can never fire)
      {
        // 13/11: the BT-7274 model's third-person smoothing and aim, its missile pod, its own fight, its collision size
        VrTitanBt7274Options o;
        o.smooth     = config.getOption<bool>("d3d9.vrTitanBt7274Smooth", true);
        // 14/11 (user, 575b: "arms like the old one, fire to the sides"): the chest (not the arm) turns the gun to the aim; back ON
        o.aimPose    = config.getOption<bool>("d3d9.vrTitanBt7274AimPose", true);
        o.aimSide    = config.getOption<float>("d3d9.vrTitanBt7274AimSide", 75.0f);
        o.ledgeSnap  = config.getOption<bool>("d3d9.vrTitanBt7274LedgeSnap", true);
        // 14/11 (user: "só ajustar as balas dos tiros"): our layer fires the XO-16 for the following BT (its skeleton plays no attack clip)
        o.autoFire   = config.getOption<bool>("d3d9.vrTitanBt7274AutoFire", true);
        // 14/11 (user: "ajustar o pé" / "preso nos objetos"): feet planted when slow; MoveTo the player when stuck
        o.feet       = config.getOption<bool>("d3d9.vrTitanBt7274Feet", true);
        o.unstick    = config.getOption<bool>("d3d9.vrTitanBt7274Unstick", true);
        o.clips      = config.getOption<bool>("d3d9.vrTitanBt7274Clips", true);
        o.gunRange   = config.getOption<float>("d3d9.vrTitanBt7274GunRange", 3500.0f);
        o.lmgPlayerOnly = config.getOption<bool>("d3d9.vrTitanBt7274LmgPlayerOnly", true);
        // 6846 (user: the old follower caught NPCs much better): TitanFallout's LMG fired with BT-7274's own 1hp clips while it follows
        o.lmgClips   = config.getOption<bool>("d3d9.vrTitanBt7274LmgClips", false);  // ef11: the follower stood still with it (STUCK at one spot)
        o.combatStyle = config.getOption<bool>("d3d9.vrTitanBt7274CombatStyle", true);
        o.pod        = config.getOption<bool>("d3d9.vrTitanBt7274Pod", true);
        o.sweep      = config.getOption<bool>("d3d9.vrTitanBt7274Sweep", false);  // the old BT had none
        // 454d: FireWeapon on BT made no projectile (2 asks, 0 shots): off until shown to work
        o.missiles   = config.getOption<bool>("d3d9.vrTitanBt7274Missiles", false);
        o.tracers    = config.getOption<bool>("d3d9.vrTitanBt7274Fx", true);
        // 14/11 (user: "ele ficando preso nos objetos do jogo?"): BT-7274's bound (73) is narrower/taller than the old robot's (42 x
        // scale 2 = 84) that did NOT get stuck; a wider bound by default so it does not catch on fences and rocks while chasing. The
        // controller's step height is not reachable from the decomp; the bound is the lever, 0 keeps BT-7274's own 73
        o.radius     = config.getOption<float>("d3d9.vrTitanBt7274Radius", 95.0f);
        std::string podText = config.getOption<std::string>("d3d9.vrTitanBt7274PodOffset", "-78 8 60");
        std::sscanf(podText.c_str(), "%f %f %f", &o.podOffset.x, &o.podOffset.y, &o.podOffset.z);
        vrSetTitanBt7274Options(o);
      }
      // 14/11: the hybrid was built then SET ASIDE (user chose: keep the BT-7274 robot for everything and make it shoot, d3d9.vrTitanBt7274AutoFire);
      // the hybrid stays behind its key, OFF by default
      vrSetTitanHybrid(config.getOption<bool>("d3d9.vrTitanHybrid", false));
      // 13/11: the hidden parts checked again every 0.25 s, not each eye; BT's smoke shapes hidden while piloting
      vrSetTitanCostConfig(config.getOption<float>("d3d9.vrTitanHideEvery", 0.25f),
                           config.getOption<bool>("d3d9.vrTitanPilotHideSmoke", true));
      Logger::info(str::format("VR: Titan arm scale ", armScale, ", offset ", armOffset.x, " ", armOffset.y, " ", armOffset.z, " cm"));
    }

    VrGameTimerConfig timer;
    timer.preciseStep   = config.getOption<bool>("d3d9.vrPreciseGameTimer", timer.preciseStep);
    timer.havokPerFrame = config.getOption<bool>("d3d9.vrHavokStepPerFrame", timer.havokPerFrame);

    VrRenderPassConfig passes;
    passes.shareShadows = config.getOption<bool>("d3d9.vrShareShadows", passes.shareShadows);
    passes.shareWater   = config.getOption<bool>("d3d9.vrShareWater", passes.shareWater);
    passes.handsDepthTest = config.getOption<bool>("d3d9.vrHandsDepthTest", passes.handsDepthTest);
    // 18/11: the world culled once a frame for both eyes (fps-cpu-decomp.md; off by default: the right eye draws the left eye's list)
    passes.cullOnce = config.getOption<bool>("d3d9.vrCullOnce", passes.cullOnce);
    // 24/11 (user: a first single-pass test): the world's culling walked once a frame for both eyes (vr_render_passes.cpp; off by
    // default, the VR menu's Tests row flips it live; a line 'VR: Single pass' every 5 s on or off)
    passes.singlePass = config.getOption<bool>("d3d9.vrSinglePass", passes.singlePass);
    // 25/11 (user: the sky wrong in one eye with single pass): the left walk's billboards turned to the right eye's camera (True)
    vrSinglePassBillboardsConfigure(config.getOption<bool>("d3d9.vrSinglePassBillboards", true));
    // 25/11 (upstream v0.20 port): fades, light fades, the eyes' adaptation, the loading fader and the water's timed work once a
    // frame, not again in the right eye and the scope's own view (vr_repeated_passes.cpp; True)
    vrRepeatedPassesConfigure(config.getOption<bool>("d3d9.vrRepeatedPassesOnce", true));
    // 25/11 (upstream v0.20 port): the water's mirrored camera with the eye's frustum flipped vertically, the reflections lined up
    // with the headset (vr_water_reflection.cpp; True)
    vrWaterReflectionInstall(config.getOption<bool>("d3d9.vrWaterReflectionFrustum", true));
    // 25/11 (upstream v0.20 port): the model loader's 5039-slot delayed queue not walked while it is empty (vr_loader_queue.cpp; True)
    vrLoaderQueueInstall(config.getOption<bool>("d3d9.vrLoaderQueueSkip", true));
    // 25/11 (upstream v1.0 port): occlusion culling per eye; with single pass / cull once only what both eyes find covered
    // (vr_occlusion_culling.cpp; True)
    vrOcclusionCullingConfigure(config.getOption<bool>("d3d9.vrOcclusionCulling", true));
    // 10/12 (cpu1012): MODWVR's culling grid inside the occlusion culling above (vr_occlusion_grid.cpp; False = the queries only, as before)
    vrOcclusionGridConfigure(config.getOption<bool>("d3d9.vrOcclusionGrid", false), config.getOption<float>("d3d9.vrOcclusionGridNear", 150.0f));
    // 25/11 (upstream v0.16 port, "Faster game engine"): the game's fabs, small vector/matrix/bound math and two getters replaced by
    // equal faster code (vr_fast_math.cpp), and lStewieAl's Tweaks' inline patches + one-load accessors (vr_engine_patches.cpp),
    // every unit near code FNVVR or NVCoop hooks left out (vr_engine_patch_exclusions.h). Each checked byte for byte first.
    if (config.getOption<bool>("d3d9.vrFastMath", true))
      VrFastMath::install();
    else
      Logger::info("VR: The game's math functions are left as they are (d3d9.vrFastMath False)");

    // 25/11 (upstream v0.16 port): actor shadows off as in Viva New Vegas (vr_actor_shadows.cpp; True)
    vrActorShadowsInstall(config.getOption<bool>("d3d9.vrNoActorShadows", true));
    // 05/12 (vr_game_settings.cpp): the MODWVR game profile's items from dxvk.conf (the VR menu's rows win once chosen), all off by default
    {
      const bool items[5] = { config.getOption<bool>("d3d9.vrModwvrShadows", false), config.getOption<bool>("d3d9.vrModwvrWater", false),
        config.getOption<bool>("d3d9.vrModwvrDecals", false), config.getOption<bool>("d3d9.vrModwvrLodFades", false),
        config.getOption<bool>("d3d9.vrModwvrPostProcess", false) };
      vrModwvrGameConfigure(items);
    }
    // 25/11 (upstream v0.21 port): the world live behind the sleep/wait menu, not the frozen blurred capture (vr_pipboy_render.cpp; True)
    vrWaitMenuLiveConfigure(config.getOption<bool>("d3d9.vrWaitMenuLive", true));
    // 26/11 (upstream v0.11/v0.18 ports the user approved; the NPC hold/drag of 1.0 unchanged): melee and fists hit world objects,
    // the unarmed right hand grabs, the held NPC speaks (voice only), the unarmed trigger closes the bare right index
    vrMeleeObjectHitInstall(config.getOption<bool>("d3d9.vrMeleeHitsObjects", true));
    vrUnarmedRightGrabConfigure(config.getOption<bool>("d3d9.vrUnarmedRightGrab", true));
    vrNpcVoiceConfigure(config.getOption<bool>("d3d9.vrHeldNpcSpeaks", true));
    vrUnarmedTriggerConfigure(config.getOption<bool>("d3d9.vrUnarmedTrigger", true));
    // 26/11 (user: tear a head, an arm or a leg off by hand; LIME's two-hand limb rip, re-implemented): vr_npc_touch.cpp
    vrLimbRipConfigure(config.getOption<bool>("d3d9.vrLimbRip", true), config.getOption<bool>("d3d9.vrLimbRipLiving", true),
      config.getOption<float>("d3d9.vrLimbRipApart", 0.30f), config.getOption<float>("d3d9.vrLimbRipYankSpeed", 3.0f));

    if (config.getOption<bool>("d3d9.vrEnginePatches", true))
      VrEnginePatches::install(config.getOption<std::string>("d3d9.vrEnginePatchGroups", "all"));
    else
      Logger::info("VR: Engine patches off (d3d9.vrEnginePatches False)");
    // 24/11 (the left eye's hitches): an eye pass over this many ms logged with what happened in it (vr_render_passes.cpp; 0 = off)
    vrPassSpikeConfigure(config.getOption<float>("d3d9.vrPassSpikeMs", 3.0f));
    // 05/12 (perf-0512: 3164 of 3324 spike lines were the GPU wait in the present): the rest of an eye judged without that wait
    vrSpikeRestNoPresentConfigure(config.getOption<bool>("d3d9.vrSpikeRestNoPresent", true));
    // 21/11 (diagnostic): the game's thread timed step by step, marks in the game's calls (vr_perf_probe.cpp; False = none)
    vrPerfProbeConfigure(config.getOption<bool>("d3d9.vrPerfProbes", true));
    // 08/12 (gamecpu0812, measure only): 'VR: Stats game_cpu' every 5 s, the game's part by group (vr_perf_probe.cpp; needs the marks above)
    vrGameCpuConfigure(config.getOption<bool>("d3d9.vrGameCpuStats", true));
    // 05/12 (perf-0512 round 2): 'VR: Stats <family>' every 5 s and 'VR: Event <kind>' lines (fnv-re\perf-0512\STATS-FORMATO.md)
    vrStatsConfigure(config.getOption<bool>("d3d9.vrStatsLog", true));
    vrSlotMotionConfigure(config.getOption<bool>("d3d9.vrSlotMotion", true));   // 07/12 (heli0712, vr_slot_motion.cpp): measure only
    // 05/12 round 5 (perf-0512): GPU timestamps around the eyes, the slow frame's margin over the usual frame, the Titan models on the main menu
    vrStatsGpuConfigure(config.getOption<bool>("d3d9.vrGpuEyeTimes", true));
    // 10/12 (gpupass1012, measure only): the GPU's time of each eye by the game's passes and ours ('VR: Stats gpupass'); False = off (default)
    vrGpuPassConfigure(config.getOption<bool>("d3d9.vrGpuPassTimes", false));
    // 10/12 (replay1012): the right eye's world scene by running the left eye's again, its camera constants rewritten (as MODWVR); 'VR: Second-eye
    // replay ON/off', 'VR: Stats replay' every 5 s; the check ('VR: Stats replay_check'): one frame in 5 s drawn the old way and compared
    vrRepConfigure(config.getOption<bool>("d3d9.vrSecondEyeReplay", false), config.getOption<bool>("d3d9.vrSecondEyeReplayCheck", false));
    vrSetSlowFrameMargin(config.getOption<float>("d3d9.vrSlowFrameMargin", 8.0f));
    vrSetTitanMenuPreload(config.getOption<bool>("d3d9.vrTitanMenuPreload", true));
    vrSetGorePinGrid(config.getOption<bool>("d3d9.vrGorePinGrid", true));
    vrSetLowMemoryMb(config.getOption<float>("d3d9.vrLowMemoryMb", 400.0f));
    vrSetMemoryPurge(config.getOption<bool>("d3d9.vrMemoryPurge", false), config.getOption<float>("d3d9.vrMemoryPurgeMb", 650.0f));   // 06/12 round 18
    vrSetCellReadAhead(config.getOption<bool>("d3d9.vrCellReadAhead", false));   // 06/12 round 20
    vrLogLoadingSettings("start");   // 06/12 round 21 (perf-0512): the game's loading settings after its INIs
    vrSetAirCullFromEyes(config.getOption<bool>("d3d9.vrAirCullFromEyes", true));   // 06/12 round 22
    vrSetAirCellWait(config.getOption<bool>("d3d9.vrAirCellWaitSkip", false), config.getOption<float>("d3d9.vrAirCellWaitSkipM", 100.0f));   // 06/12 round 22
    vrSetPipBoyItemsRebuildS(config.getOption<float>("d3d9.vrPipBoyItemsRebuildS", 120.0f));   // 06/12 round 24
    vrAudioReadAsyncConfigure(config.getOption<bool>("d3d9.vrAudioReadAsync", true));
    // 05/12 (perf-0512 round 2): the body map made on a load / main menu frame, not at the first NPC hit (177-192 ms)
    vrSetBodyMapWarmup(config.getOption<bool>("d3d9.vrBodyMapWarmup", true));
    // 05/12 night (perf-0512): the open Pip-Boy's / the terminal's screen pass drawn with the eye's own frustum under FSR temporal (one eye wrong)
    vrSetScreenPassEyeFrustum(config.getOption<bool>("d3d9.vrScreenPassEyeFrustum", true));
    // 05/12 night (perf-0512): the Warthog / vehicle menu precompile, the Vertibird model and the wound models on main-menu frames
    vrSetMenuWarmups(config.getOption<bool>("d3d9.vrWarthogPrecompileMenu", true), config.getOption<bool>("d3d9.vrAircraftModelPreload", true),
      config.getOption<bool>("d3d9.vrSelfHitWarmup", true));
    // 05/12 night (perf-0512): the tanks' / cars' WAVs not read again from disk when a voice changes file
    vrAudioWaveCacheConfigure(config.getOption<bool>("d3d9.vrAudioWaveCache", true));
    // 05/12 (perf-0512 round 2): one NPC hit's wounds painted a frame (2 before)
    vrSelfHitNpcGoreOnePerFrame(config.getOption<bool>("d3d9.vrNpcGoreOnePerFrame", true));
    // 05/12 (perf-0512): checkpoints in our 'input, camera and aircraft' and 'body' blocks (vr_stereo_renderer.cpp)
    vrSetBlockProbes(config.getOption<bool>("d3d9.vrBlockProbes", true));
    // 07/12 (perf0712b): the game's UpdateOffscreenInterface (52-98 ms at each real Pip-Boy opening) timed in pieces; timing only
    vrOffscreenUiSplitConfigure(config.getOption<bool>("d3d9.vrOffscreenUiSplit", true));
    // 07/12 (perf0712b): the 'Growth' line counts the game's live NiRefObjects and our own copies (holster models, the selfie, the node graveyard)
    vrGrowthOursConfigure(config.getOption<bool>("d3d9.vrGrowthOurs", true));
    // 07/12 (perf0712b): 'Block hitch (input...)' lines whose biggest gap is the runtime's xrSyncActions: at most N of the 300 (the rest left to ours); -1 = no cap
    vrBlockHitchRuntimeBudget(config.getOption<int32_t>("d3d9.vrBlockHitchRuntimeLines", 40));
    // 05/12 (perf-0512: the sampler caught VirtualQuery in the always-on Pip-Boy's tick, inside the shadow pass): its tests by a copy
    vrPipBoyAlwaysOnCopyCheckConfigure(config.getOption<bool>("d3d9.vrPipBoyAlwaysOnCopyCheck", true));
    // 05/12 (perf-0512): the sampler and the per-script timing in 1 window of N (their cost then read from the same log)
    vrPerfDeepEveryConfigure(config.getOption<int32_t>("d3d9.vrPerfDeepEvery", 4));
    // 02/12 (the ammunition's item scripts 500-1000 runs a frame): an inventory item script that can do nothing there is not run (vr_item_scripts.cpp)
    vrItemScriptsConfigure(config.getOption<bool>("d3d9.vrSkipIdleItemScripts", true));
    // 05/12 (perf-0512: InventoryChanges::RunScripts 1.8-2.5 ms a frame, one list per round of scripted ammunition): an idle script's list skipped whole
    vrItemListsSkipConfigure(config.getOption<bool>("d3d9.vrSkipIdleItemLists", true));
    // 04/12 (user: the crash 01:12:15 at 0x5E0F16): the background cell loader's InitActionList no longer takes the shared script runner under a running script (vr_crash_log.cpp)
    vrScriptRunnerGuardConfigure(config.getOption<bool>("d3d9.vrScriptRunnerGuard", true));
    // 07/12 (perf0712: the game gone at 13:10:07, no crash/hang/WER record): an end through ExitProcess / exit() recorded, and 64 KB of the game
    // thread's stack kept so a stack overflow's crash record has room (vr_crash_log.cpp; diagnostic only)
    vrExitWatchConfigure(config.getOption<bool>("d3d9.vrExitRecord", true), config.getOption<int32_t>("d3d9.vrStackGuaranteeKb", 64));
    // 04/12 (crash 19:19:05 at 0x9F8099): a spectator's threats freed under him (a New Vegas Drivables driver deleted) cleaned by the game's own
    // SpectatorPackage::HandleDeletedActor before HighProcess::ProcessObserveCombat uses them (vr_crash_log.cpp)
    vrSpectatorGuardConfigure(config.getOption<bool>("d3d9.vrSpectatorGuard", true));
    // 05/12 (crash 01:06:45 at NewVegasDrivables.dll+0x343B18): the mod's canopy lookups search the scene, a stale animation palette entry replaced (vr_crash_log.cpp)
    vrDrivablesChuteGuardConfigure(config.getOption<bool>("d3d9.vrDrivablesChuteGuard", true));
    // 05/12 (crash 01:53:52 at 0xB70975): a freed light in a mesh's list given to SetLight1x2x as NULL, the game's no-light path (vr_crash_log.cpp)
    vrStaleLightGuardConfigure(config.getOption<bool>("d3d9.vrStaleLightGuard", true));
    // 05/12 (perf-0512: VirtualQuery 0.07-0.16 ms a call; the water pass 0.01 -> 1.6-2.3 ms a frame with the guard): each light read once a frame
    vrStaleLightFastCheckConfigure(config.getOption<bool>("d3d9.vrStaleLightFastCheck", true));
    // 06/12 (crash 19:10:48 at 0xD5FDC8, Havok's free list broken EARLIER): its free lists checked on the main loop, when it broke logged (vr_crash_log.cpp)
    vrHavokHeapWatchConfigure(config.getOption<bool>("d3d9.vrHavokHeapWatch", true));
    // 07/12 (crash 17:39:24 at 0xD2C5DA, the thread cache's 2048-byte row broken; the watch walked only up to 640 bytes): the larger rows too (vr_crash_log.cpp)
    vrHavokHeapWatchLargeConfigure(config.getOption<bool>("d3d9.vrHavokHeapWatchLarge", true));
    // 21/11 (test, off): the plugins' OnFramePresent (xNVSE, at 0x0087055E) once a frame, not per eye (vr_perf_probe.cpp)
    vrPerfOnePresentConfigure(config.getOption<bool>("d3d9.vrOneFramePresentEvent", false));
    // 21/11 (test, off): the quit flag read at each present without a VirtualQuery each time (vr_net_lobby.cpp)
    vrNetQuitCheckCachedConfigure(config.getOption<bool>("d3d9.vrQuitCheckCached", false));

    vrSetCarryWeightBase(config.getOption<float>("d3d9.vrCarryWeightBase", 5000.0f));

    VrDeveloperConfig developer;
    developer.enabled = config.getOption<bool>("d3d9.vrDeveloperMode", developer.enabled);

    if (developer.enabled) {
      std::vector<std::string> unknown;
      developer.weaponTypes = vrParseWeaponTypes(config.getOption<std::string>("d3d9.vrDeveloperWeapons", ""), unknown);

      for (const auto& name : unknown)
        Logger::warn(str::format("VR: d3d9.vrDeveloperWeapons: '", name, "' is not a weapon type, it is ignored"));
    }

    // The head rises back by more than the hysteresis before standing
    VrCrouchConfig crouch;
    crouch.depth = std::min(std::max(config.getOption<float>("d3d9.vrCrouchDepth", crouch.depth),
      2.0f * crouch.hysteresis), 1.0f);

    VrSwingConfig swing;
    swing.hitSpeed = config.getOption<float>("d3d9.vrMeleeHitSpeed", swing.hitSpeed);
    // 19/11 (MODWVR's): the game's knockback of all our melee blows skipped (he stays where the blow found him)
    vrMeleeSetNoKnockback(config.getOption<bool>("d3d9.vrMeleeNoKnockback", true));
    // 19/11 (user: the melee weapons' precision): each bone its own thickness
    vrMeleeSetBoneFit(config.getOption<bool>("d3d9.vrMeleeBoneFit", true));
    // 05/12 (corpo a corpo, MODWVR x FNVVR): the fist's (3.5 cm) and a blunt weapon's / gun butt's (2 cm) own size in the hit test
    vrMeleeSetStrikerSize(config.getOption<bool>("d3d9.vrMeleeStrikerSize", true));
    // 05/12 (corpo a corpo): the fight measured in the log ('Melee AI:', 'Melee cost:', the left fist's hit / miss line, his block's share)
    vrMeleeSetFightDiag(config.getOption<bool>("d3d9.vrMeleeFightDiag", true));
    // 06/12 (the menu slimmed): the removed image rows back in the complete menu for the session
    vrSetMenuDevRows(config.getOption<bool>("d3d9.vrMenuDevRows", false));
    // 06/12 (corpo a corpo, round 2; log 060021): the skull a hit shape; a thrust in his wound dealt where the touch has it; claws stay on the hand
    vrMeleeSetHeadShape(config.getOption<bool>("d3d9.vrMeleeHeadShape", true));
    vrMeleeSetStabFollowsTouch(config.getOption<bool>("d3d9.vrMeleeStabFollowsTouch", true));
    vrMeleeSetWornStaysOnHand(config.getOption<bool>("d3d9.vrMeleeWornStaysOnHand", true));
    // 07/12 (spidy0712; vr_punch_feel.cpp, lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0): the punch's weight: the
    // inward filter, the hit stop and the haptic by force; the VR menu's rows (Armas) win once chosen
    {
      VrPunchFeelConfig feel;
      feel.inward        = config.getOption<bool>("d3d9.vrPunchInward", true);
      feel.inwardMinCos  = config.getOption<float>("d3d9.vrPunchInwardMinCos", 0.3f);
      feel.hitStop       = config.getOption<bool>("d3d9.vrHitStop", true);
      feel.hitStopScale  = config.getOption<float>("d3d9.vrHitStopScale", 0.1f);
      feel.hitStopMs     = config.getOption<float>("d3d9.vrHitStopMs", 30.0f);
      feel.hitStopGainMs = config.getOption<float>("d3d9.vrHitStopGainMs", 70.0f);
      feel.hitStopEaseMs = config.getOption<float>("d3d9.vrHitStopEaseMs", 140.0f);
      feel.hitStopSoundRealTime = config.getOption<bool>("d3d9.vrHitStopSoundRealTime", true);
      feel.hapticByForce = config.getOption<bool>("d3d9.vrMeleeHapticByForce", true);
      // 07/12 (combo0712): the combo with its finisher, the hit's effects, the stop's strength; the VR menu's rows (Armas) win once chosen
      feel.hitStopStrength      = config.getOption<float>("d3d9.vrHitStopStrength", 1.5f);
      feel.hitStopFinisherScale = config.getOption<float>("d3d9.vrHitStopFinisherScale", 0.2f);
      feel.hitStopFinisherMs    = config.getOption<float>("d3d9.vrHitStopFinisherMs", 400.0f);
      feel.combo             = config.getOption<bool>("d3d9.vrPunchCombo", true);
      feel.comboWindow       = config.getOption<float>("d3d9.vrPunchComboWindow", 3.5f);
      feel.comboGain         = config.getOption<float>("d3d9.vrPunchComboGain", 0.1f);
      feel.comboMost         = config.getOption<float>("d3d9.vrPunchComboMost", 1.5f);
      feel.comboFinisher     = config.getOption<int32_t>("d3d9.vrPunchComboFinisher", 5);
      feel.finisherDamage    = config.getOption<float>("d3d9.vrPunchFinisherDamage", 2.5f);
      feel.finisherKnockdown = config.getOption<bool>("d3d9.vrPunchFinisherKnockdown", true);
      feel.impactSound       = config.getOption<bool>("d3d9.vrPunchImpactSound", true);
      feel.impactFx          = config.getOption<bool>("d3d9.vrPunchImpactFx", true);
      vrPunchFeelConfigure(feel);
      // 07/12 (combo0712b; log 2320-lento: o jogo preso em câmera lenta depois do finalizador): o vigia do tempo do jogo
      vrGameTimeWatchdogConfigure(config.getOption<bool>("d3d9.vrGameTimeWatchdog", true));
    }
    // 06/12 (user: the scoped guns tremble): the gun's turn steadied while sighting through a scope (the VR menu's level), the aim measured
    {
      void vrScopeSteadyConfigure(bool filter, bool diag);   // vr_weapon_hand.cpp
      vrScopeSteadyConfigure(config.getOption<bool>("d3d9.vrScopeSteadyFilter", true), config.getOption<bool>("d3d9.vrAimJitterDiag", true));
      // 06/12 (user: "many weapons tremble a lot"): every held weapon measured against the raw controller; both hands steadied at the menu's level
      void vrHeldSteadyConfigure(bool on, bool diag, float lightHz, float mediumHz, float beta);   // vr_weapon_hand.cpp
      vrHeldSteadyConfigure(config.getOption<bool>("d3d9.vrHeldSteady", true), config.getOption<bool>("d3d9.vrHeldJitterDiag", true),
        config.getOption<float>("d3d9.vrHeldSteadyLightHz", 8.0f), config.getOption<float>("d3d9.vrHeldSteadyMediumHz", 4.0f),
        config.getOption<float>("d3d9.vrHeldSteadyBeta", 4.0f));
    }
    // 07/12 (gatilho0712, vr_trigger_hands.cpp; cyberpunk-vr-port, MIT): the right trigger by its analog value with hysteresis (profiles by
    // weapon type) and a 90 ms tap buffer; a One-Euro on the controllers' poses; the two-hand focus. The VR menu's rows (Armas) win once chosen
    vrTriggerHandsConfigure(
      config.getOption<bool>("d3d9.vrTriggerHysteresis", true), config.getOption<bool>("d3d9.vrTriggerProfiles", true),
      config.getOption<float>("d3d9.vrTriggerRemapLo", 0.08f), config.getOption<float>("d3d9.vrTriggerRemapHi", 0.94f),
      config.getOption<float>("d3d9.vrTriggerBreak", 0.72f), config.getOption<float>("d3d9.vrTriggerReset", 0.48f),
      config.getOption<float>("d3d9.vrTriggerTapMs", 90.0f),
      config.getOption<bool>("d3d9.vrHandSmoothing", true),
      config.getOption<float>("d3d9.vrHandSmoothingPosHz", 20.0f), config.getOption<float>("d3d9.vrHandSmoothingPosBeta", 0.08f),
      config.getOption<float>("d3d9.vrHandSmoothingRotHz", 3.5f), config.getOption<float>("d3d9.vrHandSmoothingRotBeta", 0.025f),
      config.getOption<bool>("d3d9.vrTwoHandFocus", true),
      config.getOption<float>("d3d9.vrTwoHandFocusHz", 0.2f), config.getOption<float>("d3d9.vrTwoHandFocusBeta", 0.02f),
      config.getOption<float>("d3d9.vrTwoHandFocusDCutoff", 1.0f),
      config.getOption<float>("d3d9.vrTwoHandFocusStillDeg", 1.0f), config.getOption<float>("d3d9.vrTwoHandFocusMoveDeg", 2.5f),
      config.getOption<float>("d3d9.vrTwoHandFocusHoldS", 0.3f), config.getOption<bool>("d3d9.vrTwoHandFocusAtEye", true));
    // 06/12 (user: "Filthy Flashlight ... lanterna"): the wrist flashlight (vr_flashlight.cpp, MIT port)
    {
      VrFlashlightConfig flash;
      flash.enabled     = config.getOption<bool>("d3d9.vrFlashlight", true);
      flash.fills       = config.getOption<bool>("d3d9.vrFlashlightFill", false);
      flash.model       = config.getOption<bool>("d3d9.vrFlashlightModel", true);
      flash.gesture     = config.getOption<bool>("d3d9.vrFlashlightGesture", true);
      flash.holdSeconds = std::clamp(config.getOption<float>("d3d9.vrFlashlightHoldSeconds", 0.5f), 0.15f, 2.0f);
      flash.missMetres  = std::clamp(config.getOption<float>("d3d9.vrFlashlightMissMetres", 6.0f), 1.0f, 50.0f);
      flash.portedRay   = config.getOption<bool>("d3d9.vrFlashlightPortedRay", false);
      flash.rayEvery    = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrFlashlightRayEvery", 2), 1, 4));
      flash.handBlocks  = config.getOption<bool>("d3d9.vrFlashlightHandBlocks", true);
      flash.restoreAfterDoor = config.getOption<bool>("d3d9.vrFlashlightRestoreAfterDoor", true);   // 06/12: Filthy Flashlight 1.0.1
      flash.nearPull    = config.getOption<bool>("d3d9.vrFlashlightNearPull", true);
      // 06/12 (user: knives sticking in the body; one blow one hit): vr_npc_touch.cpp / vr_melee_swing.cpp
      vrNpcTouchStabStick(std::clamp(config.getOption<float>("d3d9.vrStabStickCm", 5.0f), 0.0f, 30.0f));
      vrMeleeSetStabOneHit(config.getOption<bool>("d3d9.vrStabOneHit", true));
      // 06/12 (dashboard 'Pose do NPC igual nos dois olhos'): the per-eye NPC bone check (vr_npc_touch.cpp)
      vrNpcEyePoseConfigure(config.getOption<bool>("d3d9.vrNpcEyePoseCheck", true));
      std::string colour = config.getOption<std::string>("d3d9.vrFlashlightColor", "1.0 0.93 0.78");
      float r = 1.0f, g = 0.93f, b = 0.78f;

      if (std::sscanf(colour.c_str(), "%f %f %f", &r, &g, &b) == 3) {
        flash.rgb[0] = std::clamp(r, 0.0f, 1.0f);
        flash.rgb[1] = std::clamp(g, 0.0f, 1.0f);
        flash.rgb[2] = std::clamp(b, 0.0f, 1.0f);
      }

      vrFlashlightConfigure(flash);
    }
    // 07/12 (npcfrente0712; user: "os npcs também não lutam de frente correto, eles ficam indo para o lado"): the melee NPCs'
    // AI against the player measured (lines 'VR: Melee AI state/dodge/over'); d3d9.vrMeleeAiFaceOn takes their dodges left / right
    // out (the menu's 'NPCs lutam de frente'); 07/12 b (npcfrente0712b, the 2320 log): against the player also the BACK made by 'under
    // half the reach'; True by default (only a melee NPC fighting the player; NPC against NPC untouched) (vr_melee_ai.cpp)
    {
      VrMeleeAiConfig ai;
      ai.diag     = config.getOption<bool>("d3d9.vrMeleeAiDiag", true);
      ai.faceOn   = config.getOption<bool>("d3d9.vrMeleeAiFaceOn", true);
      ai.everyS   = config.getOption<float>("d3d9.vrMeleeAiDiagEvery", 0.25f);
      ai.summaryS = config.getOption<float>("d3d9.vrMeleeAiDiagSummary", 10.0f);
      ai.maxLines = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrMeleeAiDiagLines", 400), 0, 5000));
      vrMeleeAiConfigure(ai);
    }
    // 06/12 (user: MODWVR's Gun Rattle add-on "adicione isso ao nosso mod"): a firearm shaken rattles (vr_gun_rattle.cpp)
    {
      VrGunRattleConfig rattle;
      rattle.enabled     = config.getOption<bool>("d3d9.vrGunRattle", true);
      rattle.minMs       = std::clamp(config.getOption<float>("d3d9.vrGunRattleMinMs", 2.1f), 0.5f, 20.0f);
      rattle.mediumMs    = std::clamp(config.getOption<float>("d3d9.vrGunRattleMediumMs", 3.0f), rattle.minMs, 30.0f);
      rattle.hardMs      = std::clamp(config.getOption<float>("d3d9.vrGunRattleHardMs", 4.0f), rattle.mediumMs, 40.0f);
      rattle.need        = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrGunRattleNeed", 1), 1, 5));
      rattle.cooldownS   = std::clamp(config.getOption<float>("d3d9.vrGunRattleCooldownS", 0.06f), 0.0f, 2.0f);
      rattle.turnSkipDeg = std::clamp(config.getOption<float>("d3d9.vrGunRattleTurnSkipDeg", 20.0f), 1.0f, 180.0f);
      rattle.quietShotS  = std::clamp(config.getOption<float>("d3d9.vrGunRattleQuietShotS", 0.3f), 0.0f, 5.0f);
      rattle.volumeDb    = std::clamp(config.getOption<float>("d3d9.vrGunRattleVolumeDb", 0.0f), -40.0f, 20.0f);
      rattle.panDb       = std::clamp(config.getOption<float>("d3d9.vrGunRattlePanDb", 6.0f), 0.0f, 40.0f);
      rattle.logStrokes  = config.getOption<bool>("d3d9.vrGunRattleLog", true);
      vrGunRattleConfigure(rattle);
    }
    // 06/12 d (user: the Wrist Boy add-on's behaviour, native; vr_bullet_time_wrist.cpp): its ini's defaults (before the add-on mode's:
    // its hit hooks serve the co-op defence too)
    {
      VrBulletTimeWristConfig w;
      auto f = [&] (const char* key, float def, float lo, float hi) { return std::clamp(config.getOption<float>(key, def), lo, hi); };
      w.wristRow     = config.getOption<bool>("d3d9.vrBulletTimeWrist", false);
      w.ramp         = f("d3d9.vrBulletTimeWristRampSeconds", 0.20f, 0.0f, 2.0f);
      w.wristScale   = f("d3d9.vrBulletTimeWristTimeScale", 0.25f, 0.05f, 1.0f);
      w.wristPlayer  = f("d3d9.vrBulletTimeWristPlayerTimeScale", 0.0f, 0.0f, 20.0f);
      w.linger       = f("d3d9.vrBulletTimeWristLingerSeconds", 0.35f, 0.0f, 5.0f);
      w.absScale     = f("d3d9.vrBulletTimeWristAbsoluteTimeScale", 0.15f, 0.01f, 1.0f);
      w.absPlayer    = f("d3d9.vrBulletTimeWristAbsolutePlayerTimeScale", 0.33f, 0.0f, 20.0f);
      w.baseSeconds  = f("d3d9.vrBulletTimeWristBaseSeconds", 3.0f, 0.0f, 120.0f);
      w.perAgility   = f("d3d9.vrBulletTimeWristSecondsPerAgility", 0.6f, 0.0f, 20.0f);
      w.motionDrain  = config.getOption<bool>("d3d9.vrBulletTimeWristDrainByMotion", true);
      w.motionFull   = f("d3d9.vrBulletTimeWristMotionFullSpeed", 1.0f, 0.05f, 10.0f);
      w.motionDead   = f("d3d9.vrBulletTimeWristMotionDeadzone", 0.05f, 0.0f, 2.0f);
      w.motionMin    = f("d3d9.vrBulletTimeWristMotionMinDrain", 0.0f, 0.0f, 10.0f);
      w.motionMax    = f("d3d9.vrBulletTimeWristMotionMaxDrain", 2.0f, 0.0f, 10.0f);
      w.shotsCost    = config.getOption<bool>("d3d9.vrBulletTimeWristShotsCostAP", true);
      w.shotMult     = f("d3d9.vrBulletTimeWristShotAPMultiplier", 1.0f, 0.0f, 10.0f);
      w.noRegen      = config.getOption<bool>("d3d9.vrBulletTimeWristNoAPRegen", false);
      w.follow       = config.getOption<bool>("d3d9.vrBulletTimeWristTimeFollowsMotion", true);
      w.still        = f("d3d9.vrBulletTimeWristMotionTimeStill", 0.002f, 0.002f, 1.0f);
      w.moving       = f("d3d9.vrBulletTimeWristMotionTimeMoving", 0.5f, 0.002f, 0.99f);
      w.fullSpeed    = f("d3d9.vrBulletTimeWristMotionTimeFullSpeed", 2.5f, 0.05f, 20.0f);
      w.firing       = f("d3d9.vrBulletTimeWristMotionTimeFiring", 0.5f, 0.0f, 0.99f);
      w.firingLinger = f("d3d9.vrBulletTimeWristMotionTimeFiringLinger", 0.4f, 0.0f, 5.0f);
      w.endNoAp      = config.getOption<bool>("d3d9.vrBulletTimeWristEndWhenNoAP", true);
      w.lootFull     = config.getOption<bool>("d3d9.vrBulletTimeWristLootAtFullSpeed", true);
      w.sound        = config.getOption<bool>("d3d9.vrBulletTimeWristSound", true);
      w.defence      = config.getOption<bool>("d3d9.vrBulletTimeWristDefence", true);
      w.defenceCut   = f("d3d9.vrBulletTimeWristDefenceCut", 0.5f, 0.0f, 0.9f);
      // 07/12 (the audit against the add-on's source): its ini's other keys, its defaults and limits
      w.absScale     = std::max(w.absScale, 0.05f);
      w.moving       = std::max(w.moving, w.still);
      w.apPerSecond  = f("d3d9.vrBulletTimeWristActionPointsPerSecond", 0.0f, 0.0f, 1000.0f);
      w.testInfiniteAp = config.getOption<bool>("d3d9.vrBulletTimeWristTestInfiniteAP", false);
      w.meleeCost    = config.getOption<bool>("d3d9.vrBulletTimeWristMeleeAttacksCostAP", false);
      w.soundVolume  = f("d3d9.vrBulletTimeWristSoundVolume", 1.0f, 0.0f, 1.0f);
      w.wristSoundVolume = f("d3d9.vrBulletTimeWristWristSoundVolume", 1.0f, 0.0f, 1.0f);
      w.killCacheFix = config.getOption<bool>("d3d9.vrPulsoKillCacheFix", true);
      vrBulletTimeWristConfigure(w);
    }
    // 06/12 (user: the Native Bullet Time add-on's behaviour, native; vr_bullet_time_addon.cpp): its ini's defaults
    {
      VrBulletTimeAddonConfig bt;
      bt.mode          = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeMode", 1), 0, 2));   // 06/12 d: 2 Pulso
      bt.button        = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeButton", 0), 0, 1));
      bt.speed         = std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeSlowPercent", 30), 5, 100) / 100.0f;
      bt.timeGuard     = config.getOption<bool>("d3d9.vrBulletTimeTimeGuard", true);
      bt.timeGuardMs   = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeTimeGuardMs", 50), 30, 500));
      bt.menuGuardMs   = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeMenuGuardMs", 550), 200, 3000));
      bt.drain         = config.getOption<bool>("d3d9.vrBulletTimeDrainAP", true);
      bt.costMode      = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeAPCostMode", 1), 0, 2));
      bt.weaponPercent = float(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeWeaponAPPercent", 50), 5, 200));
      bt.intervalMs    = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeAPIntervalMs", 1000), 200, 10000));
      bt.fallbackCost  = float(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeFallbackAPCost", 10), 1, 100));
      bt.shots         = config.getOption<bool>("d3d9.vrBulletTimeShotAP", true);
      bt.shotPercent   = float(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeShotAPPercent", 25), 5, 200));
      bt.shotFallback  = float(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeShotFallbackAPCost", 5), 1, 100));
      bt.shotPollMs    = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeShotAmmoPollMs", 35), 10, 250));
      bt.shotMaxDelta  = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeShotMaxAmmoDelta", 8), 1, 32));
      bt.shotNeedsFire = config.getOption<bool>("d3d9.vrBulletTimeShotNeedsFire", true);
      bt.perks         = config.getOption<bool>("d3d9.vrBulletTimePerks", true);
      bt.renamePerks   = config.getOption<bool>("d3d9.vrBulletTimePerkNames", true);
      bt.perkTexts     = config.getOption<bool>("d3d9.vrBulletTimePerkTexts", true);   // 06/12 c
      bt.knockdownCooldownMs = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeKnockdownCooldownMs", 5000), 0, 600000));   // 06/12 c (v1.0.1)
      bt.cruelCooldownMs     = uint32_t(std::clamp(config.getOption<int32_t>("d3d9.vrBulletTimeCruelFateCooldownMs", 3000), 0, 600000));
      vrBulletTimeAddonConfigure(bt);
    }
    // 19/11 (MODWVR's well funnel): the magazine guided into its well
    vrMagGuidedInsertConfigure(config.getOption<bool>("d3d9.vrMagGuidedInsert", true));
    // 06/12 (WNM VSS: the magazine falls at the well): let go of in the frame it reaches its place it clicks in; ended inserts logged
    vrMagReleaseAtEndConfigure(config.getOption<bool>("d3d9.vrMagReleaseAtEndClicks", true));
    // 19/11 (MODWVR's [Recoil]): the recoil on the gun only, the view never shaken
    vrRecoilHandOnlyConfigure(config.getOption<bool>("d3d9.vrRecoilHandOnly", true));
    // 09/12 (armas0912): MODWVR 1.2's gun hold, each part behind its own key (vr_weapon_hand.cpp, vr_trigger_hands.cpp)
    vrGunModwvrConfigure(
      config.getOption<bool>("d3d9.vrGunBarrelHold", true),
      config.getOption<bool>("d3d9.vrRecoilModwvrStats", true),
      config.getOption<bool>("d3d9.vrTwoHandModwvr", true),
      config.getOption<bool>("d3d9.vrTwoHandReachLimit", true),
      config.getOption<bool>("d3d9.vrGunFingersModwvr", true));
    vrHandSmoothingModwvrConfigure(config.getOption<bool>("d3d9.vrHandSmoothingModwvr", true));
    // 19/11 (reload coverage): a magazine found by a looser name when the NIF has no "##" one
    vrReloadAnyMagazineConfigure(config.getOption<bool>("d3d9.vrReloadAnyMagazine", true));
    // 22/11 (Weapons of the New Millenia): a magazine / rack its reload animation does not move follows the animation's own (the L96A1);
    // the pouch hangs a speed loader / round for the guns not loaded by magazine; flying bullets (the VSS, the AS "Val") get tracers
    vrReloadTrackAliasConfigure(config.getOption<bool>("d3d9.vrReloadTrackAlias", true));
    vrPouchSpareRoundsConfigure(config.getOption<bool>("d3d9.vrPouchSpareRounds", true));
    // 22/11 (user: the pump shotguns worked by the hand already supporting the gun)
    vrPumpSupportHandConfigure(config.getOption<bool>("d3d9.vrPumpSupportHand", true));
    vrSetTracersAllGuns(config.getOption<bool>("d3d9.vrTracersAllGuns", true));
    // 06/12 (user: "the VSS does not show its slow shot yet"): its tracer longer, run on to where the bullet ended, seen in the scope
    vrSetTracerFlyingTail(config.getOption<bool>("d3d9.vrTracerFlyingTail", true));
    // 06/12 (user: "the tracer has to be THICKER"): the shot tracers' thickness (1-4 times the old), and their least angle from the eye
    vrSetTracerWidth(float(config.getOption<int32_t>("d3d9.vrTracerWidth", 3)), config.getOption<float>("d3d9.vrTracerMinAngle", 0.15f),
      "dxvk.conf's d3d9.vrTracerWidth");
    // 06/12 b (user: "the VSS's looks strange: it should be SLOWER"): the streak behind a flying bullet (1 Curto 1 m, 2 Medio 3 m, 3 Longo)
    vrSetTracerLength(config.getOption<int32_t>("d3d9.vrTracerLength", 2), "dxvk.conf's d3d9.vrTracerLength");
    // 06/12 (user: every gun of his fires real flying bullets, as the VSS): its calibre's speed, real gravity, the damage on arrival
    vrSetRealBullets(config.getOption<bool>("d3d9.vrRealBullets", true), "dxvk.conf's d3d9.vrRealBullets");
    // 07/12 (armasolta0712; lógica adaptada do cyberpunk-vr-port, MIT): a arma de fogo largada pela pega voa solta com física, pega no ar,
    // volta ao coldre (vr_gun_loose.cpp)
    {
      VrLooseGunSettings lg;
      lg.enabled     = config.getOption<bool>("d3d9.vrLooseGun", true);
      lg.minSpeed    = config.getOption<float>("d3d9.vrLooseGunMinSpeed", 0.0f);
      lg.catchGrip   = config.getOption<float>("d3d9.vrLooseGunCatchGrip", 0.14f);
      lg.catchBody   = config.getOption<float>("d3d9.vrLooseGunCatchBody", 0.12f);
      lg.catchBuffer = config.getOption<float>("d3d9.vrLooseGunCatchBuffer", 0.20f);
      lg.catchEase   = config.getOption<float>("d3d9.vrLooseGunCatchEase", 0.06f);
      lg.restHome    = config.getOption<float>("d3d9.vrLooseGunRestHome", 0.8f);
      lg.farHome     = config.getOption<float>("d3d9.vrLooseGunFarHome", 8.0f);
      lg.belowHome   = config.getOption<float>("d3d9.vrLooseGunBelowHome", 6.0f);
      lg.flightHome  = config.getOption<float>("d3d9.vrLooseGunFlightHome", 6.0f);
      lg.homeSpeed   = config.getOption<float>("d3d9.vrLooseGunHomeSpeed", 3.5f);
      lg.homeMin     = config.getOption<float>("d3d9.vrLooseGunHomeMin", 0.35f);
      lg.homeMax     = config.getOption<float>("d3d9.vrLooseGunHomeMax", 0.9f);
      lg.sounds      = config.getOption<bool>("d3d9.vrLooseGunSounds", true);
      vrLooseGunConfigure(lg);
    }
    // 07/12 (perf0712c; user: "pode fazer a opção dos controles"): a poll that finds our fill thread in xrEndFrame skips xrSyncActions and keeps
    // the last buttons (VDXR holds the sync until xrEndFrame ends: the 20-30 ms 'input' frames); off = every poll syncs, as before
    vrSetOpenXrInputNoWait(config.getOption<bool>("d3d9.vrOpenXrInputNoWait", false), "dxvk.conf's d3d9.vrOpenXrInputNoWait");
    // 23/11 (user: the Millenia packs' laser sights): the shot to the laser's dot; the beam drawn to what it meets; its dot; its reach (m)
    vrSetLaserSight(
      config.getOption<bool>("d3d9.vrLaserAimsShot", true),
      config.getOption<bool>("d3d9.vrLaserLength", true),
      config.getOption<bool>("d3d9.vrLaserDot", true),
      config.getOption<float>("d3d9.vrLaserRange", 150.0f));
    // 23/11 (Another Millenia without MODWVR's patch): the magazine's way in checked; one-round launchers loaded with their grenade /
    // rocket; the part the reload carries; magazine twins hidden; akimbo models one gun; semi-automatic tube guns not worked each shot
    vrAnotherMilleniaConfigure(
      config.getOption<bool>("d3d9.vrReloadAxisCheck", true),
      config.getOption<bool>("d3d9.vrLauncherRound", true),
      config.getOption<bool>("d3d9.vrReloadCarriedPart", true),
      config.getOption<bool>("d3d9.vrMagazineTwins", true),
      config.getOption<bool>("d3d9.vrAkimboOneGun", true),
      config.getOption<bool>("d3d9.vrTubeSelfLoading", true));
    // 23/11 (user: "the second gun in the LEFT hand"): an akimbo model's second gun drawn in the left hand, fired by the left trigger
    vrAkimboLeftHandConfigure(config.getOption<bool>("d3d9.vrAkimboLeftHand", true));
    // 24/11 (user: the guns in the LEFT hand held wrong): a gun with no hold of its own takes its animation type's
    vrGripByTypeConfigure(config.getOption<bool>("d3d9.vrGripByType", true));
    // 26/11 (user: the left hand supporting a pistol goes wrong): it cups the right hand when the aim animation has it off the gun
    vrPistolBraceCupConfigure(config.getOption<bool>("d3d9.vrPistolBraceCup", true));
    vrBraceScopedNoAimConfigure(config.getOption<bool>("d3d9.vrBraceScopedNoAim", true));
    vrBinocularsAlignConfigure(config.getOption<bool>("d3d9.vrBinocularsAlign", true));
    // 05/12 (user: "holding the binoculars with the WRIST TURNED"; vr_weapon_hand.cpp)
    vrBinocularsGripConfigure(config.getOption<bool>("d3d9.vrBinocularsGrip", true));
    // 05/12 (user: "the binoculars don't work: they should open so I can see what's ahead"): raised to the eyes (or the left trigger) a glass
    // in front of the eyes with the view ahead magnified (the scope's own view, vr_scope.cpp's panel)
    vrScopeSetBinocularPanelEnabled(config.getOption<bool>("d3d9.vrBinocularsPanel", true));
    // 05/12 (user: "the MODWVR add-on night-vision in our mod, with OUR night vision"; vr_thermal.cpp)
    vrNightVisionConfigure(config.getOption<bool>("d3d9.vrNightVision", true), config.getOption<bool>("d3d9.vrNightVisionGesture", true),
      config.getOption<bool>("d3d9.vrNightVisionLightGesture", true));
    // 21/11 (user: "the bullet shows in the slide"): the chambered round drawn on the meshes that carry it, riding with the bolt
    vrChamberRoundConfigure(config.getOption<bool>("d3d9.vrChamberRound", true),
                            config.getOption<bool>("d3d9.vrChamberPortCovers", true));
    // 19/11: the quick wheel in both hands
    vrWheelBothHandsConfigure(config.getOption<bool>("d3d9.vrWheelBothHands", true));
    // 19/11 (MODWVR's): firing does not move the player
    vrNoAttackMoveConfigure(config.getOption<bool>("d3d9.vrNoAttackMove", true));
    // 19/11 (MODWVR's): no weapon animations on the first-person body
    vrSetBodyNoWeaponAnims(config.getOption<bool>("d3d9.vrBodyNoWeaponAnims", true));
    // 30/11: the Warthog mod's H4W* nodes on the upper body at rest on foot (the chest twisted after leaving the car)
    vrSetBodyChainRest(config.getOption<bool>("d3d9.vrBodyChainRest", true));
    // 19/11: the shot's camera kick out of the view and the body
    vrFireCameraHoldConfigure(config.getOption<bool>("d3d9.vrFireCameraHold", true));
    // 08/12 (desk0812): the headset's frames presented to the desktop window too (True) or not (False)
    vrDesktopPresentConfigure(config.getOption<bool>("d3d9.vrDesktopPresent", true));
    // 19/11: sneaking unseen, a blade at the throat from behind kills
    vrMeleeSetSneakKill(config.getOption<bool>("d3d9.vrSneakKill", true));
    swing.powerCost.base = config.getOption<int32_t>("d3d9.vrPowerAttackApCost", swing.powerCost.base);
    swing.powerCost.max  = config.getOption<int32_t>("d3d9.vrPowerAttackApCostMax", swing.powerCost.max);
    swing.powerCost.weightMult = config.getOption<float>("d3d9.vrPowerAttackApWeightMult", swing.powerCost.weightMult);

    g_vrSystem.reset(new VrSystem(std::move(backend), showPreview, panel, turn, weaponInHand, headsetResolution,
      timer, passes, developer, swing));
    g_vrSystem->m_pipBoyScale = options.pipBoyScale;
    g_vrSystem->m_manualReload = options.manualReload;
    g_vrSystem->m_sneakConfig.physical = options.physicalSneak;
    g_vrSystem->m_sneakConfig.seated   = options.seated;
    vrScopeSetTint(options.scopeTint);
    vrThermalScopeSetMode(options.scopeMark, nullptr);   // 05/12: the scopes' marking (vr_thermal_heat.cpp)
    vrThermalBinocularSetMode(options.binocularMark, nullptr);   // 05/12: the binoculars' marking (vr_thermal_heat.cpp)
    vrNightVisionSetMode(options.nightVisionMode, nullptr);      // 05/12: the night vision's picture (vr_thermal.cpp)
    vrMeleeSetDamage(options.meleeDamage);

    // 19/11 (the menu's "Anti-serrilhado", FSR 1 only; from this start): SMAA before FSR 1, alpha to coverage only with MSAA
    if (!vrGameIniFsr3()) {
      uint32_t aa = std::min(options.antiAliasing, VrAntiAliasingSteps - 1);
      vrFsrSetSmaa(aa == 2);

      if (aa >= 2)
        g_vrForceAlphaToCoverage = false;

      Logger::info(str::format("VR: Anti-aliasing (the VR menu): ", aa == 0 ? "MSAA 4x" : aa == 1 ? "MSAA 2x"
        : aa == 2 ? "SMAA 1x (High), the game's MSAA off" : "none", "; alpha to coverage ", g_vrForceAlphaToCoverage ? "on" : "off"));
    }
    vrFsrSetSharpening(VrFsrSharpnessValues[std::min(options.fsrSharpness, VrFsrSharpnessSteps - 1)],
      VrFsrContrastValues[std::min(options.fsrContrast, VrFsrContrastSteps - 1)]);
    vrFsrSetSharpenMode(std::min(options.sharpenMode, VrSharpenModeCount - 1),
      VrCasStrengthValues[std::min(options.casStrength, VrCasStrengthSteps - 1)]);
    // 19/11 (user: the colour did nothing with FSR 3.1): the colour to FSR 3.1's own pass too; the extra CAS; soft foliage
    vrFsr2SetColour(VrColourCoolValues[std::min(options.colourCool, VrColourCoolSteps - 1)],
      VrColourSaturationValues[std::min(options.colourSaturation, VrColourSaturationSteps - 1)]);
    vrFsr2SetExtraCas(VrFsr3ExtraCasValues[std::min(options.fsr3ExtraCas, VrFsr3ExtraCasSteps - 1)]);
    vrFsr2SetSoftAlpha(options.fsr3SoftAlpha);
    vrFsr2SetCleanDots(options.fsr3CleanDots);
    vrFsr2SetHandMotion(options.fsr3HandMotion);
    vrFsr2SetTransparency(VrFsr3TransparencyValues[std::min(options.fsr3Transparency, VrFsr3TransparencySteps - 1)]);
    // 19/11: FSR 3.1's rows that apply at once
    vrFsr2SetLive(options.fsr3SharpenOn ? float(std::min(options.fsr3Sharpness, VrFsr3SharpnessSteps - 1)) / 10.0f : 0.0f,
      VrFsr3ReactiveValues[std::min(options.fsr3Reactive, VrFsr3ReactiveSteps - 1)],
      VrFsr3NearMetres[std::min(options.fsr3Near, VrFsr3NearSteps - 1)], options.fsr3Jitter,
      VrFsr3VelocityValues[std::min(options.fsr3Velocity, VrFsr3VelocitySteps - 1)], options.fsr3ResetOnJump);
    vrFsrSetColour(VrColourCoolValues[std::min(options.colourCool, VrColourCoolSteps - 1)],
      VrColourSaturationValues[std::min(options.colourSaturation, VrColourSaturationSteps - 1)]);
    vrFogSetLevel(options.fogLevel);   // 22/11
    vrSetBodyBehind(VrBodyBehindValues[std::min(options.bodyBehind, VrBodyBehindSteps - 1)] / 100.0f);
    vrSetViewAbove(VrViewAboveValues[std::min(options.viewAbove, VrViewAboveSteps - 1)] / 100.0f);
    vrSetMeleeTilt(VrMeleeTiltValues[std::min(options.meleeTilt, VrMeleeTiltSteps - 1)]);
    g_vrSystem->m_sneakConfig.crouch   = crouch;
    g_vrSystem->m_sneakConfig.seatedDepth = VrSeatedDepthValues[std::min(options.seatedDepth, VrSeatedDepthSteps - 1)];
    applyBodyMatch(options);
    vrSeatedStandSetMode(options.seatedStand, "vr_options.ini's SeatedStand / the VR menu");   // 06/12 (Jogar: sentado / em pé)
    vrSetLivePipBoyEnabled(options.livePipBoy);
    vrSetPipBoyInFront(options.pipBoyInFront);
    vrSetPipBoyWristOpen(options.pipBoyWrist);
    vrSetPipBoyGlassEnabled(options.pipBoyGlass);
    vrSetPipBoyHandInput(options.pipBoyHandInput);
    vrPadSetMenuStickLockMenu(options.menuStickLock);   // 05/12
    vrDrivablesSetBikeTurnAssistMenu(options.bikeTurnAssist);   // 05/12
    vrPowerArmorWeightMenu(options.paNoFall, options.paImpact, options.paSteps);   // 06/12 (vrPowerArmorWeight)
    vrPowerArmorDashMenu(options.paDash, options.paDashHeight);   // 06/12 (vrPowerArmorDash)
    vrPowerArmorDashSize(options.paDashSize);   // 06/12 round 2
    vrPaHelmetMenu(options.paHelmet[0], options.paHelmet[1], options.paHelmet[2], options.paHelmet[3], options.paHelmet[4], options.paHelmet[5],
      options.paHelmet[6]);   // 06/12 (vr_pa_helmet.cpp)
    vrPaHelmetModelMenu(options.paHelmetModel);   // 06/12: the menu's model
    vrSetPipBoyListRefresh(options.pipBoyListRefresh);
    vrSetPipBoyAlwaysOn(options.pipBoyAlwaysOn);
    vrSetParachuteWantsThird(options.parachuteThird);
    vrSetGripEdit(options.gripEdit);
    vrSetMeleeGripEdit(options.meleeGripEdit);
    vrBulletTimeSetCamera(options.vatsCamera);
    vrNpcTouchSetHoldEdit(options.holdEdit);
    // 05/12 night (perf-0512): the Settings > VR rows saved in vr_options.ini win over dxvk.conf once chosen
    {
      std::string said;

      if (options.fovRender >= 0) {
        vrFsrSetFovRender(options.fovRender, "vr_options.ini's FovRender (chosen in a menu)");
        said += str::format(" FovRender ", options.fovRender, " %");
      }

      if (options.cameraTracking >= 0) {
        vrSetBodyCameraTracking(options.cameraTracking != 0, "vr_options.ini's CameraTracking");
        said += str::format(" CameraTracking ", options.cameraTracking);
      }

      if (options.bodyTurn >= 0) {
        vrSetBodyTurnModwvr(options.bodyTurn != 0, "vr_options.ini's BodyTurnModwvr");
        said += str::format(" BodyTurnModwvr ", options.bodyTurn);
      }

      if (options.legSteps >= 0) {
        vrSetBodyLegSteps(options.legSteps != 0, "vr_options.ini's LegSteps");
        said += str::format(" LegSteps ", options.legSteps);
      }

      if (options.handTracking >= 0) {
        vrSetHandTrackingOn(options.handTracking != 0, "vr_options.ini's HandTracking");
        said += str::format(" HandTracking ", options.handTracking);
      }

      if (options.thumbrest >= 0) {
        vrSetThumbrestTouchOn(options.thumbrest != 0, "vr_options.ini's Thumbrest");
        said += str::format(" Thumbrest ", options.thumbrest);
      }

      // 06/12 (the menu slimmed): the VR menu's former session rows, as last chosen there
      if (options.neckLock >= 0) {
        vrSetBodyNeckLock(options.neckLock != 0, "vr_options.ini's NeckLock");
        said += str::format(" NeckLock ", options.neckLock);
      }

      if (options.scopeModwvr12 >= 0) {
        vrScopeSetModwvr12(options.scopeModwvr12 != 0, "vr_options.ini's ScopeModwvr12");
        said += str::format(" ScopeModwvr12 ", options.scopeModwvr12);
      }

      if (options.holsterHaptic >= 0) {
        vrSetHolsterInsideHapticOn(options.holsterHaptic != 0);
        said += str::format(" HolsterHaptic ", options.holsterHaptic);
      }

      if (options.gunRattle >= 0) {   // 06/12: the gun rattle's row
        vrSetGunRattleOn(options.gunRattle != 0, "vr_options.ini's GunRattle");
        said += str::format(" GunRattle ", options.gunRattle);
      }

      if (options.punchInward >= 0) {   // 07/12 (spidy0712)
        vrPunchInwardSet(options.punchInward != 0, "vr_options.ini's PunchInward");
        said += str::format(" PunchInward ", options.punchInward);
      }

      if (options.hitStop >= 0) {
        vrHitStopSet(options.hitStop != 0, "vr_options.ini's HitStop");
        said += str::format(" HitStop ", options.hitStop);
      }

      if (options.meleeHapticForce >= 0) {
        vrMeleeHapticByForceSet(options.meleeHapticForce != 0, "vr_options.ini's MeleeHapticByForce");
        said += str::format(" MeleeHapticByForce ", options.meleeHapticForce);
      }

      if (options.punchCombo >= 0) {   // 07/12 (combo0712)
        vrPunchComboSet(options.punchCombo != 0, "vr_options.ini's PunchCombo");
        said += str::format(" PunchCombo ", options.punchCombo);
      }

      if (options.punchFinisherKnockdown >= 0) {
        vrPunchFinisherKnockdownSet(options.punchFinisherKnockdown != 0, "vr_options.ini's PunchFinisherKnockdown");
        said += str::format(" PunchFinisherKnockdown ", options.punchFinisherKnockdown);
      }

      if (options.punchImpactSound >= 0) {
        vrPunchImpactSoundSet(options.punchImpactSound != 0, "vr_options.ini's PunchImpactSound");
        said += str::format(" PunchImpactSound ", options.punchImpactSound);
      }

      if (options.punchImpactFx >= 0) {
        vrPunchImpactFxSet(options.punchImpactFx != 0, "vr_options.ini's PunchImpactFx");
        said += str::format(" PunchImpactFx ", options.punchImpactFx);
      }

      if (options.hitStopStrength >= 0) {
        vrHitStopStrengthSet(float(options.hitStopStrength) / 100.0f, "vr_options.ini's HitStopStrength");
        said += str::format(" HitStopStrength ", options.hitStopStrength);
      }

      if (options.meleeAiFaceOn >= 0) {   // 07/12 (npcfrente0712): 'NPCs lutam de frente'
        vrMeleeAiSetFaceOn(options.meleeAiFaceOn != 0, "vr_options.ini's MeleeAiFaceOn");
        said += str::format(" MeleeAiFaceOn ", options.meleeAiFaceOn);
      }

      if (options.looseGun >= 0) {   // 07/12 (armasolta0712): 'Arma solta com física'
        vrSetLooseGunOn(options.looseGun != 0, "vr_options.ini's LooseGun");
        said += str::format(" LooseGun ", options.looseGun);
      }

      if (options.realBullets >= 0) {   // 06/12: the real bullets' row
        vrSetRealBullets(options.realBullets != 0, "vr_options.ini's RealBullets");
        said += str::format(" RealBullets ", options.realBullets);
      }

      if (options.triggerHysteresis >= 0) {   // 07/12 (gatilho0712): 'Gatilho: histerese'
        vrSetTriggerHysteresis(options.triggerHysteresis != 0, "vr_options.ini's TriggerHysteresis");
        said += str::format(" TriggerHysteresis ", options.triggerHysteresis);
      }

      if (options.handSmoothing >= 0) {   // 07/12 (gatilho0712): 'Mãos: suavizar tremor'
        vrSetHandSmoothing(options.handSmoothing != 0, "vr_options.ini's HandSmoothing");
        said += str::format(" HandSmoothing ", options.handSmoothing);
      }

      if (options.twoHandFocus >= 0) {   // 07/12 (gatilho0712): 'Duas mãos: foco na mira'
        vrSetTwoHandFocus(options.twoHandFocus != 0, "vr_options.ini's TwoHandFocus");
        said += str::format(" TwoHandFocus ", options.twoHandFocus);
      }

      if (options.inputNoWait >= 0) {   // 07/12 perf0712c: the controls' 'não esperar o VD' row
        vrSetOpenXrInputNoWait(options.inputNoWait != 0, "vr_options.ini's InputNoWait");
        said += str::format(" InputNoWait ", options.inputNoWait);
      }

      if (options.tracerWidth >= 1) {   // 06/12: the shot tracers' thickness row
        vrSetTracerWidth(float(options.tracerWidth), -1.0f, "vr_options.ini's TracerWidth");
        said += str::format(" TracerWidth ", options.tracerWidth);
      }

      if (options.tracerLength >= 1) {   // 06/12 b: the shot tracers' length row
        vrSetTracerLength(options.tracerLength, "vr_options.ini's TracerLength");
        said += str::format(" TracerLength ", options.tracerLength);
      }

      if (options.bulletTimeMode >= 0) {   // 06/12: "Câmera lenta: modo" (vr_bullet_time_addon.cpp)
        vrBulletTimeSetMode(uint32_t(options.bulletTimeMode), "vr_options.ini's BulletTimeMode");
        said += str::format(" BulletTimeMode ", options.bulletTimeMode);
      }

      if (options.bulletTimeButton >= 0) {   // 06/12: "Câmera lenta: botão"
        vrBulletTimeSetButton(uint32_t(options.bulletTimeButton), "vr_options.ini's BulletTimeButton");
        said += str::format(" BulletTimeButton ", options.bulletTimeButton);
      }

      if (options.bulletTimeWrist >= 0) {   // 06/12 d: "Câmera lenta no pulso" (vr_bullet_time_wrist.cpp)
        vrBulletTimeWristSetRow(options.bulletTimeWrist > 0, "vr_options.ini's BulletTimeWrist");
        said += str::format(" BulletTimeWrist ", options.bulletTimeWrist);
      }

      // 06/12 (user: save the Frame Gen row): the OpenXR frame gen as last chosen in a menu (it waits by itself for gameplay, and stays held
      // while Virtual Desktop's SSW is on or the external upscaler draws)
      if (options.frameGen >= 0 && name == "openxr") {
        vrSetOpenXrFrameGen(options.frameGen > 0, "vr_options.ini's FrameGen (chosen in a menu)");
        said += str::format(" FrameGen ", options.frameGen);
      }

      Logger::info(said.empty() ? std::string("VR: Settings > VR rows at start: all from dxvk.conf (none chosen in a menu yet)")
                                : "VR: Settings > VR rows at start from vr_options.ini (they win over dxvk.conf):" + said + "; the rest from dxvk.conf");
    }
    vrInstallLivePipBoy();
    vrInstallMovieWatch();
    DxvkInstance::registerExtensionProvider(g_vrSystem->m_extensionProvider.get());

    VrOptionsMenu::install(options, [] (const VrOptions& changed) {
      if (g_vrSystem)
        g_vrSystem->applyOptions(changed);
    }, [] {
      VrGameConsole::requestOpen();
    });
  }


  void VrSystem::onInterfaceCreated() {
    if (g_vrSystem)
      g_vrSystem->chooseResolution();
  }


  float vrRenderScaleInUse() {
    return g_vrRenderScale;
  }


  float vrOutputScale() {
    return g_vrOutputScale;
  }


  // 27/11: d3d9.vrSubmitFullSize as read (the VR menu's Resolution rows show the eye's size with it)
  bool vrSubmitFullSizeWanted() {
    return g_vrSubmitFullSize;
  }


  bool vrRecommendedEye(uint32_t& width, uint32_t& height) {
    if (!g_vrSystem)
      return false;

    VrExtent eye = g_vrSystem->backend().recommendedEyeExtent();
    width  = eye.width;
    height = eye.height;
    return width && height;
  }


  void VrSystem::chooseResolution() {
    if (!m_headsetResolution || m_resolutionChosen)
      return;

    m_resolutionChosen = true;

    VrExtent eye = m_backend->recommendedEyeExtent();

    if (!eye.width || !eye.height) {
      Logger::warn("VR: The headset reported no eye resolution, the game keeps its own");
      return;
    }

    if (g_vrMwImage) {
      // 08/12 (fsr4-0812): MODWVR's % is of HIS eye (150 %: 2240x1680 drawn, 4480x3360 out, from a base of ~2987x2240 = 4480 / 1.5; his helper
      // said "2944x2208 -> 4480x3360", its largest render size): the same pixel counts on our eye, so the same cost and detail per degree
      const std::string& base = g_vrMwBase;
      float bw = 2987.0f, bh = 2240.0f;
      if (std::sscanf(base.c_str(), "%f %f", &bw, &bh) < 2 || bw < 256.0f || bh < 256.0f) {
        bw = 2987.0f; bh = 2240.0f;
      }
      float area = std::sqrt(bw * bh / (float(eye.width) * float(eye.height)));
      const float ratio = g_vrOutputScale / std::max(g_vrRenderScale, 0.01f);

      // 11/12 (fsr31nativo-1112): his native FSR: his 4:3 drawing (base x %) covers the eye's height; the eye's crop of it keeps that height,
      // so the output's HEIGHT is his (160 %: 3552), the width the eye's aspect; drawn at output / ratio (his 1776 lines)
      if (g_vrFsr31Native) {
        float nw = 2960.0f, nh = 2220.0f;
        if (std::sscanf(g_vrFsr31NativeBase.c_str(), "%f %f", &nw, &nh) < 2 || nw < 256.0f || nh < 256.0f) {
          nw = 2960.0f; nh = 2220.0f;
        }
        area = nh / float(eye.height);
        Logger::info(str::format("VR: Image (FSR 3.1 native): his base eye ", nw, "x", nh, " at ", g_vrOutputScale * 100.0f, " % = his output ",
          std::lround(nw * g_vrOutputScale), "x", std::lround(nh * g_vrOutputScale), " (4:3), drawn ", std::lround(nw * g_vrOutputScale / ratio), "x",
          std::lround(nh * g_vrOutputScale / ratio), "; ours: the same height on the headset's ", eye.width, "x", eye.height, " eye"));
      }
      g_vrOutputScale *= area;
      g_vrRenderScale = g_vrOutputScale / ratio;
      Logger::info(str::format("VR: Image (MODWVR FSR 4): his base eye ", bw, "x", bh, " (", bw * bh / 1e6f, " MP) against the headset's ", eye.width, "x", eye.height,
        ": x", area, " a side; output ", std::lround(eye.width * g_vrOutputScale), "x", std::lround(eye.height * g_vrOutputScale), " (",
        float(std::lround(eye.width * g_vrOutputScale)) * float(std::lround(eye.height * g_vrOutputScale)) / 1e6f, " MP) per eye, drawn ",
        std::lround(eye.width * g_vrRenderScale), "x", std::lround(eye.height * g_vrRenderScale), " (output / ", ratio, ")"));
    }

    VrExtent scaled = eye;
    scaled.width  = std::max(2u, uint32_t(std::lround(double(eye.width)  * double(g_vrRenderScale))));
    scaled.height = std::max(2u, uint32_t(std::lround(double(eye.height) * double(g_vrRenderScale))));

    VrExtent size = vrComputeGameResolution(scaled, VrGameMinAspect);

    // 08/12 (eyeshape0812, d3d9.vrModwvrEyeShape): as MODWVR, the game's target 4:3 with the same pixel area as the eye's drawn size and the
    // eye's own frustum over all of it (non-square pixels; FSR enlarges each axis by its own ratio to the eye's size): no columns drawn and
    // thrown away. Only while FSR only enlarges on each axis (the output at least the target's size both ways), else the widened way
    if (g_vrMwEyeShape && vrFsr2Wanted()) {
      const double area = double(scaled.width) * double(scaled.height);
      uint32_t h = uint32_t(std::lround(std::sqrt(area * 3.0 / 4.0) / 2.0)) * 2u;
      // (the width rounded up to even: never under 4:3, which the game's interface needs)
      uint32_t w = uint32_t(std::ceil(double(h) * 4.0 / 3.0 / 2.0 - 1e-6)) * 2u;
      const uint32_t ow = uint32_t(std::lround(eye.width * g_vrOutputScale)), oh = uint32_t(std::lround(eye.height * g_vrOutputScale));

      if (h >= 2 && w >= 2 && w <= ow && h <= oh) {
        size.width  = w;
        size.height = h;
        vrFsr2SetEyeShape(true);
        Logger::info(str::format("VR: Image (MODWVR FSR 4): eye shape as MODWVR (d3d9.vrModwvrEyeShape): the game draws ", w, "x", h,
          " (4:3, the eye's whole view, no columns thrown away) -> FSR 4 out ", ow, "x", oh, " (x", double(ow) / double(w), " across, x",
          double(oh) / double(h), " up; the eye's drawn area ", scaled.width, "x", scaled.height, " = ", area / 1e6, " MP, the target ",
          double(w) * double(h) / 1e6, " MP)"));
      } else {
        Logger::warn(str::format("VR: Image (MODWVR FSR 4): eye shape as MODWVR (d3d9.vrModwvrEyeShape) NOT used: its 4:3 target ", w, "x", h,
          " is larger than FSR's output ", ow, "x", oh, " on one side (FSR only enlarges): the widened drawing and the eye's columns, as before"));
      }
    }

    // 19/11: FSR 3.1's sums (the menu's Resolution and mode)
    // 27/11: FSR 1's full size (d3d9.vrSubmitFullSize)
    if (g_vrFsr1FullSize)
      Logger::info(str::format("VR: Submit full size: the game drawn ", scaled.width, "x", scaled.height, " (", g_vrRenderScale * g_vrRenderScale * 100.0f,
        " % of the eye's area) in a ", size.width, "x", size.height, " target; the eye images ", std::lround(eye.width * g_vrOutputScale), "x",
        std::lround(eye.height * g_vrOutputScale), " instead of the headset's ", eye.width, "x", eye.height));

    if ((g_vrOutputScale != 1.0f && !g_vrFsr1FullSize) || vrFsr2Wanted())
      Logger::info(str::format("VR: FSR 3.1: resolution ", int(g_vrOutputScale * g_vrOutputScale * 100.0f + 0.5f), " % of the eye's area: output ",
        std::lround(eye.width * g_vrOutputScale), "x", std::lround(eye.height * g_vrOutputScale), " per eye, drawn ", scaled.width, "x", scaled.height,
        " (", g_vrRenderScale / g_vrOutputScale * 100.0f, " % a side) in a ", size.width, "x", size.height, " target"));

    if (g_vrRenderScale != 1.0f)
      Logger::info(str::format("VR: Render scale ", g_vrRenderScale, " (d3d9.vrRenderScale): the game renders at ",
        size.width, "x", size.height, " instead of the headset's ", eye.width, "x", eye.height, " eye height"));

    if (!m_resolution.apply(size)) {
      Logger::info("VR: The game's display settings were not found, the game keeps its own resolution");
      return;
    }

    Logger::info(str::format("VR: The game renders at ", size.width, "x", size.height,
      " in a window, for an eye resolution of ", eye.width, "x", eye.height));
  }


  void VrSystem::applyOptions(const VrOptions& options) {
    m_turnConfig.smooth      = options.smoothTurn;
    m_turnConfig.smoothSpeed = options.smoothTurnSpeed;
    vrYawWarpSetSmoothTurn(options.smoothTurn);   // 10/12 (yawwarp1012)

    m_pipBoyScale = options.pipBoyScale;
    m_manualReload = options.manualReload;
    m_sneakConfig.physical = options.physicalSneak;
    m_sneakConfig.seated   = options.seated;
    m_sneakConfig.seatedDepth = VrSeatedDepthValues[std::min(options.seatedDepth, VrSeatedDepthSteps - 1)];
    applyBodyMatch(options);
    vrSeatedStandSetMode(options.seatedStand, "vr_options.ini's SeatedStand / the VR menu");   // 06/12 (Jogar: sentado / em pé)
    vrSetLivePipBoyEnabled(options.livePipBoy);
    vrSetPipBoyInFront(options.pipBoyInFront);
    vrSetPipBoyWristOpen(options.pipBoyWrist);
    vrSetPipBoyGlassEnabled(options.pipBoyGlass);
    vrSetPipBoyHandInput(options.pipBoyHandInput);
    vrPadSetMenuStickLockMenu(options.menuStickLock);   // 05/12
    vrDrivablesSetBikeTurnAssistMenu(options.bikeTurnAssist);   // 05/12
    vrPowerArmorWeightMenu(options.paNoFall, options.paImpact, options.paSteps);   // 06/12 (vrPowerArmorWeight)
    vrPowerArmorDashMenu(options.paDash, options.paDashHeight);   // 06/12 (vrPowerArmorDash)
    vrPowerArmorDashSize(options.paDashSize);   // 06/12 round 2
    vrPaHelmetMenu(options.paHelmet[0], options.paHelmet[1], options.paHelmet[2], options.paHelmet[3], options.paHelmet[4], options.paHelmet[5],
      options.paHelmet[6]);   // 06/12 (vr_pa_helmet.cpp)
    vrPaHelmetModelMenu(options.paHelmetModel);   // 06/12: the menu's model
    vrSetPipBoyListRefresh(options.pipBoyListRefresh);
    vrSetPipBoyAlwaysOn(options.pipBoyAlwaysOn);
    vrSetParachuteWantsThird(options.parachuteThird);
    vrSetGripEdit(options.gripEdit);
    vrSetMeleeGripEdit(options.meleeGripEdit);
    vrBulletTimeSetCamera(options.vatsCamera);
    vrNpcTouchSetHoldEdit(options.holdEdit);
    vrScopeSetTint(options.scopeTint);
    vrThermalScopeSetMode(options.scopeMark, "the VR menu");   // 05/12: the scopes' marking (vr_thermal_heat.cpp)
    vrThermalBinocularSetMode(options.binocularMark, "the VR menu");
    vrNightVisionSetMode(options.nightVisionMode, "the VR menu");
    vrMeleeSetDamage(options.meleeDamage);
    vrFsrSetSharpening(VrFsrSharpnessValues[std::min(options.fsrSharpness, VrFsrSharpnessSteps - 1)],
      VrFsrContrastValues[std::min(options.fsrContrast, VrFsrContrastSteps - 1)]);
    vrFsrSetSharpenMode(std::min(options.sharpenMode, VrSharpenModeCount - 1),
      VrCasStrengthValues[std::min(options.casStrength, VrCasStrengthSteps - 1)]);
    // 19/11 (user: the colour did nothing with FSR 3.1): the colour to FSR 3.1's own pass too; the extra CAS; soft foliage
    vrFsr2SetColour(VrColourCoolValues[std::min(options.colourCool, VrColourCoolSteps - 1)],
      VrColourSaturationValues[std::min(options.colourSaturation, VrColourSaturationSteps - 1)]);
    vrFsr2SetExtraCas(VrFsr3ExtraCasValues[std::min(options.fsr3ExtraCas, VrFsr3ExtraCasSteps - 1)]);
    vrFsr2SetSoftAlpha(options.fsr3SoftAlpha);
    vrFsr2SetCleanDots(options.fsr3CleanDots);
    vrFsr2SetHandMotion(options.fsr3HandMotion);
    vrFsr2SetTransparency(VrFsr3TransparencyValues[std::min(options.fsr3Transparency, VrFsr3TransparencySteps - 1)]);
    // 19/11: FSR 3.1's rows that apply at once
    vrFsr2SetLive(options.fsr3SharpenOn ? float(std::min(options.fsr3Sharpness, VrFsr3SharpnessSteps - 1)) / 10.0f : 0.0f,
      VrFsr3ReactiveValues[std::min(options.fsr3Reactive, VrFsr3ReactiveSteps - 1)],
      VrFsr3NearMetres[std::min(options.fsr3Near, VrFsr3NearSteps - 1)], options.fsr3Jitter,
      VrFsr3VelocityValues[std::min(options.fsr3Velocity, VrFsr3VelocitySteps - 1)], options.fsr3ResetOnJump);
    vrFsrSetColour(VrColourCoolValues[std::min(options.colourCool, VrColourCoolSteps - 1)],
      VrColourSaturationValues[std::min(options.colourSaturation, VrColourSaturationSteps - 1)]);
    vrFogSetLevel(options.fogLevel);   // 22/11
    vrSetBodyBehind(VrBodyBehindValues[std::min(options.bodyBehind, VrBodyBehindSteps - 1)] / 100.0f);
    vrSetViewAbove(VrViewAboveValues[std::min(options.viewAbove, VrViewAboveSteps - 1)] / 100.0f);
    vrSetMeleeTilt(VrMeleeTiltValues[std::min(options.meleeTilt, VrMeleeTiltSteps - 1)]);
    Logger::info(str::format("VR: FSR sharpness ", VrFsrSharpnessValues[std::min(options.fsrSharpness, VrFsrSharpnessSteps - 1)],
      ", contrast ", VrFsrContrastValues[std::min(options.fsrContrast, VrFsrContrastSteps - 1)], " (the VR options page)"));

    if (m_stereoRenderer) {
      m_stereoRenderer->setTurnConfig(m_turnConfig);
      m_stereoRenderer->setPipBoyScale(m_pipBoyScale);
      m_stereoRenderer->setManualReload(m_manualReload);
      m_stereoRenderer->setSneakConfig(m_sneakConfig);
    }

    VrOptionsFile::save(options);
  }


  VrSystem* VrSystem::get() {
    return g_vrSystem.get();
  }


  static std::atomic<bool> g_exitEnded { false };


  // 05/12 round 5 (perf-0512): the exit begun (the renderer's last frame may be refused by the ended session: not an error)
  bool vrSystemExitEnded() {
    return g_exitEnded.load();
  }


  bool VrSystem::endForExit(const char* why) {
    if (!g_vrSystem || !g_vrSystem->m_hasSession || this_thread::isInModuleDetachment() || g_exitEnded.exchange(true))
      return false;

    g_vrSystem->m_backend->endForExit();
    Logger::info(str::format("VR: Exit: quit seen (", why, ") - VR session ended"));
    // 03/12 (d3d9.vrMarkButton): how many MARK blocks this log has
    vrMarkLogTotal("the game quits");
    return true;
  }


  bool vrSystemEndForExit(const char* why) {
    return VrSystem::endForExit(why);
  }


  VrPresentMode VrSystem::onPresent(IDirect3DSwapChain9* swapchain) {
    // 12/11 (user: closing the game with the window's X, the headset stayed frozen): the quit flag set, the session ends here at
    // the next present (the game's thread, no other call of ours running) and no stereo frame is made after it
    if (g_exitEnded)
      return VrPresentMode::Game;

    // 21/11: the step-by-step timing's marks (vr_perf_probe.cpp): the quit check, the stereo renderer's onPresent
    vrPerfMark(VrPerf::VrQuitCheck);

    if (g_vrSystem && g_vrSystem->m_hasSession && vrNetGameQuitting() && endForExit("flag"))
      return VrPresentMode::Game;

    if (!g_vrSystem || !g_vrSystem->m_stereoRenderer)
      return VrPresentMode::Game;

    vrPerfMark(VrPerf::VrStereoPresent);
    return g_vrSystem->m_stereoRenderer->onPresent(swapchain);
  }


  bool VrSystem::attachDevice(IDirect3DDevice9* device) {
    // The renderer has read the resolution by the time the device exists
    m_resolution.restoreSettings();

    if (m_hasSession)
      return true;

    VrGraphicsBinding binding;

    if (!VrD3D9Bridge::queryGraphicsBinding(device, binding))
      return false;

    logLoadedModules();

    VkPhysicalDevice preferred = m_backend->selectPhysicalDevice(binding.instance);

    if (preferred && preferred != binding.physicalDevice)
      Logger::warn("VR: The VR runtime prefers a different GPU than the one DXVK renders on");

    m_hasSession = m_backend->beginSession(binding);

    if (!m_hasSession) {
      Logger::err("VR: Failed to start the VR session");
      return false;
    }

    m_stereoRenderer = VrStereoRenderer::install(*m_backend, device, m_showPreview, m_panelConfig, m_turnConfig,
      m_weaponInHand, m_timerConfig, m_passConfig, m_developerConfig, m_swingConfig);

    if (m_stereoRenderer) {
      m_stereoRenderer->setPipBoyScale(m_pipBoyScale);
      m_stereoRenderer->setManualReload(m_manualReload);
      m_stereoRenderer->setSneakConfig(m_sneakConfig);
    }

    return true;
  }


  void VrSystem::detachDevice() {
    if (!m_hasSession)
      return;

    // The eye textures belong to the device and must go before the session
    m_stereoRenderer = nullptr;
    m_backend->endSession();
    m_hasSession = false;
  }

}
