#include "vr_item_scripts.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "vr_game_memory.h"

namespace dxvk {

  namespace {

    // Script::Run (0x005AC1E0, __thiscall: owner, locals, container, partial; ret 0x10) at InventoryChanges::RunScripts' call
    constexpr uintptr_t ScriptRunFunction  = 0x005AC1E0;
    constexpr uintptr_t InventoryRunSite   = 0x004D25FF;
    // Script::Run gives ScriptRunManager::Run effect start 0 and finish 0: "push 0; push 0" at 0x005AC275
    constexpr uintptr_t ScriptRunZeroFlags = 0x005AC275;
    // The game's script blocks (ScriptFunctionInfo, 0x28 bytes each, its execute at +0x18): 17 ScriptEffectStart,
    // 18 ScriptEffectFinish (FalloutNV.mem, 0x0118E2F0 + i * 0x28)
    constexpr uintptr_t ScriptBlocks        = 0x0118E2F0;
    constexpr uintptr_t EffectStartExecute  = 0x005C42E0;
    constexpr uintptr_t EffectFinishExecute = 0x005C4320;
    constexpr int16_t   BlockEffectStart    = 17;
    constexpr int16_t   BlockEffectFinish   = 18;
    // The compiled data's lines (SCRIPT_OUTPUT): the opcode, [a reference index and the opcode], the line's size
    constexpr uint16_t OpBegin      = 16;
    constexpr uint16_t OpEnd        = 17;
    constexpr uint16_t OpRefFunction = 28;
    constexpr uint16_t OpScriptName = 29;

    using ScriptRunFn = uint8_t (__fastcall*)(void* script, void* unused, void* owner, void* locals, void* container, uint32_t partial);

    uintptr_t g_reached = ScriptRunFunction;
    bool      g_enabled = false;

    struct Classified {
      uint32_t formId   = 0;
      uint32_t data     = 0;
      uint32_t dataSize = 0;
      bool     idle     = false;
    };

    struct ScriptStat {
      uint32_t formId   = 0;
      uint32_t skipped  = 0;
      uint32_t ran      = 0;
      uint32_t lists    = 0;   // distinct (script, locals) pairs = item lists carrying the script
      uint32_t player   = 0;   // runs whose container is the player
      uint32_t containers[4] = { };
    };

    // (an SRW lock: ~1500 runs a frame; the C library's mutex is a pthread one here)
    struct SrwLock {
      SRWLOCK l = SRWLOCK_INIT;
      void lock() { AcquireSRWLockExclusive(&l); }
      void unlock() { ReleaseSRWLockExclusive(&l); }
    };
    SrwLock g_lock;
    std::unordered_map<uintptr_t, Classified> g_classified;
    std::unordered_map<uintptr_t, ScriptStat> g_stats;
    uint32_t g_classifyLogs = 0;
    uint64_t g_seen = 0, g_skipped = 0, g_sampled = 0;
    int64_t  g_sampleTicks = 0;
    uint64_t g_sessionSkipped = 0;

    // 05/12 (perf-0512, d3d9.vrSkipIdleItemLists): the loop's ExtraDataList::GetScript (0x00418800, __thiscall, no argument; its call at
    // 0x004D2591, the result tested at once: 0 -> the next list) answers NULL for an idle script, so the game skips the list's whole body
    // (the shared temporary reference filled from the list and emptied again, the run, the locals reset). A 64-slot table on this path.
    constexpr uintptr_t GetScriptFunction      = 0x00418800;
    constexpr uintptr_t InventoryGetScriptSite = 0x004D2591;
    using GetScriptFn = void* (__fastcall*)(void* extra, void* unused);
    uintptr_t     g_getScriptReached = GetScriptFunction;
    volatile LONG g_listsOn = 0;
    uint64_t      g_listsSeen = 0, g_listsSkipped = 0, g_sessionListsSkipped = 0;

    struct LeanSlot {
      uintptr_t script  = 0;
      uint32_t  formId  = 0, data = 0, size = 0;
      bool      idle    = false;
      uint32_t  skipped = 0;
    };
    LeanSlot g_lean[64];

