#pragma once

namespace dxvk {

  /**
   * 26/11 (upstream v0.11 "Actors react", voice only; d3d9.vrHeldNpcSpeaks, True): a living NPC our hand holds (vr_npc_touch, the
   * approved 1.0 hold, unchanged) says one of its recorded lines of the game's comments on the player's actions ("a weapon aimed at
   * it", "a shot fired near it", in turn) as it is taken, then again while still held, no sooner than the game's comment interval
   * (fCommentOnPlayerActionsTimer) for that actor and only when the game's own comment timer allows. No crime, no attack, no
   * Strength or action points: upstream's assault and StartCombat parts are left out. Under the game's conditions of a comment (alive,
   * awake, not in combat, can speak, does not skip reacting to the player, unless a companion), and only with a line whose audio
   * file exists. On the game's main loop (vr_climb's loop).
   */
  void vrNpcVoiceConfigure(bool on);

  void vrNpcVoiceOnMainLoop();

}
