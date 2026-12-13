#include <windows.h>

#include <atomic>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_crash_log.h"
#include "vr_desktop_watch.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_nvse.h"
#include "vr_stats.h"   // 05/12 round 10 (perf-0512): 'VR: Event lock_screen'
#include "vr_upscaler_host.h"   // 09/12 (unfocus0912)

namespace dxvk {

  namespace {

    std::atomic<int>      g_activity { -2 };     // the HMD's activity level (OpenVR), -2 not heard yet
    std::atomic<int>      g_canRender { -1 };
    std::atomic<uint32_t> g_session { 0xFFFFFFFF };
    std::atomic<int>      g_interaction { -1 };   // 1 started, 0 ended, -1 none heard
    std::atomic<uint32_t> g_frameAt { 0 };
    bool                  g_release = true;
    std::atomic<bool>     g_unfocusHost { true };   // 09/12 (unfocus0912, d3d9.vrUpscalerHostUnfocus)
    uint32_t              g_unfocusCount = 0;
    bool                  g_started = false;

    // The game's DirectInput (OSInputGlobals: its flags +4, bit 8 = the mouse in the background (non-exclusive); its mouse
    // device +0x30; its IDirectInput8 +8). OSInputGlobals::RecreateDevice(bool nonExclusive), 0x00A23C00 (fnv-decomp)
    constexpr uintptr_t InputFlags      = 0x04;
    constexpr uintptr_t InputDirect     = 0x08;
    constexpr uintptr_t InputMouse      = 0x30;
    constexpr uint32_t  MouseBackground = 8;
    constexpr uintptr_t RecreateMouse   = 0x00A23C00;
    using RecreateMouseFn = void (__fastcall*)(uintptr_t self, void* unused, bool nonExclusive);

    uintptr_t inputGlobals() {
      if (!VrGameMemory::readable(VrGame::InputGlobals, sizeof(uintptr_t)))
        return 0;

      uintptr_t input = *reinterpret_cast<const uintptr_t*>(VrGame::InputGlobals);
      return input && VrGameMemory::readable(input, InputMouse + sizeof(uintptr_t)) ? input : 0;
    }

    struct GameWindowSearch { DWORD pid; HWND best; long area; };

    BOOL CALLBACK findGameWindow(HWND window, LPARAM param) {
      auto* search = reinterpret_cast<GameWindowSearch*>(param);
      DWORD pid = 0;
      GetWindowThreadProcessId(window, &pid);

      if (pid != search->pid || !IsWindowVisible(window) || GetWindow(window, GW_OWNER))
        return TRUE;

      RECT r = { };
      GetWindowRect(window, &r);
      long area = (r.right - r.left) * (r.bottom - r.top);

      if (area > search->area) {
        search->area = area;
        search->best = window;
      }

      return TRUE;
    }

    std::string processOf(HWND window) {
      DWORD pid = 0;
      GetWindowThreadProcessId(window, &pid);
      std::string name = str::format("pid ", pid);

      if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        char path[MAX_PATH] = { };
        DWORD size = MAX_PATH;

        if (QueryFullProcessImageNameA(process, 0, path, &size)) {
          const char* file = std::strrchr(path, '\\');
          name = file ? file + 1 : path;
        }

        CloseHandle(process);
      }

      return name;
    }

    const char* sessionName(uint32_t state) {
      static const char* const names[] = { "idle", "ready", "running", "stopping", "lost" };
      return state < 5 ? names[state] : "not known";
    }

    const char* activityName(int level) {
      switch (level) {
        case -1: return "unknown";
        case 0:  return "idle";
        case 1:  return "worn (user interaction)";
        case 2:  return "worn (interaction timeout)";
        case 3:  return "standby";
        case 4:  return "idle (timeout)";
        default: return "not heard";
      }
    }

    // Our change of the game's mouse: 0 none, 1 made non-exclusive by us
    int g_mouseReleased = 0;

