#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 29/11 (user: "import this car the way you did the airplanes, but it is a car"): the Halo Warthog drawn as another car
   *
   * d3d9.vrCarModel on and the VR menu's Veiculos row "Warthog: modelo" on a model other than the Warthog itself: our NIF
   * (Meshes\FNVVR\Carro\CarroBarbieVR.nif, built by fnvvr-aviao\scripts\barbie_*.py, the Warthog's own axes: X right, Y forward, Z up,
   * origin on the ground under the car's centre) is copied once and hung on the Warthog's WHBodyLift (the visible body: the mod's
   * suspension rolls and pitches it), 7.5 units down (its rest height over the body's ground, Skeleton.nif), at its real size. Every
   * piece of geometry of the Warthog (body, wheels, turret, lamp glows) is culled, its nodes and its collision (the physics, the
   * driving) untouched; shown again when the Warthog itself is chosen. The driver's seat point and the wheel's grab point of
   * vr_warthog_diag.cpp become our BarbieDriverSeat / BarbieSteering / BarbieWheelRim. Its wheels turn with the car's speed, the front
   * ones and the steering wheel with the wheel held by the hands. Logs "VR: Car model:".
   */
  void vrCarModelConfigure(bool on, float seatForward, float seatUp);
  /// stage 2: d3d9.vrCarModelGroundFit (our wheels on the Warthog's own wheels' ground)
  void vrCarModelGroundConfigure(bool on);
  /// 29/11: d3d9.vrCarModelScale (1.25): the car model drawn larger about its ground origin
  void vrCarModelScaleConfigure(float scale);
  /// 30/11: the buggy (menu row value 2): d3d9.vrCarModelBuggyScale / BuggySeatForward / BuggySeatUp; d3d9.vrCarModelSounds (each car its engine)
  void vrCarModelBuggyConfigure(float scale, float seatForward, float seatUp, bool sounds);
  /// 29/11 stage 18: world heights of the cushion's top, the windshield's top, the wheel's centre (game units)
  bool vrCarModelHeights(float& cushion, float& screenTop, float& wheelCentre);

  /// Once a frame in game, on the game's thread (from vrWarthogDiagTick), with the Warthog's root (0 when it has no 3D)
  void vrCarModelTick(float dt, uintptr_t carRoot);

  /// Our model on the Warthog now
  bool vrCarModelActive();
  void vrCarModelLoading();   // stage 28: a load (vr_warthog_diag vrWarthogLoading)

  /// 30/11: d3d9.vrCarModelNoPick: our model's world bound moved out of the game's activation pick (a NiPick that tested every
  /// triangle of the worn car each frame: 1.8-2.0 ms of the game's thread in the c097 log) around that one call, put back after it
  void vrCarModelNoPickConfigure(bool on);

  /// Our driver's seat point (pelvis), wheel centre and a point on its rim: 0 when the Warthog is drawn as itself
  uintptr_t vrCarModelSeatNode();
  /// 30/11: the worn model's seated legs (thighs up, shins forward, back leaned; degrees) and its floor's world height (units)
  bool vrCarModelSeatPose(float& thighDeg, float& shinDeg, float& reclineDeg, float& floorZ);
  uintptr_t vrCarModelWheelNode();
  uintptr_t vrCarModelWheelRim();

}
