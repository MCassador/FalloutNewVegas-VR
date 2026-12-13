#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_modwvr_pacing.h"

// 10/12 (mwpace1012, d3d9.vrModwvrPacing): see vr_modwvr_pacing.h. Behaviour reproduced from MODWVR's decomp (its author's permission:
// "Feel free to use my code as a base"); no code of his copied.

namespace dxvk {

  namespace {

    std::atomic<bool>   g_on        { false };
    std::atomic<bool>   g_gameWait  { true };
    std::atomic<bool>   g_hudQuad   { false };
    std::atomic<double> g_maxWaitMs { 100.0 };
    std::atomic<double> g_gameCapMs { 50.0 };
    std::atomic<double> g_hostWaitMs { 30.0 };

    // QPC -> XrTime (XrResult XRAPI_CALL xrConvertWin32PerformanceCounterToTimeKHR(XrInstance, const LARGE_INTEGER*, XrTime*))
    using ConvertFn = int32_t (__stdcall*)(uint64_t, const LARGE_INTEGER*, int64_t*);
    std::atomic<ConvertFn> g_convert { nullptr };
    std::atomic<uint64_t>  g_instance { 0 };

    // the game thread's wait for the next slot
    std::mutex              g_slotMutex;
    std::condition_variable g_slotCv;
    uint64_t                g_published = 0;     // (g_slotMutex)
    int64_t                 g_publishedQpc = 0;  // (g_slotMutex)
    std::atomic<uint64_t>   g_took { 0 };        // the slot the game's frame now drawn took (0: none since the last hand-over)

    // the eyes' locate times, by label (game thread writes, fill thread reads)
    struct LocateRec { int64_t display = 0; int64_t qpc = 0; };
    std::mutex g_locMutex;
    LocateRec  g_loc[16];
    uint32_t   g_locAt = 0;

    // stats (5 s windows)
    std::mutex          g_statsMutex;
    int64_t             g_since = 0;
    uint64_t            g_slots = 0, g_fresh = 0, g_repeat = 0, g_timeouts = 0, g_empty = 0, g_early = 0, g_late = 0, g_skipped = 0, g_endFail = 0;
    uint64_t            g_rtSlots = 0, g_rtRepeat = 0;   // display slots passed by the runtime between our waits / those without a new frame
    int64_t             g_lastDisplay = 0;
    std::vector<float>  g_waitEnd, g_wait, g_gameWaitV, g_horizon, g_age, g_pose;
    double              g_poseMax = 0.0;
    uint64_t            g_blockN = 0, g_blockCapped = 0;
    double              g_blockMs = 0.0, g_blockMost = 0.0;