    // 18/11: only on the game's loop. Recreating the game's DirectInput mouse from this thread while the game was busy
    // crashed in DINPUT8 (19:40, ntdll writing 0x14, "taken back ... from the watcher"): with the game not drawing we
    // wait (the cursor's clip is still taken off from here, which is safe)
    bool setMouse(bool background, bool gameAlive, const char* why) {
      if (!gameAlive) {
        static DWORD saidAt = 0;
        DWORD now = GetTickCount();
        if (now - saidAt > 5000) {
          saidAt = now;
          Logger::info(str::format("VR: Desktop: the game's mouse NOT ", background ? "released" : "taken back", " now: the game's loop is not drawing (waits for it; ", why, ")"));
        }
        return false;
      }
      uintptr_t input = inputGlobals();

      if (!input || !*reinterpret_cast<const uintptr_t*>(input + InputMouse) || !*reinterpret_cast<const uintptr_t*>(input + InputDirect)) {
        Logger::info(str::format("VR: Desktop: the game's DirectInput mouse not there: nothing to ", background ? "release" : "take back", " (", why, ")"));
        return true;
      }

      auto run = [input, background] {
        reinterpret_cast<RecreateMouseFn>(RecreateMouse)(input, nullptr, background);
      };

      // On the game's loop (it polls the device there)
      vrNvseRunOnMainLoop(run, background ? "Desktop: the mouse released" : "Desktop: the mouse taken back");

      Logger::info(str::format("VR: Desktop: the game's mouse ", background ? "RELEASED (non-exclusive, the cursor free)" : "taken back (exclusive, as the game had it)",
        " - ", why, " (on the game's loop)"));
      return true;
    }

    // 05/12 round 10 (perf-0512): Windows' idle settings, READ only (the lock screen came while he played: 052325)
    bool g_keepAwakeInput = false;

    // 06/12 round 13 (perf-0512): the lock screen in front now (the renderer keeps its last input then), the wall clock for the events
    std::atomic<bool> g_lockUp { false };

