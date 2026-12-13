/*
 * Ported from Filthy Casual TTR (https://github.com/nikamigaming-create/filthy-casual-ttr), vehicle-vr/bighorner_ride.hpp and
 * vehicle-vr/ride_challenge.hpp, by nikamigaming-create / Nikami contributors, used under the MIT License:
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
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 14/11: Filthy Casual TTR's "Ride the wild side" (Bighorner / Deathclaw), its state machine and scripts as they are;
   *    FNVVR's own hands, grips, sticks and seat camera in place of MODWVR's
   *
   * Both hands (no weapon out) on a living Bighorner's back, both grips squeezed: mounted. A Deathclaw only crouched (sneaking),
   * behind it, undetected and out of combat. 30 s (Bighorner) / 60 s (Deathclaw) of challenge: every 10 s a warning at 7 s and a
   * buck from 8 s; during a buck a hand must grip the body, lost for more than 0.65 s throws you off. Then left stick forward /
   * back rides, right stick left / right turns. B gets off; a Deathclaw fights you then. The ride's state is kept in the JIP AuxVar
   * "_FC_CreatureRide" and restored after a load.
   */
  void vrCreatureRideConfigure(bool enabled, float bighornerSeconds, float deathclawSeconds);

  /// 14/11: the seated eyes over the saddle (m) and the saddle moved forward (cm)
  void vrCreatureRideSeatConfigure(float eyeHeight, float forwardCm);

  struct VrRideInput {
    /// In game, no menu, first person, not piloting
    bool      live       = false;
    /// The hands in the game world (the controllers' grips), tracked
    bool      tracked[2] = { };
    VrVector3 hand[2]    = { };
    bool      grip[2]    = { };
    /// That hand holds something else (an object, a weapon)
    bool      busy[2]    = { };
    /// 18/11: that hand holds a creature/NPC by NPC touch (a ride candidate held so is let go when both grips go down on its back)
    bool      npcHold[2] = { };
    /// A weapon is really in a hand (not the game's "drawn" flag with fists or nothing equipped)
    bool      weaponOut  = false;
    /// 18/11: what is equipped now (for the diagnostic): its animation type (-1 none, 0 fists) and form
    int32_t   weaponType = -1;
    uint32_t  weaponForm = 0;
    /// Left stick Y (forward +), right stick X (right +), B as pressed
    float     stickY     = 0.0f;
    float     stickX     = 0.0f;
    bool      b          = false;
  };

  /// The renderer's frame: what the hands and sticks do (read by the next main loop)
  void vrCreatureRideInput(const VrRideInput& in);

  /// The game's main loop (vr_climb.cpp's hook): the ride's tick, FC's tickRide
  void vrCreatureRideOnMainLoop();

  /// Mount ready or riding: the grips (and, riding, B and the sticks) are the ride's
  bool vrCreatureRideOwnsGrips();

  /// 18/11: this creature (form id) is the one the hands may mount now (NPC touch leaves it to the ride when both grips are down)
  bool vrCreatureRideClaims(uint32_t formId);
  bool vrCreatureRiding();

  /// Riding: the eyes' base (FC's FCRideEye on the creature's level frame)
  bool vrCreatureRideSeat(VrGameCameraPose& eye);

  /// 14/11: a hand holding the creature is drawn where it holds (FC's pinned hand), in the game world
  bool vrCreatureRideHandPin(uint32_t hand, VrVector3& at);

  /// A message for the HUD and a pulse since the last call
  bool vrCreatureRideTakeMessage(std::string& text, float& pulse);

}
