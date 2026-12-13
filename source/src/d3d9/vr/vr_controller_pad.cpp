#include <algorithm>
#include <cmath>
#include <string>
#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "vr_bullet_time.h"
#include "vr_aircraft.h"
#include "vr_controller_pad.h"
#include "vr_modwvr_move.h"   // 09/12 (andar0912)
#include "vr_virtual_gamepad.h"

namespace dxvk {

  namespace {
    // 07/11: until when the game's Ready is held (GetTickCount64)
    uint64_t g_readyUntil = 0;
  }

  namespace {

    // Piloting a Titan (set by the weapon hand), see vrSetPadPiloting
    bool g_padPiloting = false;

    // An execution is offered or under way, see vrSetPadActivateBlocked
    bool g_padActivateBlocked = false;
    bool g_padGripEdit = false;

    // Gamepad input codes of the game's bindings, see findings/input.md
    constexpr uint8_t InputLeftTrigger  = 0x10;
    constexpr uint8_t InputRightTrigger = 0x11;

    // Deflection of the navigation stick that presses a D-pad direction
    constexpr float NavigateThreshold = 0.5f;

    struct ActionControl {
      VrAction action;
      uint32_t control;
    };

    constexpr ActionControl GameControls[] = {
      { VrAction::Attack,   VrGameControl::Attack    },
      { VrAction::Activate, VrGameControl::Activate  },
      { VrAction::Jump,     VrGameControl::Jump      },
      { VrAction::Reload,   VrGameControl::ReadyItem },
      { VrAction::Sneak,    VrGameControl::Sneak     },
      { VrAction::Vats,     VrGameControl::Vats      },
      { VrAction::Grab,     VrGameControl::Grab      },
      { VrAction::Wait,     VrGameControl::SleepWait },
    };

    struct ActionButton {
      VrAction action;
      uint16_t button;
    };

    constexpr ActionButton MenuButtons[] = {
      { VrAction::MenuSelect,    VrGamepadButton::A             },
      { VrAction::MenuBack,      VrGamepadButton::B             },
      { VrAction::MenuAlternate, VrGamepadButton::X             },
      { VrAction::MenuOption,    VrGamepadButton::Y             },
      { VrAction::MenuPrevious,  VrGamepadButton::LeftShoulder  },
      { VrAction::MenuNext,      VrGamepadButton::RightShoulder },
    };

    uint16_t buttonForInput(uint8_t input) {
      switch (input) {
        case 0x01: return VrGamepadButton::DpadUp;
        case 0x02: return VrGamepadButton::DpadDown;
        case 0x04: return VrGamepadButton::DpadRight;
        case 0x05: return VrGamepadButton::DpadLeft;
        case 0x06: return VrGamepadButton::Start;
        case 0x07: return VrGamepadButton::Back;
        case 0x08: return VrGamepadButton::LeftThumb;
        case 0x09: return VrGamepadButton::RightThumb;
        case 0x0A: return VrGamepadButton::A;
        case 0x0B: return VrGamepadButton::B;
        case 0x0C: return VrGamepadButton::X;
        case 0x0D: return VrGamepadButton::Y;
        case 0x0E: return VrGamepadButton::RightShoulder;
        case 0x0F: return VrGamepadButton::LeftShoulder;
        default:   return 0;
      }
    }

    void pressInput(VrPadState& pad, uint8_t input) {
      if (input == InputLeftTrigger)
        pad.leftTrigger = 0xFF;
      else if (input == InputRightTrigger)
        pad.rightTrigger = 0xFF;
      else
        pad.buttons |= buttonForInput(input);
    }

