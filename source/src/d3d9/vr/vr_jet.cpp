#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_jet.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_math.h"
#include "vr_net.h"
#include "vr_options_menu.h"
#include "vr_audio_device.h"

namespace dxvk {

  namespace {

    constexpr float G = 9.81f, Deg = 3.14159265f / 180.0f;

    // ------------------------------------------------------------------------------------------------ the keys (d3d9.vrJet*)
    bool  g_flight = true;          // d3d9.vrJetFlightModel: our wings and hover (off: it flies as the helicopters' free flight)
    bool  g_stickKey = true;        // d3d9.vrJetStickFlying
    int   g_sensKey = 100;          // d3d9.vrJetStickSensitivity (%)
    bool  g_invertKey = false;      // d3d9.vrJetInvertPitch
    bool  g_autoVtolKey = true;     // d3d9.vrJetAutoVtol
    float g_vtolSpeed = 40.0f;      // d3d9.vrJetVtolSpeed (m/s): under it and low, the hover
    float g_vtolHeight = 15.0f;     // d3d9.vrJetVtolHeight (m over the floor)
    float g_topSpeed = 120.0f;      // d3d9.vrJetTopSpeed (m/s): a cap (05/12 B: XRE's drag off while it flies, it keeps up; over the boost's 116)
    bool  g_anim = true;            // d3d9.vrJetAnimations
    // 05/12 B (user on 60a7c49aac56: "the FLYING is not like the game's"): the game's ARCADE feel by default (d3d9.vrJetArcade / the VR
    // menu): the nose is the way it flies, its speed held by the throttle's setting (40 to 105 m/s, the boost 116: read), banking turns it
    // by itself (coordinated), a gentle stall; off = the physical model (lift, drag, angle of attack). Its HUD (d3d9.vrJetHud ...)
    bool  g_arcadeKey = true;
    bool  g_hudKey = true;
    int   g_hudSizeKey = 100;   // 05/12 HUD: the game's own size (the menu's row an offset)
    int   g_hudDropKey = 0;
    bool  g_leverHeld = false;      // the hand on the throttle now (only then the lever is the hover's collective)
    bool  g_go = false;             // the hover's way out asked (the stick pushed): it accelerates out by itself
    float g_goHeld = 0.0f, g_sinceWings = 99.0f;
    // 05/12 C (log 052225): the way out's time, the pull that calls it off held, the canopy's angle (degrees: -45 open .. 0 shut), the
    // gear's last state said
    float g_goTime = 0.0f, g_pullHeld = 0.0f, g_canopyDeg = -45.0f, g_dressDt = 0.016f;
    uint32_t g_dressSteps = 0;
    // 05/12 D ("ao diminuir toda velocidade do jato ele tem que ficar planando e fazer as animacoes iguais"): the throttle held at idle in the
    // wings, the way back to the hover under way (its pose 0 -> 100 % over the 2.5 s clip, read), the speed it started at
    float g_idleHeld = 0.0f, g_backFrom = 0.0f;
    // 06/12 (d3d9.vrJetHoverLeftStick): the hover's mode on the LEFT stick (its end back = the hover, held forward = out of it); the right
    // stick in the hover only aims the nose; its click asks the hover (it slows down first)
    bool  g_leftHover = true;
    bool  g_hoverAsk = false, g_rsPushSaid = false;
    // 06/12 (user 03:51: "it does not go up any more", two belly crashes, logs-0412 060349 L11280-11502 / L12235-12483: the left stick held
    // fully forward to climb from the ground was ALSO 'out of the hover' (0.5 s): out at 1 m, the gear up at 58 %, the belly at 22 m/s):
    // the left stick's forward / back is the hover's height over its whole travel again; the way out is the right stick's CLICK only (a
    // toggle: in the wings = the hover, in the hover = out, going out = called off), refused under SafeOutM over the floor; the gear
    // never up within GearHoldM of the ground (the wheels' rays)
    std::atomic<bool> g_clickAsk { false };
    constexpr float SafeOutM = 15.0f;     // m over the floor: the way out's least (the nozzles swing 2.5 s, it leaves at 25-32 m/s)
    constexpr float GearHoldM = 5.0f;     // m: the wheels' rays see the ground nearer: the gear stays down
    float g_backHeld = 0.0f;
    uint32_t g_rsPushLogs = 0;
    bool  g_backing = false;
    bool  g_canopySaid = false, g_gearWas = true, g_canopyClosing = false;
    std::unordered_map<std::string, VrVector3> g_hingeByName;   // the airframe's hinge axes, for the cabin's copy of the same part

    // ------------------------------------------------------------------------------------------------ the flight model (ESTIMATED
    // numbers, ours; the game's own formulas are in code we do not read). The aircraft's data read from its files guided them: its
    // table's rising speeds 40 / 53 / 95 / 105 / 116 m/s (read as the hover's, the stall's, cruise, top and boost), its rates 4/4/4
    constexpr float V1 = 53.0f;              // m/s: 1 g of lift at Alpha1 (05/12 B: 53 = the stall's speed, read: 1 g at the stall's angle)
    constexpr float Alpha1 = 18.0f;          // degrees (05/12 B: was 6, a stall at 30 m/s; at 95 m/s level ~5.6 degrees)
    constexpr float AlphaStall = 18.0f;      // degrees: past it the lift falls
    constexpr float Cd0 = 0.196f;            // parasite drag (g at V1): 105 m/s at full throttle, 118 with the boost
    constexpr float Cdi = 0.12f;             // induced drag (g at V1 for 1 g of lift): turns cost speed
    constexpr float ThrustFull = 0.80f, ThrustBoost = 1.00f;   // g
    constexpr float MaxLoad = 7.5f;          // g
    constexpr float SideDamp = 2.5f;         // 1/s: the sideslip killed (it never drifts sideways)
    // 05/12 B: deg/s at the stick's end, at V1 and over: the game's 45 / 45 / 25 (read; labels ours) for the nose and the rudder, the roll
    // twice it (ESTIMATED: a bank in about a second); its response 4/s (read: 4 / 4 / 4)
    constexpr float CruisePitch = 45.0f, CruiseRoll = 90.0f, CruiseYaw = 25.0f;
    constexpr float ArcadeMin = 40.0f, ArcadeMax = 105.0f, ArcadeBoost = 116.0f, StallSoft = 45.0f;   // m/s (read: 40 / 105 / 116; 45 ours)
    constexpr float HoverPitch = 35.0f, HoverRoll = 35.0f, HoverYaw = 45.0f;
    constexpr float HoverTilt = 20.0f;       // degrees at most
    constexpr float HoverLevel = 25.0f;      // deg/s back to level with the sticks let go
    constexpr float HoverLift = 0.5f;        // g more / less at the climb's end
    constexpr float HoverPush = 0.5f;        // g along the nose, the stick pushed forward (the nozzle swung back)
    constexpr float HoverTopTilt = 30.0f;    // m/s on the tilt alone
    constexpr float HoverClimb = 8.0f;       // m/s at the climb's end
    constexpr float TransitionTime = 2.5f;   // s: the poses' clip (read)
    constexpr float BellyCrash = 20.0f;      // m/s along the ground with the gear up: it explodes
    constexpr float SinkHard = 4.0f, SinkCrash = 7.0f;   // m/s down on the wheels

