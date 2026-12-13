#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "../../util/thread.h"

#include "vr_magazine.h"
#include "vr_reload_animation.h"

namespace dxvk {

  /**
   * \brief 30/10: a round in the chamber and partial magazines (d3d9.vrMagazineRounds, on by default)
   *
   * A magazine taken out keeps its rounds, one stays chambered; a full one pushed in with a round chambered is one
   * over capacity; let go of at the pouch (behind the back) its rounds are kept, anywhere else it is lost with them.
   */
  void vrSetMagazineRounds(bool enabled);

  /**
   * \brief 22/11 (user: "on the shotguns where I pull the pump, the pull done by the second hand already on the gun"): d3d9.vrPumpSupportHand (True)
   *
   * A pump gun (its forend '##Stock', VrWeaponHand::rackPump) held with both hands, the gun in the right hand: while its action must be worked
   * (a shot left the spent shell, the last round fired, a jam) the left hand on the gun pulls the pump back along it and pushes it forward
   * again to chamber the next round. The grab of the pump with the left trigger (the left hand off the gun) is unchanged
   */
  void vrPumpSupportHandConfigure(bool on);
  bool vrPumpSupportHand();

  /**
   * \brief 22/11 (user: "make the system to eject the magazines by pressing A"): d3d9.vrEjectMagazineButton (True)
   *
   * A pressed ejects the magazine of the gun in the RIGHT hand, X the one of the gun in the LEFT hand (the main gun drawn there, or the wheel's second
   * gun, vr_offhand): it is taken out as the hand takes it (its rounds in it, one left chambered with a rack part) and let go of at once at the well,
   * so it falls as a magazine let go of does (picked up, its rounds come back; else they are lost). Only a detachable magazine in the weapon, the
   * weapon out, nothing the game would activate (Interface::GetActivateREFR), and what the renderer allows (in game, no menu, wheel, vehicle, Titan,
   * bullet time, loot panel, nothing held by that hand, not at a holster, no other face button of a chord held)
   */
  void vrEjectMagazineButtonConfigure(bool on);

  /**
   * \brief The renderer, each frame, for A (\p hand 1, VrAction::Activate) and X (\p hand 0, VrAction::Reload) as pressed, after the other users of
   *    those buttons took theirs
   *
   * \returns true while this press is the eject's (from its first frame until it is let go): the renderer withholds it from the game
   */
  bool vrReloadTakesEjectButton(uint32_t hand, bool pressed, bool allowed);

  /// 14/11: the call items (Titan Drop Marker, Sinalizador do Vertibird) reloaded by the game, never refused for the hands
  /// (d3d9.vrCallItemsGameReload, True; False: as any hand-reloaded weapon)
  void vrSetCallItemsGameReload(bool on);

  /// 20/11 (DIAGNOSTIC ONLY, user: a weapon picked from the Pip-Boy or the wheel moves the arm): logs for 3 s what the player's animations do after
  /// an equip or a draw (the action, the groups of each section, the weapon out, FNVVR's placement), each change once
  void vrEquipDiagStart(const char* what);

