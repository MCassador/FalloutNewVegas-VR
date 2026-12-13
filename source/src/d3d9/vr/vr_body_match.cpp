#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_stats.h"   // 06/12 round 12 (perf-0512)
#include "vr_body_match.h"
#include "vr_options_menu.h"
#include "vr_game_memory.h"
#include "vr_math.h"

namespace dxvk {

  // 18/11: vr_holsters8.h (declared here to keep this file's includes)
  void vrHolsters8RequestBodyExport(const char* why, uint32_t delayMs);

  namespace {

    VrBodyMatch      g_match;
    std::atomic<bool> g_calibrationRequested = { false };
    std::atomic<int>  g_movieDepth = { 0 };

    // 28/10: the new game's intro (PlayBink "FNVIntro.bik" 1 1 0 1) and the startup's movies, both through this
    constexpr uintptr_t PlayMovie          = 0x00EC2320;
    constexpr uintptr_t PlayBinkMovieSite  = 0x005D16D4;
    constexpr uintptr_t StartupMovieSite   = 0x0093CC4E;

    using PlayMovieFn = bool (__thiscall*)(void* player, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
      uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8);

    bool __fastcall playMovieWatched(void* player, void* unused, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
        uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8) {
      const char* path = reinterpret_cast<const char*>(uintptr_t(a0));
      Logger::info(str::format("VR: The game plays the movie '", path ? path : "", "'"));
      g_movieDepth++;
      bool result = reinterpret_cast<PlayMovieFn>(PlayMovie)(player, a0, a1, a2, a3, a4, a5, a6, a7, a8);
      g_movieDepth--;
      return result;
    }

    // A standing person's eyes are this share of the height, and the hands' grips this share of it apart with the
    // arms out
    constexpr float EyesOfHeight  = 0.936f;
    constexpr float SpanOfHeight  = 0.87f;

    // 28/10 (the log: the eyes 1.12 m, the arms out 1.70 m apart): eyes lower than this share of the span are a
    // seated player's, or the runtime's floor is wrong
    constexpr float EyesOfSpanMin = 0.72f;
    constexpr float MinStandingEyes = 1.45f;

    bool usable(const VrBodyMatch& match) {
      // 18/11: standing eyes under 1.45 m are a seated take saved as a standing one (the log: 1.21 and 1.27 m, the body scaled 10 % up, the view anchored there): not used
      return match.calibrated && !match.seated && match.eyeHeight >= MinStandingEyes
        && (match.span < 0.5f || match.eyeHeight >= EyesOfSpanMin * match.span);
    }

    // Each pose held this still for this long (s)
    constexpr float HoldFor       = 1.5f;
    constexpr float HeadStill     = 0.03f;
    constexpr float HandStill     = 0.05f;
    constexpr float DoneShownFor  = 5.0f;

    constexpr char StandingText[] = "Calibra\xE7\xE3o 1 de 2: fique em p\xE9, reto, olhando para frente, com os bra\xE7os "
      "para baixo. Fique parado at\xE9 o anel encher.";
    constexpr char ArmsText[]     = "Calibra\xE7\xE3o 2 de 2: abra os bra\xE7os para os lados, bem retos, na altura dos "
      "ombros. Fique parado at\xE9 o anel encher.";
    constexpr char NoHandsText[]  = "Calibra\xE7\xE3o: ligue os dois controles e deixe o \xF3""culos ver a sua cabe\xE7""a.";

    std::string metres(float value) {
      char text[32];
      std::snprintf(text, sizeof(text), "%.2f", value);
      std::string result = text;
      std::replace(result.begin(), result.end(), '.', ',');
      return result;
    }

    float horizontal(const VrVector3& a, const VrVector3& b) {
      float x = a.x - b.x;
      float z = a.z - b.z;
      return std::sqrt(x * x + z * z);
    }

  }