    int16_t thumbValue(float value) {
      return int16_t(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
    }

    uint16_t navigateButtons(const VrVector2& stick) {
      if (std::max(std::abs(stick.x), std::abs(stick.y)) < NavigateThreshold)
        return 0;

      // Only the dominant direction, so that a diagonal does not move twice
      if (std::abs(stick.y) >= std::abs(stick.x))
        return stick.y > 0.0f ? VrGamepadButton::DpadUp : VrGamepadButton::DpadDown;

      return stick.x > 0.0f ? VrGamepadButton::DpadRight : VrGamepadButton::DpadLeft;
    }

    // 05/12 (user: "going DOWN the Pip-Boy's items with the RIGHT stick it pulls to the RIGHT and changes TAB without me wanting"):
    // navigateButtons above takes the larger axis frame by frame with no memory, so a downward push whose thumb rolls sideways at its end
    // (|x| >= |y| for one frame with either over 0.5) presses the D-pad's Right / Left = the Pip-Boy's next / previous tab. The lock:
    // (1) the first axis past the threshold from the centre is kept; the other one ignored until the stick is back near the centre;
    // (2) a horizontal step starts only with |y| < k * |x|; (3) a horizontal step needs a larger push than a vertical one.
    // Levels: 0 Off (the old rule), 1 Normal (default), 2 Strong: d3d9.vrMenuStickLock, the VR menu's row (Pip-Boy tab) wins once chosen
    int g_navLockKey  = 1;    // d3d9.vrMenuStickLock
    int g_navLockMenu = -1;   // vr_options.ini MenuStickLock (-1 = not chosen)

    int navLockLevel() {
      return std::clamp(g_navLockMenu >= 0 ? g_navLockMenu : g_navLockKey, 0, 2);
    }

    struct NavLockParams {
      float hThreshold;   // the horizontal step's push (the vertical one NavigateThreshold)
      float k;            // a horizontal step only with |minor| < k * |major|
      float centre;       // under this (the larger axis) the lock is released
      float keep;         // a locked direction stays pressed down to keep * its threshold
      const char* name;
    };

    constexpr NavLockParams NavLockLevels[] = {
      { 0.5f,  1.0f,  0.0f,  1.0f, "Off" },
      { 0.6f,  0.65f, 0.3f,  0.8f, "Normal" },
      { 0.75f, 0.45f, 0.25f, 0.8f, "Strong" },
    };

    struct NavLockState {
      const char* where;
      int         lock = 0;           // 0 none, 1 vertical, 2 horizontal
      uint16_t    last = 0;           // the directions pressed last call
      uint64_t    seenAt = 0;
      uint64_t    refusedSaidAt = 0;
      uint32_t    refused = 0;        // frames refused since the last line
      uint32_t    lines = 0;
      explicit NavLockState(const char* w) : where(w) { }
    };

    NavLockState g_navPipBoy  { "the Pip-Boy, right stick" };
    NavLockState g_navPipMap  { "the Pip-Boy's map, left stick" };
    NavLockState g_navList    { "a menu, left stick" };

    uint16_t navigateLocked(NavLockState& s, const VrVector2& stick) {
      constexpr uint16_t Horizontal = VrGamepadButton::DpadLeft | VrGamepadButton::DpadRight;
      uint64_t now = GetTickCount64();

      // not called for a while (the menu closed, another navigation): start again from the centre
      if (now - s.seenAt > 250) {
        s.lock = 0;
        s.last = 0;
      }

      s.seenAt = now;

      int level = navLockLevel();
      const NavLockParams& L = NavLockLevels[level];
      static int said = -1;

      if (said != level) {
        said = level;
        Logger::info(level == 0
          ? std::string("VR: Menu stick: the dominant-axis lock Off (the old rule: the larger axis each frame, 0.5 for every direction)")
          : str::format("VR: Menu stick: the dominant-axis lock ", L.name, " (the first axis past its threshold kept until the stick is back under ",
              L.centre, "; a vertical step from ", NavigateThreshold, ", a horizontal one (the Pip-Boy's tab) from ", L.hThreshold, " and only with |y| < ",
              L.k, " * |x|)"));
      }

      float ax = std::abs(stick.x);
      float ay = std::abs(stick.y);
      float mx = std::max(ax, ay);
      uint16_t out = 0;

      if (level == 0) {
        out = navigateButtons(stick);
      } else {
        if (mx < L.centre)
          s.lock = 0;

        if (s.lock == 0 && mx >= NavigateThreshold) {
          if (ay >= ax)
            s.lock = 1;
          else if (ax >= L.hThreshold && ay < L.k * ax)
            s.lock = 2;
        }

        if (s.lock == 1 && ay >= NavigateThreshold * L.keep)
          out = stick.y > 0.0f ? VrGamepadButton::DpadUp : VrGamepadButton::DpadDown;
        else if (s.lock == 2 && ax >= L.hThreshold * L.keep)
          out = stick.x > 0.0f ? VrGamepadButton::DpadRight : VrGamepadButton::DpadLeft;

        // the old rule would step sideways here: refused (said at most once a second, with the frames refused meanwhile)
        if (mx >= NavigateThreshold && ax > ay && !(out & Horizontal)) {
          s.refused++;

          if (now - s.refusedSaidAt >= 1000 && s.lines < 400) {
            s.refusedSaidAt = now;
            s.lines++;
            Logger::info(str::format("VR: Menu stick: a sideways step REFUSED (", s.where, "): x ", stick.x, " y ", stick.y, ", the lock ",
              s.lock == 1 ? "vertical (a vertical push not back under the centre yet)" : s.lock == 2 ? "horizontal" : "none (the push not clearly sideways)",
              ", ", s.refused, " frame(s) refused since the last line (", L.name, ")"));
            s.refused = 0;
          }
        }
      }

      uint16_t h = out & Horizontal;

      if (h && !(s.last & h) && s.lines < 400) {
        s.lines++;
        Logger::info(str::format("VR: Menu stick: a sideways step (", s.where, (h & VrGamepadButton::DpadRight) ? ": RIGHT" : ": LEFT",
          ", on the Pip-Boy its next / previous tab) at x ", stick.x, " y ", stick.y, " (", L.name, ")"));
      }

      s.last = out;
      return out;
    }

    uint16_t hotKeyWheelButtons(const VrVector2& stick) {
      if (std::max(std::abs(stick.x), std::abs(stick.y)) < NavigateThreshold)
        return 0;

      // Eight sectors of 45 degrees: a diagonal presses both of its
      // directions at once, as the wheel needs them pressed together
      constexpr float Tilt = 0.41421356f; // tan(22.5 degrees)

      uint16_t buttons = 0;

      if (std::abs(stick.y) > Tilt * std::abs(stick.x))
        buttons |= stick.y > 0.0f ? VrGamepadButton::DpadUp : VrGamepadButton::DpadDown;

      if (std::abs(stick.x) > Tilt * std::abs(stick.y))
        buttons |= stick.x > 0.0f ? VrGamepadButton::DpadRight : VrGamepadButton::DpadLeft;

      return buttons;
    }

  }


