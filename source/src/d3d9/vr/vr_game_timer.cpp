#include <algorithm>
#include <atomic>
#include <cmath>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_timer.h"
#include "vr_game_timer_step.h"

namespace dxvk {

  float vrBulletTimeScale();   // (vr_bullet_time.cpp: our slow motion scales the step itself, vr_game_timer_step.cpp)

  namespace {

    using TimerUpdateFn   = void (__fastcall*)(uint8_t* timer, void* unused);
    using TimerUpdateMsFn = void (__fastcall*)(uint8_t* timer, void* unused, uint32_t ms);

    // Real time covered by each logged window
    constexpr double WindowMs = 10000.0;

    VrGameTimer* g_gameTimer = nullptr;

    // 07/12 (heli0712, vr_slot_motion.cpp): the QPC of the last timer update (the game world's moment for the frame being made)
    std::atomic<int64_t> g_lastUpdateQpc { 0 };

    // 08/12 (fgmodwvr0812, d3d9.vrFrameGenLockFrameTime; MODWVR's bLockFrameTime, read in his plugin 0x101d36f0 / 0x101d3a40 / 0x101d3550):
    // the backend offers the difference between the display times of the game's last two frames (its waitFrame, in the frame gen's fill
    // mode only); the next timer update takes it as the frame step instead of the measured interval when it is 0.6x..1.6x of that interval
    // (his constants 0x10aa2a48 / 0x10aa2b3c) and under 0.25 s (0x10c4fe90); used once (his 0x1182c108 is cleared when read)
    std::atomic<int64_t> g_dispStepNs { 0 };
    std::atomic<bool>    g_lockActive { false };   // the fill mode on with the key (the backend says so at each game frame)
    std::mutex           g_lockMutex;
    struct LockStats {
      uint64_t n = 0, locked = 0, low = 0, high = 0, none = 0, noPrecise = 0;
      double   usedSum = 0.0, realSum = 0.0, usedMin = 1e9, usedMax = 0.0, realMin = 1e9, realMax = 0.0;
      double   usedJump = 0.0, realJump = 0.0;   // sum of |this step - the step before| (how even the steps are)
      uint64_t jumps = 0;
    } g_lock;
    double               g_lockPrevUsed = 0.0, g_lockPrevReal = 0.0;

    // 08/12 (fgfsr4-0812, d3d9.vrFrameGenLockWide; log 0011-fgfill-fsr4: step_refused_high 1506 of 10380, step_drift -14688 ms in 210 s):
    // with the game between 36 and 72 fps the display step is 1 or 2 slots (13.9 / 27.8 ms) against a measured ~17 ms; every 2-slot step
    // (27.8 > 1.6 x 17) was refused and the measured one used, so the game's time fell behind the display's by ~10 ms each time and its
    // motion did not match the slots it was shown in. MODWVR's other band (0.3x-4x, his 0x101d3550's alternative) takes them
    std::atomic<bool>    g_lockWide { true };
    struct WideSums { uint64_t n = 0, wideOnly = 0, refused = 0; double wideMs = 0.0, usedSum = 0.0, realSum = 0.0; } g_wide;

    // 08/12 (fgveicmont0812, d3d9.vrFrameGenPlanAtTimer; MODWVR plans the display time IN the game's time update, 0x10846ce0 called from
    // 0x1088cb94, his step = this frame's planned time - the last one's, 0x101d3a40): the backend's planner, asked at the start of each
    // update for the display time the frame now begun will be drawn for (0 = not planning); the step offered is that time less the time
    // the game world stands at (g_worldNs, the steps it really took added up: game thread only); the step the update really used (ms)
    std::atomic<int64_t (*)()> g_planner { nullptr };
    int64_t              g_worldNs = 0;
    std::atomic<int64_t> g_lastUsedUs { 0 };
    std::atomic<uint64_t> g_usedSeq { 0 };

