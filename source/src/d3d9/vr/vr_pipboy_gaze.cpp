#include <algorithm>
#include <cmath>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_math.h"
#include "vr_pipboy_gaze.h"

namespace dxvk {

  // 12/11: the Pip-Boy's per-frame diagnostics (d3d9.vrPipBoyFrameDiag, False: they served their purpose)
  extern bool g_vrPipBoyFrameDiag;


  void VrPipBoyGaze::notePreBlocked(bool wouldFire, const VrPipBoyGazeInput& input) {
    if (!wouldFire || input.canPreOpen) {
      if (!wouldFire)
        m_preBlockLogged = false;

      return;
    }

    if (!m_preBlockLogged) {
      m_preBlockLogged = true;
      Logger::info(str::format("VR: Pip-Boy pre-open held back: ", input.preBlock.empty() ? std::string("?") : input.preBlock,
        " (the wrist rising, the open waits for the gate)"));
    }
  }


  bool vrIsLookingAt(
    const VrPose&               head,
    const VrVector3&            point,
          float                 maxAngle,
          float                 maxDistance) {
    VrVector3 direction = point - head.position;
    float distance = vrLength(direction);

    if (distance > maxDistance || distance < 1e-4f)
      return false;

    VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    return vrDot(forward, direction) >= std::cos(maxAngle) * distance;
  }


  bool vrIsFacing(
    const VrPose&               head,
    const VrVector3&            point,
    const VrVector3&            normal,
          float                 maxAngle) {
    VrVector3 toHead = head.position - point;
    return vrDot(normal, toHead) >= std::cos(maxAngle) * vrLength(toHead);
  }


  VrVector3 vrComputeControllerPoint(
    const VrControllerState&    controller,
    const VrVector3&            offset) {
    return controller.gripPose.position + vrComputeControllerDirection(controller, offset);
  }


  VrVector3 vrComputeControllerDirection(
    const VrControllerState&    controller,
    const VrVector3&            direction) {
    // Forward is -Z, up +Y and right +X
    VrVector3 local = { direction.z, direction.y, -direction.x };
    return vrRotate(controller.aimPose.orientation, local);
  }


  bool vrIsHandAtPipBoy(
    const VrControllerState&    hand,
    const VrVector3&            screen) {
    return vrLength(hand.gripPose.position - screen) <= VrPipBoyHandReach;
  }


  namespace {
    bool g_wristOpen = true;
  }


  void vrSetPipBoyWristOpen(bool wrist) {
    g_wristOpen = wrist;
  }


  bool vrPipBoyWristOpen() {
    return g_wristOpen;
  }


  namespace {
    bool g_handInput = true;
  }


  void vrSetPipBoyHandInput(bool handOnly) {
    static bool first = true;

    if (first || handOnly != g_handInput)
      Logger::info(handOnly ? "VR: Pip-Boy input: only with the right hand near its screen (the left stick walks otherwise)"
                            : "VR: Pip-Boy input: always, as before");

    first = false;
    g_handInput = handOnly;
  }


  bool vrPipBoyHandInput() {
    return g_handInput;
  }


  namespace {
    bool  g_openNeedsButton = true;
    float g_openReach       = 0.15f;
  }


  void vrSetPipBoyOpenButton(bool needButton, float reach) {
    if (reach < 0.05f)
      reach = 0.05f;
    else if (reach > 0.40f)
      reach = 0.40f;

    Logger::info(needButton ? str::format("VR: Pip-Boy open: only with the right hand within ", int(reach * 100.0f + 0.5f),
                    " cm of the left wrist's screen AND the right trigger pressed (raising the arm, looking at it or the hand alone never open it; d3d9.vrPipBoyOpenNeedsButton)")
                            : std::string("VR: Pip-Boy open: the 12/11 ways (the wrist raised, the look or the hand alone; d3d9.vrPipBoyOpenNeedsButton = False)"));

    g_openNeedsButton = needButton;
    g_openReach       = reach;
  }


  bool vrPipBoyOpenNeedsButton() {
    return g_openNeedsButton;
  }


  namespace { bool g_noFire = true; }


  void vrSetPipBoyNoFire(bool on) {
    g_noFire = on;
    Logger::info(str::format("VR: Pip-Boy: the right trigger ", on ? "never fires the weapon near the wrist, at the lid or just after (d3d9.vrPipBoyNoFire)" : "may fire near the wrist (d3d9.vrPipBoyNoFire = False)"));
  }


