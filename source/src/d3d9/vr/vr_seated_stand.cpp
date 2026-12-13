#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_seated_stand.h"
#include "vr_stats.h"

namespace dxvk {

  // 06/12 (user, seated; log 061341-sessao): see vr_seated_stand.h
  namespace {

    enum class Posture { Seated, Standing };

    bool                  g_auto = true;
    float                 g_rise = 0.20f;
    std::atomic<uint32_t> g_mode = { 0 };
    uint32_t              g_modeSeen = 0;

    // Held this long over the seated baseline + g_rise = standing (s)
    constexpr float HoldS     = 1.5f;
    // Seated again: within SitBand of the seated baseline for SitS, or under it + SitBand for LowS (a crouch deeper than the seat)
    constexpr float SitBand   = 0.10f;
    constexpr float SitS      = 2.0f;
    constexpr float LowS      = 8.0f;
    // Standing taller than measured: over the standing height by TallM for TallS = the standing height again
    constexpr float TallM     = 0.06f;
    constexpr float TallS     = 2.0f;
    // The lift's ease (time constant, s: ~95 % in 0.45 s); the seated baseline learned (time constant, s) while within SitBand
    constexpr float EaseS     = 0.15f;
    constexpr float LearnS    = 60.0f;
    constexpr float MaxLift   = 0.8f;

    bool     g_started    = false;
    Posture  g_posture    = Posture::Seated;
    float    g_applied    = 0.0f;   // the lift in the reference now (m)
    float    g_target     = 0.0f;
    float    g_refFree    = 0.0f;   // the reference's height left last frame, without the floor's shift
    float    g_mapBase    = 0.0f;   // the head's height (floor-free) the reference maps to the game's camera with no lift
    float    g_seatAnchor = 0.0f;   // the seated head's height the seated view is made from
    float    g_seatBase   = 0.0f;   // the seated head's height learned (the switch's baseline)
    float    g_standLevel = 0.0f;
    bool     g_standKnown = false;
    float    g_riseFor = 0.0f, g_sitFor = 0.0f, g_lowFor = 0.0f, g_tallFor = 0.0f;
    double   g_riseSum = 0.0, g_tallSum = 0.0;
    uint32_t g_riseN = 0, g_tallN = 0, g_switches = 0;
    float    g_lastHead = 0.0f;
    bool     g_lastDetect = false;

    std::chrono::steady_clock::time_point g_lastAt, g_statsAt;
    bool g_clock = false;

    const char* postureName(Posture p) {
      return p == Posture::Standing ? "standing" : "seated";
    }

    const char* modeName(uint32_t mode) {
      return mode == 1 ? "seated" : mode == 2 ? "standing" : "auto";
    }

    void clearTimers() {
      g_riseFor = g_sitFor = g_lowFor = g_tallFor = 0.0f;
      g_riseSum = g_tallSum = 0.0;
      g_riseN = g_tallN = 0;
    }

    float targetOf(Posture p) {
      float lift = p == Posture::Standing ? g_standLevel - g_mapBase : g_seatAnchor - g_mapBase;
      return std::clamp(lift, -MaxLift, MaxLift);
    }

    void toStanding(float head, float heldFor, const char* why) {
      g_posture = Posture::Standing;
      g_switches++;
      clearTimers();
      g_target = targetOf(g_posture);
      Logger::info(str::format("VR: Body: seated -> standing", why, ": the real head ", (head - g_seatBase) * 100.0f,
        " cm over the seated baseline (", g_seatBase, " m) for ", heldFor, " s; the view held at the character's standing eyes "
        "(the game's camera, as seated): the reference raised ", g_target * 100.0f, " cm (his standing head ", g_standLevel,
        " m) over ~0.5 s (d3d9.vrSeatedStandAuto)"));
    }

    void toSeated(float head, float heldFor, const char* why) {
      float was = g_target;
      g_posture = Posture::Seated;
      g_switches++;
      clearTimers();
      g_target = targetOf(g_posture);
      Logger::info(str::format("VR: Body: standing -> seated", why, ": the real head ", (head - g_seatBase) * 100.0f,
        " cm from the seated baseline (", g_seatBase, " m) for ", heldFor, " s; the seated view back: the reference ",
        (was - g_target) * 100.0f, " cm lower again (lift ", g_target * 100.0f, " cm) over ~0.5 s (d3d9.vrSeatedStandAuto)"));
    }