  namespace {

    // The game's menus shown, a byte each by its id (InterfaceManager; FalloutNV.exe 1.4.0.525: 0x7027C8 reads it)
    constexpr uintptr_t MenuShownBase = 0x011F308F;
    constexpr uint32_t  MapMenuId     = 1023;

    bool pipBoyMapShown() {
      bool shown = *reinterpret_cast<const volatile uint8_t*>(MenuShownBase + MapMenuId) != 0;
      static bool was = false;

      if (shown != was) {
        was = shown;
        Logger::info(shown ? "VR: The Pip-Boy's map: the left stick moves through its tabs, the right one its cursor"
                           : "VR: The Pip-Boy's map left");
      }

      return shown;
    }

  }


  VrPadState vrComputePadState(
    const VrActionState&        actions,
          VrInputContext        context,
    const uint8_t*              bindings,
          VrMenuNavigation      navigation) {
    VrPadState pad;

    if (context == VrInputContext::Menu) {
      for (const ActionButton& entry : MenuButtons) {
        if (actions.isPressed(entry.action))
          pad.buttons |= entry.button;
      }

      // V.A.T.S. queues an attack on the selected body part with RT
      if (actions.isPressed(VrAction::MenuLeftTrigger))
        pad.leftTrigger = 0xFF;

      if (actions.isPressed(VrAction::MenuRightTrigger))
        pad.rightTrigger = 0xFF;

      pad.thumbRightX = thumbValue(actions.turn.x);
      pad.thumbRightY = thumbValue(actions.turn.y);

      if (navigation == VrMenuNavigation::HotKeyWheel) {
        pad.buttons |= hotKeyWheelButtons(actions.move);
        return pad;
      }

      // 28/10: the Pip-Boy with the right stick (the D-pad's directions; still the right stick too, the map's cursor);
      // (user: the left one walks, as it should) the left one passed on to walk, the menus' stick dead zone raised
      // meanwhile (vr_stereo_renderer) so that it moves through nothing
      if (navigation == VrMenuNavigation::PipBoy) {
        // 02/11 (user: on the Pip-Boy's map the stick zoomed, the tabs below could not be reached): MapMenu
        // (0x799790) zooms by the left stick's Y and moves its cursor by the right stick; on it the left stick is the
        // D-pad (up and down to its tabs), its axes not passed on, the right one the cursor alone
        if (pipBoyMapShown()) {
          pad.buttons |= navigateLocked(g_navPipMap, actions.move);
          return pad;
        }

        pad.buttons    |= navigateLocked(g_navPipBoy, actions.turn);
        pad.thumbLeftX  = int16_t(std::clamp(int32_t(thumbValue(actions.move.x)), -32000, 32000));
        pad.thumbLeftY  = int16_t(std::clamp(int32_t(thumbValue(actions.move.y)), -32000, 32000));
        return pad;
      }

      // The sticks are passed on as well, for menus that read them directly
      // (lockpicking: the left stick turns the pin, the right one the
      // screwdriver). The interface treats the left stick and the D-pad as
      // one direction, so a list does not move twice.
      pad.buttons    |= navigateLocked(g_navList, actions.move);
      pad.thumbLeftX  = thumbValue(actions.move.x);
      pad.thumbLeftY  = thumbValue(actions.move.y);
      return pad;
    }

    // 07/11 (MODWVR's draw, fnv-re/modwvr-exato-coldre-troca.md §5): its Ready pressed while its timer runs
    if (GetTickCount64() < g_readyUntil)
      vrPressGameControl(pad, VrGameControl::ReadyItem, bindings);

    for (const ActionControl& entry : GameControls) {
      // Piloting a Titan, the left stick's click runs, B jumps or gets out and the grips dash: the pilot neither
      // crouches, jumps nor grabs. 27/10: A zooms BT's view (or starts an execution): it activates nothing in the game
      if (g_padPiloting && (entry.action == VrAction::Sneak || entry.action == VrAction::Jump || entry.action == VrAction::Grab
                         || entry.action == VrAction::Activate))
        continue;

      if (g_padActivateBlocked && entry.action == VrAction::Activate)
        continue;

      if (g_padGripEdit && (entry.action == VrAction::Activate || entry.action == VrAction::Jump || entry.action == VrAction::Grab))
        continue;

      // 01/11 (user: "why V.A.T.S. and not what I asked, in real time"): the right stick's click is the bullet time's
      // alone, the game's V.A.T.S. never opened by it
      if (entry.action == VrAction::Vats)
        continue;

      // 20/11: piloting the P-51 / Bronco, the left stick's click is its view key: no crouching
      if (entry.action == VrAction::Sneak && vrAircraftPiloting())
        continue;

      // 01/11: in the bullet time A marks the limb aimed at, it activates nothing
      // 06/12 b: ours only; in the add-on mode's A does the game's own action
      if (entry.action == VrAction::Activate && vrBulletTimeMarksActive())
        continue;

      // 06/12 (the Native Bullet Time add-on's button, right B, chosen in the VR menu): B is the bullet time's, the game's jump
      // comes from the right stick's click
      VrAction from = entry.action == VrAction::Jump && vrBulletTimeOnB() ? VrAction::Vats : entry.action;

      if (actions.isPressed(from))
        vrPressGameControl(pad, entry.control, bindings);
    }

    if (actions.isPressed(VrAction::Pause))
      pad.buttons |= VrGamepadButton::Start;

    // 09/12 (andar0912, d3d9.vrMoveAnalogSpeed / d3d9.vrSprintModwvr): on foot, MODWVR's analog filter (0x10435880): the stick 0 under
    // 0.1, else its direction at 0.78 (walk) or 0.999 (run), the speed between given to Actor::PickAnimations; the sprint's stop checks
    VrVector2 move = actions.move;
    vrModwvrMoveFilterStick(move.x, move.y);
    pad.thumbLeftX = thumbValue(move.x);
    pad.thumbLeftY = thumbValue(move.y);
    return pad;
  }


