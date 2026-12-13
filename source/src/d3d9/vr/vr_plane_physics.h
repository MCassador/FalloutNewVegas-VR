#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 04/12 (user: "pull some physics into OUR planes copying from New Vegas Drivables: COLLISION, LANDING the plane, the WHEELS
   * coming out of the plane to land (retractable landing gear)"; analysis in fnv-re\avioes-comparacao.md). Our airplanes are the P-51
   * Mustang Flight NV mod's flight (its Physics.gek / Ground.gek: lift, stall, flaps, 3 wheel rays, 7 hull rays, gear G, brakes Space)
   * drawn as our models (Stearman, Maule, Biplano, SF.260, Junkers). Since 21/11 FNVVR forgave every impact (p51Bounce in vr_aircraft.cpp:
   * a wheel impact = a perfect landing with the gear forced down and the hull given back; a hull hit bounced; the mod's ini crash speed
   * 200 kt). Here the consequences, as Drivables' rules (its PlaneCrash kSafeSpeed / kWreckSpeed, LandingDamage, PlaneArcade::Belly,
   * "GEAR UP / LOWER BEFORE LANDING", "SINK RATE", "STALL WARNING"), reimplemented (Drivables ships no source; nothing copied):
   *
   * - d3d9.vrPlaneLandingRules (True; replaces p51Bounce): a soft touch (the mod's own: sinking under 3.5 m/s, gear down, bank under
   *   ~32 deg, nose not down) rolls out as the mod does. The mod's wheel impact (impact 1) is judged: sinking at or over
   *   d3d9.vrPlaneCrashSinkMs (7 m/s world, ~1380 ft/min), banked over 60 deg or nose down over 27 deg at 20 kt or more, or gear up
   *   at 70 kt / 5 m/s or more = CRASH (the mod's Crash.gek: its fireball of base-game effects, the pilot killed, as the mod always did);
   *   gear up otherwise = BELLY landing (slides, engine stopped, 30 hull, no rollout); gear down otherwise = HARD landing (rolls on at its
   *   speed, engine kept, 8 + 6 per m/s over 3.5 hull). A hull ray hit (impacts 10-16): at d3d9.vrPlaneWreckKnots (60 kt) or more = CRASH,
   *   under 20 kt a scrape (stopped, engine kept, 5 hull), between = a bounce (half its speed, the hull's loss kept). Logs
   *   'VR: Plane physics: landing' / 'crash' / 'belly' / 'hull hit'.
   * - d3d9.vrPlaneLookAhead (True): each frame six rays from our model's nose, tail, wing tips, top and nose-bottom along the velocity, one
   *   frame and a half ahead + 0.5 m (the P-51 mod's 7 hull rays are the P-51's shape, not our models'); a solid hit (not the P-51's own
   *   box) = a crash at the wreck speed, else stopped with damage. One more ray from the nose 4 s ahead (max 140 m: the Havok ray's
   *   150 m cap) only WARNS (haptic). Logs 'VR: Plane physics: ahead'.
   * - d3d9.vrPlaneGearAnim (True): our models' gear nodes FNVVRGearL / R / N (fnvvr-aviao\scripts\trem_pouso_nif.py splits them out of
   *   the meshes) folded inward 90 deg and shrunk as the mod's gear position (its state [16], 1.8 s), hidden when up. Log 'VR: Plane
   *   physics: gear'. Gear: A (the mod's G) or X + left trigger (d3d9.vrPlaneGearChord, Drivables' layout).
   * - d3d9.vrPlaneGearWarning (True): gear up, under 30 m, under 60 kt and sinking = a haptic pulse + a vanilla UI sound each second;
   *   stalled in the air = a haptic buzz. Touchdown / lift-off logged with sink rate and speed.
   * - d3d9.vrPlaneBrakeTrigger (True): on the ground the left trigger brakes (the mod's Space; in the air it stays its turbo, Shift).
   */
  void vrPlanePhysicsConfigure(bool landingRules, bool lookAhead, bool gearAnim, bool gearWarning, bool brakeTrigger, bool gearChord,
    float crashSinkMs, float wreckKnots);

  /// The landing rules on (vr_aircraft.cpp then skips its old p51Bounce)
  bool vrPlaneLandingRules();
  bool vrPlaneBrakeTrigger();
  bool vrPlaneGearChord();

  /// Each frame from VrAircraft::update with the P-51 (its roll node, our model's node or 0): the mod's state read, the rules, the rays
  void vrPlanePhysicsFrame(uintptr_t player, uintptr_t roll, uintptr_t model, bool piloting, float dt);

  /// From stearmanDress before our model is placed (its update moves the gear nodes with it)
  void vrPlaneGearPose(uintptr_t model, bool piloting);

  /// The P-51 on its wheels (or belly) on the ground, as the mod's state said last frame
  bool vrPlaneOnGround();

  /// The pulses asked this frame (both hands), for the renderer's backend
  bool vrPlanePhysicsHaptics(float amp[2], float& seconds);

}