  void vrSetBodyMatch(const VrBodyMatch& match) {
    bool changed = match.calibrated != g_match.calibrated || match.seated != g_match.seated
      || match.eyeHeight != g_match.eyeHeight || match.span != g_match.span
      || match.aimPitch != g_match.aimPitch || match.worldSize != g_match.worldSize;
    g_match = match;

    // 06/12: braces (since the stats line above the warning it was printed at every call, 22 times in the 061341 log)
    if (changed && match.calibrated && !match.seated && !usable(match)) {
      vrStatsEvent("body_calibration", str::format("result=ignored why=eyes_low_for_the_arms eyes_m=", match.eyeHeight));   // 06/12 round 12 (perf-0512)
      Logger::warn(str::format("VR: Body: the calibration's eyes ", match.eyeHeight, " m are low for the arms out ",
        match.span, " m apart (seated, or the runtime's floor wrong): not used"));
    }

    if (changed) {
      Logger::info(str::format("VR: Body: ", match.calibrated ? "calibrated" : "not calibrated",
        match.seated ? ", seated (the recentre's height)" : "", ", the eyes ", match.eyeHeight, " m, the arms out ",
        match.span, " m apart, the world ", match.worldSize, " (scale ", vrBodyMatchScale(), ", reach ",
        vrBodyMatchReach(), "), the guns' hand turned up ", match.aimPitch, " degrees"));

      // 18/11: the holster editor's copy of the body (fnvvr\holsters8-body.json) again once the body has its new size (vr_holsters8.cpp)
      if (match.calibrated)
        vrHolsters8RequestBodyExport("a calibration", 4000);
    }
  }


  const VrBodyMatch& vrBodyMatch() {
    return g_match;
  }


  float vrBodyMatchScale() {
    float scale = g_match.worldSize > 0.5f ? g_match.worldSize : 1.0f;

    if (usable(g_match))
      scale *= std::clamp(VrCharacterEyes / g_match.eyeHeight, 0.92f, 1.10f);

    return scale;
  }


  namespace {
    float g_floorShift = 0.0f;
  }


  float vrBodyFloorShift() {
    return g_floorShift;
  }


  void vrBodyAddFloorShift(float metres) {
    g_floorShift += metres;
  }


  float vrBodyMatchReach() {
    if (!usable(g_match) || g_match.span < 0.5f)
      return 1.0f;

    float height = g_match.eyeHeight / EyesOfHeight;
    return std::clamp(SpanOfHeight * height / g_match.span, 0.92f, 1.08f);
  }


  void vrRequestCalibration() {
    g_calibrationRequested = true;
  }


  bool vrTakeCalibrationRequest() {
    return g_calibrationRequested.exchange(false);
  }


  bool vrBodyMatched() {
    return usable(g_match);
  }


  namespace {
    float     g_measuredSpan = 0.0f;
    float     g_armsHeld     = 0.0f;
    double    g_armsSum      = 0.0;
    uint32_t  g_armsSamples  = 0;
    VrVector3 g_armsLast[2]  = { };

    // Held this still for this long (s); a span within these (m)
    constexpr float ArmsHoldFor  = 0.6f;
    constexpr float ArmsSpanLow  = 1.2f;
    constexpr float ArmsSpanHigh = 2.2f;
  }


  float vrSeatedBelow();


  void vrMeasureArms(const VrInputState& input, float dt) {
    const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
    bool posed = input.isHeadTracked && left.isActive && right.isActive;

    if (posed) {
      VrVector3 head = input.headPose.position;
      VrVector3 l = left.gripPose.position, r = right.gripPose.position;

      // As the calibration's arms out: far apart, level, at the shoulders' height under the head
      posed = horizontal(l, r) > 0.9f && std::abs(l.y - r.y) < 0.15f
        && l.y > head.y - 0.6f && l.y < head.y + 0.05f && r.y > head.y - 0.6f && r.y < head.y + 0.05f;

      if (posed && g_armsHeld > 0.0f)
        posed = vrLength(l - g_armsLast[0]) < HandStill && vrLength(r - g_armsLast[1]) < HandStill;

      if (posed) {
        if (g_armsHeld == 0.0f) {
          g_armsLast[0] = l;
          g_armsLast[1] = r;
        }

        g_armsHeld += std::max(dt, 0.001f);
        g_armsSum  += vrLength(l - r);
        g_armsSamples++;
      }
    }

    if (!posed) {
      g_armsHeld    = 0.0f;
      g_armsSum     = 0.0;
      g_armsSamples = 0;
      return;
    }

    if (g_armsHeld < ArmsHoldFor)
      return;

    float span = float(g_armsSum / double(std::max(g_armsSamples, 1u)));
    g_armsHeld    = 0.0f;
    g_armsSum     = 0.0;
    g_armsSamples = 0;

    if (span < ArmsSpanLow || span > ArmsSpanHigh || span < g_measuredSpan + 0.02f)
      return;

    g_measuredSpan = span;
    Logger::info(str::format("VR: Body: the arms out measured ", span, " m apart while playing (the drawn arm ",
      span * (1.0f - VrSpanShoulders) * 0.5f - VrGripPastWrist, " m from the shoulder to the wrist)"));
  }


