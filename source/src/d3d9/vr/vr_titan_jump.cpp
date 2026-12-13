#include "vr_titan_jump.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

#include "vr_game_space.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  namespace {

    bool g_lock    = true;    // d3d9.vrTitanThirdCameraLock
    bool g_noSink  = true;    // d3d9.vrTitanThirdLandNoSink
    bool g_summary = true;    // d3d9.vrTitanJumpSummary
    bool g_third   = false;   // the Titan's own third-person view this frame
    bool g_followVelocity = true;   // d3d9.vrTitanThirdFollowVelocity (06/12 round 2)
    bool g_airEyesOnBt    = true;   // d3d9.vrTitanAirEyesOnBt (06/12 round 2)

    // The third-person height filter (the model's, d3d9.vrTitanThirdSmoothHeight's, now shared with the camera)
    struct HeightFilter {
      bool  has    = false;
      bool  wasAir = false;
      float z      = 0.0f;    // filtered height, game units
      float vel    = 0.0f;    // its vertical speed, units a second
      float last   = 0.0f;    // BT's raw height the frame before
      float carry  = 0.0f;    // the camera's offset from it when the lock began, eased away
    } g_f;

    float g_lift = 0.0f;
    std::chrono::steady_clock::time_point g_liftAt = { };

    // One jump or fall, from leaving the ground to 0.6 s after landing
    struct Jump {
      bool      active = false, post = false, bJump = false;
      uint32_t  number = 0, frames = 0, thirdFrames = 0, over42 = 0;
      float     airS = 0.0f, postS = 0.0f, dtMost = 0.0f, speed0 = 0.0f;
      float     z0 = 0.0f, zTop = 0.0f, topAfter = 0.0f, zLand = 0.0f;
      float     camOver0 = 0.0f, camDevMost = 0.0f, camStepMost = 0.0f, camStepZMost = 0.0f;
      float     modelMost = 0.0f, modelZMost = 0.0f, modelAcrossMost = 0.0f, modelUnderMost = 0.0f;
      float     landStep = 0.0f, landCamZ = 0.0f, postTravel = 0.0f, postStepMost = 0.0f, postModelUnder = 0.0f;
      bool      modelSeen = false;
    } g_j;

    // The 5 s window ('VR: Stats titan')
    struct Window {
      uint32_t frames = 0, jumps = 0, falls = 0, camSteps5 = 0, airLate = 0, modelFrames = 0;
      float    thirdS = 0.0f, airS = 0.0f, camStepMost = 0.0f, camDevMost = 0.0f;
      float    modelMost = 0.0f, modelZMost = 0.0f, modelUnderMost = 0.0f, modelAcrossMost = 0.0f;
    } g_w;

    std::mutex g_wLock;

    bool      g_hasLast = false;
    VrVector3 g_lastCam = { }, g_lastBt = { };
    float     g_speed = 0.0f;
    uint32_t  g_lines = 0;

    float lengthOf(const VrVector3& v) {
      return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    }

    VrVector3 minus(const VrVector3& a, const VrVector3& b) {
      return VrVector3 { a.x - b.x, a.y - b.y, a.z - b.z };
    }

    void printJump(const char* ending) {
      Jump& j = g_j;
      const float u = VrGameUnitsPerMetre;

      if (!g_summary || g_lines >= 200)
        return;

      g_lines++;
      std::string view = j.thirdFrames == 0 ? std::string("in the cockpit")
        : j.thirdFrames == j.frames ? std::string("in the third-person view")
        : str::format("in the third-person view ", j.thirdFrames, " of ", j.frames, " frames");
      std::string model = j.modelSeen
        ? str::format("the drawn model at most ", j.modelMost / u * 100.0f, " cm from BT's own place (height ", j.modelZMost / u * 100.0f, ", across ",
            j.modelAcrossMost / u * 100.0f, ", under it ", j.modelUnderMost / u * 100.0f, " cm)")
        : std::string("the drawn model not measured (the cockpit)");
      Logger::info(str::format("VR: Titan jump summary: #", j.number, ", ", j.bJump ? "a B jump" : "a fall (the layer's fall or settle)", ", ", view,
        "; BT at takeoff ", j.speed0, " m/s across; the top ", (j.zTop - j.z0) / u, " m over the takeoff after ", j.topAfter, " s; in the air ", j.airS,
        " s, ", j.frames, " frames (longest ", j.dtMost * 1000.0f, " ms, ", j.over42, " over 41.7 ms); landed ", (j.zLand - j.z0) / u,
        " m over the takeoff; the camera: largest step against BT's own ", j.camStepMost, " cm in a frame (its height ", j.camStepZMost, " cm), its height over BT moved up to ",
        j.camDevMost, " cm from the takeoff's (0 = it rode with BT); ", model, "; landing: the camera moved ", j.landStep, " cm in the landing frame, then ",
        j.postTravel, " cm more in ", j.postS, " s (largest step ", j.postStepMost, " cm), the model under BT up to ", j.postModelUnder / u * 100.0f, " cm",
        ending, " (d3d9.vrTitanThirdCameraLock ", g_lock ? "on" : "off", ", vrTitanThirdLandNoSink ", g_noSink ? "on" : "off", ")"));
    }

  }


  void vrTitanJumpConfigure(bool cameraLock, bool landNoSink, bool summary) {
    g_lock    = cameraLock;
    g_noSink  = landNoSink;
    g_summary = summary;
    Logger::info(str::format("VR: Titan third person: in the air (B jump, its fall, a settle fall) the camera's height ", cameraLock
        ? "rides with the drawn model (one filter for both; on the ground eased over 0.3 s as before)" : "eased over 0.3 s behind BT's own (as before)",
      " (d3d9.vrTitanThirdCameraLock); the model's height filter ", landNoSink ? "stops at BT's own height when BT stops coming down" : "carries its fall past it (as before)",
      " (d3d9.vrTitanThirdLandNoSink); a line per jump and 'VR: Stats titan' ", summary ? "ON" : "off", " (d3d9.vrTitanJumpSummary)"));
  }


  bool vrTitanThirdCameraLockOn() {
    return g_lock;
  }


  void vrTitanAirConfigure(bool followVelocity, bool airEyesOnBt) {
    g_followVelocity = followVelocity;
    g_airEyesOnBt    = airEyesOnBt;
    Logger::info(str::format("VR: Titan third person: across, the camera and the model drawn at its target ", followVelocity
        ? "follow BT's place by its filtered velocity (no lag growing with speed), never over 0.5 m from it" : "eased 0.15 s behind BT's place (as before)",
      " (d3d9.vrTitanThirdFollowVelocity); in the cockpit in the air the eyes ", airEyesOnBt
        ? "ride BT's own height plus their height over it on the ground" : "take the pilot's raw height (as before)", " (d3d9.vrTitanAirEyesOnBt)"));
  }


  bool vrTitanThirdFollowVelocityOn() {
    return g_followVelocity;
  }


  bool vrTitanAirEyesOnBtOn() {
    return g_airEyesOnBt;
  }


  bool vrTitanThirdLandNoSinkOn() {
    return g_noSink;
  }


  void vrTitanThirdHeightReset() {
    g_f = HeightFilter { };
  }


  void vrTitanThirdHeightStep(float feetZ, float dt, bool air, float& cameraZ, bool& locked) {
    const float u = VrGameUnitsPerMetre;
    const float step = std::max(dt, 1e-4f);
    HeightFilter& f = g_f;
    locked = false;

    if (!std::isfinite(feetZ))
      return;

    if (!f.has || std::abs(feetZ - f.z) > 3.0f * u || dt > 0.25f) {
      f = HeightFilter { };
      f.z = f.last = feetZ;
      f.has = true;
    }

    // As the model's own filter (vr_weapon_hand, d3d9.vrTitanThirdSmoothHeight): the vertical speed over 0.12 s carries it, pulled
    // to BT's over 0.12 s, never over 0.5 m from it
    float rawVel = std::clamp((feetZ - f.last) / step, -40.0f * u, 40.0f * u);
    float k = 1.0f - std::exp(-step / 0.12f);
    f.vel += (rawVel - f.vel) * k;
    f.z   += f.vel * step;
    f.z   += (feetZ - f.z) * k;
    f.z    = std::clamp(f.z, feetZ - 0.5f * u, feetZ + 0.5f * u);

    // d3d9.vrTitanThirdLandNoSink: BT stopped coming down (a landing): its falling speed does not carry the model into the ground
    if (g_noSink && f.vel < 0.0f && f.z < feetZ) {
      f.z   = feetZ;
      f.vel = std::max(f.vel, rawVel);
    }

    f.last = feetZ;
    g_lift   = f.z - feetZ;
    g_liftAt = std::chrono::steady_clock::now();

    // d3d9.vrTitanThirdCameraLock: in the air the camera's height is the model's (its gap at the start eased away over 0.15 s)
    if (g_lock) {
      if (air && !f.wasAir)
        f.carry = std::isfinite(cameraZ) ? std::clamp(cameraZ - f.z, -3.0f * u, 3.0f * u) : 0.0f;

      if (air) {
        f.carry *= std::exp(-step / 0.15f);
        cameraZ = f.z + f.carry;
        locked = true;
      }
    }

    f.wasAir = air;
  }


  bool vrTitanThirdModelLift(float& lift) {
    if (!g_third || !g_f.has)
      return false;

    if (std::chrono::duration<float>(std::chrono::steady_clock::now() - g_liftAt).count() > 0.1f)
      return false;

    lift = g_lift;
    return true;
  }


  bool vrTitanThirdViewNow() {
    return g_third;
  }


  void vrTitanJumpModelNote(const VrVector3& d) {
    float across = std::sqrt(d.x * d.x + d.y * d.y);
    float all    = lengthOf(d);
    float under  = d.z < 0.0f ? -d.z : 0.0f;

    {
      std::lock_guard<std::mutex> lock(g_wLock);
      g_w.modelFrames++;
      g_w.modelMost       = std::max(g_w.modelMost, all);
      g_w.modelZMost      = std::max(g_w.modelZMost, std::abs(d.z));
      g_w.modelUnderMost  = std::max(g_w.modelUnderMost, under);
      g_w.modelAcrossMost = std::max(g_w.modelAcrossMost, across);
    }

    if (g_j.active) {
      g_j.modelSeen       = true;
      g_j.modelMost       = std::max(g_j.modelMost, all);
      g_j.modelZMost      = std::max(g_j.modelZMost, std::abs(d.z));
      g_j.modelAcrossMost = std::max(g_j.modelAcrossMost, across);
      g_j.modelUnderMost  = std::max(g_j.modelUnderMost, under);
    } else if (g_j.post) {
      g_j.postModelUnder  = std::max(g_j.postModelUnder, under);
    }
  }


  void vrTitanJumpFrame(float dt, bool piloting, bool third, const VrVector3& camera) {
    g_third = piloting && third;
    const float u = VrGameUnitsPerMetre;
    VrTitanAirState a;

    if (!piloting || !vrTitanAirState(a) || !a.valid || dt <= 0.0f || dt > 0.5f) {
      if (g_j.active) {
        g_j.zLand = g_j.z0;
        printJump(", cut short in the air (out of the Titan, a menu or a load; 'landed' not measured)");
      } else if (g_j.post) {
        printJump("");
      }

      g_j.active = g_j.post = false;
      g_hasLast = false;
      return;
    }

    bool  air      = a.jumping || a.falling;
    // 06/12 round 2: the camera's step AGAINST BT's own step this frame (its motion left out: at 16 m/s BT itself moves 45 cm a frame)
    VrVector3 camMove = g_hasLast ? minus(camera, g_lastCam) : VrVector3 { };
    VrVector3 btMove  = g_hasLast ? minus(a.bt, g_lastBt) : VrVector3 { };
    bool  leap     = lengthOf(camMove) / u * 100.0f > 300.0f;   // a door, a load: left out
    float camStep  = lengthOf(minus(camMove, btMove)) / u * 100.0f;
    float camStepZ = std::abs(camMove.z - btMove.z) / u * 100.0f;

    if (g_hasLast && !leap) {
      VrVector3 d = minus(a.bt, g_lastBt);
      float flat = std::sqrt(d.x * d.x + d.y * d.y) / u / dt;

      if (flat < 60.0f)
        g_speed += (flat - g_speed) * std::min(1.0f, dt / 0.15f);
    }

    {
      std::lock_guard<std::mutex> lock(g_wLock);
      g_w.frames++;
      g_w.thirdS += g_third ? dt : 0.0f;
      g_w.airS   += air ? dt : 0.0f;
      g_w.airLate += air && dt > 0.0417f ? 1 : 0;

      if (!leap) {
        g_w.camSteps5  += camStepZ > 5.0f ? 1 : 0;
        g_w.camStepMost = std::max(g_w.camStepMost, camStepZ);
      }
    }

    Jump& j = g_j;

    // Off the ground: a new jump (the last one's line first if its 0.6 s after the landing were not over)
    if (air && !j.active) {
      if (j.post)
        printJump("");

      uint32_t number = j.number + 1;
      j = Jump { };
      j.active   = true;
      j.number   = number;
      j.bJump    = a.jumping && !a.falling;   // 06/12 round 2: a settle fall sets 'jumping' too, with 'falling' from its start
      j.z0       = j.zTop = a.bt.z;
      j.speed0   = g_speed;
      j.camOver0 = camera.z - a.bt.z;
      std::lock_guard<std::mutex> lock(g_wLock);
      (j.bJump ? g_w.jumps : g_w.falls)++;
    }

    if (j.active) {
      j.airS += dt;
      j.frames++;
      j.thirdFrames += g_third ? 1 : 0;
      j.dtMost = std::max(j.dtMost, dt);
      j.over42 += dt > 0.0417f ? 1 : 0;

      if (a.bt.z > j.zTop) {
        j.zTop = a.bt.z;
        j.topAfter = j.airS;
      }

      if (!leap) {
        float dev = std::abs((camera.z - a.bt.z) - j.camOver0) / u * 100.0f;
        j.camDevMost   = std::max(j.camDevMost, dev);
        j.camStepMost  = std::max(j.camStepMost, camStep);
        j.camStepZMost = std::max(j.camStepZMost, camStepZ);
        std::lock_guard<std::mutex> lock(g_wLock);
        g_w.camDevMost = std::max(g_w.camDevMost, dev);
      }

      // Landed: 0.6 s more of the camera and the model
      if (!air) {
        j.active   = false;
        j.post     = true;
        j.zLand    = a.bt.z;
        j.landStep = camStepZ;
        j.landCamZ = camera.z;
      }
    } else if (j.post) {
      j.postS += dt;
      j.postTravel   = std::max(j.postTravel, std::abs(camera.z - j.landCamZ) / u * 100.0f);
      j.postStepMost = std::max(j.postStepMost, camStepZ);

      if (j.postS >= 0.6f) {
        printJump("");
        j.post = false;
      }
    }

    g_lastCam = camera;
    g_lastBt  = a.bt;
    g_hasLast = true;
  }


  std::string vrTitanStatsKeys() {
    std::lock_guard<std::mutex> lock(g_wLock);
    const float u = VrGameUnitsPerMetre;
    Window w = g_w;
    g_w = Window { };
    auto cm = [&] (float units) { return w.modelFrames ? str::format(std::round(units / u * 1000.0f) / 10.0f) : std::string("-"); };
    auto one = [] (float v) { return str::format(std::round(v * 10.0f) / 10.0f); };

    return str::format(" frames=", w.frames, " third_s=", one(w.thirdS), " air_s=", one(w.airS), " jumps=", w.jumps, " falls=", w.falls,
      " cam_rel_steps_over5=", w.camSteps5, " cam_rel_step_max_cm=", one(w.camStepMost), " cam_bt_dev_max_cm=", one(w.camDevMost), " air_late=", w.airLate,
      " model_frames=", w.modelFrames, " model_off_max_cm=", cm(w.modelMost), " model_off_z_max_cm=", cm(w.modelZMost),
      " model_under_max_cm=", cm(w.modelUnderMost), " model_across_max_cm=", cm(w.modelAcrossMost));
  }

}