  /**
   * \brief What the hands do in a frame, for the manual reload
   *
   * Poses in the game world. A pose is \c nullptr when it is not tracked,
   * or when the game is not in play (menus, Pip-Boy, loading).
   */
  struct VrManualReloadInput {
    const VrGameCameraPose* head      = nullptr;
    const VrGameCameraPose* rightHand = nullptr;
    const VrGameCameraPose* leftHand  = nullptr;
    /// The left hand holds or supports the weapon
    bool                    leftOnWeapon = false;
    /// The magazine action (the left trigger) is held
    bool                    grip = false;
    /// 30/10: the grip (TwoHandGrip) is held: it holds a magazine picked up from the ground
    bool                    holdGrip = false;
    /// 07/11 (MODWVR's pouch): where the spare hangs on the chest (game world)
    bool                    hasPouch = false;
    VrVector3               pouch;
    /// 11/11: the magazine editor's place at the holster (VrMagazineInput::holster), and a magazine taken now
    bool                    hasHolster = false;
    VrVector3               holster;
    bool                    forceTake = false;
    /// 30/10: the fallen magazine the left hand holds (VrPhysicsGrab::posedRef), or 0
    uint32_t                floorMagazine = 0;
    /// Where the magazine sits in the weapon, in the right hand's frame
    /// (VrWeaponHand::magazineWell), or \c nullptr without a magazine
    const VrVector3*        well = nullptr;
    /// 29/10: the magazine's bound radius (m)
    float                   wellRadius = 0.0f;
    /// Direction the magazine comes out along, in the right hand's frame
    /// (VrWeaponHand::magazineAxis), valid with the well
    VrVector3               axis;
    /// Where a magazine held by the left hand has its centre, in the left
    /// hand's frame (VrWeaponHand::magazineHeld), valid with the well
    VrVector3               held;
    /// The magazine is the round the weapon fires, a launcher's missile or
    /// mini-nuke (VrWeaponHand::magazineFired), valid with the well
    bool                    fired = false;
    /// Where the rack part's centre is home, in the right hand's frame
    /// (VrWeaponHand::rackPart), or \c nullptr without one
    const VrVector3*        rack = nullptr;
    /// Direction it is pulled back along, in the right hand's frame, and
    /// how far in metres, valid with the rack part
    VrVector3               rackAxis;
    float                   rackTravel = 0.0f;
    /// 29/10: how much further back it is also taken, in metres
    float                   rackBehind = 0.0f;
    /// 08/11 (MODWVR's): the rack part's bound radius (m), whether it is a lever (taken by the grip too)
    float                   rackRadius = 0.0f;
    bool                    rackLever = false;
    /// 22/11 (d3d9.vrPumpSupportHand): the rack part is a pump's forend (VrWeaponHand::rackPump), and the gun in the right hand is held
    /// with both hands (VrWeaponHand::heldByBothHands, the left grip on it): the support hand works the pump
    bool                    rackPump = false;
    bool                    supportOnGun = false;
    /// 23/11 (d3d9.vrTubeSelfLoading): the rack part is an operating rod or charging handle (VrWeaponHand::rackSelfLoading): a tube gun
    /// with it cycles itself, it is not worked after each shot
    bool                    rackSelfLoading = false;
    /// Direction the barrel of a break action points along from its breech
    /// (the well), in the right hand's frame (VrWeaponHand::actionBarrel),
    /// or \c nullptr if the weapon is not a break action
    const VrVector3*        barrel = nullptr;
    /// Where the left controller is as the loading loop puts its round in
    /// its place, in the right hand's frame (VrWeaponHand::roundPort), or
    /// \c nullptr if the weapon is not loaded round by round
    const VrVector3*        port = nullptr;
    /// Where the lock over the magazine turns about, in the right hand's
    /// frame (VrWeaponHand::lockPivot), or \c nullptr without one
    const VrVector3*        lock = nullptr;
    /// Axis it turns about to open, from the pivot to its middle (in game
    /// units) and how far it turns, in radians, valid with the lock
    VrVector3               lockAxis;
    VrVector3               lockArm;
    float                   lockAngle = 0.0f;
    /// Axis a revolver is flicked open about, in the right hand's frame
    /// (VrWeaponHand::actionRoll), or \c nullptr if the weapon is not a
    /// revolver
    const VrVector3*        roll = nullptr;
    /// Time since the last frame, in seconds
    float                   frameTime = 0.0f;
    /// The game's reload animation of the weapon, for its sounds, or
    /// \c nullptr
    const VrReloadAnimation* animation = nullptr;
    /// 20/11 (diagnostic only): the main gun in the LEFT hand (the roles swapped): each press of the magazine hand's trigger / grip logged
    bool                    swapDiag = false;
    bool                    swapFrameKnown = false;
  };

  /**
   * \brief What the left hand did in a frame, for the manual reload
   */
  struct VrReloadEvents {
    VrMagazineEvent magazine = VrMagazineEvent::None;
    VrRackEvent     rack     = VrRackEvent::None;
    VrBreakEvent    action   = VrBreakEvent::None;
    VrRoundEvent    round    = VrRoundEvent::None;
    VrLockEvent     lock     = VrLockEvent::None;
    /// The weapon jammed since the last frame
    bool            jammed   = false;
    /// 22/11 (d3d9.vrPumpSupportHand): the pump pulled back far enough by the support hand this frame (a click on that hand)
    bool            pumpBack = false;
  };

