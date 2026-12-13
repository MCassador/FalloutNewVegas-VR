#include "vr_stats.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdio>   // 05/12 round 5
#include <vector>   // 05/12 round 8
#include <chrono>   // 06/12 round 17
#include <functional>   // 06/12 round 18
#include <mutex>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "../d3d9_device.h"

#include "vr_device_probe.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_space.h"
#include "vr_perf_probe.h"
#include "vr_types.h"
#include "vr_titan_jump.h"   // 06/12: the Titan's own third-person view, its jumps ('VR: Stats titan')

namespace dxvk {

  void vrOpenXrSlotTotals(uint64_t& fresh, uint64_t& repeat);   // vr_openxr_backend.cpp
  bool vrAircraftPiloting();
  bool vrDrivablesRiding();
  bool vrOwnCarSeated();
  bool vrTitanModeActive();
  bool vrCreatureRiding();
  double vrAudioWaveCacheDrop();   // vr_audio_device.cpp (05/12 round 6)
  void vrNvseRunOnMainLoop(std::function<void()> job, const char* what);   // vr_nvse.cpp (06/12 round 18)
  bool vrPipBoyOpenPresent();      // vr_weapon_hand.cpp (05/12 round 11)
  bool vrOpenXrSswHalfRate();      // vr_openxr_backend.cpp (06/12 round 14)
  void vrRideAirReachTake(int32_t& step, double seconds[3]);   // vr_ride_comfort.cpp (06/12 round 19)
  uint32_t vrRideReadAheadTake();   // vr_ride_comfort.cpp (06/12 round 20)
  uint32_t vrRideAirReachChangesTake();                                                    // vr_ride_comfort.cpp (06/12 round 22)
  void vrRideCellWaitTake(uint32_t& waits, double& ms, double& most, uint32_t& skipped);   // vr_ride_comfort.cpp (06/12 round 22)
  void vrShadowLightCounts(uint32_t& count, uint32_t& inView);   // vr_render_passes.cpp (06/12 round 15)
  void vrOffscreenUiTake(double& ms, double& most, uint32_t& calls);   // vr_render_passes.cpp (06/12 round 16)
  void vrOffscreenOursTake(double& ms, double& most);                   // vr_render_passes.cpp (06/12 round 18)
  void vrOffscreenUiSplitTake(double& worst, double& lmu, double& wait, double& tiles, double& models, double& draw, uint32_t& sites);   // vr_console_screen.cpp (07/12 perf0712b)
  extern double g_vrPassFrameMs[8];                             // vr_render_passes.cpp: this frame's passes (1 = shadows)
  uint32_t vrOwnCarSeatedKind();    // vr_own_car.cpp (06/12 round 12)
  int32_t vrOwnCarSeatIndexNow();
  bool vrOwnCarThirdNow();
  uint32_t vrAircraftKindNow();     // vr_aircraft.cpp
  bool vrAircraftCockpitView();
  int32_t vrDrivablesKindNow();     // vr_drivables.cpp
  uint32_t vrOptionsVertibirdModel();   // vr_options_menu.cpp
  bool vrScopeNearEye();           // vr_scope.cpp (05/12 round 11)
  uint32_t vrWoundsLive();         // vr_wounds.cpp (05/12 round 11)
  void vrBodyMapCounts(uint32_t& pieces, uint32_t& pages, uint32_t& total, uint32_t& built, uint32_t& released, uint32_t& evicted, uint32_t& refused);   // vr_body_map.cpp
  float vrRenderScaleInUse();      // vr_system.cpp (05/12 round 8)
  bool vrOptionsMenuEnglish();     // vr_options_menu.cpp (05/12 round 8)

  namespace {

    // The game's actor process manager (vr_growth_diag.cpp): the process array's data at +8, each level's head index at +0x14 + level * 4,
    // its tail at +0x24 + level * 4 (level 0 = high); its lists (item, next): temporary effects +0x58, muzzle flashes +0x68, mobile
    // objects (projectiles) +0x70, alive actors +0x80; BGSDecalManager's alive counts
    constexpr uintptr_t ProcessLists     = 0x011E0E80;
    constexpr uintptr_t ProcessData      = 0x011E0E88;
    constexpr uintptr_t ProcessHeads     = 0x011E0E94;
    constexpr uintptr_t ProcessTails     = 0x011E0EA4;
    constexpr uintptr_t WorldDecalsAlive = 0x011C57EC;
    constexpr uintptr_t SkinDecalsAlive  = 0x011C57F0;
    constexpr uintptr_t RefParentCell    = 0x40;
    constexpr uintptr_t FormTypeAt       = 0x04;
    constexpr uint8_t   FormTypeCharacter = 0x3C;   // ACHR
    constexpr uint8_t   FormTypeCreature  = 0x3D;   // ACRE
    constexpr double    Window           = 5.0;
    constexpr uint32_t  Bins             = 800;     // 0.25 ms each: 0-200 ms
    constexpr uint32_t  EventsMost       = 300;

    const char* const SectionKeys[15] = { "input", "hands", "body", "titan_air", "pipboy", "eyes", "after_eyes", "reload", "ammo", "melee",
      "throws", "stim", "pick", "wait", "climb" };

    bool g_on = true;

    std::atomic<uint32_t> g_count[uint32_t(VrStat::Count)];
    std::mutex            g_msLock;
    double                g_msSum[uint32_t(VrStatMs::Count)]  = { };
    double                g_msMost[uint32_t(VrStatMs::Count)] = { };
    std::atomic<uint32_t> g_eventLines[8];

    struct Window_ {
      bool     started = false;
      int64_t  from = 0, last = 0;
      uint32_t frames = 0;
      uint32_t hist[Bins + 1] = { };
      double   sumMs = 0.0, mostMs = 0.0;
      uint32_t over14 = 0, over20 = 0, over40 = 0;
      double   sections[15] = { }, sectionMost[15] = { };
      double   game = 0.0, gameMost = 0.0;
      int64_t  costTicks = 0;
      uint64_t fresh0 = 0, repeat0 = 0;
      int64_t  waitLatency0 = 0, waitCs0 = 0;
      uint32_t probe0[3] = { };
      double   probeMs0[3] = { };
      uint64_t draws0 = 0, passes0 = 0, submits0 = 0, barriers0 = 0, pipes0 = 0, idle0 = 0;
      uint32_t cellChanges = 0;
      uint32_t cell = 0;
      double   shadowMs = 0.0, shadowMost = 0.0;   // 06/12 round 15: the shadow pass's CPU ms
    } g_w;

    // The vehicles seen last frame (events on a change)
    bool g_was[5] = { };

    // Kills counted once per target (the last 64)
    std::mutex g_killLock;
    uint32_t   g_killed[64] = { };
    uint32_t   g_killNext = 0;

    int64_t qpc() {
      LARGE_INTEGER v;
      QueryPerformanceCounter(&v);
      return v.QuadPart;
    }