  float vrSeatedBelow() {
    float span = vrArmSpan();

    if (span >= ArmsSpanLow)
      return EyesOfSpanMin * span;

    if (usable(g_match))
      return 0.8f * g_match.eyeHeight;

    return 1.30f;
  }


  namespace {
    bool g_postureStandGuard = true;
  }


  void vrSetPostureStandGuard(bool on) {
    g_postureStandGuard = on;
  }


  float vrStandUpAbove() {
    // 29/11 (user, seated, profile 3: "camera torta, tudo fodido"; log ff40-corpo 8344-8350): his seated calibration read the eyes
    // 1.25 m over the floor, the stand-up line was the flat 1.30 m (a seated profile has no usable span or standing eyes there), the
    // head sat at 1.304 m for 3 s and the posture went 'standing': the profile's standing eyes 1.667 m anchored the view, the eyes
    // fell to 132 cm against the game camera's 168 (168 + 130.5 - 166.7) and the body crouched 0.37-0.70 m, bent 14-25 degrees.
    // A seated player stands up when the head is near his standing eyes, not 5 cm over his seated ones
    float below = vrSeatedBelow();

    if (!g_postureStandGuard)
      return below;

    float above = g_match.calibrated && g_match.eyeHeight >= MinStandingEyes ? g_match.eyeHeight - 0.20f : below + 0.10f;
    return std::max(below, above);
  }


  float vrArmSpan() {
    if (g_match.calibrated && !g_match.seated && g_match.span >= ArmsSpanLow && g_match.span <= ArmsSpanHigh)
      return std::max(g_match.span, g_measuredSpan);

    return g_measuredSpan;
  }


  bool vrMoviePlaying() {
    return g_movieDepth > 0;
  }


  bool vrInstallMovieWatch() {
    bool intro   = VrGameMemory::redirectCall(PlayBinkMovieSite, PlayMovie, reinterpret_cast<const void*>(&playMovieWatched));
    bool startup = VrGameMemory::redirectCall(StartupMovieSite, PlayMovie, reinterpret_cast<const void*>(&playMovieWatched));

    if (intro)
      Logger::info("VR: The game's movies are watched (the intro is skipped holding the right grip for 6 s)");
    else
      Logger::warn("VR: PlayBink's movie call is not where it was found, the intro cannot be skipped with the grip");

    return intro || startup;
  }


  void VrCalibration::start() {
    m_step  = Step::Standing;
    m_shown = 0.0f;
    m_message.clear();
    m_lowEyes     = 0.0f;
    m_forceSeated = false;
    restartHold();
    Logger::info("VR: Calibration started: standing");
  }


  void VrCalibration::restartHold() {
    m_held    = 0.0f;
    m_samples = 0;
    m_sums[0] = m_sums[1] = m_sums[2] = 0.0;
  }


  bool VrCalibration::update(const VrInputState& input, float dt, std::string& text, float& progress,
      Result& result, bool& finished) {
    finished = false;
    progress = -1.0f;

    if (m_step == Step::Off)
      return false;

    if (m_step == Step::Done) {
      m_shown += dt;
      text = m_message;

      if (m_shown > DoneShownFor)
        m_step = Step::Off;

      return m_step != Step::Off;
    }

    const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
    const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];