    bool classify(uintptr_t script, Classified& c);

    // The (script, locals) pairs of the window, to count the item lists (open addressing, cleared each window)
    constexpr uint32_t PairSlots = 16384;
    struct Pair { uint32_t script, locals; };
    Pair     g_pairs[PairSlots];
    uint32_t g_pairCount = 0;

    bool notePair(uint32_t script, uint32_t locals) {
      if (g_pairCount >= PairSlots * 3 / 4)
        return false;

      uint32_t h = (script * 2654435761u) ^ (locals * 40503u);

      for (uint32_t i = 0; i < PairSlots; i++) {
        Pair& p = g_pairs[(h + i) % PairSlots];

        if (!p.script) {
          p.script = script;
          p.locals = locals;
          g_pairCount++;
          return true;
        }

        if (p.script == script && p.locals == locals)
          return false;
      }

      return false;
    }

    uint32_t formIdOf(uintptr_t form) {
      return form && VrGameMemory::readable(form + 0x0C, 4) ? *reinterpret_cast<const uint32_t*>(form + 0x0C) : 0;
    }

    // Walks the compiled data as ScriptRunner::Run does when no block fires (a Begin's body skipped by its skip size):
    // only ScriptName, Begin 17/18 and End at the top, ending exactly at the data's size
    bool walkIdle(const uint8_t* data, uint32_t size, std::string& why) {
      uint32_t off = 0;
      uint32_t blocks = 0;

      while (off < size) {
        if (off + 4 > size) {
          why = "a line cut short";
          return false;
        }

        uint16_t op = *reinterpret_cast<const uint16_t*>(data + off);
        off += 2;

        if (op == OpRefFunction) {
          why = "a function on a reference outside a block";
          return false;
        }

        uint16_t length = *reinterpret_cast<const uint16_t*>(data + off);
        off += 2;

        if (op == OpBegin) {
          if (length < 6 || off + 6 > size) {
            why = "a Begin line too short";
            return false;
          }

          int16_t block = *reinterpret_cast<const int16_t*>(data + off);
          int32_t skip  = *reinterpret_cast<const int32_t*>(data + off + 2);

          if (block != BlockEffectStart && block != BlockEffectFinish) {
            why = str::format("block ", block, " (not ScriptEffectStart/Finish)");
            return false;
          }

          if (skip < 0 || uint64_t(off) + length + uint32_t(skip) > size) {
            why = "a block's size past the data";
            return false;
          }

          off += length + uint32_t(skip);
          blocks++;
          continue;
        }

        if (op == OpScriptName || op == OpEnd) {
          off += length;
          continue;
        }

        why = str::format("line ", op, " outside a block");
        return false;
      }

      if (off != size) {
        why = "the walk ended past the data";
        return false;
      }

      if (!blocks) {
        why = "no block";
        return false;
      }

      why = str::format(blocks, " block(s), ScriptEffectStart/Finish only");
      return true;
    }

    bool classify(uintptr_t script, Classified& c) {
      std::string why;
      uint32_t formId = formIdOf(script);
      bool idle = false;
      uint32_t data = 0, size = 0;

      if (!VrGameMemory::readable(script + 0x18, 0x1C)) {
        why = "the script not readable";
      } else {
        // The header at +0x18: the data's size +0x20, the magic-effect flag +0x29 (the runner writes the effect data's
        // start and finish bytes only with it); the compiled data at +0x30
        size = *reinterpret_cast<const uint32_t*>(script + 0x20);
        bool effect = *reinterpret_cast<const uint8_t*>(script + 0x29) != 0;
        data = *reinterpret_cast<const uint32_t*>(script + 0x30);

        if (!effect)
          why = "not a magic-effect script";
        else if (!data || size <= 4 || size > 0x10000 || !VrGameMemory::readable(data, size))
          why = "its compiled data not readable";
        else
          idle = walkIdle(reinterpret_cast<const uint8_t*>(data), size, why);
      }

      c.formId = formId;
      c.data = data;
      c.dataSize = size;
      c.idle = idle;

      if (g_classifyLogs++ < 40)
        Logger::info(str::format("VR: Item scripts: script ", std::hex, formId, std::dec, " ", idle ? "IDLE in an inventory run, not run" : "run as before",
          " (", why, ")"));

      return idle;
    }

