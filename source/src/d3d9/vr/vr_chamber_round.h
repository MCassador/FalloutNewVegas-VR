#pragma once

#include <cstdint>

#include "vr_magazine.h"

namespace dxvk {

  /**
   * \brief 21/11 (user: "the bullet shows in the slide": hand-cycled rifles show the round in the chamber, and it follows
   *    the bolt): the round in the chamber of the gun in the hand, on meshes that carry it
   *
   * The meshes (a third-party mod, kept on the user's own game only, never in a release) add to the gun's model a node
   * 'BSISChambered' (a child of the model's root, the round's base at its origin, its tip towards the muzzle) holding the
   * case ('BSISChambered:N') and the bullet ('BSISChamberedBullet'; a shotgun's shell has none); the Combat Shotguns a
   * still 'BSISChamberedFixed' seen through the window of their hand-worked slide '##CSSlide'; some guns an ejection port
   * cover 'BSISPortCover@N' (N = its length in hundredths of a unit; 'rD' after it: the bolt bar turns D degrees too).
   * Nothing happens on a gun without them. Our own logic, FNVVR's reload state and bolt:
   * - a live round chambered: the case and the bullet; the spent case (a hand-cycled gun after a shot, until its action
   *   is worked; a jam): the case only; nothing chambered: neither;
   * - the bolt pulled back (by the hand, or by the game's own animation of the rack part): the round rides back with it
   *   (the extractor) until 60 % of the travel, where VrRackHand serves the gun and the round is thrown out (hidden);
   *   the next round, if the gun chambers one, appears at the bolt face as the bolt comes forward and rides into the
   *   chamber; let go of before 60 % (a press-check) the round stays chambered;
   * - a port cover slides back as the bolt is pulled, open at 90 % of the pull.
   * d3d9.vrChamberRound (True), d3d9.vrChamberPortCovers (True). Log tag 'VR: Chamber:'.
   */
  enum class VrChamberContent : uint8_t {
    Empty,
    Live,
    Case,
  };

  void vrChamberRoundConfigure(bool on, bool covers);

  bool vrChamberRoundEnabled();

  /**
   * \brief What the reload state says is in the chamber
   *
   * \param [in] situation The hands' reload (VrManualReload::situation), or \c nullptr without it
   * \param [in] clip Rounds in the clip (vrPlayerClipRounds), -1 without a clip
   */
  VrChamberContent vrChamberContentFor(const VrReloadSituation* situation, int32_t clip);

  /// Once a frame from the renderer (any thread): the chamber's content as the reload state says, and the clip
  void vrChamberRoundSetState(VrChamberContent content, int32_t clip);

  /**
   * \brief The bolt worked by the hand, as VrWeaponHand::placeRack draws it
   */
  struct VrChamberBolt {
    /// The gun has a rack part worked by the hand this frame
    bool  hasRack  = false;
    /// The hand holds it
    bool  held     = false;
    /// How far back it is drawn (held, springing home, locked back, jammed), metres
    float pull     = 0.0f;
    /// Its travel, metres
    float travel   = 0.0f;
  };

  /**
   * \brief Draws the chambered round of the gun in the hand
   *
   * Called by VrWeaponHand::placeModel for each eye, after the rack part is drawn, from the game's update of the
   * first-person model.
   *
   * \param [in] weapon The first-person weapon node (the model's root below it)
   * \param [in] form The equipped weapon (TESObjectWEAP*), for the logs
   */
  void vrChamberRoundPlace(uint8_t* weapon, const uint8_t* form, const VrChamberBolt& bolt, void* updateData);

}
