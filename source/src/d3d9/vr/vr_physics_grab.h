#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <vector>

#include "vr_grab.h"
#include "vr_grab_fingers.h"
#include "vr_hand_body.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief What the hands grabbed and let go of since the last call to
   *    VrPhysicsGrab::takeEvents, for the haptics
   */
  struct VrPhysicsGrabEvents {
    std::array<bool, VrHandCount> grabbed  = { };
    std::array<bool, VrHandCount> released = { };
    /// Let go of at the chest and put in the inventory
    std::array<bool, VrHandCount> stored   = { };
  };

  /**
   * \brief Holds world objects with the hands
   *
   * Each hand holds its own object on a Havok mouse spring of its own, made
   * as the game makes the one of its grab key (findings/grab.md §7, §8):
   * a press of a free hand's grip holds the object the hand touches (the
   * nearest hit of short rays around the hand, see vrGrabProbeRays) by the
   * point touched, and the spring pulls that point to where it belongs in
   * the hand. When the hand touches nothing, the press pulls the object
   * the hand points at, the game's activation target named by this hand
   * (VrHandActivatePick), by its centre of mass into the hand's centre.
   * Objects too heavy for the game's grab, fixed and keyframed bodies, and
   * living actors are not held. A corpse is held by the limb a hand
   * touches, its ragdoll's constraints bring the rest; it is not pulled
   * from a distance. A hand that touches the object the other hand holds
   * holds it too, with a second spring on the same body.
   *
   * A body held by one hand also turns with the hand: a callback of its
   * spring sets the body's angular velocity towards the rotation it had in
   * the hand when grabbed, about the point held (vrGrabTurnStep). A body
   * held by both hands is turned by the two springs, and takes its
   * rotation in the hand again when one lets go. A corpse's limb is left to
   * its ragdoll.
   *
   * A hand pushes with a fixed force (vrGrabMaxAcceleration), shared by
   * both hands on one body, so heavy objects follow and come more slowly
   * than light ones. The springs keep less of the game's damping, which
   * takes a quarter of the held body's speed at every step and kept it
   * from following a walking player, and are aimed ahead of the hands by
   * the player's move (vrGrabLead).
   *
   * Havok steps on another thread while the frame is drawn, so the springs
   * are worked in the game's update of the player, after the game's own
   * grab, with the hands the VR frame gave last. While a hand holds an
   * object, the object's collision group is the player's: it neither
   * pushes nor hurts the player and keeps colliding with everything else.
   * Not a corpse's limb, which collides with the other limbs by its
   * ragdoll's own group.
   * The object's own group comes back once it was let go and is clear of
   * the player.
   *
   * A free hand pushes objects with a keyframed sphere (VrHandBodies).
   *
   * An item let go of at the chest goes into the inventory, through the
   * game's own activation by the player, as if it had been picked up
   * from the world.
   *
   * As with the game's grab, the object's OnGrab and OnRelease script
   * blocks run, guards see it taken and its new position is saved. The
   * game's IsPlayerGrabbedRef does not know about it.
   *
   * Only used on the game's main thread.
   */
  class VrPhysicsGrab {

  public:

    ~VrPhysicsGrab();

    /**
     * \brief Finds the game's functions and hooks the player's update
     *
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrPhysicsGrab> install();

    /**
     * \brief Gives a hand for the next update of the player
     *
     * \param [in] hand The hand
     * \param [in] pose The hand in the game world, or \c nullptr when it is
     *    not tracked or the player is not in game; copied
     * \param [in] grip The hand's grip is held
     * \param [in] free The hand may hold an object
     * \param [in] aimed The hand named the game's activation target
     * \param [in] chest The hand is at the chest (vrGrabAtChest)
     */
    /**
     * \brief 28/10: a body the hand takes at its next grab instead of what it touches (a part cut off), or nullptr
     */
    void offer(VrHand hand, void* body) {
      m_offered[uint32_t(hand)] = static_cast<uint8_t*>(body);
    }

    /**
     * \brief 14/11 (Filthy Casual TTR port, vr_filthy_snacks): the hand takes this reference (its form id) at its next update,
     *    nothing else meanwhile (0: none); as an object touched, held where it is
     */
    void takeRef(VrHand hand, uint32_t refId) {
      m_takeRef[uint32_t(hand)] = refId;
    }

    void setHand(
            VrHand                hand,
      const VrGameCameraPose*     pose,
            bool                  grip,
            bool                  free,
            bool                  aimed,
            bool                  chest);

    /**
     * \brief 28/10: the blade's tip, the hand's axes (a part impaled follows it), or nullptr without a blade
     */
    void setBlade(const VrGameCameraPose* tip, const VrVector3& along = VrVector3 { }) {
      m_hasBlade = tip != nullptr;

      if (tip) {
        m_bladeTip   = *tip;
        m_bladeAlong = along;
      }
    }

    /**
     * \brief 28/10: a part cut off to impale on the blade at the next update (the right hand's spring)
     */
    void impale(void* body, bool whole = false) {
      m_impaleWanted = static_cast<uint8_t*>(body);
      m_impaleWhole  = whole;
      m_impaleAloneFor = 0.0f;
    }

    /// 28/10: lets go of the part impaled at the next update
    void unimpale() {
      m_unimpale = true;
    }

    /// 28/10: whether a part is impaled on the blade
    /// 28/10: the parts cut off held in the hands drawn at the hands (before the eyes, as poseImpaled)
    void poseHeld();

    bool impaled() const {
      return m_impaled;
    }

    /// 28/10: the part impaled drawn where the blade is now (its bones placed as against the blade when impaled),
    /// before the eyes are drawn; nothing while the other hand holds it too
    void poseImpaled();

    /// 28/10: how far the blade is in the part impaled (m)
    float impaledDepth() const {
      return m_impaled ? m_impaleDepth / VrGameUnitsPerMetre : 0.0f;
    }

    /**
     * \brief Whether a hand holds an object
     */
    bool holds(VrHand hand) const {
      return m_hands[uint32_t(hand)].grab.holding();
    }

    /// 02/11: the reference a hand holds (its form id), or 0
    uint32_t heldRef(VrHand hand) const {
      const Held& held = m_hands[uint32_t(hand)];
      return held.grab.holding() ? held.refId : 0;
    }

    /// 30/10: the reference a hand holds as the reload holds a magazine (a fallen magazine, pulled in), or 0
    uint32_t posedRef(VrHand hand) const {
      const Held& held = m_hands[uint32_t(hand)];
      return held.grab.holding() && held.posed && !held.grab.pulling() ? held.refId : 0;
    }

    /**
     * \brief What the hands grabbed and let go of since the previous call
     */
    VrPhysicsGrabEvents takeEvents();

    /**
     * \brief How a hand is drawn to stay on what it holds
     *
     * From the player's last update (vrGrabHandCorrection): the held point,
     * and the body's rotation while the hand turns it, keep their place in
     * the drawn hand when the object is blocked or lags behind.
     *
     * \returns \c nullptr while the hand holds nothing or pulls an object
     */
    const VrGrabCorrection* handCorrection(VrHand hand) const {
      const Correction& correction = m_corrections[uint32_t(hand)];
      return correction.valid ? &correction.value : nullptr;
    }

    /**
     * \brief Gives a hand's finger bones, to fit the fingers on what it
     *    grabs
     *
     * \param [in] hand The hand
     * \param [in] rig Its finger bones, or \c nullptr if not known; copied
     */
    void setFingerRig(VrHand hand, const VrFingerRig* rig);

    /**
     * \brief How far each finger of a hand closes on what it holds
     *
     * Fitted once the hand holds the object where it keeps it
     * (vrFitFingers), with the hand drawn as handCorrection places it.
     *
     * \returns \c nullptr while the hand holds nothing, pulls an object
     *    or its fingers are not known
     */
    const VrFingerCurls* heldFingers(VrHand hand) const {
      const Held& held = m_hands[uint32_t(hand)];
      return m_corrections[uint32_t(hand)].valid && held.fitted ? &held.fingers : nullptr;
    }

  private:

    struct HandInput {
      VrGameCameraPose pose;
      bool             tracked = false;
      bool             grip    = false;
      bool             free    = false;
      bool             aimed   = false;
      bool             chest   = false;
    };

    /**
     * \brief An object held by a hand
     */
    struct Held {
      VrGrabHand grab;
      float      mass   = 0.0f;
      /// 02/11: a body that died held by this hand, held up with its whole ragdoll hanging from it
      bool       deathHold = false;
      /// 05/11: a corpse's part made heavy while held, its inverse mass as it was
      bool       massKept = false;
      /// 05/11: the other bodies' damping as it was while the corpse is held
      float      dampingWas[24][2] = { };
      bool       dampingKept = false;
      float      inverseMassWas = 0.0f;
      /// NiPointer<bhkMouseSpringAction>, holds a reference
      void*      spring = nullptr;
      /// hkpRigidBody, kept alive by the spring
      uint8_t*   body   = nullptr;
      /// TESObjectREFR, compared with the form found by its id before use
      uint8_t*   ref    = nullptr;
      uint32_t   refId  = 0;
      /// Point held, in the body's frame, Havok units
      VrVector3  local;
      /// The body's own collision filter, the one it has while held, and
      /// whether it was changed
      uint32_t   filter  = 0;
      uint32_t   groupedFilter = 0;
      bool       grouped = false;
      /// 28/10: a part cut off keeps its turn against the hand: the body's axes in the hand's when taken
      bool       turnKept = false;
      VrVector3  turnIn[3];
      /// 28/10: a corpse's (or its part's): held as long as the grip is, wherever it hangs
      bool       corpse   = false;
      /// 28/10: a part cut off; driven after the hand as the part on the blade; the hand where it was the last update
      bool       cutPart  = false;
      VrVector3  handWas  = { };
      bool       hasHandWas = false;
      /// 28/10: a corpse's other bodies, drawn after the one held
      uint8_t*   ragdoll[24] = { };
      uint32_t   ragdollCount = 0;
      /// 28/10: the part's other bodies (its neck's), each one's axes in the body's when taken
      uint8_t*   followers[6] = { };
      VrVector3  followerIn[6][3];
      uint32_t   followerCount = 0;
      /// The body's rotation in the hand's frame, while the hand turns it
      VrGrabFrame frame;
      /// 30/10: a fallen magazine held as the reload holds it: the body's rotation in the hand's frame to take
      bool        posed = false;
      VrGrabFrame posedFrame;
      bool       turning = false;
      /// The spring's callback array before the turn callback was added
      std::array<uint32_t, 3> callbacks = { };
      /// Turn of the drawn palm towards the point touched, in the hand's
      /// frame (VrGrabCorrection::palm)
      VrVector3     palm;
      /// How far each finger closes on the object, once fitted
      VrFingerCurls fingers = { };
      bool          fitted  = false;
      /// 13/11 (MODWVR's palm on the surface, VrGrabModwvrSettings): the drawn hand's slide along its palm's normal,
      /// in the hand's frame (forward, up, right), game units; and how it was placed, for the finger log
      VrVector3     palmShift = { };
      const char*   palmHow   = nullptr;
    };

    /**
     * \brief A body let go of whose collision filter is still the player's
     */
    struct Released {
      void*    spring = nullptr;
      uint8_t* body   = nullptr;
      uint32_t filter = 0;
      uint32_t groupedFilter = 0;
    };

    /**
     * \brief Something a hand may hold, found by the probe
     */
    struct Candidate {
      uint8_t*  body = nullptr;
      uint8_t*  ref  = nullptr;
      VrVector3 point;
      float     distance = 0.0f;
      float     mass     = 0.0f;
      /// Pulled from where the hand points rather than touched
      bool      pulled   = false;
      /// A limb of a dead actor's ragdoll
      bool      corpse   = false;
      /// 28/10: a part cut off, offered to the hand
      bool      offered  = false;
      /// 28/10: a part cut off (below a "DismemberedLimb" node), held at its own weight, its turn kept
      bool      cutPart  = false;
      /// 11/11: that "DismemberedLimbN" node (the piece the other game is told of)
      uint8_t*  piece    = nullptr;
    };

    struct Correction {
      VrGrabCorrection value;
      bool             valid = false;
    };

    VrPhysicsGrab() = default;

    /// 28/10: keeps (or not) a held body's turn against a pose
    void keepTurn(Held& held, const VrGameCameraPose& pose, bool keep);

    /// 28/10: a part cut off taken by its heaviest body, its others following its turn
    void takeWholePart(Candidate& candidate, Held& held);

    /// 28/10: turns a held body back to its kept turn against a pose
    void turnBack(Held& held, const VrGameCameraPose& pose);

    std::array<HandInput, VrHandCount> m_input;
    std::array<uint8_t*, VrHandCount>  m_offered = { };
    std::array<uint32_t, VrHandCount>  m_takeRef = { };
    std::array<uint8_t*, VrHandCount>  m_placed  = { };

    /// 13/11 (MODWVR's throw, 0x10193080): each hand's velocity (game units/s) and spin (rad/s), filtered by dt/0.04 s
    struct HandMotion {
      VrGameCameraPose was = { };
      bool             hasWas = false;
      VrVector3        velocity = { };
      VrVector3        spin = { };
      std::chrono::steady_clock::time_point at = { };
    };
    std::array<HandMotion, VrHandCount> m_motion = { };
    uint32_t m_loggedThrows = 0;
    uint32_t m_loggedPalms  = 0;
    bool palmOnSurface(uint8_t* player, VrHand hand, Held& held, const Candidate& best, const VrGameCameraPose& pose, VrVector3& heldAt);
    // 28/10: the blade's tip and what is impaled on it
    VrGameCameraPose                   m_bladeTip = { };
    VrVector3                          m_bladeAlong = { };
    // 28/10: how far the blade went into the part impaled since (game units), and its tip then
    float                              m_impaleDepth = 0.0f;
    // 31/10: a whole dead body on the blade (only the bone run through held, the rest of his ragdoll hanging)
    bool                               m_impaleWhole = false;
    VrVector3                          m_impaleTipWas = { };
    bool                               m_hasBlade = false;
    uint8_t*                           m_impaleWanted = nullptr;
    bool                               m_unimpale = false;
    bool                               m_impaled  = false;
    std::array<Held, VrHandCount>      m_hands;
    std::array<Correction, VrHandCount> m_corrections;
    std::array<VrFingerRig, VrHandCount> m_rigs;
    std::array<bool, VrHandCount>        m_hasRig = { };
    std::vector<Released>              m_released;
    VrPhysicsGrabEvents                m_events;

    VrGrabSpringConstants m_spring;
    float     m_fullAcceleration = 0.0f;
    float     m_gravity          = 0.0f;
    VrVector3 m_playerPosition;
    VrVector3 m_lead;
    /// 28/10: the player's step this update (game units) and the update's time
    VrVector3 m_playerStep = { };
    float     m_stepTime   = 0.0f;
    float     m_impaleLogIn = 0.0f;
    bool      m_impaleSupportedWas = false;
    // 03/11: how long a whole body has been on the blade with no hand holding it too (s)
    float     m_impaleAloneFor = 0.0f;
    bool m_impaleOtherBoneLogged = false;
    /// 28/10: the part impaled's bones, their axes and where they were in the blade's frame when impaled
    struct ImpaleNode {
      uint8_t*  node = nullptr;
      VrVector3 axes[3];
      VrVector3 at;
    };
    std::array<ImpaleNode, 7> m_impaleNodes = { };
    uint32_t  m_impaleNodeCount = 0;
    void captureImpaleNode(uint8_t* body);
    // 28/10: a part cut off held in a hand, its bones against the hand once in the palm
    std::array<std::array<ImpaleNode, 7>, VrHandCount> m_heldNodes = { };
    uint32_t  m_heldNodeCount[VrHandCount] = { };
    void captureHeldNode(VrHand hand, uint8_t* body, const VrGameCameraPose& pose);
    void driveHeld(VrHand hand, Held& held, const VrGameCameraPose& pose);
    uint32_t  m_impaleLogs  = 0;
    bool      m_hasPlayerPosition = false;
    float     m_leadLogTime       = 0.0f;

    uint32_t m_loggedGrabs   = 0;
    uint32_t m_loggedMisses  = 0;
    uint32_t m_loggedLosses  = 0;
    uint32_t m_loggedLeads   = 0;
    bool     m_loggedSpring  = false;
    bool     m_loggedNoGroup = false;
    uint32_t m_loggedFits    = 0;
    uint32_t m_loggedStores  = 0;
    bool     m_canStore      = false;

    std::unique_ptr<VrHandBodies> m_handBodies;

    void update(uint8_t* player, float dt);

    void updateLead(uint8_t* player, float dt);

    void updateHand(uint8_t* player, VrHand hand, float dt);

    void updateCorrection(uint8_t* player, VrHand hand, Held& held, const VrGameCameraPose& pose);

    void fitFingers(uint8_t* player, VrHand hand, Held& held, const VrGameCameraPose& drawn);

    bool storable(const Held& held, VrHand hand) const;

    void store(uint8_t* player, VrHand hand, Held& held);

    bool grab(uint8_t* player, VrHand hand, const VrGameCameraPose& pose);

    bool probe(uint8_t* player, VrHand hand, const VrVector3& centre, Candidate& best);

    bool aimTarget(VrHand hand, const VrVector3& centre, Candidate& candidate);

    bool holdable(uint8_t* body, float maxMass, Candidate& candidate) const;

    bool attach(uint8_t* player, VrHand hand, const Candidate& candidate);

    void readSpring(uint8_t* hkWorld);

    void showGroupedBodies(bool own);

    uint32_t handsOn(const uint8_t* body) const;

    bool stillHeld(const Held& held) const;

    bool moveTarget(Held& held, const VrGameCameraPose& pose);

    void addTurn(Held& held);

    void updateTurn(VrHand hand, Held& held, const VrGameCameraPose& pose);

    void stopTurn(VrHand hand, Held& held);

    void release(Held& held);

    void restoreFilters(uint8_t* player);

    void updateHandBodies(uint8_t* player, float dt);

    /**
     * \brief 09/11 (user, co-op: "the physics synchronized, for me and my friend"): what the other players' hands
     *    hold is held here too, by a spring of ours pulling the same point of the same body to where their hands are
     */
    struct Remote {
      uint32_t key    = 0;
      uint32_t ref    = 0;
      int32_t  index  = -2;
      void*    spring = nullptr;
      uint8_t* body   = nullptr;
      float    force  = 0.0f;
      bool     failed = false;
      std::chrono::steady_clock::time_point retry = { };
    };

    std::array<Remote, 40> m_remote;

    void updateRemote(uint8_t* player);

    /// 11/11 (user, co-op: "a piece cut off lands in a different place for each one"): the other game's parts cut off,
    /// our bodies of them driven to where his game has them (vrNetPieceTargets)
    void updatePieces();

    /// 11/11: those drawn exactly there this frame (in his hand, moving), before the eyes
    void posePieces();

    uint32_t m_loggedPieceJumps = 0;
    uint32_t m_loggedPieceBodies = 0;

    void releaseRemote(Remote& remote);

    uint8_t* remoteReference(uint32_t ref, uint32_t base, const VrVector3& at) const;

    static void __fastcall physicsGrabHook(
            uint8_t*              player,
            void*                 unused,
            float                 dt);

    static void __fastcall notInControlHook(
            uint8_t*              player,
            void*                 unused);

  };

}
