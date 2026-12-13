#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 18/11 (user: "Fallout 4's power armor in New Vegas"; stage 2 of C:\src\fnv-re\armadura-atomica-plano.md): the game's own
   *        power armor (any ARMO with the Power Armor flag, TESBipedModelForm +0x70, its flags at +0x78 bit 0x20) left standing in the
   *        world and got into again
   *
   * Getting out (the VR menu, tab Corpo, "Armadura atomica: Sair"): the body piece worn (and a power helmet worn) is taken off and put
   * in the world 1 m behind the player as the game's own item reference (PlaceAtMe, its condition kept with SetCurrentHealth), marked
   * with the JIP AuxVar "FNVVRPowerArmor" (kind, heading, spot), so that it is found again after a load (GetFirstRef 24). The layer draws
   * it standing: a copy of the armour's own biped model (its bind pose, arms a little apart), upright at the spot, hung on the item's 3D
   * with the item's own lying model hidden; nothing of it goes to the save but the item and its AuxVar.
   *
   * Getting in: both hands within d3d9.vrPowerArmorReach of its chest and both grips held d3d9.vrPowerArmorHoldSeconds: the item is
   * taken back (AddItem + Disable + MarkForDelete, its condition kept) and worn (EquipItem), its helmet too when it has one. The game
   * refuses power armor without the training (PlayerCharacter +0x7C7, Actor::EquipObject 0x0088C830): asked first, refused here.
   *
   * Key d3d9.vrPowerArmorEnter (True). Logs "VR: PowerArmor: ...". Nothing of TitanFallout's BT nor of Titans of the New West.
   */
  void vrPowerArmorConfigure(bool on, float reachMetres, float holdSeconds, float behindMetres);

  /**
   * \brief 18/11 stage 2b (user: "click and it opens to get in", as in Momus Digital's video): the parked armour's back (the torso's back
   *        plate and the helmet's back half, cut from its own model by C:\src\fnv-re\armadura\split_pa.py into Meshes\fnvvr\pa\<name>_f.nif /
   *        _b.nif) lifts on a hinge at the top. A hand at its back or shoulders with a new grip / trigger press, or the right hand pointing at
   *        it with A, opens or closes it; open, walking in (the head inside its torso for d3d9.vrPowerArmorWalkInSeconds) closes it and wears
   *        it; away for d3d9.vrPowerArmorCloseAwaySeconds it closes. Getting out leaves it open behind. Without the cut models it is drawn whole
   *        (no opening). Keys d3d9.vrPowerArmorOpen (True), OpenDegrees 100, OpenSeconds 0.6, CloseSeconds 0.4, WalkIn (True),
   *        TwoHandEnter (True: the old gesture), CloseAwaySeconds 3
   */
  void vrPowerArmorOpenConfigure(bool open, float degrees, float openSeconds, float closeSeconds, bool walkIn, float walkInSeconds,
    bool twoHand, float closeAwaySeconds);

  /**
   * \brief 18/11 stage 2c (user: "get out and in with A, no menu; better animation"): A at a parked one (looked at from near, pointed at, or
   *        its item under the activation) opens it, A again slides the player in (d3d9.vrPowerArmorGlideSeconds), it shuts and is worn;
   *        wearing one, A held d3d9.vrPowerArmorExitHoldSeconds with the right hand empty and nothing to activate gets out: it opens where
   *        you stand and you slide d3d9.vrPowerArmorExitPush m out of its back. Arms / legs open d3d9.vrPowerArmorArmsDegrees /
   *        LegsDegrees, the helmet rises d3d9.vrPowerArmorHelmetLift; the Securitron's plate sounds (d3d9.vrPowerArmorSounds)
   */
  void vrPowerArmorMoveConfigure(bool aButton, float exitHoldSeconds, float glideSeconds, float exitPushMetres, float armsDegrees,
    float legsDegrees, float helmetLiftMetres, bool sounds, float gazeMetres);

  struct VrPowerArmorInput {
    /// In game on foot: no menu, no V.A.T.S., not piloting, not riding
    bool      live       = false;
    bool      tracked[2] = { };
    /// The hands in the game world (game units) and where they point
    VrVector3 hand[2]    = { };
    VrVector3 aim[2]     = { };
    bool      grip[2]    = { };
    bool      trigger[2] = { };
    /// A (the right hand's Activate) as pressed
    bool      a          = false;
    /// The head (the eyes' middle) in the game world, and where it looks
    bool      headKnown  = false;
    VrVector3 head       = { };
    VrVector3 headFwd    = { };
    /// 18/11 stage 2c: what the game would activate now (TESObjectREFR*, 0 none); the right hand holds a weapon, an item or an object
    uintptr_t activateRef = 0;
    bool      rightBusy  = false;
    float     dt         = 0.0f;
  };

  /// What of this frame's input the power armour took (kept from the game and the rest of FNVVR)
  struct VrPowerArmorOutput {
    bool grip[2]    = { };
    bool trigger[2] = { };
    bool a          = false;
  };

  /// The renderer's frame (the game's main thread)
  VrPowerArmorOutput vrPowerArmorInput(const VrPowerArmorInput& in);
  /// The game's main loop (vr_climb.cpp's hook): getting in and out, finding and drawing the parked ones
  void vrPowerArmorOnMainLoop();
  /**
   * \brief 18/11 (user: "walk in third person in the power armour, as with BT"): wearing one, a short A tap (nothing to activate or
   *        aim at) asks for the third person; the renderer switches the game's view (PlayerCharacter::SetFirstPerson) and puts the camera
   *        d3d9.vrPowerArmorThirdBack m behind / ThirdUp m over the feet, eased, as the parachute's view from behind does. Off when it is
   *        taken off, with the Pip-Boy up, in a menu, the Titan, an aircraft or a parachute. Key d3d9.vrPowerArmorThirdPerson (True)
   */
  void vrPowerArmorThirdConfigure(bool on, float backMetres, float upMetres);
  bool vrPowerArmorThirdWanted();
  /// 18/11 (test of d20c: the camera under the ground boarding BT in the third person): in a vehicle the third person (and its 6 m stay) is dropped
  void vrPowerArmorThirdVehicle(const char* why);
  void vrPowerArmorThirdSetActive(bool on, const char* why);
  /// The view is the power armour's third person now (vr_stereo_parachute's vrParachuteThirdPerson says so too, for the body, head look, net)
  bool vrPowerArmorThirdActive();
  void vrPowerArmorThirdCamera(float& backMetres, float& upMetres);
  /**
   * \brief 18/11 (test of d699: "the character turns 100% with the camera", "late frames", "aim in third person", "the camera a bit off"):
   *        the camera's heading follows the body only past d3d9.vrPowerArmorThirdYawSlack degrees, at most ThirdYawRate degrees a second
   *        (the head looks around freely, the stick turns the body); the camera on the character's own place this frame (no lag across), its
   *        height eased (no walk bob); the right controller aims: its ray's hit (d3d9.vrPowerArmorThirdAim) is where the shots go from the
   *        character's gun (vr_weapon_hand's projectile hook), a dot drawn there (ThirdReticle), the character turned to it with a weapon out
   *        (ThirdFaceAim)
   */
  void vrPowerArmorThirdTuning(float yawSlackDeg, float yawRateDeg, bool aim, bool reticle, bool faceAim);
  void vrPowerArmorThirdYaw(float& slackRadians, float& rateRadians);
  /// The renderer's frame: the aim point of the right controller (hit or 150 m), shown or not
  void vrPowerArmorThirdSetAim(bool known, const VrVector3& at, bool weaponOut);
  /// For the projectile hook: the aim point while the third person is on and a weapon out (fresh: this or the last frame)
  bool vrPowerArmorThirdAim(VrVector3& at);
  /// 18/11: where the aim's line starts (past the character, on the right hand's ray / the scope's view)
  void vrPowerArmorThirdSetAimFrom(const VrVector3& from);
  bool vrPowerArmorThirdAimFrom(VrVector3& from);
  bool vrPowerArmorThirdAimOn();
  bool vrPowerArmorThirdReticleOn();
  /**
   * \brief 18/11 (test of daa2: shots off the dot, holsters, reload, controls on the left stick): the shot's spread taken out
   *        (d3d9.vrPowerArmorThirdNoSpread) and the bullet kept on its line after the game made it (checkShot, as the hand's shots); the
   *        holsters (and the back) work in this view without their spheres (ThirdHolsters); the game reloads by itself and with X
   *        (ThirdGameReload); the left stick walks AND turns the character toward where it points from the head (ThirdStickMove), the
   *        right stick snaps the camera 30 degrees; with a weapon out the character faces the aim and the left stick strafes;
   *        the camera over the right shoulder with a weapon out (ThirdShoulder m)
   */
  void vrPowerArmorThirdControls(bool noSpread, bool holsters, bool gameReload, bool stickMove, float shoulderMetres);
  bool vrPowerArmorThirdNoSpread();
  bool vrPowerArmorThirdHolsters();
  bool vrPowerArmorThirdGameReload();
  bool vrPowerArmorThirdStickMove();
  float vrPowerArmorThirdShoulder();
  bool vrPowerArmorThirdAimWeapon();
  /**
   * \brief 18/11 (test of 1b85: the camera bobbed with bumps / steps / jumps; the bullets odd; lie down; the draw played twice): the camera's
   *        height on a floor level that moves only after the character has stood 2 s on another one (more than ThirdFloorStep m off), then at
   *        a constant ThirdFloorSpeed m/s (a jump, a step, a bump: nothing); across it follows the character's filtered velocity (a push of a
   *        frame is not followed) and is pulled to it over 0.5 s (d3d9.vrPowerArmorThirdSteadyCamera). The real player lying down (the head under
   *        ThirdLieBelow m over the floor for 0.4 s) lays the character on the floor (the game's floor-sleep idle, kNVSE; ThirdLie)
   */
  void vrPowerArmorThirdCameraRules(bool steady, float floorStepMetres, float floorSpeed, bool lie, float lieBelowMetres);
  bool vrPowerArmorThirdSteady(float& floorStep, float& floorSpeed);
  bool vrPowerArmorThirdLieOn(float& below);
  /// The renderer: the real player lying (the main loop plays / stops the pose)
  void vrPowerArmorThirdLying(bool lying);

  /**
   * \brief 18/11 stage 2d (user: "it opens whole, the arms, the legs", "walk to it, turn, get in; walk out", "a short dark fade in the first
   *        person"): the limbs' back halves open as clamshells (Meshes\fnvvr\pa\<name>_lab/_rab/_llb/_rlb.nif; d3d9.vrPowerArmorLimbOpenDegrees);
   *        in the third person A at the open armour walks the character behind it, turns it and steps it in, getting out it walks out
   *        backwards and the third person stays near the parked armour (d3d9.vrPowerArmorThirdWalk); in the first person getting in / out
   *        darkens briefly (the game's FadeToBlack2s / FadeInFromBlack2s image space; d3d9.vrPowerArmorFade); in the third person the left
   *        trigger held with a weapon out is the first person (the VR scope there) until it is let go (d3d9.vrPowerArmorThirdScopeHold)
   */
  void vrPowerArmorExtraConfigure(float limbOpenDegrees, bool thirdWalk, bool fade, bool scopeHold);
  /// The third person's walk in / out: 0 none, 1 to behind the armour, 2 turning, 3 stepping in, 4 walking out backwards
  int vrPowerArmorThirdAuto(VrVector3& target, float& yaw);
  bool vrPowerArmorThirdScopeHoldOn();
  /// 18/11: the third person's scope panel (d3d9.vrPowerArmorThirdScope True; distance / size d3d9.vrPowerArmorThirdScopeDistance m, ThirdScopeDegrees)
  void vrPowerArmorThirdScopeConfigure(bool on, float distanceMetres, float halfDegrees);
  bool vrPowerArmorThirdScopeOn(float& distanceMetres, float& halfDegrees);
  /// 18/11 (test of 3ac6): the third person's heading turned by the gun's own offset so the gun faces the aim (d3d9.vrPowerArmorThirdGunFace True)
  void vrPowerArmorThirdGunConfigure(bool gunFace);

  /// The renderer: the heading the left stick asks for (radians), or none; the main loop turns the character to it
  void vrPowerArmorThirdMoveYaw(bool on, float yaw);

  /// The reticle: a small dot at the aim point (the game's primitive sphere, as the purple balls), radius in game units
  void vrPowerArmorThirdReticle(bool show, const VrVector3& at, float radius);

  /// The VR menu's row: get out of the power armor worn
  void vrPowerArmorRequestExit(const char* from);
  /// The VR menu's row's value: 0 one worn (get out), 1 none worn, 2 getting out, 3 off (d3d9.vrPowerArmorEnter False)
  uint32_t vrPowerArmorMenuState();
  /// A message for the HUD and a pulse since the last call
  bool vrPowerArmorTakeMessage(std::string& text, float& pulse);

  /**
   * \brief 18/11 (the PvP special "ARMADURA ATOMICA"): on the game's main loop, the body piece and the helmet given to the player and put
   *        down standing, open, \p metres in front of him and facing him (as getting out puts them, the lying item behind it, away from
   *        him); the Power Armor Training (PlayerCharacter +0x7C7) given if he had none (kept to be taken back). Logs "VR: PowerArmor: ..."
   */
  void vrPowerArmorPvpGrant(uint32_t bodyForm, uint32_t helmetForm, float metres);
  /// 18/11: the special over (death, the round's end, leaving): worn ones taken off and out of the inventory, the parked ones of these
  /// forms taken away, the training back as it was before the special
  void vrPowerArmorPvpRemove(uint32_t bodyForm, uint32_t helmetForm, const char* why);
  /// 18/11: a power armour body piece is worn now (the game's process says so)
  bool vrPowerArmorWornNow();

  /**
   * \brief 06/12 (user: "Titans of The New West 2.0", study in C:\src\fnv-re\titans-tnw2-analise.md; its behaviour only, none of its files):
   *        the armour's weight, only while a power armour is worn (the game's process +0x128):
   *        - d3d9.vrPowerArmorNoFallDamage (True): no fall damage (the character controller's fall start kept at the player while falling);
   *        - d3d9.vrPowerArmorImpact (True): landing from vrPowerArmorImpactMinDrop m (5) or more, a shockwave (vr_own_car's blast: radius
   *          vrPowerArmorImpactRadius 5 m + 2, damage ImpactDamage 65 + 110, PushActorAway ImpactForce 16 + 8 by the drop), the game's heavy
   *          landing sound, optionally the game's displacer explosion as the dust (ImpactBurst, False);
   *        - d3d9.vrPowerArmorStepRumble (True): a short pulse on both controllers at each stride on the ground and on a landing.
   *        Nothing changes the skeleton's scale, the weapon's or the camera. Logs "VR: PowerArmor: weight: ..."
   */
  void vrPowerArmorWeightConfigure(bool noFallDamage, bool impact, bool stepRumble, float impactMinDropMetres, float impactRadiusMetres,
    float impactDamage, float impactForce, bool impactBurst);
  /// vr_options.ini's PowerArmorNoFall / PowerArmorImpact / PowerArmorSteps (the VR menu's rows): -1 never chosen (the d3d9 keys rule), 0 off, 1 on
  void vrPowerArmorWeightMenu(int32_t noFall, int32_t impact, int32_t steps);
  bool vrPowerArmorNoFallDamageOn();
  bool vrPowerArmorImpactOn();
  bool vrPowerArmorStepRumbleOn();

  /**
   * \brief 06/12 (user: "the suit ready to use in the Y+A menu, where the cars and the BT are"): the vehicle menu's tab ARMADURA.
   *        The choices: every playable power armour body piece loaded (ARMO, flag 0x20, upper body, not "non-playable"), named by its form,
   *        each with its power helmet (by name: "... Armor" -> "... Helmet", else a helmet whose name ends the wanted one, else the same
   *        model folder), sorted by name, read once from the game's object list. Delivering one: on the main loop, the parked ones in the
   *        loaded cells go back to the inventory first (the game's pickup), then a new body piece and its helmet are placed standing and
   *        OPEN 1.6 m in front of the player, facing him (the item 1 m behind it), marked as any parked one (found again after a load);
   *        A at it slides him in. Nothing of his inventory nor of what he wears is touched. Refused (logged, told in the menu): the power
   *        armour off, in a PvP match (the special is bought there), wearing one, no Power Armor Training, not in the game on foot, no room.
   *        Logs "VR: PowerArmor: menu: ..."
   */
  struct VrPowerArmorChoice {
    uint32_t    body   = 0;
    uint32_t    helmet = 0;
    std::string name;
    std::string helmetName;
    bool        cut    = false;   // its cut models are there (Data\Meshes\fnvvr\pa): it opens
  };
  /// The choices (built once in game, never changed afterwards: the names' pointers stay valid)
  const std::vector<VrPowerArmorChoice>& vrPowerArmorChoices();
  /// The row's state: 0 ready; 1 ready, the parked one \p metres away goes back to the inventory first; -1 off (d3d9.vrPowerArmorEnter);
  /// -2 in a PvP match; -3 wearing one; -4 no training; -5 not in the game on foot; -6 no such choice
  int vrPowerArmorMenuStatus(uint32_t index, float& metres);
  /// The send-away row's state: 1 a parked one in the loaded cells (the nearest \p metres away), 0 none, -1 off
  int vrPowerArmorMenuParked(float& metres);
  void vrPowerArmorMenuDeliver(uint32_t index, const char* from);
  void vrPowerArmorMenuSendAway(const char* from);

  class VrPainter;
  class IVRBackend;
  class VrGameImages;
  struct VrGameCameraPose;

  /**
   * \brief 06/12 (user, two frames of a video: a Fallout 4 style dashboard low in the view inside the power armour): OUR dashboard (our own
   *        drawing, no third-party file): a compass of the chest's heading on top, the armour's condition (body and helmet, the game's
   *        values: the worn items' health over their forms') on the centre screen, round gauges for health (left) and action points
   *        (right) (the game's GetAV / GetPermanentActorValue). A runtime panel (as the aircraft instruments), low in front of the DRAWN chest
   *        (the body's shoulders this frame: it follows the body, not the head), facing the eyes. Only in the first person with a power
   *        armour worn, in the game on foot (no Pip-Boy, no menu, no vehicle, not the third person). d3d9.vrPowerArmorDash (False since 06/12: rejected; menu
   *        "Armadura: painel"), vrPowerArmorDashAhead 0.40 m, DashBelow 0.14 m (under the shoulders), DashWidth 0.46 m; menu
   *        "Armadura: altura do painel" (-10..+10 cm). Logs "VR: PowerArmor: dash: ..."; its CPU in the Stats key pa_dash_us
   */
  void vrPowerArmorDashConfigure(bool on, float aheadMetres, float belowMetres, float widthMetres);
  /// vr_options.ini's PowerArmorDash (-1 the key, 0 off, 1 on) and PowerArmorDashHeight (0..4: -10, -5, 0, +5, +10 cm)
  void vrPowerArmorDashMenu(int32_t on, uint32_t heightStep);
  /// 06/12 round 2: vr_options.ini's PowerArmorDashSize (0..4: 80, 90, 100, 110, 120 % of d3d9.vrPowerArmorDashWidth)
  void vrPowerArmorDashSize(uint32_t sizeStep);
  bool vrPowerArmorDashOn();
  /// The renderer, once a frame (the game's thread): \p allowed = in the game, no Pip-Boy, no menu of ours open
  void vrPowerArmorDashFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, bool allowed, const VrPose& head, bool headKnown,
    const VrPose& reference, bool referenceKnown, const VrGameCameraPose& gameCamera);

}
