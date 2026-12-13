#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_memory.h"
#include "vr_havok_fire_lock.h"

namespace dxvk {

  // 08/12 (crash0812b): see the header
  namespace {

    constexpr uintptr_t SectionAt  = 0x011C3D84;   // the game's CRITICAL_SECTION of the Havok update (TES::LockHavokUpdateMT)
    constexpr uintptr_t LockCallAt = 0x00453880;   // in TES::LockHavokUpdateMT 0x00453860: push 0; mov ecx, 0x011C3D84; call 0x004538A0
    constexpr uintptr_t EnterAt    = 0x004538EB;   // 0x004538E0 (reached from 0x004538A0): push eax; call [0x00FDF05C] = EnterCriticalSection
    constexpr double    WaitMostMs = 8.0;          // the step takes ~0.5-2 ms (havok_step_ms_max); never waited longer
    constexpr uint32_t  LoggedMost = 40;
    constexpr double    WindowS    = 5.0;

    bool g_on    = true;
    int  g_known = 0;   // 0 not checked yet, 1 the game's section found, -1 not (never touched: Fire as before)

    struct Win {
      uint64_t calls = 0, free = 0, busy = 0, waited = 0, timeouts = 0, busyUnlocked = 0;
      double   waitUs = 0.0, waitUsMost = 0.0;
    };

    std::mutex g_m;
    Win        g_win;
    bool       g_winStarted = false;
    std::chrono::steady_clock::time_point g_winStart;
    uint64_t   g_total = 0, g_totalBusy = 0;
    uint32_t   g_logged = 0;

    CRITICAL_SECTION* section() {
      return reinterpret_cast<CRITICAL_SECTION*>(SectionAt);
    }

    bool known() {
      if (g_known)
        return g_known > 0;

      static const uint8_t LockCall[] = { 0x6A, 0x00, 0xB9, 0x84, 0x3D, 0x1C, 0x01, 0xE8 };
      static const uint8_t Enter[]    = { 0xFF, 0x15, 0x5C, 0xF0, 0xFD, 0x00 };
      const char* why = nullptr;

      if (!VrGameMemory::readable(LockCallAt, sizeof(LockCall)) || std::memcmp(reinterpret_cast<const void*>(LockCallAt), LockCall, sizeof(LockCall)))
        why = "TES::LockHavokUpdateMT (0x00453880) is not the expected 'mov ecx, 0x011C3D84; call'";
      else if (!VrGameMemory::readable(EnterAt, sizeof(Enter)) || std::memcmp(reinterpret_cast<const void*>(EnterAt), Enter, sizeof(Enter)))
        why = "0x004538EB is not the expected call [EnterCriticalSection]";
      else if (!VrGameMemory::readable(SectionAt, sizeof(CRITICAL_SECTION)) || section()->DebugInfo == nullptr)
        why = "the section at 0x011C3D84 is not initialised";

      g_known = why ? -1 : 1;
      Logger::info(why
        ? str::format("VR: Havok fire lock: NOT used: ", why, " (our Fire calls as before)")
        : str::format("VR: Havok fire lock: the game's Havok update section 0x011C3D84 found (TES::LockHavokUpdateMT); ",
            g_on ? "our Fire calls hold it (d3d9.vrHavokFireLock)" : "only tried at our Fire calls, not held (d3d9.vrHavokFireLock False)"));
      return !why;
    }

    void note(const char* who, bool busy, bool waited, bool timeout, double us, uint32_t owner) {
      std::lock_guard<std::mutex> lock(g_m);
      const auto now = std::chrono::steady_clock::now();

      if (!g_winStarted) {
        g_winStarted = true;
        g_winStart = now;
      }

      Win& w = g_win;
      w.calls++;
      g_total++;

      if (!busy) {
        w.free++;
      } else {
        w.busy++;
        g_totalBusy++;

        if (!g_on) {
          w.busyUnlocked++;
        } else if (timeout) {
          w.timeouts++;
        } else if (waited) {
          w.waited++;
          w.waitUs += us;
          w.waitUsMost = std::max(w.waitUsMost, us);
        }

        if (g_logged < LoggedMost) {
          g_logged++;
          Logger::info(str::format("VR: Havok fire lock: ", who, "'s shot found the game's Havok step running (its section held by thread ", owner,
            ", this one ", GetCurrentThreadId(), "): ", !g_on ? "fired WITHOUT waiting (d3d9.vrHavokFireLock False: the step and the shot overlapped)"
              : timeout ? str::format("gave up after ", WaitMostMs, " ms, fired anyway") : str::format("waited ", uint32_t(us), " us for the step to end, then fired"),
            " (#", g_totalBusy, " of ", g_total, " shots)"));
        }
      }

      const double seconds = std::chrono::duration<double>(now - g_winStart).count();

      if (seconds >= WindowS) {
        Logger::info(str::format("VR: Stats havok_fire: win=", seconds, " lock=", g_on ? 1 : 0, " calls=", w.calls, " free=", w.free, " busy=", w.busy,
          " waited=", w.waited, " wait_us=", w.waited ? w.waitUs / double(w.waited) : 0.0, " wait_us_max=", w.waitUsMost, " timeouts=", w.timeouts,
          " busy_unlocked=", w.busyUnlocked, " total=", g_total, " total_busy=", g_totalBusy));
        g_win = Win();
        g_winStart = now;
      }
    }

  }


  void vrHavokFireLockConfigure(bool on) {
    g_on = on;
    Logger::info(str::format("VR: Havok fire lock (crash0812b, d3d9.vrHavokFireLock ", on ? "ON" : "off",
      "): FNVVR's own TESObjectWEAP::Fire calls (the second gun, the hand throw) ", on ? "hold" : "only try",
      " the game's Havok update section, so the shell casings / projectiles they add never meet the AI thread's Havok step; "
      "'VR: Stats havok_fire' every 5 s with shots (busy = the step was running at the shot)"));
  }


  VrHavokFireLock::VrHavokFireLock(const char* who) {
    if (!known())
      return;

    CRITICAL_SECTION* cs = section();
    LARGE_INTEGER t0 = { }, t1 = { }, f = { };
    QueryPerformanceCounter(&t0);
    QueryPerformanceFrequency(&f);
    bool got = TryEnterCriticalSection(cs) != FALSE;
    bool busy = !got, waited = false, timeout = false;
    uint32_t owner = busy ? uint32_t(reinterpret_cast<uintptr_t>(cs->OwningThread)) : 0u;

    if (busy && g_on) {
      waited = true;

      while (!(got = TryEnterCriticalSection(cs) != FALSE)) {
        QueryPerformanceCounter(&t1);

        if (double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart ? f.QuadPart : 1) > WaitMostMs) {
          timeout = true;
          break;
        }

        SwitchToThread();
      }
    }

    QueryPerformanceCounter(&t1);
    const double us = double(t1.QuadPart - t0.QuadPart) * 1000000.0 / double(f.QuadPart ? f.QuadPart : 1);

    if (got && !g_on) {
      LeaveCriticalSection(cs);
      got = false;
    }

    m_held = got;
    note(who ? who : "?", busy, waited, timeout, us, owner);
  }


  VrHavokFireLock::~VrHavokFireLock() {
    if (m_held)
      LeaveCriticalSection(section());
  }

}
