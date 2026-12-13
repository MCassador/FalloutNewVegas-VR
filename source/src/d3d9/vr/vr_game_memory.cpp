#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>

#include <windows.h>

#include "../../util/config/config.h"
#include "../../util/log/log.h"
#include "../../util/thread.h"
#include "../../util/util_string.h"

#include "vr_game_memory.h"

namespace dxvk {

  namespace {

    constexpr uint8_t  CallOpcode = 0xE8;
    constexpr uint32_t CallLength = 5;

    // 07/11: the supported executable: two settings' names where this version has them (its data, which no plugin rewrites;
    // the file on disk is no use, Steam encrypts its code)
    bool supportedVersion() {
      constexpr uintptr_t CarryName = 0x010512D4, PostProcessName = 0x010C1774;
      static const char Carry[] = "fAVDCarryWeightsBase", PostProcess[] = "iPostProcessMilliseconds";

      return VrGameMemory::readable(CarryName, sizeof(Carry)) && VrGameMemory::readable(PostProcessName, sizeof(PostProcess))
        && !std::memcmp(reinterpret_cast<const void*>(CarryName), Carry, sizeof(Carry) - 1)
        && !std::memcmp(reinterpret_cast<const void*>(PostProcessName), PostProcess, sizeof(PostProcess) - 1);
    }

    // A function's start (push ebp; mov ebp, esp) expected, another thing there, on the supported version: compiled again
    bool functionRewritten(uintptr_t address, const uint8_t* bytes, size_t size) {
      (void) address;
      return size >= 3 && bytes[0] == 0x55 && bytes[1] == 0x8B && bytes[2] == 0xEC && supportedVersion();
    }

    // Only the target of a call differs (the same instructions round it): another plugin hooked that call
    bool onlyCallsDiffer(uintptr_t address, const uint8_t* bytes, size_t size) {
      auto* code = reinterpret_cast<const uint8_t*>(address);

      for (size_t i = 0; i < size; i++) {
        if (bytes[i] == CallOpcode && code[i] == CallOpcode && i + CallLength <= size) {
          i += CallLength - 1;
          continue;
        }

        if (bytes[i] != code[i])
          return false;
      }

      return true;
    }

    // 27/10: the game functions found changed, each logged once (at most this many)
    constexpr size_t   MismatchLogMax = 64;
    std::mutex             g_mismatchLock;
    std::vector<uintptr_t> g_mismatches;

    std::string moduleOf(uintptr_t address) {
      HMODULE module = nullptr;

      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCSTR>(address), &module) || !module)
        return "no module";

