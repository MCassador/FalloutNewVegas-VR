#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <atomic>       // 06/12 round 20
#include <functional>   // 06/12 round 20

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_ride_comfort.h"
#include "vr_perf_probe.h"   // 06/12 round 21
#include "vr_game_settings.h"
#include "vr_drivables.h"
#include "vr_fsr.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_own_car.h"

// 03/12 (user: in vehicles "delayed frames" and sickness, worst in third person driving fast and turning; approved: a lazy chase camera at a
// constant height over the ground, a 0-100 % horizon lock with a filter, an optional fixed rest frame, more FPS in vehicles). See the header.

namespace dxvk {

  int32_t vrOptionsRideChoice(uint32_t which);                     // vr_options_menu.cpp (-1 = not chosen in the menu)
  void vrOpenXrSlotTotals(uint64_t& fresh, uint64_t& repeat);      // vr_openxr_backend.cpp
  void vrOpenXrRideNote(bool vehicle, bool on, float yaw, float rate, bool flip, float mostDeg);   // vr_openxr_backend.cpp (04/12; 04/12 e vehicle)
  void vrOpenXrCadenceMode(int32_t mode);                                             // vr_openxr_backend.cpp (04/12 d)

  namespace {

    constexpr float D2R = 0.0174532925f;
    constexpr float R2D = 57.2957795f;

    struct Conf {
      bool    lazy          = true;
      float   radiusM       = 2.0f;
      int32_t horizonGround = 100;
      int32_t horizonAir    = 0;
      float   filterGround  = 0.35f;
      float   filterAir     = 0.0f;
      int32_t restFrame     = 0;
      int32_t perf          = 1;
    } g_conf;

    const char* const OptionNames[] = { "lazy chase", "lazy chase radius (cm)", "horizon level, ground (%)", "horizon level, aircraft (%)",
                                        "rest frame opacity (%)", "vehicle performance mode (0 off, 1 light, 2 medium, 3 strong)",
                                        "third-person camera mode (0 as before, 1 smooth, 2 reposition, 3 steps, 4 no turn, 5 rigid, 6 rigid smooth)", "third-person turn vignette (%)",
                                        "vehicle reprojection of repeated frames (0 off, 1 on, 2 inverted sign: the A/B test)",
                                        "fixed cadence of new frames (0 off, 1 in vehicles, 2 always)",
                                        "first-person turn smoothing (0 off, 1 normal, 2 strong, 3 most)", "first-person turn vignette (%)",
                                        "third-person turn smoothing (1 normal, 2 strong, 3 most)", "turn step (degrees)",
                                        "blink at a turn step (0 off, 1 on)", "first-person sway absorber (0 off, 1 on)" };

    int32_t g_cadenceConf = 0;   // 04/12 d: d3d9.vrRideCadence (04/12 g: off by default, the 2044 log)

    // 04/12 e: d3d9.vrRideFirstYaw / FirstVignette / ChaseYaw (vrRideTurnConfigure; the defaults until vr_system.cpp calls it)
    struct TurnConf {
      bool    configured = false;
      int32_t firstYaw = 2, firstVignette = 60, chaseYaw = 2;
    } g_turnConf;

    bool g_firstSwayConf = false;   // 04/12 g: d3d9.vrRideFirstSway

    // 04/12 f: d3d9.vrRideStepDegrees / StepBlink (vrRideStepConfigure)
    struct StepConf {
      float deg = 30.0f, blinkSeconds = 0.12f;
    } g_stepConf;

    // 04/12: d3d9.vrRideReproject
    struct ReprojectConf {
      bool  on = true, flip = false;
      float mostDeg = 10.0f;
    } g_rpConf;

    // 04/12: the chase's camera mode and its tuning (vrRideChaseConfigure)
    struct ChaseConf {
      int32_t mode = 1;
      float   yawSeconds = 1.0f, yawBandDeg = 10.0f, yawMostDeg = 40.0f, snapDistanceM = 30.0f, snapAngleDeg = 45.0f;
      int32_t vignette = 50;
    } g_chaseConf;

    double clockNow() {
      static const auto start = std::chrono::steady_clock::now();
      return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    float wrapPi(float a) {
      while (a > 3.14159265f) a -= 6.2831853f;
      while (a < -3.14159265f) a += 6.2831853f;
      return a;
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-5f ? v * (1.0f / l) : fallback;
    }

  }


  void vrRideComfortConfigure(bool lazyChase, float lazyRadiusM, int32_t horizonGround, int32_t horizonAir, float filterGround, float filterAir,
      int32_t restFrame, int32_t perf) {
    g_conf.lazy          = lazyChase;
    g_conf.radiusM       = std::clamp(lazyRadiusM, 0.5f, 5.0f);
    g_conf.horizonGround = std::clamp(horizonGround, 0, 100);
    g_conf.horizonAir    = std::clamp(horizonAir, 0, 100);
    g_conf.filterGround  = std::clamp(filterGround, 0.0f, 2.0f);
    g_conf.filterAir     = std::clamp(filterAir, 0.0f, 2.0f);
    g_conf.restFrame     = std::clamp(restFrame, 0, 100);
    g_conf.perf          = std::clamp(perf, 0, 3);
    Logger::info(str::format("VR: Ride comfort (dxvk.conf; the VR menu's 'Conforto no veiculo' tab wins once chosen there): d3d9.vrRideLazyChase ",
      g_conf.lazy ? "on" : "off", ", d3d9.vrRideLazyRadius ", g_conf.radiusM, " m; d3d9.vrRideHorizonGround ", g_conf.horizonGround,
      " % level (filter ", g_conf.filterGround, " s), d3d9.vrRideHorizonAir ", g_conf.horizonAir, " % (filter ", g_conf.filterAir,
      " s); d3d9.vrRideRestFrame ", g_conf.restFrame, " %; d3d9.vrRidePerf ", g_conf.perf));

    for (uint32_t i = 0; i < uint32_t(VrRideOption::Count); i++) {
      int32_t menu = vrOptionsRideChoice(i);

      if (menu >= 0)
        Logger::info(str::format("VR: Ride comfort: the VR menu's ", OptionNames[i], " = ", menu, " (vr_options.ini; dxvk.conf's not used)"));
    }
  }


  int32_t vrRideOptionEffective(VrRideOption option) {
    // 08/12 (menu0812; user: "remove it from the menu"; it dragged the car across the picture in third person): the vehicle
    // reprojection always off, whatever vr_options.ini (RideReproject) or dxvk.conf (d3d9.vrRideReproject) say
    if (option == VrRideOption::Reproject)
      return 0;

    int32_t menu = vrOptionsRideChoice(uint32_t(option));

    if (menu >= 0)
      return menu;

    switch (option) {
      case VrRideOption::LazyChase:     return g_conf.lazy ? 1 : 0;
      case VrRideOption::LazyRadius:    return int32_t(std::lround(g_conf.radiusM * 100.0f));
      case VrRideOption::HorizonGround: return g_conf.horizonGround;
      case VrRideOption::HorizonAir:    return g_conf.horizonAir;
      case VrRideOption::RestFrame:     return g_conf.restFrame;
      case VrRideOption::Perf:          return g_conf.perf;
      case VrRideOption::CameraMode:    return g_chaseConf.mode;
      case VrRideOption::ChaseVignette: return g_chaseConf.vignette;
      case VrRideOption::Reproject:     return !g_rpConf.on ? 0 : g_rpConf.flip ? 2 : 1;   // 04/12 b: 2 = the other sign
      case VrRideOption::Cadence:       return g_cadenceConf;
      case VrRideOption::FirstYaw:      return g_turnConf.firstYaw;
      case VrRideOption::FirstVignette: return g_turnConf.firstVignette;
      case VrRideOption::ChaseYaw:      return g_turnConf.chaseYaw;
      case VrRideOption::StepDeg:       return int32_t(std::lround(g_stepConf.deg));
      case VrRideOption::StepBlink:     return g_stepConf.blinkSeconds > 0.0f ? 1 : 0;
      case VrRideOption::FirstSway:     return g_firstSwayConf ? 1 : 0;
      default:                          return 0;
    }
  }


  void vrRideTurnConfigure(int32_t firstYaw, int32_t firstVignettePct, int32_t chaseYaw) {
    g_turnConf.configured = true;
    g_turnConf.firstYaw = std::clamp(firstYaw, 0, 4);
    g_turnConf.firstVignette = std::clamp(firstVignettePct, 0, 100);
    g_turnConf.chaseYaw = std::clamp(chaseYaw, 1, 3);
    Logger::info(str::format("VR: Ride comfort: turns (dxvk.conf): d3d9.vrRideFirstYaw ", g_turnConf.firstYaw, " (first person in a ground vehicle: 0 off, 1 normal, ",
      "2 strong, 3 most), d3d9.vrRideFirstVignette ", g_turnConf.firstVignette, " % (its turn vignette), d3d9.vrRideChaseYaw ", g_turnConf.chaseYaw,
      " (the third-person camera's turn: 1 normal, 2 strong, 3 most)"));
  }


  int32_t vrRideFirstYawLevel() {
    return std::clamp(vrRideOptionEffective(VrRideOption::FirstYaw), 0, 4);
  }


