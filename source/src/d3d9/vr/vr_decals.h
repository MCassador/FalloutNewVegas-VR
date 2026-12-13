#pragma once

namespace dxvk {

  /**
   * \brief 31/10 (user: bullet holes on the bodies anywhere they are hit, blood sprayed on the walls, as the mods do,
   *    without their INI changes): the game's decal settings set by FNVVR, whatever its INI files say
   *
   * The game makes a body's decal only while the part hit is within fSkinnedDecalLOD0 (300 units, 4 m) of the player
   * less that part's bound (FalloutNV.exe 0x4A1333): an arm, a leg or a head hit a few metres away had none; at most
   * uMaxSkinDecalPerActor (3) on a body (0x4A23F9), for fDecalLifetime (10 s). The walls' and the ground's (blood
   * sprayed, bullet holes) need iMaxDecalsPerFrame, 0 since 26/10 (LIME's list, for a hitch on the walls).
   * Written on the game's main loop, each checked by its name first.
   */
  void vrDecalsConfigure(bool enabled);

  /// The game's main loop's work
  void vrDecalsOnMainLoop();

  /// 15/11 (PvP, d3d9.vrPvpPerf): fewer, shorter-lived bullet holes and skin marks while a PvP match runs (the next main loop)
  void vrDecalsSetPvpLight(bool light);

  /**
   * \brief 31/10 (user: the bullet holes do not show on dead NPCs): a bullet that hits a dead body gets the game's hit
   *    marks (its hole and blood, Actor 0x88E1E0) from FNVVR when the game left them out
   *
   * The projectile's hit on an actor (0x9C30D0, called at 0x9C1CDD) is watched; on a dead one, when the game made no
   * hit marks while it handled it, they are made at the bullet's impact on that body.
   */
  void vrDecalsInstallCorpseHits();

  /// The game's hit marks were called (counted by the melee hook in front of them)
  void vrDecalsNoteHitImpact();

  /**
   * \brief 31/10 (user: the hole to spurt blood and go on leaking): a hole made in a body (the game's hit marks, given
   *    its ActorHitData) leaks blood for a while, the game's dripping blood effect put on the bone nearest the hole
   *    as the game puts the hit's own spray on the part hit (BSTempEffectParticle::Create with that bone, flags 7)
   */
  /// 04/11: d3d9.vrBloodDrips: the game's dripping blood effects left on the bones by the holes (unlit: off)
  void vrDecalsBloodDrips(bool enabled);

  /// 05/11: the melee blood spray held on a bone at a bullet's hole, off by default
  void vrDecalsBloodSpurt(bool enabled);

  /// 05/11: the game's marks on the skin, on by default
  void vrDecalsSkinMarks(bool enabled);

  void vrDecalsWoundLeaks(uintptr_t actor, const uint8_t* hitData);

}
