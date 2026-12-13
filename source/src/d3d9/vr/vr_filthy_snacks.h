/*
 * Portions of this file are ported from Filthy Casual TTR
 * (https://github.com/nikamigaming-create/filthy-casual-ttr), by nikamigaming-create / Nikami contributors,
 * used under the MIT License:
 *
 * Copyright (c) 2026 Nikami contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#pragma once

#include <cstdint>
#include <string>

#include "vr_game_space.h"
#include "vr_weapon_aim.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 14/11: Filthy Casual TTR's "Snacks within reach" and "Empty. Toss. Smash." (nikamigaming-create, MIT), on FNVVR's own systems
   *
   * - Any item pulled out of one of the eight holsters (vr_holsters8; not a weapon, which is drawn) is drawn in that hand (its own model
   *   on the hand's bone, its middle in FC's palm point; d3d9.vrHolsterItemModel). A food / drink / chem brought to the mouth as FC's MouthGate wants it (from 25 cm away or more, within 16 cm, kept within
   *   19 cm for 0.65 s; the distance from the mouth, 11 cm under and 4 cm ahead of the eyes, to the nearest point of the item's mesh), it
   *   is used as the game uses it (EquipItem). A Stimpak goes to FNVVR's stab at the neck instead (d3d9.vrSnacksStimHandoff).
   * - A bottled drink drunk so (whiskey, Scotch, Nuka-Cola, Sunset Sarsaparilla: FC's model list) leaves the game's matching empty bottle
   *   in that hand, where the full one was, held by FNVVR's physics grab. Held "sticky" (no grip needed) until the grip is squeezed; A / X
   *   while sticky puts it in the inventory. Then it is an ordinary object: dropped, thrown, carried.
   * - Those empties (and any of the four held by a hand) break on a hard Havok contact (FC's judge: velocity change >= 1.25 m/s, closing
   *   speed >= 2.5 m/s): a glass decal (the game's DecalGlassBallistic) that fades, a puff of glass, the game's glass sound; the bottle is
   *   gone. Not while the empty still waits for the hand (FC 1.8.0-beta.2's pickup guard).
   */
  void vrFilthySnacksConfigure(bool model, bool mouth, bool stimHandoff, bool empties, bool smash);

  struct VrSnacksInput {
    /// In game, first person, no menu / V.A.T.S., not piloting
    bool             active      = false;
    uint64_t         now         = 0;
    /// The mouth in the game world
    bool             mouthKnown  = false;
    VrVector3        mouth       = { };
    bool             tracked[2]  = { };
    /// The controllers in the game world
    VrGameCameraPose hand[2]     = { };
    bool             grip[2]     = { };
    /// X (left) / A (right) as pressed
    bool             key[2]      = { };
    /// What the holsters pulled into each hand: the hotkey slot (-1 none), its form, type and name
    int32_t          pulledSlot[2] = { -1, -1 };
    const uint8_t*   pulledForm[2] = { };
    uint8_t          pulledType[2] = { };
    std::string      pulledName[2];
    /// The holster's hold A / X used the pulled item this frame
    bool             usedByHolster[2] = { };
    /// What FNVVR's physics grab holds in each hand (a reference's form id), and the Stimpak's hand (-1 none)
    uint32_t         heldRef[2]  = { };
    int32_t          stimHand    = -1;
  };

  struct VrSnacksOutput {
    /// The item pulled out of a holster was eaten / drunk: the holster forgets it
    bool        itemUsed[2]    = { };
    /// The physics grab's grip held for that hand (the empty bottle, sticky), and the hand free for it
    bool        gripForGrab[2] = { };
    bool        freeForGrab[2] = { };
    /// A pulse (amplitude, 0 none)
    float       pulse[2]       = { };
    std::string message;
  };

  VrSnacksOutput vrFilthySnacksUpdate(const VrSnacksInput& in);

  /// The reference the physics grab should take into \p hand now (the empty bottle waiting for the hand), or 0
  uint32_t vrFilthySnacksTakeRef(uint32_t hand);

  /// The Havok body (hkpRigidBody) of a live reference, or nullptr while its 3D is not there
  void* vrFilthySnacksBody(uint32_t refId);

  /// A pulled Stimpak waits for the neck's stab in \p hand
  bool vrFilthySnacksStimWanted(uint32_t hand);

  /// That hand's X / A is ours (the sticky empty bottle): kept from the game
  bool vrFilthySnacksTakesKey(uint32_t hand);

  /// The game's main loop (vr_climb.cpp's hook): the queued scripts and the bottles' impacts
  void vrFilthySnacksOnMainLoop();

  /// The first-person model's update (vr_weapon_hand.cpp updateHook): the pulled item on the hand's bone, its distance to the mouth
  /// 17/11 (user: "see my friend perfectly"): the item pulled from a holster that a hand holds (food, drink, chem, Stimpak) for the other players' copy of us: the hand,
  /// its model's path (the game's), and its model's place in the world; false when no hand holds one drawn
  bool vrFilthySnacksShare(uint32_t& hand, std::string& path, VrGameRotation& rot, VrVector3& at);

  void vrFilthySnacksPlaceHeld(uint8_t* root, void* updateData);

}
