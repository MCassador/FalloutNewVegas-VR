#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "vr_backend.h"
#include "vr_game_images.h"
#include "vr_paint_panel.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 14/11 (user: "just copy it"): MODWVR 1.1.5's eight numbered holsters on the body and
   *    its "hold A / X to use" for what is pulled out of them
   *
   * Ported from MODWVR 1.1.5 (DLL e14567bc1c7d: the
   * module 0x10219000..0x10222000, exact reading in fnv-re/modwvr-exato-coldres-8.md).
   *
   * - Eight places on the body, numbered like the game's hotkeys (hotkey n = holster n; the ammunition swap, 2, is empty). Each:
   *   forward, to the right, up, radius (metres from the eye, on the body's heading), on / off. Saved in
   *   fnvvr\holsters8.ini in MODWVR's format ([SavedSlots] "N f r u radius", [SavedSlotsOn] "on a..h" and "show 0/1").
   * - Grip pressed in a holster (radius + 2 cm) and the hand taken out of it (radius + 4 cm) with the grip held: that hotkey's
   *   item comes to the hand: a weapon is drawn (equipped first if it is not), anything else is pulled out.
   * - Grip pressed in one and held there 3 s (pulse 1.0 for 0.25 s): the holster follows the hand; let go (pulse 0.6 for 0.08 s):
   *   it is there, saved. The other hand's grip, pressed while it is carried, resizes it by the ratio of that hand's distance
   *   now to when it took hold (5 to 45 cm; a tick each cm).
   * - The hotkey wheel: A pressed over a cell toggles that holster on / off (back to its place); A with no cell toggles the
   *   spheres' "always shown" (else shown 3 s after a change and while a hand moves one).
   * - Hold A (right) / X (left) 1 s with the item pulled out in that hand: it is used (the game's hotkey use); full health
   *   refuses a Stimpak. The grip opened first: it goes back, nothing spent.
   */
  constexpr uint32_t VrHolsterCount = 8;

  void vrHolsters8Configure(bool holsters, bool holdUse);
  bool vrHolsters8Enabled();

  /**
   * \brief 17/11 (user: "when I add a weapon through the Pip-Boy, it must appear on my back"): a weapon equipped from the Pip-Boy that is in no
   *    hotkey is put in a free numbered holster (the hotkey of its number), the back one for a long gun, the lowest for a pistol; said in the log
   *
   * Called every frame with the equipped weapon (a form, \p type its animation type, -1 none) and whether the Pip-Boy is open
   */
  void vrHolsters8NoteEquip(const uint8_t* weapon, int32_t type, bool pipBoyOpen, uint64_t now);
  bool vrHoldUseEnabled();

  /// 14/11: the VR menu's Coldres rows: a holster on / off (off: no ball, no zone, no pull), and the spheres' mode (0 only when something
  /// moves, 1 always, 2 never)
  bool vrHolsters8On(uint32_t slot);
  void vrSetHolsters8On(uint32_t slot, bool on);
  uint32_t vrHolsters8BallMode();
  void vrSetHolsters8BallMode(uint32_t mode);

  /// 14/11 d3d9.vrHolsters8BodyYaw (True): the holsters' frame turns with the body's heading kept every frame (VrModwvrHolster::trackBody);
  /// False: as before (the heading kept only on a press, else the head's)
  void vrSetHolsters8BodyYaw(bool on);

  /// 20/11 (user: "remove the purple ball around the holster, keep only what is inside it"): d3d9.vrHolsterSpheres (False):
  /// the eight holsters' purple spheres not drawn; their numbers and names shown as before, everything else unchanged
  void vrSetHolsterSpheres(bool on);
  bool vrHolsterSpheres();
  /// 01/12 (MODWVR 1.2): a hand inside a numbered holster (or the backpack zone over a shoulder) buzzes (d3d9.vrHolsterInsideHaptic, its
  /// strength d3d9.vrHolsterInsideHapticAmp); the VR menu's row switches it for the session
  void  vrSetHolsterInsideHaptic(bool on, float amp);
  void  vrSetHolsterInsideHapticOn(bool on);
  bool  vrHolsterInsideHaptic();
  float vrHolsterInsideHapticAmp();
  bool vrHolsters8BodyYaw();

  struct VrHotKeyItem;

  /// 14/11 (Filthy Casual port): the item on hotkey slot \p slot (0 to 7), as the holsters last read it; false if none
  bool vrHolsters8Key(int32_t slot, VrHotKeyItem& item);

  struct VrHolsters8Input {
    bool        active      = false;
    uint64_t    now         = 0;
    bool        recentred   = false;
    VrPose      head;
    bool        tracked[2]  = { };
    VrPose      hand[2];
    bool        grip[2]     = { };
    /// That hand takes something else: it starts nothing here
    bool        busy[2]     = { };
    /// The hand's A (right) / X (left), as pressed
    bool        key[2]      = { };
    bool        weaponOut   = false;
    const void* weapon      = nullptr;
    int32_t     type        = -1;
    /// The player's action (-1 none, 0 equip, 1 unequip)
    int32_t     action      = -1;
    bool        editHold    = false;
    /// The body's heading, level unit vectors in tracking space (forward, right)
    bool        axesKnown   = false;
    VrVector3   forward     = { 0.0f, 0.0f, -1.0f };
    VrVector3   right       = { 1.0f, 0.0f, 0.0f };
    /// 17/11 (MODWVR 1.1.6's bone-anchored holsters): the body's bones as drawn now, in tracking space (metres): origin and the bone's three axes (its local X, Y, Z)
    /// in the order MODWVR's anchors have: 0 pelvis, 1 chest, 2 left thigh, 3 right thigh, 4 left shin, 5 right shin, 6 left upper arm, 7 right upper arm, 8 left forearm,
    /// 9 right forearm
    struct Anchor {
      bool      known = false;
      VrVector3 at    = { };
      VrVector3 axis[3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
      /// 18/11: tracking metres in one metre of the body (a bone record's x y z are the body's metres, as MODWVR's x U and the editor's reference body)
      float     metre = 1.0f;
    };
    Anchor      anchor[10];
    /// 18/11 (fnvvr\holsters8-body.json, for the holster editor): the body's main joints (VrPlayerBody::jointWorld's order) with their world scale, and the game's
    /// ground under the body with the body's scale; only filled while vrHolsters8BodyExportWanted()
    static constexpr uint32_t JointCount = 16;
    Anchor      joint[JointCount];
    float       jointScale[JointCount] = { };
    bool        groundKnown = false;
    VrVector3   ground      = { };
    float       bodyScale   = 1.0f;
  };

  /// 18/11: fnvvr\holsters8-body.json (the body as drawn, for the holster editor's "Carregar corpo do jogo") is waited for: the joints are to be taken
  bool vrHolsters8BodyExportWanted();
  /// 18/11: write fnvvr\holsters8-body.json again \p delayMs after the next holsters' update (the calibration: the body's scale settles first)
  void vrHolsters8RequestBodyExport(const char* why, uint32_t delayMs);

  /**
   * \brief 18/11 (user: "the Stimpak slot and the ammunition pouch in the same standard as the 8 holsters"): two more places on the body, bone-anchored like the
   *    holsters (an anchor of the same ten, x y z in the body's metres in that bone's axes, radius, on / off), placed by the same path (vr_holsters8 update: bone x
   *    offset x metre, into the holsters' body frame, eased 0.25 s), saved in fnvvr\holsters8.ini in our own section (MODWVR.state's [SavedNeck] / [SavedPouch] are
   *    other formats: offsets from MODWVR's places, the pouch's anchor a 0..3 torso index with a game-unit transform):
   *      [FnvvrBodySlots]
   *      stim=bone chest x y z radius on      (or stim=auto 0 0 0 radius on: FNVVR's own place, fnvvr\body_slots.ini's offset)
   *      ammo=bone chest x y z radius on
   *    0 = the stim at the neck (VrBodySlot::Neck), 1 = the ammunition pouch (VrBodySlot::Pouch). Only WHERE they sit: the stab and the reload are unchanged.
   *    A place with no record yet keeps FNVVR's place until the body has been drawn 5 s, then it is bound to the nearest torso / leg bone where it is (logged, saved).
   */
  constexpr uint32_t VrHolsterExtraCount = 2;
  /// The record exists (its radius / on are these, not body_slots.ini's)
  bool  vrHolsters8ExtraOwned(uint32_t extra);
  float vrHolsters8ExtraRadius(uint32_t extra);
  void  vrSetHolsters8ExtraRadius(uint32_t extra, float radius);
  bool  vrHolsters8ExtraOn(uint32_t extra);
  void  vrSetHolsters8ExtraOn(uint32_t extra, bool on);
  bool  vrHolsters8ExtraSave();
  /// Where it sits now on its bone (tracking space, at \p head as it is now), false when not bone-anchored or the body is not drawn (FNVVR's place then)
  bool  vrHolsters8ExtraPlace(uint32_t extra, const VrVector3& head, VrVector3& at);
  /// 30/11 (diagnostic): the pouch's place from its bone before the ease and eased (the holsters' frame: forward, right, up; m),
  /// its bone from the eye and the frame's forward (tracking space); false while it has no place on a bone
  bool  vrHolsters8PouchDiag(VrVector3& raw, VrVector3& eased, VrVector3& bone, VrVector3& frameFwd);
  /// The place its system uses this frame (tracking space) with the head then, its radius and on: for the migration and holsters8-body.json
  void  vrHolsters8ExtraReport(uint32_t extra, const VrVector3& at, const VrVector3& head, float radius, bool on);
  /// Carried 3 s and let go at \p hand (tracking): bound to the nearest torso / leg bone there and saved; false when no bone is known (FNVVR's offset only then)
  bool  vrHolsters8ExtraDrop(uint32_t extra, const VrVector3& hand, const VrVector3& head, const char* by);

  struct VrHolsterPulse {
    int32_t hand    = -1;
    float   amp     = 0.0f;
    float   seconds = 0.0f;
  };

  struct VrHolsters8Output {
    VrHolsterPulse pulses[4];
    uint32_t       pulseCount = 0;
    /// A weapon to draw in that hand now (it is the equipped one): -1 none
    int32_t        drawHand   = -1;
    /// That hand's A / X is the holsters' (an item pulled out): kept from the game
    bool           takeKey[2] = { };
    /// 14/11 (Filthy Casual port): the item pulled out into that hand was used by hold A / X this frame
    bool           usedHand[2] = { };
    /// A message for the HUD (empty: none)
    std::string    message;
    /// 16/11 (MODWVR 1.1.6's dual wield): a gun pulled from a holster while a weapon is out: the second gun for that hand (vr_offhand.cpp)
    int32_t        offhandHand  = -1;
    int32_t        offhandSlot  = -1;
    const uint8_t* offhandForm  = nullptr;
    uint32_t       offhandCount = 0;
    std::string    offhandName;
  };

  /// What to draw: a holster's place (tracking space) and radius (m), shown or not, and an item pulled out
  struct VrHolsterView {
    bool       visible[VrHolsterCount] = { };
    VrVector3  at[VrHolsterCount]      = { };
    float      radius[VrHolsterCount]  = { };
    bool       moving                  = false;
    std::string name[VrHolsterCount];
  };

  class VrHolsters8 {

  public:

    VrHolsters8Output update(const VrHolsters8Input& in);

    /// 18/11: when update did not run this frame (Troca de arma = Roleta, a hand-to-hand weapon, d3d9.vrHolsters8 = False): only the places on the bones (the holsters', the
    /// stim's and the pouch's, their move into holsters8.ini) and holsters8-body.json; no gesture, no sphere
    void updatePlaces(const VrHolsters8Input& in);

    /// A hand's grip is the holsters': a pull waiting, a holster carried, an item pulled out
    bool takesGrip(uint32_t hand) const;

    /// A hand has an item pulled out
    /// 14/11: the holster this hand carries (the 3 s hold armed), or -1; and dropping that carry (the holster was switched off in the world)
    int32_t carriedSlot(uint32_t hand) const {
      return hand < 2 && m_carry[hand].armed ? m_carry[hand].slot : -1;
    }

    bool holdsItem(uint32_t hand) const {
      return hand < 2 && m_item[hand].slot >= 0;
    }

    /// 14/11 (Filthy Casual port, vr_filthy_snacks): the hotkey slot of the item pulled out into a hand, or -1
    int32_t itemSlot(uint32_t hand) const {
      return hand < 2 ? m_item[hand].slot : -1;
    }

    /// 14/11: the item pulled out into a hand was used another way (at the mouth): the holster forgets it, nothing put back
    void itemUsed(uint32_t hand);

    /// The hotkey wheel's A: toggles holster \p slot (0 to 7), or the spheres' mode when \p slot is -1. Returns the HUD message
    std::string toggle(int32_t slot, uint64_t now, VrHolsterPulse& pulse, int32_t hand);

    /// 01/12 (MODWVR 1.2 fn 0x10260090): the numbered holster (0 to 7) the hand at \p at (tracking space) is inside now, -1 none
    int32_t insideHolster(uint32_t hand, const VrVector3& at) const;

    /// The equipped weapon is bound to a holster that is on (the shoulder is not where it is drawn from)
    bool weaponBound(const void* weapon);

    /// A weapon equipped for a holster draw is waited for: the hand, or -1
    int32_t equipHand() const {
      return m_equipHand;
    }

    VrHolsterView view() const;

    /// 07/12 (vr_vis_holsters.cpp): holster \p slot's place this frame (tracking space; the carried one at its old place) and radius (m);
    /// false while the body's frame is not known
    bool placeOf(uint32_t slot, VrVector3& at, float& radius) const;

  private:

    struct Carry {
      int32_t  slot   = -1;
      float    timer  = 0.0f;
      bool     armed  = false;
    };

    struct Item {
      int32_t     slot   = -1;
      uint64_t    since  = 0;
      float       held   = 0.0f;
      bool        refusedFull = false;
    };

    // The zones a pull waits in, the timed hold, the item pulled out
    int32_t     m_pending[2]  = { -1, -1 };
    Carry       m_carry[2];
    Item        m_item[2];
    bool        m_gripWas[2]  = { };
    uint64_t    m_tick        = 0;

    // The resize (the other hand's grip while a holster is carried)
    int32_t     m_resizeHand  = -1;
    float       m_resizeDist0 = 0.0f;
    float       m_resizeRad0  = 0.0f;
    int32_t     m_resizeStep  = 0;

    // The weapon equipped for a draw
    int32_t     m_equipHand   = -1;
    int32_t     m_equipSlot   = -1;
    const void* m_equipForm   = nullptr;
    uint64_t    m_equipSince  = 0;

    // The frame the places are in, and what the last frame showed
    bool        m_axesKnown   = false;
    VrVector3   m_eye         = { };
    VrVector3   m_fwd         = { 0.0f, 0.0f, -1.0f };
    VrVector3   m_rgt         = { 1.0f, 0.0f, 0.0f };
    VrHolsterView m_view;
    VrHolsters8Input::Anchor m_anchor[10];
    uint64_t    m_boundAt     = 0;
    const void* m_boundWeapon = nullptr;
    bool        m_bound       = false;

    VrVector3 slotAt(uint32_t slot) const;
    // 18/11: fnvvr\holsters8-body.json when one is waited for
    void      exportBody(const VrHolsters8Input& in);
    // 18/11: the bone-anchored holsters' places this frame (update and updatePlaces)
    void      placeHolsters(float dt);
    int32_t   zoneOf(const VrVector3& hand, float margin) const;
    void      pulse(VrHolsters8Output& out, int32_t hand, float amp, float seconds) const;

  };

  /// The numbers shown at the holsters (one small panel each): the holster's number, and below it what its hotkey holds
  class VrHolsterLabels {

  public:

    VrHolsterLabels(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    void update(const VrPose& head, const VrHolsterView& view);

    void hideAll();

  private:

    struct Label {
      VrPaintPanel panel;
      VrPaintList  list;
      std::string  text;
      bool         drawn = false;

      Label(VrPainter& painter, IVRBackend& backend, VrPanelId id);
    };

    VrGameImages&            m_images;
    std::array<Label*, VrHolsterCount> m_labels = { };
    bool                     m_failed = false;

  public:

    ~VrHolsterLabels();

  };

}
