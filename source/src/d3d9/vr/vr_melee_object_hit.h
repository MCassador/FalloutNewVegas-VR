#pragma once

#include "vr_melee.h"

namespace dxvk {

  /**
   * 26/11 (upstream v0.11 "Hit world objects", c59e0974d; d3d9.vrMeleeHitsObjects, True): a melee weapon or a fist swung at hit
   * speed that touched no actor in that frame (our vr_melee_swing decides; its thresholds unchanged) is swept against the world with
   * the grab's rays (tip path, middle path, the striker as it is now). When they meet a body that is not an actor (bottles, clutter,
   * statics), the game's own Actor::ObjectHit (0x008AE660) runs with its cast started 8 units before the point met, along the
   * striker's motion (its two calls, eye vector 0x008AE7E2 and weapon position 0x008AEBCD, answered by us only while we run it): the
   * impulse, the material's impact sound and decal and the object's OnHit scripts are the game's. Actors (living or dead) are never
   * hit here: vr_melee_swing / vr_npc_touch keep them. A body is struck once per swing (1/3 s). The cast runs on the game's main loop
   * (vr_climb's loop), where Havok is idle, as our self-hit and ragdoll work.
   */
  void vrMeleeObjectHitInstall(bool on);

  /// The sweep of a striker (0 the right hand's weapon or fist, 1 the left hand's) that hit no actor this frame
  void vrMeleeObjectStrike(uint32_t striker, const VrSegment& from, const VrSegment& to, bool power);

  void vrMeleeObjectHitOnMainLoop();

}