    if (!input.isHeadTracked || !left.isActive || !right.isActive) {
      restartHold();
      text = vrMenuWords(NoHandsText);
      return true;
    }

    VrVector3 head = input.headPose.position;
    VrVector3 l = left.gripPose.position;
    VrVector3 r = right.gripPose.position;
    bool posed = false;

    if (m_step == Step::Standing) {
      VrVector3 forward = vrRotate(input.headPose.orientation, { 0.0f, 0.0f, -1.0f });
      posed = l.y < head.y - 0.4f && r.y < head.y - 0.4f && std::abs(forward.y) < 0.35f;
      text  = m_message.empty() ? vrMenuWords(StandingText) : m_message + " " + vrMenuWords(StandingText);
    } else {
      float eyes = m_result.eyeHeight;
      posed = horizontal(l, r) > 0.9f && std::abs(l.y - r.y) < 0.15f
        && l.y > eyes - 0.6f && l.y < eyes + 0.05f && r.y > eyes - 0.6f && r.y < eyes + 0.05f;
      text  = vrMenuWords(ArmsText);
    }

    // Still since the hold began
    if (posed && m_held > 0.0f) {
      posed = vrLength(head - m_last[0]) < HeadStill
        && vrLength(l - m_last[1]) < HandStill && vrLength(r - m_last[2]) < HandStill;
    }

    if (!posed) {
      restartHold();
      progress = 0.0f;
      return true;
    }

    if (m_held == 0.0f) {
      m_last[0] = head;
      m_last[1] = l;
      m_last[2] = r;
    }

    m_held += std::max(dt, 0.001f);
    m_samples++;

    // 07/11: measured from the first floor, the runtime's floor moving kept out
    if (m_step == Step::Standing) {
      m_sums[0] += head.y - vrBodyFloorShift();
    } else {
      m_sums[0] += vrLength(l - r);
      m_sums[1] += 0.5 * (l.y + r.y) - vrBodyFloorShift();
    }

    progress = std::min(m_held / HoldFor, 1.0f);

    if (m_held < HoldFor)
      return true;

    float n = float(std::max(m_samples, 1u));

    if (m_step == Step::Standing) {
      float eyes = float(m_sums[0] / n);

      // The runtime's floor wrong (or not standing)
      // 07/11 (the log: the eyes read 1.95 m with the head at 1.56 m minutes before: the runtime's floor 40 cm off;
      // the world shrunk, the arms thin): over 1.90 m is the floor wrong
      if (eyes < 1.0f || eyes > 1.9f) {
        Logger::warn(str::format("VR: Calibration: the eyes ", eyes, " m over the runtime's floor, taken again"));
        m_message = "Os olhos deram " + metres(eyes) + " m do ch\xE3o: confira o ch\xE3o do Virtual Desktop ou do "
          "SteamVR.";
        restartHold();
        return true;
      }

      // 18/11 (user, bracos-fora log: a "standing" calibration taken seated stored the eyes at 1.21 and 1.27 m, the body scaled up 10 % and the view anchored at that height): under 1.45 m it is asked
      // again, standing; the same low height twice (within 5 cm) is taken as meant, and then it is a SEATED calibration (the arms kept, the eyes not stored over the player's standing ones)
      if (eyes < 1.45f) {
        if (m_lowEyes > 0.0f && std::abs(eyes - m_lowEyes) < 0.05f) {
          Logger::warn(str::format("VR: Calibration: the eyes ", eyes, " m over the floor twice running: taken as a seated calibration (the standing eyes are not stored)"));
          m_forceSeated = true;
        } else {
          m_lowEyes = eyes;
          Logger::warn(str::format("VR: Calibration: the eyes ", eyes, " m over the floor: seated? asked again standing (the same again confirms a seated one)"));
          m_message = "A calibra\xE7\xE3o parece sentada (olhos a " + metres(eyes) + " m): refa\xE7""a em p\xE9. Se for isso mesmo, segure de novo para confirmar.";
          restartHold();
          return true;
        }
      }

      m_lowEyes = 0.0f;
      m_result.eyeHeight = eyes;
      m_message.clear();
      m_step = Step::Arms;
      restartHold();
      Logger::info(str::format("VR: Calibration: the eyes ", eyes, " m over the floor; the arms out next"));
      return true;
    }

