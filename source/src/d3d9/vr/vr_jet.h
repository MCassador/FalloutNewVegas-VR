#pragma once

#include <cstdint>

#include "vr_aircraft.h"
#include "vr_types.h"

namespace dxvk {

  // 05/12 (user: "the jet, with all its physics"): a VTOL fighter as the XRE Vertibird's model 14, only on the user's PC (its NIFs are
  // in MO2's 'FNVVR Jato PESSOAL (NAO PUBLICAR)', never packaged; no file of it is named here). Our own flight on top of the XRE free
  // flight: wings (lift with the speed squared, parasite and induced drag, stall), thrust and a boost; an automatic VTOL hover when slow
  // and low (its nozzle, fan doors and gear moved by the poses kept IN its NIF: '<node>@vtol@t0@t1' and '<node>@hinge' markers); three
  // wheels on the ground; the stick and the throttle in the hands. Only the model 14: the helicopters and the Vertibird are untouched.
  constexpr uint32_t VrJetModel = 14;

  inline bool vrJetIs(uint32_t model) { return model == VrJetModel; }

  /// The keys (d3d9.vrJet*): see vr_system.cpp
  void vrJetConfigure(bool flight, bool stickFlying, int32_t sensitivity, bool invertPitch, bool autoVtol, float vtolSpeed, float vtolHeight,
                      float topSpeed, bool animations);

  /// 05/12 B: the game's arcade feel (default) or the physical model; its HUD (on, size %, its top's degrees under the sight line)
  void vrJetConfigureMore(bool arcade, bool hud, int32_t hudSize, int32_t hudDrop);
  /// 06/12: the hover on the left stick (d3d9.vrJetHoverLeftStick); the right stick's click asks the hover
  void vrJetConfigureControls(bool leftStickHover);
  bool vrJetHoverLeftStickOn();
  void vrJetHoverRequest();
  bool  vrJetArcade();
  bool  vrJetHudOn();
  float vrJetHudSize();
  float vrJetHudDrop();
  bool  vrJetArcadeKey();
  bool  vrJetHudKey();
  int32_t vrJetHudSizeKey();
  int32_t vrJetHudDropKey();

  /// The VR menu's rows win when chosen (-1 = not chosen): vrOptionsJetChoice
  bool  vrJetFlightOn();
  bool  vrJetStickFlyingOn();
  float vrJetSensitivity();
  bool  vrJetInvertPitch();
  bool  vrJetAutoVtol();
  bool  vrJetStickFlyingKey();
  int32_t vrJetSensitivityKey();
  bool  vrJetInvertPitchKey();
  bool  vrJetAutoVtolKey();

  /// The pilot's frame: the eyes (game units) and the aircraft's axes
  struct VrJetFrame {
    VrVector3 eyes, right, forward, up;
  };

  struct VrJetStepIn {
    VrJetFrame frame;               // the eyes and the free flight's axes
    VrVector3  velocity;            // units/s (XRE's, as read this frame)
    float      floor = 0.0f;        // units: XRE's floor reading (its skids = our wheels' height)
    float      sticks[4] = { };     // pitch (forward = nose down), yaw (right), roll (right), lift (up): -1..1
    bool       assistDown = false;  // B's landing going on
    float      movedSpeed = 0.0f;   // m/s along the ground, measured from the drawn pose (what XRE really moved)
    float      movedClimb = 0.0f;   // m/s
    uintptr_t  cell = 0;            // the player's parent cell (its changes counted for the log)
    VrVector3  shift;               // the model's eye point from the eyes (units) and its size: the NIF's points placed with them
    float      size = 1.0f;
    float      dt = 0.0f;
  };

  struct VrJetStepOut {
    VrVector3 velocity;             // units/s to XRE
    bool      destroy = false;      // a crash: it explodes (the caller sets XRE's globals)
    bool      touchdown = false;    // the first frame on the ground: the hull's touchdown rule (vr_aircraft.cpp)
    float     sink = 0.0f;          // m/s down then
  };

  /// One step of the jet's flight (in free flight)
  VrJetStepOut vrJetStep(const VrJetStepIn& in);

  /// The attitude's rates (deg/s at the stick's end) and easing; the sticks as they act (in the hover a pull is a climb, not a nose up)
  void vrJetRates(float& pitch, float& yaw, float& roll, float& pitchMax, float& yawMax, float& rollMax, float& ease);

  /// After the rates turned it: the hover's tilt kept within reach and levelled with the sticks let go, the nose following the way it
  /// flies (no sideslip), a stall's nose drop, the ground's slope on the wheels
  void vrJetAttitude(VrVector3& forward, VrVector3& up, VrVector3& right, const VrVector3& velocityUnits, float dt);

  /// Not flown free (landed, XRE's take-off or landing, not in it): the hover's pose (gear down), the throttle at the hover's
  void vrJetIdle(float dt);

  /// Its drawn parts: the gear, doors and nozzle by the hover's share, the control surfaces by the sticks, the throttle lever, the
  /// flames, the canopy (open parked). Called on each of its shells (in flight and parked) before they are placed
  void vrJetDress(uintptr_t root, bool parked);

  /// A point of its NIF (fnvvr_pt_*, units from its eye point), once its airframe has been seen
  bool vrJetPoint(const char* name, VrVector3& at);

  /// The side-stick (right hand) and the throttle (left hand) taken in the hands, as the helicopters' cyclic / collective
  bool vrJetStickFlying(const VrHeliHands& in, const VrJetFrame& frame, const VrVector3& shift, float size, bool on, float dt,
                        VrHeliSticks& out, bool pin[2], VrVector3 pinAt[2]);

  /// What the cockpit shows / the log says
  struct VrJetState {
    bool  vtol = true;              // the hover (else the wings)
    float vtolShare = 1.0f;         // 0 wings .. 1 hover (the gear down from ~0.6)
    float throttle = 0.5f;
    bool  boost = false;
    bool  stall = false;
    bool  onGround = false;
    float speed = 0.0f, climb = 0.0f, alpha = 0.0f, load = 1.0f;   // m/s, m/s, degrees, g
    bool  arcade = true, going = false, leverHeld = false;            // 05/12 B
  };

  VrJetState vrJetState();

}
