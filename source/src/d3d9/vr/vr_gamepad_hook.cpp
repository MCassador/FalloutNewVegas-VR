#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_gamepad_head.h"
#include "vr_gamepad_hook.h"
#include "vr_virtual_gamepad.h"

namespace dxvk {

  namespace {

    using XInputGetStateFn = DWORD (WINAPI*)(DWORD index, XINPUT_STATE* state);

    // The game's own import thunk, which reaches XInputGetState
    XInputGetStateFn g_originalGetState = reinterpret_cast<XInputGetStateFn>(VrGame::XInputGetStateThunk);

    DWORD g_packetNumber = 0;

    VrGamepadHold g_hold;

    VrGamepadHead g_head;

    VrGamepadHook::Options g_options;

    bool g_loggedHidden = false;

    bool       g_controllersActive = false;
    bool       g_cursorMode        = false;
    bool       g_menusNoLeftStick  = false;
    VrPadState g_controllerPad;
    bool       g_loggedControllers = false;

    // 29/11 (the Halo Warthog's scripts read the pad through JIP, d3d9.vrWarthogPadToScripts): JIP LN keeps its own copy of the
    // game's XINPUT_STATE (what its IsButtonPressed / GetLeftStickX / GetRightTrigger read), taken inside its hook of the thunk
    // 0x009F996E from the REAL XInputGetStateEx, before we write our controllers: found by its code (mov ecx, 0x011F35A8 ...
    // movaps [copy], xmm0) and, while asked (near / in the Warthog), given the same state we hand the game
    std::atomic<bool> g_jipWanted { false };
    bool     g_jipSearched = false;
    uint8_t* g_jipCopy     = nullptr;
    bool     g_jipWritten  = false;
    uint32_t g_jipWrites   = 0;

    uint8_t* findJipCopy() {
      HMODULE jip = GetModuleHandleA("jip_nvse.dll");

      if (!jip) {
        Logger::info("VR: Warthog fix: jip_nvse.dll not loaded: the scripts' gamepad reads are not given our controllers");
        return nullptr;
      }

      auto base = reinterpret_cast<const uint8_t*>(jip);
      auto dos  = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      auto nt   = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
      size_t size = nt->OptionalHeader.SizeOfImage;
      static const uint8_t head[] = { 0x8B, 0x44, 0x24, 0x08, 0xB9, 0xA8, 0x35, 0x1F, 0x01, 0x3B, 0xC1 };
      static const uint8_t copy[] = { 0x56, 0x8B, 0x74, 0x24, 0x0C, 0x0F, 0x10, 0x06, 0x0F, 0x29, 0x05 };

      for (size_t i = 0; i + sizeof(head) + 0x80 < size; i++) {
        if (!VrGameMemory::readable(reinterpret_cast<uintptr_t>(base + i), sizeof(head)) || std::memcmp(base + i, head, sizeof(head)))
          continue;

        for (size_t j = i + sizeof(head); j < i + 0x80; j++) {
          if (std::memcmp(base + j, copy, sizeof(copy)))
            continue;

          uintptr_t at = *reinterpret_cast<const uint32_t*>(base + j + sizeof(copy));
          MEMORY_BASIC_INFORMATION info = { };
          bool writable = at > uintptr_t(base) && at + 16 < uintptr_t(base) + size && VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof(info))
            && (info.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE));
          // the game's thunk jumps into that very function (JIP's hook), as read now
          const uint8_t* thunk = reinterpret_cast<const uint8_t*>(VrGame::XInputGetStateThunk);
          uintptr_t jumpsTo = thunk[0] == 0xE9 ? VrGame::XInputGetStateThunk + 5 + *reinterpret_cast<const int32_t*>(thunk + 1) : 0;
          Logger::info(str::format("VR: Warthog fix: JIP's gamepad copy at jip_nvse.dll+0x", std::hex, at - uintptr_t(base), " (its hook at +0x", i,
            "; the game's thunk 0x9F996E jumps to ", jumpsTo ? str::format("+0x", jumpsTo - uintptr_t(base)) : std::string("something else"), ")", std::dec,
            writable ? "" : ": NOT writable, not used"));
          return writable ? reinterpret_cast<uint8_t*>(at) : nullptr;
        }
      }

