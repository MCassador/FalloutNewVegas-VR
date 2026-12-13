#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>

#include <windows.h>
#include <psapi.h>

#include "../d3d9_device.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_growth_diag.h"
#include "vr_wounds.h"

namespace dxvk {

  // 07/12 (perf0712b, d3d9.vrGrowthOurs): our copies alive and the game's live NiRefObjects, in the 'VR: Growth' line
  void vrVisHolstersLiveCounts(uint32_t& models, uint32_t& selfie, uint32_t& selfieGuns, uint32_t& clonesMade);   // vr_vis_holsters.cpp
  uint32_t vrNodeGraveCount();                                                                                  // vr_game_nodes.cpp

  namespace {
    bool    g_growthOurs = true;
    int32_t g_refObjectsPrev = -1;
    // NiRefObject::ms_lObjectCount (FalloutNV.exe 1.4.0.525: NiRefObject's constructor 0x004968B0 increments it, its destructor 0x00496910 decrements it):
    // every live Gamebryo object (nodes, geometry, textures, properties, controllers)
    constexpr uintptr_t RefObjectCount = 0x011F4400;

    // 07/12 (html0712; log 1946: private +360 MB and the address space +430 MB in 10 min while the live NiRefObjects did not climb with it,
    // 282-339 thousand up and down, and our copies stayed 2 models + 0 selfie): DXVK's own share told apart: the system-memory copies of the
    // game's managed / system-memory textures (32-bit: unmappable memory files, MemoryFilePool) and the pipelines made so far
    int64_t g_texCopyPrevMb = -1;

    std::string dxvkText(IDirect3DDevice9* device) {
      if (!device)
        return std::string();

      auto* dev = static_cast<D3D9DeviceEx*>(device);
      DxvkMemoryFileStats files = dev->GetAllocator()->getStats();
      DxvkStatCounters stats = dev->GetDXVKDevice()->getStatCounters();
      constexpr double MB = 1024.0 * 1024.0;
      int64_t allocatedMb = int64_t(double(files.memoryAllocated) / MB);
      std::string delta = g_texCopyPrevMb >= 0 ? str::format(" (", allocatedMb - g_texCopyPrevMb >= 0 ? "+" : "", allocatedMb - g_texCopyPrevMb, " since the last line)") : std::string();
      g_texCopyPrevMb = allocatedMb;
      return str::format("; DXVK: the textures' system-memory copies allocated ", allocatedMb, " MB", delta, ", used ", uint32_t(double(files.memoryUsed) / MB),
        " MB, mapped ", uint32_t(double(files.memoryMapped) / MB), " MB; pipelines ", stats.getCtr(DxvkStatCounter::PipeCountGraphics), " graphics + ",
        stats.getCtr(DxvkStatCounter::PipeCountLibrary), " libraries");
    }

    std::string oursText(IDirect3DDevice9* device) {
      if (!g_growthOurs)
        return std::string();

      int32_t live = -1;

      if (VrGameMemory::readable(RefObjectCount, sizeof(int32_t)))
        live = *reinterpret_cast<const volatile int32_t*>(RefObjectCount);

      uint32_t models = 0, selfie = 0, guns = 0, clones = 0;
      vrVisHolstersLiveCounts(models, selfie, guns, clones);
      std::string delta = g_refObjectsPrev >= 0 && live >= 0 ? str::format(" (", live - g_refObjectsPrev >= 0 ? "+" : "", live - g_refObjectsPrev, " since the last line)") : std::string();
      g_refObjectsPrev = live;
      return str::format("; the game's live NiRefObjects ", live, delta, "; ours alive: holster models ", models, ", selfie copy ", selfie, " + ", guns,
        " gun(s), clones made this session ", clones, ", nodes in the graveyard ", vrNodeGraveCount(), dxvkText(device));
    }
  }

  void vrGrowthOursConfigure(bool on) {
    g_growthOurs = on;
    Logger::info(on ? "VR: Growth: d3d9.vrGrowthOurs on (the 'Growth' line also counts the game's live NiRefObjects, our holster / selfie copies and DXVK's texture copies and pipelines)"
                    : "VR: Growth: d3d9.vrGrowthOurs off");
  }

  namespace {

    // The game's actor process manager (ProcessLists, a global object at 0x011E0E80): its process array (a NiTArray
    // at +4: data at +8) with the head index of each level at +0x14 + level * 4 and the tail at +0x24 + level * 4
    // (VrGame::ProcessHighEnd 0x011E0EA4 is the high level's tail); its BSSimpleLists (item, next): temporary effects
    // at +0x58 and +0x60, muzzle flashes +0x68, mobile objects +0x70, alive actors +0x80 (fnv-decomp ProcessLists.h)
    constexpr uintptr_t ProcessLists     = 0x011E0E80;
    constexpr uintptr_t ProcessHeads     = 0x011E0E94;
    constexpr uintptr_t ProcessTails     = 0x011E0EA4;
    // BGSDecalManager's counts: simple (world) decals alive, skinned decals alive (fnv-decomp bgsdecalmanager.cpp)
    constexpr uintptr_t WorldDecalsAlive = 0x011C57EC;
    constexpr uintptr_t SkinDecalsAlive  = 0x011C57F0;
    constexpr uintptr_t RefParentCell    = 0x40;

