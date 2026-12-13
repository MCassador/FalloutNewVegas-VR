#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_holster_modwvr.h"
#include "vr_math.h"

namespace dxvk {

  namespace {

    std::atomic<bool> g_enabled = { true };

    constexpr float Pi = 3.14159265f;

    // MODWVR's numbers (fnv-re/modwvr-exato-coldre-troca.md): the frame's cap (s), the draw's cancel (ms), the put
    // away's spacing (ms), the let go's waits (s), the Ready's press (s, the caller's)
    constexpr float    MaxFrame        = 0.1f;
    constexpr uint64_t DrawCancelMs    = 2500;
    constexpr uint64_t AwaySpacingMs   = 500;
    constexpr float    OpenWithSupport = 0.06f;
    constexpr float    OpenNoHand      = 0.25f;

    // §3: the body's heading behind the head's (radians), far for this long (ms) it catches up, unseen this long (ms)
    // it starts again
    constexpr float    BodyLag         = 1.22173f;   // 70 degrees
    constexpr float    BodyFar         = 0.785398f;  // 45 degrees
    constexpr uint64_t BodyFarMs       = 3000;
    constexpr uint64_t BodyUnseenMs    = 2000;

    // §3: the zones' centre (m): back along the head's forward, down its up, ahead along the body, up
    constexpr float NeckBack = 0.08f, NeckDown = 0.10f, BodyAhead = 0.08f, WorldUp = 0.10f;

    // §4: hip (hard-coded) and shoulder ([Backpack] fSide/fBack/fDown/fRadius): aside, behind, below, radius (m)
    constexpr float HipSide = 0.20f, HipBack = 0.15f, HipDown = 0.75f, HipRadius = 0.15f;
    constexpr float BackSide = 0.20f, BackBack = 0.15f, BackDown = 0.05f, BackRadius = 0.22f;

    // §7.4: the handle within this (m)
    constexpr float HandleReach = 0.12f;

    // The pulses
    constexpr float DrawPulse = 0.35f, DrawPulseFor = 0.04f;
    constexpr float AwayPulse = 0.25f, AwayPulseFor = 0.03f;

    float wrap(float a) {
      return std::remainder(a, 2.0f * Pi);
    }

  }


  void vrSetModwvrHolster(bool enabled) {
    if (g_enabled.exchange(enabled) != enabled)
      Logger::info(enabled ? "VR: Holster: the body holsters on" : "VR: Holster: the older holster (the body holsters off)");
  }


  bool vrModwvrHolsterEnabled() {
    return g_enabled.load();
  }


  void VrModwvrHolster::log(const std::string& line) {
    if (m_logs < 200) {
      m_logs++;
      Logger::info(line);
    }
  }


  // §7.1 SetHand: the weapon's hand; held-where-it-is and loose over; a change counted
  void VrModwvrHolster::setHand(bool left, const char* why) {
    m_loose   = false;
    m_offHold = false;

    if (m_left != left) {
      m_handChanges++;
      m_left = left;
      log(str::format("VR: Holster: the weapon is the ", left ? "left" : "right", " hand's (", why, ")"));
    }
  }


  // 13/11 (co-op PvP: the right arm torn off): the weapon out in the right hand to the left one, as MODWVR passes a
  // pistol by its handle (types 1 to 9; a hand-to-hand weapon is the right hand's; thrown ones are the throw's)
  const char* VrModwvrHolster::passToLeft(uint64_t graceMs) {
    if (!m_visible || m_pending >= 0)
      return "no weapon out in a hand";

    if (holder() == 0)
      return "the weapon is the left hand's already";

    if (m_lastType < 1 || m_lastType > 9)
      return m_lastType == 0 ? "a hand-to-hand weapon stays the right hand's (let go with the arm)" : "not a weapon a hand passes (thrown or none)";

    setHand(true, "the right arm torn off (co-op): passed to the left hand");
    m_passGraceUntil = m_lastTick + graceMs;
    m_openTimer = 0.0f;
    return "passed to the left hand (its grip keeps it)";
  }


  // §7.2: loose, nobody; else the weapon's hand, or the other one holding it where it is
  int32_t VrModwvrHolster::weaponHolder(const VrModwvrHolsterInput& in) const {
    if (m_loose)
      return -1;

    int32_t h = (m_left && in.weapon) ? 0 : 1;
    return m_offHold ? 1 - h : h;
  }