    VrJetState g_state;
    float g_sticks[4] = { };
    bool  g_leverHover = false;    // the lever moved by the hand since the hover began: it is the hover's collective then
    float g_haptic[2] = { };
    float g_logClock = 0.0f, g_worstDt = 0.0f, g_cappedFor = 0.0f, g_commanded = 0.0f;
    uint32_t g_cellChanges = 0;
    uintptr_t g_lastCell = 0;
    float g_rayWait = 0.0f;
    float g_clear[3] = { 99.0f, 99.0f, 99.0f };
    VrVector3 g_hit[3] = { };
    bool  g_hits[3] = { };
    bool  g_onGroundWas = false;
    float g_stallBuzz = 0.0f;
    std::unordered_map<std::string, VrVector3> g_points;
    bool  g_pointsSaid = false;

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& otherwise) {
      float l = vrLength(v);
      return l > 1e-6f ? v * (1.0f / l) : otherwise;
    }

    // about an axis (right-handed), radians
    VrVector3 rotate(const VrVector3& v, const VrVector3& axis, float angle) {
      VrVector3 k = unit(axis, { 0.0f, 0.0f, 1.0f });
      float c = std::cos(angle), s = std::sin(angle);
      return v * c + cross(k, v) * s + k * (vrDot(k, v) * (1.0f - c));
    }

    void square(VrVector3& forward, VrVector3& up, VrVector3& right) {
      forward = unit(forward, { 0.0f, 1.0f, 0.0f });
      right   = unit(cross(forward, up), { 1.0f, 0.0f, 0.0f });
      up      = unit(cross(right, forward), { 0.0f, 0.0f, 1.0f });
    }

    // the frame turned so that its up goes toward the wanted up, at most this far (radians); the angle left
    float upToward(VrVector3& forward, VrVector3& up, VrVector3& right, const VrVector3& wanted, float most) {
      VrVector3 axis = cross(up, wanted);
      float s = vrLength(axis), c = vrDot(up, wanted);
      float angle = std::atan2(s, c);

      if (angle < 1e-4f || s < 1e-6f)
        return 0.0f;

      float turn = std::min(angle, most);
      forward = rotate(forward, axis, turn);
      up      = rotate(up, axis, turn);
      right   = rotate(right, axis, turn);
      square(forward, up, right);
      return angle - turn;
    }

    template<typename T>
    T field(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    void haptic(uint32_t hand, float amount) {
      g_haptic[hand] = std::max(g_haptic[hand], amount);
    }

    void enterHover(const char* why) {
      if (!g_state.vtol)
        Logger::info(str::format("VR: Jet flight: VTOL on (", why, ") at ", g_state.speed, " m/s; throttle ", g_state.throttle, " -> 0.5 (the hover's)"));

      g_state.vtol = true;
      g_state.throttle = 0.5f;
      g_leverHover = false;
      g_go = false;
      g_goHeld = 0.0f;
      haptic(0, 0.3f);
      haptic(1, 0.3f);
      vrAudioOnce(25, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_vtl_engine_start000.wav", -4.0f, 1.0f);
      vrAudioOnce(26, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_sf_ds_machine_airlock_close_01_01.wav", -6.0f, 1.0f);
    }

    void enterWings(const char* why) {
      if (g_state.vtol)
        Logger::info(str::format("VR: Jet flight: VTOL off (", why, ") at ", g_state.speed, " m/s, the gear up; throttle ", g_state.throttle, " -> ",
                                 std::max(g_state.throttle, 0.8f)));

      g_state.vtol = false;
      g_state.throttle = std::max(g_state.throttle, 0.8f);
      g_go = false;
      g_sinceWings = 0.0f;
      haptic(0, 0.3f);
      haptic(1, 0.3f);
      vrAudioOnce(26, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_sf_ds_machine_airlock_close_01.wav", -6.0f, 1.0f);
    }

    // ------------------------------------------------------------------------------------------------ the drawn poses
    struct Rest {
      float     r[9];
      VrVector3 t;
      std::string name;
    };

    std::unordered_map<uintptr_t, Rest> g_rest;

    void toQuat(const float* m, float q[4]) {   // row-major (world = M local)
      float tr = m[0] + m[4] + m[8];

      if (tr > 0.0f) {
        float s = std::sqrt(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m[7] - m[5]) / s;
        q[1] = (m[2] - m[6]) / s;
        q[2] = (m[3] - m[1]) / s;
      } else if (m[0] > m[4] && m[0] > m[8]) {
        float s = std::sqrt(1.0f + m[0] - m[4] - m[8]) * 2.0f;
        q[3] = (m[7] - m[5]) / s;
        q[0] = 0.25f * s;
        q[1] = (m[1] + m[3]) / s;
        q[2] = (m[2] + m[6]) / s;
      } else if (m[4] > m[8]) {
        float s = std::sqrt(1.0f + m[4] - m[0] - m[8]) * 2.0f;
        q[3] = (m[2] - m[6]) / s;
        q[0] = (m[1] + m[3]) / s;
        q[1] = 0.25f * s;
        q[2] = (m[5] + m[7]) / s;
      } else {
        float s = std::sqrt(1.0f + m[8] - m[0] - m[4]) * 2.0f;
        q[3] = (m[3] - m[1]) / s;
        q[0] = (m[2] + m[6]) / s;
        q[1] = (m[5] + m[7]) / s;
        q[2] = 0.25f * s;
      }
    }

    void toMatrix(const float q0[4], float* m) {
      float n = std::sqrt(q0[0] * q0[0] + q0[1] * q0[1] + q0[2] * q0[2] + q0[3] * q0[3]);
      n = n > 1e-9f ? n : 1.0f;
      float x = q0[0] / n, y = q0[1] / n, z = q0[2] / n, w = q0[3] / n;
      m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - z * w);     m[2] = 2 * (x * z + y * w);
      m[3] = 2 * (x * y + z * w);     m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - x * w);
      m[6] = 2 * (x * z - y * w);     m[7] = 2 * (y * z + x * w);     m[8] = 1 - 2 * (x * x + y * y);
    }

    void slerp(const float* a, const float* b, float t, float* out) {
      float qa[4], qb[4], q[4];
      toQuat(a, qa);
      toQuat(b, qb);
      float d = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];

      if (d < 0.0f) {
        for (float& v : qb)
          v = -v;
        d = -d;
      }

      if (d > 0.9995f) {
        for (int i = 0; i < 4; i++)
          q[i] = qa[i] + t * (qb[i] - qa[i]);
      } else {
        float th = std::acos(std::min(d, 1.0f)), s = std::sin(th);
        float wa = std::sin((1.0f - t) * th) / s, wb = std::sin(t * th) / s;

        for (int i = 0; i < 4; i++)
          q[i] = wa * qa[i] + wb * qb[i];
      }

      toMatrix(q, out);
    }

    // about an axis (unit, the parent's frame) by an angle, then the given rotation: out = A(axis, angle) b
    void turnAbout(const VrVector3& axis, float angle, const float* b, float* out) {
      float c = std::cos(angle), s = std::sin(angle), k = 1.0f - c;
      float x = axis.x, y = axis.y, z = axis.z;
      const float a[9] = { c + x * x * k, x * y * k - z * s, x * z * k + y * s,
                           y * x * k + z * s, c + y * y * k, y * z * k - x * s,
                           z * x * k - y * s, z * y * k + x * s, c + z * z * k };

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          out[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    }

    const char* nameOf(uintptr_t node) {
      if (!VrGameMemory::readable(node + VrGame::ObjectName, 4))
        return nullptr;

      auto name = field<const char*>(node, VrGame::ObjectName);
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4) ? name : nullptr;
    }

    // the angle (degrees) each control surface takes: the sticks (pitch forward = nose down, roll right, yaw right) and the hover
    bool surfaceAngle(const std::string& n, float f, bool parked, float& degrees) {
      const float sp = parked ? 0.0f : g_sticks[0], sy = parked ? 0.0f : g_sticks[1], sr = parked ? 0.0f : g_sticks[2];

      // the hinges' axes point right (stabilisers, flaps) or up (rudders): a turn by + takes their trailing edges down / to the right
      if (n == "fj_stab_l")        degrees = -sp * 15.0f + sr * 10.0f;
      else if (n == "fj_stab_r")   degrees = -sp * 15.0f - sr * 10.0f;
      else if (n == "fj_flap_l")   degrees = sr * 15.0f + f * 20.0f;
      else if (n == "fj_flap_r")   degrees = -sr * 15.0f + f * 20.0f;
      else if (n == "fj_rudder_l" || n == "fj_rudder_r") degrees = sy * 20.0f;
      else if (n == "fj_canopy")   degrees = parked ? -45.0f : g_canopyDeg;   // its rear up (hinged at its front); 05/12 C: shuts after boarding
      else return false;

      return true;
    }
  }