    constexpr double    Period           = 30.0;

    using GetMemoryInfoFn = BOOL (WINAPI*)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);

    bool     g_enabled = true;
    bool     g_started = false;
    uint32_t g_frames  = 0;
    uint32_t g_lines   = 0;
    std::chrono::steady_clock::time_point g_start, g_last, g_lastLoad;
    bool     g_loadSeen = false;

    struct Sample {
      uint64_t draws      = 0;
      uint64_t passes     = 0;
      uint64_t submits    = 0;
      uint64_t faults     = 0;
      uint64_t readOps    = 0;
      uint64_t readBytes  = 0;
      uint64_t kernel     = 0;   // 100 ns
      uint64_t user       = 0;
    } g_prev;

    template<typename T>
    bool readAt(uintptr_t address, T& value) {
      if (!address || !VrGameMemory::readable(address, sizeof(T)))
        return false;

      value = *reinterpret_cast<const T*>(address);
      return true;
    }

    // A BSSimpleList's entries with an item (the head is in place, its next pointers lead on)
    int32_t listCount(uintptr_t head) {
      int32_t count = 0;
      uintptr_t node = head;

      for (uint32_t i = 0; node && i < 20000; i++) {
        uintptr_t item = 0, next = 0;

        if (!readAt(node, item) || !readAt(node + 4, next))
          return -1;

        count += item ? 1 : 0;
        node = next;
      }

      return count;
    }

    // 06/12 (perf, memoria-caindo: the free 32-bit space -77 MB per 10 min; what grows was not told apart): the Windows heaps' own counts.
    // Our DLL's C++ allocations (and DXVK's) are in msvcrt's heap; the game's own objects are not in these heaps (its MemoryManager).
    // HeapSummary (kernel32) is asked once per 30 s line, timed; over 5 ms once it is not asked again
    struct HeapSummaryInfo {
      DWORD  cb;
      SIZE_T allocated, committed, reserved, maxReserve;
    };

    using HeapSummaryFn = BOOL (WINAPI*)(HANDLE heap, DWORD flags, HeapSummaryInfo* summary);
    using HeapHandleFn  = intptr_t (__cdecl*)();
    bool g_heapsOff = false;