  int32_t VrModwvrHolster::holder() const {
    if (m_loose)
      return -1;

    int32_t h = m_left ? 0 : 1;
    return m_offHold ? 1 - h : h;
  }


  // §8.1 HeldByHand
  bool VrModwvrHolster::heldByHand(const VrModwvrHolsterInput& in) const {
    if (in.type > 13 || in.type < 0)
      return true;

    if (in.weapon && in.weapon == m_releasedWeap)
      return false;

    if (m_pending >= 0)
      return true;

    return in.weapon && in.weapon == m_heldWeap;
  }


  bool VrModwvrHolster::takesGrip(uint32_t hand) const {
    return hand < 2 && (m_pending == int32_t(hand) || (m_visible && holder() == int32_t(hand)));
  }


  // §3 the body's frame and §4 the zone test, in the tracking space (Y up); the hip first
  bool VrModwvrHolster::inZone(const VrModwvrHolsterInput& in, uint32_t hand, bool& hip) {
    VrVector3 f = vrRotate(in.head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    VrVector3 u = vrRotate(in.head.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
    // Looking down, its up added; looking up, taken away: a level forward either way
    float k = f.y < 0.0f ? 1.0f : -1.0f;
    float hx = f.x + k * u.x, hz = f.z + k * u.z;

    if (!std::isfinite(hx) || !std::isfinite(hz) || hx * hx + hz * hz < 1e-8f) {
      hx = f.x;
      hz = f.z;
    }

    if (hx * hx + hz * hz < 1e-8f)
      return false;

    float head = std::atan2(-hx, -hz);

    if (!m_bodyInit || in.recentred || in.now - m_bodyLast > BodyUnseenMs) {
      m_bodyYaw  = head;
      m_farStart = 0;
      m_bodyInit = true;
    }

    m_bodyLast = in.now;
    float d = wrap(head - m_bodyYaw);

    if (std::fabs(d) > BodyLag) {
      d = std::copysign(BodyLag, d);
      m_bodyYaw = wrap(head - d);
    }

    if (std::fabs(d) > BodyFar) {
      if (!m_farStart)
        m_farStart = in.now;
      else if (in.now - m_farStart > BodyFarMs) {
        m_bodyYaw  = head;
        m_farStart = 0;
      }
    } else {
      m_farStart = 0;
    }

    VrVector3 bf = { -std::sin(m_bodyYaw), 0.0f, -std::cos(m_bodyYaw) };
    VrVector3 br = {  std::cos(m_bodyYaw), 0.0f, -std::sin(m_bodyYaw) };
    VrVector3 ref = in.head.position - f * NeckBack - u * NeckDown + bf * BodyAhead + VrVector3 { 0.0f, WorldUp, 0.0f };
    VrVector3 dv = in.hand[hand].position - ref;
    float F = vrDot(dv, bf), L = std::fabs(vrDot(dv, br)), Up = dv.y;

    auto within = [&] (float side, float back, float down, float radius) {
      float a = L - side, b = F + back, c = Up + down;
      return a * a + b * b + c * c <= radius * radius;
    };

    // 13/11: MODWVR 1.1.4's hips are two places, each moved by the player (VrBodySlot); with
    // neither moved this is the one mirrored hip test of before (|right| - side)
    float R = vrDot(dv, br);

    auto withinHip = [&] (VrBodySlot slot) {
      VrVector3 o = vrBodySlotOffset(slot);
      float a = R - ((slot == VrBodySlot::RightHip ? HipSide : -HipSide) + o.y), b = F - (o.x - HipBack), c = Up - (o.z - HipDown);
      float radius = vrBodySlotReach(slot, HipRadius);
      return a * a + b * b + c * c <= radius * radius && radius > 0.0f;
    };

    hip = withinHip(VrBodySlot::LeftHip) || withinHip(VrBodySlot::RightHip);
    return hip || within(BackSide, BackBack, BackDown, BackRadius);
  }


  // 13/11: the body's frame as inZone would take it now, without moving the body's heading (inZone keeps doing that,
  // on a press): the heading kept within 70 degrees of the head's while seen in the last 2 s, else the head's
  bool VrModwvrHolster::hipFrame(const VrModwvrHolsterInput& in, VrVector3& ref, VrVector3& bf, VrVector3& br) const {
    VrVector3 f = vrRotate(in.head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    VrVector3 u = vrRotate(in.head.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
    float k = f.y < 0.0f ? 1.0f : -1.0f;
    float hx = f.x + k * u.x, hz = f.z + k * u.z;

    if (!std::isfinite(hx) || !std::isfinite(hz) || hx * hx + hz * hz < 1e-8f) {
      hx = f.x;
      hz = f.z;
    }

    if (hx * hx + hz * hz < 1e-8f)
      return false;

    float head = std::atan2(-hx, -hz);
    float yaw = head;

    if (m_bodyInit && !in.recentred && in.now - m_bodyLast <= BodyUnseenMs) {
      float d = wrap(head - m_bodyYaw);
      yaw = std::fabs(d) > BodyLag ? wrap(head - std::copysign(BodyLag, d)) : m_bodyYaw;
    }

    bf  = { -std::sin(yaw), 0.0f, -std::cos(yaw) };
    br  = {  std::cos(yaw), 0.0f, -std::sin(yaw) };
    ref = in.head.position - f * NeckBack - u * NeckDown + bf * BodyAhead + VrVector3 { 0.0f, WorldUp, 0.0f };
    return true;
  }


  int32_t VrModwvrHolster::backpackZone(const VrModwvrHolsterInput& in, uint32_t hand) const {
    VrVector3 ref, bf, br;

    if (hand > 1 || !hipFrame(in, ref, bf, br))
      return -1;

    VrVector3 dv = in.hand[hand].position - ref;
    float F = vrDot(dv, bf), R = vrDot(dv, br), Up = dv.y;
    float a = std::fabs(R) - BackSide, b = F + BackBack, c = Up + BackDown;
    return a * a + b * b + c * c <= BackRadius * BackRadius ? (R >= 0.0f ? 9 : 8) : -1;
  }


  bool VrModwvrHolster::backReach(const VrModwvrHolsterInput& in, VrVector3 (&spot)[2], VrVector3& forward, VrVector3& right) const {
    VrVector3 ref, bf, br;

    if (!hipFrame(in, ref, bf, br))
      return false;

    for (int s = 0; s < 2; s++)
      spot[s] = ref - bf * BackBack + br * (s ? BackSide : -BackSide) - VrVector3 { 0.0f, BackDown, 0.0f };

    forward = bf;
    right = br;
    return true;
  }


  VrModwvrHolsterOutput VrModwvrHolster::update(const VrModwvrHolsterInput& in) {
    VrModwvrHolsterOutput out = updateDraw(in);
    adjustHips(in, out);
    return out;
  }


  // 13/11 (user: MODWVR 1.1.4's "adjustment points for the hip holsters, moved with the hold 3 s sequence"): ported from
  // MODWVR 1.1.4 (0x10200400..0x102008C1): a grip pressed within 15 cm of a hip and held there
  // 3 s (pulse 1.0 for 0.25 s), carried and let go (pulse 0.6 for 0.08 s): that hip is where the hand let go, saved
  void VrModwvrHolster::adjustHips(const VrModwvrHolsterInput& in, VrModwvrHolsterOutput& out) {
    float dt = m_adjustTick ? std::min(float(in.now - m_adjustTick) / 1000.0f, MaxFrame) : 0.0f;
    m_adjustTick = in.now;

    VrVector3 ref, bf, br;

    if (!in.active || in.zonesOff || !hipFrame(in, ref, bf, br)) {
      for (uint32_t i = 0; i < 2; i++) {
        m_hipHold[i] = VrSlotHold();
        m_adjustGripWas[i] = in.tracked[i] && in.grip[i];
      }

      return;
    }

    const VrBodySlot slots[2] = { VrBodySlot::LeftHip, VrBodySlot::RightHip };

    for (uint32_t s = 0; s < 2; s++) {
      VrVector3 o = vrBodySlotOffset(slots[s]);
      out.hipAt[s] = ref + bf * (o.x - HipBack) + br * ((s ? HipSide : -HipSide) + o.y) + VrVector3 { 0.0f, o.z - HipDown, 0.0f };
    }

    out.hipsKnown = true;
    out.hipRadius = HipRadius;
    out.hipRadiusEach[0] = vrBodySlotReach(VrBodySlot::LeftHip, HipRadius);
    out.hipRadiusEach[1] = vrBodySlotReach(VrBodySlot::RightHip, HipRadius);

    const bool gripWasStart[2] = { m_adjustGripWas[0], m_adjustGripWas[1] };

    for (uint32_t i = 0; i < 2; i++) {
      bool held = in.tracked[i] && in.grip[i];
      bool rise = held && !m_adjustGripWas[i];
      m_adjustGripWas[i] = held;

      // The magazine editor uses the grips: no move while it is on
      if (in.editHold || !in.tracked[i]) {
        m_hipHold[i] = VrSlotHold();
        continue;
      }

      VrVector3 hand = in.hand[i].position;
      int32_t nearSlot = -1;
      float nearest = 1e9f;

      for (uint32_t s = 0; s < 2; s++) {
        float d = vrLength(hand - out.hipAt[s]);

        if (d <= out.hipRadiusEach[s] && d <= nearest) {
          nearest  = d;
          nearSlot = int32_t(s);
        }
      }

      VrSlotHold& hold = m_hipHold[i];
      int32_t before = hold.slot;
      float distance = hold.slot >= 0 ? vrLength(hand - out.hipAt[hold.slot]) : 1e9f;
      VrSlotHoldEvent event = vrSlotHoldStep(hold, rise, held, nearSlot, distance, hold.slot >= 0 ? out.hipRadiusEach[hold.slot] : HipRadius, dt);
      const char* name = i ? "right" : "left";
      int32_t slot = hold.slot >= 0 ? hold.slot : before;

      if (event == VrSlotHoldEvent::Armed) {
        out.pulseHand = int32_t(i);
        out.amplitude = 1.0f;
        out.seconds   = 0.25f;
      } else if (event == VrSlotHoldEvent::Placed && slot >= 0) {
        // The hip's new place: the hand's, as its move from FNVVR's hip
        VrVector3 dv = hand - ref;
        VrVector3 moved = { vrDot(dv, bf) + HipBack, vrDot(dv, br) - (slot ? HipSide : -HipSide), dv.y + HipDown };
        vrSetBodySlotOffset(slots[slot], moved, name);
        hold = VrSlotHold();
        out.pulseHand = int32_t(i);
        out.amplitude = 0.6f;
        out.seconds   = 0.08f;
      }

      if (slot >= 0)
        vrLogSlotHold(event, slots[slot], name);

      // 14/11: carried (the 3 s hold armed), the other hand's grip resizes the hip (vr_body_slots.h)
      if (hold.armed && hold.slot >= 0 && held) {
        uint32_t o = i ^ 1;
        bool oHeld = in.tracked[o] && in.grip[o];
        VrSlotResizeEvent re = vrSlotResizeStep(m_hipResize[i], slots[hold.slot], HipRadius, true, oHeld, oHeld && !gripWasStart[o], vrLength(in.hand[o].position - hand));

        if (re == VrSlotResizeEvent::Started && out.pulseHand < 0) {
          out.pulseHand = int32_t(o);
          out.amplitude = 0.5f;
          out.seconds   = 0.05f;
        } else if (re == VrSlotResizeEvent::Tick && out.pulseHand < 0) {
          out.pulseHand = int32_t(o);
          out.amplitude = 0.25f;
          out.seconds   = 0.015f;
        }

        out.hipRadiusEach[hold.slot] = vrBodySlotReach(slots[hold.slot], HipRadius);
      } else {
        vrSlotResizeStep(m_hipResize[i], slots[slot >= 0 ? slot : 0], HipRadius, false, false, false, 0.0f);
      }
    }

    // While a hip is carried, it is drawn at the hand
    for (uint32_t i = 0; i < 2; i++) {
      if (m_hipHold[i].armed && m_hipHold[i].slot >= 0) {
        out.hipAt[m_hipHold[i].slot] = in.hand[i].position;
        out.hipMoving = true;
      }
    }
  }


  VrModwvrHolsterOutput VrModwvrHolster::updateDraw(const VrModwvrHolsterInput& in) {
    VrModwvrHolsterOutput out;

    auto pulse = [&out] (int32_t hand, float amplitude, float seconds) {
      out.pulseHand = hand;
      out.amplitude = amplitude;
      out.seconds   = seconds;
    };

    // §2.1 the frame's time and the grips
    float dt = m_lastTick ? std::min(float(in.now - m_lastTick) / 1000.0f, MaxFrame) : 0.0f;
    m_lastTick = in.now;
    m_lastType = in.weapon ? in.type : -1;

    bool held[2], rise[2];

    for (uint32_t i = 0; i < 2; i++) {
      held[i] = in.tracked[i] && in.grip[i];
      rise[i] = held[i] && !m_gripWas[i];
      m_gripWas[i] = held[i];
    }

    // §2.2 not in game: the draw forgotten, nothing put away
    if (!in.active) {
      m_pending   = -1;
      m_openTimer = 0.0f;
      m_visible   = heldByHand(in) && (in.out || m_pending >= 0);
      return out;
    }

    // 07/12 (armasolta0712): solta com física (vr_gun_loose): sacada e escondida, nada guardado nem sacado até ela voltar
    if (in.looseKeep) {
      m_pending   = -1;
      m_openTimer = 0.0f;
      m_visible   = false;
      return out;
    }

    const void* W = in.type >= 0 ? in.weapon : nullptr;
    int32_t type = in.type;

    // §2.4 the draw waiting
    if (m_pending >= 0) {
      if (in.out) {
        m_drawHand = m_pending;
        m_pending  = -1;
        m_heldWeap = W;
        log(str::format("VR: Holster: the weapon is out in the ", m_drawHand == 0 ? "left" : "right", " hand"));
      } else if ((held[m_pending] || in.editHold) && in.now - m_drawTick <= DrawCancelMs) {
        if (!m_readySent) {
          if (type < 0)
            out.consume[m_pending] = true;
          else if (in.now >= m_drawTick2 && in.action != 0 && in.action != 1) {
            m_readySent = true;
            out.ready   = true;
          }
        } else if (type < 0) {
          out.consume[m_pending] = true;
        }
      } else {
        log(held[m_pending] ? "VR: Holster: the draw cancelled (2.5 s)" : "VR: Holster: the draw cancelled (the grip opened)");
        m_pending = -1;
      }
    }

    // §2.5 / §2.6: thrown weapons out or thrown: the zones are not draws then
    bool throwMode = type >= 10 && type <= 13 && (in.throwing || (in.out && m_pending < 0 && W != m_heldWeap));

    if (!throwMode && m_pending < 0 && !in.out && type >= 0 && type <= 13) {
      // The left hand first
      for (uint32_t i = 0; i < 2; i++) {
        bool hip = false;

        if (!rise[i] || in.busy[i] || !in.tracked[i] || in.zonesOff || !inZone(in, i, hip))
          continue;

        // 14/11 (MODWVR 1.1.5): a weapon bound to a numbered holster is not drawn from over the shoulder
        if (!hip && in.weaponBound)
          continue;

        m_drawTick2    = in.now;
        m_releasedWeap = nullptr;
        // 11/11: the magazine editor on, to the right hand (the left one takes the magazines)
        setHand(i == 0 && !in.editHold, in.editHold ? "drawn from a holster with the magazine editor on: the right hand's"
                                                    : "drawn by that hand from its holster");
        m_drawTick  = in.now;
        m_pending   = in.editHold ? 1 : int32_t(i);
        m_readySent = false;
        m_openTimer = 0.0f;
        out.consume[i] = true;
        pulse(int32_t(i), DrawPulse, DrawPulseFor);
        log(str::format("VR: Holster: the ", i == 0 ? "left" : "right", " hand draws at the ", hip ? "hip" : "shoulder",
          " (type ", type, ")"));
        break;
      }
    }

    // §2.7 out, no hand took it (the game drew it, or let go): put away
    if (W != m_releasedWeap)
      m_releasedWeap = nullptr;

    bool done = false;

    if (m_pending < 0 && in.out) {
      if (type >= 0 && type <= 13 && W != m_heldWeap) {
        m_releasedWeap = W;

        if (in.action != -1)
          out.cancelReload = true;

        if (in.action == -1 && in.now - m_lastAwayTick > AwaySpacingMs && !in.throwing) {
          out.putAway    = true;
          out.quiet      = W != m_releasedByHand;
          m_lastAwayTick = in.now;
          log(out.quiet ? "VR: Holster: out with no hand on it (the game drew it): put away" : "VR: Holster: let go: put away");
        }

        m_openTimer = 0.0f;
        done = true;
      }
    } else if (!in.out) {
      m_releasedByHand = nullptr;
    }

    // §2.8 let go: the holding hand's grip open (types 0 to 9; thrown weapons are the throw's)
    if (!done) {
      if (m_pending < 0 && in.out && type >= 0 && type <= 9 && W != m_releasedWeap) {
        int32_t h = type == 0 ? m_drawHand : weaponHolder(in);
        float thr = OpenNoHand;
        bool keep = false;

        if (h >= 0) {
          thr = in.support ? OpenWithSupport : 0.0f;
          // 11/11: the magazine editor on, it stays in the hand with the grip open (the editor drags with it)
          keep = held[h] || in.editHold;
          // 13/11 (co-op PvP): passed to the left hand by a torn right arm: a moment for its grip to take it
          keep = keep || (h == 0 && in.now < m_passGraceUntil);
        }

        if (keep) {
          m_openTimer = 0.0f;
        } else {
          m_openTimer += dt;

          if (m_openTimer >= thr) {
            m_openTimer      = 0.0f;
            m_heldWeap       = nullptr;
            m_releasedWeap   = W;
            m_releasedByHand = W;
            pulse(h == 0 ? 0 : 1, AwayPulse, AwayPulseFor);
            log(h < 0 ? "VR: Holster: nobody took the loose weapon (0.25 s): let go"
                      : str::format("VR: Holster: the ", h == 0 ? "left" : "right", " grip opened: let go"));
            // 07/12 (armasolta0712): who let it go, and where (a hip / shoulder zone: put away as before)
            out.letGo     = true;
            out.letGoHand = (h >= 0 && !m_loose && !m_offHold) ? h : -1;

            if (h >= 0 && in.tracked[h] && !in.zonesOff) {
              bool hip = false;

              if (inZone(in, uint32_t(h), hip))
                out.letGoZone = hip ? "the hip holster" : "the shoulder";
            }
          }
        }
      } else {
        m_openTimer = 0.0f;
      }

      if (type < 0 && m_pending < 0)
        m_heldWeap = nullptr;
    }

    // §7.4 passing between the hands (its own grips' edges); not with the magazine editor on (its grips drag)
    if (!in.editHold)
      passing(in, rise);
    else
      m_loose = m_offHold = false;

    m_visible = (in.out || m_pending >= 0) && heldByHand(in);
    return out;
  }


  bool VrModwvrHolster::bodyAxes(const VrModwvrHolsterInput& in, VrVector3& forward, VrVector3& right) const {
    VrVector3 ref;
    return hipFrame(in, ref, forward, right);
  }


  bool VrModwvrHolster::trackBody(const VrModwvrHolsterInput& in, VrVector3& forward, VrVector3& right) {
    VrVector3 f = vrRotate(in.head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    VrVector3 u = vrRotate(in.head.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
    float k = f.y < 0.0f ? 1.0f : -1.0f;
    float hx = f.x + k * u.x, hz = f.z + k * u.z;

    if (!std::isfinite(hx) || !std::isfinite(hz) || hx * hx + hz * hz < 1e-8f) {
      hx = f.x;
      hz = f.z;
    }

    if (hx * hx + hz * hz < 1e-8f)
      return false;

    float head = std::atan2(-hx, -hz);

    if (!m_bodyInit || in.recentred || in.now - m_bodyLast > BodyUnseenMs) {
      m_bodyYaw  = head;
      m_farStart = 0;
      m_bodyInit = true;
    }

    m_bodyLast = in.now;
    float d = wrap(head - m_bodyYaw);

    if (std::fabs(d) > BodyLag) {
      d = std::copysign(BodyLag, d);
      m_bodyYaw = wrap(head - d);
    }

    if (std::fabs(d) > BodyFar) {
      if (!m_farStart)
        m_farStart = in.now;
      else if (in.now - m_farStart > BodyFarMs) {
        m_bodyYaw  = head;
        m_farStart = 0;
      }
    } else {
      m_farStart = 0;
    }

    forward = { -std::sin(m_bodyYaw), 0.0f, -std::cos(m_bodyYaw) };
    right   = {  std::cos(m_bodyYaw), 0.0f, -std::sin(m_bodyYaw) };
    return true;
  }


  bool VrModwvrHolster::beginDraw(uint32_t hand, uint64_t now, int32_t type, bool out) {
    if (hand > 1 || m_pending >= 0 || out || type < 0 || type > 13)
      return false;

    m_drawTick2    = now;
    m_releasedWeap = nullptr;
    setHand(hand == 0, "drawn by that hand from a numbered holster");
    m_drawTick  = now;
    m_pending   = int32_t(hand);
    m_readySent = false;
    m_openTimer = 0.0f;
    log(str::format("VR: Holster: the ", hand == 0 ? "left" : "right", " hand draws from a numbered holster (type ", type, ")"));
    return true;
  }


  bool VrModwvrHolster::requestDraw(uint64_t now) {
    if (m_pending >= 0)
      return false;

    m_drawTick2    = now;
    m_releasedWeap = nullptr;
    setHand(false, "drawn for the magazine editor");
    m_drawTick  = now;
    m_pending   = 1;
    m_readySent = false;
    m_openTimer = 0.0f;
    log("VR: Holster: the magazine editor draws the weapon into the right hand (its grip need not be held)");
    return true;
  }


  // 07/12 (armasolta0712): a arma solta pega no ar por esta mão: nela de novo, como depois do saque (nada guardado)
  void VrModwvrHolster::catchLoose(uint32_t hand, const void* weapon) {
    if (hand > 1)
      return;

    m_pending        = -1;
    m_drawHand       = int32_t(hand);
    m_heldWeap       = weapon;
    m_releasedWeap   = nullptr;
    m_releasedByHand = nullptr;
    m_openTimer      = 0.0f;
    m_passGraceUntil = 0;
    setHand(hand == 0, "caught loose by that hand");
    m_gripWas[hand]  = true;
    m_visible        = true;
    log(str::format("VR: Holster: the loose weapon caught by the ", hand == 0 ? "left" : "right", " hand"));
  }


  // §7.4 (0x101E3DFA..0x101E44B6): only types 1 to 9 change hands; a hand-to-hand weapon is the right hand's
  void VrModwvrHolster::passing(const VrModwvrHolsterInput& in, const bool rise[2]) {
    int32_t type = in.type;

    if (!in.weapon || type < 0) {
      m_loose   = false;
      m_offHold = false;
      return;
    }

    if (m_left && (type < 1 || type > 13)) {
      setHand(false, "a hand-to-hand weapon is the right hand's");
      return;
    }

    if (type < 1 || type > 9 || !in.out)
      return;

    bool held[2] = { in.tracked[0] && in.grip[0], in.tracked[1] && in.grip[1] };
    int32_t Wh = m_left ? 0 : 1, O = 1 - Wh;
    bool loop = false;

    if (m_offHold) {
      // The other hand held it where it is, and let go: still in the air
      if (!in.support) {
        m_loose   = true;
        m_offHold = false;
        log("VR: Holster: both hands let go: the weapon stays in the air (put away after 0.25 s unless taken)");
      }

      loop = true;
    } else if (m_loose) {
      // A support grip on it takes it where it is
      if (in.support) {
        m_loose   = false;
        m_offHold = true;
        log(str::format("VR: Holster: the loose weapon taken where it is by the ", O == 0 ? "left" : "right", " hand"));
      }

      loop = true;
    } else {
      bool oneHanded = type == 1 || type == 3 || type == 4;

      if (!in.support)
        return;

      if (!held[Wh]) {
        float dist = oneHanded ? 1e9f : in.handle[O];

        if (oneHanded)
          setHand(Wh == 1, "the handle let go while the other hand held it: that hand takes it by the handle");
        else if (dist <= HandleReach)
          setHand(Wh == 1, "the other hand was at the handle");
        else {
          m_offHold = true;
          log(str::format("VR: Holster: the ", O == 0 ? "left" : "right", " hand holds the weapon where it is (",
            int32_t(dist * 100.0f), " cm from its handle)"));
        }
      }

      return;
    }

    if (!loop)
      return;

    // Held where it is, or loose: a hand closing at its handle takes it there
    for (int32_t i = 0; i < 2; i++) {
      bool again = held[i] && m_offHold && i == Wh;

      if (!rise[i] && !again)
        continue;

      if (!m_loose && i != Wh)
        continue;

      if (in.busy[i])
        continue;

      if (in.handle[i] <= HandleReach) {
        if (i == Wh) {
          m_loose   = false;
          m_offHold = false;
          log(str::format("VR: Holster: the ", i == 0 ? "left" : "right", " hand takes the weapon back by its handle"));
        } else {
          setHand(i == 0, "took the loose gun by its handle");
        }

        m_handChanges++;
        break;
      }
    }
  }

}