    // 10/12 (tempo1012, d3d9.vrLockFrameTimeNoFg; MODWVR's bLockFrameTime WITHOUT the frame gen: his OpenXR poll 0x1087e5c0 (vtable slot
    // +0x18, xrWaitFrame + xrBeginFrame every frame, frame gen or not) calls 0x101d3a40(predictedDisplayTime, period) and his time hook
    // 0x101d35c0 tests only the option byte cfg+0x12e, never the fill): on our plain path (no frame gen, no SSW) the backend's plain planner
    // gives, at this update, the display time the frame now begun will be drawn for (the slot its waitFrame will take + the plain depth
    // label; waitFrame then keeps that label); the step = that time less the world's (g_worldNs) when 0.6x-1.6x of the measured interval
    // (d3d9.vrLockFrameTimeNoFgWide: 0.3x-4x) and under 0.25 s. Off (measured as before) in a menu, V.A.T.S., slow motion / bullet time
    // (the global time multiplier not 1), a load or the pause fade. Our own car's physics gets the same step (vrGameTimerVehicleDt).
    // Line 'VR: Stats timelock' every 5 s.
    constexpr uintptr_t GlobalTimeMultiplierNow = 0x011AC3A0;   // (BSTimer's multiplier now, set by SetGlobalTimeMultiplier 0x00AA4DB0)
    std::atomic<bool>    g_noFg { false };
    std::atomic<bool>    g_noFgWide { false };
    std::atomic<int64_t (*)(int64_t*)> g_plainPlanner { nullptr };
    std::atomic<int64_t> g_vehStepUs { 0 };   // the last update's locked step (us; 0 = that update measured)
    std::atomic<uint64_t> g_vehSeq { 0 };
    uint64_t             g_vehTaken = 0;
    enum NoFgWhy { NfMenu, NfVats, NfSlow, NfLoad, NfNoPrecise, NfNoPlan, NfFirst, NfLow, NfHigh, NfGap, NfCount };
    struct NoFgStats {
      uint64_t n = 0, locked = 0, why[NfCount] = { }, slots[5] = { }, labels[4] = { }, carDt = 0, jumps = 0;
      double   realSum = 0.0, realSq = 0.0, lockSum = 0.0, lockSq = 0.0, realJump = 0.0, lockJump = 0.0, usedSum = 0.0, realAll = 0.0;
      double   prevReal = 0.0, prevLock = 0.0;
      int64_t  winQpc = 0;
    } g_nf;
    std::mutex           g_nfMutex;   // (g_nf.labels / carDt are also counted from the backend's waitFrame and the renderer)

    // (game thread, at the update) why the no-FG lock stands aside this frame: -1 = it may lock
    int noFgGate(bool keepsStep) {
      static int readable = -1;

      if (readable < 0)
        readable = VrGameMemory::readable(VrGame::MenuMode, 1) && VrGameMemory::readable(VrGame::VatsCameraState, sizeof(uint32_t))
          && VrGameMemory::readable(GlobalTimeMultiplierNow, sizeof(float)) && VrGameMemory::readable(VrGame::PauseFade, 1) ? 1 : 0;

      if (keepsStep)
        return NfLoad;
      if (!readable)
        return NfNoPlan;
      if (*reinterpret_cast<const uint8_t*>(VrGame::MenuMode))
        return NfMenu;
      if (*reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState))
        return NfVats;
      const float mult = *reinterpret_cast<const float*>(GlobalTimeMultiplierNow);
      if (!(std::fabs(mult - 1.0f) < 0.001f) || !(std::fabs(vrBulletTimeScale() - 1.0f) < 0.001f))
        return NfSlow;
      if (*reinterpret_cast<const uint8_t*>(VrGame::PauseFade))
        return NfLoad;
      return -1;
    }

    std::string fixed(double value);

    double nfSd(double sum, double sq, uint64_t n) {
      if (!n)
        return 0.0;
      const double m = sum / double(n);
      return std::sqrt(std::max(0.0, sq / double(n) - m * m));
    }