      Logger::warn("VR: Warthog fix: JIP's gamepad copy not found (another JIP version?): the scripts' gamepad reads stay at 0");
      return nullptr;
    }

    void jipMirror(const XINPUT_STATE& state) {
      if (!g_jipWanted.load()) {
        if (g_jipWritten && g_jipCopy) {
          std::memset(g_jipCopy, 0, sizeof(XINPUT_STATE));   // nothing of ours left pressed in it
          g_jipWritten = false;
          Logger::info("VR: Warthog fix: our pad no longer written into JIP's copy (cleared)");
        }
        return;
      }

      if (!g_jipSearched) {
        g_jipSearched = true;
        g_jipCopy = findJipCopy();
      }

      if (!g_jipCopy)
        return;

      std::memcpy(g_jipCopy, &state, sizeof(XINPUT_STATE));

      if (!g_jipWritten)
        Logger::info("VR: Warthog fix: our pad written into JIP's copy (the Warthog's IsButtonPressed / sticks / triggers see the VR controllers)");

      g_jipWritten = true;
      g_jipWrites++;
    }

    // Replaces the gamepad connection message boxes. The caller pops the
    // arguments, so ignoring them is safe.
    void __cdecl skipMessageBox() { }

    DWORD reportControllers(XINPUT_STATE* state) {
      if (!g_loggedControllers) {
        Logger::info("VR: The VR controllers are in use, the game sees them as a gamepad");
        g_loggedControllers = true;
      }

      *state = XINPUT_STATE();
      state->dwPacketNumber = ++g_packetNumber;

      XINPUT_GAMEPAD& pad = state->Gamepad;
      pad.wButtons      = g_controllerPad.buttons;
      pad.bLeftTrigger  = g_controllerPad.leftTrigger;
      pad.bRightTrigger = g_controllerPad.rightTrigger;
      pad.sThumbLX      = g_controllerPad.thumbLeftX;
      pad.sThumbLY      = g_controllerPad.thumbLeftY;
      pad.sThumbRX      = g_controllerPad.thumbRightX;
      pad.sThumbRY      = g_controllerPad.thumbRightY;
      jipMirror(*state);
      return ERROR_SUCCESS;
    }

    // Also true for a key that was pressed and released since the previous
    // sample, so that a short tap is not missed
    bool isDown(int key) {
      return (GetAsyncKeyState(key) & 0x8001) != 0;
    }

    VrGamepadKeys sampleKeys() {
      VrGamepadKeys keys;
      keys.dpadUp    = isDown('I');
      keys.dpadDown  = isDown('K');
      keys.dpadLeft  = isDown('J');
      keys.dpadRight = isDown('L');
      keys.start     = isDown('P');
      keys.back      = isDown('O');
      keys.a         = isDown(VK_RETURN);
      keys.b         = isDown('U');
      keys.x         = isDown('H');
      keys.y         = isDown('Y');
      return keys;
    }

    void applyHeadControl(XINPUT_STATE* state) {
      XINPUT_GAMEPAD& pad = state->Gamepad;

      VrGamepadSample sample;
      sample.buttons      = pad.wButtons;
      sample.thumbLeftX   = pad.sThumbLX;
      sample.thumbLeftY   = pad.sThumbLY;
      sample.thumbRightX  = pad.sThumbRX;
      sample.thumbRightY  = pad.sThumbRY;
      sample.leftTrigger  = pad.bLeftTrigger;
      sample.rightTrigger = pad.bRightTrigger;

      g_head.apply(sample);

      pad.wButtons      = sample.buttons;
      pad.sThumbLX      = sample.thumbLeftX;
      pad.sThumbLY      = sample.thumbLeftY;
      pad.sThumbRX      = sample.thumbRightX;
      pad.sThumbRY      = sample.thumbRightY;
      pad.bLeftTrigger  = sample.leftTrigger;
      pad.bRightTrigger = sample.rightTrigger;
    }

    DWORD WINAPI getStateHook(DWORD index, XINPUT_STATE* state) {
      DWORD result = g_originalGetState(index, state);

      if (index != 0)
        return result;

      if (g_options.controllers && g_controllersActive)
        return reportControllers(state);

      if (g_options.hidePad) {
        if (result == ERROR_SUCCESS && !g_loggedHidden) {
          Logger::info("VR: A gamepad is connected, hiding it from the game");
          g_loggedHidden = true;
        }

        *state = XINPUT_STATE();
        return ERROR_DEVICE_NOT_CONNECTED;
      }

      if (result == ERROR_SUCCESS) {
        if (g_options.headControl)
          applyHeadControl(state);

        return result;
      }

      if (!g_options.virtualPad)
        return result;

      if (g_packetNumber == 0)
        Logger::info("VR: The game polled the gamepad, reporting the virtual one");

      *state = XINPUT_STATE();
      state->dwPacketNumber = ++g_packetNumber;
      state->Gamepad.wButtons = g_hold.update(vrGamepadButtons(sampleKeys()));
      return ERROR_SUCCESS;
    }

    // The interface's own check: in cursor mode the interface sees no
    // gamepad and switches to the mouse, while the game keeps the gamepad
    DWORD WINAPI getInterfaceStateHook(DWORD index, XINPUT_STATE* state) {
      DWORD result = getStateHook(index, state);

      // 29/10: the Pip-Boy open, its lists not moved by the left stick (it walks)
      if (index == 0 && g_menusNoLeftStick && state) {
        state->Gamepad.sThumbLX = 0;
        state->Gamepad.sThumbLY = 0;
      }

      if (index != 0 || !g_cursorMode || !g_controllersActive)
        return result;

      *state = XINPUT_STATE();
      return ERROR_DEVICE_NOT_CONNECTED;
    }

  }


  bool VrGamepadHook::install(const Options& options) {
    g_options = options;

    bool patched = VrGameMemory::redirectCall(VrGame::XInputPollCallSite,
      VrGame::XInputGetStateThunk, reinterpret_cast<const void*>(&getStateHook));

    // The interface checks for a gamepad on its own, so hiding one or
    // reporting the controllers has to cover those calls as well
    if (patched && (options.hidePad || options.controllers)) {
      struct InterfaceSite {
        uintptr_t   site;
        const void* hook;
      };

      // InterfaceManager::Update's check decides the interface's mode each frame
      const InterfaceSite interfaceSites[] = {
        { VrGame::XInputInterfaceUpdateCallSite, reinterpret_cast<const void*>(&getInterfaceStateHook) },
        { VrGame::XInputInterfaceSetupCallSite,  reinterpret_cast<const void*>(&getStateHook) },
        { VrGame::XInputStartMenuCallSite,       reinterpret_cast<const void*>(&getStateHook) },
      };

      for (const InterfaceSite& entry : interfaceSites) {
        if (!VrGameMemory::redirectCall(entry.site, VrGame::XInputGetStateThunk, entry.hook))
          Logger::warn(str::format("VR: Gamepad check at 0x", std::hex, entry.site, " was not found, the menu cursor may stay hidden"));
      }
    }

    // The VR controllers come and go with tracking, and the game would show
    // a message box each time the gamepad appears or disappears
    if (patched && options.controllers) {
      const uintptr_t messageSites[] = {
        VrGame::PadLostMessageCallSite,
        VrGame::PadConnectedMessageCallSite,
      };

      for (uintptr_t site : messageSites) {
        if (!VrGameMemory::redirectCall(site, VrGame::ShowMessageBox, reinterpret_cast<const void*>(&skipMessageBox)))
          Logger::warn(str::format("VR: Gamepad message at 0x", std::hex, site, " was not found, it stays enabled"));
      }
    }

    if (patched && options.hidePad)
      Logger::info(str::format("VR: Gamepad hook installed, gamepads are hidden from the game",
        options.controllers ? ", the VR controllers act as one" : ""));
    else if (patched)
      Logger::info(str::format("VR: Gamepad hook installed (virtual gamepad ", options.virtualPad ? "on" : "off",
        ", head control with LB + RB ", options.headControl ? "on" : "off", ")"));
    else
      Logger::info("VR: The game's gamepad polling call was not found, gamepad hook is disabled");

    return patched;
  }


  // 29/11 stage 3 (d3d9.vrWarthogTriggers, vr_warthog_diag): seated in the Warthog, the pad's RT / LT (and RB) are the raw triggers
  namespace {
    bool g_warthogTriggers = false, g_warthogRight = false, g_warthogLeft = false, g_warthogRb = false;
  }

  // 29/11 stage 5 (d3d9.vrWarthogWheelHands): the wheel held by hand, its steering as the left stick's X
  namespace {
    bool g_warthogStick = false;
    float g_warthogStickX = 0.0f;
  }

  // 29/11 stage 17 (vr_warthog_diag): driving the Warthog, X (boost) / Y (handbrake) added from our grips and B
  namespace {
    bool g_warthogButtons = false;
    uint16_t g_warthogButtonSet = 0;
  }

  void vrGamepadWarthogButtons(bool on, uint16_t set) {
    g_warthogButtons = on;
    g_warthogButtonSet = set;
  }


  void vrGamepadWarthogStick(bool on, float x) {
    g_warthogStick  = on;
    g_warthogStickX = std::clamp(x, -1.0f, 1.0f);
  }


  void vrGamepadWarthogTriggers(bool on, bool right, bool left, bool rightShoulder) {
    g_warthogTriggers = on;
    g_warthogRight    = right;
    g_warthogLeft     = left;
    g_warthogRb       = rightShoulder;
  }


  void VrGamepadHook::setControllerPad(bool active, const VrPadState& pad) {
    g_controllersActive = active;
    g_controllerPad     = pad;

    if (g_warthogStick)
      g_controllerPad.thumbLeftX = int16_t(std::lround(g_warthogStickX * 32767.0f));

    if (g_warthogButtons)
      g_controllerPad.buttons |= g_warthogButtonSet;

    if (g_warthogTriggers) {
      g_controllerPad.rightTrigger = g_warthogRight ? 0xFF : 0;
      g_controllerPad.leftTrigger  = g_warthogLeft ? 0xFF : 0;

      if (g_warthogRb)
        g_controllerPad.buttons |= 0x0200;   // XINPUT_GAMEPAD_RIGHT_SHOULDER: the turret's fire (TurretAim.gek, IsButtonPressed 512)
    }
  }


  bool VrGamepadHook::controllerPad(VrPadState& pad) {
    pad = g_controllerPad;
    return g_controllersActive;
  }


  // 29/11 (d3d9.vrWarthogPadToScripts): while true, the state handed to the game also goes into JIP's own copy
  void vrGamepadMirrorToJip(bool on) {
    g_jipWanted = on;

    if (!on && g_jipWritten && g_jipCopy) {
      std::memset(g_jipCopy, 0, sizeof(XINPUT_STATE));   // nothing of ours left pressed in it
      g_jipWritten = false;
      Logger::info(str::format("VR: Warthog fix: our pad no longer written into JIP's copy (cleared; ", g_jipWrites, " polls written)"));
    }
  }


  // 29/11 (vr_warthog_diag): what reportControllers hands the game now, when it does
  bool vrGamepadReportedState(VrPadState& pad) {
    pad = g_controllerPad;
    return g_options.controllers && g_controllersActive;
  }


  void VrGamepadHook::setCursorMode(bool enabled) {
    g_cursorMode = enabled;
  }


  void VrGamepadHook::setMenusWithoutLeftStick(bool enabled) {
    g_menusNoLeftStick = enabled;
  }


  VrEmulatorInput VrGamepadHook::headInput() {
    return g_head.input();
  }

}