  void vrJetConfigure(bool flight, bool stickFlying, int32_t sensitivity, bool invertPitch, bool autoVtol, float vtolSpeed, float vtolHeight,
                      float topSpeed, bool animations) {
    g_flight = flight;
    g_stickKey = stickFlying;
    g_sensKey = std::clamp(sensitivity, 50, 200);
    g_invertKey = invertPitch;
    g_autoVtolKey = autoVtol;
    g_vtolSpeed = std::clamp(vtolSpeed, 15.0f, 70.0f);
    g_vtolHeight = std::clamp(vtolHeight, 3.0f, 60.0f);
    g_topSpeed = std::clamp(topSpeed, 50.0f, 250.0f);
    g_anim = animations;
    Logger::info(str::format("VR: Jet: the VTOL jet (model 14, personal: only with its files in Data): d3d9.vrJetFlightModel ", flight ? "on (wings + hover)" : "off",
      ", d3d9.vrJetStickFlying ", stickFlying ? "on" : "off", ", d3d9.vrJetStickSensitivity ", g_sensKey, " %, d3d9.vrJetInvertPitch ", invertPitch ? "on" : "off",
      ", d3d9.vrJetAutoVtol ", autoVtol ? "on" : "off", ", d3d9.vrJetVtolSpeed ", g_vtolSpeed, " m/s, d3d9.vrJetVtolHeight ", g_vtolHeight,
      " m, d3d9.vrJetTopSpeed ", g_topSpeed, " m/s, d3d9.vrJetAnimations ", animations ? "on" : "off", " (the VR menu's rows win when chosen)"));
  }

  bool vrJetFlightOn()          { return g_flight; }

  void vrJetConfigureControls(bool leftStickHover) {
    g_leftHover = leftStickHover;
    Logger::info(leftStickHover
      ? "VR: Jet (06/12 corrected): d3d9.vrJetHoverLeftStick on: in the hover the LEFT stick's forward / back is the height over its whole travel (never the mode); in the wings it is the throttle (all the way back at idle 0.4 s under 50 m/s = the hover); the RIGHT stick in the hover only aims the nose (40 degrees, never the mode); the RIGHT stick's CLICK: in the wings = the hover (it slows down first), in the hover = out of it (refused under 15 m over the floor), while going out = called off; the gear stays down within 5 m of the ground"
      : "VR: Jet (06/12): d3d9.vrJetHoverLeftStick off: the old layout (the right stick pushed in the hover = out of it; its click = XRE's zoom key)");
  }

  bool vrJetHoverLeftStickOn() { return g_leftHover; }

  void vrJetHoverRequest() {
    if (!g_leftHover)
      return;

    g_clickAsk = true;   // 06/12 corrected: the flight step decides (the wings: the hover; the hover: out of it; going out: called off)
  }

  void vrJetConfigureMore(bool arcade, bool hud, int32_t hudSize, int32_t hudDrop) {
    g_arcadeKey = arcade;
    g_hudKey = hud;
    g_hudSizeKey = std::clamp(hudSize, 20, 100);
    g_hudDropKey = std::clamp(hudDrop, 0, 40);
    Logger::info(str::format("VR: Jet (05/12 B): d3d9.vrJetArcade ", arcade ? "on (the game's arcade feel: the nose is the way, the throttle sets the speed, banks turn it)"
      : "off (the physical model)", ", d3d9.vrJetHud ", hud ? "on" : "off", ", d3d9.vrJetHudSize ", g_hudSizeKey, " %, d3d9.vrJetHudDrop ", g_hudDropKey,
      " degrees (the VR menu's rows win when chosen)"));
  }

  bool vrJetArcade()        { int32_t c = vrOptionsJetChoice(4); return c >= 0 ? c == 1 : g_arcadeKey; }
  bool vrJetHudOn()         { int32_t c = vrOptionsJetChoice(5); return c >= 0 ? c == 1 : g_hudKey; }
  float vrJetHudSize()      { int32_t c = vrOptionsJetChoice(6); return float(c > 0 ? c : g_hudSizeKey) / 100.0f; }
  float vrJetHudDrop()      { int32_t c = vrOptionsJetChoice(7); return float(c >= 0 ? c : g_hudDropKey); }
  bool vrJetArcadeKey()     { return g_arcadeKey; }
  bool vrJetHudKey()        { return g_hudKey; }
  int32_t vrJetHudSizeKey() { return g_hudSizeKey; }
  int32_t vrJetHudDropKey() { return g_hudDropKey; }
  bool vrJetStickFlyingKey()    { return g_stickKey; }
  int32_t vrJetSensitivityKey() { return g_sensKey; }
  bool vrJetInvertPitchKey()    { return g_invertKey; }
  bool vrJetAutoVtolKey()       { return g_autoVtolKey; }

  bool vrJetStickFlyingOn() {
    int32_t c = vrOptionsJetChoice(0);
    return c >= 0 ? c == 1 : g_stickKey;
  }

  float vrJetSensitivity() {
    int32_t c = vrOptionsJetChoice(1);
    return float(c >= 0 ? c : g_sensKey) / 100.0f;
  }

  bool vrJetInvertPitch() {
    int32_t c = vrOptionsJetChoice(2);
    return c >= 0 ? c == 1 : g_invertKey;
  }

  bool vrJetAutoVtol() {
    int32_t c = vrOptionsJetChoice(3);
    return c >= 0 ? c == 1 : g_autoVtolKey;
  }

  VrJetState vrJetState() {
    VrJetState s = g_state;
    s.arcade = vrJetArcade();
    s.going = g_go;
    s.leverHeld = g_leverHeld;
    return s;
  }


  void vrJetRates(float& pitch, float& yaw, float& roll, float& pitchMax, float& yawMax, float& rollMax, float& ease) {
    g_sticks[0] = pitch;
    g_sticks[1] = yaw;
    g_sticks[2] = roll;

    if (g_state.vtol) {
      // in the hover a pull is a climb (as the original: "pull back to gain height"): the nose up only a little
      // 06/12: with the hover on the left stick the right one only aims the nose, both ways
      if (pitch < 0.0f && !g_leftHover)
        pitch *= 0.25f;

      pitchMax = HoverPitch;
      rollMax = HoverRoll;
      yawMax = HoverYaw;
      ease = 3.0f;
      return;
    }

    // the surfaces bite with the air's speed (a third of it at a standstill)
    const float authority = vrJetArcade() ? std::clamp(g_state.speed / 40.0f, 0.5f, 1.0f) : std::clamp(g_state.speed / V1, 0.3f, 1.0f);
    pitchMax = CruisePitch * authority;
    rollMax = CruiseRoll * authority;
    yawMax = CruiseYaw * authority;
    ease = 4.0f;
  }