    // (game thread, each update with the key on) why = -1 locked, else the NoFgWhy that left the measured step; the line every 5 s
    void noFgCount(int why, double realMs, double lockedMs, int64_t usedNs) {
      LARGE_INTEGER q, f;
      QueryPerformanceCounter(&q);
      QueryPerformanceFrequency(&f);
      std::string line;
      {
        std::lock_guard<std::mutex> lock(g_nfMutex);
        NoFgStats& s = g_nf;

        if (!s.winQpc)
          s.winQpc = q.QuadPart;

        s.n++;

        if (why >= 0 && why < NfCount)
          s.why[why]++;

        if (realMs > 0.0 && realMs < 250.0) {
          s.realAll += realMs;
          s.usedSum += double(usedNs) * 1e-6;
        }

        if (why < 0) {
          s.locked++;
          s.realSum += realMs;
          s.realSq  += realMs * realMs;
          s.lockSum += lockedMs;
          s.lockSq  += lockedMs * lockedMs;

          if (s.prevLock > 0.0) {
            s.realJump += std::fabs(realMs - s.prevReal);
            s.lockJump += std::fabs(lockedMs - s.prevLock);
            s.jumps++;
          }

          s.prevReal = realMs;
          s.prevLock = lockedMs;
        } else {
          s.prevReal = s.prevLock = 0.0;
        }

        const double secs = double(q.QuadPart - s.winQpc) / double(f.QuadPart);

        if (secs >= 5.0) {
          const uint64_t sl = s.slots[1] + s.slots[2] + s.slots[3] + s.slots[4];
          const double spf = sl ? double(s.slots[1] + 2 * s.slots[2] + 3 * s.slots[3] + 4 * s.slots[4]) / double(sl) : 0.0;
          const double L = s.locked ? double(s.locked) : 1.0;
          line = str::format("VR: Stats timelock: win=", fixed(secs), " wide=", g_noFgWide.load() ? 1 : 0, " frames=", s.n, " locked=", s.locked,
            " measured=", s.n - s.locked, " menu=", s.why[NfMenu], " vats=", s.why[NfVats], " slowmo=", s.why[NfSlow], " load=", s.why[NfLoad],
            " no_precise=", s.why[NfNoPrecise], " no_plan=", s.why[NfNoPlan], " first=", s.why[NfFirst], " low=", s.why[NfLow],
            " high=", s.why[NfHigh], " gap=", s.why[NfGap], " real_ms=", fixed(s.realSum / L), " real_sd=", fixed(nfSd(s.realSum, s.realSq, s.locked)),
            " real_jump_ms=", fixed(s.jumps ? s.realJump / double(s.jumps) : 0.0), " locked_ms=", fixed(s.lockSum / L),
            " locked_sd=", fixed(nfSd(s.lockSum, s.lockSq, s.locked)), " locked_jump_ms=", fixed(s.jumps ? s.lockJump / double(s.jumps) : 0.0),
            " slots_1=", s.slots[1], " slots_2=", s.slots[2], " slots_3=", s.slots[3], " slots_4plus=", s.slots[4], " slots_per_frame=", fixed(spf),
            " label_kept=", s.labels[1], " label_raised=", s.labels[2], " label_cut=", s.labels[3], " car_dt=", s.carDt,
            " drift_ms=", fixed(s.usedSum - s.realAll));
          s = NoFgStats();
        }
      }

      if (!line.empty())
        Logger::info(line);
    }

    // Function the main loop called before the redirection. The call stays
    // redirected after the timer is gone and falls through to it.
    TimerUpdateFn g_timerUpdate = nullptr;

    template<typename T>
    T& field(uint8_t* object, uintptr_t offset) {
      return *reinterpret_cast<T*>(object + offset);
    }

    template<typename T>
    T field(const uint8_t* object, uintptr_t offset) {
      return *reinterpret_cast<const T*>(object + offset);
    }

    double millisecondsBetween(high_resolution_clock::time_point from, high_resolution_clock::time_point to) {
      return std::chrono::duration<double, std::milli>(to - from).count();
    }