    void* __fastcall inventoryGetScript(void* extra, void* unused) {
      void* script = reinterpret_cast<GetScriptFn>(g_getScriptReached)(extra, nullptr);
      uintptr_t s = reinterpret_cast<uintptr_t>(script);

      if (!s || !g_listsOn)
        return script;

      // The game reads this form right after (initialised, form type 0x11 at +0x04): only a script is classified
      if (*reinterpret_cast<const uint8_t*>(s + 0x04) != 0x11)
        return script;

      uint32_t formId = *reinterpret_cast<const uint32_t*>(s + 0x0C);
      uint32_t data   = *reinterpret_cast<const uint32_t*>(s + 0x30);
      uint32_t size   = *reinterpret_cast<const uint32_t*>(s + 0x20);
      bool idle = false;
      {
        std::lock_guard<SrwLock> lock(g_lock);
        g_listsSeen++;
        LeanSlot& slot = g_lean[(s >> 4) & 63];

        if (slot.script != s || slot.formId != formId || slot.data != data || slot.size != size) {
          Classified& c = g_classified[s];

          if (!c.formId || c.formId != formId || c.data != data || c.dataSize != size)
            classify(s, c);

          slot.script  = s;
          slot.formId  = formId;
          slot.data    = data;
          slot.size    = size;
          slot.idle    = c.idle;
          slot.skipped = 0;
        }

        idle = slot.idle;

        if (idle) {
          slot.skipped++;
          g_listsSkipped++;
          g_sessionListsSkipped++;
        }
      }

      // NULL: the game's own 'no script on this list' branch (0x004D2599 je 0x004D2644)
      return idle ? nullptr : script;
    }

    uint8_t __fastcall inventoryScriptRun(void* script, void* unused, void* owner, void* locals, void* container, uint32_t partial) {
      auto original = reinterpret_cast<ScriptRunFn>(g_reached);
      uintptr_t s = reinterpret_cast<uintptr_t>(script);

      if (!s)
        return original(script, nullptr, owner, locals, container, partial);

      bool idle = false;
      bool sample = false;
      {
        std::lock_guard<SrwLock> lock(g_lock);
        g_seen++;
        Classified& c = g_classified[s];
        // (the game's own script, read by Script::Run right after anyway: no memory check per run)
        uint32_t formId = *reinterpret_cast<const uint32_t*>(s + 0x0C);
        uint32_t data   = *reinterpret_cast<const uint32_t*>(s + 0x30);
        uint32_t size   = *reinterpret_cast<const uint32_t*>(s + 0x20);

        if (!c.formId || c.formId != formId || c.data != data || c.dataSize != size)
          classify(s, c);

        idle = c.idle && !partial;

        if (idle) {
          ScriptStat& st = g_stats[s];
          st.formId = c.formId;

          if (notePair(uint32_t(s), uint32_t(reinterpret_cast<uintptr_t>(locals))))
            st.lists++;

          // the inventory's owner (the game's reference, its form id +0x0C)
          uint32_t holder = container ? *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(container) + 0x0C) : 0;

          if (holder == 0x14)
            st.player++;

          for (uint32_t& h : st.containers) {
            if (h == holder)
              break;

            if (!h) {
              h = holder;
              break;
            }
          }

          // One in 256 run as before, timed: what a skipped run costs
          sample = (++st.ran % 256) == 0;

          if (!sample) {
            st.skipped++;
            g_skipped++;
            g_sessionSkipped++;
          }
        }
      }

      if (idle && !sample)
        return 0;   // what the run returns: nothing executed, nothing asked to stop the reference's scripts

      if (!sample)
        return original(script, nullptr, owner, locals, container, partial);

