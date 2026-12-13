#pragma once

#include <cstdint>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 13/11 (user: MODWVR 1.1.4's "adjustment points for the hip holsters and the stims, moved with the hold 3 s
   *    sequence as the ammo pouch" and "purple spheres around the items worn on the body"): the places worn on the
   *    body that the player moves in the game. Ported from MODWVR 1.1.4 (DLL 7eb72860d209): the hips' hold 0x10200400..0x102008C1 (SavedHips 0x102014D0 /
   *    0x102018A0), the stim circle's (SavedNeck 0x103D9370 / 0x103D9C10), the pouch's (SavedPouch), the purple balls
   *    0x10201BB0 / 0x104EAB50 (the game's primitive sphere 0x004A5100 + 0x004A72D0, colour 0.62 0.16 1.0, alpha
   *    0.45, the zone's radius, shown at every zone while one is being moved).
   *
   * The gesture (MODWVR's): the button that takes from the place pressed in its zone and held there 3 s (a strong
   * pulse, 1.0 for 0.25 s: the purple balls show every place), the hand carried to the new place and the button let
   * go (a pulse 0.6 for 0.08 s): the place moves there and is saved. Let go before 3 s, or the hand out of the zone
   * before, nothing moves.
   *
   * Each place is kept as its move from FNVVR's own place (forward, to the right, up; metres, on the frame its system
   * uses: the body's heading), so with nothing saved every place is where it always was. Saved in
   * fnvvr\body_slots.ini next to d3d9.dll (sections as MODWVR's: [SavedHips] left/right, [SavedNeck], [SavedPouch]).
   */
  enum class VrBodySlot : uint32_t {
    LeftHip  = 0,
    RightHip = 1,
    Neck     = 2,
    Pouch    = 3,
    /// 13/11: a held Pip-Boy (2000/2500 in the hand) where it rests on the left hip ([SavedPipBoyHeld])
    PipBoyHeld = 4,
    /// 14/11: MODWVR 1.1.5's eight numbered holsters' purple balls (vr_holsters8.cpp; the places are its own, not offsets here)
    Holster1 = 5,
    Holster2, Holster3, Holster4, Holster5, Holster6, Holster7, Holster8,
  };

  constexpr uint32_t VrBodySlotCount = 13;

  const char* vrBodySlotName(VrBodySlot slot);

  struct VrBodySlotSettings {
    /// d3d9.vrBodySlotAdjust: the hold-3-s move on
    bool  adjust      = true;
    /// d3d9.vrBodySlotHoldSeconds: how long the button is held in the zone
    float holdSeconds = 3.0f;
    /// d3d9.vrBodySlotBalls: the purple balls while a place is moved
    bool  balls       = true;
    /// d3d9.vrBodySlotUseSaved: the saved places used (False: FNVVR's places, the file left alone until a move)
    bool  useSaved    = true;
    /// d3d9.vrBodySlotPipBoy: the held Pip-Boy's resting place moved by the same hold (False: not that one)
    bool  pipBoy      = true;
  };

  void vrSetBodySlotSettings(const VrBodySlotSettings& settings);

  const VrBodySlotSettings& vrBodySlotSettings();

  /// 14/11 (user: resize the old places too): a place's radius (m), the real reach of its grab / draw zone and its ball: the saved one
  /// (fnvvrody_slots.ini [SavedRadius]), else \p fallback (the system's own)
  float vrBodySlotRadius(VrBodySlot slot, float fallback);

  /// 14/11 (user: "I can't turn off the spheres I don't use"): a place switched off in the VR menu (Lugares do corpo) has no ball, no grab /
  /// draw zone and no hold; saved in body_slots.ini [SavedOff]. The reach is the radius, 0 when it is off (zones, takes and balls use this)
  bool vrBodySlotOn(VrBodySlot slot);
  void vrSetBodySlotOn(VrBodySlot slot, bool on);
  float vrBodySlotReach(VrBodySlot slot, float fallback);

  /// The purple spheres never shown (the menu's "Esferas roxas: Nunca"), the old five included
  void vrSetSlotBallsNever(bool never);

  /// The resize, as MODWVR 1.1.5's holsters (vr_holsters8): while a hand carries a place (the 3 s hold armed), the other hand's grip, pressed,
  /// scales its radius by the ratio of that hand's distance to the carried place now to when it took hold (5 to 45 cm), a tick each cm
  struct VrSlotResize {
    bool    active = false;
    int32_t step   = 0;
    float   d0     = 0.0f;
    float   r0     = 0.0f;
  };

  enum class VrSlotResizeEvent : uint32_t {
    None,
    /// The other hand took hold: a pulse (0.5, 0.05 s) on it
    Started,
    /// Another whole centimetre: a pulse (0.25, 0.015 s) on it
    Tick,
    /// The other grip opened, or the place was let go: saved
    Ended,
  };

  /**
   * \param [in] carried The hold of this place is armed and its hand's grip held
   * \param [in] otherHeld, otherRise The other hand's grip held, and pressed this frame
   * \param [in] distance The other hand's distance to the carried place (m)
   */
  VrSlotResizeEvent vrSlotResizeStep(VrSlotResize& state, VrBodySlot slot, float fallback, bool carried, bool otherHeld, bool otherRise, float distance);

  /// The slot's move from FNVVR's place: x forward, y to the right, z up (m); zero unless moved
  VrVector3 vrBodySlotOffset(VrBodySlot slot);

  /// Moves a slot (its new move from FNVVR's place), logs it and saves the file
  void vrSetBodySlotOffset(VrBodySlot slot, const VrVector3& offset, const char* by);

  /**
   * \brief MODWVR's hold: one per hand and system
   */
  struct VrSlotHold {
    int32_t slot   = -1;
    float   timer  = 0.0f;
    bool    armed  = false;
  };

  enum class VrSlotHoldEvent : uint32_t {
    None,
    /// The button pressed in a zone: timing
    Started,
    /// Held 3 s in the zone: the place follows the hand now
    Armed,
    /// Let go or left the zone before 3 s
    Cancelled,
    /// Let go once armed: the place goes where the hand is
    Placed,
  };

  /**
   * \brief One frame of MODWVR's hold
   *
   * \param [in] rise The button was pressed this frame
   * \param [in] held The button is held
   * \param [in] nearSlot The slot whose zone the hand is in (nearest), -1 none
   * \param [in] distance The hand's distance from the slot being timed (m)
   * \param [in] radius That zone's radius (m)
   */
  VrSlotHoldEvent vrSlotHoldStep(VrSlotHold& hold, bool rise, bool held, int32_t nearSlot, float distance, float radius, float dt);

  /// Logs a hold's event (rate-limited), with the slot and the hand
  void vrLogSlotHold(VrSlotHoldEvent event, VrBodySlot slot, const char* hand);

  /// Where a slot is this frame (game world, game units) and its zone's radius (game units), for its purple ball;
  /// \p moving: this system has a place being moved now
  /// 14/11 (user: the purple spheres trail behind when walking): d3d9.vrSlotBallsPerEye (True) places the balls again just before each eye's
  /// world draw (the parent's transform read then, not at the frame's start); d3d9.vrSlotBallsDiag (True) logs where a ball is written
  /// against where its node stands at each eye (200 lines at most, 0.25 s apart)
  void vrSetSlotBallOptions(bool perEye, bool diag);
  bool vrSlotBallsPerEye();
  bool vrSlotBallsDiag();

  /// \p keep: this ball is shown whenever it is set (the numbered holsters, shown always or for a while), not only while a place moves
  void vrSetSlotBall(VrBodySlot slot, const VrVector3& gameAt, float radius, bool moving, bool keep = false);

  struct VrSlotBall {
    bool      show   = false;
    VrVector3 at     = { };
    float     radius = 0.0f;
  };

  /// The balls to show this frame (none unless a place is being moved)
  void vrSlotBalls(VrSlotBall (&balls)[VrBodySlotCount]);

}
