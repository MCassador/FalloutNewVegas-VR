#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "vr_types.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  /**
   * \brief 07/12 (user: the MODWVR add-on "Visible Holsters v1.0.3", written again inside FNVVR, no MCM, none of its code): the weapons
   *    kept on the body are SEEN where they are kept
   *
   * - The weapon on each of the eight numbered holsters (vr_holsters8: its hotkey) hangs there, barrel down, its top to the front, then
   *   tipped / turned / twisted and moved by its kind (pistols, rifles, melee, thrown); the equipped weapon put away that is in no
   *   numbered holster hangs on the back behind a shoulder (where the shoulder draw reaches), or the old hip spot, or nowhere.
   * - While a numbered holster is carried (held 3 s, vr_holsters8) its weapon replaces its ball and turns with the hand; the angle it has
   *   when let go is that holster's from then on (fnvvr\vr_visholsters_saved.ini [HolsterAngles], kept across updates).
   * - A numbered holster that shows a weapon draws only when the grip closes at the weapon's own grip (GripToDraw, GripRadius).
   * - Each shoulder keeps a weapon put away over it by hand (Shoulders); the grip closed there equips and draws it again; with a weapon
   *   in the other hand it becomes the second weapon (TwoWeapons: from its numbered holster; with none, the two swap roles when the first
   *   one has one). Kept per save (by the save's file name, [ShoulderSaves]).
   * - Hidden in menus / the Pip-Boy (HideInMenus), for a moment when a weapon changes place (SwapPauseSeconds) and after an equip
   *   (NewWeaponPauseSeconds); power armour moves them out (PowerArmorOutward / Behind).
   * - The selfie view (d3d9.vrVisHolsterSelfie, on by default): a hand held over the head (SelfieRaise units over its top) for SelfieHold
   *   seconds calls a copy of the body (cloned once, posed each frame as the body is drawn, the first-person arms' turns on its arms, the head
   *   shown, the holstered weapons and the second gun copied with it) SelfieDistance units in front of you, facing you; while that hand stays up
   *   turning it turns the copy; held up again the copy goes. Let go of on a game menu, a load and a change of cell. See vrVisHolstersSelfieFrame.
   *
   * Settings: d3d9.vrVisHolster<Name> (dxvk.conf, the defaults of the add-on's INI), the VR menu's tab "Armas no corpo" (saved in
   * fnvvr\vr_visholsters_saved.ini [Settings], which wins over dxvk.conf for the rows changed there). Logs "VR: VisHolster: ...".
   *
   * The models are copies of the weapons' NIFs (one a weapon, cached), hung under the first-person model (as the second gun is) with the
   * game's draw shift; placed in VrWeaponHand::updateHook (vrVisHolstersPlace), once per eye.
   */

  /// The settings, in the order of their table (vr_vis_holsters.cpp g_table): d3d9.vrVisHolster + the name
  enum VrVisSetting : uint32_t {
    VisEnabled = 0, VisShowNumbered, VisPutAwayAt, VisSide, VisReplaceBalls, VisSetAngle, VisSwapPause, VisNewPause, VisHideInMenus,
    VisScale, VisBarrelAxis, VisTopAxis, VisTrace, VisPaOutward, VisPaBehind, VisGripToDraw, VisGripRadius, VisShoulders, VisGrabRadius,
    VisTwoWeapons, VisBothLean, VisBothApart, VisSelfie,
    /// 07/12: the selfie view's distance (units), the hand's height over the head's top (units), how long it is held up (s)
    VisSelfieDistance, VisSelfieRaise, VisSelfieHold,
    /// Five kinds (0 pistols, 1 rifles, 2 melee, 3 thrown, 4 back) of six values each (tip forward, turn outward, twist, forward, outward, up)
    VisHangFirst,
    VisSettingCount = VisHangFirst + 30,
  };

  constexpr uint32_t VisHangKinds = 5;
  constexpr uint32_t VisHangValues = 6;

  inline uint32_t vrVisHang(uint32_t kind, uint32_t value) {
    return VisHangFirst + kind * VisHangValues + value;
  }

  uint32_t    vrVisHolsterSettingCount();
  const char* vrVisHolsterSettingName(uint32_t id);
  bool        vrVisHolsterSettingIsBool(uint32_t id);
  float       vrVisHolsterSettingDefault(uint32_t id);
  /// dxvk.conf's value (vr_system.cpp, before vrVisHolstersConfigured)
  void        vrVisHolstersConfigureValue(uint32_t id, float value);
  /// After the dxvk.conf values: the menu's ones from fnvvr\vr_visholsters_saved.ini, the angles; logged
  void        vrVisHolstersConfigured();

  /// The VR menu: the value now, and a new one (saved in [Settings])
  float vrVisHolsterGet(uint32_t id);
  void  vrVisHolsterSet(uint32_t id, float value);
  /// The menu's "Voltar todos os ângulos": every holster's angle back to its kind's
  void  vrVisHolstersResetAngles(const char* by);

  struct VrVisHolsterInput {
    /// In game in first person, no V.A.T.S., not mounted
    bool        active      = false;
    /// The Pip-Boy, a game menu or the VR menu is up
    bool        menu        = false;
    /// 07/12: a game menu is up (not the Pip-Boy, not the VR menu): the selfie view's copy is let go of (a load starts from one)
    bool        sceneMenu   = false;
    bool        loading     = false;
    /// The grips may start something here (the holsters' own update ran: not the wheel only, not a hand-to-hand weapon)
    bool        grips       = false;
    uint64_t    now         = 0;
    VrPose      head;
    bool        tracked[2]  = { };
    VrPose      hand[2];
    bool        grip[2]     = { };
    bool        busy[2]     = { };
    /// The body's heading (tracking space, level unit vectors)
    bool        axesKnown   = false;
    VrVector3   forward     = { 0.0f, 0.0f, -1.0f };
    VrVector3   right       = { 1.0f, 0.0f, 0.0f };
    /// The numbered holsters' places (tracking space) and radius (m), on or not; the one a hand carries (-1 none)
    bool        slotKnown[8] = { };
    VrVector3   slotAt[8]    = { };
    float       slotRadius[8] = { };
    bool        slotOn[8]    = { };
    int32_t     carried[2]   = { -1, -1 };
    /// The shoulder draw's reach spots behind each shoulder (left, right) and that frame's axes
    bool        backKnown   = false;
    VrVector3   backSpot[2] = { };
    VrVector3   backForward = { 0.0f, 0.0f, -1.0f };
    VrVector3   backRight   = { 1.0f, 0.0f, 0.0f };
    /// The old hip spots (left, right)
    bool        hipKnown    = false;
    VrVector3   hipAt[2]    = { };
    /// The equipped weapon (form, animation type), out, the player's action (-1 none), the hand holding it (-1 none), a draw waiting
    const uint8_t* weapon   = nullptr;
    int32_t     type        = -1;
    bool        out         = false;
    int32_t     action      = -1;
    int32_t     holder      = -1;
    bool        drawing     = false;
    /// The second gun out (its form id, its hand)
    uint32_t    offhandForm = 0;
    int32_t     offhandHand = -1;
    bool        powerArmor  = false;
    /// A point of the tracking space (m) in the game world (units)
    std::function<VrVector3(const VrVector3&)> toGame;
  };

  struct VrVisHolsterOutput {
    /// That hand's grip is ours this frame (a shoulder weapon taken): the shoulder / hip draw starts nothing with it
    bool        claim[2]   = { };
    /// The equipped weapon to draw in that hand now (-1 none)
    int32_t     drawHand   = -1;
    /// The weapon out to be put away now (a swap of roles)
    bool        putAway    = false;
    int32_t     pulseHand  = -1;
    float       pulseAmp   = 0.0f;
    float       pulseSec   = 0.0f;
  };

  /// The renderer's frame (the game's main thread), before the shoulder / hip draw's update
  VrVisHolsterOutput vrVisHolstersUpdate(const VrVisHolsterInput& in);

  /// vr_holsters8's press in holster \p slot (0-7) with the hand at \p hand (tracking): 0 no weapon shown there (as before), 1 at the weapon's
  /// grip (drawn), 2 away from it (not drawn; the 3 s move still works), 3 its weapon is kept on a shoulder (not drawn). \p units its distance
  int32_t vrVisHolsterGripRule(uint32_t slot, const VrVector3& hand, float& units);
  /// The numbered holster whose shown weapon's grip is within reach of \p hand (tracking) though the hand is out of its sphere, or -1
  int32_t vrVisHolsterGripSlot(const VrVector3& hand);
  /// The holster's ball is not drawn: its weapon is shown in its place (WeaponsReplaceHolsterBalls)
  bool vrVisHolsterReplacesBall(uint32_t slot);

  /// The renderer's game state went to a load / the main menu: what was going on dropped, the shoulders read again for the save then in game
  void vrVisHolstersLoading(const char* why);

  /// 07/12 (armasolta0712): the last update shows the weapon of this form on the body (a holster spot)
  bool vrVisHolsterShowsForm(uint32_t formId);

  /// VrWeaponHand::updateHook, once per eye: the models hung where the update put them
  void vrVisHolstersPlace(uint8_t* root, void* updateData);

  /// 07/12 b: the hands you hold this frame (VrWeaponHand::bodyHandTarget: where and turned as the layer puts each hand about its
  /// controller, game world), for the selfie view's copy to reach
  struct VrSelfieHands {
    bool            has[2] = { };
    VrGameTransform hand[2];
    /// 07/12 c: the weapon in your hand as you see it (its "Weapon" node in the game world, VrWeaponHand::selfieWeapon), the hand holding it
    bool            weaponHas   = false;
    uint32_t        weaponHand  = 1;
    VrGameTransform weapon;
    float           weaponScale = 1.0f;
  };

  /// 07/12: the renderer's frame, right after the body is posed for the eyes (VrPlayerBody::update) and before they are drawn: the selfie
  /// view's copy posed as the body is now and placed in front of you (nothing done while there is no copy); 07/12 b: its arms reach
  /// \p hands brought onto it, its head turned as the headset
  void vrVisHolstersSelfieFrame(const VrSelfieHands& hands);

}