  void vrJetAttitude(VrVector3& forward, VrVector3& up, VrVector3& right, const VrVector3& velocityUnits, float dt) {
    const VrVector3 v = velocityUnits * (1.0f / VrGameUnitsPerMetre);
    const VrVector3 worldUp = { 0.0f, 0.0f, 1.0f };

    if (g_state.vtol) {
      // the tilt kept within its reach; let go, it levels
      float tilt = std::acos(std::clamp(up.z, -1.0f, 1.0f)) / Deg;

      const float tiltMost = g_leftHover ? 40.0f : HoverTilt;   // 06/12: 40 degrees to aim the missiles down from the hover

      if (tilt > tiltMost)
        upToward(forward, up, right, worldUp, (tilt - tiltMost) * Deg);

      if (std::abs(g_sticks[0]) < 0.1f && std::abs(g_sticks[2]) < 0.1f)
        upToward(forward, up, right, worldUp, HoverLevel * Deg * dt);
    } else if (vrJetArcade()) {
      // 05/12 B arcade: banking turns it about the world's up (coordinated: g tan(bank) / speed), the gentle stall's nose dropping slowly
      const float speed = std::max(vrLength(v), 20.0f);
      const float bank = std::asin(std::clamp(right.z, -1.0f, 1.0f));   // > 0 the right wing up
      const float turn = G * std::tan(std::clamp(bank, -1.2f, 1.2f)) / speed * dt;   // > 0 to the left
      forward = rotate(forward, worldUp, turn);
      up      = rotate(up, worldUp, turn);
      right   = rotate(right, worldUp, turn);
      square(forward, up, right);

      if (g_state.stall && forward.z > -0.35f) {
        const VrVector3 axis = right;
        forward = rotate(forward, axis, -12.0f * Deg * dt);
        up      = rotate(up, axis, -12.0f * Deg * dt);
        square(forward, up, right);
      }
    } else {
      const float speed = vrLength(v);

      if (speed > 5.0f) {
        // the nose follows the way it flies across (no sideslip)
        const float vf = vrDot(v, forward), vr = vrDot(v, right);
        const float beta = std::atan2(vr, std::max(vf, 1.0f));
        const float turn = -beta * std::min(1.0f, 3.0f * dt);
        forward = rotate(forward, up, turn);
        right   = rotate(right, up, turn);
        square(forward, up, right);

        // stalled: the nose falls toward the way it goes
        if (g_state.stall) {
          const VrVector3 way = unit(v, forward);
          VrVector3 axis = cross(forward, way);

          if (vrLength(axis) > 1e-4f) {
            const float most = 25.0f * Deg * dt;
            const float angle = std::min(std::atan2(vrLength(axis), vrDot(forward, way)), most);
            forward = rotate(forward, axis, angle);
            up      = rotate(up, axis, angle);
            square(forward, up, right);
          }
        }
      }
    }

    // on its wheels: the ground's slope (three wheels hit) or level
    if (g_state.onGround) {
      VrVector3 wanted = worldUp;

      if (g_hits[0] && g_hits[1] && g_hits[2]) {
        VrVector3 n = cross(g_hit[1] - g_hit[0], g_hit[2] - g_hit[0]);
        n = unit(n, worldUp);

        if (n.z < 0.0f)
          n = n * -1.0f;

        if (n.z > 0.8f)
          wanted = n;
      }

      upToward(forward, up, right, wanted, 60.0f * Deg * dt);
    }
  }


  void vrJetIdle(float dt) {
    if (!g_state.vtol)
      Logger::info("VR: Jet flight: not flown free (landed or XRE's own take-off / landing): the hover's pose, gear down");

    g_state.vtol = true;
    g_state.throttle = 0.5f;
    g_state.boost = false;
    g_state.stall = false;
    g_state.onGround = false;
    g_leverHover = false;
    g_state.vtolShare = std::min(1.0f, g_state.vtolShare + dt / TransitionTime);
    g_sticks[0] = g_sticks[1] = g_sticks[2] = g_sticks[3] = 0.0f;
  }