    std::string wallClock() {
      SYSTEMTIME t;
      GetLocalTime(&t);
      char text[32];
      std::snprintf(text, sizeof(text), "%02u:%02u:%02u.%03u", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
      return text;
    }

    std::string idleSettings() {
      BOOL active = FALSE, secure = FALSE, running = FALSE;
      UINT timeout = 0;
      SystemParametersInfoA(SPI_GETSCREENSAVEACTIVE, 0, &active, 0);
      SystemParametersInfoA(SPI_GETSCREENSAVETIMEOUT, 0, &timeout, 0);
      SystemParametersInfoA(0x0076 /* SPI_GETSCREENSAVESECURE */, 0, &secure, 0);
      SystemParametersInfoA(SPI_GETSCREENSAVERRUNNING, 0, &running, 0);
      std::string text = str::format("screen saver ", active ? "ON" : "off", ", timeout ", timeout, " s, password on resume ", secure ? "YES" : "no",
        ", running now ", running ? "YES" : "no");

      // the power scheme's display off / console-lock display off (powrprof.dll, read only)
      using ActiveFn = DWORD (WINAPI*)(HKEY, GUID**);
      using ReadFn   = DWORD (WINAPI*)(HKEY, const GUID*, const GUID*, const GUID*, LPDWORD);
      static HMODULE power = LoadLibraryA("powrprof.dll");
      auto active2 = power ? reinterpret_cast<ActiveFn>(reinterpret_cast<void*>(GetProcAddress(power, "PowerGetActiveScheme"))) : nullptr;
      auto readAc  = power ? reinterpret_cast<ReadFn>(reinterpret_cast<void*>(GetProcAddress(power, "PowerReadACValueIndex"))) : nullptr;
      auto readDc  = power ? reinterpret_cast<ReadFn>(reinterpret_cast<void*>(GetProcAddress(power, "PowerReadDCValueIndex"))) : nullptr;
      static const GUID Video     = { 0x7516b95f, 0xf776, 0x4464, { 0x8c, 0x53, 0x06, 0x16, 0x7f, 0x40, 0xcc, 0x99 } };
      static const GUID VideoOff  = { 0x3c0bc021, 0xc8a8, 0x4e07, { 0xa9, 0x73, 0x6b, 0x14, 0xcb, 0xcb, 0x2b, 0x7e } };
      static const GUID ConLockOff = { 0x8ec4b3a5, 0x6868, 0x48c2, { 0xbe, 0x75, 0x4f, 0x30, 0x44, 0xbe, 0x88, 0xa7 } };
      GUID* scheme = nullptr;

      if (active2 && readAc && readDc && active2(nullptr, &scheme) == ERROR_SUCCESS && scheme) {
        DWORD offAc = 0, offDc = 0, lockAc = 0, lockDc = 0;
        bool a = readAc(nullptr, scheme, &Video, &VideoOff, &offAc) == ERROR_SUCCESS, b = readDc(nullptr, scheme, &Video, &VideoOff, &offDc) == ERROR_SUCCESS;
        bool c = readAc(nullptr, scheme, &Video, &ConLockOff, &lockAc) == ERROR_SUCCESS, d = readDc(nullptr, scheme, &Video, &ConLockOff, &lockDc) == ERROR_SUCCESS;
        text += str::format(", display off after ", a ? str::format(offAc, " s") : std::string("?"), " (plugged) / ", b ? str::format(offDc, " s") : std::string("?"),
          " (battery) (0 = never), on the lock screen after ", c ? str::format(lockAc, " s") : std::string("?"), " / ", d ? str::format(lockDc, " s") : std::string("?"));
        LocalFree(scheme);
      } else {
        text += ", display off: not read";
      }

      // Dynamic Lock (the phone's Bluetooth) and the machine inactivity limit (a policy), read only
      DWORD goodbye = 0, inactivity = 0, size = sizeof(DWORD);
      bool hasGoodbye = RegGetValueA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", "EnableGoodbye",
        RRF_RT_REG_DWORD, nullptr, &goodbye, &size) == ERROR_SUCCESS;
      size = sizeof(DWORD);
      bool hasInactivity = RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", "InactivityTimeoutSecs",
        RRF_RT_REG_DWORD, nullptr, &inactivity, &size) == ERROR_SUCCESS;
      text += str::format(", Dynamic Lock ", hasGoodbye ? (goodbye ? "ON" : "off") : "not set", ", machine inactivity limit ",
        hasInactivity ? str::format(inactivity, " s") : std::string("not set"));
      return text;
    }

    DWORD WINAPI watch(void*) {
      DWORD pid = GetCurrentProcessId();
      HWND game = nullptr;
      std::string said;
      DWORD nextFull = 0;
      POINT lastCursor = { };
      // 05/12 round 10 (perf-0512)
      Logger::info(str::format("VR: Desktop: idle settings: ", idleSettings(), "; the game's thread holds the PC and the display awake (ES_DISPLAY_REQUIRED); synthetic input ",
        g_keepAwakeInput ? "ON (d3d9.vrKeepAwakeInput: a zero mouse move after 50 s of no PC input, headset worn: it resets Windows' idle timer)" : "off (d3d9.vrKeepAwakeInput)"));
      bool lockSeen = false;
      DWORD lastTick = 0;
      uint32_t ticks = 0;

      for (;;) {
        Sleep(250);
        DWORD now = GetTickCount();

        if (!game || !IsWindow(game)) {
          GameWindowSearch search = { pid, nullptr, 0 };
          EnumWindows(&findGameWindow, reinterpret_cast<LPARAM>(&search));
          game = search.best;
        }

        HWND front = GetForegroundWindow();
        bool gameFront = game && front == game;
        bool hung = game && IsHungAppWindow(game);
        DWORD answer = 0;
        DWORD_PTR result = 0;
        DWORD askedAt = GetTickCount();
        bool answered = game && SendMessageTimeoutA(game, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, &result) != 0;
        answer = GetTickCount() - askedAt;

        RECT clip = { };
        GetClipCursor(&clip);
        RECT screen = { 0, 0, GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN) };
        bool clipped = (clip.right - clip.left) < (screen.right - screen.left) || (clip.bottom - clip.top) < (screen.bottom - screen.top);

        CURSORINFO cursor = { sizeof(CURSORINFO) };
        GetCursorInfo(&cursor);
        bool cursorMoved = cursor.ptScreenPos.x != lastCursor.x || cursor.ptScreenPos.y != lastCursor.y;
        lastCursor = cursor.ptScreenPos;

        LASTINPUTINFO input = { sizeof(LASTINPUTINFO) };
        GetLastInputInfo(&input);
        DWORD sinceInput = now - input.dwTime;

        int activity = g_activity.load();
        int canRender = g_canRender.load();
        uint32_t session = g_session.load();
        int interaction = g_interaction.load();
        uint32_t frameAt = g_frameAt.load();
        // 18/11 (logs-1811 preso-vert: "frames STOPPED 4294967 s" while drawing): a frame stamped after 'now' was read
        // is not 49 days old (the difference taken signed)
        int32_t frameAgo = frameAt ? int32_t(now - frameAt) : INT32_MAX;
        bool gameAlive = frameAt && frameAgo < 1000;

        // Off the head: its activity says so, its interaction ended, the runtime will not draw us, or the session is not running
        bool offHead = (activity == 0 || activity == 3 || activity == 4) || interaction == 0 || canRender == 0
                    || (session != 0xFFFFFFFF && session != 2);

        uintptr_t inputObject = inputGlobals();
        int background = inputObject ? ((*reinterpret_cast<const uint32_t*>(inputObject + InputFlags) & MouseBackground) ? 1 : 0) : -1;

        // The protection: the mouse released off the head or with the game not in front; taken back when both are back
        if (g_release) {
          bool want = offHead || (game && !gameFront);

          if (want && g_mouseReleased == 0 && background == 0) {
            if (setMouse(true, gameAlive, offHead ? "the headset off the head / its session not running" : "the game's window not in front"))
              g_mouseReleased = 1;

            if (clipped)
              ClipCursor(nullptr);
          } else if (want && clipped && g_mouseReleased) {
            ClipCursor(nullptr);
            Logger::info("VR: Desktop: the cursor's clip taken off again (released)");
          } else if (!want && g_mouseReleased == 1 && gameFront) {
            if (setMouse(false, gameAlive, "the headset on and the game in front again"))
              g_mouseReleased = 0;
          }
        }

        // 09/12 (unfocus0912): the external FSR 4 starves while the game's window is the one in front (Windows gives the GPU to the
        // foreground process; the user: smooth only with the game behind another window): with the host running and the headset on,
        // the focus handed to the desktop, as a click on it would (once every 2 s at most; the game keeps running: bAlwaysActive)
        static DWORD unfocusAt = 0;
        if (g_unfocusHost.load() && gameFront && !offHead && vrUpscalerHostTemporalActive() && now - unfocusAt > 2000) {
          unfocusAt = now;
          HWND desk = GetShellWindow();
          BOOL ok = desk ? SetForegroundWindow(desk) : FALSE;
          HWND after = GetForegroundWindow();
          g_unfocusCount++;
          if (g_unfocusCount <= 20 || (g_unfocusCount % 50) == 0)
            Logger::info(str::format("VR: Desktop: the game's window was in front with the external FSR 4 running: the focus handed to the desktop (#", g_unfocusCount,
              ", d3d9.vrUpscalerHostUnfocus): ", ok ? "done" : "refused", ", in front now: ", after == game ? "still the game's" : after == desk ? "the desktop" : "another"));
          gameFront = after == game;
          front = after;
        }

        std::string frontText;
        bool lockFront = false;

        if (!gameFront && front) {
          char title[96] = { };
          GetWindowTextA(front, title, sizeof(title));
          std::string process = processOf(front);
          frontText = str::format("another: '", title, "' (", process, ")");
          lockFront = !_stricmp(process.c_str(), "LockApp.exe");
        } else {
          frontText = front ? "the game's" : "none";
        }

        // 05/12 round 10 (perf-0512; 052325: 4.9 fps, the input poll ~200 ms a frame under the lock screen)
        if (lockFront && !lockSeen) {
          std::string settings = idleSettings();
          Logger::warn(str::format("VR: Desktop: the Windows lock screen is in front at ", wallClock(), ": the game is paused; unlock the PC (no PC input for ", sinceInput,
            " ms; headset ", activityName(activity), "; idle settings: ", settings, ")"));
          vrStatsEvent("lock_screen", str::format("at=", wallClock(), " idle_ms=", sinceInput, " headset=", activity, " session=", session));
        }

        if (lockSeen && !lockFront)
          Logger::info(str::format("VR: Desktop: the lock screen is gone at ", wallClock(), " (", processOf(front), " in front)"));   // 06/12 round 13

        lockSeen = lockFront;
        g_lockUp = lockFront;

        // d3d9.vrKeepAwakeInput: a zero mouse move after 50 s with no PC input, only in VR with the headset on and the game drawing
        if (g_keepAwakeInput && !offHead && gameAlive && !lockFront && sinceInput > 50000 && now - lastTick > 50000) {
          INPUT move = { };
          move.type = INPUT_MOUSE;
          move.mi.dwFlags = MOUSEEVENTF_MOVE;
          lastTick = now;

          if (SendInput(1, &move, sizeof(INPUT)) == 1 && ticks++ < 3)
            Logger::info(str::format("VR: Desktop: a zero mouse move sent after ", sinceInput, " ms with no PC input (d3d9.vrKeepAwakeInput: Windows' idle timer reset)"));
        }

        std::string state = str::format("front ", frontText, " | game window ", game ? (hung ? "HUNG" : answered ? "answers" : "no answer") : "not found",
          " | headset ", activityName(activity), ", session ", sessionName(session), ", can render ", canRender, ", interaction ",
          interaction == 1 ? "started" : interaction == 0 ? "ENDED" : "none heard", " | mouse ",
          background < 0 ? "not known" : background ? "background (non-exclusive)" : "EXCLUSIVE", g_mouseReleased ? " (released by us)" : "",
          " | clip ", clipped ? str::format(clip.left, ",", clip.top, "-", clip.right, ",", clip.bottom) : std::string("none"));

        bool changed = state != said;

        if (changed || int32_t(now - nextFull) >= 0) {
          nextFull = now + 2000;
          said = state;
          std::string line = str::format("VR: Desktop: ", state, " | game answered in ", answer, " ms, frames ",
            gameAlive ? "drawing" : str::format("STOPPED ", frameAt ? frameAgo / 1000 : 0, " s"), " | cursor ",
            (cursor.flags & CURSOR_SHOWING) ? "shown" : "hidden", " at ", cursor.ptScreenPos.x, ",", cursor.ptScreenPos.y, cursorMoved ? " (moved)" : "",
            " | Windows' last input ", sinceInput, " ms ago", changed ? " | CHANGED" : "");
          Logger::info(line);
          vrCrashTrace("desktop", line.c_str() + 13);
        }
      }
    }

  }


  void vrDesktopNoteHeadset(int activityLevel, bool canRender, uint32_t sessionState) {
    g_activity  = activityLevel;
    g_canRender = canRender ? 1 : 0;
    g_session   = sessionState;
  }


  void vrDesktopNoteInteraction(bool started) {
    g_interaction = started ? 1 : 0;
    Logger::info(started ? "VR: Desktop: the headset's user interaction started (worn)" : "VR: Desktop: the headset's user interaction ENDED (taken off?)");
  }


  void vrDesktopNoteFrame() {
    g_frameAt = GetTickCount() | 1u;
  }


  // 06/12 round 13 (perf-0512)
  bool vrDesktopLockScreenUp() {
    return g_lockUp.load();
  }


  // 05/12 round 10 (perf-0512): d3d9.vrKeepAwakeInput (default False)
  void vrDesktopKeepAwakeInput(bool on) {
    g_keepAwakeInput = on;
  }


  void vrDesktopUnfocusForHost(bool on) {   // 09/12 (unfocus0912)
    g_unfocusHost = on;
    Logger::info(str::format("VR: Desktop: with the external FSR 4 running and the headset on, the game's window taken out of the front (the focus to the desktop, as a click on it) ",
      on ? "ON" : "off", " (d3d9.vrUpscalerHostUnfocus): Windows gives the GPU to the process in front and the FSR 4 host starved; the game keeps running (bAlwaysActive)"));
  }


  void vrDesktopWatchStart(bool releaseMouse) {
    g_release = releaseMouse;

    if (g_started)
      return;

    g_started = true;

    if (HANDLE thread = CreateThread(nullptr, 0, &watch, nullptr, 0, nullptr))
      CloseHandle(thread);

    Logger::info(str::format("VR: Desktop: watcher started (a line each 2 s and at each change); the mouse released off the head / out of the window ",
      releaseMouse ? "ON" : "off", " (d3d9.vrReleaseMouseOffHead)"));
  }

}
