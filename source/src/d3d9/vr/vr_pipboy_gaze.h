#pragma once

#include <string>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief The game's Pip-Boy, as far as opening and closing it goes
   */
  enum class VrPipBoyState {
    Closed,
    Open,
    /// Opening or closing: the arm moves or a request waits for the game
    Changing,
  };

  /**
   * \brief What the gaze asks the game to do with the Pip-Boy
   */
  enum class VrPipBoyRequest {
    None,
    Open,
    Close,
  };

  /**
   * \brief Inputs of the gaze for one frame
   *
   * Poses are in tracking space. \c head or \c screen is \c nullptr when
   * it is not known, which counts as not looking.
   */
  struct VrPipBoyGazeInput {
    const VrPose*     head     = nullptr;
    const VrVector3*  screen   = nullptr;
    /// Unit direction the screen faces, or \c nullptr if it is not known
    const VrVector3*  normal   = nullptr;
    VrPipBoyState     state    = VrPipBoyState::Closed;
    /// The player is in game and the hand carrying the Pip-Boy is free
    bool              canOpen  = false;
    /// No menu is open over the Pip-Boy
    bool              canClose = false;
    /// 12/11: the early opening (the wrist rising, before the gate) is allowed: not while sprinting nor with an inventory change pending
    bool              canPreOpen = true;
    std::string       preBlock;
    float             dt       = 0.0f;
    /// 12/11 (user: "taking it there must be no delay"; "closing, its screen keeps showing a moment"): a held Pip-Boy (the
    /// Pip-Boy 2500): opens the first frame it is looked at near the eyes (no OpenDelay), within the wider angle; closes
    /// the first frame it is lowered or put back on the hip (no screen then), HeldLookAwayDelay after it is no longer
    /// looked at while still near
    bool              held     = false;
    /// 12/11 (user: "the screen stays on all the time, and I only interact when my right hand comes near"): the always-on
    /// glass is healthy (vr_pipboy_always_on): the wrist raised or looked at never opens the real menu; the right hand
    /// does (handDist, handSpeed below). Off (a fault turned the always-on off), the look / wrist rules open it as before
    bool              handGate = false;
    /// The wrist's screen in view (the same test the always-on draw uses)
    bool              screenInView = false;
    /// The right hand's grip to the screen's centre (m); negative when the hand or the screen is not known
    float             handDist = -1.0f;
    /// 14/11 (user: "I can't raise my arm without it already activating"; MODWVR never opens the Pip-Boy by the arm, it needs the
    /// right hand at the wrist): with \c handGate, the real menu opens only on a press of the button (\c buttonPress, the right trigger's
    /// rising edge this frame) with the right hand within vrPipBoyOpenReach of the screen; the hand alone, the wrist raised or the look
    /// never open it. The same press near the wrist closes it
    bool              needButton  = false;
    bool              buttonPress = false;
    /// 14/11: the right hand left the screen for HandAwayTime closes it (the always-on glass healthy, as before); False with the button
    /// gate over the real wrist model (it closes by the usual look / wrist rules or the button again)
    bool              handAwayCloses = true;
  };

  /**
   * \brief Whether a point is in front of the head, close enough to look at
   *
   * \param [in] head Head pose, -Z forward
   * \param [in] point Point in the same space
   * \param [in] maxAngle Largest angle from the head's forward axis, in radians
   * \param [in] maxDistance Largest distance from the head, in metres
   */
  bool vrIsLookingAt(
    const VrPose&               head,
    const VrVector3&            point,
          float                 maxAngle,
          float                 maxDistance);

  /**
   * \brief Whether a surface faces the head
   *
   * \param [in] head Head pose
   * \param [in] point Point of the surface
   * \param [in] normal Unit direction the surface faces
   * \param [in] maxAngle Largest angle between the normal and the way to
   *    the head, in radians
   */
  bool vrIsFacing(
    const VrPose&               head,
    const VrVector3&            point,
    const VrVector3&            normal,
          float                 maxAngle);

  /**
   * \brief Places a point given in a controller's frame in tracking space
   *
   * The frame is the one the hands are drawn with: the grip's position and
   * the aim's orientation.
   *
   * \param [in] controller Tracked controller
   * \param [in] offset Point in metres along the controller's forward, up
   *    and right axes
   */
  VrVector3 vrComputeControllerPoint(
    const VrControllerState&    controller,
    const VrVector3&            offset);

  /**
   * \brief Turns a direction given in a controller's frame into tracking
   *    space, as vrComputeControllerPoint
   */
  VrVector3 vrComputeControllerDirection(
    const VrControllerState&    controller,
    const VrVector3&            direction);

  /// Largest distance between a hand's grip and the Pip-Boy screen for the hand to be at the Pip-Boy, in metres
  constexpr float VrPipBoyHandReach = 0.20f;

  /**
   * \brief Whether a hand is at the Pip-Boy on the other forearm
   *
   * \param [in] hand Tracked controller of the hand
   * \param [in] screen Pip-Boy screen in tracking space
   */
  bool vrIsHandAtPipBoy(
    const VrControllerState&    hand,
    const VrVector3&            screen);

  /**
   * \brief Opens the Pip-Boy when the player looks at it
   *
   * The Pip-Boy opens once its screen has stayed in the middle of the view,
   * turned towards the head (a forearm in front of the face with its
   * screen turned away is not looked at), for \ref OpenDelay, and closes once the player has looked away for
   * \ref CloseDelay. After the Pip-Boy was open, the player must look away
   * before the gaze opens it again, so that closing it with a menu button
   * while still looking at the wrist does not reopen it. A request is
   * repeated each frame until the game's state changes: the game may
   * refuse to open the Pip-Boy for a while (an animation, V.A.T.S., ...).
   */
  /// 11/11: the Pip-Boy opened by raising the wrist (true) or by looking at it (false); from the VR menu
  void vrSetPipBoyWristOpen(bool wrist);
  bool vrPipBoyWristOpen();

  /// 14/11 d3d9.vrPipBoyOpenNeedsButton (True): the Pip-Boy opens only with the right hand near the left wrist AND the right trigger pressed
  /// (False: the 12/11 ways, wrist / look / hand alone); d3d9.vrPipBoyOpenReach: how near (m, the grip to the screen's centre)
  void vrSetPipBoyOpenButton(bool needButton, float reach);
  bool vrPipBoyOpenNeedsButton();
  /// 23/11 d3d9.vrPipBoyNoFire (True): the right trigger never fires the weapon while the right hand is within the open reach of the wrist's screen,
  /// grabs the Lil-Pip's lid or the Pip-Boy is up, and for 0.3 s after
  void vrSetPipBoyNoFire(bool on);
  bool vrPipBoyNoFire();
  float vrPipBoyOpenReach();

  /// 12/11 (user: walking with the Pip-Boy open): open, it takes the controls only while the right hand is near its screen
  void vrSetPipBoyHandInput(bool handOnly);
  bool vrPipBoyHandInput();
  /// The right hand's distance to the screen that gives it the controls, and that takes them back (m)
  constexpr float VrPipBoyInputNear = 0.15f;
  constexpr float VrPipBoyInputFar  = 0.22f;

  class VrPipBoyGaze {

  public:

    /// Largest angle between the head's forward axis and the screen, in radians (25 degrees)
    constexpr static float MaxAngle    = 0.436332f;
    /// Largest distance between the head and the screen, in metres
    constexpr static float MaxDistance = 0.7f;
    /// Largest angle between the way the screen faces and the way to the head, in radians (75 degrees):
    /// a screen turned up, below the eyes, faces the head; one turned aside or away does not
    constexpr static float MaxFacingAngle = 1.308997f;
    /// How long the screen is looked at before the Pip-Boy opens, in seconds
    constexpr static float OpenDelay   = 0.3f;
    /// How long the player looks away before the Pip-Boy closes, in seconds
    constexpr static float CloseDelay  = 0.6f;
    /// 28/10 (user: turning the arm to see it better, or bringing it forward, it closes): once open, it stays open
    /// within these, wider: 45 degrees off the view, 1 m away, its screen turned up to 105 degrees from the head;
    /// and it closes only after looking away this long (s)
    constexpr static float KeepAngle       = 0.785398f;
    constexpr static float KeepDistance    = 1.0f;
    constexpr static float KeepFacingAngle = 1.832596f;
    constexpr static float KeepCloseDelay  = 1.0f;
    /// 10/11: nearer the eyes than this (m), it opens within KeepAngle
    constexpr static float NearDistance    = 0.35f;
    /// 11/11 (user: "open the moment I raise the wrist, without waiting for the look"): by the wrist, the screen turned
    /// to the face and raised to the chest or higher (at most this far below the eyes, m; more once open) opens it, wherever
    /// the eyes look, after this short moment (s, against a wrist only passing by); it closes this long after it no longer is
    constexpr static float WristBelowEyes     = 0.45f;
    constexpr static float WristKeepBelowEyes = 0.60f;
    constexpr static float WristOpenDelay     = 0.12f;
    constexpr static float WristCloseDelay    = 0.40f;
    /// 12/11: a held Pip-Boy still near the eyes but no longer looked at closes after this (s)
    constexpr static float HeldLookAwayDelay  = 0.15f;
    /// 12/11 (user: the game's menu stalls 40-100 ms when it opens, "open it while the arm is still coming up", the screen
    /// kept lit as the glass shows): the wrist rising (at least this fast, m/s), turned to the face, within this far below
    /// the opening line (WristBelowEyes), asks the game to open after PreOpenDelay (s); it then stays open at least PreMinOpen
    /// (s) (no flapping), and closes after WristCloseDelay as before if the wrist never reaches the gate (the pre-open waits
    /// for the wrist to be lower than PreRearm below the eyes before it fires again)
    constexpr static float PreOpenBand        = 0.30f;
    /// 12/11 (the log: it never fired): the speed 0.08 m/s, the facing 105 degrees, the distance up to 0.95 m (the band's
    /// bottom is 0.75 m below the eyes, past MaxDistance), the band still 0.30 m below the gate
    constexpr static float PreRiseSpeed       = 0.08f;
    constexpr static float PreFacingAngle     = 1.832596f;
    constexpr static float PreMaxDistance     = 0.95f;
    /// 12/11: in look mode, the screen within this angle of the view (radians, 54 degrees) counts as near entering the look cone
    constexpr static float PreLookAngle       = 0.942478f;
    constexpr static float PreOpenDelay       = 0.04f;
    constexpr static float PreMinOpen         = 0.9f;
    constexpr static float PreRearm           = 0.85f;

    VrPipBoyRequest update(const VrPipBoyGazeInput& input);

    /// 12/11: the real menu was asked by the right hand's approach (not by the look nor the wrist)
    bool handOpened() const {
      return m_hgIntent;
    }

    bool isLooking() const {
      return m_looking;
    }

    /// 11/11: whether the wrist mode said "looking" this frame (for the logs)
    bool byWrist() const {
      return m_byWrist;
    }

    /// 12/11: the Pip-Boy asked open early by the rising wrist (before the gate), and the gate not reached yet
    bool preOpened() const {
      return m_pre;
    }

    /// 12/11: the last request was a pre-open (for the log), and the wrist's height / speed then
    bool preRequested(float& below, float& rise) const {
      below = m_preBelow;
      rise  = m_preRise;
      return m_preAsked;
    }

    /// 12/11 (hand gate): the right hand within this of the screen's centre opens the real menu (m); within HandPreNear and closing in
    /// faster than HandPreSpeed (m/s) it is asked early, so its stall comes just before the touch; away past HandAway for more than
    /// HandAwayTime (s) it closes; asked, it stays open at least HandMinOpen (s); it is not asked again until the hand was past HandRearm
    constexpr static float HandOpenNear  = 0.12f;
    // 12/11 (user: the screen blinking; the log: 47 real opens, the right hand near its screen in only 9 - the pre-open asked
    // it at 0.10-0.20 m/s, the hand drifting by, then it closed): asked early only for a real reach (20 cm, 0.30 m/s)
    constexpr static float HandPreNear   = 0.20f;
    constexpr static float HandPreSpeed  = 0.30f;
    constexpr static float HandAway      = 0.22f;
    constexpr static float HandAwayTime  = 0.5f;
    constexpr static float HandMinOpen   = 0.9f;
    constexpr static float HandRearm     = 0.15f;

  private:

    VrPipBoyRequest updateBase(const VrPipBoyGazeInput& input);

    // 12/11 hand gate: the hand's closing speed (smoothed), the open asked by it, how long it is open, how long the hand is away
    bool  m_hgHasDist = false;
    float m_hgPrevDist = 0.0f;
    float m_hgSpeed   = 0.0f;
    bool  m_hgIntent  = false;
    bool  m_hgArmed   = true;
    float m_hgAge     = 0.0f;
    float m_hgFar     = 0.0f;
    bool  m_hgWas     = false;
    VrPipBoyState m_hgStateWas = VrPipBoyState::Closed;

    // 14/11 button gate: logs (once per raise / per approach, and the refusals 1 s apart) and the time since the last one
    float m_btnLogTime        = 10.0f;
    /// A press that opens keeps asking for up to 1 s (the game may refuse for a moment: an animation, V.A.T.S.)
    float m_btnLatch          = 0.0f;
    bool  m_btnRaiseLogged    = false;
    bool  m_btnNearLogged     = false;

    /// 12/11: a pre-open that would have fired but was held back (sprinting, an inventory change pending): logged once per raise
    void notePreBlocked(bool wouldFire, const VrPipBoyGazeInput& input);

    bool  m_pre      = false;
    // 12/11: the held-back pre-open of this raise already logged
    bool  m_preBlockLogged = false;
    VrPipBoyState m_stateWas = VrPipBoyState::Closed;
    bool  m_preAsked = false;
    // 12/11: one raise's stay in the pre-open band, for the 'skipped' log (what blocked it)
    bool  m_inStay   = false;
    bool  m_stayFired = false;
    bool  m_stayLogged = false;
    float m_stayRise = 0.0f;
    float m_stayAngle = 3.2f;
    float m_stayBelow = 0.0f;
    bool  m_preArmed = true;
    bool  m_hasY     = false;
    float m_prevY    = 0.0f;
    float m_rise     = 0.0f;
    float m_preTime  = 0.0f;
    float m_preAge   = 0.0f;
    float m_preBelow = 0.0f;
    float m_preRise  = 0.0f;
    bool  m_byWrist  = false;
    bool  m_looking  = false;
    bool  m_armed    = false;
    float m_lookTime = 0.0f;
    float m_awayTime = 0.0f;

  };

}