  /**
   * \brief Reloading the weapons with the hands
   *
   * Every reload of the player goes through one entry of the
   * PlayerCharacter vtable, which is replaced, see findings/reload.md §3.
   * Each reload is logged with its caller, its arguments and the clip
   * before and after, and the game's jams of the player's weapon are
   * logged where StartAttack looks up their animation.
   *
   * Phase 1 (findings/reload.md §8): weapons with a detachable magazine or
   * cell are reloaded by hand, see VrMagazineHand. For them the reload
   * control and the automatic reload when a shot empties the clip are
   * refused, so an empty clip clicks. Taking the magazine out empties the
   * clip, which loses no round (the clip is a view on the inventory), and
   * pushing one in fills it through the game's own reload with no
   * animation. The magazine goes out and in with the sounds of the
   * weapon's reload animation. Every other reload (equipping, V.A.T.S., an ammunition
   * swap...) is the game's, and puts the magazine back in the weapon.
   *
   * Phase 2 (findings/reload.md §8.3): a weapon with a rack part has a
   * round chambered while its clip is not empty. Taking its magazine out
   * leaves the chambered round (a clip of one). A magazine pushed in with
   * nothing chambered fills the clip only once the weapon is racked, see
   * VrRackHand; until then the rack part is locked back. Racking with the
   * magazine out takes the chambered round out (it stays in the
   * inventory).
   *
   * Phase 3 (findings/reload.md §8.4): when the game rolls a jam of a
   * weapon reloaded by hand, its jam animation is not played and the
   * weapon stays jammed: the game sees an empty clip when an attack
   * starts, so the trigger only clicks, and the rack part rests part of
   * the way back. Racking clears the jam; without a rack part, taking
   * the magazine out does. In V.A.T.S. the game's own jam is kept.
   *
   * Phase 5a (findings/reload.md §8.7, §8.10): a weapon loaded round by
   * round (tube or lever action, and a revolver's loading gate) is loaded
   * from a handful of rounds taken behind the back: brought to the
   * loading port, the hand plays the game's loading loop, and each round
   * the loop puts in its place is added by the game's own looping reload
   * with no animation, see VrRoundLoader. The loop's sounds play as the
   * game plays them. A full weapon refuses the round and the loop stops.
   * When a weapon with a rack part (its lever) fires its last round,
   * nothing is chambered: it does not fire until rounds are loaded and its
   * action is worked. Its jams are held as above; one with nothing to rack
   * keeps the game's jam.
   *
   * Phase 5b (findings/reload.md §8.8): a break action is opened and closed
   * with the left trigger near its barrel, see VrBreakHand. Opening it
   * throws its shells out (the clip is emptied, which loses no round, and
   * clears a jam); while it is open it does not fire. Its shells are taken
   * behind the back and pushed into the open breech as a magazine is,
   * where the game's own reload with no animation fills the clip.
   *
   * Phase 5c (findings/reload.md §8.9): a revolver's cylinder is swung out
   * and closed with a flick of the right wrist, see VrFlickHand. Swinging
   * it out throws its cases out (the clip is emptied, which loses no
   * round, and clears a jam); while it is open it does not fire. Its speed
   * loader is taken behind the back and pushed into the open cylinder as
   * a magazine is. A revolver loaded round by round opens its loading gate
   * instead, which empties nothing: its rounds only go in while it is
   * open.
   *
   * Phase 5d (findings/reload.md §8.12): the heavy weapons' ammunition
   * boxes, cells and canisters are magazines. A launcher's magazine is the
   * round it fires: once it is fired the tube is empty, and a new missile or
   * mini-nuke taken behind the back is pushed into it as a magazine is.
   * Nothing is taken out of a launcher, and its jams are the game's.
   * Flamers and incinerators have no part to take out and keep the game's
   * reload (user, 2026-10-22). The lock
   * over the minigun's and the grenade machineguns' box is turned open
   * before the box comes out, and shut once one is in, see VrLockHand:
   * while it is open the weapon does not fire, and while it is shut no
   * box goes out or in.
   *
   * When the hand reaches behind the back with no rounds left, the game's
   * no ammo message of V.A.T.S. is shown on the HUD, at most once while it
   * is shown (findings/reload.md §4.1).
   *
   * The reloads may be started from the game's other threads, so the clip
   * left to watch is shared under a lock, and the weapon reloaded by hand
   * is atomic.
   */
  class VrManualReload {

  public:

    ~VrManualReload();

    /**
     * \brief Replaces the player's reload and watches the jams
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrManualReload> install();

    /**
     * \brief Logs the clip of a recent reload when it changes
     *
     * The game fills the clip through its equipment queue a frame or so
     * after the reload starts. Called once per frame on the game's main
     * thread.
     */
    void update();

    /**
     * \brief Turns the reload with the hands on or off
     *
     * Off, every weapon is reloaded as in the game.
     */
    void setEnabled(bool enabled);

