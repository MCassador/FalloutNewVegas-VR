#pragma once

#include <cstdint>
#include <string>

#include "vr_body_slots.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 07/11 (user: "draw from the back exactly as MODWVR, nothing else with it, no doubled hands"; "passing the
   *    weapon from one hand to the other"): MODWVR's holsters and hands, read whole from its binary
   *    (fnv-re/modwvr-exato-coldre-troca.md, build 78e7e8a624ae: 0x101EB050, 0x101EBE00, 0x101EA920, 0x101DFE60,
   *    0x101D7660, 0x101C3F30, 0x101E3DFA..0x101E44B6)
   *
   * - Zones round a point under the neck, on a body heading that follows the head (70 degrees at most behind it,
   *   caught up after 3 s more than 45 degrees away; reset by a recentre or 2 s unseen): the hip (20 cm aside, 15 cm
   *   behind, 75 cm below, 15 cm round) and the shoulder (20, 15, 5 cm, 22 cm round). The left hand is tested first,
   *   the hip before the shoulder; any hand draws the one equipped weapon (types 0 to 13), none without one.
   * - A draw: the grip's press in a zone with no weapon out, no draw pending and that hand not taking something
   *   else; the weapon is that hand's at once (pulse 0.35 for 0.04 s, the grip taken from the game that frame). On a
   *   later frame, the game in no equip or unequip, the game's Ready is pressed once (0.12 s); cancelled when the grip
   *   opens or after 2.5 s. Out, the hand holds it.
   * - A weapon out that no hand took (the game drew it) is put away at once (SetWantWeaponDrawn false, the game in no
   *   action, 500 ms apart); a manual reload is ended first.
   * - Let go: the holding hand's grip open 0 s (0.06 s while the other hand supports it; 0.25 s when no hand holds it)
   *   releases it (pulse 0.25 for 0.03 s), hidden that frame, put away on the next.
   * - Passing (types 1 to 9): the weapon hand opens while the other supports it: a knife or a pistol (types 1, 3, 4)
   *   goes to the other hand by its handle; the others by the handle if that hand is within 12 cm of it, else held
   *   where it is. Held where it is and let go: frozen in the air, put away after 0.25 s unless a hand takes it by its
   *   handle (12 cm) or a support grip takes it where it is; the hand that had it closing at the handle takes it back.
   *   A hand-to-hand weapon is always the right hand's.
   *
   * Pure logic: the renderer gives it the poses (tracking space, metres, Y up, -Z ahead) and the game's state, and
   * acts on what it returns.
   */
  struct VrModwvrHolsterInput {
    /// In game, the player in first person, no V.A.T.S., no Pip-Boy or menu, the head tracked
    bool           active      = false;
    /// GetTickCount64
    uint64_t       now         = 0;
    bool           recentred   = false;
    VrPose         head;
    bool           tracked[2]  = { };
    VrPose         hand[2];
    /// The grips held (VrHand order: left, right)
    bool           grip[2]     = { };
    /// That hand takes something else (an object, a person, a magazine, the Pip-Boy): it draws nothing, takes nothing
    bool           busy[2]     = { };
    /// The equipped weapon (its form, -1 type without one) and whether it is out
    const void*    weapon      = nullptr;
    int32_t        type        = -1;
    bool           out         = false;
    /// The player's action (high process +0x2EC): -1 none, 0 equip, 1 unequip
    int32_t        action      = -1;
    /// A hand's throw is in progress (thrown weapons): nothing put away
    bool           throwing    = false;
    /// The support hand (the one not the weapon's) holds the weapon (latched on it, see VrStereoRenderer)
    bool           support     = false;
    /// Each hand's distance from the weapon's handle (m), large without one
    float          handle[2]   = { 1e9f, 1e9f };
    /// 11/11 (user: with the body holsters, adjusting the magazines meant pulling the gun from the back and holding its
    /// grip, the grip the editor drags with): the magazine editor is on: the weapon drawn stays in the right hand with
    /// its grip open, a draw waits without the grip, a draw from a holster goes to the right hand, no passing
    bool           editHold    = false;
    /// 14/11 (MODWVR 1.1.5, 0x10220220 / 0x1021c3e7: "weapons / items not bound to a holster use the old over-the-shoulder equip"):
    /// the equipped weapon is bound to a numbered holster that is on: the shoulder is not where it is drawn from
    bool           weaponBound = false;
    /// 14/11 (user: the spheres get in the way when mounted): riding a creature, in a vehicle: the hip / shoulder zones start nothing
    /// and move nothing (the grips are the ride's)
    bool           zonesOff    = false;
    /// 07/12 (armasolta0712, vr_gun_loose): the weapon let go flies loose (our copy): it stays out, hidden, put away by nobody, drawn by nobody
    bool           looseKeep   = false;
  };

  struct VrModwvrHolsterOutput {
    /// Press the game's Ready for 0.12 s (once a draw)
    bool           ready       = false;
    /// Put the weapon away now (SetWantWeaponDrawn false); quiet: the game had drawn it
    bool           putAway     = false;
    bool           quiet       = false;
    /// End the manual reload first
    bool           cancelReload = false;
    /// The grip taken from the game this frame (it drew)
    bool           consume[2]  = { };
    /// A pulse: -1 none
    int32_t        pulseHand   = -1;
    float          amplitude   = 0.0f;
    float          seconds     = 0.0f;
    /// 13/11 (MODWVR 1.1.4's adjustable hips, VrBodySlot): each hip's middle (tracking space, left then right), its
    /// zone's radius (m), and whether a hip is being moved now
    bool           hipsKnown   = false;
    VrVector3      hipAt[2]    = { };
    float          hipRadius   = 0.0f;
    /// 14/11: each hip's own radius (resizable, vrBodySlotRadius)
    float          hipRadiusEach[2] = { };
    bool           hipMoving   = false;
    /// 07/12 (armasolta0712): let go this frame (§2.8; put away on the next one unless looseKeep): by the hand that held it in that hand
    /// (-1: no hand, or held where it is by the other one), and the hip / shoulder zone that hand was in (nullptr none)
    bool           letGo       = false;
    int32_t        letGoHand   = -1;
    const char*    letGoZone   = nullptr;
  };

  enum class VrModwvrHold : uint32_t {
    /// In its hand (the right, or the left by its handle)
    Hand,
    /// Held where it was by the other hand (its place in that controller's frame, taken when it took it)
    WhereItIs,
    /// No hand: still in the air where it was
    Loose,
  };

  class VrModwvrHolster {

  public:

    VrModwvrHolsterOutput update(const VrModwvrHolsterInput& in);

    /// The weapon is the left hand's (MODWVR's 0x111D471D)
    bool weaponLeft() const { return m_left; }

    /// How it is held, and by which hand: -1 none
    VrModwvrHold hold() const { return m_loose ? VrModwvrHold::Loose : m_offHold ? VrModwvrHold::WhereItIs : VrModwvrHold::Hand; }
    int32_t holder() const;

    /// Counts the changes of hand (the weapon blended 0.15 s to its new place on each)
    uint32_t handChanges() const { return m_handChanges; }

    /// The weapon is shown: out (or being drawn) and held by a hand (MODWVR 0x1032F080)
    bool visible() const { return m_visible; }

    /// The hand waiting for its draw: -1 none
    int32_t pending() const { return m_pending; }

    /// That hand's grip is the holster's: it draws (or waits for its draw), or holds the weapon
    bool takesGrip(uint32_t hand) const;

    /// 11/11: the magazine editor asks for the equipped weapon in the right hand (with editHold on the next updates):
    /// false while a draw is waiting already
    bool requestDraw(uint64_t now);

    /**
     * rief 14/11 (MODWVR 1.1.5's numbered holsters, vr_holsters8.cpp): the equipped weapon is drawn by \p hand now, as a press
     *    in a zone would (the Ready follows); false when a draw is waiting or no weapon of the holsters' types is equipped
     */
    bool beginDraw(uint32_t hand, uint64_t now, int32_t type, bool out);

    /// The body's heading as the zones take it now: level unit vectors (forward, right) in tracking space
    bool bodyAxes(const VrModwvrHolsterInput& in, VrVector3& forward, VrVector3& right) const;

    /// 01/12 (MODWVR 1.2 fn 0x1025be80 mode 2, the [Backpack] zone fSide 0.2 / fBack 0.15 / fDown 0.05 / fRadius 0.22): the hand over a shoulder
    /// in the backpack (shoulder draw) zone: 8 its left side, 9 its right side, -1 not in it; the body's heading not moved
    int32_t backpackZone(const VrModwvrHolsterInput& in, uint32_t hand) const;

    /// 07/12 (vr_vis_holsters.cpp): the middle of that backpack zone behind each shoulder (left, right; tracking space) and the body frame it is in
    bool backReach(const VrModwvrHolsterInput& in, VrVector3 (&spot)[2], VrVector3& forward, VrVector3& right) const;

    /**
     * \brief 14/11 (user: the purple spheres trail when walking): the body's heading kept EVERY frame (inZone keeps it only on a grip press,
     *    so the frame held for 2 s after a press, then snapped to the head's), as MODWVR's body does: it stays where it is while the head
     *    turns within 70 degrees, turns with it beyond, and catches up after 3 s more than 45 degrees away; reset by a recentre or 2 s unseen
     * \returns The level unit vectors (forward, right), false if the head looks straight up or down
     */
    bool trackBody(const VrModwvrHolsterInput& in, VrVector3& forward, VrVector3& right);

    /// 14/11: the hip (0 left, 1 right) this hand carries (its 3 s hold armed), or -1; and dropping that hold (the hip switched off in the world)
    int32_t carriedHip(uint32_t hand) const {
      return hand < 2 && m_hipHold[hand].armed ? m_hipHold[hand].slot : -1;
    }

    void dropHipHold(uint32_t hand) {
      if (hand < 2) {
        m_hipHold[hand] = VrSlotHold();
        m_hipResize[hand] = VrSlotResize();
      }
    }

    /**
     * \brief 13/11 (co-op PvP: the right arm torn off): the weapon out in the right hand is passed to the left one (as
     *    MODWVR's passing; a hand-to-hand weapon stays the right hand's), kept there \p graceMs for the left grip to take it
     * \returns What was done, for the log
     */
    const char* passToLeft(uint64_t graceMs);

    /// 07/12 (armasolta0712): the loose weapon caught by \p hand: in that hand again, as after its draw
    void catchLoose(uint32_t hand, const void* weapon);

  private:

    uint64_t     m_passGraceUntil = 0;
    int32_t      m_lastType     = -1;

    // MODWVR's state (fnv-re/modwvr-exato-coldre-troca.md §2): the frame's tick, the grips, the draw and its hand, the
    // weapon a hand took and the one let go, the Ready sent, the let go's timer, the last put away
    uint64_t     m_lastTick     = 0;
    bool         m_gripWas[2]   = { };
    int32_t      m_pending      = -1;
    int32_t      m_drawHand     = -1;
    const void*  m_heldWeap     = nullptr;
    const void*  m_releasedWeap = nullptr;
    const void*  m_releasedByHand = nullptr;
    uint64_t     m_drawTick     = 0;
    uint64_t     m_drawTick2    = 0;
    bool         m_readySent    = false;
    float        m_openTimer    = 0.0f;
    uint64_t     m_lastAwayTick = 0;

    // §3: the body's heading (radians, tracking space), started, when it began to be far, last seen
    bool         m_bodyInit     = false;
    float        m_bodyYaw      = 0.0f;
    uint64_t     m_farStart     = 0;
    uint64_t     m_bodyLast     = 0;

    // §7: the weapon's hand, held where it is by the other one, loose
    bool         m_left         = false;
    bool         m_offHold      = false;
    bool         m_loose        = false;
    uint32_t     m_handChanges  = 0;

    bool         m_visible      = false;
    bool         m_held[2]      = { };
    uint32_t     m_logs         = 0;

    void setHand(bool left, const char* why);
    int32_t weaponHolder(const VrModwvrHolsterInput& in) const;
    bool heldByHand(const VrModwvrHolsterInput& in) const;
    bool inZone(const VrModwvrHolsterInput& in, uint32_t hand, bool& hip);
    void passing(const VrModwvrHolsterInput& in, const bool rise[2]);

    // 13/11: MODWVR 1.1.4's adjustable hips: the draw's update, then the hold-3-s move
    VrModwvrHolsterOutput updateDraw(const VrModwvrHolsterInput& in);
    void adjustHips(const VrModwvrHolsterInput& in, VrModwvrHolsterOutput& out);
    bool hipFrame(const VrModwvrHolsterInput& in, VrVector3& ref, VrVector3& bf, VrVector3& br) const;
    VrSlotHold   m_hipHold[2]   = { };
    VrSlotResize m_hipResize[2] = { };
    bool         m_adjustGripWas[2] = { };
    uint64_t     m_adjustTick   = 0;
    void log(const std::string& line);

  };

  /// 07/11: MODWVR's holsters on (the default); off keeps the mod's own holster
  void vrSetModwvrHolster(bool enabled);

  bool vrModwvrHolsterEnabled();

}