  bool vrPipBoyNoFire() {
    return g_noFire;
  }


  float vrPipBoyOpenReach() {
    return g_openReach;
  }


  VrPipBoyRequest VrPipBoyGaze::update(const VrPipBoyGazeInput& input) {
    if (!input.handGate) {
      // Always-on off or faulted (or not the wrist's Pip-Boy): the look / wrist rules as before
      if (m_hgWas) {
        m_hgWas    = false;
        m_hgIntent = false;
        m_hgHasDist = false;
        Logger::info("VR: Pip-Boy always on: not the hand gate any more (off or faulted): the look / the wrist open it again");
      }

      return updateBase(input);
    }

    if (!m_hgWas) {
      m_hgWas = true;
      Logger::info("VR: Pip-Boy always on: the hand gate is on (looking at or raising the wrist does not open the real menu; the right hand near its screen does)");
    }

    // The closing speed of the right hand to the screen (positive: approaching), smoothed over 60 ms
    float dist = input.handDist;
    float speed = 0.0f;

    if (dist >= 0.0f && m_hgHasDist && input.dt > 1e-4f)
      speed = (m_hgPrevDist - dist) / input.dt;

    m_hgHasDist = dist >= 0.0f;
    m_hgPrevDist = dist;
    m_hgSpeed += (speed - m_hgSpeed) * (1.0f - std::exp(-input.dt / 0.06f));

    // The look / wrist rules run for the closing (their state kept) but never open: no canOpen, no pre-open
    VrPipBoyGazeInput base = input;
    base.canOpen    = false;
    base.canPreOpen = false;
    VrPipBoyRequest request = updateBase(base);

    // Back to Closed after our open: wait for the hand to be past HandRearm before it opens again
    if (m_hgStateWas != VrPipBoyState::Closed && input.state == VrPipBoyState::Closed) {
      m_hgIntent = false;
      m_hgArmed  = false;

      // 16/11 (user, "Na frente" mode: "I open it, and when I go to close it, it opens again"; log pipboy-frente L5007-5014: closed at 5007,
      // then 'wrist open ... asked here' at 5014 with no new 'right trigger pressed ... opening' line): the press that opened it set the
      // button's 1 s retry latch (m_btnLatch), and the latch only ran down while Closed, so the full second was still there at the
      // close, and the hand still at the screen from the closing press asked the game's Pip-Boy again at once. Cleared at the close;
      // nothing opens again until the hand has left the screen (HandRearm) and a NEW press is made
      if (m_btnLatch > 0.0f)
        Logger::info("VR: Pip-Boy open: closed: the opening press's retry latch dropped (it would have opened it again at once); no new open until the right hand leaves the screen and the trigger is pulled again");

      m_btnLatch = 0.0f;
    }

    // The retry latch is only for the game taking the request while Closed: any other state ends it
    if (input.state != VrPipBoyState::Closed)
      m_btnLatch = 0.0f;

    m_hgStateWas = input.state;

    if (dist < 0.0f || dist > HandRearm)
      m_hgArmed = true;

    switch (input.state) {
      case VrPipBoyState::Closed: {
        m_hgAge = 0.0f;
        m_hgFar = 0.0f;
        m_looking = false;

        // 14/11 (user: "I can't raise my arm without it already activating"): the button gate. Opens ONLY on a press of the button with
        // the right hand within the reach; raising the wrist, looking at it, or the hand alone never opens (each logged once, with why)
        if (input.needButton) {
          float reach = vrPipBoyOpenReach();
          bool  atWrist  = dist >= 0.0f && dist <= reach;

          m_btnLogTime += input.dt;
          m_btnLatch    = std::max(0.0f, m_btnLatch - input.dt);

          if (!input.screenInView)
            m_btnRaiseLogged = false;

          if (dist < 0.0f || dist > reach + 0.05f)
            m_btnNearLogged = false;

          if (input.buttonPress) {
            if (!input.canOpen) {
              if (m_btnLogTime > 1.0f) {
                m_btnLogTime = 0.0f;
                Logger::info("VR: Pip-Boy open refused: the right trigger was pressed but the Pip-Boy cannot open now (not in game, a weapon grip / reload / throw in use, the light switch or the editor)");
              }
            } else if (!atWrist) {
              if (m_btnLogTime > 1.0f) {
                m_btnLogTime = 0.0f;
                Logger::info(str::format("VR: Pip-Boy open refused: the right trigger was pressed with the right hand ", dist >= 0.0f ? int(dist * 100.0f + 0.5f) : -1,
                  " cm from the wrist's screen (it must be within ", int(reach * 100.0f + 0.5f), " cm)"));
              }
            } else if (!m_hgArmed) {
              if (m_btnLogTime > 1.0f) {
                m_btnLogTime = 0.0f;
                Logger::info("VR: Pip-Boy open refused: the right trigger was pressed but the hand has not left the screen since the last close");
              }
            } else {
              m_btnLatch = 1.0f;
              Logger::info(str::format("VR: Pip-Boy open: the right trigger pressed with the right hand ", int(dist * 100.0f + 0.5f), " cm from the wrist's screen (within ",
                int(reach * 100.0f + 0.5f), " cm): opening"));
            }
          } else if (atWrist && input.canOpen && !m_btnNearLogged && m_btnLatch <= 0.0f) {
            m_btnNearLogged = true;
            Logger::info(str::format("VR: Pip-Boy open: the right hand is ", int(dist * 100.0f + 0.5f), " cm from the wrist's screen: waiting for the right trigger (the hand alone does not open it)"));
          } else if (input.screenInView && !atWrist && !m_btnRaiseLogged && m_btnLatch <= 0.0f) {
            m_btnRaiseLogged = true;
            Logger::info(str::format("VR: Pip-Boy open: the left wrist is raised / looked at: not opening (needs the right hand within ", int(reach * 100.0f + 0.5f),
              " cm and the right trigger", dist >= 0.0f ? str::format("; the right hand is ", int(dist * 100.0f + 0.5f), " cm away") : std::string("; the right hand is not tracked"), ")"));
          }

          // (the hand has to have left the screen since the last close, in both the wrist and the front modes)
          if (m_btnLatch > 0.0f && input.canOpen && m_hgArmed && dist >= 0.0f && dist <= reach + 0.10f) {
            m_hgIntent = true;
            return VrPipBoyRequest::Open;
          }

          if (m_btnLatch > 0.0f && !m_hgArmed)
            Logger::info("VR: Pip-Boy open: the retry latch refused: the hand has not left the screen since the last close");

          m_btnLatch = 0.0f;
          m_hgIntent = false;
          return VrPipBoyRequest::None;
        }

        bool touch = m_hgArmed && input.canOpen && input.screenInView && dist >= 0.0f && dist <= HandOpenNear;
        bool pre   = m_hgArmed && input.canOpen && input.canPreOpen && input.screenInView && dist > HandOpenNear
                  && dist <= HandPreNear && m_hgSpeed > HandPreSpeed;

        if (touch || pre) {
          if (!m_hgIntent) {
            m_hgIntent = true;

            if (touch)
              Logger::info(str::format("VR: Pip-Boy always on: look does not open; right hand near (", int(dist * 100.0f + 0.5f), " cm) - opening"));
            else
              Logger::info(str::format("VR: Pip-Boy always on: pre-open: right hand approaching (", int(dist * 100.0f + 0.5f), " cm, ",
                int(m_hgSpeed * 100.0f) / 100.0f, " m/s)"));
          }

          return VrPipBoyRequest::Open;
        }

        // The hand went back before the game took the request: dropped (the game's own animation may still run)
        m_hgIntent = false;
        return VrPipBoyRequest::None;
      }

      case VrPipBoyState::Open: {
        m_hgAge += input.dt;
        m_looking = m_hgIntent;

        if (!m_hgIntent)
          return request;

        m_hgFar = dist < 0.0f || dist > HandAway ? m_hgFar + input.dt : 0.0f;

        // 14/11: the button gate: the same press with the hand at the screen closes it again (after the minimum open time)
        if (input.needButton && input.buttonPress && input.canClose && m_hgAge >= HandMinOpen && dist >= 0.0f && dist <= vrPipBoyOpenReach()) {
          Logger::info(str::format("VR: Pip-Boy close: the right trigger pressed with the right hand ", int(dist * 100.0f + 0.5f), " cm from the wrist's screen"));
          return VrPipBoyRequest::Close;
        }

        if (input.handAwayCloses && input.canClose && m_hgAge >= HandMinOpen && m_hgFar > HandAwayTime) {
          Logger::info(str::format("VR: Pip-Boy always on: right hand away - closing (", dist >= 0.0f ? int(dist * 100.0f + 0.5f) : -1, " cm for ",
            int(m_hgFar * 100.0f) / 100.0f, " s)"));
          return VrPipBoyRequest::Close;
        }

        // The wrist dropped or left the view: the usual close, once the minimum open time is over
        if (request == VrPipBoyRequest::Close && m_hgAge < HandMinOpen)
          return VrPipBoyRequest::None;

        if (request == VrPipBoyRequest::Close)
          Logger::info("VR: Pip-Boy always on: wrist dropped or out of view - closing");

        return request;
      }

      case VrPipBoyState::Changing:
        m_looking = m_hgIntent;
        return VrPipBoyRequest::None;
    }

    return VrPipBoyRequest::None;
  }