    bool enabled() const {
      return m_enabled;
    }

    /**
     * \brief Follows the hands and reloads the weapon in the right hand
     *
     * Called once per frame on the game's main thread, while the game
     * is not running its update.
     *
     * \returns What the left hand did with the magazine and the rack part
     */
    VrReloadEvents updateHands(const VrManualReloadInput& input);

    /**
     * \brief Where the magazine is drawn, see VrWeaponHand::setMagazine
     */
    VrMagazineState magazineState() const {
      return m_loadsRounds
        ? (m_rounds.state() == VrRoundState::Empty ? VrMagazineState::InWeapon : VrMagazineState::InHand)
        : m_magazine.state();
    }

    /**
     * \brief Where the handful of rounds is, see VrWeaponHand::setRoundLoop
     */
    VrRoundState roundState() const {
      return m_rounds.state();
    }

    /**
     * \brief Time in the loading loop, see VrWeaponHand::setRoundLoop
     */
    float roundTime() const {
      return m_rounds.time();
    }

    /**
     * \brief How far the magazine is out along its well, see VrMagazineHand::seat
     */
    float magazineSeat() const {
      return m_magazine.seat();
    }

    /// 19/11 (guided insert): see VrMagazineHand::guide
    float magazineGuide() const {
      return m_magazine.guide();
    }

    float magazineGuideAlong() const {
      return m_magazine.guideAlong();
    }

    /**
     * \brief Whether the left hand holds the rack part, see VrWeaponHand::setRack
     */
    bool rackHeld() const {
      return m_rack.held();
    }

    /**
     * \brief How far back the left hand holds the rack part, see VrRackHand::pull
     */
    float rackPull() const {
      // 22/11 (d3d9.vrPumpSupportHand): or the pump worked by the support hand
      return m_rack.shown() > m_pumpShown ? m_rack.shown() : m_pumpShown;
    }

    /// 22/11 (d3d9.vrPumpSupportHand): how far back the support hand holds the pump (m), 0 when it does not work it; the drawn left hand rides with it
    float pumpSupportPull() const {
      return m_pumpOn ? m_pumpShown : 0.0f;
    }

    /**
     * \brief Whether the action of the weapon in the hand is open, see
     *    VrWeaponHand::setActionOpen
     */
    bool actionOpen() const {
      return m_action.open() || m_flick.open();
    }

    /**
     * \brief How far the lock over the magazine is turned open, see
     *    VrWeaponHand::setLock
     */
    float lockTurn() const {
      return m_lock.turn();
    }

    /**
     * \brief Whether the left hand holds a magazine or rounds, or
     *    works the rack part or the lock
     */
    /// 30/10: the left hand holds a magazine picked up from the ground (its grip holds it, not on the weapon)
    bool holdsFloorMagazine() const {
      return m_floorMagazine;
    }

    /// 30/10: the ammunition of a round the rack threw out of the chamber since the last call, or null
    const uint8_t* takeEjectedRound() {
      const uint8_t* ammo = m_ejectedRound;
      m_ejectedRound = nullptr;
      return ammo;
    }

    /// 07/11 (MODWVR's pouch, fnv-re/modwvr-exato-bolsa.md §7): a spare magazine hangs on the chest (rounds beyond the
    /// clip, a magazine weapon)
    bool spareShown() const {
      return m_spareShown;
    }

    bool leftHandBusy() const {
      VrMagazineState magazine = m_magazine.state();

      return magazine == VrMagazineState::InHand || magazine == VrMagazineState::Seating
          || m_rounds.state() != VrRoundState::Empty || m_rack.held() || m_lock.held();
    }

    /**
     * \brief Whether the weapon in the hand has a lock over its magazine
     *    turned by hand, see VrWeaponHand::setLock
     */
    bool lockDriven() const {
      return m_hasLockPart;
    }

    /**
     * \brief How far back the rack part rests, see VrWeaponHand::setRack
     */
    float rackRest() const {
      return m_rackRest;
    }

    /**
     * \brief Whether the left hand holds a magazine or rounds taken behind
     *    the back, which \ref cycleAmmo can change
     */
    bool holdsAmmo() const;

    /**
     * \brief The ammunition the left hand holds, valid with \ref holdsAmmo
     *
     * The clip's type while rounds of it are left, as the hand took it; it
     * goes into the weapon with the magazine or rounds, see
     * findings/quick-menu.md §6, decision 3.
     */
    const uint8_t* heldAmmo() const {
      return m_heldAmmo;
    }