  float vrRideFirstVignette(float keyStrength) {
    int32_t menu = vrOptionsRideChoice(uint32_t(VrRideOption::FirstVignette));

    if (menu >= 0)
      return float(std::clamp(menu, 0, 100)) / 100.0f;

    return g_turnConf.configured ? float(g_turnConf.firstVignette) / 100.0f : keyStrength;
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 04/12 f: the turn by steps (see the header)
  void vrRideStepConfigure(float stepDeg, float blinkSeconds) {
    g_stepConf.deg = std::clamp(stepDeg, 15.0f, 90.0f);
    g_stepConf.blinkSeconds = std::clamp(blinkSeconds, 0.0f, 0.5f);
    Logger::info(str::format("VR: Ride comfort: turn by steps (first person: '1a pessoa: suavizar o giro' = Por passos, d3d9.vrRideFirstYaw 4; third person: ",
      "'3a pessoa: modo da camera' = Por passos, d3d9.vrRideCameraMode 3): d3d9.vrRideStepDegrees ", g_stepConf.deg, " (the on-foot snap turn's by default), ",
      "d3d9.vrRideStepBlink ", g_stepConf.blinkSeconds, " s (0 = no blink)"));
  }


  float vrRideStepDegrees() {
    int32_t menu = vrOptionsRideChoice(uint32_t(VrRideOption::StepDeg));
    return menu > 0 ? float(std::clamp(menu, 15, 90)) : g_stepConf.deg;
  }


  namespace {
    struct StepTurn {
      bool     have = false, blinkWas = false;
      float    yaw = 0.0f, blink = 0.0f, t = 0.0f, offSum = 0.0f, offPeak = 0.0f, jumpSum = 0.0f;
      double   at = -10.0, lastJumpAt = -10.0;
      uint32_t jumps = 0, n = 0, total = 0;
    } g_steps[2];

    bool g_chaseJumped = false;   // a third-person step this frame: vrRideChaseVignette leaves its turn out (as a reposition's)
  }


  void vrRideStepShift(uint32_t which, float delta) {
    StepTurn& S = g_steps[which ? 1 : 0];

    if (S.have)
      S.yaw = wrapPi(S.yaw + delta);
  }


  float vrRideStepYaw(uint32_t which, float wantYaw, float dt, bool reset, const char* who, bool& snapped) {
    StepTurn& S = g_steps[which ? 1 : 0];
    const char* view = which ? "third person" : "first person";
    double now = clockNow();
    bool gap = now - S.at > 0.3;
    S.at = now;
    snapped = false;
    float stepDeg = vrRideStepDegrees();
    float step = stepDeg * D2R;
    int32_t blinkMenu = vrOptionsRideChoice(uint32_t(VrRideOption::StepBlink));
    float blinkSeconds = blinkMenu == 0 ? 0.0f : blinkMenu > 0 ? (g_stepConf.blinkSeconds > 0.0f ? g_stepConf.blinkSeconds : 0.12f) : g_stepConf.blinkSeconds;

    if (reset || !S.have || gap || !(dt > 0.0f)) {
      if (!S.have || gap)
        Logger::info(str::format("VR: Ride comfort: step turn (", view, ", ", who, "): started, steps of ", stepDeg, " degrees, blink ", blinkSeconds, " s"));

      S.have = true;
      S.yaw = wantYaw;
      S.blink = 0.0f;
      return S.yaw;
    }

    float err = wrapPi(wantYaw - S.yaw);

    if (std::fabs(err) >= step) {
      // whole steps (a jump of several when the vehicle turned more than one in a frame: a load, a spin)
      float steps = std::round(err / step);
      float before = err * R2D;
      S.yaw = wrapPi(S.yaw + steps * step);
      snapped = true;
      g_chaseJumped = g_chaseJumped || which != 0;
      S.jumps++;
      S.total++;
      S.jumpSum += std::fabs(steps) * stepDeg;

      if (blinkSeconds > 0.0f)
        S.blink = 1.0f;

      if (S.total <= 300)
        Logger::info(str::format("VR: Ride comfort: step turn (", view, ", ", who, ") #", S.total, ": ", steps * stepDeg, " degrees (", std::fabs(steps), " step(s) of ",
          stepDeg, "); the vehicle was ", before, " degrees off, now ", wrapPi(wantYaw - S.yaw) * R2D, "; ", now - S.lastJumpAt, " s since the last",
          blinkSeconds > 0.0f ? str::format("; blink ", blinkSeconds, " s") : std::string("; no blink")));

      S.lastJumpAt = now;
    }

    // the blink: black at the jump, clear again over blinkSeconds (FSR 1's last pass, vr_fsr.cpp)
    if (S.blink > 0.0f || S.blinkWas) {
      vrFsrSetBlink(S.blink);
      S.blinkWas = S.blink > 0.0f;
      S.blink = blinkSeconds > 0.0f ? std::max(0.0f, S.blink - std::min(dt, 0.1f) / blinkSeconds) : 0.0f;
    }

    // the measure every 5 s
    float off = std::fabs(wrapPi(wantYaw - S.yaw)) * R2D;
    S.t += std::min(dt, 0.1f);
    S.n++;
    S.offSum += off;
    S.offPeak = std::max(S.offPeak, off);

    if (S.t >= 5.0f) {
      Logger::info(str::format("VR: Ride comfort: step turn over ", S.t, " s (", view, ", ", who, "): ", S.jumps, " jumps, ", S.jumpSum, " degrees in all; the vehicle ",
        S.offSum / float(std::max(S.n, 1u)), " degrees off the view's heading on average (most ", S.offPeak, "); steps of ", stepDeg, ", blink ", blinkSeconds, " s"));
      S.t = S.offSum = S.offPeak = S.jumpSum = 0.0f;
      S.n = S.jumps = 0;
    }

    return S.yaw;
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 04/12 g: the chase mode 4 'Sem giro' (see the header)
  namespace {
    struct FixedYaw {
      bool     have = false, blinkWas = false;
      float    yaw = 0.0f, blink = 0.0f, farFor = 0.0f, t = 0.0f, offSum = 0.0f, offPeak = 0.0f;
      uint32_t n = 0, snaps = 0, total = 0;
      double   lastAt = -10.0, at = -10.0;
    } g_fixed;

    constexpr float FixedSnapDeg = 100.0f, FixedSnapHold = 0.4f;
  }


  float vrRideFixedYaw(float wantYaw, float speedMs, float dt, bool reset, const char* who, bool& snapped) {
    FixedYaw& F = g_fixed;
    snapped = false;
    int32_t blinkMenu = vrOptionsRideChoice(uint32_t(VrRideOption::StepBlink));
    float blinkSeconds = blinkMenu == 0 ? 0.0f : blinkMenu > 0 ? (g_stepConf.blinkSeconds > 0.0f ? g_stepConf.blinkSeconds : 0.12f) : g_stepConf.blinkSeconds;
    double nowAt = clockNow();
    bool gap = nowAt - F.at > 0.3;   // not asked for a while (another mode, first person, a menu): started again behind the travel
    F.at = nowAt;

    if (reset || gap || !F.have || !(dt > 0.0f)) {
      if (!F.have || reset || gap)
        Logger::info(str::format("VR: Ride comfort: fixed heading (third person, ", who, "): started; put behind the travel only past ", FixedSnapDeg,
          " degrees off for ", FixedSnapHold, " s, blink ", blinkSeconds, " s"));

      F.have = true;
      F.yaw = wantYaw;
      F.farFor = 0.0f;
      F.blink = 0.0f;
      return F.yaw;
    }

    dt = std::min(dt, 0.1f);
    float off = std::fabs(wrapPi(wantYaw - F.yaw)) * R2D;
    F.farFor = off > FixedSnapDeg && speedMs > 2.0f ? F.farFor + dt : 0.0f;

    if (F.farFor > FixedSnapHold) {
      double now = clockNow();
      F.total++;
      F.snaps++;

      if (F.total <= 300)
        Logger::info(str::format("VR: Ride comfort: fixed heading (third person, ", who, ") #", F.total, ": put behind the travel (", off, " degrees off for ",
          F.farFor, " s, ", speedMs, " m/s); ", now - F.lastAt, " s since the last", blinkSeconds > 0.0f ? str::format("; blink ", blinkSeconds, " s") : std::string("; no blink")));

      F.lastAt = now;
      F.yaw = wantYaw;
      F.farFor = 0.0f;
      snapped = true;
      g_chaseJumped = true;

      if (blinkSeconds > 0.0f)
        F.blink = 1.0f;
    }

    if (F.blink > 0.0f || F.blinkWas) {
      vrFsrSetBlink(F.blink);
      F.blinkWas = F.blink > 0.0f;
      F.blink = blinkSeconds > 0.0f ? std::max(0.0f, F.blink - dt / blinkSeconds) : 0.0f;
    }

    F.t += dt;
    F.n++;
    F.offSum += off;
    F.offPeak = std::max(F.offPeak, off);

    if (F.t >= 5.0f) {
      Logger::info(str::format("VR: Ride comfort: fixed heading over ", F.t, " s (third person, ", who, "): ", F.snaps, " put-behinds; the travel ",
        F.offSum / float(std::max(F.n, 1u)), " degrees off the view's heading on average (most ", F.offPeak, ")"));
      F.t = F.offSum = F.offPeak = 0.0f;
      F.n = F.snaps = 0;
    }

    return F.yaw;
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 08/12 (camsuave0812): the chase mode 6 'Presa suave (rumo pela cabeca)' (see the header)
  namespace {
    struct SmoothConf {
      float deadDeg = 35.0f, seconds = 0.8f, mostDeg = 45.0f, accelDeg = 60.0f;
    } g_smoothConf;

    constexpr float SmoothLetGoDeg = 2.0f, SmoothMoveMs = 1.0f, SmoothSelfTurnDeg = 10.0f;

    struct SmoothYaw {
      bool        have = false, started = false, engaged = false, recentred = false, tankHave = false;
      float       yaw = 0.0f, rate = 0.0f, prevCarYaw = 0.0f, carRateF = 0.0f, aimTurn = 0.0f;
      double      at = -10.0, tankSeen = 0.0;
      const char* who = "";
      // the window (~1 s)
      float       t = 0.0f, camSum = 0.0f, camMost = 0.0f, carSum = 0.0f, carMost = 0.0f, offMost = 0.0f, springOn = 0.0f, speed = 0.0f;
      uint32_t    n = 0, held = 0, engages = 0, resets = 0;
      // since it started
      float       total = 0.0f, totalSpring = 0.0f, totalCamMost = 0.0f, totalCarMost = 0.0f;
      uint32_t    totalEngages = 0, totalResets = 0, resetLines = 0;
    } g_smooth;
  }


  void vrRideSmoothConfigure(float deadZoneDeg, float springSeconds, float mostDegS, float accelDegS2) {
    g_smoothConf.deadDeg  = std::clamp(deadZoneDeg, 10.0f, 90.0f);
    g_smoothConf.seconds  = std::clamp(springSeconds, 0.2f, 3.0f);
    g_smoothConf.mostDeg  = std::clamp(mostDegS, 10.0f, 120.0f);
    g_smoothConf.accelDeg = std::clamp(accelDegS2, 20.0f, 400.0f);
    Logger::info(str::format("VR: Ride camera smooth: (dxvk.conf) d3d9.vrRideSmoothDeadZone ", g_smoothConf.deadDeg, " deg, d3d9.vrRideSmoothSeconds ",
      g_smoothConf.seconds, " s, d3d9.vrRideSmoothMost ", g_smoothConf.mostDeg, " deg/s, d3d9.vrRideSmoothAccel ", g_smoothConf.accelDeg,
      " deg/s2 (used by the chase mode 6 'Presa suave (rumo pela cabeca)': d3d9.vrRideCameraMode 6 / vr_options.ini RideCameraMode=6)"));
  }


  void vrRideSmoothRecentred() {
    g_smooth.recentred = true;
  }


  void vrRideSmoothLeft(const char* why) {
    SmoothYaw& S = g_smooth;

    if (!S.started)
      return;

    S.started = false;
    S.have = false;
    S.aimTurn = 0.0f;
    Logger::info(str::format("VR: Ride camera smooth: off (", why, "; ", S.who, "): on ", S.total, " s, the spring acting ", S.totalSpring, " s (", S.totalEngages,
      " times), ", S.totalResets, " resets; the camera's turn in the picture at most ", S.totalCamMost, " deg/s against the car's ", S.totalCarMost, " deg/s"));
  }


  bool vrRideSmoothAimRotate(VrVector3& v) {
    const SmoothYaw& S = g_smooth;

    if (!S.started || clockNow() - S.at > 0.3)
      return false;

    if (std::fabs(S.aimTurn) < 1e-5f)
      return true;

    // the heading (atan2(x, y)) raised by aimTurn: turned clockwise seen from above
    const float c = std::cos(S.aimTurn), s = std::sin(S.aimTurn);
    v = VrVector3 { v.x * c + v.y * s, -v.x * s + v.y * c, v.z };
    return true;
  }


  float vrRideSmoothYaw(float carYaw, float forwardSpeedMs, float dt, const char* resetWhy, const char* who) {
    SmoothYaw& S = g_smooth;
    const double now = clockNow();
    const bool gap = now - S.at > 0.3;
    S.at = now;
    S.who = who;

    // the tank's own stick turn of the view (vr_own_tank, summed): the player's turn, taken whole in this frame as 'Presa' shows it
    const double sum = vrOwnTankViewTurns();
    float own = S.tankHave ? float(sum - S.tankSeen) : 0.0f;
    S.tankSeen = sum;
    S.tankHave = true;

    if (!(std::fabs(own) > 1e-5f && std::fabs(own) < 3.2f))
      own = 0.0f;

    const char* why = resetWhy ? resetWhy : !S.started || !S.have ? "started" : gap ? "not asked for 0.3 s" : S.recentred ? "the view recentred" : nullptr;

    if (why) {
      const float offWas = S.have ? std::fabs(wrapPi(carYaw - S.yaw)) * R2D : 0.0f;

      if (!S.started) {
        S.started = true;
        S.total = S.totalSpring = S.totalCamMost = S.totalCarMost = 0.0f;
        S.totalEngages = S.totalResets = S.resetLines = 0;
        S.t = S.camSum = S.camMost = S.carSum = S.carMost = S.offMost = S.springOn = 0.0f;
        S.n = S.held = S.engages = S.resets = 0;
        Logger::info(str::format("VR: Ride camera smooth: on (", who, "; d3d9.vrRideCameraMode / RideCameraMode 6 'Presa suave (rumo pela cabeca)'): the place rigid on ",
          "the car as 'Presa' (no lazy camera, no height easing, level: no pitch / roll), the heading held in the world; dead zone ", g_smoothConf.deadDeg,
          " deg, then a critically damped spring of ", g_smoothConf.seconds, " s pulling behind the car (let go under ", SmoothLetGoDeg, " deg), at most ",
          g_smoothConf.mostDeg, " deg/s, its change at most ", g_smoothConf.accelDeg, " deg/s2; pulls only going forward over ", SmoothMoveMs,
          " m/s or the car turning by itself over ", SmoothSelfTurnDeg, " deg/s (never reversing); behind the car at once on entering, a cut over 15 m, a recentre"));
      } else {
        S.resets++;
        S.totalResets++;

        if (S.resetLines < 200) {
          S.resetLines++;
          Logger::info(str::format("VR: Ride camera smooth: reset (", why, "; ", who, "): the heading put behind the car at once (it was ", offWas, " deg off)"));
        }
      }

      S.have = true;
      S.yaw = carYaw;
      S.rate = 0.0f;
      S.carRateF = 0.0f;
      S.engaged = false;
      S.prevCarYaw = carYaw;
      S.recentred = false;
      S.aimTurn = 0.0f;
      return S.yaw;
    }

    if (!(dt > 0.0f)) {
      S.aimTurn = wrapPi(S.yaw - carYaw);
      return S.yaw;
    }

    dt = std::min(dt, 0.1f);
    const float yawBefore = S.yaw;
    S.yaw = wrapPi(S.yaw + own);

    // the car's own turn this frame (the stick's view turn left out), smoothed for the gate
    const float carTurn = wrapPi(carYaw - S.prevCarYaw - own);
    S.prevCarYaw = carYaw;
    const float carRate = std::fabs(carTurn) / dt * R2D;
    S.carRateF += (std::min(carRate, 400.0f) - S.carRateF) * (1.0f - std::exp(-dt / 0.15f));

    const float err = wrapPi(carYaw - S.yaw);
    const float errDeg = std::fabs(err) * R2D;
    const bool reversing = forwardSpeedMs < -0.5f;
    const bool may = !reversing && (forwardSpeedMs > SmoothMoveMs || S.carRateF > SmoothSelfTurnDeg);

    if (may && !S.engaged && errDeg > g_smoothConf.deadDeg) {
      S.engaged = true;
      S.engages++;
      S.totalEngages++;
    }

    if (S.engaged && errDeg < SmoothLetGoDeg && std::fabs(S.rate) * R2D < 5.0f)
      S.engaged = false;

    // a critically damped spring on the heading while engaged and allowed; otherwise the turn eases to a stop (never a sudden stop)
    const float w = 1.0f / g_smoothConf.seconds;
    const bool pulling = S.engaged && may;
    float acc = pulling ? w * w * err - 2.0f * w * S.rate : -2.0f * w * S.rate;
    const float accMost = g_smoothConf.accelDeg * D2R, most = g_smoothConf.mostDeg * D2R;
    acc = std::clamp(acc, -accMost, accMost);
    S.rate = std::clamp(S.rate + acc * dt, -most, most);

    // towards the car: never faster than it can stop at the car's heading under the change cap (plus the car's own turn): no overshoot
    if (pulling && err * S.rate > 0.0f) {
      const float brake = std::sqrt(2.0f * accMost * std::fabs(err)) + S.carRateF * D2R;
      S.rate = std::clamp(S.rate, -brake, brake);
    }

    S.yaw = wrapPi(S.yaw + S.rate * dt);
    S.aimTurn = wrapPi(S.yaw - carYaw);

    // the measure: the turn the PICTURE shows (the camera's heading, the tank's stick turn included) against the car's own
    const float camRate = std::fabs(wrapPi(S.yaw - yawBefore)) / dt * R2D;
    const float offDeg = std::fabs(wrapPi(carYaw - S.yaw)) * R2D;
    S.t += dt;
    S.total += dt;
    S.n++;
    S.camSum += camRate;
    S.camMost = std::max(S.camMost, camRate);
    S.carSum += carRate;
    S.carMost = std::max(S.carMost, carRate);
    S.offMost = std::max(S.offMost, offDeg);
    S.springOn += pulling ? dt : 0.0f;
    S.totalSpring += pulling ? dt : 0.0f;
    S.held += may ? 0u : 1u;
    S.speed = forwardSpeedMs;
    S.totalCamMost = std::max(S.totalCamMost, camRate);
    S.totalCarMost = std::max(S.totalCarMost, carRate);

    if (S.t >= 1.0f && S.n) {
      const float k = 1.0f / float(S.n);
      Logger::info(str::format("VR: Ride camera smooth: ", who, ": camera heading ", S.yaw * R2D, " deg, car ", carYaw * R2D, " deg, off ", offDeg,
        " deg (most ", S.offMost, " in ", S.t, " s); the camera's turn in the picture ", S.camSum * k, " deg/s average, ", S.camMost, " most; the car's ",
        S.carSum * k, " average, ", S.carMost, " most; the spring acting ", S.springOn, " s (", S.engages, " engaged now, ", S.totalEngages, " in all)",
        S.engaged ? " ENGAGED" : "", "; held (stopped / reversing) ", 100.0f * float(S.held) * k, " % of the frames; resets ", S.resets, " (", S.totalResets,
        " in all); forward speed ", S.speed, " m/s"));
      S.t = S.camSum = S.camMost = S.carSum = S.carMost = S.offMost = S.springOn = 0.0f;
      S.n = S.held = S.engages = S.resets = 0;
    }

    return S.yaw;
  }


  bool vrRideFirstSwayOn() {
    return vrRideOptionEffective(VrRideOption::FirstSway) != 0;
  }


  void vrRideFirstSwayConfigure(bool on) {
    g_firstSwayConf = on;
    Logger::info(str::format("VR: Ride comfort: d3d9.vrRideFirstSway ", on ? "on" : "off", " (New Vegas Drivables ground rides, first person: the seat's frame-to-frame ",
      "vertical / sideways jolts absorbed, at most 6 cm, eased back over 0.25 s; the row '1a pessoa: amortecer balanco' wins once chosen)"));
  }


  void vrRideOptionChanged(VrRideOption option, int32_t value) {
    uint32_t i = std::min(uint32_t(option), uint32_t(VrRideOption::Count) - 1);
    Logger::info(str::format("VR: Ride comfort: the VR menu set the ", OptionNames[i], " to ", value, " (saved in vr_options.ini)"));
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 1. The lazy chase camera
  namespace {
    struct Lazy {
      bool      have = false;
      bool      holding = false;
      VrVector3 cam, vel;                  // units, units/s (x, y)
      VrVector3 prevWant;                  // 04/12 g: the place wanted last frame (the car's own displacement carries the camera)
      float     z = 0.0f, zVel = 0.0f;     // units
      float     ground = 0.0f;             // units, smoothed
      bool      groundHave = false;
      float     seatSlow = 0.0f;           // units
      float     seatAbove = 1.2f;          // m, the seat's height over the ground (learned on level road)
      float     prevSeatZ = 0.0f;
      // the measure, every 5 s
      float     t = 0.0f;
      uint32_t  n = 0, held = 0, entries = 0, rays = 0, hits = 0, misses = 0, hull = 0, snaps = 0, floors = 0;
      float     spdSum = 0.0f, spdPeak = 0.0f, carSum = 0.0f, carPeak = 0.0f, offSum = 0.0f, offPeak = 0.0f, aboveSum = 0.0f;
      float     z1 = 0.0f, z2 = 0.0f, s1 = 0.0f, s2 = 0.0f, zSq = 0.0f, zPeak = 0.0f, sSq = 0.0f, sPeak = 0.0f;
      uint32_t  zn = 0, zCount = 0;
      bool      air = false;
    } g_lazy;
  }


  bool vrRideLazyChaseOn() {
    return vrRideOptionEffective(VrRideOption::LazyChase) != 0;
  }


  VrVector3 vrRideLazyChase(const VrVector3& want, const VrVector3& seat, const VrVector3& carVelocity, float overM, bool air, float dt, bool reset) {
    const float u = VrGameUnitsPerMetre;
    Lazy& L = g_lazy;
    float radiusM = float(std::clamp(vrRideOptionEffective(VrRideOption::LazyRadius), 50, 500)) / 100.0f;
    float carSpeed = std::hypot(carVelocity.x, carVelocity.y) / u;
    float apart = std::hypot(want.x - L.cam.x, want.y - L.cam.y);

    if (reset || !L.have || !(dt > 0.0f) || apart > 25.0f * u || air != L.air) {
      if (L.have && !reset)
        L.snaps++;

      L.have = true;
      L.holding = false;
      L.cam = want;
      L.prevWant = want;
      L.vel = { carVelocity.x, carVelocity.y, 0.0f };
      L.z = want.z;
      L.zVel = 0.0f;
      L.seatSlow = seat.z;
      L.prevSeatZ = seat.z;
      L.groundHave = false;
      L.air = air;
      L.zn = 0;
      return want;
    }

    dt = std::min(dt, 0.1f);

    // the place: held inside the dead zone (its own speed fading), a critically damped spring to the dead zone's edge outside it
    // 04/12 (the 339d log: at speed the camera was held in 0 % of the frames, the dead zone only added 2.4-4.5 m of varying lag, peaks 9-11 m):
    // it shrinks with the speed (the full radius under 3 m/s, a quarter of it from 13 m/s)
    float radius = radiusM * (1.0f - 0.75f * std::clamp((carSpeed - 3.0f) / 10.0f, 0.0f, 1.0f)) * u;
    VrVector3 d = { want.x - L.cam.x, want.y - L.cam.y, 0.0f };
    float dist = std::hypot(d.x, d.y);
    bool outside = dist > radius;
    constexpr float W = 3.0f;
    VrVector3 acc;
    const float accMost = 15.0f * u;   // 04/12: 15 m/s2 at most (the 339d tanks: catch-ups at 7-25 m/s with the ride at 1-2 m/s)
    // 04/12 g (user: "ALL cars and bikes in THIRD person are juddering with wrong frames"; the 2044 log: with this lazy camera on, the car
    // ON SCREEN jumped 0.2-1.7 degrees a frame rms (peaks 1-10; 'Warthog chase: ... jitter'), against 0.01-0.03 (peaks 0.04-0.24) in the
    // same chase with it off (the buggy before 20:20): the camera moved by its own velocity x OUR frame time while the drawn car moved by the
    // game's own step, so every uneven frame put their difference on screen - the 30/11 'tremendo inteiro' again): outside the dead zone the
    // camera is now CARRIED by the car's own displacement this frame (the change of the place wanted), the spring acting only on the
    // camera's place relative to the car; inside it (slow, parked) it still holds still in the world
    VrVector3 carried = { want.x - L.prevWant.x, want.y - L.prevWant.y, 0.0f };
    L.prevWant = want;

    if (outside) {
      L.cam.x += carried.x;
      L.cam.y += carried.y;
      VrVector3 dc = { want.x - L.cam.x, want.y - L.cam.y, 0.0f };
      float dcl = std::hypot(dc.x, dc.y);
      VrVector3 target = dcl > radius && dcl > 1e-3f ? VrVector3 { want.x - dc.x * (radius / dcl), want.y - dc.y * (radius / dcl), 0.0f } : L.cam;
      VrVector3 rel = { L.vel.x - carVelocity.x, L.vel.y - carVelocity.y, 0.0f };
      acc = (VrVector3 { target.x - L.cam.x, target.y - L.cam.y, 0.0f }) * (W * W) - rel * (2.0f * W);
      float accLength = std::hypot(acc.x, acc.y);

      if (accLength > accMost)
        acc = acc * (accMost / accLength);

      rel = rel + acc * dt;
      L.cam.x += rel.x * dt;
      L.cam.y += rel.y * dt;
      L.vel = { rel.x + carVelocity.x, rel.y + carVelocity.y, 0.0f };
    } else {
      acc = (VrVector3 { L.vel.x, L.vel.y, 0.0f }) * -5.0f;
      float accLength = std::hypot(acc.x, acc.y);

      if (accLength > accMost)
        acc = acc * (accMost / accLength);

      L.vel = L.vel + acc * dt;
      L.vel.z = 0.0f;
      L.cam.x += L.vel.x * dt;
      L.cam.y += L.vel.y * dt;
    }
    float camSpeed = std::hypot(L.vel.x, L.vel.y) / u;
    bool holdingNow = !outside && camSpeed < 0.05f;

    if (holdingNow && !L.holding)
      L.entries++;

    L.holding = holdingNow;

    // the height
    L.seatSlow += (seat.z - L.seatSlow) * (1.0f - std::exp(-dt / (air ? 0.5f : 0.8f)));
    float seatVz = (seat.z - L.prevSeatZ) / dt / u;
    L.prevSeatZ = seat.z;
    float wantZ = 0.0f;

    if (air) {
      wantZ = L.seatSlow + overM * u;
    } else {
      VrVector3 from = { L.cam.x, L.cam.y, std::max(L.z, seat.z) + 1.0f * u };   // (1 m over: not a bridge or roof above it)
      VrVector3 to = { L.cam.x, L.cam.y, from.z - 80.0f * u };
      float frac = 1.0f;
      L.rays++;

      if (vrOwnCarCameraRay(from, to, frac)) {
        VrVector3 hit = { from.x, from.y, from.z + (to.z - from.z) * frac };

        if (vrDrivablesOwnHull(hit)) {
          L.hull++;
        } else {
          L.hits++;

          if (!L.groundHave) {
            L.ground = hit.z;
            L.groundHave = true;
          } else {
            // 04/12 (339d: the camera's height 2nd difference peaks of 10-12 cm on rocks): 0.5 s, at most 4 m/s
            float step = (hit.z - L.ground) * (1.0f - std::exp(-dt / 0.5f));
            L.ground += std::clamp(step, -4.0f * u * dt, 4.0f * u * dt);
          }
        }
      } else {
        L.misses++;
      }

      if (!L.groundHave)
        L.ground = seat.z - L.seatAbove * u;

      // the seat's height over the ground, learned while driving on level road (no jump, no bump)
      if (L.groundHave && carSpeed > 2.0f && std::fabs(seatVz) < 0.5f)
        L.seatAbove = std::clamp(L.seatAbove + ((seat.z - L.ground) / u - L.seatAbove) * (1.0f - std::exp(-dt / 8.0f)), 0.4f, 4.0f);   // 04/12: 8 s (it wandered 0.9-3.2 m)

      wantZ = L.ground + (L.seatAbove + overM) * u;
      float lo = L.seatSlow + 0.5f * u, hi = L.seatSlow + (overM + 3.0f) * u;

      if (wantZ < lo || wantZ > hi)
        L.floors++;

      wantZ = std::clamp(wantZ, lo, hi);
    }

    constexpr float Wz = 2.5f;
    L.zVel += ((wantZ - L.z) * (Wz * Wz) - L.zVel * (2.0f * Wz)) * dt;
    L.zVel = std::clamp(L.zVel, -8.0f * u, 8.0f * u);
    L.z += L.zVel * dt;

    // the measure
    {
      L.t += dt;
      L.n++;
      L.held += holdingNow ? 1 : 0;
      L.spdSum += camSpeed;
      L.spdPeak = std::max(L.spdPeak, camSpeed);
      L.carSum += carSpeed;
      L.carPeak = std::max(L.carPeak, carSpeed);
      float off = dist / u;
      L.offSum += off;
      L.offPeak = std::max(L.offPeak, off);
      L.aboveSum += (L.z - L.ground) / u;
      float zc = L.z / u * 100.0f, sc = seat.z / u * 100.0f;

      if (L.zn >= 2) {
        float a = std::fabs(zc - 2.0f * L.z1 + L.z2), b = std::fabs(sc - 2.0f * L.s1 + L.s2);
        L.zSq += a * a;
        L.zPeak = std::max(L.zPeak, a);
        L.sSq += b * b;
        L.sPeak = std::max(L.sPeak, b);
        L.zCount++;
      }

      L.z2 = L.z1; L.z1 = zc;
      L.s2 = L.s1; L.s1 = sc;
      L.zn++;

      if (L.t >= 5.0f) {
        float k = 1.0f / float(std::max(L.n, 1u));
        float q = 1.0f / float(std::max(L.zCount, 1u));
        Logger::info(str::format("VR: Ride comfort: lazy chase over ", L.t, " s", air ? " (an aircraft: the height over it)" : "", ": the camera HELD STILL in ",
          100.0f * float(L.held) * k, " % of the frames (", L.entries, " dead-zone hits), the dead zone ", radiusM, " m at rest (", radius / u,
          " m now); the camera's follow speed ", L.spdSum * k, " m/s average (peak ", L.spdPeak, "), the car's ", L.carSum * k, " (peak ", L.carPeak,
          "); the camera from where the old chase put it ", L.offSum * k, " m average (peak ", L.offPeak, "); height: ", L.aboveSum * k,
          " m over the ground under it (the seat ", L.seatAbove, " m over the ground, + ", overM, " m), ground rays ", L.hits, " hit / ", L.misses,
          " missed / ", L.hull, " on the ride's own hull, ", L.floors, " frames kept between seat+0.5 m and seat+", overM + 3.0f,
          " m; the camera's height noise (2nd difference) ", std::sqrt(L.zSq * q), " cm rms (peak ", L.zPeak, ") against the seat's ",
          std::sqrt(L.sSq * q), " cm (peak ", L.sPeak, "); ", L.snaps, " snaps so far"));
        L.t = 0.0f;
        L.n = L.held = L.entries = L.rays = L.hits = L.misses = L.hull = L.floors = L.zCount = 0;
        L.spdSum = L.spdPeak = L.carSum = L.carPeak = L.offSum = L.offPeak = L.aboveSum = L.zSq = L.zPeak = L.sSq = L.sPeak = 0.0f;
      }
    }

    return { L.cam.x, L.cam.y, L.z };
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 04/12: the chase's camera mode (see the header)
  void vrRideChaseConfigure(int32_t mode, float yawSeconds, float yawBandDeg, float yawMostDeg, float snapDistanceM, float snapAngleDeg,
      int32_t vignettePct) {
    g_chaseConf.mode = std::clamp(mode, 0, 6);   // 04/12 g: 4 'Sem giro', 5 'Presa'; 08/12: 6 'Presa suave'
    g_chaseConf.yawSeconds = std::clamp(yawSeconds, 0.2f, 3.0f);
    g_chaseConf.yawBandDeg = std::clamp(yawBandDeg, 0.0f, 30.0f);
    g_chaseConf.yawMostDeg = std::clamp(yawMostDeg, 10.0f, 120.0f);
    g_chaseConf.snapDistanceM = std::clamp(snapDistanceM, 10.0f, 80.0f);
    g_chaseConf.snapAngleDeg = std::clamp(snapAngleDeg, 20.0f, 80.0f);
    g_chaseConf.vignette = std::clamp(vignettePct, 0, 100);
    Logger::info(str::format("VR: Ride comfort: chase camera (dxvk.conf): d3d9.vrRideCameraMode ", g_chaseConf.mode, " (0 as before, 1 smooth, 2 reposition, 3 by steps, 4 no turn, 5 rigid, 6 rigid smooth); ",
      "smooth: d3d9.vrRideChaseYawBand ", g_chaseConf.yawBandDeg, " deg, d3d9.vrRideChaseYawSeconds ", g_chaseConf.yawSeconds, " s, d3d9.vrRideChaseYawMost ",
      g_chaseConf.yawMostDeg, " deg/s; reposition: d3d9.vrRideSnapDistance ", g_chaseConf.snapDistanceM, " m, d3d9.vrRideSnapAngle ", g_chaseConf.snapAngleDeg,
      " deg; d3d9.vrRideChaseVignette ", g_chaseConf.vignette, " %"));
  }


  int32_t vrRideCameraMode() {
    return std::clamp(vrRideOptionEffective(VrRideOption::CameraMode), 0, 6);   // 08/12: 6 'Presa suave'
  }


  namespace {
    struct ChaseYaw {
      bool  have = false;
      float yaw = 0.0f, rate = 0.0f, ff = 0.0f, prevWant = 0.0f;
      double at = -10.0;   // the last call (a gap: a mode switched in the ride, or a new ride)
    } g_cy;

    // the chase's measure (every 5 s): the camera's yaw rate, the snaps, the vignette
    struct ChaseMeasure {
      bool     have = false;
      float    prevYaw = 0.0f, t = 0.0f, sq = 0.0f, peak = 0.0f, wantSq = 0.0f, wantPeak = 0.0f, prevWant = 0.0f, vigMost = 0.0f, vigOn = 0.0f, still = 0.0f;
      uint32_t n = 0, snaps = 0, snapFar = 0, snapSide = 0, snapTurned = 0, snapNear = 0, snapHeight = 0;
      bool     snappedNow = false;
      float    vig = 0.0f, rateF = 0.0f, carRateF = 0.0f;   // 04/12 g: carRateF the vehicle's turn rate (deg/s)
      float    sRate = 0.0f, accSq = 0.0f, accPeak = 0.0f;   // 04/12 e: the signed rate, its change (deg/s2)
      bool     sRateHave = false;
    } g_cm;

    struct Snap {
      bool            have = false;
      VrGameCameraPose pose;
      float           since = 0.0f, blink = 0.0f;
      double          at = -10.0;
    } g_snap;
  }


  float vrRideChaseYaw(float wantYaw, float speedMs, float dt, bool reset) {
    ChaseYaw& Y = g_cy;
    double now = clockNow();
    bool gap = now - Y.at > 0.3;
    Y.at = now;

    if (reset || !Y.have || gap || !(dt > 0.0f)) {
      Y.have = true;
      Y.yaw = wantYaw;
      Y.rate = Y.ff = 0.0f;
      Y.prevWant = wantYaw;
      return Y.yaw;
    }

    dt = std::min(dt, 0.1f);
    // the travel's own turn rate, averaged over 1 s (fed forward: no lag in a long turn beyond the band, the steering's wiggles out)
    float wantRate = std::clamp(wrapPi(wantYaw - Y.prevWant) / dt, -3.0f, 3.0f);
    Y.prevWant = wantYaw;
    Y.ff += (wantRate - Y.ff) * (1.0f - std::exp(-dt / 1.0f));
    float err = wrapPi(wantYaw - Y.yaw);
    float band = g_chaseConf.yawBandDeg * D2R * (speedMs < 2.0f ? 1.5f : 1.0f);
    float e = std::fabs(err) > band ? err - (err > 0.0f ? band : -band) : 0.0f;
    // inside the band nothing is fed forward either (a steady line: the camera does not turn at all)
    float ff = std::fabs(err) > band ? Y.ff : 0.0f;
    // 04/12 e (d3d9.vrRideChaseYaw, row '3a pessoa: suavizar o giro'; the 1919 log: the camera at its 40 deg/s cap in most turns, 80
    // past 100 degrees off): 1 as before; 2 strong: 1.6x slower, the cap 0.7x, at most 90 deg/s2, the cap rising gradually from 1x at
    // 80 degrees off to 2x at 140 (no step); 3 most: 2.2x slower, the cap 0.5x, 50 deg/s2, 1x at 100 degrees to 2x at 160
    int32_t level = std::clamp(vrRideOptionEffective(VrRideOption::ChaseYaw), 1, 3);
    float slower = level == 1 ? 1.0f : level == 2 ? 1.6f : 2.2f;
    float w = 1.0f / (g_chaseConf.yawSeconds * slower);
    float offDeg = std::fabs(err) * R2D;
    float capGrow = level == 1 ? (offDeg > 100.0f ? 2.0f : 1.0f)
                  : level == 2 ? 1.0f + std::clamp((offDeg - 80.0f) / 60.0f, 0.0f, 1.0f)
                               : 1.0f + std::clamp((offDeg - 100.0f) / 60.0f, 0.0f, 1.0f);
    float most = g_chaseConf.yawMostDeg * (level == 1 ? 1.0f : level == 2 ? 0.7f : 0.5f) * D2R * capGrow;
    float accMost = (level == 1 ? 180.0f : level == 2 ? 90.0f : 50.0f) * D2R;   // deg/s2
    float acc = w * w * e + 2.0f * w * (ff - Y.rate);
    acc = std::clamp(acc, -accMost, accMost);
    Y.rate = std::clamp(Y.rate + acc * dt, -most, most);
    Y.yaw = wrapPi(Y.yaw + Y.rate * dt);
    return Y.yaw;
  }


  VrGameCameraPose vrRideSnapChase(const VrGameCameraPose& ideal, const VrVector3& seat, const VrVector3& carVelocity, float speedMs, float dt, bool reset) {
    const float u = VrGameUnitsPerMetre;
    Snap& S = g_snap;
    ChaseMeasure& M = g_cm;
    VrVector3 h = { ideal.forward.x, ideal.forward.y, 0.0f };
    h = unit(h, VrVector3 { 0.0f, 1.0f, 0.0f });
    // the new place: the chase's, moved ahead along the travel by up to 0.6 s (at most 40 % of its distance), so the ride drives away from it
    auto placeNew = [&] () {
      VrGameCameraPose p = ideal;
      VrVector3 back = { seat.x - ideal.position.x, seat.y - ideal.position.y, 0.0f };
      float backM = std::hypot(back.x, back.y) / u;
      VrVector3 v = { carVelocity.x, carVelocity.y, 0.0f };
      float vl = std::hypot(v.x, v.y);
      float lead = std::min(0.6f * vl / u, 0.4f * backM);

      if (vl > 1e-3f && vrDot(v * (1.0f / vl), h) > 0.5f)
        p.position = p.position + v * (lead * u / vl);

      return p;
    };

    double now = clockNow();
    bool gap = now - S.at > 0.3;
    S.at = now;

    if (reset || !S.have || gap) {
      S.have = true;
      S.pose = placeNew();
      S.since = 0.0f;
      S.blink = 0.0f;
      return S.pose;
    }

    S.since += dt;
    VrVector3 rel = { seat.x - S.pose.position.x, seat.y - S.pose.position.y, 0.0f };
    float dist = std::hypot(rel.x, rel.y) / u;
    VrVector3 sh = { S.pose.forward.x, S.pose.forward.y, 0.0f };
    sh = unit(sh, h);
    float side = std::fabs(wrapPi(std::atan2(rel.x, rel.y) - std::atan2(sh.x, sh.y))) * R2D;
    float turned = std::fabs(wrapPi(std::atan2(h.x, h.y) - std::atan2(sh.x, sh.y))) * R2D;
    float up = (seat.z - S.pose.position.z) / u;
    int why = 0;

    if (dist > g_chaseConf.snapDistanceM)
      why = 1;
    else if (dist > 3.0f && side > g_chaseConf.snapAngleDeg)
      why = 2;
    else if (turned > 75.0f && S.since > 0.6f)
      why = 3;
    else if (dist < 2.0f && S.since > 0.6f)
      why = 4;
    else if ((up > 4.0f || up < -15.0f) && S.since > 0.6f)
      why = 5;

    // never twice within 0.4 s but when the ride is far beyond the distance
    if (why && (S.since > 0.4f || dist > 2.0f * g_chaseConf.snapDistanceM)) {
      S.pose = placeNew();
      S.since = 0.0f;
      S.blink = 1.0f;
      M.snaps++;
      M.snappedNow = true;
      (why == 1 ? M.snapFar : why == 2 ? M.snapSide : why == 3 ? M.snapTurned : why == 4 ? M.snapNear : M.snapHeight)++;
    } else {
      M.still += dt;
    }

    // the blink: black at the jump, back in 0.2 s
    vrFsrSetBlink(S.blink);
    S.blink = std::max(0.0f, S.blink - dt / 0.2f);
    return S.pose;
  }


  void vrRideChaseVignette(const VrGameCameraPose& chase, float vehicleYaw, float dt, bool reset) {
    ChaseMeasure& M = g_cm;
    float yaw = std::atan2(chase.forward.x, chase.forward.y);
    int32_t mode = vrRideCameraMode();

    // 04/12 g: the vehicle's own turn rate (deg/s, 0.08 s average)
    {
      static float prevCarYaw = 0.0f;
      float r = !reset && M.have && dt > 0.0f ? std::fabs(wrapPi(vehicleYaw - prevCarYaw)) / std::min(dt, 0.1f) * R2D : 0.0f;
      prevCarYaw = vehicleYaw;
      M.carRateF += (std::min(r, 400.0f) - M.carRateF) * (dt > 0.0f ? 1.0f - std::exp(-std::min(dt, 0.1f) / 0.08f) : 1.0f);
    }

    if (reset || !M.have || !(dt > 0.0f)) {
      M.have = true;
      M.prevYaw = yaw;
      M.rateF = 0.0f;
      M.vig = 0.0f;
      M.snappedNow = false;
      M.sRateHave = false;
      g_snap.have = g_snap.have && !reset;
      return;
    }

    dt = std::min(dt, 0.1f);

    // 06/12 (the 052153 log: the tank's 30-degree stick steps in third person raised the tunnel to 0.27 for 1.7 s): the player's own turn of
    // the tank's view (vr_own_tank's right stick) is not a vehicle's turn: left out of the camera's and the vehicle's rates, a step as a jump
    {
      static double seen = 0.0;
      double sum = vrOwnTankViewTurns();
      float own = float(sum - seen);
      seen = sum;

      if (std::fabs(own) > 1e-5f && std::fabs(own) < 3.2f) {
        M.prevYaw = wrapPi(M.prevYaw + own);

        if (std::fabs(own) > 0.2f)
          g_chaseJumped = true;
      }
    }

    // 04/12 f: a step of the 'Por passos' camera is a jump, not a turn
    if (g_chaseJumped) {
      g_chaseJumped = false;
      M.snappedNow = true;
    }

    float rate = M.snappedNow ? 0.0f : std::fabs(wrapPi(yaw - M.prevYaw)) / dt * R2D;

    // 04/12 e: the turn's change (deg/s2), the abrupt starts and stops of a turn
    {
      float sr = M.snappedNow ? M.sRate : wrapPi(yaw - M.prevYaw) / dt * R2D;

      if (M.sRateHave) {
        float a = std::fabs(sr - M.sRate) / dt;
        M.accSq += a * a;
        M.accPeak = std::max(M.accPeak, a);
      }

      M.sRate = sr;
      M.sRateHave = true;
    }

    M.snappedNow = false;
    M.prevYaw = yaw;
    M.rateF += (rate - M.rateF) * (1.0f - std::exp(-dt / 0.08f));
    int32_t pct = std::clamp(vrRideOptionEffective(VrRideOption::ChaseVignette), 0, 100);

    if (pct > 0) {
      // 04/12 g (user: "the darkening does NOTHING"; 2044: most 0.51 at 70 %, on 1.8-3.8 s of 5): the camera's turn OR half the vehicle's
      // (the turn the eyes see without feeling it); never by the vehicle in 'Sem giro' (the world does not turn there)
      float drive = std::max(M.rateF, mode == 4 || mode == 6 ? 0.0f : 0.5f * M.carRateF);   // 08/12: mode 6 too (the picture turns by the camera)
      float want = float(pct) / 100.0f * std::clamp((drive - 8.0f) / 27.0f, 0.0f, 1.0f);
      M.vig += (want - M.vig) * (1.0f - std::exp(-dt / (want > M.vig ? 0.1f : 0.4f)));
      vrFsrSetVignette(M.vig);   // after the ride's own (vrWarthogEyeSmoothFrame, earlier in the frame): this one is used
      M.vigMost = std::max(M.vigMost, M.vig);
      M.vigOn += M.vig > 0.05f ? dt : 0.0f;
    }

    M.t += dt;
    M.n++;
    M.sq += rate * rate;
    M.peak = std::max(M.peak, rate);

    if (M.t >= 5.0f && M.n) {
      Logger::info(str::format("VR: Ride comfort: chase camera over ", M.t, " s: mode ", mode == 0 ? "as before (heading spring)" : mode == 1 ? "smooth (travel heading, band, 1 s)" : mode == 3 ? "BY STEPS"
        : mode == 4 ? "NO TURN (heading held in the world, place rigid on the car)" : mode == 5 ? "RIGID (on a pole behind the car)" : mode == 6 ? "RIGID SMOOTH (place on the car, heading held, spring past the dead zone)" : "REPOSITION",
        "; turn smoothing ", vrRideOptionEffective(VrRideOption::ChaseYaw), " (1 normal, 2 strong, 3 most)",
        "; the camera's yaw rate ", std::sqrt(M.sq / float(M.n)), " deg/s rms (peak ", M.peak, "), its change ", std::sqrt(M.accSq / float(M.n)), " deg/s2 rms (peak ",
        M.accPeak, ")", mode == 2 ? str::format("; still ", M.still / M.t * 100.0f, " % of the time, ",
        M.snaps, " repositions (", M.snapFar, " too far, ", M.snapSide, " off to the side, ", M.snapTurned, " turned away, ", M.snapNear, " too near, ", M.snapHeight, " height)") : std::string(),
        "; vignette by the camera's turn", mode == 4 || mode == 6 ? "" : " or half the vehicle's", " ", pct, " % (most ", M.vigMost, ", on ", M.vigOn, " s)"));
      M.t = M.sq = M.peak = M.vigMost = M.vigOn = M.still = M.accSq = M.accPeak = 0.0f;
      M.n = M.snaps = M.snapFar = M.snapSide = M.snapTurned = M.snapNear = M.snapHeight = 0;
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 04/12: the vehicle reprojection's note (see the header)
  void vrRideReprojectConfigure(bool on, float mostDeg, bool flip) {
    // 08/12 (menu0812): always off (vrRideOptionEffective returns 0); dxvk.conf's key only said in the log
    g_rpConf.on = false;
    g_rpConf.mostDeg = std::clamp(mostDeg, 1.0f, 30.0f);
    g_rpConf.flip = flip;
    Logger::info(str::format("VR: Ride comfort: reprojection FORCED OFF (08/12: the row 'Veiculo: compensar quadros repetidos' removed; d3d9.vrRideReproject ",
      on ? "on" : "off", " and vr_options.ini's RideReproject ignored), d3d9.vrRideReprojectMost ", g_rpConf.mostDeg,
      " deg, d3d9.vrRideReprojectFlip ", flip ? "ON (the other sign)" : "off"));
  }


  static bool g_cullInSeat = true;

  void vrRideCadenceConfigure(int32_t mode) {
    g_cadenceConf = std::clamp(mode, 0, 2);
    vrOpenXrCadenceMode(vrRideOptionEffective(VrRideOption::Cadence));
    Logger::info(str::format("VR: Ride comfort: d3d9.vrRideCadence ", g_cadenceConf, " (0 off, 1 in vehicle views, 2 always): new frames shown on an even grid of slots, ",
      "held one slot at most (the line 'VR: OpenXR: cadence lock' every 5 s)"));
  }

  void vrRideCullConfigure(bool fromEyesInSeat) {
    g_cullInSeat = fromEyesInSeat;
    Logger::info(str::format("VR: Ride comfort: d3d9.vrRideCullFromEyes ", fromEyesInSeat ? "on" : "off",
      " (in a vehicle seat the game's visibility pass always from the eyes' base, never switching back to the game's camera)"));
  }


  bool vrRideCullFromEyesInSeat() {
    return g_cullInSeat;
  }


  void vrRideReprojectFrame(bool vehicleView, const VrGameCameraPose& base, float dt, const char* who) {
    // 04/12 d: the cadence lock's mode (the menu's row wins once chosen), every frame
    {
      static int32_t cadSaid = -1;
      int32_t cad = std::clamp(vrRideOptionEffective(VrRideOption::Cadence), 0, 2);
      vrOpenXrCadenceMode(cad);

      if (cad != cadSaid) {
        cadSaid = cad;
        Logger::info(str::format("VR: Ride comfort: fixed cadence ", cad == 0 ? "OFF" : cad == 1 ? "in vehicle views" : "ALWAYS", " (", who, ")"));
      }
    }

    static bool have = false;
    static float prevYaw = 0.0f, rate = 0.0f, t = 0.0f, sq = 0.0f, peak = 0.0f;
    static uint32_t n = 0, jumps = 0, frames = 0;
    // 04/12 b (user on cdec: "the cars in third person still have delayed frames"; the sign not provable from the log): the row's
    // Off / On / Inverted, so he can A/B the sign on the same road (Inverted doubles the judder of a turn if On is right, and the reverse)
    int32_t mode = std::clamp(vrRideOptionEffective(VrRideOption::Reproject), 0, 2);
    bool on = mode != 0;
    bool flip = mode == 2;
    static int32_t modeSaid = -1;

    if (mode != modeSaid) {
      modeSaid = mode;
      Logger::info(str::format("VR: Ride comfort: reprojection ", mode == 0 ? "OFF" : mode == 1 ? "ON (the sign derived: a turn right submits the old frame turned left)"
        : "INVERTED (the other sign, the A/B test)", " (", who, ")"));
    }
    float fl = std::hypot(base.forward.x, base.forward.y);
    // (a nose near straight up or down: no heading to speak of)
    bool usable = vehicleView && on && fl > 0.7f * vrLength(base.forward) && dt > 0.0f && dt < 0.25f;

    if (!usable) {
      have = false;
      rate = 0.0f;
      // 04/12 e: a vehicle view still tells the backend so (the cadence lock), with the reprojection off or not usable
      vrOpenXrRideNote(vehicleView, false, 0.0f, 0.0f, flip, g_rpConf.mostDeg);
      return;
    }

    float yaw = std::atan2(base.forward.x, base.forward.y);

    if (!have) {
      have = true;
      rate = 0.0f;
    } else {
      float d = wrapPi(yaw - prevYaw);

      // a jump (a reposition, a load, a mode switch): no rate from it
      if (std::fabs(d) > 10.0f * D2R) {
        jumps++;
        rate = 0.0f;
      } else {
        rate += (std::clamp(d / dt, -3.0f, 3.0f) - rate) * (1.0f - std::exp(-dt / 0.05f));
      }
    }

    prevYaw = yaw;
    vrOpenXrRideNote(true, true, yaw, rate, flip, g_rpConf.mostDeg);
    t += dt;
    n++;
    frames++;
    sq += rate * rate;
    peak = std::max(peak, std::fabs(rate));

    if (t >= 5.0f) {
      Logger::info(str::format("VR: Ride comfort: reprojection ", flip ? "INVERTED" : "on", " (", who, "): over ", t, " s ", frames, " game frames noted, the camera's turn rate sent ",
        std::sqrt(sq / float(std::max(n, 1u))) * R2D, " deg/s rms (peak ", peak * R2D, "), ", jumps, " jumps over 10 degrees left out; the backend's line "
        "'VR: OpenXR: vehicle reprojection' gives the slots turned"));
      t = sq = peak = 0.0f;
      n = frames = jumps = 0;
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 2. The horizon lock
  namespace {
    struct Horizon {
      bool        have = false;
      double      lastAt = -10.0;
      const char* who = "";
      bool        air = false;
      float       pitch = 0.0f, roll = 0.0f;      // filtered, radians
      // the measure
      float       t = 0.0f;
      uint32_t    n = 0, snaps = 0;
      float       vpSum = 0.0f, vpPeak = 0.0f, vrSum = 0.0f, vrPeak = 0.0f, spPeak = 0.0f, srPeak = 0.0f, spSum = 0.0f, srSum = 0.0f;
      int32_t     levelSaid = -2;
    } g_hz;
  }


  void vrRideHorizon(VrGameCameraPose& eyes, const VrVector3& vehicleForward, const VrVector3& vehicleUp, bool air, int32_t legacyLevel, float dt, const char* who) {
    Horizon& H = g_hz;

    // 04/12 c (user on 144f: "in MY planes, turning, the HEAD rotates and LEAVES the body"; proven in 144f: vr_options.ini held
    // RideHorizonAir=100, the lines 'horizon over 5 s (aircraft cockpit, aircraft; 100 % level)' show rolls of 35-180 degrees with 0
    // applied to the view: the eyes kept level while the P-51's cockpit, the seated pilot and the arms from his shoulders turn with the
    // aircraft, so the head left the body in every bank; the same in New Vegas Drivables aircraft ('vehicle seat, aircraft')): never in an
    // aircraft. Its view stays as the aircraft gives it (our cockpits: turned with it; a Drivables aircraft: d3d9.vrDrivablesAirTilt)
    if (air) {
      static bool said = false;

      if (!said) {
        said = true;
        int32_t asked = vrRideOptionEffective(VrRideOption::HorizonAir);
        Logger::info(str::format("VR: Ride comfort: horizon: NOT applied in aircraft (", who, "; the setting asks ", asked,
          " %, ignored): the pilot's body, arms and cockpit turn with the aircraft, a level view takes the head off the body"));
      }

      H.have = false;
      return;
    }

    int32_t level = legacyLevel >= 0 ? legacyLevel : vrRideOptionEffective(air ? VrRideOption::HorizonAir : VrRideOption::HorizonGround);
    level = std::clamp(level, 0, 100);
    float tau = air ? g_conf.filterAir : g_conf.filterGround;

    VrVector3 f = unit(vehicleForward, VrVector3 { 0.0f, 1.0f, 0.0f });
    VrVector3 up = unit(vehicleUp, VrVector3 { 0.0f, 0.0f, 1.0f });
    VrVector3 h = { f.x, f.y, 0.0f };

    // nose straight up or down: the heading from the up axis (as the helicopters' chase)
    if (std::hypot(h.x, h.y) < 0.2f)
      h = { up.x * (f.z > 0.0f ? -1.0f : 1.0f), up.y * (f.z > 0.0f ? -1.0f : 1.0f), 0.0f };

    h = unit(h, VrVector3 { 0.0f, 1.0f, 0.0f });
    float pitch = std::asin(std::clamp(f.z, -1.0f, 1.0f));
    VrVector3 r0 = { h.y, -h.x, 0.0f };
    VrVector3 u0 = cross(r0, f);
    VrVector3 right = cross(f, up);
    float roll = std::atan2(vrDot(right, u0), vrDot(right, r0));
    double now = clockNow();

    if (!H.have || now - H.lastAt > 0.5 || std::strcmp(H.who, who) != 0 || H.air != air) {
      H.have = true;
      H.who = who;
      H.air = air;
      H.pitch = pitch;
      H.roll = roll;
    } else if (tau > 0.0f && dt > 0.0f) {
      if (std::fabs(pitch - H.pitch) > 60.0f * D2R || std::fabs(wrapPi(roll - H.roll)) > 60.0f * D2R)
        H.snaps++, H.pitch = pitch, H.roll = roll;

      float k = 1.0f - std::exp(-std::min(dt, 0.1f) / tau);
      H.pitch += (pitch - H.pitch) * k;
      H.roll = wrapPi(H.roll + wrapPi(roll - H.roll) * k);
    } else {
      H.pitch = pitch;
      H.roll = roll;
    }

    H.lastAt = now;

    if (level != H.levelSaid) {
      H.levelSaid = level;
      Logger::info(str::format("VR: Ride comfort: horizon (", who, air ? ", aircraft" : ", ground", "): ", level, " % level",
        legacyLevel >= 0 ? " (the old d3d9.vrDrivablesTilt / AirTilt key)" : "", ", the vehicle's pitch and roll filtered over ", tau, " s",
        level == 0 && tau <= 0.0f ? " (the view as the vehicle gives it: nothing changed)" : ""));
    }

    float keep = 1.0f - float(level) / 100.0f;
    float shownPitch = pitch, shownRoll = roll;

    if (!(level == 0 && tau <= 0.0f)) {
      shownPitch = H.pitch * keep;
      shownRoll = H.roll * keep;
      // the heading the eyes already have (the vehicle's, or the Warthog / own car's steady yaw)
      VrVector3 ef = { eyes.forward.x, eyes.forward.y, 0.0f };

      if (std::hypot(ef.x, ef.y) < 0.2f)
        ef = h;

      ef = unit(ef, h);
      float yaw = std::atan2(ef.x, ef.y);
      float cp = std::cos(shownPitch);
      VrVector3 fw = { std::sin(yaw) * cp, std::cos(yaw) * cp, std::sin(shownPitch) };
      VrVector3 rl = { std::cos(yaw), -std::sin(yaw), 0.0f };
      VrVector3 ul = cross(rl, fw);
      VrVector3 rr = rl * std::cos(shownRoll) + ul * std::sin(shownRoll);
      eyes.forward = fw;
      eyes.right = rr;
      eyes.up = cross(rr, fw);
    }

    // the measure
    H.t += dt;
    H.n++;
    H.vpSum += std::fabs(pitch) * R2D;
    H.vpPeak = std::max(H.vpPeak, std::fabs(pitch) * R2D);
    H.vrSum += std::fabs(roll) * R2D;
    H.vrPeak = std::max(H.vrPeak, std::fabs(roll) * R2D);
    H.spSum += std::fabs(shownPitch) * R2D;
    H.spPeak = std::max(H.spPeak, std::fabs(shownPitch) * R2D);
    H.srSum += std::fabs(shownRoll) * R2D;
    H.srPeak = std::max(H.srPeak, std::fabs(shownRoll) * R2D);

    if (H.t >= 5.0f && H.n) {
      float k = 1.0f / float(H.n);
      Logger::info(str::format("VR: Ride comfort: horizon over ", H.t, " s (", who, air ? ", aircraft" : ", ground", "; ", level, " % level, filter ", tau,
        " s): the vehicle's pitch ", H.vpSum * k, " deg average (peak ", H.vpPeak, "), roll ", H.vrSum * k, " (peak ", H.vrPeak, "); APPLIED to the view: pitch ",
        H.spSum * k, " (peak ", H.spPeak, "), roll ", H.srSum * k, " (peak ", H.srPeak, "); ", H.snaps, " snaps over 60 degrees so far"));
      H.t = 0.0f;
      H.n = 0;
      H.vpSum = H.vpPeak = H.vrSum = H.vrPeak = H.spSum = H.spPeak = H.srSum = H.srPeak = 0.0f;
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 3. The rest frame
  void vrRideRestFrame(bool vehicleThird, const char* who) {
    static bool shown = false;
    static double saidAt = 0.0;
    static uint64_t drawnAt = 0;
    static bool fsrOffSaid = false;
    int32_t pct = std::clamp(vrRideOptionEffective(VrRideOption::RestFrame), 0, 100);
    bool want = vehicleThird && pct > 0;

    if (!want) {
      if (shown)
        Logger::info(str::format("VR: Ride comfort: rest frame hidden (", vehicleThird ? "set to 0 %" : "out of the vehicle's third person", ")"));

      shown = false;
      return;
    }

    vrFsrSetRestFrame(float(pct) / 100.0f);
    double now = clockNow();

    if (!shown) {
      shown = true;
      saidAt = now;
      drawnAt = vrFsrRestFrameDrawn();
      Logger::info(str::format("VR: Ride comfort: rest frame SHOWN (", who, "; opacity ", pct, " %; 70 x 56 degrees, 1.5 m away, locked to the head)",
        vrFsrActive() ? "" : " - BUT FSR 1 is off (d3d9.vrFsr): its last pass draws it, so it is NOT drawn"));

      if (!vrFsrActive() && !fsrOffSaid) {
        fsrOffSaid = true;
        Logger::warn("VR: Ride comfort: the rest frame needs FSR 1's final pass (d3d9.vrFsr True)");
      }
    } else if (now - saidAt >= 10.0) {
      uint64_t drawn = vrFsrRestFrameDrawn();
      Logger::info(str::format("VR: Ride comfort: rest frame shown (", who, ", ", pct, " %): drawn in ", drawn - drawnAt, " eye passes in the last ", now - saidAt, " s"));
      drawnAt = drawn;
      saidAt = now;
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 4. The vehicle performance mode
  namespace {
    // The game's INI setting objects (the value at +4, "name:section" at +8; checked by name before use) and BSFadeNode's fade-out
    // multipliers (TES::InitFadeOutMultipliers 0x004506B0 copies the three LOD settings into it at start and the options menu's sliders
    // again; BSFadeNode::OnVisible reads it every frame: index 0, 1, 4, 5, 8, 10 objects, 2 items, 3 actors)
    constexpr uintptr_t GrassStartFade   = 0x011CA450;   // fGrassStartFadeDistance (TESTerrainLODManager::UpdateGrass reads it each update)
    constexpr uintptr_t LodObjects       = 0x011C3D78;   // fLODFadeOutMultObjects
    constexpr uintptr_t LodItems         = 0x011C3D0C;   // fLODFadeOutMultItems
    constexpr uintptr_t WaterReflections = 0x011C7B6C;   // bUseWaterReflections (the console's ToggleWaterSystem reflect flips it live)
    constexpr uintptr_t FadeTable        = 0x011AD7B8;   // float[11]
    constexpr uint32_t  ObjectSlots[]    = { 0, 1, 4, 5, 8, 10 };
    constexpr uint32_t  ItemSlot         = 2;

    constexpr float GrassFactor[4] = { 1.0f, 0.6f, 0.4f, 0.25f };
    constexpr float LodFactor[4]   = { 1.0f, 0.75f, 0.6f, 0.45f };
    const char* const LevelNames[4] = { "off", "light", "medium", "strong" };

    bool namedSetting(uintptr_t at, const char* name) {
      if (!VrGameMemory::readable(at, 12))
        return false;

      const char* text = *reinterpret_cast<const char* const*>(at + 8);
      size_t n = std::strlen(name);

      if (!text || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(text), n + 1))
        return false;

      return !std::strncmp(text, name, n) && (text[n] == ':' || text[n] == 0);
    }

    float& settingFloat(uintptr_t at) { return *reinterpret_cast<float*>(at + 4); }
    uint8_t& settingByte(uintptr_t at) { return *reinterpret_cast<uint8_t*>(at + 4); }
    float* fadeTable() { return reinterpret_cast<float*>(FadeTable); }

    struct Perf {
      bool     checked = false, grassOk = false, lodOk = false, waterOk = false;
      bool     active = false;
      int32_t  level = 0;
      float    grassBase = 0.0f, grassSet = 0.0f;
      float    lodBase[11] = { }, lodSet[11] = { };
      uint8_t  waterBase = 1;
      bool     waterTaken = false;
      float    inFor = 0.0f, outFor = 0.0f;
      // the window (every 5 s in a vehicle) and the last one before a switch
      float    t = 0.0f, dtSum = 0.0f, dtPeak = 0.0f;
      uint32_t n = 0;
      uint64_t fresh0 = 0, repeat0 = 0;
      bool     windowHave = false;
      std::string last;
    } g_perf;

    void perfCheck() {
      Perf& P = g_perf;

      if (P.checked)
        return;

      P.checked = true;
      P.grassOk = namedSetting(GrassStartFade, "fGrassStartFadeDistance");
      P.waterOk = namedSetting(WaterReflections, "bUseWaterReflections");
      bool objects = namedSetting(LodObjects, "fLODFadeOutMultObjects"), items = namedSetting(LodItems, "fLODFadeOutMultItems");
      bool table = VrGameMemory::readable(FadeTable, 11 * sizeof(float));
      // the table must hold the settings' values (else it is not the table the code above reads)
      P.lodOk = objects && items && table && std::fabs(fadeTable()[0] - settingFloat(LodObjects)) < 0.01f
             && std::fabs(fadeTable()[2] - settingFloat(LodItems)) < 0.01f && fadeTable()[0] > 0.0f;
      Logger::info(str::format("VR: Vehicle perf: the game's settings found: grass fade ", P.grassOk ? str::format(settingFloat(GrassStartFade), " units") : std::string("NOT FOUND"),
        "; LOD fade multipliers ", P.lodOk ? str::format("objects ", fadeTable()[0], ", items ", fadeTable()[2], ", actors ", fadeTable()[3], " (untouched)")
          : str::format("NOT USED (names ", objects ? "ok" : "wrong", "/", items ? "ok" : "wrong", ", table ", table ? str::format(fadeTable()[0], " ", fadeTable()[2]) : std::string("unreadable"),
            " against the settings ", objects ? settingFloat(LodObjects) : -1.0f, " ", items ? settingFloat(LodItems) : -1.0f, ")"),
        "; water reflections ", P.waterOk ? (settingByte(WaterReflections) ? "on" : "off") : "NOT FOUND"));
    }

    std::string perfWindow(const char* what) {
      Perf& P = g_perf;
      uint64_t fresh = 0, repeat = 0;
      vrOpenXrSlotTotals(fresh, repeat);
      uint64_t df = fresh - P.fresh0, dr = repeat - P.repeat0;
      float ms = P.n ? P.dtSum / float(P.n) * 1000.0f : 0.0f;
      std::string slots = df + dr ? str::format("headset slots: new frame ", df, ", last frame again ", dr, " (", 100.0 * double(dr) / double(df + dr), " % repeats)")
                                  : std::string("headset slots: not counted (not the OpenXR backend)");
      return str::format(what, " ", P.t, " s: ", P.n, " game frames, ", ms, " ms a frame (", ms > 0.0f ? 1000.0f / ms : 0.0f, " fps), longest ", P.dtPeak * 1000.0f, " ms; ", slots);
    }

    void perfWindowReset() {
      Perf& P = g_perf;
      P.t = P.dtSum = P.dtPeak = 0.0f;
      P.n = 0;
      vrOpenXrSlotTotals(P.fresh0, P.repeat0);
      P.windowHave = true;
    }

    // 05/12: the settings go through the one owner of the game's settings (vr_game_settings.cpp), so the MODWVR game profile and this
    // mode stack (the profile's value, then this mode's factor) and neither puts back the other's values. The base, the put-back only
    // of what still holds what was written, and the water at level 3 only: as this mode did since 03/12
    void perfApply(int32_t level, const char* who) {
      Perf& P = g_perf;
      perfCheck();
      level = std::clamp(level, 1, 3);

      if (P.grassOk)
        vrGameSettingsAskFactor(VrGameSettingsOwner::VehiclePerf, VrGameSetting::GrassFade, GrassFactor[level]);

      if (P.lodOk) {
        vrGameSettingsAskFactor(VrGameSettingsOwner::VehiclePerf, VrGameSetting::FadeObjects, LodFactor[level]);
        vrGameSettingsAskFactor(VrGameSettingsOwner::VehiclePerf, VrGameSetting::FadeItems, LodFactor[level]);
      }

      if (P.waterOk && level >= 3)
        vrGameSettingsAskValue(VrGameSettingsOwner::VehiclePerf, VrGameSetting::WaterReflections, 0.0f);

      std::string what = vrGameSettingsCommit("the vehicle performance mode");
      P.active = true;
      P.level = level;
      Logger::info(str::format("VR: Vehicle perf: ON, ", LevelNames[level], " (", who, "): ", what.empty() ? std::string("nothing found to change") : what,
        "; BEFORE: ", P.windowHave && P.n ? perfWindow("the last") : std::string("(no window yet)")));
      perfWindowReset();
    }

    void perfRestore(const char* why) {
      Perf& P = g_perf;

      if (!P.active)
        return;

      vrGameSettingsDropAll(VrGameSettingsOwner::VehiclePerf);
      std::string what = vrGameSettingsCommit("the vehicle performance mode, off");
      P.active = false;
      Logger::info(str::format("VR: Vehicle perf: OFF (", why, "), put back: ", what.empty() ? std::string("nothing (held by the MODWVR game profile or changed by the game)") : what,
        "; WITH IT: ", P.n ? perfWindow("the last") : std::string("(no frames)")));
      perfWindowReset();
    }
  }


  int32_t vrOptionsAircraftReach();   // vr_options_menu.cpp (06/12 round 19)
  double vrStatsGpuIdleRecent();       // vr_stats.cpp
  int32_t vrOpenXrSswDepth();          // vr_openxr_backend.cpp
  bool vrAircraftPiloting();           // vr_aircraft.cpp

  namespace {
    // 06/12 round 19 (perf-0512): the aircraft's object reach beyond 'strong' (the objects' / items' fade multipliers' factor)
    constexpr float AirReachFactor[3] = { 0.45f, 0.37f, 0.30f };   // x the game's 15: 6.75 (strong), ~5.5, ~4.5
    int32_t g_airStep = 0;
    float   g_airFullFor = 0.0f, g_airRoomFor = 0.0f, g_airHold = 0.0f;
    double  g_airSeconds[3] = { };

    uint32_t g_airReachChanges = 0;   // 06/12 round 22 (perf-0512): 'VR: Stats world' air_reach_changes

    void airReachSet(int32_t step, const char* why, double idle, int32_t depth) {
      if (step == g_airStep)
        return;

      int32_t was = g_airStep;
      g_airStep = step;
      g_airReachChanges++;
      vrGameSettingsAskFactor(VrGameSettingsOwner::VehiclePerf, VrGameSetting::FadeObjects, AirReachFactor[step]);
      vrGameSettingsAskFactor(VrGameSettingsOwner::VehiclePerf, VrGameSetting::FadeItems, AirReachFactor[step]);
      std::string what = vrGameSettingsCommit("the aircraft reach", true);
      Logger::info(str::format("VR: Vehicle perf: aircraft reach step ", was, " -> ", step, " (objects' fade x", AirReachFactor[step], " of the game's, ~",
        15.0f * AirReachFactor[step], " of 15): ", why, " (GPU idle ", idle < 0.0 ? std::string("?") : str::format(int(idle + 0.5), " %"), ", SSW depth ", depth, ")"));
    }

    // piloting with the mode at 'strong': Automatico steps by the GPU's idle % and VD's SSW depth; Forte step 0; Muito forte step 2
    void airReachFrame(bool eligible, float dt) {
      int32_t mode = std::clamp(vrOptionsAircraftReach(), 0, 2);

      if (!eligible) {
        if (g_airStep != 0)
          airReachSet(0, "out of the aircraft (or the mode not at 'strong')", -1.0, 0);

        g_airFullFor = g_airRoomFor = g_airHold = 0.0f;
        return;
      }

      g_airSeconds[g_airStep] += dt;
      double idle = vrStatsGpuIdleRecent();
      int32_t depth = vrOpenXrSswDepth();

      if (mode == 1) {
        airReachSet(0, "the menu: Forte", idle, depth);
        return;
      }

      if (mode == 2) {
        airReachSet(2, "the menu: Muito forte", idle, depth);
        return;
      }

      const bool full = (idle >= 0.0 && idle < 5.0) || depth == 2;
      const bool room = idle > 15.0 && depth != 2;
      g_airFullFor = full ? g_airFullFor + dt : 0.0f;
      g_airRoomFor = room ? g_airRoomFor + dt : 0.0f;
      g_airHold = std::max(0.0f, g_airHold - dt);

      if (g_airHold <= 0.0f && g_airFullFor >= 3.0f && g_airStep < 2) {
        airReachSet(g_airStep + 1, "the GPU full for 3 s", idle, depth);
        g_airFullFor = 0.0f;
        g_airHold = 3.0f;
      } else if (g_airHold <= 0.0f && g_airRoomFor >= 10.0f && g_airStep > 0) {
        airReachSet(g_airStep - 1, "headroom for 10 s", idle, depth);
        g_airRoomFor = 0.0f;
        g_airHold = 3.0f;
      }
    }
  }


  void vrRideAirReachTake(int32_t& step, double seconds[3]) {
    step = g_airStep;

    for (uint32_t i = 0; i < 3; i++) {
      seconds[i] = g_airSeconds[i];
      g_airSeconds[i] = 0.0;
    }
  }


  void vrNvseRunOnMainLoop(std::function<void()> job, const char* what);   // vr_nvse.cpp (06/12 round 20)

  namespace {
    // 06/12 round 20 (perf-0512): one more row of cells queued ahead of the game's own while piloting (d3d9.vrCellReadAhead)
    constexpr uintptr_t TesSingleton   = 0x011DEA10;   // TES*
    constexpr uintptr_t ExteriorLoader = 0x011C9618;   // ExteriorCellLoader*
    constexpr uintptr_t QueueCellLoad  = 0x005283C0;   // ExteriorCellLoader::QueueCellLoad (this, world, x, y), ret 0xC
    constexpr uintptr_t GridsToLoad    = 0x011C63CC;   // uGridsToLoad:General (the value at +4)
    constexpr uintptr_t PlayerRef      = 0x011DEA3C;
    bool     g_readAheadOn = false;
    bool     g_cellKnown = false;
    int32_t  g_cellX = 0, g_cellY = 0;
    std::atomic<uint32_t> g_readAheadQueued { 0 };
    uint32_t g_readAheadLogs = 0;

    template<typename T>
    bool rdAt(uintptr_t at, T& value) {
      if (!at || !VrGameMemory::readable(at, sizeof(T)))
        return false;

      std::memcpy(&value, reinterpret_cast<const void*>(at), sizeof(T));
      return true;
    }

    void readAheadFrame(bool piloting) {
      uintptr_t player = 0, cell = 0;
      float pos[3] = { };
      uint8_t cellFlags = 0;

      if (!g_readAheadOn || !piloting || !rdAt(PlayerRef, player) || !player || !rdAt(player + 0x30, pos) || !rdAt(player + 0x40, cell) || !cell
       || !rdAt(cell + 0x24, cellFlags) || (cellFlags & 1)) {
        g_cellKnown = false;
        return;
      }

      int32_t cx = int32_t(std::floor(pos[0] / 4096.0f)), cy = int32_t(std::floor(pos[1] / 4096.0f));

      if (!g_cellKnown) {
        g_cellKnown = true;
        g_cellX = cx;
        g_cellY = cy;
        return;
      }

      if (cx == g_cellX && cy == g_cellY)
        return;

      int32_t dx = cx > g_cellX ? 1 : cx < g_cellX ? -1 : 0, dy = cy > g_cellY ? 1 : cy < g_cellY ? -1 : 0;
      g_cellX = cx;
      g_cellY = cy;

      vrNvseRunOnMainLoop([cx, cy, dx, dy] {
        uintptr_t tes = 0, loader = 0, world = 0;
        uint32_t grids = 0;

        if (!rdAt(TesSingleton, tes) || !tes || !rdAt(ExteriorLoader, loader) || !loader || !rdAt(tes + 0x88, world) || !world || !rdAt(GridsToLoad + 4, grids)
         || grids < 3 || grids > 11)
          return;

        using QueueFn = void (__fastcall*)(void* loader, void* unused, void* world, int32_t x, int32_t y);
        int32_t half = int32_t(grids >> 1), ahead = half + 2, n = 0;

        for (int32_t j = -half; j <= half; j++) {
          if (dx) {
            reinterpret_cast<QueueFn>(QueueCellLoad)(reinterpret_cast<void*>(loader), nullptr, reinterpret_cast<void*>(world), cx + dx * ahead, cy + j);
            n++;
          }

          if (dy) {
            reinterpret_cast<QueueFn>(QueueCellLoad)(reinterpret_cast<void*>(loader), nullptr, reinterpret_cast<void*>(world), cx + j, cy + dy * ahead);
            n++;
          }
        }

        g_readAheadQueued += uint32_t(n);

        if (g_readAheadLogs++ < 12)
          Logger::info(str::format("VR: Cell read-ahead: the player's cell ", cx, ",", cy, " (moving ", dx, ",", dy, "): ", n, " cells ", ahead,
            " rows ahead queued with the game's ExteriorCellLoader::QueueCellLoad (d3d9.vrCellReadAhead; the game queues ", half + 1, " ahead)"));
      }, "the cell read-ahead (d3d9.vrCellReadAhead)");
    }
  }


  uint32_t vrRideReadAheadTake() {
    return g_readAheadQueued.exchange(0);
  }


  void vrSetCellReadAhead(bool on) {
    g_readAheadOn = on;
    Logger::info(str::format("VR: Cell read-ahead: ", on ? "ON" : "off", " (d3d9.vrCellReadAhead): piloting one of our aircraft in an exterior, the row two past "
      "the loaded grid queued too at each change of the player's cell (the game queues the next row only); 'VR: Stats world' read_ahead_queued"));
  }


  // 06/12 round 21 (perf-0512): the game's loading settings as its own Setting objects hold them (the value at +4, 'name:section' at +8, the
  // name checked; '?' when it does not match): which INI won. Addresses found by name in the 24/10 memory dump (fnv-re\FalloutNV.mem).
  void vrLogLoadingSettings(const char* when) {
    struct Key { uintptr_t at; const char* name; };
    static const Key Keys[] = {
      { 0x011C9670, "bBackgroundCellLoads" },          { 0x011DECAC, "bUseBackgroundFileLoader" },
      { 0x011D5A24, "bLoadBackgroundFaceGen" },        { 0x011C3D1C, "bUseMultiThreadedTrees" },
      { 0x011E05EC, "bBackgroundLoadLipFiles" },       { 0x011D5A10, "bUseMultiThreadedFaceGen" },
      { 0x01202DA8, "iPostProcessMilliseconds" },      { 0x01202DB4, "iPostProcessMillisecondsLoadingQueuedPriority" },
      { 0x011C3C10, "bSelectivePurgeUnusedOnFastTravel" }, { 0x011C3D40, "bPreemptivelyUnloadCells" },
      { 0x011C63CC, "uGridsToLoad" },                  { 0x011C3C90, "uExterior Cell Buffer" },
      { 0x011C3E38, "uInterior Cell Buffer" },         { 0x0126FAD4, "iPreloadSizeLimit" },
      { 0x011DECBC, "bUseThreadedTempEffects" },       { 0x011D77CC, "bBackgroundPathing" } };
    std::string line;

    for (const Key& k : Keys) {
      uintptr_t name = 0;
      uint32_t value = 0;
      size_t n = std::strlen(k.name);
      std::string shown = "?";

      if (rdAt(k.at + 8, name) && name && VrGameMemory::readable(name, n + 1) && rdAt(k.at + 4, value)
       && !std::memcmp(reinterpret_cast<const void*>(name), k.name, n) && reinterpret_cast<const char*>(name)[n] == ':')
        shown = k.name[0] == 'b' ? std::to_string(value & 0xFF) : k.name[0] == 'i' ? std::to_string(int32_t(value)) : std::to_string(value);

      std::string key = k.name;
      std::replace(key.begin(), key.end(), ' ', '_');
      line += " " + key + "=" + shown;
    }

    Logger::info(str::format("VR: Game settings: loading: at=", when, line));
  }


  uint32_t vrRideAirReachChangesTake() {
    uint32_t n = g_airReachChanges;
    g_airReachChanges = 0;
    return n;
  }


  // 06/12 round 22 (perf-0512): piloting our aircraft (or riding the other player's), the visibility pass always from the eyes' base
  namespace {
    bool g_airCullFromEyes = true;
  }

  void vrSetAirCullFromEyes(bool on) {
    g_airCullFromEyes = on;
    Logger::info(str::format("VR: Culling: d3d9.vrAirCullFromEyes ", on ? "on" : "off", on
      ? " (piloting our aircraft or riding the other player's, the game's visibility pass always from the eyes' base, no switching back to the game's camera)"
      : " (piloting, the visibility pass switches between the eyes' base and the game's camera at 10/5 degrees, as before 06/12)"));
  }

  bool vrRideAirCullFromEyes() {
    return g_airCullFromEyes;
  }


  // 06/12 round 22 (perf-0512): the player's cell wait. PlayerCharacter::Update (0x0093E860), when the player's cell changes and the
  // ModelLoader still has files queued for it (ModelLoader::IsFileQueuedForCell), calls IOManager::LoadQueuedPriority(0) at 0x00943964,
  // which loops Sleep(50) + UpdateQueue until the urgent loads are done (fnv-decomp staging/blk_00920000_od.cpp:7572 and
  // blk_00c20000_od_ob1_variant.cpp 0x00C3DFA0): the 50-170 ms stops of the fast flights. Every call timed ('VR: Stats world' cell_waits ...).
  // d3d9.vrAirCellWaitSkip (False): piloting one of our aircraft more than d3d9.vrAirCellWaitSkipM over the land under the player, the wait
  // not made: the cell's files stay queued and arrive through the game's own per-frame queue, as every other cell of the grid does.
  namespace {
    constexpr uintptr_t PlayerCellWaitSite   = 0x00943964;   // call IOManager::LoadQueuedPriority (ecx = IOManager, push 0)
    constexpr uintptr_t LoadQueuedPriorityFn = 0x00C3DFA0;
    constexpr uintptr_t GetLandHeightAt      = 0x004572E0;   // TES::GetLandHeightAt (thiscall TES; point, &height), as vr_body.cpp
    bool     g_cellWaitTried = false, g_cellWaitHooked = false;
    bool     g_cellWaitSkip = false;
    float    g_cellWaitSkipM = 100.0f;
    std::atomic<uint32_t> g_cellWaits { 0 }, g_cellWaitSkips { 0 };
    std::atomic<uint32_t> g_cellWaitUs { 0 }, g_cellWaitMostUs { 0 };   // microseconds (32-bit atomics: no libatomic on i686)
    uint32_t g_cellWaitLogs = 0;

    bool overLand(float& metres) {
      static const uint8_t Prologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D, 0xF0 };
      static const bool callable = VrGameMemory::matches(GetLandHeightAt, Prologue, sizeof(Prologue));
      uintptr_t tes = 0, player = 0;
      float pos[3] = { };

      if (!callable || !rdAt(TesSingleton, tes) || !tes || !rdAt(PlayerRef, player) || !player || !rdAt(player + 0x30, pos))
        return false;

      VrVector3 at { pos[0], pos[1], pos[2] };
      float land = 0.0f;
      bool has = (reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*, const VrVector3*, float*)>(GetLandHeightAt)(tes, nullptr, &at, &land) & 0xFF) != 0;

      if (!has || !std::isfinite(land))
        return false;

      metres = (pos[2] - land) / VrGameUnitsPerMetre;
      return true;
    }

    void __fastcall playerCellWaitHook(void* io, void* unused, int32_t priority) {
      bool piloting = vrAircraftPiloting();
      float over = -1.0f;
      bool known = piloting && overLand(over);

      if (g_cellWaitSkip && known && over > g_cellWaitSkipM) {
        g_cellWaitSkips++;

        if (g_cellWaitLogs++ < 30)
          Logger::info(str::format("VR: Cell wait: SKIPPED piloting ", int(over), " m over the land (d3d9.vrAirCellWaitSkip, over ", int(g_cellWaitSkipM),
            " m): the player's new cell's files left to the game's own queue (", g_cellWaitSkips.load(), " skipped so far)"));
        return;
      }

      auto t0 = std::chrono::steady_clock::now();
      reinterpret_cast<void (__fastcall*)(void*, void*, int32_t)>(LoadQueuedPriorityFn)(io, nullptr, priority);
      uint32_t us = uint32_t(std::min(4.0e9, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count()));
      g_cellWaits++;
      g_cellWaitUs += us;
      uint32_t most = g_cellWaitMostUs.load();

      while (us > most && !g_cellWaitMostUs.compare_exchange_weak(most, us)) { }

      if (us > 20000 && g_cellWaitLogs++ < 30)
        Logger::info(str::format("VR: Cell wait: the game waited ", double(us) / 1000.0, " ms for the player's new cell's files (IOManager::LoadQueuedPriority, ",
          "Sleep(50) steps)", piloting ? (known ? str::format("; piloting, ", int(over), " m over the land") : std::string("; piloting, the land not known")) : std::string(""),
          g_cellWaitSkip ? "" : " (d3d9.vrAirCellWaitSkip off)"));
    }

    void cellWaitInstall() {
      if (g_cellWaitTried)
        return;

      g_cellWaitTried = true;
      g_cellWaitHooked = VrGameMemory::redirectCall(PlayerCellWaitSite, LoadQueuedPriorityFn, reinterpret_cast<const void*>(&playerCellWaitHook));
      Logger::info(g_cellWaitHooked
        ? "VR: Cell wait: PlayerCharacter::Update's wait for the player's new cell (0x00943964 -> IOManager::LoadQueuedPriority) timed ('VR: Stats world' cell_waits)"
        : "VR: Cell wait: the call 0x00943964 is not the game's LoadQueuedPriority call (another plugin's?): not timed, never skipped");
    }
  }

  void vrSetAirCellWait(bool skip, float metres) {
    g_cellWaitSkip = skip;
    g_cellWaitSkipM = std::clamp(metres, 20.0f, 2000.0f);
    Logger::info(str::format("VR: Cell wait: d3d9.vrAirCellWaitSkip ", skip ? "ON" : "off", ", d3d9.vrAirCellWaitSkipM ", g_cellWaitSkipM,
      " (piloting our aircraft that high over the land, the game's 50-170 ms wait for the player's new cell's files not made)"));
  }

  void vrRideCellWaitTake(uint32_t& waits, double& ms, double& most, uint32_t& skipped) {
    waits   = g_cellWaits.exchange(0);
    ms      = double(g_cellWaitUs.exchange(0)) / 1000.0;
    most    = double(g_cellWaitMostUs.exchange(0)) / 1000.0;
    skipped = g_cellWaitSkips.exchange(0);
  }


  void vrRidePerfFrame(bool inGame, bool inVehicle, const char* who, float dt) {
    // 06/12 round 21 (perf-0512): the game's loading settings once in the game (after the INIs, scripts and our profiles)
    static bool s_loadingLogged = false;

    if (inGame && !s_loadingLogged) {
      s_loadingLogged = true;
      vrLogLoadingSettings("game");
    }

    // 06/12 round 22 (perf-0512): the player's cell wait timed from the first in-game frame (the game's thread)
    if (inGame)
      cellWaitInstall();

    Perf& P = g_perf;
    int32_t level = std::clamp(vrRideOptionEffective(VrRideOption::Perf), 0, 3);

    if (inVehicle && inGame) {
      P.inFor += dt;
      P.outFor = 0.0f;
    } else {
      P.inFor = 0.0f;
      P.outFor += dt;
    }

    // menus, the Pip-Boy, loads: put back at once (the game's options menu writes its INI from these objects)
    if (P.active && (!inGame || P.outFor > 1.5f || level == 0 || level != P.level))
      perfRestore(!inGame ? "a menu, the Pip-Boy or a load" : level == 0 ? "set off" : level != P.level ? "the level changed" : "out of the vehicle");

    if (!P.active && level > 0 && inGame && inVehicle && P.inFor >= 1.0f)
      perfApply(level, who);

    // 06/12 round 20 (perf-0512): the cell read-ahead (d3d9.vrCellReadAhead)
    readAheadFrame(inGame && inVehicle && vrAircraftPiloting());

    // 06/12 round 19 (perf-0512): the aircraft's object reach (piloting, the mode active at 'strong')
    if (P.active && P.level == 3)
      airReachFrame(inGame && inVehicle && vrAircraftPiloting(), dt);
    else if (g_airStep != 0)
      g_airStep = 0;   // the mode's restore dropped every factor already

    // the window: every 5 s in a vehicle (in game), on or off
    if (inGame && dt > 0.0f && dt < 1.0f) {
      if (!P.windowHave)
        perfWindowReset();

      P.t += dt;
      P.dtSum += dt;
      P.dtPeak = std::max(P.dtPeak, dt);
      P.n++;

      if (P.t >= 5.0f) {
        if (inVehicle)
          Logger::info(str::format("VR: Vehicle perf: ", P.active ? str::format("ON ", LevelNames[P.level]) : std::string("off"), " (", who, ", menu level ",
            LevelNames[level], ") over the", perfWindow("")));

        perfWindowReset();
      }
    }
  }

}