  VrPipBoyRequest VrPipBoyGaze::updateBase(const VrPipBoyGazeInput& input) {
    // 28/10: open, it is kept open within wider limits than it opens within
    bool open = input.state == VrPipBoyState::Open;

    // 11/11 (user: "open it the moment I raise the wrist, without waiting for the look"): the wrist turned to the face
    // and raised, wherever the eyes look
    if (g_wristOpen && input.head && input.screen && input.normal) {
      float below = input.head->position.y - input.screen->y;
      float farM   = vrLength(*input.screen - input.head->position);
      m_byWrist = below <= (open ? WristKeepBelowEyes : WristBelowEyes)
        && farM <= (open ? KeepDistance : MaxDistance)
        && vrIsFacing(*input.head, *input.screen, *input.normal, open ? KeepFacingAngle : MaxFacingAngle);
      m_looking = m_byWrist;

      if (m_looking) {
        m_lookTime += input.dt;
        m_awayTime  = 0.0f;
      } else {
        m_lookTime  = 0.0f;
        m_awayTime += input.dt;
      }

      // 12/11: the wrist's rising speed (smoothed), and whether it is in the pre-open band, turned to the face
      float rise = 0.0f;

      if (m_hasY && input.dt > 1e-4f)
        rise = (input.screen->y - m_prevY) / input.dt;

      m_prevY = input.screen->y;
      m_hasY  = true;
      m_rise += (rise - m_rise) * (1.0f - std::exp(-input.dt / 0.06f));
      // After any closing it waits for the wrist to leave the band (it will not reopen at once, as the gate's m_armed)
      if (m_stateWas != VrPipBoyState::Closed && input.state == VrPipBoyState::Closed)
        m_preArmed = false;

      m_stateWas = input.state;
      float band = WristBelowEyes + PreOpenBand;
      bool facing = vrIsFacing(*input.head, *input.screen, *input.normal, PreFacingAngle);
      bool inBand = below <= band && farM <= PreMaxDistance && facing;

      // 12/11: one line per raise when the wrist came into the band and no pre-open fired: what blocked it
      {
        VrVector3 toHead = input.head->position - *input.screen;
        float angle = std::acos(std::clamp(vrDot(*input.normal, toHead) / std::max(vrLength(toHead), 1e-4f), -1.0f, 1.0f));
        bool stay = below <= band && farM <= 1.2f && input.state == VrPipBoyState::Closed;

        if (stay && !m_inStay) {
          m_inStay = true;
          m_stayFired = false;
          m_stayLogged = false;
          m_stayRise = 0.0f;
          m_stayAngle = 3.2f;
        }

        if (stay) {
          m_stayRise  = std::max(m_stayRise, m_rise);
          m_stayAngle = std::min(m_stayAngle, angle);
          m_stayBelow = below;
        }

        bool ended = m_inStay && (!stay || m_looking);

        if (ended && !m_stayFired && !m_stayLogged) {
          m_stayLogged = true;
          if (g_vrPipBoyFrameDiag) Logger::info(str::format("VR: Pip-Boy pre-open skipped: speed ", int(m_stayRise * 100.0f) / 100.0f, " m/s (needs ", PreRiseSpeed,
            "), facing ", int(m_stayAngle * 57.29578f), " degrees (at most ", int(PreFacingAngle * 57.29578f), "), below gate ",
            int((m_stayBelow - WristBelowEyes) * 100.0f) / 100.0f, " m (the band 0 to ", PreOpenBand, "), wrist mode ", g_wristOpen ? 1 : 0,
            ", armed ", m_preArmed ? 1 : 0, ", can open ", input.canOpen ? 1 : 0, ", ", m_looking ? "reached the gate" : "left the band"));
        }

        if (ended)
          m_inStay = false;
      }

      // Armed again once the wrist is down (lower than the band's bottom edge) or turned away
      if (!inBand || below > PreRearm)
        m_preArmed = true;

      bool preWant = !open && !m_looking && inBand && m_rise >= PreRiseSpeed && m_preArmed && input.canOpen && input.canPreOpen;
      notePreBlocked(!open && !m_looking && inBand && m_rise >= PreRiseSpeed && m_preArmed && input.canOpen, input);
      m_preTime = preWant ? m_preTime + input.dt : 0.0f;
      m_preAsked = false;

      if (m_pre)
        m_preAge += input.dt;

      switch (input.state) {
        case VrPipBoyState::Closed:
          if (!m_looking)
            m_armed = true;

          if (m_armed && m_looking && input.canOpen && m_lookTime >= WristOpenDelay)
            return VrPipBoyRequest::Open;

          if (m_preTime >= PreOpenDelay) {
            if (!m_pre) {
              m_pre = true;
              m_preAge = 0.0f;
              m_preBelow = below;
              m_preRise = m_rise;
            }

            m_preAsked = true;
            m_stayFired = true;
            return VrPipBoyRequest::Open;
          }

          m_pre = false;
          return VrPipBoyRequest::None;

        case VrPipBoyState::Open:
          m_armed = false;

          // The gate reached: from here the ordinary rules
          if (m_pre && m_looking)
            m_pre = false;

          // Opened early and not up there yet: stays open for a minimum, then closes after the usual delay
          if (m_pre && !m_looking && input.canClose && m_awayTime >= WristCloseDelay && m_preAge >= PreMinOpen) {
            m_pre = false;
            m_preArmed = false;
            return VrPipBoyRequest::Close;
          }

          return !m_pre && !m_looking && input.canClose && m_awayTime >= WristCloseDelay ? VrPipBoyRequest::Close : VrPipBoyRequest::None;

        case VrPipBoyState::Changing:
          m_armed = false;
          return VrPipBoyRequest::None;
      }

      return VrPipBoyRequest::None;
    }

    m_byWrist = false;
    m_preAsked = false;
    // 10/11 (user: turning the wrist to the face, it does not open; the log: the screen 15-27 cm from the eyes and
    // facing them, but more than 25 degrees off the view): near the eyes, it opens within the wider angle it stays open in
    // 12/11: a held one is only given a screen near the eyes: there it opens within the wider angle
    bool nearEyes = input.head && input.screen && (input.held || vrLength(*input.screen - input.head->position) < NearDistance);
    m_looking = input.head && input.screen
      && vrIsLookingAt(*input.head, *input.screen, open || nearEyes ? KeepAngle : MaxAngle, open ? KeepDistance : MaxDistance)
      && (!input.normal || vrIsFacing(*input.head, *input.screen, *input.normal, open ? KeepFacingAngle : MaxFacingAngle));

    if (m_looking) {
      m_lookTime += input.dt;
      m_awayTime  = 0.0f;
    } else {
      m_lookTime  = 0.0f;
      m_awayTime += input.dt;
    }

    // 12/11 (user, the log: PipBoyWrist = 0, all 7 opens "by the look", the pre-open never ran, each stalled 60-70 ms): the early
    // open in look mode too. The wrist rising towards the face (at least PreRiseSpeed, the screen facing within PreFacingAngle),
    // the screen within PreLookAngle of the view and PreMaxDistance (near entering the look cone, which opens it later), asks
    // the game to open after PreOpenDelay, so its stall comes while the arm is still coming up. Same hysteresis, minimum
    // open time and logs as the wrist's; one that no real look follows closes after CloseDelay
    {
      if (input.head && input.screen && input.normal && !input.held) {
        float below = input.head->position.y - input.screen->y;
        float farM  = vrLength(*input.screen - input.head->position);
        float rise  = 0.0f;

        if (m_hasY && input.dt > 1e-4f)
          rise = (input.screen->y - m_prevY) / input.dt;

        m_prevY = input.screen->y;
        m_hasY  = true;
        m_rise += (rise - m_rise) * (1.0f - std::exp(-input.dt / 0.06f));

        if (m_stateWas != VrPipBoyState::Closed && input.state == VrPipBoyState::Closed)
          m_preArmed = false;

        m_stateWas = input.state;
        bool facing = vrIsFacing(*input.head, *input.screen, *input.normal, PreFacingAngle);
        bool inCone = farM <= PreMaxDistance && facing && vrIsLookingAt(*input.head, *input.screen, PreLookAngle, PreMaxDistance);

        // One line per raise when the screen came near the cone and no pre-open fired: what blocked it
        {
          VrVector3 toHead = input.head->position - *input.screen;
          float angle = std::acos(std::clamp(vrDot(*input.normal, toHead) / std::max(vrLength(toHead), 1e-4f), -1.0f, 1.0f));
          bool stay = farM <= 1.2f && vrIsLookingAt(*input.head, *input.screen, PreLookAngle + 0.35f, 1.2f) && input.state == VrPipBoyState::Closed;

          if (stay && !m_inStay) {
            m_inStay = true;
            m_stayFired = false;
            m_stayLogged = false;
            m_stayRise = 0.0f;
            m_stayAngle = 3.2f;
          }

          if (stay) {
            m_stayRise  = std::max(m_stayRise, m_rise);
            m_stayAngle = std::min(m_stayAngle, angle);
            m_stayBelow = below;
          }

          bool ended = m_inStay && (!stay || m_looking);

          if (ended && !m_stayFired && !m_stayLogged) {
            m_stayLogged = true;
            if (g_vrPipBoyFrameDiag) Logger::info(str::format("VR: Pip-Boy pre-open skipped (look mode): speed ", int(m_stayRise * 100.0f) / 100.0f, " m/s (needs ", PreRiseSpeed,
              "), facing ", int(m_stayAngle * 57.29578f), " degrees (at most ", int(PreFacingAngle * 57.29578f), "), ", int(m_stayBelow * 100.0f),
              " cm below the eyes, wrist mode 0, armed ", m_preArmed ? 1 : 0, ", can open ", input.canOpen ? 1 : 0, ", ", m_looking ? "reached the look" : "left the cone"));
          }

          if (ended)
            m_inStay = false;
        }

        if (!inCone || below > PreRearm)
          m_preArmed = true;

        bool preWant = open == false && !m_looking && inCone && m_rise >= PreRiseSpeed && m_preArmed && input.canOpen && input.canPreOpen;
        notePreBlocked(open == false && !m_looking && inCone && m_rise >= PreRiseSpeed && m_preArmed && input.canOpen, input);
        m_preTime = preWant ? m_preTime + input.dt : 0.0f;

        if (m_pre)
          m_preAge += input.dt;
      } else {
        m_hasY = false;
        m_preTime = 0.0f;
      }
    }

    switch (input.state) {
      case VrPipBoyState::Closed:
        if (!m_looking)
          m_armed = true;

        // 12/11: a held one at once
        if (m_armed && m_looking && input.canOpen && (input.held || m_lookTime >= OpenDelay))
          return VrPipBoyRequest::Open;

        if (m_preTime >= PreOpenDelay) {
          if (!m_pre) {
            m_pre = true;
            m_preAge = 0.0f;
            m_preBelow = input.head->position.y - input.screen->y;
            m_preRise = m_rise;
          }

          m_preAsked = true;
          m_stayFired = true;
          return VrPipBoyRequest::Open;
        }

        m_pre = false;
        return VrPipBoyRequest::None;

      case VrPipBoyState::Open:
        m_armed = false;

        // The look reached: from here the ordinary rules; opened early and no look follows: closes after CloseDelay
        if (m_pre && m_looking)
          m_pre = false;

        if (m_pre && !m_looking && input.canClose && m_awayTime >= CloseDelay && m_preAge >= PreMinOpen) {
          m_pre = false;
          m_preArmed = false;
          return VrPipBoyRequest::Close;
        }

        if (m_pre)
          return VrPipBoyRequest::None;

        // 12/11: a held one at once once lowered or put back (no screen given), soon once looked away from
        if (!m_looking && input.canClose
         && (input.held ? (!input.screen || m_awayTime >= HeldLookAwayDelay) : m_awayTime >= KeepCloseDelay))
          return VrPipBoyRequest::Close;

        return VrPipBoyRequest::None;

      case VrPipBoyState::Changing:
        m_armed = false;
        return VrPipBoyRequest::None;
    }

    return VrPipBoyRequest::None;
  }

}