    void statsLine(float head) {
      auto now = std::chrono::steady_clock::now();
      float win = std::chrono::duration<float>(now - g_statsAt).count();

      if (win < 5.0f)
        return;

      g_statsAt = now;

      if (!vrStatsOn())
        return;

      Logger::info(str::format("VR: Stats posture: win=", win, " posture=", postureName(g_posture), " mode=", modeName(g_mode.load()),
        " auto=", g_auto ? 1 : 0, " detecting=", g_lastDetect ? 1 : 0, " head_m=", head, " seated_base_m=", g_seatBase,
        " standing_m=", g_standKnown ? str::format(g_standLevel) : std::string("-"), " lift_cm=", g_applied * 100.0f,
        " target_cm=", g_target * 100.0f, " switches=", g_switches));
    }

  }


  void vrSetSeatedStandAuto(bool on, float riseCm) {
    g_auto = on;
    g_rise = std::clamp(riseCm, 10.0f, 60.0f) / 100.0f;
    Logger::info(str::format("VR: Body: seated <-> standing ", on ? "ON" : "OFF", " (d3d9.vrSeatedStandAuto; no calibration in use, on foot): "
      "the real head ", g_rise * 100.0f, " cm (d3d9.vrSeatedStandRiseCm) over the seated baseline for ", HoldS, " s = standing, the view held at the "
      "character's standing eyes; within ", SitBand * 100.0f, " cm of the seated baseline for ", SitS, " s (or under it for ", LowS,
      " s) = seated again; eased over ~0.5 s; VR menu Corpo > 'Jogar: sentado / em p\xC3\xA9'"));
  }


  bool vrSeatedStandAuto() {
    return g_auto;
  }


  void vrSeatedStandSetMode(uint32_t mode, const char* from) {
    mode = std::min(mode, 2u);

    if (g_mode.exchange(mode) != mode)
      Logger::info(str::format("VR: Body: playing ", modeName(mode), " (", from ? from : "?", ")",
        mode == 0 ? ": seated or standing found from the head" : mode == 1 ? ": the view from the head as recentred (as before 06/12)"
        : ": the view held at the character's standing eyes, never the seated one"));
  }


  uint32_t vrSeatedStandMode() {
    return g_mode.load();
  }