    double qpcFreqMs() {
      static double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart) / 1000.0; }();
      return f;
    }

    int64_t qpcNow() {
      LARGE_INTEGER t;
      QueryPerformanceCounter(&t);
      return t.QuadPart;
    }

    double msBetween(int64_t a, int64_t b) {
      return double(b - a) / qpcFreqMs();
    }

    bool toXrTime(int64_t qpc, int64_t& out) {
      ConvertFn fn = g_convert.load(std::memory_order_relaxed);
      if (!fn || !qpc)
        return false;

      LARGE_INTEGER q;
      q.QuadPart = qpc;
      return fn(g_instance.load(std::memory_order_relaxed), &q, &out) >= 0;
    }

    // "avg/p50/p90/max"
    std::string pct(std::vector<float>& v) {
      if (v.empty())
        return "0/0/0/0";

      double sum = 0.0;
      for (float x : v)
        sum += x;

      std::sort(v.begin(), v.end());
      auto at = [&] (double p) { return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))]; };
      char b[96];
      std::snprintf(b, sizeof(b), "%.2f/%.2f/%.2f/%.2f", sum / double(v.size()), at(0.5), at(0.9), v.back());
      return b;
    }

  }


  void vrModwvrPacingConfigure(bool on, bool gameWait, float maxWaitMs, float gameWaitCapMs, float hostWaitMs, bool hudQuad) {
    g_on.store(on);
    g_gameWait.store(gameWait);
    g_maxWaitMs.store(std::clamp(double(maxWaitMs), 20.0, 1000.0));
    g_gameCapMs.store(std::clamp(double(gameWaitCapMs), 5.0, 200.0));
    g_hostWaitMs.store(std::clamp(double(hostWaitMs), 0.0, 100.0));
    g_hudQuad.store(hudQuad);

    Logger::info(str::format("VR: MODWVR pacing (mwpace1012): ", on
      ? "ON (d3d9.vrModwvrPacing): one xrWaitFrame / xrBeginFrame / xrEndFrame per game frame in lockstep with the game, as MODWVR's Present "
        "(xrEndFrame N, xrWaitFrame + xrBeginFrame N+1 at once); each frame drawn for its own wait's predictedDisplayTime (no depth label, no "
        "hold), its eyes located for it just before they are drawn; a frame still on the GPU goes to the runtime at once (the copy waits for "
        "it there); a slot the game misses gets nothing from us (the runtime repeats it); frame gen off in this mode"
      : "off (d3d9.vrModwvrPacing: the fill thread's slots as before)",
      on ? str::format("; the game waits for the next slot after each hand-over ", gameWait ? "ON" : "off", " (d3d9.vrModwvrPacingGameWait, up to ",
        g_gameCapMs.load(), " ms, d3d9.vrModwvrPacingGameWaitMs); guard ", g_maxWaitMs.load(), " ms without a game frame (d3d9.vrModwvrPacingMaxWaitMs); "
        "the async FSR 4 host's output waited for up to ", g_hostWaitMs.load(), " ms (d3d9.vrModwvrPacingHostWaitMs); HUD quad ",
        hudQuad ? "ON (d3d9.vrModwvrHudQuad, hudquad1012: see 'VR: HUD quad')" : "off (d3d9.vrModwvrHudQuad)",
        "; line 'VR: Stats modwvrpace' every 5 s") : std::string()));

    // (11/12 hudquad1012: the HUD quad is made, by vr_openxr_backend.cpp, with or without this pacing)
  }


  bool vrModwvrPacingOn() {
    return g_on.load(std::memory_order_relaxed);
  }


  bool vrModwvrPacingHudQuadWanted() {
    return g_on.load(std::memory_order_relaxed) && g_hudQuad.load(std::memory_order_relaxed);
  }


  double vrModwvrPacingMaxWaitMs() {
    return g_maxWaitMs.load(std::memory_order_relaxed);
  }


  double vrModwvrPacingHostWaitMs() {
    return g_hostWaitMs.load(std::memory_order_relaxed);
  }


  void vrModwvrPacingSetConvert(void* fn, uint64_t instance) {
    g_instance.store(instance);
    g_convert.store(reinterpret_cast<ConvertFn>(fn));
    Logger::info(str::format("VR: MODWVR pacing: QPC -> runtime time ", fn ? "available (XR_KHR_win32_convert_performance_counter_time): the poses' age measured"
      : "NOT available: 'age_ms' / 'horizon_ms' left at 0"));
  }


  void vrModwvrPacingPublished(uint64_t seq) {
    {
      std::lock_guard<std::mutex> lock(g_slotMutex);
      g_published = std::max(g_published, seq);
      g_publishedQpc = qpcNow();
    }
    g_slotCv.notify_all();
  }


  void vrModwvrPacingTook(uint64_t seq) {
    g_took.store(seq, std::memory_order_relaxed);
  }


  void vrModwvrPacingAfterSubmit() {
    if (!g_on.load(std::memory_order_relaxed) || !g_gameWait.load(std::memory_order_relaxed))
      return;

    const uint64_t took = g_took.exchange(0, std::memory_order_relaxed);

    if (!took)
      return;   // (no slot taken for this hand-over: not paced by the headset now)

    const int64_t from = qpcNow();
    const double capMs = g_gameCapMs.load(std::memory_order_relaxed);
    bool capped = false;
    {
      std::unique_lock<std::mutex> lock(g_slotMutex);

      // (the fill thread alive: a slot published in the last 250 ms; else not waited for)
      if (g_published < took || !g_publishedQpc || msBetween(g_publishedQpc, from) > 250.0)
        return;

      capped = !g_slotCv.wait_for(lock, std::chrono::microseconds(int64_t(capMs * 1000.0)), [took] { return g_published > took; });
    }

    const double ms = msBetween(from, qpcNow());
    std::lock_guard<std::mutex> stats(g_statsMutex);
    g_blockN++;
    g_blockMs += ms;
    g_blockMost = std::max(g_blockMost, ms);
    if (capped)
      g_blockCapped++;
  }


  void vrModwvrPacingNoteLocate(int64_t displayTime) {
    if (!g_on.load(std::memory_order_relaxed) || !displayTime)
      return;

    std::lock_guard<std::mutex> lock(g_locMutex);

    // (several locates for one label: the last one, the eyes' own, kept)
    for (auto& r : g_loc) {
      if (r.display == displayTime) {
        r.qpc = qpcNow();
        return;
      }
    }

    g_loc[g_locAt] = { displayTime, qpcNow() };
    g_locAt = (g_locAt + 1) % 16;
  }


  void vrModwvrPacingSlotEnded(const VrMwSlotNote& n) {
    int64_t locQpc = 0;

    if (n.fresh && n.takenDisplay) {
      std::lock_guard<std::mutex> lock(g_locMutex);
      for (const auto& r : g_loc)
        if (r.display == n.takenDisplay)
          locQpc = r.qpc;
    }

    int64_t locXr = 0;
    const bool haveAge = locQpc && toXrTime(locQpc, locXr);
    const int64_t now = qpcNow();
    std::lock_guard<std::mutex> lock(g_statsMutex);

    if (!g_since)
      g_since = now;

    g_slots++;
    g_wait.push_back(float(n.waitMs));
    g_waitEnd.push_back(float(n.waitToEndMs));
    g_gameWaitV.push_back(float(n.gameWaitMs));

    if (n.fresh) g_fresh++; else g_repeat++;
    if (n.timedOut) g_timeouts++;
    if (n.emptyByGame) g_empty++;
    if (n.early) g_early++;
    if (n.late) g_late++;
    if (!n.endOk) g_endFail++;
    g_skipped += n.skipped;

    // the runtime's display slots between our waits: each one past the first showed no new frame of ours
    if (g_lastDisplay && n.display > g_lastDisplay && n.period > 0) {
      const int64_t k = std::llround(double(n.display - g_lastDisplay) / double(n.period));
      if (k >= 1 && k < 100) {
        g_rtSlots += uint64_t(k);
        g_rtRepeat += uint64_t(k - 1) + (n.fresh ? 0 : 1);
      }
    }
    g_lastDisplay = n.display;

    if (haveAge) {
      g_horizon.push_back(float(double(n.takenDisplay - locXr) * 1e-6));
      g_age.push_back(float(double(n.display - locXr) * 1e-6));
    }

    if (n.poseValid) {
      g_pose.push_back(float(n.poseDeg));
      g_poseMax = std::max(g_poseMax, n.poseDeg);
    }

    const double secs = msBetween(g_since, now) * 1e-3;

    if (secs < 5.0)
      return;

    double poseRms = 0.0;
    for (float d : g_pose)
      poseRms += double(d) * double(d);
    poseRms = g_pose.empty() ? 0.0 : std::sqrt(poseRms / double(g_pose.size()));

    Logger::info(str::format("VR: Stats modwvrpace: win=", secs, " fps=", double(g_fresh) / secs, " slots=", g_slots, " fresh=", g_fresh,
      " repeat=", g_repeat, " timeouts=", g_timeouts, " empty=", g_empty, " early=", g_early, " late=", g_late, " skipped=", g_skipped,
      " end_fail=", g_endFail, " rt_slots=", g_rtSlots, " rt_repeat=", g_rtRepeat,
      " rt_repeat_pct=", g_rtSlots ? 100.0 * double(g_rtRepeat) / double(g_rtSlots) : 0.0,
      " wait_ms=", pct(g_wait), " wait_end_ms=", pct(g_waitEnd), " game_wait_ms=", pct(g_gameWaitV),
      " horizon_ms=", pct(g_horizon), " age_ms=", pct(g_age), " age_n=", g_age.size(),
      " pose_deg_rms=", poseRms, " pose_deg=", pct(g_pose), " pose_deg_max=", g_poseMax,
      " block_n=", g_blockN, " block_ms=", g_blockN ? g_blockMs / double(g_blockN) : 0.0, " block_max=", g_blockMost, " block_capped=", g_blockCapped));

    g_since = now;
    g_slots = g_fresh = g_repeat = g_timeouts = g_empty = g_early = g_late = g_skipped = g_endFail = 0;
    g_rtSlots = g_rtRepeat = 0;
    g_wait.clear(); g_waitEnd.clear(); g_gameWaitV.clear(); g_horizon.clear(); g_age.clear(); g_pose.clear();
    g_poseMax = 0.0;
    g_blockN = g_blockCapped = 0;
    g_blockMs = g_blockMost = 0.0;
  }

}
