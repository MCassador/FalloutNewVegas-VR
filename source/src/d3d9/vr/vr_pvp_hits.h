#pragma once

#include <cstdint>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 13/11 (user, co-op: "friendly fire is on, but it doesn't SHOW taking damage when I shoot him or he shoots me;
   *    and make it possible to tear off each other's limbs"): hits between players, seen on both sides
   *
   * New Vegas Co-op passes the damage (its hit listener on the friend's character here, PlayerHit / Damage, then a
   * script's DamageActorValue on the one hit): no hit happens to the one hit, so the game shows him nothing (no blood
   * on the screen, no sound), and here the game's own marks were made where the game's collision of his character is,
   * up to 35 cm off the body we draw (his pose is ours to draw, the game's hit tests its own).
   *
   * Shooter (the game's hit marks, Actor 0x0088E1E0 at 0x0089C9C9, through vr_decals' hook): a hit on another player's
   * character has its place moved onto the body we drew last frame (the shot's line against the drawn bones' capsules;
   * then put in the bone's frame and back into the bone as the game has it now, so the game's blood, its decals and
   * our hole land on what is drawn), the drawn body flinches, and the player hit is told ("FNH1": the bone, the place
   * in its frame, the way, the limb, the damage).
   *
   * The one hit: when his health went down (New Vegas Co-op's damage: friendly fire on), the game's blood on the screen
   * (TriggerScreenBlood, if the VR menu's "Sangue na tela" is on), the bullet's flesh sound, the controllers shaken
   * (the side hit harder).
   *
   * Limbs: an arm or a leg that took d3d9.vrNetPvpTearDamage of our hits, or the limb whose hit put him down (the head
   * too then), is asked torn off; the one hit decides (only when the hit hurt him, the head only while he is down),
   * keeps his lost limbs ("FNM1", to everyone, again every 2 s) and draws them gone on his own body; every game draws
   * them gone on his character (the bone made nought, blood sprayed at the joint). They come back when he is revived,
   * healed to full, or out of the session.
   */

  /// "FNH1": a hit of ours on another player's character
  constexpr uint32_t VrPvpHitMagic   = 0x31484E46;
  /// "FNM1": the limbs a player has lost
  constexpr uint32_t VrPvpLimbsMagic = 0x314D4E46;

  /// d3d9.vrNetPvpHits, d3d9.vrNetPvpDismember, d3d9.vrNetPvpTearDamage, d3d9.vrNetPvpTearOnDown
  void vrPvpConfigure(bool hits, bool dismember, float tearDamage, bool tearOnDown);

  /// 13/11 (follow-up): d3d9.vrNetPvpGore, d3d9.vrNetPvpOwnLimbs, d3d9.vrNetPvpLimpSpeed
  void vrPvpConfigureLimbs(bool gore, bool ownLimbs, float limpSpeed);

  /// 14/11 (d3d9.vrNetPvpLimbSweep, True): on every revive and load, any limb bone left at the tear's nought scale on the
  /// third- and first-person skeletons is put back to 1
  void vrPvpSetLimbSweep(bool on);

  /**
   * rief 13/11 (follow-up, user: "perfect" dismemberment): our own lost limbs as we play them
   *
   * An arm lost (limb 3/4 left, 5/6 right): drawn gone in first person (vrPvpFirstPersonArms, the subtree's world
   * transforms made nought after the arms are placed, each eye; the next eye's update gives them back), its hand blocked
   * (vrPvpFilterInput takes its grip and trigger from the game; the renderer keeps its pose from the grab, the NPC touch,
   * the fists, the holster and the Pip-Boy), a torn right arm passes the gun to the left hand (MODWVR's passing), the
   * hands' reload as the game's while an arm is lost, the Pip-Boy in front while the left arm is. A leg lost: the flat
   * pace held to a limp (vrPvpLimpSpeed, by place as the lying crawl: no speed multiplier, nothing kept in a save).
   */
  bool vrPvpHandLost(uint32_t hand);
  bool vrPvpAnyArmLost();
  float vrPvpLimpSpeed();
  /// The renderer's input, on foot: the lost hands' grip and trigger taken from the game
  void vrPvpFilterInput(VrInputState& input, bool onFoot);
  /// Each eye, after the first-person arms are placed (vr_weapon_hand updateHook / pipBoyUpdateHook)
  void vrPvpFirstPersonArms(uintptr_t root);

  /// The game's hit marks on an actor are about to be made (its ActorHitData): another player's character's moved onto
  /// his drawn body, his game told
  void vrPvpBeforeHitMarks(uintptr_t actor, uint8_t* hitData);

  /// Where vr_body poses another player's character: its own way to keep a node to put back and to refresh one
  struct VrPvpPoseHooks {
    void (*save)(uintptr_t node);
    void (*refresh)(uintptr_t node);
  };

  /// The end of posing another player's character (or one posed bone by bone): his flinch, his lost limbs, his bones
  /// as drawn kept for the hits
  void vrPvpRemoteDrawn(uintptr_t actor, uintptr_t root, const VrPvpPoseHooks& hooks);

  /// A packet of ours from another player (either magic)
  void vrPvpHeard(uint64_t peer, const uint8_t* data, uint32_t size);

  /// Once a frame, from vrNetUpdate (the game's thread): what goes out, what was heard shown, our limbs
  void vrPvpNetTick();

  /// Once a frame before the eyes (vrNetPoseOthers): our own lost limbs on our body
  void vrPvpBeforeEyes();

  /// The controllers' shake asked by a hit (left, right), taken once
  bool vrPvpTakeHaptics(float amplitude[2], int64_t durationNs[2]);

}