    /**
     * \brief Makes the ammunition in the left hand the next type with rounds left
     *
     * \returns \c false if nothing changed
     */
    bool cycleAmmo();

    /**
     * \brief Where the reload of the weapon in the hand stands, for the
     *    parts that glow, see vrPartsToWork
     */
    VrReloadSituation situation() const;

    /// 22/11 (d3d9.vrEjectMagazineButton): asks the eject of the main gun's magazine by the button for the next updateHands (\p leftGun: X with the
    /// gun in the left hand, else A with it in the right); false and why when it cannot be
    bool askEjectByButton(bool leftGun, std::string& why);

    /// 22/11: the main gun is in the LEFT hand (the reload's roles swapped) at the last updateHands
    bool swappedForButton() const {
      return m_btnSwapped;
    }

  private:

    VrManualReload() = default;

    // 22/11 (d3d9.vrEjectMagazineButton): asked by the button, done in the next updateHands; what that one saw for the button's checks
    bool            m_ejectAsked = false;
    bool            m_btnSwapped = false;
    bool            m_btnWell    = false;
    bool            m_btnFired   = false;
    bool            m_btnLocked  = false;

    dxvk::mutex     m_mutex;

    // Frames left during which the clip of the last reload is watched, and
    // the clip count logged last
    uint32_t        m_watchFrames = 0;
    int32_t         m_watchedClip = 0;

    bool            m_enabled = true;

    // Weapon reloaded by hand (TESObjectWEAP*), compared but not
    // dereferenced by the reload hook
    std::atomic<const uint8_t*> m_handWeapon = { nullptr };

    // Weapon equipped at the last frame, and the last one a magazine was
    // found on, compared but not dereferenced
    const uint8_t*  m_lastWeapon = nullptr;
    const uint8_t*  m_wellWeapon = nullptr;

    VrMagazineHand  m_magazine;
    VrRoundLoader   m_rounds;
    // The weapon in the hand is loaded by m_rounds
    bool            m_loadsRounds = false;
    VrRackHand      m_rack;
    // 22/11 (d3d9.vrPumpSupportHand): the pump worked by the support hand: on this frame and the last, the distance between the controllers it is
    // measured from (m), how far back it is pulled and shown (m, the shown one springs home when let go of), pulled back far enough (the push forward
    // then chambers), worked this frame, logs
    bool            m_pumpOn = false;
    bool            m_pumpWas = false;
    float           m_pumpRef = 0.0f;
    float           m_pumpPull = 0.0f;
    float           m_pumpShown = 0.0f;
    bool            m_pumpBack = false;
    bool            m_pumpRackedNow = false;
    uint32_t        m_pumpLogs = 0;
    VrBreakHand     m_action;
    VrFlickHand     m_flick;
    VrLockHand      m_lock;
    // The weapon in the hand has a lock over its magazine
    bool            m_hasLockPart = false;

    // The right hand at the last frame, to tell how fast it turns
    VrGameCameraPose m_lastRight;
    bool            m_hasLastRight = false;

    // A magazine went in with nothing chambered: racking fills the clip.
    // The clip count at the last frame, to tell when the game fills it, and
    // whether the rack part is locked back.
    bool            m_pendingFill = false;
    int32_t         m_lastClip = 0;
    bool            m_lockedBack = false;

    // Frames left until the clip a rack filled is counted: the rack part
    // is not locked back meanwhile
    uint32_t        m_fillFrames = 0;

    // 30/10: the rounds of the magazines (chamber, partial magazines), the
    // ammunition of the magazine in the hand, and the clip set once the
    // game filled it: frames left, and the clip before the fill
    VrMagazineRounds m_magRounds;
    bool            m_floorMagazine = false;
    const uint8_t*  m_ejectedRound = nullptr;
    const uint8_t*  m_magAmmo = nullptr;
    uint32_t        m_targetFrames = 0;
    int32_t         m_targetBefore = 0;

    // The weapon reloaded by hand is jammed, and it jammed since the last
    // frame; set by the game's attack, which may run on another thread
    std::atomic<bool> m_jammed     = { false };
    std::atomic<bool> m_jamStarted = { false };

    // The jams of the weapon reloaded by hand are held by the VR layer
    std::atomic<bool> m_holdsJam   = { false };

    // A weapon loaded round by round fired its last round and its action
    // was not worked since: it does not fire, as if jammed
    std::atomic<bool> m_unchambered = { false };