  VrJetStepOut vrJetStep(const VrJetStepIn& in) {
    VrJetStepOut out;
    const float u = VrGameUnitsPerMetre, dt = std::clamp(in.dt, 0.001f, 0.1f);
    const VrVector3 f = in.frame.forward, n = in.frame.up, r = in.frame.right;
    const VrVector3 worldUp = { 0.0f, 0.0f, 1.0f };
    VrVector3 v = in.velocity * (1.0f / u);
    const float sp = in.sticks[0], lift = in.sticks[3];
    float h = in.floor / u;
    g_sticks[3] = lift;
    g_worstDt = std::max(g_worstDt, in.dt);

    if (in.cell != g_lastCell) {
      if (g_lastCell)
        g_cellChanges++;

      g_lastCell = in.cell;
    }

    // ---- the wheels: three rays (10 a second, near the floor) from the NIF's wheel points
    g_rayWait -= dt;
    VrVector3 wheel[3];
    bool wheelsKnown = vrJetPoint("fnvvr_pt_wheel_n", wheel[0]) && vrJetPoint("fnvvr_pt_wheel_l", wheel[1]) && vrJetPoint("fnvvr_pt_wheel_r", wheel[2]);

    if (h > 8.0f || !wheelsKnown) {
      for (int i = 0; i < 3; i++) {
        g_clear[i] = 99.0f;
        g_hits[i] = false;
      }
    } else if (g_rayWait <= 0.0f) {
      g_rayWait = 0.1f;

      for (int i = 0; i < 3; i++) {
        VrVector3 p = in.shift + wheel[i] * in.size;
        VrVector3 at = in.frame.eyes + r * p.x + f * p.y + n * p.z;
        VrVector3 from = at + worldUp * (1.5f * u), to = at - worldUp * (6.0f * u);
        float share = 1.0f;
        int hit = vrNetRay(from, to, share);
        g_hits[i] = hit == 1;
        g_hit[i] = from + (to - from) * share;
        g_clear[i] = g_hits[i] ? (share * 7.5f - 1.5f) : 99.0f;
      }
    }

    float clearance = std::min({ g_clear[0], g_clear[1], g_clear[2] });
    const bool lowGear = clearance < GearHoldM;   // 06/12 corrected: the wheels' rays see the ground within 5 m: the gear down
    const bool gearDown = g_state.vtolShare > 0.6f || lowGear;
    const float speed0 = vrLength(v);
    g_state.speed = speed0;

    // ---- the hover and the wings: which
    if (!g_flight) {
      // the key off: its pose follows the hover only for the drawing (the helicopters' free flight moves it)
      out.velocity = in.velocity;
      return out;
    }

    const VrVector3 flat = unit({ f.x, f.y, 0.0f }, { 0.0f, 1.0f, 0.0f });
    const float along = vrDot(v, flat);

    // 05/12 B (log 051909: the stick pushed in the hover gave 1.4 m/s along the ground; he never left it): pushing the stick (half a
    // second) asks the way out and it stays asked: it accelerates by itself at its height (the nozzle swung back) and takes to its wings
    // past the hover's speed; a pull back calls it off
    g_sinceWings += dt;
    g_idleHeld = (!g_state.vtol && g_state.throttle <= 0.05f) ? g_idleHeld + dt : 0.0f;   // 05/12 D
    // 06/12: the left stick held back past 90 % at idle (the throttle's end); the click's ask holds the throttle at idle, a push forward drops it
    g_backHeld = (g_leftHover && !g_state.vtol && lift < -0.9f && g_state.throttle <= 0.02f) ? g_backHeld + dt : 0.0f;

    // 06/12 corrected: the right stick's click, by the state
    if (g_clickAsk.exchange(false) && g_leftHover) {
      if (!g_state.vtol) {
        g_hoverAsk = true;
        Logger::info(str::format("VR: Jet flight: the right stick's click in the wings at ", speed0, " m/s: the hover asked (throttle to idle, the hover under 50 m/s)"));
      } else if (g_go) {
        g_go = false;
        Logger::info(str::format("VR: Jet flight: the right stick's click while going out: the way out called off at ", along, " m/s, ", h, " m over the floor"));
      } else if (h < SafeOutM && !(h < 0.5f && std::min({ g_clear[0], g_clear[1], g_clear[2] }) > 50.0f)) {
        Logger::info(str::format("VR: Jet flight: the way out refused: ", h, " m over the floor (needs ", SafeOutM, "): climb first (the left stick forward)"));
        vrAudioOnce(35, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\arma_stinger_shortbleep_2.wav", -6.0f, 0.8f);
      } else {
        g_go = true;
        Logger::info(str::format("VR: Jet flight: the way out of the hover asked (the right stick's click), ", h,
          " m over the floor: the nozzles swing back, it accelerates by itself"));
        vrAudioOnce(25, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_vtl_engine_start001.wav", -2.0f, 1.0f);
      }
    }

    if (g_hoverAsk && !g_state.vtol && lift > 0.5f) {
      g_hoverAsk = false;
      Logger::info("VR: Jet flight: the right stick click's hover dropped (left stick pushed forward)");
    }

    if (g_hoverAsk && !g_state.vtol)
      g_state.throttle = 0.0f;
    g_dressDt = dt;   // 05/12 C: the canopy's motion
    g_dressSteps++;

    if (g_state.vtol) {
      g_hoverAsk = false;
      g_backHeld = 0.0f;

      if (g_leftHover) {
        // 06/12 corrected: no stick changes the mode in the hover (the left one is the height, the right one the nose); the click does
        // (above); the right stick's push logged once a push
        g_goHeld = 0.0f;
        g_pullHeld = 0.0f;

        if (sp > 0.3f && !g_rsPushSaid) {
          g_rsPushSaid = true;

          if (g_rsPushLogs < 20 && ++g_rsPushLogs)
            Logger::info(str::format("VR: Jet flight: a right-stick push in the hover (", sp, "): the nose only, the mode stays (d3d9.vrJetHoverLeftStick)"));
        } else if (sp < 0.1f) {
          g_rsPushSaid = false;
        }
      } else {
        g_goHeld = sp > 0.3f ? g_goHeld + dt : 0.0f;
        g_pullHeld = sp < -0.5f ? g_pullHeld + dt : 0.0f;
      }

      g_goTime = g_go ? g_goTime + dt : 0.0f;

      if (!g_go && g_goHeld > 0.5f && h > 1.0f) {
        g_go = true;
        Logger::info(str::format("VR: Jet flight: the way out of the hover asked (", g_leftHover ? "left stick forward held 0.5 s" : "stick pushed", "), ", h,
          " m over the floor: the nozzles swing back, it accelerates by itself"));
        vrAudioOnce(25, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_vtl_engine_start001.wav", -2.0f, 1.0f);
      } else if (g_go && g_pullHeld > 0.3f) {
        g_go = false;
        Logger::info(str::format("VR: Jet flight: the way out of the hover called off (", g_leftHover ? "left stick back held 0.3 s" : "stick pulled 0.3 s", ") at ", along, " m/s"));
      }

      // 05/12 C: from 32 m/s (80 % of the hover's top) while going out; as before past the hover's top with the stick pushed
      if (((g_go && along > std::max(25.0f, g_vtolSpeed * 0.8f)) || (!g_leftHover && along > g_vtolSpeed + 2.0f && sp > 0.2f)) && h > 2.0f)
        enterWings(g_go ? "the way out done" : "past the hover's speed");
    } else if (g_leftHover && g_sinceWings > 2.0f && speed0 < 50.0f && (g_backHeld > 0.4f || g_hoverAsk)) {
      // 06/12: the last step of the left stick back (held past 90 % 0.4 s at idle), or the right stick's click asked it: the hover
      Logger::info(str::format("VR: Jet flight: the way back to the hover asked (", g_hoverAsk ? "the right stick's click" : "left stick back held 0.4 s at idle", ") at ",
        speed0, " m/s, ", h, " m over the floor"));
      g_backFrom = speed0;
      enterHover(g_hoverAsk ? "the way back: the right stick's click" : "the way back: the left stick back at idle");
      g_hoverAsk = false;
      g_backing = true;
      Logger::info("VR: Jet flight: the way back to the hover started: the nozzles swing down, the hover holds its height");
    } else if (g_sinceWings > 4.0f && g_idleHeld > 1.0f && speed0 < 50.0f) {
      // 05/12 D: the throttle at idle a second under 50 m/s (ESTIMATED; above the way out's 32 m/s): back to the hover at any height, the
      // nozzles swinging down over the clip's 2.5 s (read), its height held by the hover from the start, the speed eased off
      Logger::info(str::format("VR: Jet flight: the way back to the hover asked (throttle at idle 1 s) at ", speed0, " m/s, ", h, " m over the floor"));
      g_backFrom = speed0;
      enterHover("the way back: throttle at idle under 50 m/s");
      g_backing = true;
      Logger::info("VR: Jet flight: the way back to the hover started: the nozzles swing down, the hover holds its height");
    } else if (vrJetAutoVtol() && g_sinceWings > 4.0f && speed0 < g_vtolSpeed - 2.0f && h < g_vtolHeight) {
      enterHover("slow and near the ground");
    } else if (speed0 < 15.0f && clearance < 0.5f) {
      enterHover("on the ground");
    }

    // ---- forces
    VrVector3 a = worldUp * -G;
    g_state.boost = false;
    g_state.alpha = 0.0f;
    g_state.load = 1.0f;

    if (g_state.vtol) {
      // the throttle stick (left, up/down) and a pull of the right stick climb; the lever is the collective ONLY while the hand holds it
      // (05/12 B, log 051909: let go at its end it climbed 5.4 m/s for minutes, "the sticks centred"); centred = its height held
      float c = g_leftHover ? std::clamp(lift, -1.0f, 1.0f)   // 06/12 corrected: the left stick's height over its whole travel
                            : lift + (sp < 0.0f ? -sp : 0.0f);
      c += g_leverHeld && g_leverHover ? (g_state.throttle - 0.5f) * 2.0f : 0.0f;
      c = std::clamp(c, -1.0f, 1.0f);
      const float tiltCos = std::max(n.z, 0.7f);
      const float thrust = G * (1.0f + HoverLift * c) / tiltCos;
      const float kq = G * std::tan(HoverTilt * Deg) / (HoverTopTilt * HoverTopTilt);
      const float ku = G * HoverLift / (HoverClimb * HoverClimb);
      const float vh = vrDot(v, flat), vs = vrDot(v, unit(cross(flat, worldUp), { 1.0f, 0.0f, 0.0f })), vz = v.z;
      const VrVector3 side = unit(cross(flat, worldUp), { 1.0f, 0.0f, 0.0f });
      const float push = g_leftHover ? (g_go ? 0.8f : 0.0f) : (g_go ? std::max(sp, 0.8f) : std::max(sp, 0.0f));

      if (g_leftHover) {
        // 06/12: the thrust straight up (the nose aimed down does not drive it); the sideways tilt (left stick sides) still slides it
        const VrVector3 sideways = unit(cross(flat, worldUp), { 1.0f, 0.0f, 0.0f });
        a = a + worldUp * (G * (1.0f + HoverLift * c)) + sideways * (vrDot(n, sideways) * G / tiltCos) + flat * (HoverPush * G * push);
      } else {
        a = a + n * thrust + flat * (HoverPush * G * push);
      }
      const float swing = std::clamp((g_state.vtolShare - 0.35f) / 0.65f, 0.15f, 1.0f) * (g_backing ? 0.4f : 1.0f);   // 05/12 C; D: eased coming back
      a = a - flat * (swing * kq * vh * std::abs(vh) + 0.05f * swing * vh) - side * (4.0f * kq * vs * std::abs(vs) + 0.4f * vs) - worldUp * (ku * vz * std::abs(vz) + 0.1f * vz);

      if (std::abs(c) < 0.05f)
        a = a - worldUp * (2.0f * vz);   // centred: its height held (and its tilt's lost lift made up above)
      g_state.stall = false;
    } else if (vrJetArcade()) {
      // 05/12 B ARCADE (the default, as the game's): the left stick moves the throttle (it stays), the throttle sets the speed it goes to
      // (40 to 105 m/s, 116 with the boost: read), climbing / diving trade a little of it; the nose is its way; under 45 m/s a gentle
      // stall (it sinks a little, the nose drops slowly; low and slow the hover takes it)
      if (!g_leverHeld)
        g_state.throttle = std::clamp(g_state.throttle + lift * 0.5f * dt, 0.0f, 1.0f);

      g_state.boost = g_state.throttle >= 0.999f && lift > 0.9f;
      const float target = g_state.boost ? ArcadeBoost : ArcadeMin + g_state.throttle * (ArcadeMax - ArcadeMin);
      float s = std::max(vrDot(v, f), 0.0f);
      s += std::clamp(target - s, -6.0f * dt, 8.0f * dt) - G * f.z * 0.35f * dt;
      s = std::max(s, 0.0f);
      g_state.stall = s < StallSoft && g_sinceWings > 4.0f;   // 06/12: no stall in the 4 s after the way out (it enters the wings at 32 m/s)
      VrVector3 nv = f * s;

      if (g_state.stall)
        nv.z -= (StallSoft - s) * 0.25f;

      out.velocity = (nv) * u;
      v = nv;
      g_state.alpha = 0.0f;
      g_state.load = 1.0f;
      a = VrVector3 { };
    } else {
      // the throttle: the left stick moves the lever (it stays where it is put); past its end, held, the boost
      if (!g_leverHeld)
        g_state.throttle = std::clamp(g_state.throttle + lift * 0.5f * dt, 0.0f, 1.0f);

      g_state.boost = g_state.throttle >= 0.999f && lift > 0.9f;
      const float thrust = G * (g_state.throttle * ThrustFull + (g_state.boost ? ThrustBoost - ThrustFull : 0.0f));
      const float speed = std::max(speed0, 0.1f);
      const VrVector3 way = v * (1.0f / speed);
      const float vf = vrDot(v, f), vu = vrDot(v, n);
      const float alpha = std::atan2(-vu, std::max(vf, 0.1f)) / Deg;   // > 0 the nose above the way
      float cl = alpha / Alpha1;

      if (std::abs(alpha) > AlphaStall)
        cl = std::copysign(AlphaStall / Alpha1 * std::max(0.35f, 1.0f - (std::abs(alpha) - AlphaStall) / 12.0f), alpha);

      const float q = (speed / V1) * (speed / V1);
      float liftG = std::clamp(q * cl, -MaxLoad * 0.5f, MaxLoad);
      VrVector3 liftDir = unit(n - way * vrDot(n, way), n);
      const float drag = G * (Cd0 * q + Cdi * liftG * liftG / std::max(q, 0.15f));
      a = a + f * thrust + liftDir * (G * liftG) - way * drag - r * (SideDamp * vrDot(v, r));
      g_state.stall = std::abs(alpha) > AlphaStall && speed > 5.0f;
      g_state.alpha = alpha;
      g_state.load = liftG;

      // the nozzle's help under 60 m/s for 6 s after leaving the hover (the lift it lacks made up: no sinking right after it)
      const float help = g_sinceWings < 6.0f ? std::clamp((60.0f - speed) / 20.0f, 0.0f, 1.0f) : 0.0f;
      const float lacking = G - G * liftG * std::max(liftDir.z, 0.0f);

      if (help > 0.0f && lacking > 0.0f)
        a = a + worldUp * (lacking * help);
    }

    v = v + a * dt;

    // ---- the cap (d3d9.vrJetTopSpeed), counted for the log
    float speed = vrLength(v);
    g_commanded = speed;

    if (speed > g_topSpeed) {
      v = v * (g_topSpeed / speed);
      g_cappedFor += dt;
    }

    // ---- the ground: the wheels (gear down) or the belly
    const bool touching = clearance < 0.10f && v.z <= 0.5f;

    if (touching) {
      const float sink = std::max(0.0f, -v.z);
      const float slide = std::hypot(v.x, v.y);

      if (!g_onGroundWas) {
        out.touchdown = true;
        out.sink = sink;
        Logger::info(str::format("VR: Jet flight: touched down ", gearDown ? "on its wheels" : "ON ITS BELLY (gear up)", " at ", sink, " m/s down, ", slide,
          " m/s along; wheels ", g_clear[0], " / ", g_clear[1], " / ", g_clear[2], " m", sink > SinkHard ? ": HARD" : ""));
        haptic(0, 0.6f);
        haptic(1, 0.6f);
      }

      if (!g_onGroundWas && ((gearDown && sink > SinkCrash) || (!gearDown && (slide > BellyCrash || sink > 3.0f)))) {
        Logger::info(str::format("VR: Jet flight: CRASH: ", gearDown ? str::format(sink, " m/s down on the wheels (", SinkCrash, " at most)")
                                                                  : str::format("the belly at ", slide, " m/s along, ", sink, " m/s down"), ": it explodes"));
        out.destroy = true;
      }

      v.z = std::max(v.z, 0.0f);

      if (clearance < 0.0f)
        v.z += std::min(-clearance * 4.0f, 3.0f);   // sunk in: lifted out

      const float k = std::exp(-(g_state.vtol ? 2.0f : 0.4f) * dt);
      v.x *= k;
      v.y *= k;
    }

    g_onGroundWas = touching;
    g_state.onGround = touching && gearDown;

    // ---- its pose moves toward the hover's / the wings'
    {
      const float poseWas = g_state.vtolShare;
      const float target = g_state.vtol ? (g_go ? 0.35f : 1.0f) : 0.0f;   // 05/12 C: the nozzles swing back while it goes out
      const float stepShare = dt / TransitionTime;
      g_state.vtolShare = g_state.vtolShare < target ? std::min(target, g_state.vtolShare + stepShare) : std::max(target, g_state.vtolShare - stepShare);
      const bool gear = g_state.vtolShare > 0.6f || lowGear;   // 06/12 corrected

      if (g_backing && (!g_state.vtol || g_go)) {
        g_backing = false;
      } else if (g_backing && g_state.vtolShare >= 0.999f) {
        g_backing = false;
        Logger::info(str::format("VR: Jet flight: the way back to the hover done at ", g_state.speed, " m/s (it started at ", g_backFrom, "): it hovers, the sticks free"));
      }

      if (gear != g_gearWas) {
        g_gearWas = gear;
        Logger::info(str::format("VR: Jet: the gear ", gear ? "DOWN" : "UP", " (the pose ", int(g_state.vtolShare * 100.0f), " % hover",
          lowGear ? str::format("; held down: the ground ", clearance, " m under the wheels") : std::string(), ")"));
        vrAudioOnce(26, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_sf_ds_machine_airlock_close_01_02.wav", -8.0f, gear ? 0.9f : 1.1f);
      }

      if ((poseWas > 0.99f && g_state.vtolShare <= 0.99f) || (poseWas < 0.01f && g_state.vtolShare >= 0.01f))
        Logger::info(str::format("VR: Jet: the nozzles start to swing ", g_state.vtolShare < poseWas ? "back (to the wings)" : "down (to the hover)"));
    }
    g_state.speed = vrLength(v);
    g_state.climb = v.z;

    // ---- the stall's buzz on the stick's hand
    g_stallBuzz -= dt;

    if (g_state.stall && g_stallBuzz <= 0.0f) {
      g_stallBuzz = 0.25f;
      haptic(1, 0.2f);
    }

    // ---- the log: 5 s
    g_logClock += dt;

    if (g_logClock >= 5.0f) {
      Logger::info(str::format("VR: Jet flight: ", g_state.vtol ? (g_go ? "VTOL (hover, going out)" : "VTOL (hover)") : vrJetArcade() ? "wings (arcade)" : "wings (physical)",
        g_leverHeld ? ", lever in the hand" : "", ", pose ", int(g_state.vtolShare * 100.0f), " % hover; throttle ",
        g_state.throttle, g_state.boost ? " BOOST" : "", g_leverHover ? " (lever = collective)" : "", "; sticks pitch ", in.sticks[0], " yaw ", in.sticks[1], " roll ",
        in.sticks[2], " lift ", lift, "; speed ", g_state.speed, " m/s (asked ", g_commanded, ", XRE moved ", in.movedSpeed, " along the ground, climb ", in.movedClimb,
        "), climb ", v.z, " m/s; alpha ", g_state.alpha, " deg, ", g_state.load, " g", g_state.stall ? " STALL" : "", "; floor ", h, " m, wheels ",
        g_clear[0], " / ", g_clear[1], " / ", g_clear[2], " m; capped ", g_cappedFor, " s (", g_topSpeed, " m/s); cells crossed ", g_cellChanges,
        ", longest frame ", int(g_worstDt * 1000.0f), " ms"));
      g_logClock = 0.0f;
      g_worstDt = 0.0f;
      g_cappedFor = 0.0f;
      g_cellChanges = 0;
    }

    out.velocity = v * u;
    return out;
  }


  bool vrJetPoint(const char* name, VrVector3& at) {
    auto it = g_points.find(name);

    if (it == g_points.end())
      return false;

    at = it->second;
    return true;
  }


  void vrJetDress(uintptr_t root, bool parked) {
    if (!root)
      return;

    struct Seen { uintptr_t node; const char* name; };
    struct Target { float r[9]; float t0, t1; bool vtol; VrVector3 hinge; bool hasHinge; };
    std::vector<Seen> nodes;
    std::unordered_map<std::string, Target> targets;
    bool airframe = false;

    vrVisitGameObjects(root, 8, [&] (uintptr_t node, uint32_t depth) {
      const char* name = nameOf(node);

      if (!name)
        return;

      if (depth == 0 && std::strcmp(name, "AirframeVR") == 0)
        airframe = true;

      const char* at = std::strchr(name, '@');

      if (!at) {
        nodes.push_back({ node, name });
        return;
      }

      std::string base(name, at - name);
      Target& t = targets[base];

      if (std::strncmp(at, "@vtol@", 6) == 0) {
        std::memcpy(t.r, reinterpret_cast<const void*>(node + VrGame::ObjectLocalRotation), sizeof(t.r));
        t.t0 = float(std::atof(at + 6));
        const char* second = std::strchr(at + 6, '@');
        t.t1 = second ? float(std::atof(second + 1)) : 1.0f;
        t.vtol = true;
      } else if (std::strcmp(at, "@hinge") == 0) {
        float m[9];
        std::memcpy(m, reinterpret_cast<const void*>(node + VrGame::ObjectLocalRotation), sizeof(m));
        t.hinge = unit({ m[2], m[5], m[8] }, { 1.0f, 0.0f, 0.0f });
        t.hasHinge = true;
        g_hingeByName[base] = t.hinge;   // 05/12 C
      }
    });

    // the points (fnvvr_pt_*, the airframe's root's children): units from its eye point
    if (airframe) {
      for (const Seen& s : nodes) {
        if (std::strncmp(s.name, "fnvvr_pt_", 9) == 0)
          g_points[s.name] = field<VrVector3>(s.node, VrGame::ObjectLocalTranslation);
      }

      if (!g_pointsSaid && !g_points.empty()) {
        g_pointsSaid = true;
        Logger::info(str::format("VR: Jet: its NIF's points read: ", g_points.size(), " (wheels, hands, guns, rails, HUD, camera...); ", targets.size(),
                                 " moving parts with poses / hinges"));
      }
    }

    if (!g_anim)
      return;

    // 05/12 C ("nao fecha a porta dele"): the canopy shuts after boarding (30 degrees a second, its servo heard), open again once parked
    static uint32_t s_seenSteps = 0;
    const bool flyingNow = parked && g_dressSteps != s_seenSteps;   // a parked copy drawn while the jet flies: the canopy left alone

    if (parked)
      s_seenSteps = g_dressSteps;

    if (parked && !flyingNow) {
      if (g_canopyDeg > -44.0f && g_canopySaid)
        Logger::info("VR: Jet: the canopy OPEN (parked)");

      g_canopyDeg = -45.0f;
      g_canopySaid = false;
      g_canopyClosing = false;
    } else if (!parked && g_canopyDeg < 0.0f) {
      if (!g_canopyClosing) {
        g_canopyClosing = true;
        Logger::info("VR: Jet: the canopy closing (boarded)");
        vrAudioOnce(26, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_sf_ds_machine_airlock_close_01.wav", -4.0f, 1.0f);
      }

      g_canopyDeg = std::min(0.0f, g_canopyDeg + 30.0f * std::clamp(g_dressDt, 0.0f, 0.1f));

      if (g_canopyDeg >= 0.0f && !g_canopySaid) {
        g_canopySaid = true;
        Logger::info("VR: Jet: the canopy SHUT");
      }
    }

    const float fShare = parked ? 1.0f : g_state.vtolShare;
    const bool flame = !parked && (g_state.vtol ? fShare > 0.9f : g_state.throttle > 0.85f);

    for (const Seen& s : nodes) {
      const std::string name = s.name;
      auto tg = targets.find(name);
      const bool isFlame = name == "fj_flame" || name == "fj_flame_boost";
      const bool isLever = name == "fnvvr_throttle";
      float degrees = 0.0f;
      const bool surface = surfaceAngle(name, fShare, parked, degrees);

      // 05/12 C: a part with no hinge marker in this model (the cabin's canopy glass) turns on the airframe's hinge of the same name
      if (surface && (tg == targets.end() || !tg->second.hasHinge)) {
        auto known = g_hingeByName.find(name);

        if (known != g_hingeByName.end()) {
          Target& made = targets[name];
          made.hinge = known->second;
          made.hasHinge = true;
          tg = targets.find(name);
        }
      }

      if (tg == targets.end() && !isFlame && !isLever && !surface)
        continue;

      // its rest as read the first time (the NIF's own)
      auto rest = g_rest.find(s.node);

      if (rest == g_rest.end() || rest->second.name != name) {
        Rest r;
        std::memcpy(r.r, reinterpret_cast<const void*>(s.node + VrGame::ObjectLocalRotation), sizeof(r.r));
        r.t = field<VrVector3>(s.node, VrGame::ObjectLocalTranslation);
        r.name = name;
        rest = g_rest.insert_or_assign(s.node, r).first;
      }

      if (isFlame) {
        bool show = name == "fj_flame" ? flame : (flame && g_state.boost);
        uint32_t flags = field<uint32_t>(s.node, VrGame::ObjectFlags);
        flags = show ? (flags & ~VrGame::ObjectFlagAppCulled) : (flags | VrGame::ObjectFlagAppCulled);
        std::memcpy(reinterpret_cast<void*>(s.node + VrGame::ObjectFlags), &flags, sizeof(flags));
        continue;
      }

      if (isLever) {
        // slides along its own forward: 15 cm from back to front, the hover's 0.5 in the middle
        VrVector3 t = rest->second.t + VrVector3 { 0.0f, (parked ? 0.0f : (g_state.throttle - 0.5f)) * 0.15f * VrGameUnitsPerMetre, 0.0f };
        std::memcpy(reinterpret_cast<void*>(s.node + VrGame::ObjectLocalTranslation), &t, sizeof(t));
        continue;
      }

      float m[9];
      std::memcpy(m, rest->second.r, sizeof(m));

      if (tg != targets.end() && tg->second.vtol) {
        const Target& t = tg->second;
        const float share = std::clamp((fShare - t.t0) / std::max(t.t1 - t.t0, 1e-3f), 0.0f, 1.0f);
        slerp(rest->second.r, t.r, share, m);
      }

      if (surface && tg != targets.end() && tg->second.hasHinge && degrees != 0.0f) {
        float turned[9];
        turnAbout(tg->second.hinge, degrees * Deg, m, turned);
        std::memcpy(m, turned, sizeof(m));
      }

      std::memcpy(reinterpret_cast<void*>(s.node + VrGame::ObjectLocalRotation), m, sizeof(m));
    }
  }


  bool vrJetStickFlying(const VrHeliHands& in, const VrJetFrame& frame, const VrVector3& shift, float size, bool on, float dt,
                        VrHeliSticks& out, bool pin[2], VrVector3 pinAt[2]) {
    out = VrHeliSticks { };
    static bool s_grip[2] = { }, s_taken[2] = { };
    static VrVector3 s_start[2] = { }, s_startRight = { };
    static float s_startLever = 0.5f;
    static float s_buzz[2] = { }, s_logClock = 0.0f;

    // the flight's own pulses (the hover on/off, a touchdown, the stall) whether a hand holds anything
    for (uint32_t h = 0; h < 2; h++) {
      out.haptic[h] = g_haptic[h];
      g_haptic[h] = 0.0f;
      pin[h] = false;
    }

    VrVector3 handle[2];
    const bool known = vrJetPoint("fnvvr_pt_hand_l", handle[0]) && vrJetPoint("fnvvr_pt_hand_r", handle[1]);

    if (!on || !known || !vrJetStickFlyingOn()) {
      for (uint32_t h = 0; h < 2; h++) {
        if (s_taken[h])
          Logger::info(str::format("VR: Jet sticks: the ", h ? "side-stick" : "throttle", " let go (not flying free now)"));

        s_taken[h] = s_grip[h] = false;
      }

      g_leverHeld = false;
      return false;
    }

    const float u = VrGameUnitsPerMetre;
    auto local = [&] (const VrVector3& p) { VrVector3 d = p - frame.eyes; return VrVector3 { vrDot(d, frame.right), vrDot(d, frame.forward), vrDot(d, frame.up) }; };
    auto localDir = [&] (const VrVector3& d) { return VrVector3 { vrDot(d, frame.right), vrDot(d, frame.forward), vrDot(d, frame.up) }; };
    auto axis = [] (float metres, float full, float dead) {
      float a = std::abs(metres) < dead ? 0.0f : (metres - std::copysign(dead, metres)) / (full - dead);
      return std::clamp(a, -1.0f, 1.0f);
    };

    for (uint32_t h = 0; h < 2; h++) {
      const VrVector3 at = shift + handle[h] * size;
      const VrVector3 world = frame.eyes + frame.right * at.x + frame.forward * at.y + frame.up * at.z;
      const bool grip = in.grip[h] && in.tracked[h];
      const VrVector3 hand = local(in.pose[h].position);

      if (grip && !s_grip[h] && !s_taken[h] && vrLength(in.pose[h].position - world) < 0.15f * u) {
        s_taken[h] = true;
        s_start[h] = hand;

        if (h == 1) {
          s_startRight = localDir(in.pose[h].right);
        } else {
          if (g_state.vtol)
            g_state.throttle = 0.5f;   // 05/12 B: taken in the hover: its middle is the height held

          s_startLever = g_state.throttle;
        }

        out.haptic[h] = std::max(out.haptic[h], 0.4f);
        Logger::info(str::format("VR: Jet sticks: the ", h ? "side-stick taken by the right hand" : "throttle taken by the left hand", " (",
          int(vrLength(in.pose[h].position - world) / u * 100.0f), " cm from its grip)"));
      } else if (!grip && s_taken[h]) {
        s_taken[h] = false;
        Logger::info(str::format("VR: Jet sticks: the ", h ? "side-stick let go (the thumbstick again)" : "throttle let go (it stays at ", g_state.throttle, ")"));
      }

      s_grip[h] = grip;
      out.taken[h] = s_taken[h];

      if (h == 0)
        g_leverHeld = s_taken[0];

      if (!s_taken[h])
        continue;

      const VrVector3 moved = (hand - s_start[h]) * (1.0f / u);
      float deflection = 0.0f;

      if (h == 1) {
        // a side-stick: short throws (6 cm), the wrist's twist the rudder
        out.roll  = axis(moved.x, 0.06f, 0.006f);
        out.pitch = axis(moved.y, 0.06f, 0.006f);
        const VrVector3 now = localDir(in.pose[h].right);
        float twist = std::atan2(s_startRight.x * now.y - s_startRight.y * now.x, s_startRight.x * now.x + s_startRight.y * now.y);
        out.yaw = axis(-twist, 0.52f, 0.07f);
        deflection = std::max({ std::abs(out.roll), std::abs(out.pitch), std::abs(out.yaw) });
        pinAt[h] = world + frame.right * (out.roll * 0.04f * u) + frame.forward * (out.pitch * 0.04f * u);
      } else {
        // the throttle lever: 15 cm from idle to full, from where it was when taken; pushed past its end, the boost (wings)
        const float raw = s_startLever + moved.y / 0.15f;
        g_state.throttle = std::clamp(raw, 0.0f, 1.0f);
        g_leverHover = g_state.vtol;
        out.lift = raw > 1.05f && !g_state.vtol ? 1.0f : 0.0f;   // read as the boost's push by the step (the lever at its end)
        deflection = raw > 1.05f ? 1.0f : 0.2f;
        pinAt[h] = world + frame.forward * ((g_state.throttle - s_startLever) * 0.15f * u);
      }

      pin[h] = true;
      s_buzz[h] -= dt;

      if (s_buzz[h] <= 0.0f && out.haptic[h] <= 0.0f) {
        s_buzz[h] = 0.1f;
        out.haptic[h] = 0.04f + 0.22f * deflection + (deflection >= 0.999f ? 0.2f : 0.0f);
      }
    }

    s_logClock += dt;

    if ((s_taken[0] || s_taken[1]) && s_logClock >= 5.0f) {
      s_logClock = 0.0f;
      Logger::info(str::format("VR: Jet sticks: side-stick ", s_taken[1] ? str::format("pitch ", out.pitch, " roll ", out.roll, " yaw (twist) ", out.yaw) : std::string("free"),
        "; throttle ", s_taken[0] ? str::format(g_state.throttle) : std::string("free")));
    }

    return s_taken[0] || s_taken[1];
  }

}
