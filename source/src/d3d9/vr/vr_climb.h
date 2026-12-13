#pragma once

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 27/10: FNVVRMC's (LIME99902) climbing, the game's side
   *
   * What a hand touches is found with the game's own ray (TES's pick, as JIP LN's GetRayCastPos): terrain, walls,
   * rocks and ledges hold, people and loose objects do not. The player is moved (JIP LN's SetPosEx) and hung still
   * (no gravity, no fall building up) from the game's main loop, through FNVVR_Bridge.dll, never in the middle of a
   * frame: a move into another area loads and unloads the world. All in game units.
   */
  bool vrClimbAvailable();

  /// 09/12 (andar0912): a climb asks the player's movement step this moment (the room walk then waits)
  bool vrClimbStepAsked();

  /**
   * \brief Whether the hand touches (or reaches into) something to hold on to, seen from the eye
   */
  bool vrClimbTouch(const VrVector3& eye, const VrVector3& hand);

  /**
   * \brief 28/10: one more thing done from the game's main loop (before each frame's update), with climbing's;
   *    false without the bridge's main loop
   */
  bool vrClimbOnMainLoopToo(void (*loop)());

  /**
   * \brief 28/10: whether the game's ray from a point to another meets something that is not an actor (the world)
   */
  bool vrClimbWorldBetween(const VrVector3& from, const VrVector3& to, float* fraction = nullptr);

  /**
   * rief 07/12: the same ray, with the surface's normal (pointing out of it) where it met the world; false on an actor or nothing
   */
  bool vrClimbWorldHit(const VrVector3& from, const VrVector3& to, float& fraction, VrVector3& normal);

  /**
   * \brief 28/10: the game's ray (what a bullet would hit) from a point to another: the actor it meets first (not the
   *    player), or 0, and how far along it did
   */
  uintptr_t vrClimbPickActor(const VrVector3& from, const VrVector3& to, float& fraction);

  /**
   * \brief Whether the player sits (a chair: the grip stands up there, it does not climb)
   */
  bool vrClimbSitting();

  /**
   * \brief The player's position, or false
   */
  bool vrClimbPlayerAt(VrVector3& position);

  /**
   * \brief The player hung still, moved to this position first (when moved), from the next main loop on
   */
  void vrClimbHold(const VrVector3& position, bool moved);

  /**
   * \brief The player let go: its gravity back, moving at this (units/s)
   */
  void vrClimbLetGo(const VrVector3& velocity);

  /**
   * \brief 02/12: climbing behaviour after a GPL add-on, reimplemented (hand over hand on fixed scenery, the roof
   *    mantle, the rail pull-up, their AP): the AP rates (AP/s; 0 and 0 = free), the mantle and rail pull-up, and
   *    whether the player is moved by velocity inside the game's character movement step (else SetPosEx as before).
   *    Hooks the movement step once
   */
  void vrClimbConfigure(float hangPoints, float pullPoints, bool mantle, bool velocity, bool anySurface, float reachCm, bool autoHolster);

  /// 02/12 v4: d3d9.vrClimbAutoHolster (a right grip on a climbable surface with the weapon drawn holsters it)
  bool vrClimbAutoHolster();

  /// 02/12 v4: whether a hand here touches something climbable (the latch's own probe)
  bool vrClimbSurfaceAt(const VrVector3& eye, const VrVector3& hand);

  /// 02/12 v4: the hand may take hold without opening first (the weapon just holstered for it)
  void vrClimbUnblockHand(uint32_t hand);

  struct VrClimbHandInput {
    bool      tracked = false;   // the controller is tracked
    bool      grip    = false;   // its grip is held
    bool      free    = false;   // the hand holds nothing else (weapon, object, NPC, Stimpak, holster, Pip-Boy)
    VrVector3 at;                // the hand in the game world (units)
    uint32_t  busy    = 0;       // 02/12 v2 (diagnostics): why not free, bits: weapon, Pip-Boy, holster, reload, throw, object, NPC, neck
    bool      rawGrip = false;   // 02/12 v2 (diagnostics): the middle finger curled (the grip pressed, whoever took it)
  };

  struct VrClimbFrameInput {
    bool             live = false;   // in the world, climbing allowed
    VrVector3        eye;            // the eye in the game world (units)
    VrClimbHandInput hands[2];       // left, right
    uint32_t         gates = 0;
    bool             weaponOut    = false;   // 02/12 v5 (diagnostics): the game wants the weapon out (GetWantWeaponDrawn)
    int32_t          weaponType   = -1;      // the equipped weapon's animation type, -1 none (fists)
    bool             ourHolstered = false;   // our holster's flag (VrWeaponDrawn::playerHolstered)      // 02/12 v2 (diagnostics): why not live, bits: not in game, no actions, head, reference, Titan, aircraft, Stimpak, unavailable, camera
  };

  struct VrClimbFrameResult {
    bool holds[2]   = { };   // the hand holds the scenery (its grip is the climb's, not the game's)
    bool latched[2] = { };   // took hold this frame
    bool vaulting   = false; // over an edge (roof mantle, rail pull-up): the stick does not walk
  };

  /**
   * \brief 02/12: the climb for this frame, from the frame (its rays and the hands): holds, pulls, mantles, AP
   */
  VrClimbFrameResult vrClimbFrame(const VrClimbFrameInput& input);


}