    std::string moduleName(uintptr_t address) {
      HMODULE module = nullptr;

      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(address), &module))
        return "an unknown module";

      WCHAR path[MAX_PATH] = { };
      DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
      return str::fromws(std::wstring(path, length < MAX_PATH ? length : 0).c_str());
    }

    std::string fixed(double value) {
      std::ostringstream stream;
      stream << std::fixed << std::setprecision(2) << value;
      return stream.str();
    }

    // Says where the game's tick count comes from: another module may have
    // replaced the import, as the New Vegas Tick Fix plugin does
    bool tickCountIsSystem() {
      if (!VrGameMemory::readable(VrGame::TickCountImport, sizeof(uintptr_t)))
        return false;

      uintptr_t imported = *reinterpret_cast<const uintptr_t*>(VrGame::TickCountImport);
      HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
      uintptr_t system = kernel32
        ? reinterpret_cast<uintptr_t>(GetProcAddress(kernel32, "GetTickCount")) : 0;

      if (imported == system) {
        Logger::info("VR: The game's frame timer reads the system tick count");
        return true;
      }

      Logger::info(str::format("VR: The game's tick count import was replaced by ", moduleName(imported)));
      return false;
    }

    bool statesReadable() {
      return VrGameMemory::readable(VrGame::SaveLoadGame, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::LoadingNewGame, 1)
          && VrGameMemory::readable(VrGame::PauseFade, 1);
    }

  }


  VrGameTimer::VrGameTimer(const VrGameTimerConfig& config)
  : m_config(config), m_stats(WindowMs) { }


  VrGameTimer::~VrGameTimer() {
    // Havok gets its own setting back
    if (m_hasHavokSetting)
      *reinterpret_cast<float*>(VrGame::HavokMaxStep) = m_havokSetting;

    g_gameTimer = nullptr;
  }


  std::unique_ptr<VrGameTimer> VrGameTimer::install(const VrGameTimerConfig& config) {
    if (g_gameTimer || g_timerUpdate)
      return nullptr;

    uintptr_t target = 0;

    if (!VrGameMemory::callTarget(VrGame::TimerUpdateCallSite, &target)
     || !VrGameMemory::readable(VrGame::AppTimer, VrGame::TimerSize))
      return nullptr;

    bool gameUpdate = target == VrGame::TimerUpdate;

    if (!gameUpdate)
      Logger::info(str::format("VR: The game's frame timer update was replaced by ", moduleName(target)));

    g_timerUpdate = reinterpret_cast<TimerUpdateFn>(target);

    if (!VrGameMemory::redirectCall(VrGame::TimerUpdateCallSite, target,
        reinterpret_cast<const void*>(&VrGameTimer::updateHook))) {
      g_timerUpdate = nullptr;
      return nullptr;
    }

    bool systemTicks = tickCountIsSystem();

    VrGameTimerConfig used = config;

    if (used.preciseStep && !(gameUpdate && systemTicks)) {
      Logger::info("VR: Another module drives the game's frame timer, the VR layer only measures it");
      used.preciseStep = false;
    } else if (used.preciseStep && (!statesReadable() || !VrGameMemory::readable(VrGame::HavokMaxStep, sizeof(float)))) {
      Logger::info("VR: The game's loading states were not found, the frame timer keeps the tick count");
      used.preciseStep = false;
    }

    used.havokPerFrame = used.havokPerFrame && used.preciseStep;

    std::unique_ptr<VrGameTimer> timer(new VrGameTimer(used));
    timer->m_clockStart     = high_resolution_clock::now();
    timer->m_tickCountStart = GetTickCount();

    if (used.preciseStep)
      Logger::info("VR: The game's frame step is the real frame time (timer fix of the New Vegas Tick Fix)");

    if (used.havokPerFrame)
      Logger::info("VR: Havok steps once per frame while the game runs faster than its fMaxTime setting");

    Logger::info("VR: The game's frame timer is measured against real time");

    g_gameTimer = timer.get();
    return timer;
  }


  void VrGameTimer::update(uint8_t* timer) {
    high_resolution_clock::time_point start = high_resolution_clock::now();
    {
      LARGE_INTEGER q;
      QueryPerformanceCounter(&q);
      g_lastUpdateQpc.store(q.QuadPart, std::memory_order_relaxed);   // 07/12 (heli0712)
    }

    double realMs = m_hasLastUpdate ? millisecondsBetween(m_lastUpdate, start) : 0.0;
    bool tickStep = true;

    // 08/12 (fgveicmont0812, d3d9.vrFrameGenPlanAtTimer): the planner's display time for THIS frame (before: the step offered at the last
    // waitFrame, which comes after this update in the loop (Main::OnIdle: UpdateTimer, then Main::Swap with our waitFrame), so each frame
    // moved by the interval BEFORE its own and was shown a whole interval change off the clock)
    int64_t planNs = 0;
    bool    planStep = false;

    if (auto planner = g_planner.load(std::memory_order_relaxed))
      planNs = planner();

    // 10/12 (tempo1012, d3d9.vrLockFrameTimeNoFg): no fill plan: the plain path's plan (see g_noFg), unless the lock stands aside
    const bool noFgOn = planNs <= 0 && g_noFg.load(std::memory_order_relaxed);
    bool    noFgPlan = false;
    int     noFgWhy = -1;
    int64_t noFgPeriod = 0;

    if (noFgOn) {
      // (the load states are read only where the precise step found them readable at the install)
      noFgWhy = m_config.preciseStep ? noFgGate(keepsGameStep()) : int(NfNoPrecise);

      if (noFgWhy < 0) {
        if (auto plain = g_plainPlanner.load(std::memory_order_relaxed))
          planNs = plain(&noFgPeriod);

        noFgPlan = planNs > 0;
        if (!noFgPlan)
          noFgWhy = NfNoPlan;
      }
    }

    if (planNs > 0) {
      const int64_t s = g_worldNs > 0 ? planNs - g_worldNs : 0;
      planStep = s > 0 && s < 250000000;
      g_dispStepNs.store(planStep ? s : 0, std::memory_order_relaxed);
      g_lockActive.store(true, std::memory_order_relaxed);
    }

    // 08/12 (fgmodwvr0812): the display step offered by the backend (fill mode), taken once
    const int64_t dispNs = g_dispStepNs.exchange(0, std::memory_order_relaxed);
    const bool lockOn = g_lockActive.load(std::memory_order_relaxed);
    const bool precise = m_config.preciseStep && m_hasLastUpdate && !keepsGameStep()
     && field<float>(timer, VrGame::TimerFixedStep) == 0.0f;
    double lockedMs = realMs;

    if (noFgPlan) {
      // 10/12 (tempo1012): the plain plan's step, MODWVR's band 0.6x-1.6x (0x101d3550; Wide: his other one 0.3x-4x) and 0.25 s (0x10c4fe90)
      const double d = double(dispNs) * 1e-6;
      const bool wide = g_noFgWide.load(std::memory_order_relaxed);

      if (!m_hasLastUpdate || !(realMs > 0.0 && realMs < 250.0))
        noFgWhy = NfGap;
      else if (!precise)
        noFgWhy = NfNoPrecise;
      else if (dispNs <= 0 || d >= 250.0)
        noFgWhy = NfFirst;
      else if (d < realMs * (wide ? 0.3 : 0.6))
        noFgWhy = NfLow;
      else if (d > realMs * (wide ? 4.0 : 1.6))
        noFgWhy = NfHigh;
      else
        lockedMs = d;

      // (the slots between this frame's display time and the world's: 1, 2, 3, 4 and more)
      if (dispNs > 0 && noFgPeriod > 0) {
        const int64_t k = std::clamp<int64_t>(std::llround(double(dispNs) / double(noFgPeriod)), 1, 4);
        std::lock_guard<std::mutex> lock(g_nfMutex);
        g_nf.slots[k]++;
      }
    } else if (noFgOn) {
      // (the lock stood aside or no plan: the world's display time starts again from the next plan)
    } else if (lockOn && m_hasLastUpdate && realMs > 0.0 && realMs < 250.0) {
      std::lock_guard<std::mutex> lock(g_lockMutex);
      g_lock.n++;
      const double d = double(dispNs) * 1e-6;

      if (!precise) {
        g_lock.noPrecise++;
      } else if (dispNs <= 0 || d >= 250.0) {
        g_lock.none++;
      } else if (d < realMs * (g_lockWide.load(std::memory_order_relaxed) ? 0.3 : 0.6)) {
        g_lock.low++;
        g_wide.refused++;
      } else if (d > realMs * (g_lockWide.load(std::memory_order_relaxed) ? 4.0 : 1.6)) {
        g_lock.high++;
        g_wide.refused++;
      } else {
        g_lock.locked++;
        lockedMs = d;

        // 08/12 (fgfsr4-0812): taken only because of the wide band (0.6x-1.6x would refuse it)
        if (d < realMs * 0.6 || d > realMs * 1.6) {
          g_wide.wideOnly++;
          g_wide.wideMs += d - realMs;
        }
      }

      if (precise) {
        g_wide.n++;
        g_wide.usedSum += lockedMs;
        g_wide.realSum += realMs;
      }

      if (precise) {
        g_lock.usedSum += lockedMs;
        g_lock.realSum += realMs;
        g_lock.usedMin = std::min(g_lock.usedMin, lockedMs);
        g_lock.usedMax = std::max(g_lock.usedMax, lockedMs);
        g_lock.realMin = std::min(g_lock.realMin, realMs);
        g_lock.realMax = std::max(g_lock.realMax, realMs);

        if (g_lockPrevUsed > 0.0) {
          g_lock.usedJump += std::fabs(lockedMs - g_lockPrevUsed);
          g_lock.realJump += std::fabs(realMs - g_lockPrevReal);
          g_lock.jumps++;
        }

        g_lockPrevUsed = lockedMs;
        g_lockPrevReal = realMs;
      }
    } else if (!lockOn) {
      g_lockPrevUsed = g_lockPrevReal = 0.0;
    }

    if (precise) {
      double stepMs = vrGameTimerStepMs(lockedMs);

      // The update takes a fixed step without rounding or sleeping. The
      // field is cleared again so the game never sees it set.
      field<float>(timer, VrGame::TimerFixedStep) = float(stepMs);
      setHavokStep(true, stepMs);
      updatePrecise(timer);
      field<float>(timer, VrGame::TimerFixedStep) = 0.0f;
      tickStep = false;
    } else if (m_config.preciseStep) {
      setHavokStep(false, 0.0);
      updatePrecise(timer);
    } else {
      g_timerUpdate(timer, nullptr);
    }

    high_resolution_clock::time_point end = high_resolution_clock::now();

    // 08/12 (fgveicmont0812): the step this frame really moved by (the game's own field, s); the world's display time added up from it
    // (planning: an offered step taken = the plan exactly; a refused or missing one = the world as it went, set right by the next step;
    // no usable step offered (the first frame, a gap): the world taken to stand at the plan)
    {
      const float usedS = field<float>(timer, VrGame::TimerStep);
      const int64_t usedNs = usedS > 0.0f && usedS < 1.0f ? int64_t(double(usedS) * 1e9) : 0;
      g_lastUsedUs.store(usedNs / 1000, std::memory_order_relaxed);
      g_usedSeq.fetch_add(1, std::memory_order_relaxed);

      if (planNs <= 0)
        g_worldNs = 0;
      else if (!planStep || !usedNs)
        g_worldNs = planNs;
      else
        g_worldNs += usedNs;

      // 10/12 (tempo1012): our car's step (the locked one, or none) and the window's sums
      const bool lockedNoFg = noFgPlan && noFgWhy < 0;
      g_vehStepUs.store(lockedNoFg ? int64_t(lockedMs * 1000.0) : 0, std::memory_order_relaxed);
      g_vehSeq.fetch_add(1, std::memory_order_relaxed);

      if (noFgOn)
        noFgCount(noFgWhy, realMs, lockedMs, usedNs);
    }

    m_lastUpdate    = start;
    m_hasLastUpdate = true;

    measure(timer, realMs, millisecondsBetween(start, end), tickStep);
  }


  void VrGameTimer::updatePrecise(
          uint8_t*              timer) {
    // The tick count comes from the same clock as the step, so that the
    // game's own step after the precise ones starts from the right time
    uint32_t ms = tickCount();

    // Fixed steps advance the last tick by their rounded length, which can
    // run up to a millisecond ahead of the clock. A tick behind the last one
    // would wrap into the game's longest step.
    if (field<float>(timer, VrGame::TimerFixedStep) == 0.0f) {
      uint32_t time = ms - field<uint32_t>(timer, VrGame::TimerFirstTime);
      uint32_t& last = field<uint32_t>(timer, VrGame::TimerLastTime);

      if (int32_t(time - last) < 0)
        last = time;
    }

    auto updateMs = reinterpret_cast<TimerUpdateMsFn>(VrGame::TimerUpdateMs);
    updateMs(timer, nullptr, ms);
  }


  void VrGameTimer::setHavokStep(
          bool                  frameStep,
          double                stepMs) {
    if (!m_config.havokPerFrame)
      return;

    float& maxStep = *reinterpret_cast<float*>(VrGame::HavokMaxStep);

    if (!m_hasHavokSetting) {
      m_havokSetting    = maxStep;
      m_hasHavokSetting = true;
    }

    bool pauseFade = *reinterpret_cast<const uint8_t*>(VrGame::PauseFade) != 0;

    maxStep = frameStep && !pauseFade && m_havokSetting > 0.0f
      ? vrHavokMaxStep(stepMs, m_havokSetting)
      : m_havokSetting;
  }


  bool VrGameTimer::keepsGameStep() const {
    if (*reinterpret_cast<const uint8_t*>(VrGame::LoadingNewGame))
      return true;

    const uint8_t* saveLoad = *reinterpret_cast<uint8_t* const*>(VrGame::SaveLoadGame);
    return saveLoad && (field<uint32_t>(saveLoad, VrGame::SaveLoadFlags) & VrGame::SaveLoadLoading);
  }


  uint32_t VrGameTimer::tickCount() const {
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      high_resolution_clock::now() - m_clockStart);
    return m_tickCountStart + uint32_t(elapsed.count());
  }


  void VrGameTimer::measure(
    const uint8_t*              timer,
          double                realMs,
          double                updateMs,
          bool                  tickStep) {
    // The first update has no interval, and a disabled timer takes no step
    if (realMs <= 0.0 || field<uint8_t>(timer, VrGame::TimerDisabled))
      return;

    float fixedStep = field<float>(timer, VrGame::TimerFixedStep);

    if (fixedStep != 0.0f && !m_loggedFixedStep) {
      Logger::info(str::format("VR: The game's frame timer takes a fixed step of ", fixed(fixedStep), " ms"));
      m_loggedFixedStep = true;
    }

    VrGameTimerSample sample;
    sample.realMs   = realMs;
    sample.gameMs   = double(field<float>(timer, VrGame::TimerStep)) * 1000.0;
    sample.updateMs = updateMs;
    sample.noTick   = tickStep && field<uint8_t>(timer, VrGame::TimerNoTick) != 0;

    if (m_stats.add(sample)) {
      logWindow();
      m_stats.reset();
    }
  }


  void VrGameTimer::logWindow() {
    std::string steps;

    for (const auto& step : m_stats.commonSteps()) {
      if (!step.frames)
        continue;

      if (!steps.empty())
        steps += ", ";

      steps += str::format(step.ms, step.ms + 1 == VrGameTimerStats::StepCounts ? "+" : "", " ms x", step.frames);
    }

    double drift = m_stats.driftMs();

    Logger::info(str::format("VR: Game timer over ", fixed(m_stats.seconds()), " s, ", m_stats.frames(),
      " frames: real interval ", fixed(m_stats.averageRealMs()), " ms, game step ", fixed(m_stats.averageGameMs()),
      " ms, game time ", drift >= 0.0 ? "ahead by " : "behind by ", fixed(std::abs(drift)),
      " ms, step error average/largest ", fixed(m_stats.averageErrorMs()), "/", fixed(m_stats.maxErrorMs()),
      " ms, ", m_stats.noTickFrames(), " frames without a tick, ", m_stats.sleptFrames(),
      " frames slept in the update for ", fixed(m_stats.averageSleptMs()), " ms on average (longest update ",
      fixed(m_stats.maxUpdateMs()), " ms), ", m_stats.longIntervals(), " long intervals left out. Most frequent steps: ",
      steps));
  }


  int64_t vrGameTimerLastQpc() {
    return g_lastUpdateQpc.load(std::memory_order_relaxed);
  }


  // 08/12 (fgmodwvr0812): the backend's offer (the game thread's waitFrame) and the window's sums for 'VR: Stats fg_fill'
  void vrGameTimerOfferDisplayStep(int64_t ns, bool active) {
    g_lockActive.store(active, std::memory_order_relaxed);
    g_dispStepNs.store(active ? ns : 0, std::memory_order_relaxed);
  }


  // 08/12 (fgveicmont0812, d3d9.vrFrameGenPlanAtTimer): the backend's planner (nullptr: none) and the step the last update used (ms; seq bumped
  // at each update)
  void vrGameTimerSetPlanner(int64_t (*planner)()) {
    g_planner.store(planner, std::memory_order_relaxed);
  }


  double vrGameTimerLastUsedMs(uint64_t& seq) {
    seq = g_usedSeq.load(std::memory_order_relaxed);
    return double(g_lastUsedUs.load(std::memory_order_relaxed)) * 1e-3;
  }


  void vrGameTimerSetLockWide(bool on) {
    g_lockWide.store(on, std::memory_order_relaxed);
  }


  bool vrGameTimerLockWide() {
    return g_lockWide.load(std::memory_order_relaxed);
  }


  // 08/12 (fgfsr4-0812): for 'VR: Stats fgfsr4' (sums reset)
  std::string vrGameTimerWideStatsTake() {
    std::lock_guard<std::mutex> lock(g_lockMutex);
    const WideSums& w = g_wide;
    std::string out = str::format(" lock_wide=", g_lockWide.load() ? 1 : 0, " lock_n=", w.n, " lock_wide_only=", w.wideOnly,
      " lock_wide_ms=", w.wideOnly ? w.wideMs / double(w.wideOnly) : 0.0, " lock_refused=", w.refused, " lock_drift_ms=", w.usedSum - w.realSum);
    g_wide = WideSums();
    return out;
  }


  std::string vrGameTimerLockStatsTake() {
    std::lock_guard<std::mutex> lock(g_lockMutex);
    const LockStats& s = g_lock;
    const double p = s.n - s.noPrecise ? double(s.n - s.noPrecise) : 1.0;
    std::string out = str::format(" step_n=", s.n, " step_locked=", s.locked, " step_refused_low=", s.low, " step_refused_high=", s.high,
      " step_none=", s.none, " step_no_precise=", s.noPrecise, " step_ms=", s.usedSum / p, " step_ms_min=", s.usedMin < 1e8 ? s.usedMin : 0.0,
      " step_ms_max=", s.usedMax, " real_ms=", s.realSum / p, " real_ms_min=", s.realMin < 1e8 ? s.realMin : 0.0, " real_ms_max=", s.realMax,
      " step_jump_ms=", s.jumps ? s.usedJump / double(s.jumps) : 0.0, " real_jump_ms=", s.jumps ? s.realJump / double(s.jumps) : 0.0,
      " step_drift_ms=", s.usedSum - s.realSum);
    g_lock = LockStats();
    return out;
  }


  // 10/12 (tempo1012, d3d9.vrLockFrameTimeNoFg): the key (read by the OpenXR backend), its plain planner, the label kept at waitFrame
  // (how: 1 kept, 2 raised to the next slot, 3 cut to 5 slots) and our car's step (renderer, once per update)
  void vrGameTimerSetNoFgLock(bool on, bool wide) {
    g_noFg.store(on, std::memory_order_relaxed);
    g_noFgWide.store(wide, std::memory_order_relaxed);
  }


  void vrGameTimerSetPlainPlanner(int64_t (*planner)(int64_t*)) {
    g_plainPlanner.store(planner, std::memory_order_relaxed);
  }


  void vrGameTimerNoteNoFgLabel(int how) {
    if (how < 1 || how > 3)
      return;
    std::lock_guard<std::mutex> lock(g_nfMutex);
    g_nf.labels[how]++;
  }


  float vrGameTimerVehicleDt(float measured) {
    if (!g_noFg.load(std::memory_order_relaxed))
      return measured;

    const uint64_t seq = g_vehSeq.load(std::memory_order_relaxed);
    const int64_t us = g_vehStepUs.load(std::memory_order_relaxed);

    if (seq == g_vehTaken || us <= 0)
      return measured;

    g_vehTaken = seq;
    {
      std::lock_guard<std::mutex> lock(g_nfMutex);
      g_nf.carDt++;
    }
    return std::clamp(float(double(us) * 1e-6), 0.001f, 0.1f);
  }


  void __fastcall VrGameTimer::updateHook(
          uint8_t*              timer,
          void*                 unused) {
    if (g_gameTimer && timer)
      g_gameTimer->update(timer);
    else
      g_timerUpdate(timer, nullptr);
  }

}