      char path[MAX_PATH] = { };
      GetModuleFileNameA(module, path, MAX_PATH);
      std::string name = path;
      size_t slash = name.find_last_of("\\/");
      return str::format(slash == std::string::npos ? name : name.substr(slash + 1), "+0x", std::hex,
        address - reinterpret_cast<uintptr_t>(module));
    }

    void logMismatch(uintptr_t address, const uint8_t* expected, size_t size, bool readable) {
      std::lock_guard<std::mutex> lock(g_mismatchLock);

      if (g_mismatches.size() >= MismatchLogMax)
        return;

      for (uintptr_t seen : g_mismatches) {
        if (seen == address)
          return;
      }

      g_mismatches.push_back(address);

      if (!readable) {
        Logger::info(str::format("VR: Game code at 0x", std::hex, address, " is not readable"));
        return;
      }

      auto* code = reinterpret_cast<const uint8_t*>(address);
      std::string found, wanted;

      for (size_t i = 0; i < size && i < 16; i++) {
        found  += str::format(i ? " " : "", std::hex, uint32_t(code[i] >> 4), uint32_t(code[i] & 15));
        wanted += str::format(i ? " " : "", std::hex, uint32_t(expected[i] >> 4), uint32_t(expected[i] & 15));
      }

      // A jump or a call first: another plugin's hook, where it goes
      std::string to;

      if (code[0] == 0xE9 || code[0] == 0xE8) {
        int32_t displacement = 0;
        std::memcpy(&displacement, code + 1, sizeof(displacement));
        to = ", it jumps into " + moduleOf(address + 5 + uint32_t(displacement));
      } else if (code[0] == 0xFF && code[1] == 0x25) {
        uintptr_t slot = 0;
        std::memcpy(&slot, code + 2, sizeof(slot));
        to = ", it jumps through 0x" + str::format(std::hex, slot);
      }

      Logger::info(str::format("VR: Game code at 0x", std::hex, address, " changed: ", found, " (expected ", wanted, ")", to));
    }

    // 27/10 (the game's threads on: a check of a pointer of the grapple's, idle, cost up to 1.4 ms a frame): the game's
    // own image (its code and globals) is always there, VirtualQuery waits for the address space's lock while other
    // threads map memory. Its calls and their time are counted for the frame statistics.
    uintptr_t g_imageStart   = 0;
    uintptr_t g_imageEnd     = 0;
    bool      g_imageFound   = false;
    uint32_t  g_queries      = 0;
    double    g_queryMs      = 0.0;
    // 18/11 (the hand block's hitch probe): the same, with the longest one, taken by the probe only
    uint32_t  g_probeQueries = 0;
    double    g_probeMs      = 0.0;
    double    g_probeLongest = 0.0;

    void noteProbeQuery(double ms) {
      g_probeQueries++;
      g_probeMs += ms;

      if (ms > g_probeLongest)
        g_probeLongest = ms;
    }

    // 27/10 (the log: 53 VirtualQuery a frame, 5.4 ms a frame on the game's thread): the regions found are kept for
    // the frame, the same ones are checked again and again
    struct Region {
      uintptr_t start    = 0;
      uintptr_t end      = 0;
      bool      readable = false;
      uint32_t  frame    = 0;
      // 07/12 (logs0712b): the frame a readable region is checked again (its frame + ReadableFrames + a spread by its address)
      uint32_t  expires  = 0;
    };

    // 28/10 (the log on OpenComposite: 11 a frame still, 8.6 ms a frame, the address space's lock held by the driver's
    // and the runtime's threads): a readable region is kept for this many frames (the game's heap is not given back
    // as it plays), one that is not for its frame only
    constexpr uint32_t    CachedRegions = 256;
    constexpr uint32_t    ReadableFrames = 120;
    Region                g_regions[CachedRegions];
    uint32_t              g_nextRegion  = 0;
    std::atomic<uint32_t> g_frame { 1 };
    dxvk::mutex           g_regionLock;

    // 07/12 (logs0712b; log 07/12 21:07, DLL 915edc78763b: after a save's load 59 'Hand block hitch' lines of 5-10 ms in the holsters' update,
    // 5-7 ms of it VirtualQuery, 8-21 calls at 0.3-0.7 ms each, every few seconds (hands_ms_max 5-10 ms in every 5 s window after the load,
    // 1-2 ms before it): the regions read in the same frame all expired together ReadableFrames later and were asked again in one frame).
    // d3d9.vrMemCheckSpread (True): a readable region expires ReadableFrames + 0..63 frames (by its address) after its check, and at most
    // MaxRechecksAFrame expired readable regions are asked again a frame; the others kept for at most ReadableFrames more (put off).
    constexpr uint32_t    MaxRechecksAFrame = 2;
    bool                  g_spread          = false;   // read at the first newFrame (the game's thread, in play)
    bool                  g_spreadRead      = false;
    uint32_t              g_rechecksThisFrame = 0;
    // the 60 s line 'VR: Memory checks over 60 s'
    uint32_t              g_kNew = 0, g_kRecheck = 0, g_kUnreadable = 0, g_kPutOff = 0, g_kCalls = 0;
    double                g_kMs = 0.0, g_kLongest = 0.0;
    uint32_t              g_frameCalls = 0, g_worstFrameCalls = 0;
    double                g_frameMs = 0.0, g_worstFrameMs = 0.0;
    uint32_t              g_kFrames = 0;
    std::chrono::steady_clock::time_point g_kSince;

    uint32_t spreadOf(uintptr_t start) {
      uint32_t h = uint32_t(start >> 12);
      h ^= h >> 7;
      h *= 0x9E3779B1u;
      return (h >> 26) & 63u;
    }

    void findImage() {
      g_imageFound = true;
      auto image = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));

      if (!image)
        return;

      auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
      auto nt  = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + dos->e_lfanew);

      if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE)
        return;

      g_imageStart = reinterpret_cast<uintptr_t>(image);
      g_imageEnd   = g_imageStart + nt->OptionalHeader.SizeOfImage;
    }

    bool isReadable(uintptr_t address, size_t size) {
      if (!g_imageFound)
        findImage();

      if (address >= g_imageStart && address + size <= g_imageEnd && address + size >= address)
        return true;

      uint32_t frame = g_frame.load();
      bool recheck = false;

      {
        std::lock_guard<dxvk::mutex> lock(g_regionLock);
        const Region* stale = nullptr;

        for (const Region& region : g_regions) {
          if (!region.frame || address < region.start || address >= region.end)
            continue;

          // 07/12 (logs0712b): with the spread, a readable region is fresh until its own expiry (frame + ReadableFrames + 0..63)
          bool fresh = region.readable
            ? (g_spread ? int32_t(region.expires - frame) > 0 : frame - region.frame < ReadableFrames)
            : region.frame == frame;

          if (fresh)
            return region.readable && address + size <= region.end && address + size >= address;

          if (region.readable && frame - region.frame < ReadableFrames * 2 && (!stale || int32_t(region.frame - stale->frame) > 0))
            stale = &region;
        }

        // 07/12 (logs0712b): an expired readable region (checked under 2 x ReadableFrames ago) asked again only if this frame has not asked
        // MaxRechecksAFrame already; otherwise kept until a later frame (the bursts of 8-21 VirtualQuery in one frame spread out)
        if (stale) {
          if (g_spread && g_rechecksThisFrame >= MaxRechecksAFrame) {
            g_kPutOff++;
            return address + size <= stale->end && address + size >= address;
          }

          recheck = true;
          g_rechecksThisFrame++;
        }
      }

      MEMORY_BASIC_INFORMATION info = { };
      auto start = std::chrono::steady_clock::now();
      SIZE_T found = VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info));
      double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
      g_queryMs += took;
      g_queries++;
      noteProbeQuery(took);

      bool readable = found && info.State == MEM_COMMIT && !(info.Protect & (PAGE_NOACCESS | PAGE_GUARD));
      uintptr_t regionStart = reinterpret_cast<uintptr_t>(info.BaseAddress);
      uintptr_t regionEnd   = regionStart + info.RegionSize;

      {
        std::lock_guard<dxvk::mutex> lock(g_regionLock);
        g_kCalls++;
        g_kMs += took;
        g_kLongest = std::max(g_kLongest, took);
        g_frameCalls++;
        g_frameMs += took;

        if (!readable)
          g_kUnreadable++;
        else if (recheck)
          g_kRecheck++;
        else
          g_kNew++;

        if (found)
          g_regions[g_nextRegion++ % CachedRegions] = { regionStart, regionEnd, readable, frame, frame + ReadableFrames + (g_spread ? spreadOf(regionStart) : 0u) };
      }

      if (!found)
        return false;

      // The range must not leave the region that was just checked
      return readable && address + size <= regionEnd;
    }

    bool readCallTarget(uintptr_t site, uintptr_t* target) {
      if (!isReadable(site, CallLength))
        return false;

      const uint8_t* code = reinterpret_cast<const uint8_t*>(site);

      if (code[0] != CallOpcode)
        return false;

      int32_t displacement = 0;
      std::memcpy(&displacement, code + 1, sizeof(displacement));

      *target = site + CallLength + displacement;
      return true;
    }

  }


  bool VrGameMemory::matches(
          uintptr_t             address,
    const uint8_t*              bytes,
          size_t                size) {
    bool readable = isReadable(address, size);

    if (readable && !std::memcmp(reinterpret_cast<const void*>(address), bytes, size))
      return true;

    logMismatch(address, bytes, size, readable);

    // 07/11 (user: no VR page under Tale of Two Wastelands; the log: seven of these checks failed on the same executable):
    // lStewieAl's Engine Optimizations compiles small functions of the game again, and plugins hook its calls. Still the
    // right game: these only guard against another version, which the version's own data tells
    if (readable && (onlyCallsDiffer(address, bytes, size) || functionRewritten(address, bytes, size))) {
      Logger::info(str::format("VR: Game code at 0x", std::hex, address, " is another plugin's, the executable is the expected one"));
      return true;
    }

    return false;
  }


  bool VrGameMemory::matchesExact(
          uintptr_t             address,
    const uint8_t*              bytes,
          size_t                size) {
    bool readable = isReadable(address, size);

    if (readable && !std::memcmp(reinterpret_cast<const void*>(address), bytes, size))
      return true;

    logMismatch(address, bytes, size, readable);
    return false;
  }


  bool VrGameMemory::readable(
          uintptr_t             address,
          size_t                size) {
    return isReadable(address, size);
  }


  bool VrGameMemory::readableNow(
          uintptr_t             address,
          size_t                size) {
    MEMORY_BASIC_INFORMATION info = { };
    auto start = std::chrono::steady_clock::now();
    SIZE_T found = VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info));
    noteProbeQuery(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());

    if (!found || info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return false;

    return address + size >= address && address + size <= reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
  }


  void VrGameMemory::newFrame() {
    // 07/12 (logs0712b): d3d9.vrMemCheckSpread read once, on the game's thread in play (not at the DLL's load)
    if (!g_spreadRead) {
      g_spreadRead = true;
      g_spread = Config::getUserConfig(true).getOption<bool>("d3d9.vrMemCheckSpread", true);
      g_kSince = std::chrono::steady_clock::now();
      Logger::info(str::format("VR: Memory checks: d3d9.vrMemCheckSpread ", g_spread ? "True" : "False",
        g_spread ? str::format(" (a readable region checked again ", ReadableFrames, "-", ReadableFrames + 63, " frames after its check, at most ",
          MaxRechecksAFrame, " such VirtualQuery a frame, the rest put off by at most ", ReadableFrames, " frames)")
          : std::string(" (every readable region checked again ") + std::to_string(ReadableFrames) + " frames after its check, all in that frame)",
        "; a line 'VR: Memory checks over 60 s' every minute"));
    }

    std::string line;

    {
      std::lock_guard<dxvk::mutex> lock(g_regionLock);
      g_rechecksThisFrame = 0;
      g_kFrames++;

      if (g_frameCalls > g_worstFrameCalls || (g_frameCalls == g_worstFrameCalls && g_frameMs > g_worstFrameMs)) {
        g_worstFrameCalls = g_frameCalls;
        g_worstFrameMs    = g_frameMs;
      }

      g_frameCalls = 0;
      g_frameMs    = 0.0;

      auto now = std::chrono::steady_clock::now();

      if (now - g_kSince >= std::chrono::seconds(60)) {
        auto r2 = [] (double v) { return int(v * 100.0 + 0.5) / 100.0; };
        line = str::format("VR: Memory checks over 60 s: ", g_kCalls, " VirtualQuery in ", r2(g_kMs), " ms (the longest ", r2(g_kLongest),
          " ms) over ", g_kFrames, " frames: new regions ", g_kNew, ", expired readable regions asked again ", g_kRecheck, ", not readable ", g_kUnreadable,
          "; rechecks put off to a later frame ", g_kPutOff, " (d3d9.vrMemCheckSpread ", g_spread ? "True" : "False", "); the frame with the most: ",
          g_worstFrameCalls, " calls in ", r2(g_worstFrameMs), " ms");
        g_kSince = now;
        g_kNew = g_kRecheck = g_kUnreadable = g_kPutOff = g_kCalls = g_kFrames = 0;
        g_kMs = g_kLongest = 0.0;
        g_worstFrameCalls = 0;
        g_worstFrameMs = 0.0;
      }
    }

    if (!line.empty())
      Logger::info(line);

    g_frame++;
  }


  void VrGameMemory::takeProbeQueryStats(uint32_t& calls, double& ms, double& longest) {
    calls   = g_probeQueries;
    ms      = g_probeMs;
    longest = g_probeLongest;
    g_probeQueries = 0;
    g_probeMs      = 0.0;
    g_probeLongest = 0.0;
  }


  void VrGameMemory::takeQueryStats(uint32_t& calls, double& ms) {
    calls = g_queries;
    ms    = g_queryMs;
    g_queries = 0;
    g_queryMs = 0.0;
  }


  bool VrGameMemory::callsTo(
          uintptr_t             site,
          uintptr_t             target) {
    uintptr_t currentTarget = 0;
    return readCallTarget(site, &currentTarget) && currentTarget == target;
  }


  bool VrGameMemory::callTarget(
          uintptr_t             site,
          uintptr_t*            target) {
    return readCallTarget(site, target);
  }


  bool VrGameMemory::replaceBytes(
          uintptr_t             address,
    const uint8_t*              expected,
    const uint8_t*              bytes,
          size_t                size) {
    if (!matches(address, expected, size))
      return false;

    DWORD oldProtect = 0;

    if (!VirtualProtect(reinterpret_cast<void*>(address), size, PAGE_EXECUTE_READWRITE, &oldProtect))
      return false;

    std::memcpy(reinterpret_cast<void*>(address), bytes, size);
    VirtualProtect(reinterpret_cast<void*>(address), size, oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), size);
    return true;
  }


  bool VrGameMemory::redirectCall(
          uintptr_t             site,
          uintptr_t             expectedTarget,
    const void*                 newTarget) {
    if (!callsTo(site, expectedTarget))
      return false;

    uint8_t* code = reinterpret_cast<uint8_t*>(site);
    DWORD oldProtect = 0;

    if (!VirtualProtect(code, CallLength, PAGE_EXECUTE_READWRITE, &oldProtect))
      return false;

    int32_t newDisplacement = static_cast<int32_t>(
      reinterpret_cast<uintptr_t>(newTarget) - (site + CallLength));
    std::memcpy(code + 1, &newDisplacement, sizeof(newDisplacement));

    VirtualProtect(code, CallLength, oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), code, CallLength);
    return true;
  }


  bool VrGameMemory::redirectVirtual(
          uintptr_t             slot,
          uintptr_t             expectedTarget,
    const void*                 newTarget) {
    if (!isReadable(slot, sizeof(uintptr_t)))
      return false;

    uintptr_t* entry = reinterpret_cast<uintptr_t*>(slot);

    if (*entry != expectedTarget)
      return false;

    DWORD oldProtect = 0;

    if (!VirtualProtect(entry, sizeof(*entry), PAGE_READWRITE, &oldProtect))
      return false;

    *entry = reinterpret_cast<uintptr_t>(newTarget);

    VirtualProtect(entry, sizeof(*entry), oldProtect, &oldProtect);
    return true;
  }


  bool VrGameMemory::redirectVirtualChained(
          uintptr_t             slot,
          uintptr_t             expectedTarget,
    const void*                 newTarget,
          uintptr_t*            previous) {
    if (!isReadable(slot, sizeof(uintptr_t)))
      return false;

    uintptr_t* entry = reinterpret_cast<uintptr_t*>(slot);
    uintptr_t current = *entry;

    // Not the game's: a plugin's function in its place, in the code of a loaded module
    if (current != expectedTarget) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!current || !VirtualQuery(reinterpret_cast<void*>(current), &info, sizeof(info)) || info.State != MEM_COMMIT
       || info.Type != MEM_IMAGE || !(info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return false;
    }

    DWORD oldProtect = 0;

    if (!VirtualProtect(entry, sizeof(*entry), PAGE_READWRITE, &oldProtect))
      return false;

    *entry = reinterpret_cast<uintptr_t>(newTarget);

    VirtualProtect(entry, sizeof(*entry), oldProtect, &oldProtect);

    if (previous)
      *previous = current;

    return true;
  }

}