    double qpcMs(int64_t ticks) {
      static double perMs = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart) / 1000.0; }();
      return double(ticks) / perMs;
    }

    template<typename T>
    bool readAt(uintptr_t address, T& value) {
      if (!address || !VrGameMemory::readable(address, sizeof(T)))
        return false;

      std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
      return true;
    }

    // A BSSimpleList's items (at most 4096), -1 unreadable
    int32_t listCount(uintptr_t list) {
      int32_t n = 0;
      uintptr_t item = 0, next = 0;

      if (!readAt(list, item) || !readAt(list + 4, next))
        return -1;

      if (item)
        n++;

      while (next && n < 4096) {
        uintptr_t node = next;

        if (!readAt(node, item) || !readAt(node + 4, next))
          return n;

        if (item)
          n++;
      }

      return n;
    }

    uintptr_t player() {
      uintptr_t p = 0;
      readAt(VrGame::Player, p);
      return p;
    }

    uint32_t formIdOf(uintptr_t form) {
      uint32_t id = 0;
      readAt(form + VrGame::FormId, id);
      return id;
    }

    std::string num(double v, int decimals = 2) {
      if (!std::isfinite(v))
        return "-";

      double scale = std::pow(10.0, decimals);
      return str::format(std::round(v * scale) / scale);
    }

    double percentile(const uint32_t* hist, uint32_t total, double p) {
      if (!total)
        return 0.0;

      uint32_t want = uint32_t(std::ceil(p * total));
      uint32_t seen = 0;

      for (uint32_t i = 0; i <= Bins; i++) {
        seen += hist[i];

        if (seen >= want)
          return i < Bins ? (i + 1) * 0.25 : 200.0;
      }

      return 200.0;
    }

    // 05/12 round 5 (perf-0512): the slow frames of the window by cause (vrStatsSlow)
    constexpr uint32_t SlowCauses = 26;

    struct SlowWindow {
      uint32_t count = 0, logged = 0, over50 = 0, over100 = 0;
      double   worst = 0.0;
      uint32_t byCause[SlowCauses] = { };
    } g_slow;

    uint32_t g_slowSession = 0;

    // the game's part's spike of this frame (vrStatsGameSpike), for this frame's hitch event
    struct GameSpike {
      bool     fresh = false;
      uint32_t reads = 0, readKb = 0, faults = 0;
      int32_t  busy = -1;
      bool     cellChanged = false;
      char     top[128] = { };
    } g_spike;

    // the panel frames (vrStatsMenuFrame): the time between two of them
    int64_t  g_menuLast = 0;
    double   g_menuSum = 0.0, g_menuMost = 0.0;
    uint32_t g_menuFrames = 0;

    // the crash record's context
    const char* g_lastKind = "none yet";
    int64_t     g_lastKindAt = 0;
    char        g_lastFrameLine[420] = { };
    char        g_lastWorldLine[320] = { };
    char        g_lastMemLine[320] = { };
    uintptr_t   g_cellPtr = 0;

    void copyLine(char* to, size_t size, const std::string& line) {
      size_t n = std::min(size - 1, line.size());
      std::memcpy(to, line.data(), n);
      to[n] = 0;
    }

    // GPU timestamps (vrStatsGpuMark): 4 sets of 4 queries, a set read when it comes round again
    constexpr uint32_t GpuSets = 4;

    struct GpuSet {
      IDirect3DQuery9* q[4] = { };
      bool             issued[4] = { };
    };

    bool             g_gpuOn = true, g_gpuBroken = false;
    GpuSet           g_gpuSet[GpuSets];
    uint32_t         g_gpuNext = 0;
    IDirect3DQuery9* g_gpuFreqQuery = nullptr;
    UINT64           g_gpuFreq = 0;
    double           g_gpuEye[2] = { }, g_gpuAfter = 0.0, g_gpuEyeMost = 0.0;
    uint32_t         g_gpuTimed = 0, g_gpuMissed = 0;

    void gpuClear(GpuSet& set) {
      for (bool& b : set.issued)
        b = false;
    }

    void gpuHarvest(GpuSet& set) {
      bool any = set.issued[0] || set.issued[1] || set.issued[2] || set.issued[3];

      if (!any)
        return;

      if (!set.issued[0] || !set.issued[1] || !set.issued[2] || !set.issued[3] || !g_gpuFreq) {
        gpuClear(set);
        return;
      }

      UINT64 t[4] = { };

      for (uint32_t k = 0; k < 4; k++) {
        if (set.q[k]->GetData(&t[k], sizeof(UINT64), 0) != S_OK) {
          g_gpuMissed++;
          gpuClear(set);
          return;
        }
      }

      gpuClear(set);

      if (t[1] < t[0] || t[2] < t[1] || t[3] < t[2])
        return;

      double perMs = double(g_gpuFreq) / 1000.0;
      double left = double(t[1] - t[0]) / perMs, right = double(t[2] - t[1]) / perMs, after = double(t[3] - t[2]) / perMs;

      if (left > 1000.0 || right > 1000.0 || after > 1000.0)
        return;

      g_gpuEye[0] += left;
      g_gpuEye[1] += right;
      g_gpuAfter += after;
      g_gpuEyeMost = std::max(g_gpuEyeMost, std::max(left, right));
      g_gpuTimed++;
    }

    std::string gpuKeys() {
      std::string s;

      if (!g_gpuOn || g_gpuBroken || !g_gpuTimed) {
        s = " gpu_eye_ms=- gpu_eye_l_ms=- gpu_eye_r_ms=- gpu_eye_ms_max=- gpu_after_eyes_ms=-";
      } else {
        double n = double(g_gpuTimed);
        s = str::format(" gpu_eye_ms=", num((g_gpuEye[0] + g_gpuEye[1]) / n / 2.0), " gpu_eye_l_ms=", num(g_gpuEye[0] / n),
          " gpu_eye_r_ms=", num(g_gpuEye[1] / n), " gpu_eye_ms_max=", num(g_gpuEyeMost), " gpu_after_eyes_ms=", num(g_gpuAfter / n));
      }

      s += str::format(" gpu_timed=", g_gpuTimed, " gpu_missed=", g_gpuMissed);
      g_gpuEye[0] = g_gpuEye[1] = g_gpuAfter = g_gpuEyeMost = 0.0;
      g_gpuTimed = g_gpuMissed = 0;
      return s;
    }

    std::string menuKeys() {
      std::string s = g_menuFrames
        ? str::format(" menu_ms=", num(g_menuSum / double(g_menuFrames)), " menu_ms_max=", num(g_menuMost), " menu_frames=", g_menuFrames)
        : std::string(" menu_ms=- menu_ms_max=- menu_frames=0");
      g_menuSum = g_menuMost = 0.0;
      g_menuFrames = 0;
      return s;
    }

    std::string kVal(VrStatK key);   // 06/12 round 17: defined with the areas' counters below

    std::string slowLine(double win) {
      std::string causes;
      bool used[SlowCauses] = { };

      for (uint32_t pick = 0; pick < SlowCauses; pick++) {
        uint32_t best = SlowCauses;

        for (uint32_t i = 0; i < SlowCauses; i++) {
          if (!used[i] && g_slow.byCause[i] && (best == SlowCauses || g_slow.byCause[i] > g_slow.byCause[best]))
            best = i;
        }

        if (best == SlowCauses)
          break;

        used[best] = true;
        causes += str::format(causes.empty() ? "" : ",", vrStatsSlowKey(best), ":", g_slow.byCause[best]);
      }

      std::string s = str::format("VR: Stats slow: win=", num(win), " slow=", g_slow.count, " logged=", g_slow.logged, " over50=", g_slow.over50,
        " over100=", g_slow.over100, " worst_ms=", g_slow.count ? num(g_slow.worst, 1) : std::string("-"), " session_slow=", g_slowSession,
        " causes=", causes.empty() ? std::string("-") : causes, " over_period=", kVal(VrStatK::OverPeriod));
      g_slow = SlowWindow();
      return s;
    }

    // 'VR: Event hitch' with block=game: which part of the game's (the game's-part spike line's facts of the same frame)
    std::string gameSpikeKeys() {
      if (!g_spike.fresh)
        return " game_part=no_spike_line";

      const char* t = g_spike.top;
      auto has = [t] (const char* what) { return std::strstr(t, what) != nullptr; };
      const char* part = "other";

      if (g_spike.cellChanged)
        part = "loading_cell";
      else if (g_spike.readKb >= 256)
        part = "file_reads";
      else if (!t[0])
        part = g_spike.faults > 2000 ? "page_faults" : "unknown";
      else if (has("main loop to the next OnIdle"))
        part = "between_frames";
      else if (has("UpdatePlayer"))
        part = "player";
      else if (has("Havok") || has("havok") || has("physics") || has("bhk"))
        part = "physics";
      else if (has("Script") || has("script"))
        part = "scripts";
      else if (has("AI"))
        part = "ai";
      else if (has("Anim") || has("anim"))
        part = "animation";
      else if (has("occlusion") || has("visibility") || has("cull"))
        part = "culling";
      else if (has("oad") || has("queued") || has("Queued"))
        part = "loading";

      // the top step's text as one token
      char top[96] = { };
      uint32_t n = 0;
      bool under = false;

      for (const char* c = t; *c && n + 1 < sizeof(top); c++) {
        bool keep = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.';

        if (keep) {
          top[n++] = *c;
          under = false;
        } else if (!under && n) {
          top[n++] = '_';
          under = true;
        }
      }

      while (n && top[n - 1] == '_')
        top[--n] = 0;

      return str::format(" game_part=", part, " game_reads=", g_spike.reads, " game_read_kb=", g_spike.readKb, " game_faults=", g_spike.faults,
        " game_busy_pct=", g_spike.busy >= 0 ? str::format(g_spike.busy) : std::string("-"), " cell_changed=", g_spike.cellChanged ? 1 : 0,
        " game_top=", n ? std::string(top) : std::string("-"));
    }

    // the player's cell: an interior (TESObjectCELL +0x24 bit 0; fnv-decomp TESObjectCELL::IsCellInterior @0x00425fd0)
    std::string interiorKey() {
      uint8_t flags = 0;

      if (!g_cellPtr || !readAt(g_cellPtr + 0x24, flags))
        return "-";

      return (flags & 1) ? "1" : "0";
    }

    // the player in combat (Actor::IsInCombat 0x00493BB0, as vr_npc_voice.cpp calls it; its call site at 0x00977D73 checked once)
    // 06/12 (perf, fps-na-morte: 17-23 fps in the death camera, no window marked as dead): the player's life state (Actor +0x108: 0 alive,
    // 1 dying, 2 dead, 3 unconscious ...) at the window's end; '-' without a player
    std::string lifeKey() {
      uintptr_t me = player();

      if (!me || !VrGameMemory::readable(me + VrGame::ActorLifeState, 4))
        return "-";

      return str::format(*reinterpret_cast<const uint32_t*>(me + VrGame::ActorLifeState));
    }

    std::string combatKey() {
      constexpr uintptr_t IsInCombatCallSite = 0x00977D73, IsInCombat = 0x00493BB0;
      using TestFn = bool (__fastcall*)(uint8_t* actor, void* unused);
      static int ok = -1;

      if (ok < 0)
        ok = VrGameMemory::callsTo(IsInCombatCallSite, IsInCombat) ? 1 : 0;

      uintptr_t me = player();

      if (!ok || !me)
        return "-";

      return reinterpret_cast<TestFn>(IsInCombat)(reinterpret_cast<uint8_t*>(me), nullptr) ? "1" : "0";
    }

    // 05/12 round 6 (perf-0512; 052225: the free 32-bit space 1174 -> 754 MB in 10 min of flight, all of it the process's private commit, 38-41 MB
    // a minute in 052153 / 052146 / 052225; the crash at 69 MB free): the free space's slope and the guard (d3d9.vrLowMemoryMb)
    double   g_lowMemoryMb = 400.0;
    uint32_t g_lowMemoryStage = 0;
    double   g_freeRing[12] = { };
    int64_t  g_freeRingAt[12] = { };
    uint32_t g_freeRingN = 0;

    using HudMessageFn = uint32_t (__cdecl*)(const char* text, uint32_t emotion, const char* image, const char* sound, float time, uint32_t instant);

    void hudNotice(const char* text) {
      static const uint8_t Prologue[] = { 0x55, 0x8B, 0xEC };
      static int ok = -1;

      if (ok < 0)
        ok = VrGameMemory::matches(VrGame::ShowHudMessage, VrGame::ShowHudMessagePrologue, sizeof(VrGame::ShowHudMessagePrologue)) ? 1 : 0;

      (void) Prologue;

      if (ok)
        reinterpret_cast<HudMessageFn>(VrGame::ShowHudMessage)(text, VrGame::HudMessageSad, nullptr, nullptr, 6.0f, 0);
    }

    // the free space's change a minute over the last ~60 s (12 windows), and the minutes to 100 MB at that rate
    std::string freeSlopeKeys(double freeMb, int64_t now, double& perMin) {
      uint32_t at = g_freeRingN % 12;
      uint32_t oldest = g_freeRingN >= 12 ? at : 0;
      perMin = 0.0;
      bool known = false;

      if (g_freeRingN > 0) {
        double minutes = qpcMs(now - g_freeRingAt[oldest]) / 60000.0;

        if (minutes > 0.4) {
          perMin = (freeMb - g_freeRing[oldest]) / minutes;
          known = true;
        }
      }

      g_freeRing[at] = freeMb;
      g_freeRingAt[at] = now;
      g_freeRingN++;

      if (!known)
        return " free_mb_per_min=- minutes_left=-";

      return str::format(" free_mb_per_min=", num(perMin, 1), " minutes_left=", perMin < -1.0 ? num((freeMb - 100.0) / -perMin, 1) : std::string("-"));
    }

    // 06/12 round 18 (perf-0512): the game's PurgeCellBuffers as a MEASUREMENT (d3d9.vrMemoryPurge, default off)
    bool    g_purgeOn = false;
    double  g_purgeMb = 650.0;
    int64_t g_purgeLast = 0;
    std::atomic<bool> g_purgeQueued { false };

    void freeAndCommitted(double& freeMb, double& committedMb) {
      MEMORYSTATUSEX ms = { };
      ms.dwLength = sizeof(ms);
      PROCESS_MEMORY_COUNTERS_EX pmc = { };
      pmc.cb = sizeof(pmc);
      freeMb = GlobalMemoryStatusEx(&ms) ? double(ms.ullAvailVirtual) / 1048576.0 : -1.0;
      committedMb = GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)) ? double(pmc.PrivateUsage) / 1048576.0 : -1.0;
    }

    void purgeCheck(double freeMb, int64_t now, bool inCombat) {
      if (!g_purgeOn || freeMb <= 0.0 || freeMb > g_purgeMb || inCombat || g_purgeQueued.load())
        return;

      if (g_purgeLast && qpcMs(now - g_purgeLast) < 120000.0)
        return;

      g_purgeLast = now;
      g_purgeQueued = true;
      vrNvseRunOnMainLoop([] {
        constexpr uintptr_t PurgeCellBuffers = 0x005B6CD0;   // Cmd_PurgeCellBuffers_Execute (fnv-decomp): the console's 'pcb'
        double f0 = 0.0, c0 = 0.0, f1 = 0.0, c1 = 0.0;
        freeAndCommitted(f0, c0);
        int64_t from = qpc();
        reinterpret_cast<bool (__cdecl*)()>(PurgeCellBuffers)();
        double ms = qpcMs(qpc() - from);
        freeAndCommitted(f1, c1);
        Logger::info(str::format("VR: Memory purge: the game's PurgeCellBuffers ('pcb') in ", num(ms, 1), " ms: free 32-bit ", num(f0, 0), " -> ", num(f1, 0),
          " MB, committed ", num(c0, 0), " -> ", num(c1, 0), " MB (d3d9.vrMemoryPurge under ", num(g_purgeMb, 0), " MB free; a measurement)"));
        vrStatsEvent("memory_purge", str::format("ms=", num(ms, 1), " free_before=", num(f0, 0), " free_after=", num(f1, 0), " committed_before=", num(c0, 0),
          " committed_after=", num(c1, 0)));
        g_purgeQueued = false;
      }, "the memory purge (d3d9.vrMemoryPurge)");
    }

    void lowMemoryCheck(double freeMb, double perMin) {
      if (g_lowMemoryMb <= 0.0)
        return;

      uint32_t stage = freeMb < g_lowMemoryMb * 0.5 ? 2 : freeMb < g_lowMemoryMb ? 1 : 0;

      // back over the line by 100 MB: armed again
      if (stage == 0 && freeMb > g_lowMemoryMb + 100.0)
        g_lowMemoryStage = 0;

      if (stage <= g_lowMemoryStage)
        return;

      g_lowMemoryStage = stage;
      double wav = vrAudioWaveCacheDrop();
      Logger::warn(str::format("VR: Low memory: ", num(freeMb, 0), " MB of the 32-bit space free (d3d9.vrLowMemoryMb ", num(g_lowMemoryMb, 0), ", ",
        stage == 2 ? "CRITICAL" : "low", "), changing ", num(perMin, 1), " MB a minute; our WAV cache (", num(wav, 1),
        " MB) let go; the game's own heap is what grows (cells, travel): save the game", stage == 2 ? " and restart it" : ""));
      vrStatsEvent("low_memory", str::format("free_mb=", num(freeMb, 0), " stage=", stage, " free_mb_per_min=", num(perMin, 1), " wav_mb=", num(wav, 1)));
      hudNotice(stage == 2 ? "FNVVR: memoria quase no fim - salve e reinicie o jogo / memory almost gone - save and restart"
                           : "FNVVR: pouca memoria livre - salve o jogo / low memory - save the game");
    }

    // 05/12 round 7 (perf-0512; the dashboard's fix tracker: a saved log did not say which DLL wrote it): our file's SHA-256, by a worker
    char        g_dllSha[16] = { };      // 12 hex + 0, written once by the worker before g_dllShaDone
    std::atomic<bool> g_dllShaDone { false };
    char        g_dllLine[200] = { };

    struct Sha256 {
      uint32_t h[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
      uint8_t  block[64] = { };
      uint32_t used = 0;
      uint64_t bits = 0;

      static uint32_t ror(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

      void compress(const uint8_t* p) {
        static const uint32_t K[64] = {
          0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
          0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
          0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
          0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
          0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
          0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
        uint32_t w[64];

        for (uint32_t i = 0; i < 16; i++)
          w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) | (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);

        for (uint32_t i = 16; i < 64; i++) {
          uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
          uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
          w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];

        for (uint32_t i = 0; i < 64; i++) {
          uint32_t t1 = hh + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
          uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
          hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }

        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
      }

      void add(const uint8_t* p, size_t n) {
        bits += uint64_t(n) * 8;

        while (n) {
          size_t take = std::min<size_t>(64 - used, n);
          std::memcpy(block + used, p, take);
          used += uint32_t(take);
          p += take;
          n -= take;

          if (used == 64) {
            compress(block);
            used = 0;
          }
        }
      }

      void finish(uint8_t out[32]) {
        uint64_t total = bits;
        uint8_t pad = 0x80;
        add(&pad, 1);
        uint8_t zero = 0;

        while (used != 56)
          add(&zero, 1);

        uint8_t len[8];

        for (uint32_t i = 0; i < 8; i++)
          len[i] = uint8_t(total >> (56 - 8 * i));

        add(len, 8);

        for (uint32_t i = 0; i < 8; i++) {
          out[i * 4] = uint8_t(h[i] >> 24); out[i * 4 + 1] = uint8_t(h[i] >> 16); out[i * 4 + 2] = uint8_t(h[i] >> 8); out[i * 4 + 3] = uint8_t(h[i]);
        }
      }
    };

    DWORD WINAPI dllShaWorker(void*) {
      LARGE_INTEGER from, to, freq;
      QueryPerformanceCounter(&from);
      HMODULE self = nullptr;
      wchar_t path[MAX_PATH] = { };

      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&dllShaWorker), &self) || !GetModuleFileNameW(self, path, MAX_PATH)) {
        Logger::warn("VR: FNVVR DLL: its own file not found (no sha256)");
        return 0;
      }

      HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);

      if (h == INVALID_HANDLE_VALUE) {
        Logger::warn("VR: FNVVR DLL: its own file not opened (no sha256)");
        return 0;
      }

      Sha256 sha;
      std::vector<uint8_t> buffer(1u << 20);
      uint64_t size = 0;
      DWORD got = 0;

      while (ReadFile(h, buffer.data(), DWORD(buffer.size()), &got, nullptr) && got) {
        sha.add(buffer.data(), got);
        size += got;
      }

      CloseHandle(h);
      uint8_t out[32];
      sha.finish(out);
      static const char Hex[] = "0123456789abcdef";

      for (uint32_t i = 0; i < 6; i++) {
        g_dllSha[i * 2] = Hex[out[i] >> 4];
        g_dllSha[i * 2 + 1] = Hex[out[i] & 15];
      }

      g_dllSha[12] = 0;
      QueryPerformanceCounter(&to);
      QueryPerformanceFrequency(&freq);
      std::snprintf(g_dllLine, sizeof(g_dllLine), "sha256 %s (%llu bytes, built %s %s)", g_dllSha, static_cast<unsigned long long>(size), __DATE__, __TIME__);
      g_dllShaDone = true;
      Logger::info(str::format("VR: FNVVR DLL: ", g_dllLine, "; hashed by a worker in ", double(to.QuadPart - from.QuadPart) * 1000.0 / double(freq.QuadPart), " ms"));
      return 0;
    }

    // 05/12 round 8 (perf-0512): the GPU's time of each pass of each eye (vrStatsGpuStageBegin / End), a set per frame beside the eyes' set
    constexpr uint32_t GpuStages = 6;
    const char* const GpuStageKeys[GpuStages] = { "shadow", "water", "scene", "first", "imagespace", "copy" };
    constexpr uint32_t PassPairs = 24;

    struct PassSet {
      IDirect3DQuery9* q[PassPairs * 2] = { };
      uint8_t          stage[PassPairs] = { };
      bool             ended[PassPairs] = { };
      uint32_t         used = 0;
    };

    PassSet           g_passSet[4];
    IDirect3DDevice9* g_gpuDevice = nullptr;
    bool              g_gpuFrameOpen = false;
    double            g_stageMs[GpuStages] = { };
    uint32_t          g_stageFrames = 0, g_stageMissed = 0;

    void passHarvest(PassSet& set) {
      uint32_t used = set.used;
      set.used = 0;

      if (!used || !g_gpuFreq)
        return;

      double ms[GpuStages] = { };

      for (uint32_t k = 0; k < used; k++) {
        if (!set.ended[k])
          continue;

        UINT64 a = 0, b = 0;

        if (set.q[k * 2]->GetData(&a, sizeof(a), 0) != S_OK || set.q[k * 2 + 1]->GetData(&b, sizeof(b), 0) != S_OK) {
          g_stageMissed++;
          return;
        }

        if (b >= a && set.stage[k] < GpuStages)
          ms[set.stage[k]] += double(b - a) * 1000.0 / double(g_gpuFreq);
      }

      for (uint32_t s = 0; s < GpuStages; s++)
        g_stageMs[s] += ms[s];

      g_stageFrames++;
    }

    // the estimate's data: per situation (0 on foot, 1 a vehicle) the last 36 windows (3 min) of this session
    struct EstimateWindow { double fixed = 0.0, scaling = 0.0, cpu = 0.0, area = 0.0; };
    std::vector<EstimateWindow> g_est[2];
    EstimateWindow g_estSaved[2];
    uint32_t       g_estSavedN[2] = { };
    bool           g_estLoaded = false;
    uint32_t       g_estWrites = 0;

    float vrRenderScaleInUseLocal() { return vrRenderScaleInUse(); }
    bool vrOptionsMenuEnglishLocal() { return vrOptionsMenuEnglish(); }

    std::string estimatePath() {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string dir = exe;
      return dir.substr(0, dir.find_last_of("\\/") + 1) + "fnvvr\\gpu_estimate.txt";
    }

    double medianOf(std::vector<double> v) {
      if (v.empty())
        return 0.0;

      std::sort(v.begin(), v.end());
      return v[v.size() / 2];
    }

    EstimateWindow estimateOf(uint32_t situation, uint32_t& windows) {
      const auto& list = g_est[situation];
      windows = uint32_t(list.size());
      EstimateWindow e;

      if (list.size() < 12) {
        windows = g_estSavedN[situation];
        return g_estSaved[situation];
      }

      std::vector<double> f, s, c, a;

      for (const auto& w : list) {
        f.push_back(w.fixed);
        s.push_back(w.scaling);
        c.push_back(w.cpu);
        a.push_back(w.area);
      }

      e.fixed = medianOf(f);
      e.scaling = medianOf(s);
      e.cpu = medianOf(c);
      e.area = medianOf(a);
      return e;
    }

    void saveEstimate() {
      FILE* file = std::fopen(estimatePath().c_str(), "w");

      if (!file)
        return;

      std::fprintf(file, "# FNVVR: the GPU's frame split and the CPU without waits, medians of the last minutes (perf-0512 round 8)\n");

      for (uint32_t s = 0; s < 2; s++) {
        uint32_t n = 0;
        EstimateWindow e = estimateOf(s, n);

        if (n)
          std::fprintf(file, "%s %.3f %.3f %.3f %.2f %u\n", s ? "vehicle" : "foot", e.fixed, e.scaling, e.cpu, e.area, n);
      }

      std::fclose(file);
    }

    void loadEstimate() {
      g_estLoaded = true;
      FILE* file = std::fopen(estimatePath().c_str(), "r");

      if (!file)
        return;

      char line[200];

      while (std::fgets(line, sizeof(line), file)) {
        char name[16] = { };
        EstimateWindow e;
        unsigned n = 0;

        if (std::sscanf(line, "%15s %lf %lf %lf %lf %u", name, &e.fixed, &e.scaling, &e.cpu, &e.area, &n) == 6 && n && e.area > 0.0) {
          uint32_t s = std::strcmp(name, "vehicle") ? 0 : 1;
          g_estSaved[s] = e;
          g_estSavedN[s] = n;
        }
      }

      std::fclose(file);
    }

    // 'VR: Stats gpu': read before the frame line resets the eyes' sums
    std::string gpuLine(double win, const Window_& w, double presentWaitMs) {
      double f = std::max(1u, w.frames);
      uint32_t n = g_stageFrames;
      double stage[GpuStages];

      for (uint32_t s = 0; s < GpuStages; s++)
        stage[s] = n ? g_stageMs[s] / n : 0.0;

      bool eyesKnown = g_gpuOn && !g_gpuBroken && g_gpuTimed;
      double eyes = eyesKnown ? (g_gpuEye[0] + g_gpuEye[1]) / g_gpuTimed : 0.0;
      double after = eyesKnown ? g_gpuAfter / g_gpuTimed : 0.0;
      double passes = 0.0;

      for (uint32_t s = 0; s < GpuStages; s++)
        passes += stage[s];

      double other = std::max(0.0, eyes - passes);
      // 06/12 round 14 (perf-0512): paced by the runtime's wait (SSW half rate), the after-eyes pair spans the wait to the next flush: not work
      const bool paced = w.sections[13] / f > 5.0;
      double fixed = stage[0] + stage[1] + (paced ? 0.0 : after);
      double scaling = stage[2] + stage[3] + stage[4] + stage[5] + other;
      float side = vrRenderScaleInUseLocal();
      double area = double(side) * double(side) * 100.0;

      // the CPU's frame without its waits: the game's part + ours + the eyes' CPU, less the present's wait for the GPU
      double ours = 0.0;

      for (uint32_t i = 0; i < 15; i++) {
        if (i != 13)
          ours += w.sections[i];
      }

      double cpu = (w.game + ours) / f - presentWaitMs;
      std::string line;

      if (!n || !eyesKnown) {
        line = str::format("VR: Stats gpu: win=", num(win), " frames=0 shadow_ms=- water_ms=- scene_ms=- first_ms=- imagespace_ms=- copy_ms=- eye_other_ms=- after_eyes_ms=- fixed_ms=- scaling_ms=- cpu_nowait_ms=", num(cpu),
          " area_pct=", num(area, 0), " missed=", g_stageMissed);
      } else {
        line = str::format("VR: Stats gpu: win=", num(win), " frames=", n);

        for (uint32_t s = 0; s < GpuStages; s++)
          line += str::format(" ", GpuStageKeys[s], "_ms=", num(stage[s]));

        line += str::format(" eye_other_ms=", num(other), " after_eyes_ms=", num(after), " after_eyes_paced=", paced ? 1 : 0, " fixed_ms=", num(fixed), " scaling_ms=", num(scaling),
          " cpu_nowait_ms=", num(cpu), " area_pct=", num(area, 0), " missed=", g_stageMissed);

        // the estimate's window (a situation: any vehicle seat or on foot)
        bool vehicle = g_was[0] || g_was[1] || g_was[2] || g_was[3] || g_was[4];
        auto& list = g_est[vehicle ? 1 : 0];
        list.push_back({ fixed, scaling, cpu, area });

        if (list.size() > 36)
          list.erase(list.begin());

        if (++g_estWrites % 12 == 0)
          saveEstimate();
      }

      for (double& v : g_stageMs)
        v = 0.0;

      g_stageFrames = 0;
      g_stageMissed = 0;
      return line;
    }

    // 05/12 round 11 (perf-0512): the areas' counters, seconds and the player's shots by weapon
    std::mutex g_kLock;
    double     g_k[uint32_t(VrStatK::Count)] = { };
    bool       g_kSeen[uint32_t(VrStatK::Count)] = { };
    double     g_meleeMissMin = -1.0;
    std::map<uint32_t, uint32_t> g_shotsByWeapon;
    double     g_seatedS = 0.0, g_pipBoyS = 0.0, g_scopeS = 0.0, g_menuS = 0.0;
    bool       g_scopeWas = false;
    int64_t    g_scopeSince = 0;

    std::string kVal(VrStatK key) {
      uint32_t i = uint32_t(key);
      return g_kSeen[i] ? num(g_k[i], 0) : std::string("-");
    }

    void kReset() {
      for (double& v : g_k)
        v = 0.0;

      g_meleeMissMin = -1.0;
      g_shotsByWeapon.clear();
      g_seatedS = g_pipBoyS = g_scopeS = g_menuS = 0.0;
    }

    struct BodyMapCountsLocal { uint32_t pieces, pages, total, built, released, evicted, refused; };

    // 06/12 round 19 (perf-0512): the aircraft reach's step and the seconds at each step in the window
    std::string airReachKeys() {
      int32_t step = 0;
      double s[3] = { };
      vrRideAirReachTake(step, s);
      return str::format(" air_reach_step=", step, " air_reach_s0=", num(s[0], 1), " air_reach_s1=", num(s[1], 1), " air_reach_s2=", num(s[2], 1));
    }

    // 06/12 round 20 (perf-0512): the game's streaming steps a frame (UpdateCurrentGridCell, IOManager::UpdateQueue, UpdatePlayer)
    double   g_streamLast[3] = { -1.0, -1.0, -1.0 };
    double   g_streamSum[3] = { }, g_streamMost[3] = { };
    uint32_t g_readAheadSeen = 0;

    std::atomic<uint32_t> g_cullFlips { 0 };   // 06/12 round 22 (perf-0512)

    // 06/12 round 21 (perf-0512): the game's exterior cell buffer, TES+0x3C (pExteriorBuffer, fnv-decomp include/TES.h), its length the
    // value of uExterior Cell Buffer (0x011C3C90 +4; the game raises it to (uGridsToLoad + 1)^2), TES = *(0x011DEA10). Sampled 4 times a
    // second: the cells in it (the window's most) and the ones gone from it since the last sample (dropped). Pointers compared only.
    uintptr_t g_bufSeen[128] = { };
    uint32_t  g_bufSeenN = 0, g_bufSize = 0, g_bufUsedMost = 0, g_bufDropped = 0;
    int64_t   g_bufAt = 0;

    // 06/12 round 22: read with ReadProcessMemory (VirtualQuery is 0.07-0.16 ms a call in this process); the attached cells are the buffer's
    // first uGridsToLoad^2 places (TES::AddToExteriorBuffer 0x00454E70 puts attached / attaching cells first, the others after them);
    // one that leaves them and is not attached (TESObjectCELL +0x26 != 6) = detached, 'ahead' when its middle lies within 60 degrees of
    // the player's heading (TESObjectREFR +0x2C) seen from the player; a cell's grid x, y (exterior data at +0x48) read once when it arrives
    bool rpm(uintptr_t at, void* out, size_t n) {
      SIZE_T got = 0;
      return at && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(at), out, n, &got) && got == n;
    }

    struct BufCell { uintptr_t cell; int32_t x, y; bool has; };
    BufCell  g_attPrev[128];
    uint32_t g_attPrevN = 0, g_detached = 0, g_detachedAhead = 0;
    bool     g_attKnown = false;

    void cellBufferSample() {
      int64_t now = qpc();

      if (g_bufAt && qpcMs(now - g_bufAt) < 250.0)
        return;

      g_bufAt = now;
      uintptr_t tes = 0, arr = 0;
      uint32_t size = 0, grids = 0;
      uintptr_t cells[128];

      if (!rpm(0x011DEA10, &tes, 4) || !tes || !rpm(tes + 0x3C, &arr, 4) || !arr || !rpm(0x011C3C90 + 4, &size, 4)
       || size == 0 || size > 128 || !rpm(arr, cells, size * 4) || !rpm(0x011C63CC + 4, &grids, 4) || grids == 0 || grids > 11) {
        g_bufSeenN = 0;
        g_attKnown = false;
        return;
      }

      // the attached part and the cells that left it
      uint32_t attachedN = std::min(size, grids * grids);
      BufCell att[128];
      uint32_t attN = 0;

      for (uint32_t i = 0; i < attachedN; i++) {
        if (!cells[i])
          continue;

        BufCell c { cells[i], 0, 0, false };

        for (uint32_t j = 0; j < g_attPrevN; j++) {
          if (g_attPrev[j].cell == c.cell) {
            c = g_attPrev[j];
            break;
          }
        }

        if (!c.has) {
          uint8_t flags = 0;
          uintptr_t ext = 0;
          int32_t xy[2] = { };

          if (rpm(c.cell + 0x24, &flags, 1) && !(flags & 1) && rpm(c.cell + 0x48, &ext, 4) && ext && rpm(ext, xy, 8)) {
            c.x = xy[0];
            c.y = xy[1];
            c.has = true;
          }
        }

        att[attN++] = c;
      }

      if (g_attKnown) {
        uintptr_t player = 0;
        float rz = 0.0f, pos[3] = { };
        bool hasPlayer = rpm(0x011DEA3C, &player, 4) && player && rpm(player + 0x2C, &rz, 4) && rpm(player + 0x30, pos, 12);

        for (uint32_t j = 0; j < g_attPrevN; j++) {
          const BufCell& p = g_attPrev[j];
          bool stays = false, inBuffer = false;

          for (uint32_t i = 0; i < attN && !stays; i++)
            stays = att[i].cell == p.cell;

          if (stays)
            continue;

          for (uint32_t i = 0; i < size && !inBuffer; i++)
            inBuffer = cells[i] == p.cell;

          uint8_t state = 0;

          // still in the buffer: read (the game's thread holds it); out of it: gone, counted without reading it
          if (inBuffer && rpm(p.cell + 0x26, &state, 1) && state == 6)
            continue;

          g_detached++;

          if (hasPlayer && p.has) {
            float dx = (float(p.x) + 0.5f) * 4096.0f - pos[0], dy = (float(p.y) + 0.5f) * 4096.0f - pos[1];
            float len = std::sqrt(dx * dx + dy * dy);

            if (len > 1.0f && (dx * std::sin(rz) + dy * std::cos(rz)) / len > 0.5f)
              g_detachedAhead++;
          }
        }
      }

      std::memcpy(g_attPrev, att, sizeof(BufCell) * attN);
      g_attPrevN = attN;
      g_attKnown = true;

      uint32_t used = 0;

      for (uint32_t i = 0; i < size; i++)
        used += cells[i] ? 1 : 0;

      for (uint32_t i = 0; i < g_bufSeenN; i++) {
        bool still = false;

        for (uint32_t j = 0; j < size && !still; j++)
          still = cells[j] == g_bufSeen[i];

        g_bufDropped += still ? 0 : 1;
      }

      g_bufSeenN = 0;

      for (uint32_t i = 0; i < size; i++) {
        if (cells[i])
          g_bufSeen[g_bufSeenN++] = cells[i];
      }

      g_bufSize = size;
      g_bufUsedMost = std::max(g_bufUsedMost, used);
    }

    void streamFrame() {
      static const VrPerf Steps[3] = { VrPerf::IdleGridCell, VrPerf::IdleIoQueue, VrPerf::IdleUpdatePlayer };

      for (uint32_t i = 0; i < 3; i++) {
        double ms = 0.0;
        uint32_t hits = 0;
        vrPerfStepTotal(Steps[i], ms, hits);

        if (g_streamLast[i] >= 0.0 && ms >= g_streamLast[i]) {
          double d = ms - g_streamLast[i];
          g_streamSum[i] += d;
          g_streamMost[i] = std::max(g_streamMost[i], d);
        }

        g_streamLast[i] = ms;
      }
    }

    std::string streamKeys(double f) {
      static const char* const Names[3] = { "stream_grid", "stream_io", "stream_player" };
      std::string s;

      for (uint32_t i = 0; i < 3; i++) {
        s += str::format(" ", Names[i], "_ms=", num(g_streamSum[i] / f, 3), " ", Names[i], "_ms_max=", num(g_streamMost[i], 1));
        g_streamSum[i] = g_streamMost[i] = 0.0;
      }

      uint32_t queued = vrRideReadAheadTake();
      // 06/12 round 21 (perf-0512): the game's exterior cell buffer: entries in use (the window's most), its length, cells that left it
      std::string buffer = g_bufSize ? str::format(" cell_buffer_used=", g_bufUsedMost, " cell_buffer_size=", g_bufSize, " cell_buffer_dropped=", g_bufDropped)
        : std::string(" cell_buffer_used=- cell_buffer_size=- cell_buffer_dropped=-");
      g_bufUsedMost = 0;
      g_bufDropped = 0;
      // 06/12 round 22 (perf-0512): attached cells that left the grid (ahead of the player's heading), the game's waits for the player's
      // new cell (PlayerCharacter::Update -> IOManager::LoadQueuedPriority), the visibility base's switches, the aircraft reach's steps
      uint32_t waits = 0, skipped = 0;
      double waitMs = 0.0, waitMost = 0.0;
      vrRideCellWaitTake(waits, waitMs, waitMost, skipped);
      buffer += str::format(" cell_detached=", g_detached, " cell_detached_ahead=", g_detachedAhead, " cell_waits=", waits, " cell_wait_ms=", num(waitMs, 1),
        " cell_wait_ms_max=", num(waitMost, 1), " cell_waits_skipped=", skipped, " cull_flips=", g_cullFlips.exchange(0),
        " air_reach_changes=", vrRideAirReachChangesTake());
      g_detached = 0;
      g_detachedAhead = 0;
      return s + str::format(" read_ahead_queued=", queued) + buffer;
    }

    // 06/12 round 12 (perf-0512): the precise vehicle the player is in, its seat and view
    std::string vehicleKeys() {
      static const char* const Cars[5] = { "foot", "car_barbie", "car_buggy", "tank_cannon", "tank_aa" };
      static const char* const Rides[5] = { "foot", "ride_ground", "ride_air", "ride_water", "ride_mount" };
      std::string vehicle = "foot", seat = "-", third = "-";

      if (uint32_t car = vrOwnCarSeatedKind()) {
        vehicle = car < 5 ? Cars[car] : "car";
        seat = std::to_string(vrOwnCarSeatIndexNow());
        third = vrOwnCarThirdNow() ? "1" : "0";
      } else if (uint32_t air = vrAircraftKindNow()) {
        if (air == 1)
          vehicle = "plane_p51";
        else if (air == 2)
          vehicle = "plane_bronco";
        else {
          uint32_t model = vrOptionsVertibirdModel();
          // 06/12 round 14: every model of the menu's 'Vertibird: modelo'
          static const char* const Models[15] = { "vertibird", "vertibird_mcassador_escura", "vertibird_mcassador_classica", "vertibird_mcassador_x17",
            "vertibird_mcassador_branca", "vertibird_falcao_branco", "vertibird_falcao_mata", "vertibird_falcao_urbano", "heli_gazelle", "heli_alouette2",
            "heli_trotterfly", "heli_shark", "heli_littlebird", "heli_apache", "jet_vtol" };
          vehicle = model < 15 ? Models[model] : "vertibird_model" + std::to_string(model);
        }

        seat = "0";
        third = vrAircraftCockpitView() ? "0" : "1";
      } else if (g_was[3]) {
        vehicle = "titan";
        third = vrTitanThirdViewNow() ? "1" : "0";   // 06/12: the Titan's own view (A), not the game's
      } else if (g_was[4]) {
        vehicle = "creature";
      } else if (int32_t ride = vrDrivablesKindNow()) {
        vehicle = ride > 0 && ride < 5 ? Rides[ride] : "ride";
      }

      return str::format(" vehicle=", vehicle, " seat=", seat, " third_person=", third);
    }

    // 06/12 round 18 (perf-0512): our work in the offscreen hook (the always-on Pip-Boy, the menu capture, BT's console)
    std::string oursKeys(double f) {
      double ms = 0.0, most = 0.0;
      vrOffscreenOursTake(ms, most);
      return str::format(" offscreen_ours_ms=", num(ms / f, 3), " offscreen_ours_ms_max=", num(most));
    }

    // 07/12 (perf0712b, d3d9.vrOffscreenUiSplit): the window's worst UpdateOffscreenInterface call in pieces (ms; '-' with no call site timed):
    // LastMinuteUpdate (lmu), in it the AI threads' wait (ai_wait), Tile::UpdateAll (tiles), UpdateTileModels (tile_models); the menu's draw = the rest
    std::string splitKeys() {
      double worst = 0.0, lmu = 0.0, wait = 0.0, tiles = 0.0, models = 0.0, draw = 0.0;
      uint32_t sites = 0;
      vrOffscreenUiSplitTake(worst, lmu, wait, tiles, models, draw, sites);

      if (!sites)
        return " offscreen_split_ms=- offscreen_split_lmu_ms=- offscreen_split_ai_wait_ms=- offscreen_split_tiles_ms=- offscreen_split_tile_models_ms=- offscreen_split_draw_ms=-";

      return str::format(" offscreen_split_ms=", num(worst), " offscreen_split_lmu_ms=", num(lmu), " offscreen_split_ai_wait_ms=", num(wait),
        " offscreen_split_tiles_ms=", num(tiles), " offscreen_split_tile_models_ms=", num(models), " offscreen_split_draw_ms=", num(draw));
    }

    // 06/12 round 15 (perf-0512): the shadows in Stats draw
    std::string shadowKeys(const Window_& w, double f) {
      // 06/12 round 16 (perf-0512): renamed - the pass is DrawWorld_UpdateOffscreenBuffers (actor shadows only when the game draws them; the
      // offscreen interface always), the list is the world shadow scene node's lights (every scene light)
      uint32_t count = 0, inView = 0, uiCalls = 0;
      double uiMs = 0.0, uiMost = 0.0;
      vrShadowLightCounts(count, inView);
      vrOffscreenUiTake(uiMs, uiMost, uiCalls);
      return str::format(" scene_lights=", count, " scene_lights_view=", inView, " offscreen_pass_ms=", num(w.shadowMs / f, 3), " offscreen_pass_ms_max=", num(w.shadowMost),
        " offscreen_ui_ms=", num(uiMs / f, 3), " offscreen_ui_ms_max=", num(uiMost), " offscreen_ui_calls=", uiCalls,
        oursKeys(f), splitKeys());
    }

    // 06/12 round 19 (perf-0512): the GPU's idle share over the last ~second (DXVK's idle ticks, read twice a second)
    double  g_gpuIdleRecent = -1.0;
    int64_t g_gpuIdleAt = 0;
    uint64_t g_gpuIdleTicks0 = 0;

    void gpuIdleSample(IDirect3DDevice9* device, int64_t now) {
      if (!device || (g_gpuIdleAt && qpcMs(now - g_gpuIdleAt) < 500.0))
        return;

      uint64_t idle = static_cast<D3D9DeviceEx*>(device)->GetDXVKDevice()->getStatCounters().getCtr(DxvkStatCounter::GpuIdleTicks);

      if (g_gpuIdleAt) {
        double us = qpcMs(now - g_gpuIdleAt) * 1000.0;
        double pct = us > 0.0 ? 100.0 * double(idle - g_gpuIdleTicks0) / us : -1.0;
        g_gpuIdleRecent = g_gpuIdleRecent < 0.0 ? pct : g_gpuIdleRecent * 0.5 + pct * 0.5;
      }

      g_gpuIdleAt = now;
      g_gpuIdleTicks0 = idle;
    }

    void emit(IDirect3DDevice9* device, int64_t now) {
      Window_& w = g_w;
      double win = qpcMs(now - w.from) / 1000.0;
      double f = std::max(1u, w.frames);
      int64_t tickFrom = qpc();

      // ---- frame
      uint64_t fresh = 0, repeat = 0;
      vrOpenXrSlotTotals(fresh, repeat);
      uint64_t dFresh = fresh - w.fresh0, dRepeat = repeat - w.repeat0;
      int64_t latency = vrPerfWaitTotalTicks(VrPerfWaitKind::FrameLatency), cs = vrPerfWaitTotalTicks(VrPerfWaitKind::CsThread);
      bool waits = vrPerfWaitsMeasured();
      double ours = 0.0;

      for (uint32_t i = 0; i < 15; i++) {
        if (i != 5 && i != 13)
          ours += w.sections[i];
      }

      std::string gpuLineText = gpuLine(win, w, waits ? qpcMs(latency - w.waitLatency0) / f : 0.0);   // 05/12 round 8
      std::string frameLine = str::format("VR: Stats frame: win=", num(win), " frames=", w.frames, " fps=", num(w.frames / std::max(0.001, win), 1),
        " ms_avg=", num(w.sumMs / f), " ms_p50=", num(percentile(w.hist, w.frames, 0.50)), " ms_p95=", num(percentile(w.hist, w.frames, 0.95)),
        " ms_p99=", num(percentile(w.hist, w.frames, 0.99)), " ms_max=", num(w.mostMs), " over14=", w.over14, " over20=", w.over20, " over40=", w.over40,
        " slots_new=", dFresh + dRepeat ? str::format(dFresh) : std::string("-"), " repeated=", dFresh + dRepeat ? str::format(dRepeat) : std::string("-"),
        " repeated_pct=", dFresh + dRepeat ? num(100.0 * double(dRepeat) / double(dFresh + dRepeat), 1) : std::string("-"),
        " cpu_main_ms=", num(w.game / f), " cpu_eyes_ms=", num(w.sections[5] / f), " cpu_ours_ms=", num(ours / f),
        " wait_runtime_ms=", num(w.sections[13] / f),
        " present_wait_ms=", waits ? num(qpcMs(latency - w.waitLatency0) / f) : std::string("-"),
        " cs_wait_ms=", waits ? num(qpcMs(cs - w.waitCs0) / f) : std::string("-"), gpuKeys());
      Logger::info(frameLine);
      Logger::info(gpuLineText);   // 05/12 round 8
      copyLine(g_lastFrameLine, sizeof(g_lastFrameLine), frameLine);
      // 05/12 round 5 (perf-0512): every slow frame by cause (past the 300 'Slow frame' lines)
      Logger::info(slowLine(win));
      w.fresh0 = fresh;
      w.repeat0 = repeat;
      w.waitLatency0 = latency;
      w.waitCs0 = cs;

      // ---- draw (DXVK's counters, read once a window)
      if (device) {
        const Rc<DxvkDevice>& dxvk = static_cast<D3D9DeviceEx*>(device)->GetDXVKDevice();
        DxvkStatCounters s = dxvk->getStatCounters();
        uint64_t draws = s.getCtr(DxvkStatCounter::CmdDrawCalls), passes = s.getCtr(DxvkStatCounter::CmdRenderPassCount);
        uint64_t submits = s.getCtr(DxvkStatCounter::QueueSubmitCount), barriers = s.getCtr(DxvkStatCounter::CmdBarrierCount);
        uint64_t pipes = s.getCtr(DxvkStatCounter::PipeCountGraphics), idle = s.getCtr(DxvkStatCounter::GpuIdleTicks);
        double idlePct = idle > w.idle0 ? 100.0 * double(idle - w.idle0) / (win * 1e6) : -1.0;
        uint32_t made[3];
        double madeMs[3];

        for (uint32_t k = 0; k < 3; k++) {
          made[k] = g_vrProbeCount[k] - w.probe0[k];
          madeMs[k] = g_vrProbeMs[k] - w.probeMs0[k];
          w.probe0[k] = g_vrProbeCount[k];
          w.probeMs0[k] = g_vrProbeMs[k];
        }

        Logger::info(str::format("VR: Stats draw: win=", num(win), " calls_frame=", num(double(draws - w.draws0) / f, 0),
          " calls_eye=", num(double(draws - w.draws0) / f / 2.0, 0), " render_passes_frame=", num(double(passes - w.passes0) / f, 1),
          " submits_frame=", num(double(submits - w.submits0) / f, 2), " barriers_frame=", num(double(barriers - w.barriers0) / f, 0),
          " pipelines_made=", pipes - w.pipes0, " tex_made=", made[0], " tex_made_ms=", num(madeMs[0]), " shaders_made=", made[2],
          " shaders_made_ms=", num(madeMs[2]), " readbacks=", made[1], " readbacks_ms=", num(madeMs[1]),
          " gpu_idle_pct=", idlePct >= 0.0 ? num(idlePct, 1) : std::string("-"), " tris_eye=- state_changes=- rt_switches=-", shadowKeys(w, f)));
        w.draws0 = draws;
        w.passes0 = passes;
        w.submits0 = submits;
        w.barriers0 = barriers;
        w.pipes0 = pipes;
        w.idle0 = idle;

        // ---- mem
        PROCESS_MEMORY_COUNTERS_EX pmc = { };
        pmc.cb = sizeof(pmc);
        bool hasPmc = GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
        MEMORYSTATUSEX ms = { };
        ms.dwLength = sizeof(ms);
        bool hasMs = GlobalMemoryStatusEx(&ms);
        const VkPhysicalDeviceMemoryProperties& props = dxvk->adapter()->memoryProperties();
        VkDeviceSize used = 0, allocated = 0, budget = 0;

        for (uint32_t h = 0; h < props.memoryHeapCount; h++) {
          if (!(props.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
            continue;

          DxvkMemoryStats m = dxvk->getMemoryStats(h);
          used += m.memoryUsed;
          allocated += m.memoryAllocated;
          budget += m.memoryBudget;
        }

        DWORD handles = 0;
        GetProcessHandleCount(GetCurrentProcess(), &handles);
        const double mb = 1.0 / (1024.0 * 1024.0);
        double freePerMin = 0.0;
        std::string slopeKeys = hasMs ? freeSlopeKeys(double(ms.ullAvailVirtual) * mb, now, freePerMin) : std::string(" free_mb_per_min=- minutes_left=-");
        std::string memLine = str::format("VR: Stats mem: win=", num(win), " committed_mb=", hasPmc ? num(double(pmc.PrivateUsage) * mb, 0) : std::string("-"),
          " working_mb=", hasPmc ? num(double(pmc.WorkingSetSize) * mb, 0) : std::string("-"),
          " free_mb=", hasMs ? num(double(ms.ullAvailVirtual) * mb, 0) : std::string("-"), " largest_mb=-",
          " vram_used_mb=", num(double(used) * mb, 0), " vram_alloc_mb=", num(double(allocated) * mb, 0),
          " vram_budget_mb=", budget ? num(double(budget) * mb, 0) : std::string("-"), " d3d_tex_mb=-", " handles=", handles, slopeKeys);

        if (hasMs) {
          lowMemoryCheck(double(ms.ullAvailVirtual) * mb, freePerMin);   // 05/12 round 6 (perf-0512)
          purgeCheck(double(ms.ullAvailVirtual) * mb, now, combatKey() == "1");   // 06/12 round 18 (in play: emit runs on in-game frames)
        }
        Logger::info(memLine);
        copyLine(g_lastMemLine, sizeof(g_lastMemLine), memLine);
      }

      // ---- npc (the high level's actors walked once a window)
      {
        int32_t levels[4] = { -1, -1, -1, -1 };
        uint32_t heads[4] = { }, tails[4] = { };

        for (uint32_t l = 0; l < 4; l++) {
          if (readAt(ProcessHeads + l * 4, heads[l]) && readAt(ProcessTails + l * 4, tails[l]) && tails[l] >= heads[l] && tails[l] - heads[l] < 100000)
            levels[l] = int32_t(tails[l] - heads[l]);
        }

        uintptr_t data = 0, me = player();
        VrVector3 at = { };
        bool hasMe = me && readAt(me + VrGame::RefLocation, at);
        int32_t nearby = 0, dead = 0, actors = 0, odd = 0, creatures = 0;

        if (levels[0] > 0 && levels[0] < 2000 && readAt(ProcessData, data) && data && hasMe) {
          for (uint32_t i = heads[0]; i < tails[0]; i++) {
            uintptr_t a = 0;
            uint8_t type = 0;
            VrVector3 p = { };
            uint32_t life = 0;

            if (!readAt(data + i * 4, a) || !a || !readAt(a + FormTypeAt, type) || (type != FormTypeCharacter && type != FormTypeCreature)) {
              odd++;
              continue;
            }

            actors++;
            creatures += type == FormTypeCreature ? 1 : 0;   // 05/12 round 11

            if (readAt(a + VrGame::RefLocation, p)) {
              float dx = p.x - at.x, dy = p.y - at.y, dz = p.z - at.z;

              if (std::sqrt(dx * dx + dy * dy + dz * dz) < 30.0f * VrGameUnitsPerMetre)
                nearby++;
            }

            if (readAt(a + VrGame::ActorLifeState, life) && life != 0)
              dead++;
          }
        }

        int32_t worldDecals = -1, skinDecals = -1;
        readAt(WorldDecalsAlive, worldDecals);
        readAt(SkinDecalsAlive, skinDecals);
        auto n = [] (int32_t v) { return v >= 0 ? str::format(v) : std::string("-"); };
        bool walked = actors > 0 || (levels[0] == 0);
        Logger::info(str::format("VR: Stats npc: win=", num(win), " high=", n(levels[0]), " mid_high=", n(levels[1]), " mid_low=", n(levels[2]),
          " low=", n(levels[3]), " alive_list=", n(listCount(ProcessLists + 0x80)), " near_30m=", walked ? n(nearby) : std::string("-"),
          " dead_high=", walked ? n(dead) : std::string("-"), " not_actor=", odd, " combat=- ragdoll=-",
          " temp_effects=", n(listCount(ProcessLists + 0x58)), " muzzle_flashes=", n(listCount(ProcessLists + 0x68)),
          " decals_world=", n(worldDecals), " decals_skin=", n(skinDecals),
          // 05/12 round 11 (perf-0512)
          " characters_high=", walked ? n(actors - creatures) : std::string("-"), " creatures_high=", walked ? n(creatures) : std::string("-"),
          " touch_grabs=", kVal(VrStatK::TouchGrabs), " touch_drags=", kVal(VrStatK::TouchDrags), " staggers=", kVal(VrStatK::TouchStaggers),
          " knockdowns=", kVal(VrStatK::TouchKnockdowns), " pulled=", kVal(VrStatK::TouchPulled), " skin_fixes=", kVal(VrStatK::TouchSkinFixes),
          " kills_shot=", kVal(VrStatK::KillsShot), " kills_melee=", kVal(VrStatK::KillsMelee), " kills_blast=", kVal(VrStatK::KillsBlast),
          " kills_ram=", kVal(VrStatK::KillsRam), " corpses_calmed=", kVal(VrStatK::CorpsesCalmed), " hostile=-"));

        // ---- shots
        uint32_t c[uint32_t(VrStat::Count)];

        for (uint32_t k = 0; k < uint32_t(VrStat::Count); k++)
          c[k] = g_count[k].exchange(0);

        Logger::info(str::format("VR: Stats shots: win=", num(win), " player_fired=", c[uint32_t(VrStat::PlayerFired)],
          " npc_fired=", c[uint32_t(VrStat::NpcFired)], " player_hits=", c[uint32_t(VrStat::PlayerHits)],
          " player_headshots=", c[uint32_t(VrStat::PlayerHeadshots)], " player_kills=", c[uint32_t(VrStat::KillsSeen)],
          " hits_on_player=", c[uint32_t(VrStat::HitsOnPlayer)], " other_hits=", c[uint32_t(VrStat::OtherHits)],
          " projectiles_alive=", n(listCount(ProcessLists + 0x70)), " explosions=- decals_made=-"));

        // ---- mod
        double msSum[uint32_t(VrStatMs::Count)], msMost[uint32_t(VrStatMs::Count)];
        {
          std::lock_guard<std::mutex> lock(g_msLock);

          for (uint32_t k = 0; k < uint32_t(VrStatMs::Count); k++) {
            msSum[k] = g_msSum[k];
            msMost[k] = g_msMost[k];
            g_msSum[k] = g_msMost[k] = 0.0;
          }
        }

        std::string sections;

        for (uint32_t i : { 0u, 1u, 2u, 3u, 4u, 6u, 7u, 9u, 12u, 14u })
          sections += str::format(" ", SectionKeys[i], "_ms=", num(w.sections[i] / f, 3), " ", SectionKeys[i], "_ms_max=", num(w.sectionMost[i]));

        Logger::info(str::format("VR: Stats mod: win=", num(win), sections,
          " gore_ms=", num(msSum[uint32_t(VrStatMs::Gore)] / f, 3), " gore_ms_max=", num(msMost[uint32_t(VrStatMs::Gore)]), " gore_hits=", c[uint32_t(VrStat::GoreHits)],
          " audio_reads=", c[uint32_t(VrStat::AudioReads)], " audio_read_ms=", num(msSum[uint32_t(VrStatMs::AudioRead)]),
          " audio_read_ms_max=", num(msMost[uint32_t(VrStatMs::AudioRead)]),
          " glow_slow_borrows=", c[uint32_t(VrStat::GlowBorrows)], " glow_borrow_ms_max=", num(msMost[uint32_t(VrStatMs::GlowBorrow)]),
          " guards_fired=", c[uint32_t(VrStat::GuardsFired)], " thermal_ms=- upscaler_post_ms=- upscaler_late=-", menuKeys()));
      }

      // ---- world
      std::string worldLine = str::format("VR: Stats world: win=", num(win), " cell=", w.cell, " cell_changes=", w.cellChanges,
        " in_car=", g_was[0] ? 1 : 0, " in_aircraft=", g_was[1] ? 1 : 0, " in_ride=", g_was[2] ? 1 : 0, " in_titan=", g_was[3] ? 1 : 0,
        " on_creature=", g_was[4] ? 1 : 0, " interior=", interiorKey(), " time_scale=- weather=-", " player_combat=", combatKey(), vehicleKeys(), " worldspace=-", airReachKeys(), streamKeys(double(std::max(1u, w.frames))), " player_life=", lifeKey());
      Logger::info(worldLine);
      copyLine(g_lastWorldLine, sizeof(g_lastWorldLine), worldLine);

      // 08/12 (gamecpu0812, d3d9.vrGameCpuStats): the game's part by group, Havok, the plugins' DLLs (vr_perf_probe.cpp)
      {
        std::string gameCpu = vrGameCpuStatsLine(win);

        if (!gameCpu.empty())
          Logger::info(gameCpu);
      }

      // 06/12 (vr_titan_jump.cpp): piloting BT, its view, jumps, camera steps and the drawn model against BT (the sums reset every window)
      {
        std::string titanKeys = vrTitanStatsKeys();

        if (g_was[3])
          Logger::info(str::format("VR: Stats titan: win=", num(win), titanKeys));
      }

      // ---- 05/12 round 11 (perf-0512): body, first person, weapons
      {
        std::lock_guard<std::mutex> lock(g_kLock);
        uint32_t mp = 0, mpg = 0, mt = 0, mb = 0, mr = 0, me = 0, mrf = 0;
        vrBodyMapCounts(mp, mpg, mt, mb, mr, me, mrf);
        Logger::info(str::format("VR: Stats body: win=", num(win), " body_ms=", num(w.sections[2] / std::max(1u, w.frames), 3), " body_ms_max=", num(w.sectionMost[2]),
          " seated_s=", num(g_seatedS, 1), " menu_s=", num(g_menuS, 1), " map_pieces=", mp, " map_pages=", mpg, " map_pages_total=", mt,
          " map_built=", mb, " map_released=", mr, " map_evicted=", me, " map_refused=", mrf, " wounds_live=", vrWoundsLive(),
          " arms_stretched_l=", kVal(VrStatK::ArmsStretchedLeft), " arms_stretched_r=", kVal(VrStatK::ArmsStretchedRight), " shoulder_reach=", kVal(VrStatK::ShoulderReach),
          " pa_dash_us=", kVal(VrStatK::PaDashUs), " mount_fp_frames=", kVal(VrStatK::MountFpFrames), " mount_eyes_inside=", kVal(VrStatK::MountEyesInside),
          " ik_solves=- legs_mode=- calibration=- bruises=-"));
        uint32_t placed = uint32_t(g_k[uint32_t(VrStatK::FpPlaced)]), unplaced = uint32_t(g_k[uint32_t(VrStatK::FpNotPlaced)]);
        Logger::info(str::format("VR: Stats first: win=", num(win), " placed_frames=", kVal(VrStatK::FpPlaced), " not_placed_frames=", kVal(VrStatK::FpNotPlaced),
          " placed_pct=", placed + unplaced ? num(100.0 * placed / double(placed + unplaced), 1) : std::string("-"),
          " pipboy_open_s=", num(g_pipBoyS, 1), " scope_s=", num(g_scopeS, 1), " screen_pass_draws=", kVal(VrStatK::ScreenPassDraws),
          " holster_draws=", kVal(VrStatK::HolsterDraws), " holster_stows=", kVal(VrStatK::HolsterStows), " reloads=", kVal(VrStatK::Reloads),
          " reloads_refused=", kVal(VrStatK::ReloadRefused), " weapon_out_s=- two_hand_s=- hands_tracked_pct=-"));
        std::string byWeapon;

        for (const auto& e : g_shotsByWeapon)
          byWeapon += str::format(byWeapon.empty() ? "" : ",", std::hex, e.first, std::dec, ":", e.second);

        Logger::info(str::format("VR: Stats weapons: win=", num(win), " player_by_weapon=", byWeapon.empty() ? std::string("-") : byWeapon,
          " recoil_kicks=", kVal(VrStatK::RecoilKicks), " melee_swings=", kVal(VrStatK::MeleeSwings), " melee_hits=", kVal(VrStatK::MeleeHits),
          " melee_misses=", kVal(VrStatK::MeleeMisses), " melee_miss_cm_min=", g_meleeMissMin >= 0.0 ? num(g_meleeMissMin, 1) : std::string("-"),
          " gun_bash=", kVal(VrStatK::GunBash), " parries=", kVal(VrStatK::Parries), " throws=", kVal(VrStatK::Throws),
          " tank_shots=", kVal(VrStatK::TankShots), " heli_bursts=", kVal(VrStatK::HeliBursts), " heli_rounds=", kVal(VrStatK::HeliRounds),
          " jet_rounds=", kVal(VrStatK::JetRounds), " blasts=", kVal(VrStatK::Blasts), " blast_victims=", kVal(VrStatK::BlastVictims),
          " real_bullets_shots=", kVal(VrStatK::RealBulletsShots), " real_bullets_hits=", kVal(VrStatK::RealBulletsHits),
          " real_bullets_left_hitscan=", kVal(VrStatK::RealBulletsLeftHitscan), " real_bullets_restore_fail=", kVal(VrStatK::RealBulletsRestoreFail),
          " gun_barrel_held=", kVal(VrStatK::GunBarrelHeld), " recoil_modwvr_kicks=", kVal(VrStatK::RecoilModwvrKicks),
          " twohand_modwvr_takes=", kVal(VrStatK::TwoHandModwvrTakes), " twohand_modwvr_frames=", kVal(VrStatK::TwoHandModwvrFrames),
          " reach_limit_pulls=", kVal(VrStatK::ReachLimitPulls), " trigger_finger_pulls=", kVal(VrStatK::TriggerFingerPulls),
          " support_fingers_fit=", kVal(VrStatK::SupportFingersFit)));
        kReset();
      }

      // ---- the collection's own cost
      int64_t tick = qpc() - tickFrom;
      Logger::info(str::format("VR: Stats stats: win=", num(win), " cost_us_frame=", num(qpcMs(w.costTicks) * 1000.0 / f, 1),
        " emit_ms=", num(qpcMs(tick), 3), " lines=12 dll=", g_dllShaDone ? std::string(g_dllSha) : std::string("-")));

      // the next window
      uint32_t cell = w.cell;
      uint64_t keepFresh = w.fresh0, keepRepeat = w.repeat0, d0 = w.draws0, p0 = w.passes0, s0 = w.submits0, b0 = w.barriers0, pi0 = w.pipes0, i0 = w.idle0;
      int64_t l0 = w.waitLatency0, c0 = w.waitCs0;
      uint32_t pr0[3] = { w.probe0[0], w.probe0[1], w.probe0[2] };
      double prm0[3] = { w.probeMs0[0], w.probeMs0[1], w.probeMs0[2] };
      w = Window_();
      w.started = true;
      w.from = w.last = now;
      w.cell = cell;
      w.fresh0 = keepFresh; w.repeat0 = keepRepeat; w.draws0 = d0; w.passes0 = p0; w.submits0 = s0; w.barriers0 = b0; w.pipes0 = pi0; w.idle0 = i0;
      w.waitLatency0 = l0; w.waitCs0 = c0;
      std::memcpy(w.probe0, pr0, sizeof(pr0));
      std::memcpy(w.probeMs0, prm0, sizeof(prm0));
    }

    uint32_t eventSlot(const char* kind) {
      static const char* const Kinds[8] = { "hitch", "player_hit", "kill", "cell_load", "vehicle_enter", "vehicle_exit", "guard", "other" };

      for (uint32_t i = 0; i < 7; i++) {
        if (!std::strcmp(kind, Kinds[i]))
          return i;
      }

      return 7;
    }

  }


  void vrStatsConfigure(bool on) {
    // 05/12 round 7 (perf-0512): the DLL's identity line, hashed once by a worker (the stats on or off)
    static bool shaStarted = false;

    if (!shaStarted) {
      shaStarted = true;

      if (HANDLE thread = CreateThread(nullptr, 0, &dllShaWorker, nullptr, 0, nullptr)) {
        SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(thread);
      }
    }

    g_on = on;
    Logger::info(on ? "VR: Stats on (d3d9.vrStatsLog): every 5 s 'VR: Stats frame/draw/mem/npc/shots/mod/world/stats: win=...', events 'VR: Event <kind>: ...' (fnv-re\\perf-0512\\STATS-FORMATO.md)"
                    : "VR: Stats off (d3d9.vrStatsLog False)");
  }


  bool vrStatsOn() {
    return g_on;
  }


  void vrStatsCount(VrStat stat, uint32_t n) {
    if (g_on && uint32_t(stat) < uint32_t(VrStat::Count))
      g_count[uint32_t(stat)] += n;
  }


  void vrStatsMs(VrStatMs stat, double ms) {
    if (!g_on || uint32_t(stat) >= uint32_t(VrStatMs::Count))
      return;

    std::lock_guard<std::mutex> lock(g_msLock);
    g_msSum[uint32_t(stat)] += ms;
    g_msMost[uint32_t(stat)] = std::max(g_msMost[uint32_t(stat)], ms);
  }


  // 06/12 round 21 (perf-0512): our work inside the game's melee hit (see vr_stats.h VrHitCost)
  namespace {
    std::atomic<DWORD> g_hitCostThread { 0 };
    double             g_hitCost[size_t(VrHitCost::Count)] = { };
  }

  void vrStatsCullFlip() {
    g_cullFlips++;
  }

  bool vrStatsHitCostOn() {
    DWORD t = g_hitCostThread.load(std::memory_order_relaxed);
    return t && t == GetCurrentThreadId();
  }

  int64_t vrStatsHitCostNow() {
    return qpc();
  }

  void vrStatsHitCostLapTo(VrHitCost part, int64_t& mark) {
    int64_t now = qpc();

    if (uint32_t(part) < uint32_t(VrHitCost::Count))
      g_hitCost[uint32_t(part)] += qpcMs(now - mark);

    mark = now;
  }

  void vrStatsHitCostBegin() {
    for (double& v : g_hitCost)
      v = 0.0;

    g_hitCostThread.store(GetCurrentThreadId());
  }

  void vrStatsHitCostEnd(double* parts) {
    g_hitCostThread.store(0);

    for (uint32_t i = 0; i < uint32_t(VrHitCost::Count); i++)
      parts[i] = g_hitCost[i];
  }

  std::string vrStatsHitCostText(const double* p, double gameMs) {
    static const char* const Names[uint32_t(VrHitCost::Count)] = {
      "npc_body", "marks", "-", "stats", "npc_note", "hole", "leaks", "self_gore", "decal_check", "limb", "knockback" };
    double ours = 0.0;
    std::string list;

    for (uint32_t i = 0; i < uint32_t(VrHitCost::Count); i++) {
      if (i == uint32_t(VrHitCost::GameHitImpact))
        continue;

      ours += p[i];
      list += str::format(list.empty() ? "" : " ", Names[i], "=", num(p[i], 3));
    }

    return str::format("; inside the game's hit: ours ", num(ours, 3), " ms (", list, "), the game's own ", num(gameMs - ours, 3),
      " ms (its HitImpact ", num(p[uint32_t(VrHitCost::GameHitImpact)], 3), " ms, our decal_check inside)");
  }


  void vrStatsEvent(const char* kind, const std::string& keys) {
    if (!g_on || !kind)
      return;

    // 06/12 round 17 (perf-0512; 060134: the 300 a kind used up early): 60 a minute per kind; the ones left out said once a minute
    {
      static std::mutex lock;
      static uint32_t inMinute[8] = { }, suppressed[8] = { };
      static auto minuteFrom = std::chrono::steady_clock::now();
      static const char* const Kinds[8] = { "hitch", "player_hit", "kill", "cell_load", "vehicle_enter", "vehicle_exit", "guard", "other" };
      std::lock_guard<std::mutex> guard(lock);
      const auto now = std::chrono::steady_clock::now();
      uint32_t slot = eventSlot(kind);

      if (now - minuteFrom > std::chrono::seconds(60)) {
        std::string said;

        for (uint32_t i = 0; i < 8; i++) {
          if (suppressed[i])
            said += str::format(" ", Kinds[i], "=", suppressed[i]);

          suppressed[i] = inMinute[i] = 0;
        }

        minuteFrom = now;

        if (!said.empty())
          Logger::info(str::format("VR: Event suppressed:", said));
      }

      if (inMinute[slot]++ >= 60) {
        suppressed[slot]++;
        return;
      }
    }

    Logger::info(str::format("VR: Event ", kind, ": ", keys));
  }


  void vrStatsFrame(IDirect3DDevice9* device, const double* sections, uint32_t count, double gameMs) {
    // 05/12 round 5 (perf-0512): the last frame's kind for the crash record (the stats on or off)
    g_lastKind = "in game";
    g_lastKindAt = qpc();
    g_menuLast = 0;

    if (!g_on)
      return;

    int64_t now = qpc();
    Window_& w = g_w;

    if (!w.started) {
      w.started = true;
      w.from = w.last = now;
      vrOpenXrSlotTotals(w.fresh0, w.repeat0);
      w.waitLatency0 = vrPerfWaitTotalTicks(VrPerfWaitKind::FrameLatency);
      w.waitCs0 = vrPerfWaitTotalTicks(VrPerfWaitKind::CsThread);

      for (uint32_t k = 0; k < 3; k++) {
        w.probe0[k] = g_vrProbeCount[k];
        w.probeMs0[k] = g_vrProbeMs[k];
      }

      if (device) {
        DxvkStatCounters s = static_cast<D3D9DeviceEx*>(device)->GetDXVKDevice()->getStatCounters();
        w.draws0 = s.getCtr(DxvkStatCounter::CmdDrawCalls);
        w.passes0 = s.getCtr(DxvkStatCounter::CmdRenderPassCount);
        w.submits0 = s.getCtr(DxvkStatCounter::QueueSubmitCount);
        w.barriers0 = s.getCtr(DxvkStatCounter::CmdBarrierCount);
        w.pipes0 = s.getCtr(DxvkStatCounter::PipeCountGraphics);
        w.idle0 = s.getCtr(DxvkStatCounter::GpuIdleTicks);
      }

      return;
    }

    // The frame: from our last frame's end to this one's
    double ms = qpcMs(now - w.last);
    w.last = now;
    w.frames++;
    w.sumMs += ms;
    w.mostMs = std::max(w.mostMs, ms);
    w.hist[std::min<uint32_t>(uint32_t(ms * 4.0), Bins)]++;
    w.over14 += ms > 14.0 ? 1 : 0;
    w.over20 += ms > 20.0 ? 1 : 0;
    w.over40 += ms > 40.0 ? 1 : 0;
    w.game += gameMs;
    w.gameMost = std::max(w.gameMost, gameMs);
    w.shadowMs += g_vrPassFrameMs[1];   // 06/12 round 15
    w.shadowMost = std::max(w.shadowMost, g_vrPassFrameMs[1]);

    uint32_t biggest = 15;
    double biggestMs = gameMs;

    for (uint32_t i = 0; i < count && i < 15; i++) {
      w.sections[i] += sections[i];
      w.sectionMost[i] = std::max(w.sectionMost[i], sections[i]);

      if (i != 13 && sections[i] > biggestMs) {
        biggestMs = sections[i];
        biggest = i;
      }
    }

    // A hitch: the frame over 40 ms, with the part that took the most of it (the game's part or one of ours; 'eyes' holds the GPU waits)
    // 05/12 round 8 (perf-0512; 052254: 'block=game block_ms=4.4' in a 43.6 ms frame): the time outside every timed part, when it is the biggest
    double timedMs = gameMs;

    for (uint32_t i = 0; i < count && i < 15; i++)
      timedMs += sections[i];

    const bool untimed = ms - timedMs > biggestMs;

    if (ms > 40.0)
      vrStatsEvent("hitch", str::format("ms=", num(ms, 1), " block=", untimed ? "untimed" : biggest < 15 ? SectionKeys[biggest] : "game",
        " block_ms=", num(untimed ? ms - timedMs : biggestMs, 1), " game_ms=", num(gameMs, 1), " frame=", w.frames,
        untimed || biggest < 15 ? std::string() : gameSpikeKeys()));

    g_spike.fresh = false;   // 05/12 round 5: this frame's game's-part spike used (or not) by now

    // The player's cell (one pointer a frame)
    uintptr_t me = player(), cell = 0;

    g_cellPtr = 0;

    if (me && readAt(me + RefParentCell, cell) && cell) {
      uint32_t id = formIdOf(cell);
      g_cellPtr = cell;   // 05/12 round 5: its interior flag read at the window's end

      if (id && id != w.cell) {
        if (w.cell)
          vrStatsEvent("cell_load", str::format("cell=", id, " prev=", w.cell));

        w.cell = id;
        w.cellChanges++;
      }
    }

    // The vehicles (events on a change)
    const bool now5[5] = { vrOwnCarSeated(), vrAircraftPiloting(), vrDrivablesRiding(), vrTitanModeActive(), vrCreatureRiding() };
    static const char* const VehicleKinds[5] = { "car", "aircraft", "ride", "titan", "creature" };

    for (uint32_t i = 0; i < 5; i++) {
      if (now5[i] != g_was[i]) {
        vrStatsEvent(now5[i] ? "vehicle_enter" : "vehicle_exit", str::format("kind=", VehicleKinds[i], vehicleKeys()));   // 06/12 round 12: + vehicle= seat= third_person=
        g_was[i] = now5[i];
      }
    }

    // 05/12 round 11 (perf-0512): seconds seated / with the Pip-Boy open / at a scope; the scope's in / out events
    {
      double dt = ms / 1000.0;
      bool scope = vrScopeNearEye();
      std::lock_guard<std::mutex> lock(g_kLock);
      g_seatedS += (now5[0] || now5[1] || now5[2] || now5[3] || now5[4]) ? dt : 0.0;
      g_pipBoyS += vrPipBoyOpenPresent() ? dt : 0.0;
      g_scopeS  += scope ? dt : 0.0;

      if (scope != g_scopeWas) {
        vrStatsEvent(scope ? "scope_in" : "scope_out", scope ? std::string("frame=") + std::to_string(w.frames)
          : str::format("held_s=", num(qpcMs(now - g_scopeSince) / 1000.0, 1)));
        g_scopeSince = now;
        g_scopeWas = scope;
      }
    }

    gpuIdleSample(device, now);   // 06/12 round 19 (perf-0512)
    streamFrame();                // 06/12 round 20 (perf-0512)
    cellBufferSample();           // 06/12 round 21 (perf-0512)
    w.costTicks += qpc() - now;

    if (qpcMs(now - w.from) >= Window * 1000.0)
      emit(device, now);
  }


  void vrStatsHit(uintptr_t target, const uint8_t* hitData) {
    if (!g_on || !hitData)
      return;

    uintptr_t hit = reinterpret_cast<uintptr_t>(hitData);

    if (!VrGameMemory::readable(hit, VrGame::HitFlags + 4))
      return;

    uintptr_t me = player();
    uintptr_t aggressor = *reinterpret_cast<const uintptr_t*>(hit + VrGame::HitAggressor);
    uintptr_t victim = *reinterpret_cast<const uintptr_t*>(hit + VrGame::HitTarget);
    int32_t limb = *reinterpret_cast<const int32_t*>(hit + VrGame::HitDamageLimb);
    float damage = *reinterpret_cast<const float*>(hit + VrGame::HitHealthDamage);

    if (!victim)
      victim = target;

    if (me && victim == me) {
      vrStatsCount(VrStat::HitsOnPlayer);
      vrStatsEvent("player_hit", str::format("by=", aggressor ? formIdOf(aggressor) : 0u, " limb=", limb, " damage=", num(damage, 1)));
      return;
    }

    if (!me || aggressor != me) {
      vrStatsCount(VrStat::OtherHits);
      return;
    }

    vrStatsCount(VrStat::PlayerHits);

    // Head1 / Head2 (the game's body part types 1 and 2)
    if (limb == 1 || limb == 2)
      vrStatsCount(VrStat::PlayerHeadshots);

    // A kill: the target dying or dead right after the game's impact (once per target)
    uint32_t life = 0, id = victim ? formIdOf(victim) : 0;

    if (id && readAt(victim + VrGame::ActorLifeState, life) && life != 0) {
      std::lock_guard<std::mutex> lock(g_killLock);

      if (std::find(std::begin(g_killed), std::end(g_killed), id) == std::end(g_killed)) {
        g_killed[g_killNext++ % 64] = id;
        vrStatsCount(VrStat::KillsSeen);
        vrStatsEvent("kill", str::format("target=", id, " limb=", limb, " damage=", num(damage, 1), " life_state=", life));
      }
    }
  }


  void vrStatsShot(void* shooter) {
    if (!g_on || !shooter)
      return;

    uintptr_t me = player();
    vrStatsCount(me && reinterpret_cast<uintptr_t>(shooter) == me ? VrStat::PlayerFired : VrStat::NpcFired);
  }


  // 05/12 round 5 (perf-0512) ------------------------------------------------------------------------------------------------------

  const char* vrStatsSlowKey(uint32_t cause) {
    static const char* const Passes[8] = { "pass0", "pass1", "pass2", "pass3", "pass4", "pass5", "pass6", "pass7" };

    // 05/12 round 8 (perf-0512; 052254: 1439 of 2105 slow frames, the vehicles' frames waiting in xrWaitFrame for the GPU): not a hitch
    if (cause == 13)
      return "gpu_wait";

    if (cause < 15)
      return SectionKeys[cause];

    if (cause == 15)
      return "game";

    if (cause >= 16 && cause < 24)
      return Passes[cause - 16];

    return cause == 25 ? "eyes_rest" : "spread";
  }


  void vrStatsSlow(uint32_t cause, double ms, bool logged) {
    g_slowSession++;

    if (!g_on)
      return;

    g_slow.count++;
    g_slow.logged += logged ? 1 : 0;
    g_slow.over50 += ms > 50.0 ? 1 : 0;
    g_slow.over100 += ms > 100.0 ? 1 : 0;
    g_slow.worst = std::max(g_slow.worst, ms);

    if (cause < SlowCauses)
      g_slow.byCause[cause]++;
  }


  void vrStatsGameSpike(uint32_t reads, uint32_t readKb, uint32_t faults, int32_t busyPct, bool cellChanged, const std::string& topStep) {
    g_spike.fresh = true;
    g_spike.reads = reads;
    g_spike.readKb = readKb;
    g_spike.faults = faults;
    g_spike.busy = busyPct;
    g_spike.cellChanged = cellChanged;
    copyLine(g_spike.top, sizeof(g_spike.top), topStep);
  }


  void vrStatsMenuFrame(const char* what) {
    int64_t now = qpc();

    if (g_menuLast) {
      double ms = qpcMs(now - g_menuLast);

      if (ms < 2000.0) {
        g_menuS += ms / 1000.0;   // 05/12 round 11
        g_menuSum += ms;
        g_menuMost = std::max(g_menuMost, ms);
        g_menuFrames++;
      }
    }

    g_menuLast = now;
    g_lastKind = what ? what : "a panel frame";
    g_lastKindAt = now;
  }


  // 05/12 round 6 (perf-0512): d3d9.vrLowMemoryMb (400; 0 = off)
  void vrSetLowMemoryMb(float mb) {
    g_lowMemoryMb = std::max(0.0f, mb);
    Logger::info(mb > 0.0f ? str::format("VR: Low memory guard: under ", mb, " MB of free 32-bit space a warn line, 'VR: Event low_memory', the game's HUD notice and our WAV cache let go; under ",
      mb * 0.5f, " MB again (critical) (d3d9.vrLowMemoryMb; 'VR: Stats mem' free_mb_per_min / minutes_left)") : std::string("VR: Low memory guard off (d3d9.vrLowMemoryMb 0)"));
  }


  // 05/12 round 8 (perf-0512)
  uint32_t vrStatsGpuStageBegin(uint32_t stage) {
    if (!g_on || !g_gpuOn || g_gpuBroken || !g_gpuFrameOpen || !g_gpuDevice || stage >= GpuStages)
      return ~0u;

    PassSet& set = g_passSet[g_gpuNext % GpuSets];

    if (set.used >= PassPairs)
      return ~0u;

    uint32_t k = set.used;

    for (uint32_t i = 0; i < 2; i++) {
      if (!set.q[k * 2 + i] && (FAILED(g_gpuDevice->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &set.q[k * 2 + i])) || !set.q[k * 2 + i]))
        return ~0u;
    }

    set.stage[k] = uint8_t(stage);
    set.ended[k] = false;
    set.used++;
    set.q[k * 2]->Issue(D3DISSUE_END);
    return k;
  }


  void vrStatsGpuStageEnd(uint32_t pair) {
    if (pair >= PassPairs || !g_gpuFrameOpen)
      return;

    PassSet& set = g_passSet[g_gpuNext % GpuSets];

    if (pair >= set.used)
      return;

    set.q[pair * 2 + 1]->Issue(D3DISSUE_END);
    set.ended[pair] = true;
  }


  std::string vrStatsAreaEstimate(uint32_t percent) {
    if (!g_estLoaded)
      loadEstimate();

    bool vehicle = g_was[0] || g_was[1] || g_was[2] || g_was[3] || g_was[4];
    uint32_t windows = 0;
    EstimateWindow e = estimateOf(vehicle ? 1 : 0, windows);
    bool english = vrOptionsMenuEnglishLocal();

    if (!windows || e.area <= 0.0)
      return english ? " | no measurement yet" : " | sem medida ainda";

    double gpu = e.fixed + e.scaling * double(percent) / e.area;
    double frame = std::max(gpu, e.cpu);
    double fps = frame > 0.0 ? std::min(72.0, 1000.0 / frame) : 0.0;

    // 06/12 round 14 (perf-0512): with VD's SSW at half rate the frame has the doubled period (27.8 ms at 72 Hz): it holds 36 or it does not
    if (vrOpenXrSswHalfRate()) {
      if (frame <= 27.78 * 0.85)
        return english ? str::format(" | holds 36 with SSW (", int(frame + 0.5), " ms of 27.8)") : str::format(" | trava em 36 com SSW (", int(frame + 0.5), " ms de 27,8)");

      return english ? str::format(" | ~", int(fps + 0.5), " fps: under 36 with SSW") : str::format(" | ~", int(fps + 0.5), " fps: abaixo de 36 com SSW");
    }
    return str::format(" | ~", int(fps + 0.5), " fps ", english ? (vehicle ? "(vehicle)" : "(on foot)") : (vehicle ? "(veiculo)" : "(a pe)"),
      gpu >= e.cpu ? "" : (english ? " CPU" : " CPU"));
  }


  // 05/12 round 11 (perf-0512)
  void vrStatsAdd(VrStatK key, double value) {
    if (!g_on || uint32_t(key) >= uint32_t(VrStatK::Count))
      return;

    std::lock_guard<std::mutex> lock(g_kLock);
    g_k[uint32_t(key)] += value;
    g_kSeen[uint32_t(key)] = true;
  }


  void vrStatsMeleeMiss(double nearestCm) {
    vrStatsAdd(VrStatK::MeleeMisses);
    std::lock_guard<std::mutex> lock(g_kLock);

    if (nearestCm >= 0.0 && (g_meleeMissMin < 0.0 || nearestCm < g_meleeMissMin))
      g_meleeMissMin = nearestCm;
  }


  void vrStatsShotWeapon(void* shooter, void* weapon) {
    vrStatsShot(shooter);

    if (!g_on || !shooter || reinterpret_cast<uintptr_t>(shooter) != player() || !weapon)
      return;

    uint32_t id = formIdOf(reinterpret_cast<uintptr_t>(weapon));
    std::lock_guard<std::mutex> lock(g_kLock);
    g_shotsByWeapon[id]++;
  }


  // 06/12 round 18 (perf-0512): d3d9.vrMemoryPurge / d3d9.vrMemoryPurgeMb
  void vrSetMemoryPurge(bool on, float mb) {
    g_purgeOn = on;
    g_purgeMb = mb > 100.0f ? mb : 650.0;
    Logger::info(str::format("VR: Memory purge (a measurement): ", on ? "ON" : "off", " (d3d9.vrMemoryPurge); under ", num(g_purgeMb, 0),
      " MB of free 32-bit space in play, out of combat, at most once in 120 s: the game's PurgeCellBuffers ('pcb') with free / committed before and after"));
  }


  // 06/12 round 19 (perf-0512): the GPU's idle % over the last second (-1 not known yet)
  double vrStatsGpuIdleRecent() {
    return g_gpuIdleRecent;
  }


  void vrStatsGpuConfigure(bool on) {
    g_gpuOn = on;
    Logger::info(on ? "VR: GPU eye times on (d3d9.vrGpuEyeTimes): timestamps on the game's queue before the left eye, between the eyes, after the right eye and after the submit; read 4 frames later (never waited for): 'VR: Stats frame' gpu_eye_ms, gpu_eye_l_ms, gpu_eye_r_ms, gpu_eye_ms_max, gpu_after_eyes_ms"
                    : "VR: GPU eye times off (d3d9.vrGpuEyeTimes False)");
  }


  void vrStatsGpuMark(IDirect3DDevice9* device, uint32_t point) {
    if (!g_on || !g_gpuOn || g_gpuBroken || !device || point > 3)
      return;

    GpuSet& set = g_gpuSet[g_gpuNext % GpuSets];

    if (point == 0) {
      // what this set measured when it was last used (4 frames ago)
      gpuHarvest(set);
      passHarvest(g_passSet[g_gpuNext % GpuSets]);   // 05/12 round 8
      g_gpuDevice = device;
      g_gpuFrameOpen = true;

      if (!g_gpuFreq) {
        if (!g_gpuFreqQuery) {
          if (FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_gpuFreqQuery)) || !g_gpuFreqQuery) {
            g_gpuBroken = true;
            Logger::warn("VR: GPU eye times: no timestamp frequency query on this device: gpu_eye_ms stays '-'");
            return;
          }

          g_gpuFreqQuery->Issue(D3DISSUE_END);
        } else {
          UINT64 freq = 0;

          if (g_gpuFreqQuery->GetData(&freq, sizeof(freq), 0) == S_OK && freq)
            g_gpuFreq = freq;
        }
      }
    }

    if (!set.q[point] && (FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &set.q[point])) || !set.q[point])) {
      g_gpuBroken = true;
      Logger::warn("VR: GPU eye times: no timestamp query on this device: gpu_eye_ms stays '-'");
      return;
    }

    set.q[point]->Issue(D3DISSUE_END);
    set.issued[point] = true;

    if (point == 3) {
      g_gpuFrameOpen = false;   // 05/12 round 8
      g_gpuNext++;
    }
  }


  void vrStatsCrashContext(char* out, size_t size) {
    if (!out || !size)
      return;

    double ago = g_lastKindAt ? qpcMs(qpc() - g_lastKindAt) / 1000.0 : -1.0;
    uint8_t flags = 0;
    const char* inside = g_cellPtr && readAt(g_cellPtr + 0x24, flags) ? ((flags & 1) ? "an interior" : "the exterior") : "?";
    std::snprintf(out, size, "FNVVR DLL %s; the last frame %s, %.1f s before; seated: car %d, aircraft %d, ride %d, Titan %d, creature %d; cell %u (%s)\r\n"
      "    last %s\r\n    last %s\r\n    last %s",
      g_dllShaDone ? g_dllLine : "sha256 not known yet", g_lastKind, ago, g_was[0] ? 1 : 0, g_was[1] ? 1 : 0, g_was[2] ? 1 : 0, g_was[3] ? 1 : 0, g_was[4] ? 1 : 0, g_w.cell, inside,
      g_lastFrameLine[0] ? g_lastFrameLine : "Stats frame: none yet", g_lastWorldLine[0] ? g_lastWorldLine : "Stats world: none yet",
      g_lastMemLine[0] ? g_lastMemLine : "Stats mem: none yet");
  }

}