    m_result.span           = float(m_sums[0] / n);
    m_result.shoulderHeight = float(m_sums[1] / n);

    // Seated (or the floor wrong): 29/10 (user: "it should find by itself whether I am seated"): kept seated, its
    // arms measured, the game played seated
    if (m_forceSeated || m_result.eyeHeight < EyesOfSpanMin * m_result.span) {
      vrStatsEvent("body_calibration", str::format("result=seated eyes_m=", m_result.eyeHeight));   // 06/12 round 12 (perf-0512)
      Logger::info(str::format("VR: Calibration seated: the eyes ", m_result.eyeHeight, " m over the floor with the arms out ",
        m_result.span, " m apart: the arms kept, played seated"));
      m_result.seated = true;
      result   = m_result;
      finished = true;
      m_message = "Sentado: bra\xE7os abertos " + metres(m_result.span) + " m salvos, jogo no modo sentado. Em p\xE9, "
        "o modo muda sozinho.";
      m_step  = Step::Done;
      m_shown = 0.0f;
      text    = m_message;
      return true;
    }

    m_result.seated = false;
    result   = m_result;
    finished = true;

    m_message = "Pronto! Olhos a " + metres(m_result.eyeHeight) + " m do ch\xE3o, bra\xE7os abertos "
      + metres(m_result.span) + " m. Salvo no jogador escolhido.";
    m_step  = Step::Done;
    m_shown = 0.0f;
    text    = m_message;
    vrStatsEvent("body_calibration", str::format("result=done eyes_m=", m_result.eyeHeight));   // 06/12 round 12 (perf-0512)
    Logger::info(str::format("VR: Calibration done: the eyes ", m_result.eyeHeight, " m, the hands out ",
      m_result.span, " m apart at ", m_result.shoulderHeight, " m"));
    return true;
  }


  VrNotice::VrNotice(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_panel(painter, backend, VrPanelId::Notice), m_list(1024, 288), m_images(images) { }


  void VrNotice::show(const VrPose& head, const std::string& text, float progress) {
    if (m_failed)
      return;

    int32_t step = progress < 0.0f ? -1 : int32_t(std::lround(std::clamp(progress, 0.0f, 1.0f) * 48.0f));

    if (step != m_step || text != m_text) {
      float width  = float(m_list.width());
      float height = float(m_list.height());
      constexpr float Pi = 3.14159265f;

      m_list.clear();
      m_list.fillRoundedRect(0.0f, 0.0f, width, height, 0.12f * height, VrColour { 0.0f, 0.0f, 0.0f, 0.78f });

      VrColour colour = VrGameImages::hudColour();
      float textLeft = 0.04f * width;

      if (step >= 0) {
        float cx = 0.13f * width;
        float cy = 0.5f * height;
        float outer = 0.36f * height;
        float inner = 0.27f * height;
        m_list.fillSector(cx, cy, inner, outer, 0.0f, 2.0f * Pi, colour.faded(0.25f));

        if (step > 0)
          m_list.fillSector(cx, cy, inner, outer, 0.0f, 2.0f * Pi * float(step) / 48.0f, colour);

        textLeft = 0.26f * width;
      }

      if (const VrPaintFont* font = m_images.font()) {
        float right = 0.97f * width;
        m_list.drawTextBlock(*font, text, 0.5f * (textLeft + right), 0.5f * height, right - textLeft,
          1.6f, 1.0f, 5, colour);
      }

      if (!m_panel.paint(m_list)) {
        Logger::err("VR: Failed to draw the notice in front of the head, it is not shown");
        m_failed = true;
        hide();
        return;
      }

      m_step = step;
      m_text = text;
    }

    // In front of the eyes, a little below them
    VrPose pose = vrComputePanelPose(head, 0.95f);
    pose.position.y -= 0.12f;
    m_panel.show(pose, 0.8f);
  }


  void VrNotice::hide() {
    m_panel.hide();
  }

}