  void vrPadPulseReady(float seconds) {
    g_readyUntil = GetTickCount64() + uint64_t(std::max(seconds, 0.0f) * 1000.0f);
  }


  void vrPressGameControl(
          VrPadState&           pad,
          uint32_t              control,
    const uint8_t*              bindings) {
    if (bindings && control < VrGameControl::Count)
      pressInput(pad, bindings[control]);
  }


  uint32_t vrButtonIconForInput(uint8_t input) {
    // HUDMainMenu::SetInfoForRef handles the thumbsticks' buttons, the
    // face buttons, the shoulder buttons and the triggers
    switch (input) {
      case 0x08: return 17;
      case 0x09: return 18;
      case 0x0A: return 9;
      case 0x0B: return 10;
      case 0x0C: return 11;
      case 0x0D: return 12;
      case 0x0E: return 16;
      case 0x0F: return 15;
      case 0x10: return 13;
      case 0x11: return 14;
      default:   return 0;
    }
  }


  void vrSetPadPiloting(bool piloting) {
    g_padPiloting = piloting;
  }


  bool vrPadPiloting() {
    return g_padPiloting;
  }


  void vrSetPadGripEdit(bool editing) {
    g_padGripEdit = editing;
  }


  void vrSetPadActivateBlocked(bool blocked) {
    g_padActivateBlocked = blocked;
  }


  void vrPadSetMenuStickLock(int keyLevel, int menuLevel) {
    g_navLockKey  = std::clamp(keyLevel, 0, 2);
    g_navLockMenu = menuLevel < 0 ? -1 : std::min(menuLevel, 2);
  }


  void vrPadSetMenuStickLockMenu(int menuLevel) {
    g_navLockMenu = menuLevel < 0 ? -1 : std::min(menuLevel, 2);
  }


  int vrPadMenuStickLockKey() {
    return g_navLockKey;
  }


  int vrPadMenuStickLock() {
    return navLockLevel();
  }

}