      LARGE_INTEGER a, b;
      QueryPerformanceCounter(&a);
      uint8_t result = original(script, nullptr, owner, locals, container, partial);
      QueryPerformanceCounter(&b);
      {
        std::lock_guard<SrwLock> lock(g_lock);
        g_sampled++;
        g_sampleTicks += b.QuadPart - a.QuadPart;
      }
      return result;
    }

  }


  void vrItemScriptsConfigure(bool skipIdle) {
    if (!skipIdle) {
      Logger::info("VR: Item scripts: every inventory item script is run (d3d9.vrSkipIdleItemScripts False)");
      return;
    }

    if (g_enabled)
      return;

    // The proof's conditions, read in the game now: Script::Run's "push 0; push 0" (effect start, finish), the two
    // blocks' functions the game's own
    static const uint8_t zeroFlags[] = { 0x6A, 0x00, 0x6A, 0x00 };
    bool flags = VrGameMemory::readable(ScriptRunZeroFlags, 4) && !std::memcmp(reinterpret_cast<const void*>(ScriptRunZeroFlags), zeroFlags, 4);
    bool blocks = VrGameMemory::readable(ScriptBlocks + 17 * 0x28, 2 * 0x28)
      && *reinterpret_cast<const uintptr_t*>(ScriptBlocks + 17 * 0x28 + 0x18) == EffectStartExecute
      && *reinterpret_cast<const uintptr_t*>(ScriptBlocks + 18 * 0x28 + 0x18) == EffectFinishExecute;
    uintptr_t target = 0;

    if (!flags || !blocks || !VrGameMemory::callTarget(InventoryRunSite, &target) || !target) {
      Logger::warn(str::format("VR: Item scripts: not placed (d3d9.vrSkipIdleItemScripts): Script::Run's zero effect flags ", flags ? "found" : "NOT found",
        ", the effect blocks' functions ", blocks ? "the game's" : "CHANGED", ", 0x4d25ff ", target ? "a call" : "not a call"));
      return;
    }

    g_reached = target;

    if (!VrGameMemory::redirectCall(InventoryRunSite, target, reinterpret_cast<const void*>(&inventoryScriptRun))) {
      Logger::warn("VR: Item scripts: InventoryChanges::RunScripts' call to Script::Run not redirected; every item script is run");
      return;
    }

    g_enabled = true;
    Logger::info(str::format("VR: Item scripts: an inventory item's magic-effect script with only ScriptEffectStart/Finish blocks is not run there ",
      "(it can execute nothing: the run gives both effect flags 0) (d3d9.vrSkipIdleItemScripts True); 0x4d25ff -> 0x", std::hex, target, std::dec,
      target != ScriptRunFunction ? " (another plugin's, chained)" : "", "; one run in 256 still made and timed"));
  }


  void vrItemListsSkipConfigure(bool on) {
    if (!on) {
      Logger::info("VR: Item scripts: every list with a script walked by the game as before (d3d9.vrSkipIdleItemLists False)");
      return;
    }

    if (!g_enabled) {
      Logger::info("VR: Item scripts: the lists' skip needs d3d9.vrSkipIdleItemScripts (its checks of the game's code): not placed");
      return;
    }

    if (g_listsOn)
      return;

    // mov ecx, [ebp-0x28] (the list); call GetScript; mov [ebp-0x2c], eax; cmp dword [ebp-0x2c], 0; je (the next list)
    static const uint8_t before[] = { 0x8B, 0x4D, 0xD8 };
    static const uint8_t after[]  = { 0x89, 0x45, 0xD4, 0x83, 0x7D, 0xD4, 0x00, 0x0F, 0x84 };
    uintptr_t target = 0;
    bool bytes = VrGameMemory::matchesExact(InventoryGetScriptSite - 3, before, sizeof(before))
              && VrGameMemory::matchesExact(InventoryGetScriptSite + 5, after, sizeof(after));

    if (!bytes || !VrGameMemory::callTarget(InventoryGetScriptSite, &target) || !target) {
      Logger::warn(str::format("VR: Item scripts: the lists' skip NOT placed (d3d9.vrSkipIdleItemLists): the loop's bytes at 0x4d258e ",
        bytes ? "match" : "DO NOT match", ", ", target ? "a call" : "no call"));
      return;
    }

    g_getScriptReached = target;

    if (!VrGameMemory::redirectCall(InventoryGetScriptSite, target, reinterpret_cast<const void*>(&inventoryGetScript))) {
      Logger::warn("VR: Item scripts: the loop's GetScript call not redirected; each list walked as before");
      return;
    }

    InterlockedExchange(&g_listsOn, 1);
    Logger::info(str::format("VR: Item scripts: a list whose script is idle there is skipped whole by the inventory's loop (no fill and empty ",
      "of the shared temporary reference; d3d9.vrSkipIdleItemLists True); 0x4d2591 -> 0x", std::hex, target, std::dec,
      target != GetScriptFunction ? " (another plugin's, chained)" : ""));
  }


  void vrItemScriptsLog(uint32_t frames) {
    if (!g_enabled)
      return;

    frames = std::max(frames, 1u);
    std::vector<ScriptStat> stats;
    uint64_t seen, skipped, sampled, sessionSkipped;
    int64_t ticks;
    {
      std::lock_guard<SrwLock> lock(g_lock);

      for (auto& entry : g_stats) {
        if (entry.second.ran)
          stats.push_back(entry.second);
      }

      g_stats.clear();
      seen = g_seen; skipped = g_skipped; sampled = g_sampled; ticks = g_sampleTicks; sessionSkipped = g_sessionSkipped;
      g_seen = g_skipped = g_sampled = 0;
      g_sampleTicks = 0;
      std::memset(g_pairs, 0, sizeof(g_pairs));
      g_pairCount = 0;
    }

    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    double perRunMs = sampled ? double(ticks) * 1000.0 / double(frequency.QuadPart) / double(sampled) : 0.0;
    // 05/12 (perf-0512): the lists skipped whole (d3d9.vrSkipIdleItemLists)
    std::string lists;

    if (g_listsOn) {
      std::lock_guard<SrwLock> lock(g_lock);
      std::string top;
      uint32_t shown = 0;

      for (LeanSlot& slot : g_lean) {
        if (slot.skipped && shown < 6) {
          top += str::format(" [script ", std::hex, slot.formId, std::dec, ": ", double(slot.skipped) / frames, " a frame]");
          shown++;
        }

        slot.skipped = 0;
      }

      lists = str::format(" Lists skipped whole (d3d9.vrSkipIdleItemLists): ", double(g_listsSkipped) / frames, " a frame of ",
        double(g_listsSeen) / frames, " lists with a script (", g_sessionListsSkipped, " in the session);", top);
      g_listsSeen = g_listsSkipped = 0;
    }
    std::sort(stats.begin(), stats.end(), [] (const ScriptStat& a, const ScriptStat& b) { return a.skipped > b.skipped; });
    std::string parts;

    for (size_t i = 0; i < stats.size() && i < 8; i++) {
      const ScriptStat& s = stats[i];
      std::string holders;

      for (uint32_t h : s.containers) {
        if (h)
          holders += str::format(holders.empty() ? "" : " ", std::hex, h, std::dec);
      }

      parts += str::format(" [script ", std::hex, s.formId, std::dec, ": ", double(s.skipped) / frames, " skipped a frame, on ", s.lists,
        " item lists, ", s.ran ? 100.0 * double(s.player) / double(s.ran) : 0.0, " % the player's; holders ", holders.empty() ? std::string("?") : holders, "]");
    }

    Logger::info(str::format("VR: Item scripts over ", frames, " frames: inventory runs ", double(seen) / frames, " a frame, skipped ",
      double(skipped) / frames, " a frame (", sessionSkipped, " in the session); a run made costs ", perRunMs, " ms (", sampled, " timed), so ~",
      perRunMs * double(skipped) / frames, " ms a frame saved (d3d9.vrSkipIdleItemScripts);", parts.empty() ? std::string(" none") : parts, lists));
  }

}
