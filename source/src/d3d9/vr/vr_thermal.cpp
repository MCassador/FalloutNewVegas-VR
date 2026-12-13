#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

#include "vr_thermal.h"
#include "vr_fsr.h"
#include "vr_math.h"
#include "vr_thermal_heat.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  // 04/12 (user: "bring New Vegas Drivables' thermal vision to our Vertibird"). The mod's own (proved from its files, fnv-re\tmp-drivables):
  // its flight shell's view, toggled by its Ready key (INI 'iKeyThermal=23', the tap cycling white hot / black hot / off), drawn by its
  // DLL's PostFx::PaintThermal with shaders\NewVegasDrivables\Thermal.fx (D3DXCreateEffectFromFileA) on the finished frame, the warm bodies
  // from the game's V.A.T.S. highlight target (PostFx::CaptureHeat, 'HeatTex'). Here: the same palette on both eyes in FSR 1's last pass, by
  // the picture's brightness only (no heat mask yet)
  namespace {
    bool     g_enabled = true;      // d3d9.vrVertibirdThermal
    uint32_t g_mode = 0;            // 0 off, 1 white hot, 2 black hot, 3 (05/12) green marks
    bool     g_xWas = false, g_yWas = false;
    bool     g_xChord = false;      // Y came while this X was held: its release is not the menu
    float    g_xHeld = 0.0f;
    bool     g_yTaken = false;      // this Y press is the chord's until let go
    bool     g_menuTap = false;
    float    g_seconds = 0.0f;
    float    g_saidIn = 0.0f;
    uint64_t g_drawnSaid = 0;
    uint64_t g_heatSaid = 0;
    bool     g_warnedNoFsr = false;

    // the frame's seconds, by the clock (called before the renderer has its frame time)
    float frameSeconds() {
      static auto was = std::chrono::steady_clock::now();
      auto now = std::chrono::steady_clock::now();
      float dt = std::chrono::duration<float>(now - was).count();
      was = now;
      return std::clamp(dt, 0.0f, 0.1f);
    }

    float g_frameDt = 0.0f;

    const char* modeName(uint32_t mode) {
      return mode == 1 ? "WHITE HOT" : mode == 2 ? "BLACK HOT" : mode == 3 ? "GREEN MARKS (night vision: the picture grey, the warm bodies and vehicles in the HUD's green)" : "off";
    }

    // 05/12 (MODWVR add-on night-vision): the night vision's state
    bool     g_nvAvailable = true;     // d3d9.vrNightVision
    bool     g_nvGesture = true;       // d3d9.vrNightVisionGesture
    bool     g_nvLightGesture = true;  // d3d9.vrNightVisionLightGesture
    bool     g_nvOn = false;           // off at the start; the gesture or the VR menu turn it on
    uint32_t g_nvMode = 0;             // 0 green marks, 1 white hot, 2 black hot
    float    g_nvSaidIn = 0.0f;
    uint64_t g_nvDrawnSaid = 0, g_nvHeatSaid = 0;
    uint32_t g_nvEmpty = 0;            // 5 s windows on with no eye drawn by FSR 1's pass

    // the add-on's gesture (its Gesture.h, GPL-3): a press counts only after a release seen with the hand tracked; the press taken until let go
    unsigned g_gDown = 3, g_gCaptured = 0;
    uint32_t g_gLogs = 0;

    // the view the night vision asks of FSR 1's pass: 3 green marks, 1 white hot, 2 black hot
    uint32_t nvView() {
      return g_nvMode == 1 ? 1u : g_nvMode == 2 ? 2u : 3u;
    }

    const char* nvModeName() {
      return g_nvMode == 1 ? "white hot" : g_nvMode == 2 ? "black hot" : "green marks (the picture grey, people, creatures, vehicles and fires in the HUD's green)";
    }

    // MODWVR add-on night-vision's nearTemple (Gesture.h): the grip's origin, in the head's frame (metres; x right, y up, z back), within 13 cm
    // of a point 16.5 cm to that side, 4 cm under and 6.5 cm ahead of the head's centre
    bool nearTemple(const VrPose& head, const VrPose& hand, int side, float* away) {
      VrVector3 local = vrTransformPoint(vrInverse(head), hand.position);
      float x = local.x - (side ? 0.165f : -0.165f);
      float y = local.y + 0.04f;
      float z = local.z + 0.065f;
      float d = std::sqrt(x * x + y * y + z * z);

      if (away)
        *away = d;

      return d <= 0.13f;
    }
  }


  void vrThermalConfigure(bool enabled) {
    g_enabled = enabled;
    Logger::info(enabled ? "VR: Thermal: d3d9.vrVertibirdThermal on: in our Vertibird X held + Y cycles the thermal view (white hot, black hot, green marks, off); "
                           "X alone is the XRE's menu on its release"
                         : "VR: Thermal: d3d9.vrVertibirdThermal off: no thermal view, X is the XRE's menu as it is pressed (as before 04/12)");
  }


  bool vrThermalEnabled() {
    return g_enabled;
  }


  bool vrThermalInput(bool x, bool y, bool active) {
    float dt = g_frameDt = frameSeconds();
    // a tap lives one frame: set here, taken by the same frame's Vertibird controls (in the seat); never kept for later
    g_menuTap = false;

    if (!g_enabled || !active) {
      g_xWas = x;
      g_yWas = y;
      g_xChord = false;
      g_xHeld = 0.0f;
      g_menuTap = false;
      // a Y already taken stays taken until let go (no Wait tap from its release)
      g_yTaken = g_yTaken && y;
      return g_yTaken;
    }

    if (x)
      g_xHeld = g_xWas ? g_xHeld + dt : 0.0f;

    // Y pressed (its first frame) while X is held: the chord. Y is taken from its first frame, so the pause / Wait filter never sees it
    if (y && !g_yWas && x) {
      g_xChord = true;
      g_yTaken = true;
      // 05/12 (user: "the mod's NIGHT VISION that marks NPCs or cars in GREEN"): a 4th step, the look the mod's thermal view has in the
      // user's game (its Thermal.fx not made: 'post pass palette fallback'; vr_thermal_heat.h)
      g_mode = (g_mode + 1) % 4;
      g_drawnSaid = vrFsrThermalDrawn();
      g_heatSaid = vrFsrThermalHeatDrawn();
      g_saidIn = 5.0f;
      Logger::info(str::format("VR: Thermal: X held + Y: the thermal view ", modeName(g_mode), " (X held ", g_xHeld, " s)"));
    }

    // X let go: a clean tap is the XRE's menu
    if (!x && g_xWas) {
      if (!g_xChord && g_xHeld < 0.5f) {
        g_menuTap = true;
        Logger::info(str::format("VR: Thermal: X tapped (", g_xHeld, " s, no Y): a menu tap (in the pilot's seat the XRE's menu key is pulsed)"));
      } else if (!g_xChord) {
        Logger::info(str::format("VR: Thermal: X held ", g_xHeld, " s and let go with no Y: nothing (the menu is a tap under 0.5 s)"));
      }

      g_xChord = false;
      g_xHeld = 0.0f;
    }

    g_yTaken = g_yTaken && y;
    g_xWas = x;
    g_yWas = y;
    return g_yTaken;
  }


  void vrThermalFrame(bool active, bool draw, bool fsrActive) {
    float dt = g_frameDt;

    if (g_mode != 0 && (!g_enabled || !active)) {
      Logger::info(str::format("VR: Thermal: off (", g_enabled ? "out of our Vertibird" : "d3d9.vrVertibirdThermal off", ")"));
      g_mode = 0;
    }

    // 05/12 (MODWVR add-on night-vision): the night vision, where the Vertibird's own cycle is off (its cycle first, as before)
    bool night = g_mode == 0 && g_nvOn && g_nvAvailable;
    uint32_t view = g_mode != 0 ? g_mode : night ? nvView() : 0u;

    // 04/12 later (user: "people and creatures must glow"): the warm bodies' masks drawn in the eyes while the view is on and drawn
    vrThermalHeatFrame(view != 0 && draw);

    if (view == 0 || !draw)
      return;

    g_seconds += dt;
    vrFsrSetThermal(view, g_seconds);

    // 05/12: the night vision's line every 5 s while on: the eyes FSR 1's pass drew it on, the masks' cost (vrThermalHeatLog)
    if (night) {
      if (!fsrActive && !g_warnedNoFsr) {
        g_warnedNoFsr = true;
        Logger::warn("VR: Night vision: FSR 1's pass is not running (d3d9.vrFsr off or failed): the night vision has nowhere to be drawn");
      }

      g_nvSaidIn -= dt;

      if (g_nvSaidIn <= 0.0f) {
        g_nvSaidIn = 5.0f;
        uint64_t drawn = vrFsrThermalDrawn(), heat = vrFsrThermalHeatDrawn();
        uint64_t eyes = drawn - g_nvDrawnSaid;
        Logger::info(str::format("VR: Night vision: ON, ", nvModeName(), ": drawn on ", eyes, " eye pictures in the last 5 s, ", heat - g_nvHeatSaid,
          " of them with the marks (FSR 1's final pass ", fsrActive ? "running" : "NOT running", ")"));

        if (eyes == 0 && g_nvEmpty++ < 6)
          Logger::warn("VR: Night vision: ON but no eye was drawn by FSR 1's final pass in 5 s: the night vision is not seen (the upscaler is not FSR 1, or its pass failed)");

        g_nvDrawnSaid = drawn;
        g_nvHeatSaid = heat;
        vrThermalHeatLog();
      }

      return;
    }

    if (!fsrActive && !g_warnedNoFsr) {
      g_warnedNoFsr = true;
      Logger::warn("VR: Thermal: FSR 1's pass is not running (d3d9.vrFsr off or failed): the thermal view has nowhere to be drawn");
    }

    // every 5 s while on: the eyes it was drawn on since (two a frame when it works)
    g_saidIn -= dt;

    if (g_saidIn <= 0.0f) {
      g_saidIn = 5.0f;
      uint64_t drawn = vrFsrThermalDrawn(), heat = vrFsrThermalHeatDrawn();
      Logger::info(str::format("VR: Thermal: ", modeName(g_mode), ", drawn on ", drawn - g_drawnSaid, " eye pictures in the last 5 s, ",
        heat - g_heatSaid, " of them with the warm bodies (FSR 1 ", fsrActive ? "running" : "NOT running", ")"));
      g_drawnSaid = drawn;
      g_heatSaid = heat;
      vrThermalHeatLog();
    }
  }


  bool vrThermalTakeMenuTap() {
    bool tap = g_menuTap;
    g_menuTap = false;
    return tap;
  }


  uint32_t vrThermalMode() {
    return g_mode;
  }


  void vrNightVisionConfigure(bool available, bool gesture, bool lightGesture) {
    g_nvAvailable = available;
    g_nvGesture = gesture;
    g_nvLightGesture = lightGesture;
    Logger::info(str::format("VR: Night vision: ", available ? "available" : "OFF", " (d3d9.vrNightVision; off at the start, OUR view: green marks / white hot / black hot ",
      "by the VR menu); MODWVR add-on night-vision's gestures: the right hand beside the right temple + A switches it ", gesture ? "(on" : "(OFF",
      ", d3d9.vrNightVisionGesture), the left hand beside the left temple + X switches the Pip-Boy light ", lightGesture ? "(on" : "(OFF",
      ", d3d9.vrNightVisionLightGesture); also the VR menu (Y+B) > Visual > 'Visão noturna'"));
  }


  void vrNightVisionSetMode(uint32_t mode, const char* by) {
    mode = std::min(mode, 2u);

    if (mode != g_nvMode || !by)
      Logger::info(str::format("VR: Night vision: its picture ", mode == 1 ? "white hot" : mode == 2 ? "black hot" : "green marks", " (", by ? by : "the VR options at the start", ")"));

    g_nvMode = mode;
  }


  void vrNightVisionSet(bool on, const char* by) {
    if (on && !g_nvAvailable) {
      Logger::info(str::format("VR: Night vision: asked by ", by, " but d3d9.vrNightVision is off"));
      return;
    }

    if (on != g_nvOn) {
      g_nvOn = on;
      g_nvSaidIn = 5.0f;
      g_nvDrawnSaid = vrFsrThermalDrawn();
      g_nvHeatSaid = vrFsrThermalHeatDrawn();
      Logger::info(str::format("VR: Night vision: ", on ? "ON (" : "off (", by, on ? str::format("; ", nvModeName(), ")") : std::string(")")));
    }
  }


  bool vrNightVisionOn() {
    return g_nvOn && g_nvAvailable;
  }


  uint32_t vrNightVisionInput(bool playing, bool headOk, const VrPose& head, bool leftOk, const VrPose& left, bool rightOk, const VrPose& right,
      bool a, bool x) {
    // the add-on's eligible hands: the left (the light) always, the right (the night vision) when it is available
    unsigned eligible = !playing || !headOk ? 0u : ((g_nvLightGesture ? 1u : 0u) | (g_nvGesture && g_nvAvailable ? 2u : 0u));
    const bool pressed[2] = { x, a };
    const bool tracked[2] = { leftOk, rightOk };
    const VrPose* hands[2] = { &left, &right };
    uint32_t out = 0;

    for (int h = 0; h < 2; h++) {
      const unsigned bit = 1u << h;

      if (!pressed[h]) {
        g_gCaptured &= ~bit;

        if (tracked[h])
          g_gDown &= ~bit;
        else
          g_gDown |= bit;

        continue;
      }

      if (!(g_gDown & bit) && (eligible & bit)) {
        float away = 0.0f;
        bool temple = tracked[h] && nearTemple(head, *hands[h], h, &away);

        if (temple) {
          g_gCaptured |= bit;

          if (h == 0) {
            out |= 4u;
            Logger::info(str::format("VR: Night vision: the left hand at the left temple (", away * 100.0f, " cm from its spot) + X: the Pip-Boy light switched"));
          } else {
            vrNightVisionSet(!g_nvOn, str::format("the right hand at the right temple (", away * 100.0f, " cm from its spot) + A").c_str());
          }
        } else if (g_gLogs < 6 && tracked[h]) {
          // near misses: a press with the hand within 25 cm of the spot (the next test proves the place)
          g_gLogs += away < 0.25f ? 1u : 0u;

          if (away < 0.25f)
            Logger::info(str::format("VR: Night vision: ", h ? "A" : "X", " pressed with the hand ", away * 100.0f, " cm from the ", h ? "right" : "left",
              " temple's spot (13 cm needed): not the gesture, the press left to the game"));
        }
      }

      g_gDown |= bit;

      if (g_gCaptured & bit)
        out |= bit;
    }

    return out;
  }

}