  float vrSeatedStandFrame(bool calibrated, bool canDetect, float headY, float floorShift, float referenceY, float viewHeight) {
    auto now = std::chrono::steady_clock::now();

    if (!g_clock) {
      g_clock   = true;
      g_lastAt  = now;
      g_statsAt = now;
    }

    float dt = std::clamp(std::chrono::duration<float>(now - g_lastAt).count(), 0.0f, 0.25f);
    g_lastAt = now;

    float head    = headY - floorShift;
    float refFree = referenceY - floorShift;

    // A calibration in use anchors the reference to its eyes every frame (or one is being taken): ours is not in it
    if (calibrated) {
      g_started    = false;
      g_applied    = 0.0f;
      g_target     = 0.0f;
      g_posture    = Posture::Seated;
      g_lastDetect = false;
      clearTimers();
      return referenceY;
    }

    // The reference taken again elsewhere (the start, a recentre, a jump of the head, the calibration no longer in use): the
    // lift is not in it any more; the floor's shift moves the reference and the floor together (refFree unchanged)
    bool retaken = !g_started || std::abs(refFree - g_refFree) > 0.001f;

    if (retaken) {
      float mapBase = refFree + viewHeight;

      if (g_started) {
        bool standingNow = g_posture == Posture::Standing && head > g_seatBase + 0.75f * g_rise;
        Logger::info(str::format("VR: Body: seated / standing: the reference taken again (", (refFree - g_refFree) * 100.0f,
          " cm), the head ", head, " m, ", standingNow ? "still standing: the seated baseline kept" : "seated: the baseline from it",
          " (lift ", g_applied * 100.0f, " cm dropped)"));

        if (standingNow) {
          g_standLevel = head;
          g_standKnown = true;
        } else {
          g_posture    = Posture::Seated;
          g_seatAnchor = mapBase;
          g_seatBase   = mapBase;
        }
      } else {
        g_posture    = Posture::Seated;
        g_seatAnchor = mapBase;
        g_seatBase   = mapBase;
        Logger::info(str::format("VR: Body: seated / standing: the view's reference taken from the head at ", head,
          " m (the seated baseline), mode ", modeName(g_mode.load()), g_auto ? "" : " (d3d9.vrSeatedStandAuto off: as before)"));
      }

      g_mapBase = mapBase;
      g_applied = 0.0f;
      g_started = true;
      clearTimers();
      g_target  = targetOf(g_posture);
    }

    float baseRef = refFree - g_applied;   // the reference without our lift (floor-free)
    uint32_t mode = g_mode.load();
    g_lastDetect  = canDetect && g_auto;

    if (!g_auto) {
      g_posture = Posture::Seated;
      clearTimers();
      g_target  = 0.0f;
    } else if (canDetect) {
      g_lastHead = head;

      if (mode != g_modeSeen) {
        g_modeSeen = mode;

        if (mode == 2 && !g_standKnown) {
          g_standLevel = std::max(head, g_seatBase);
          g_standKnown = true;
        }
      }

      if (mode == 1 && g_posture != Posture::Seated)
        toSeated(head, 0.0f, " (the VR menu: Sentado)");
      else if (mode == 2 && g_posture != Posture::Standing)
        toStanding(head, 0.0f, " (the VR menu: Em p\xC3\xA9)");

      if (g_posture == Posture::Seated) {
        // The seated baseline learned slowly while near it (not while stretching up or leaning down)
        if (std::abs(head - g_seatBase) < SitBand)
          g_seatBase += (head - g_seatBase) * std::min(dt / LearnS, 1.0f);

        if (mode == 0 && head > g_seatBase + g_rise) {
          g_riseFor += dt;
          g_riseSum += head;
          g_riseN++;
        } else {
          g_riseFor = 0.0f;
          g_riseSum = 0.0;
          g_riseN   = 0;
        }

        if (g_riseFor >= HoldS && g_riseN) {
          float held = g_riseFor;
          g_standLevel = std::max(float(g_riseSum / double(g_riseN)), g_seatBase + g_rise);
          g_standKnown = true;
          toStanding(head, held, "");
        }
      } else {
        // Standing taller than at the switch (it was measured while rising): taken again, never lowered (a crouch)
        if (head > g_standLevel + TallM) {
          g_tallFor += dt;
          g_tallSum += head;
          g_tallN++;
        } else {
          g_tallFor = 0.0f;
          g_tallSum = 0.0;
          g_tallN   = 0;
        }

        if (g_tallFor >= TallS && g_tallN) {
          float was = g_standLevel;
          g_standLevel = float(g_tallSum / double(g_tallN));
          g_tallFor = 0.0f;
          g_tallSum = 0.0;
          g_tallN   = 0;
          g_target  = targetOf(g_posture);
          Logger::info(str::format("VR: Body: standing taller than measured: his standing head ", was, " -> ", g_standLevel,
            " m held ", TallS, " s; the reference ", g_target * 100.0f, " cm over the seated one"));
        }

        if (mode == 0) {
          g_sitFor = std::abs(head - g_seatBase) <= SitBand ? g_sitFor + dt : 0.0f;
          g_lowFor = head < g_seatBase + SitBand ? g_lowFor + dt : 0.0f;

          if (g_sitFor >= SitS)
            toSeated(head, g_sitFor, "");
          else if (g_lowFor >= LowS)
            toSeated(head, g_lowFor, " (under the seated height a long time)");
        }
      }

      g_target = targetOf(g_posture);
    }
    // else: in a vehicle, a menu, lying, not tracked: the posture and the lift held as they are

    float a = 1.0f - std::exp(-dt / EaseS);
    g_applied += (g_target - g_applied) * a;

    if (std::abs(g_target - g_applied) < 0.002f)
      g_applied = g_target;

    float out = baseRef + g_applied;
    g_refFree = out;
    statsLine(canDetect ? head : g_lastHead);
    return out + floorShift;
  }

}