    // The action in the hand, or the lock over its magazine, is open: it
    // does not fire
    std::atomic<bool> m_actionOpen  = { false };

    // How far back the rack part rests, in metres
    float           m_rackRest = 0.0f;

    // How the weapon in the hand is reloaded and whether it has a rack
    // part, as seen at the last frame
    VrReloadKind    m_kind = VrReloadKind::None;
    bool            m_spareShown = false;
    bool            m_hasRackPart = false;

    // Clip count at which the weapon in the hand last refused a round, or
    // -1: it is full while its clip holds that many
    int32_t         m_refusedClip = -1;

    // The game's no ammo message can be shown, and how long the last one
    // shown has left, in seconds
    bool            m_showsNoAmmo = false;
    float           m_noAmmoTime  = 0.0f;
    bool            m_loggedNoAmmoSound = false;

    // Ammunition of the magazine or rounds taken behind the back
    // (TESAmmo*), compared but not dereferenced
    const uint8_t*  m_heldAmmo = nullptr;

    void loadHeldAmmo();

    void clearJam(const uint8_t* weapon, const char* how);

    void showNoAmmo();

    void watchClip(int32_t clip);

    // 30/10: the clip of a magazine just pushed in (or racked) is set once the game filled it
    void armClipTarget(uint8_t* player);
    void applyClipTarget(uint8_t* player, const uint8_t* weapon);
    // 30/10: a magazine let go of somewhere else than the pouch loses its rounds
    void loseRounds(const uint8_t* ammo, int32_t rounds, const uint8_t* weapon);

    void ejectMagazine(uint8_t* player, const uint8_t* weapon, const VrAnimationSound* sound,
      const VrVector3& well, bool chamber);

    void insertMagazine(uint8_t* player, uint8_t* weapon, const VrAnimationSound* sound,
      const VrVector3& well, bool chambered);

    void rackWeapon(uint8_t* player, uint8_t* weapon, const VrAnimationSound* sound, const VrVector3& rack);

    VrRoundEvent updateRounds(const VrManualReloadInput& input, uint8_t* player, uint8_t* weapon,
      bool active, bool closed);

    bool loadRound(uint8_t* player, uint8_t* weapon);

    void playLoopSounds(const VrRoundLoop& loop, const VrVector3& port) const;

    void cycleAction(uint8_t* player, uint8_t* weapon, const VrAnimationSound* sound, const VrVector3& rack);

    void openAction(uint8_t* player, const uint8_t* weapon, const VrAnimationSound* sound, const VrVector3& breech,
      bool cylinder);

    bool fillClip(uint8_t* player, uint8_t* weapon, const char* path);

    // 13/11 (user: "some shotguns have infinite ammo"): the clip never holds more rounds than the inventory; every
    // reload logged with its path, the clip and the inventory before and after (vr_reload_styles.h)
    struct ReloadAudit {
      bool           active  = false;
      const char*    path    = "";
      const uint8_t* weapon  = nullptr;
      const uint8_t* ammo    = nullptr;
      int32_t        clip    = 0;
      int32_t        held    = 0;
      uint32_t       frames  = 0;
    };

    ReloadAudit     m_audit;
    const char*     m_lastPath = "none";
    uint32_t        m_guarded  = 0;
    // Frames the tube gun reloaded by hand had no rack part found while it waited for its action to be worked
    uint32_t        m_noRackFrames = 0;

    void guardClip(uint8_t* player, const uint8_t* weapon);
    void beginAudit(uint8_t* player, const uint8_t* weapon, const char* path);
    void tickAudit(uint8_t* player, bool flush);
    void logClipChange(uint8_t* player, const uint8_t* weapon, const char* path, int32_t before, int32_t after,
      const char* note);

    static uint32_t __fastcall reloadHook(
            uint8_t*              player,
            void*                 unused,
            uint8_t*              weapon,
            uint32_t              animation,
            uint32_t              useMod,
            uint32_t              fromInventory);

    static int32_t __fastcall clipCountHook(
            uint8_t*              entry,
            void*                 unused);

    static uint32_t __fastcall jamGroupHook(
            uint8_t*              actor,
            void*                 unused,
            uint32_t              group,
            void*                 weaponEntry,
            uint32_t              checkHandToHand,
            void*                 animation);

  };


  /// 01/11: the rounds in the player's clip now, -1 without a clip
  int32_t vrPlayerClipRounds();

}