    std::string heapsText() {
      static auto summaryFn = reinterpret_cast<HeapSummaryFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "HeapSummary")));
      static auto crtHeapFn = reinterpret_cast<HeapHandleFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"msvcrt.dll"), "_get_heap_handle")));

      if (g_heapsOff || !summaryFn)
        return g_heapsOff ? "; heaps not asked (HeapSummary was slow)" : "; heaps: no HeapSummary";

      auto from = std::chrono::high_resolution_clock::now();
      HANDLE heaps[64] = { };
      DWORD count = std::min<DWORD>(GetProcessHeaps(64, heaps), 64);
      HANDLE ours = crtHeapFn ? reinterpret_cast<HANDLE>(crtHeapFn()) : nullptr;
      HANDLE main = GetProcessHeap();
      constexpr double MB = 1024.0 * 1024.0;
      double totalAllocated = 0.0, totalCommitted = 0.0, ourAllocated = -1.0, ourCommitted = -1.0, mainAllocated = -1.0, biggestOther = 0.0;

      for (DWORD i = 0; i < count; i++) {
        HeapSummaryInfo h = { };
        h.cb = sizeof(h);

        if (!summaryFn(heaps[i], 0, &h))
          continue;

        totalAllocated += double(h.allocated);
        totalCommitted += double(h.committed);

        if (heaps[i] == ours) {
          ourAllocated = double(h.allocated);
          ourCommitted = double(h.committed);
        }

        if (heaps[i] == main)
          mainAllocated = double(h.allocated);
        else if (heaps[i] != ours)
          biggestOther = std::max(biggestOther, double(h.allocated));
      }

      double ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - from).count();

      if (ms > 5.0)
        g_heapsOff = true;

      return str::format("; heaps ", count, ": allocated ", uint32_t(totalAllocated / MB), " MB, committed ", uint32_t(totalCommitted / MB),
        " MB; msvcrt's (ours and DXVK's", ours == main ? ", the process heap" : "", ") allocated ", ourAllocated < 0.0 ? std::string("?") : str::format(uint32_t(ourAllocated / MB)),
        " MB, committed ", ourCommitted < 0.0 ? std::string("?") : str::format(uint32_t(ourCommitted / MB)), " MB",
        ours != main ? str::format("; the process heap ", mainAllocated < 0.0 ? std::string("?") : str::format(uint32_t(mainAllocated / MB)), " MB") : std::string(""),
        "; the biggest other ", uint32_t(biggestOther / MB), " MB; asked in ", ms, " ms", g_heapsOff ? " (too slow: not asked again)" : "");
    }

    uint64_t fileTime(const FILETIME& t) {
      return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    }

  }


  void vrGrowthConfigure(bool enabled) {
    g_enabled = enabled;
    Logger::info(enabled ? "VR: Growth: every 30 s one line of what may grow over a session (d3d9.vrGrowthLog)"
                         : "VR: Growth: not logged (d3d9.vrGrowthLog)");
  }


  // 07/12 (html0712): DXVK's waits so far, for a piece of the game's frame timed around (vr_console_screen.cpp, Tile::UpdateAll):
  // [0] CS-thread syncs, [1] their microseconds, [2] GPU syncs, [3] their microseconds
  void vrDxvkSyncCounters(IDirect3DDevice9* device, uint64_t out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0;

    if (!device)
      return;

    DxvkStatCounters stats = static_cast<D3D9DeviceEx*>(device)->GetDXVKDevice()->getStatCounters();
    out[0] = stats.getCtr(DxvkStatCounter::CsSyncCount);
    out[1] = stats.getCtr(DxvkStatCounter::CsSyncTicks);
    out[2] = stats.getCtr(DxvkStatCounter::GpuSyncCount);
    out[3] = stats.getCtr(DxvkStatCounter::GpuSyncTicks);
  }


  uint64_t vrDrawCallCount(IDirect3DDevice9* device) {
    if (!device)
      return 0;

    const Rc<DxvkDevice>& dxvk = static_cast<D3D9DeviceEx*>(device)->GetDXVKDevice();
    return dxvk->getStatCounters().getCtr(DxvkStatCounter::CmdDrawCalls);
  }


  void vrGrowthFrame(IDirect3DDevice9* device, bool loading) {
    if (!g_enabled || !device)
      return;

    auto now = std::chrono::steady_clock::now();

    if (!g_started) {
      g_started = true;
      g_start = g_last = g_lastLoad = now;
    }

    if (loading) {
      g_lastLoad = now;
      g_loadSeen = true;
    }

    g_frames++;
    double seconds = std::chrono::duration<double>(now - g_last).count();

    if (seconds < Period)
      return;

    auto took = std::chrono::high_resolution_clock::now();
    Sample s;

    // DXVK: draw calls and render passes (both eyes and everything else), GPU memory
    const Rc<DxvkDevice>& dxvk = static_cast<D3D9DeviceEx*>(device)->GetDXVKDevice();
    DxvkStatCounters stats = dxvk->getStatCounters();
    s.draws   = stats.getCtr(DxvkStatCounter::CmdDrawCalls);
    s.passes  = stats.getCtr(DxvkStatCounter::CmdRenderPassCount);
    s.submits = stats.getCtr(DxvkStatCounter::QueueSubmitCount);
    uint32_t heaps = dxvk->adapter()->memoryProperties().memoryHeapCount;
    uint64_t gpuUsed[2] = { }, gpuAllocated[2] = { };

    for (uint32_t h = 0; h < heaps && h < 2; h++) {
      DxvkMemoryStats mem = dxvk->getMemoryStats(h);
      gpuUsed[h]      = mem.memoryUsed;
      gpuAllocated[h] = mem.memoryAllocated;
    }

    // The process: private bytes, page faults, handles, address space, file reads
    HANDLE process = GetCurrentProcess();
    PROCESS_MEMORY_COUNTERS_EX memory = { };
    memory.cb = sizeof(memory);
    static auto getMemoryInfo = reinterpret_cast<GetMemoryInfoFn>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo")));
    bool hasMemory = getMemoryInfo && getMemoryInfo(process, reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&memory), sizeof(memory));
    s.faults = hasMemory ? memory.PageFaultCount : 0;

    DWORD handles = 0;
    GetProcessHandleCount(process, &handles);

    MEMORYSTATUSEX status = { };
    status.dwLength = sizeof(status);
    uint64_t addressUsed = GlobalMemoryStatusEx(&status) ? status.ullTotalVirtual - status.ullAvailVirtual : 0;

    IO_COUNTERS io = { };

    if (GetProcessIoCounters(process, &io)) {
      s.readOps   = io.ReadOperationCount;
      s.readBytes = io.ReadTransferCount;
    }

    // The game's thread (this one): kernel and user time
    FILETIME creation, exit, kernel, user;

    if (GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) {
      s.kernel = fileTime(kernel);
      s.user   = fileTime(user);
    }

    // The game: actors by process level, its lists, decals
    int32_t levels[4] = { -1, -1, -1, -1 };

    for (uint32_t l = 0; l < 4; l++) {
      uint32_t head = 0, tail = 0;

      if (readAt(ProcessHeads + l * 4, head) && readAt(ProcessTails + l * 4, tail) && tail >= head && tail - head < 100000)
        levels[l] = int32_t(tail - head);
    }

    int32_t effects   = listCount(ProcessLists + 0x58);
    int32_t effects2  = listCount(ProcessLists + 0x60);
    int32_t flashes   = listCount(ProcessLists + 0x68);
    int32_t mobiles   = listCount(ProcessLists + 0x70);
    int32_t alive     = listCount(ProcessLists + 0x80);
    int32_t worldDecals = -1, skinDecals = -1;
    readAt(WorldDecalsAlive, worldDecals);
    readAt(SkinDecalsAlive, skinDecals);

    // The world's scene graph: objects at each depth below its root (our tracers and slot balls hang on the root)
    uintptr_t graph = 0;
    uint32_t depthCount[4] = { };

    if (readAt(VrGame::WorldSceneGraph, graph) && graph) {
      vrVisitGameObjects(graph, 3, [&depthCount] (uintptr_t, uint32_t depth) {
        if (depth < 4)
          depthCount[depth]++;
      });
    }

    // The player's place and cell
    uintptr_t player = 0, cell = 0;
    float place[3] = { };
    uint32_t cellId = 0;

    if (readAt(VrGame::Player, player) && player) {
      readAt(player + VrGame::RefLocation + 0, place[0]);
      readAt(player + VrGame::RefLocation + 4, place[1]);
      readAt(player + VrGame::RefLocation + 8, place[2]);

      if (readAt(player + RefParentCell, cell) && cell)
        readAt(cell + VrGame::FormId, cellId);
    }

    double ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - took).count();
    double frames = double(g_frames);
    double sinceStart = std::chrono::duration<double>(now - g_start).count();
    double sinceLoad  = std::chrono::duration<double>(now - g_lastLoad).count();
    constexpr double MB = 1024.0 * 1024.0;

    // The first line has no counters before it: its rates are left out
    bool rates = g_lines > 0;

    Logger::info(str::format("VR: Growth: ", uint32_t(sinceStart), " s in, ",
      g_loadSeen ? str::format(uint32_t(sinceLoad), " s since a loading screen") : std::string("no loading screen seen"),
      "; at ", int32_t(place[0]), " ", int32_t(place[1]), " ", int32_t(place[2]), " cell ", str::format(std::hex, cellId),
      "; per frame over ", g_frames, " frames: ",
      rates ? str::format(double(s.draws - g_prev.draws) / frames, " draws, ", double(s.passes - g_prev.passes) / frames,
        " render passes, ", double(s.submits - g_prev.submits) / frames, " submits, game thread kernel ",
        double(s.kernel - g_prev.kernel) / 10000.0 / frames, " ms + user ", double(s.user - g_prev.user) / 10000.0 / frames,
        " ms; per second ", double(s.faults - g_prev.faults) / seconds, " page faults, ",
        double(s.readOps - g_prev.readOps) / seconds, " file reads (", double(s.readBytes - g_prev.readBytes) / MB / seconds, " MB)")
        : std::string("(first line, no rates)"),
      "; GPU memory used/allocated MB heap 0 ", uint32_t(gpuUsed[0] / MB), "/", uint32_t(gpuAllocated[0] / MB),
      " heap 1 ", uint32_t(gpuUsed[1] / MB), "/", uint32_t(gpuAllocated[1] / MB),
      "; process private ", hasMemory ? uint32_t(memory.PrivateUsage / MB) : 0, " MB, working set ",
      hasMemory ? uint32_t(memory.WorkingSetSize / MB) : 0, " MB, address space used ", uint32_t(addressUsed / MB), " MB, ",
      handles, " handles; actors high/mid-high/mid-low/low ", levels[0], "/", levels[1], "/", levels[2], "/", levels[3],
      ", alive list ", alive, ", mobile objects ", mobiles, ", temporary effects ", effects, "+", effects2,
      ", muzzle flashes ", flashes, ", decals world ", worldDecals, " skin ", skinDecals,
      "; world scene graph objects at depth 1/2/3 ", depthCount[1], "/", depthCount[2], "/", depthCount[3],
      "; our wounds ", vrWoundsLive(), heapsText(), oursText(device), "; this line took ", ms, " ms"));

    g_prev   = s;
    g_last   = now;
    g_frames = 0;
    g_lines++;
  }

}
