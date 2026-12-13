#include "vr_crash_log.h"
#include "vr_desktop_watch.h"
#include "vr_game_memory.h"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>   // 07/12 (perf0712): std::atexit
#include <algorithm>   // 05/12 (perf-0512 round 2b)
#include <iterator>
#include <cstring>
#include <string>
#include <vector>
#include <iomanip>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "vr_stats.h"   // 05/12 (perf-0512 round 2)
#include "../../util/config/config.h"   // 11/12 (havokdiag: its keys read where the watch is configured)

namespace dxvk {

  // 12/11: ends the VR session of a quitting game (vr_system.cpp)
  bool vrSystemEndForExit(const char* why);

  // 05/12: the Drivables chute guard installed once the mod is loaded (below)
  void vrDrivablesChuteGuardFrame();

  namespace {

    LPTOP_LEVEL_EXCEPTION_FILTER g_previous  = nullptr;
    bool                         g_installed = false;
    HANDLE                       g_file      = INVALID_HANDLE_VALUE;

    void put(const char* text) {
      DWORD written = 0;
      WriteFile(g_file, text, DWORD(std::strlen(text)), &written, nullptr);
    }

    // 06/12 (crash 0x0084E3AA, fnv-re\crash-0612-44e3aa.md): the inventories' temporary reference and the next created id, read safely
    // (ReadProcessMemory: a bad pointer gives false, no exception) at a load's start [0] and end [1]
    constexpr uintptr_t kInvTempRefPtr  = 0x011C6444;   // InventoryChanges' temporary reference (made in InventoryChanges::InventoryChanges, 0x004BEFB0)
    constexpr uintptr_t kDataHandlerPtr = 0x011C3F2C;   // TESDataHandler*; its next created id at +0x208 (TESDataHandler::GetNextID 0x00469800)

    struct LoadIds {
      uint32_t ref    = 0;
      uint32_t id     = 0;
      uint32_t type   = 0;
      uint32_t base   = 0;
      uint32_t nextId = 0;
      DWORD    tick   = 0;
      bool     set    = false;
    };

    LoadIds g_loadIds[2];

    bool peek32(uintptr_t a, uint32_t& v) {
      SIZE_T got = 0;
      v = 0;
      return a >= 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(a), &v, 4, &got) && got == 4;
    }

    LoadIds readLoadIds() {
      LoadIds r;
      uint32_t dh = 0;

      if (peek32(kDataHandlerPtr, dh) && dh)
        peek32(dh + 0x208, r.nextId);

      if (peek32(kInvTempRefPtr, r.ref) && r.ref) {
        peek32(r.ref + 0x0C, r.id);
        peek32(r.ref + 0x04, r.type);
        r.type &= 0xFF;
        peek32(r.ref + 0x20, r.base);
      }

      r.tick = GetTickCount();
      r.set  = true;
      return r;
    }

    // 09/11: the last things done, a ring written over; each entry its frame, its time and its text
    struct TraceEntry {
      LONG  frame;
      DWORD tick;
      char  text[160];
    };

    // 21/11 (four physics crashes in a day, the 48 last actions all the same few read-only scripts run 4-10 times a second, the
    // window 3-7 s): 256 kept, and a script already noted in the last 10 s not noted again (one line each 10 s), so the actions
    // of the minute before a crash are there
    constexpr LONG     TraceCount = 256;
    TraceEntry         g_trace[TraceCount] = { };
    volatile LONG      g_traceNext = 0;
    volatile LONG      g_traceFrames = 0;

    // 06/12 (crash 02:46:54 at 0x00DD80E5, fnv-re\crash-0612-9d80e5.md: Havok's heap broken, found when a ragdoll controller was freed;
    // the 256 actions above 60 s of scripts): FNVVR's scene actions only (models loaded, nodes attached / detached: every vrCrashTrace
    // that is not a script or a desktop line), the last 64; the player's cell / worldspace changes (read once a frame), the last 8;
    // and FNVVR's writes into game projectiles (the pointer, its id, what, first / last time, how many), the last 32 pointers
    TraceEntry         g_objTrace[64] = { };
    volatile LONG      g_objTraceNext = 0;

    struct CellChange { LONG frame; DWORD tick; uint32_t cell, cellId, world, worldId; };
    CellChange         g_cellChanges[8] = { };
    volatile LONG      g_cellChangeNext = 0;
    uint32_t           g_cellNow = 0;

    struct ProjWrite { uintptr_t p; uint32_t id; const char* what; LONG frame; DWORD first, last; uint32_t count; };
    ProjWrite          g_projWrites[32] = { };
    LONG               g_projWriteNext = 0;
    SRWLOCK            g_projWriteLock = SRWLOCK_INIT;

    // 07/12 (crash 17:39:24 at 0x00D2C5DA, fnv-re\crash-0712-d2c5da.md: hkThreadMemory's blockAlloc popped the game thread's row of
    // 2048-byte blocks and its head was 0x1D: the block handed out before had its link overwritten after its free; the watch walked
    // only rows up to 640 bytes): d3d9.vrHavokHeapWatchLarge, the rows over 640 bytes walked too and the crash record's row table
    volatile LONG      g_hkWatchLarge = 1;
    volatile uintptr_t g_hkWatchTm = 0;   // the game thread's hkThreadMemory the watch walks (to compare with a crash's ecx)

    // 22/11: our NVSE calls: the one running now (depth > 0) and the last 16, each one
    volatile LONG g_ourScriptDepth  = 0;
    volatile DWORD g_ourScriptThread = 0;
    char          g_ourScriptNow[160] = { };
    struct ScriptCall { LONG frame; DWORD tick; char text[120]; };
    ScriptCall    g_scriptCalls[16] = { };
    volatile LONG g_scriptCallNext = 0;

    void putScripts() {
      char line[300];
      LONG depth = g_ourScriptDepth;

      if (depth > 0)
        std::snprintf(line, sizeof(line), "  INSIDE FNVVR's NVSE script call (depth %ld, thread %lu; crash thread %lu): %s\r\n", static_cast<long>(depth),
                      static_cast<unsigned long>(g_ourScriptThread), static_cast<unsigned long>(GetCurrentThreadId()), g_ourScriptNow);
      else
        std::snprintf(line, sizeof(line), "  not inside any FNVVR NVSE script call (a script of the game or of another mod, or none)\r\n");

      put(line);
      put("  FNVVR's last 16 NVSE script calls (oldest first; frame, ms ago):\r\n");
      LONG next = g_scriptCallNext;
      DWORD now = GetTickCount();

      for (LONG i = 0; i < 16; i++) {
        const ScriptCall& c = g_scriptCalls[(next + i) % 16];

        if (!c.text[0])
          continue;

        std::snprintf(line, sizeof(line), "    #%ld %lums %s\r\n", static_cast<long>(c.frame), static_cast<unsigned long>(now - c.tick), c.text);
        put(line);
      }
    }

    // 30/11 (a stack overflow in Havok's world operation queue while driving our car): the own car's last physics call (a ray, a SetPos),
    // one slot written before the call and marked done after it, so a crash says whether it came inside one of ours
    struct PhysicsNote { LONG frame; DWORD tick; DWORD thread; volatile LONG running; char text[200]; };
    PhysicsNote   g_physicsNote = { };
    volatile LONG g_physicsCalls = 0;

    // 11/12 (havokdiag; Havok heap crashes at 0x00DD80E5 three times in 6 minutes, fnv-re\logs-0812): our physics calls (vrCrashPhysicsBegin,
    // vrCrashHavokTouch) that ran while the game's Havok update section 0x011C3D84 (TES::LockHavokUpdateMT 0x00453860; AI thread 2 holds it
    // around bhkWorld::Update while Main::Swap draws, Main::OnIdle starting the AI threads before the swap and waiting after it) was held
    // by ANOTHER thread. Read only (the section's OwningThread), never entered: nothing changes in timing. d3d9.vrHavokOverlapLog (True)
    volatile LONG g_ovOn = 1, g_ovCalls = 0, g_ovHits = 0;

    void putPhysicsNote() {
      char line[340];
      const PhysicsNote& n = g_physicsNote;

      if (!n.text[0])
        return;

      std::snprintf(line, sizeof(line), "  the own car's last physics call (#%ld, frame %ld, %lums ago, thread %lu; crash thread %lu): %s: %s\r\n",
        static_cast<long>(g_physicsCalls), static_cast<long>(n.frame), static_cast<unsigned long>(GetTickCount() - n.tick),
        static_cast<unsigned long>(n.thread), static_cast<unsigned long>(GetCurrentThreadId()),
        n.running ? "STILL RUNNING (the crash came inside it)" : "finished", n.text);
      put(line);
      // 11/12 (havokdiag): how many of our physics calls met the game's Havok step on another thread
      std::snprintf(line, sizeof(line), "  FNVVR's physics calls made while the game's Havok step held its section (another thread; d3d9.vrHavokOverlapLog %s): %ld of %ld this session\r\n",
        g_ovOn ? "on" : "off", static_cast<long>(g_ovHits), static_cast<long>(g_ovCalls));
      put(line);
    }

    // 04/12 (crash 00:44:59 at 0x00DD80E5: Havok's heap found broken while XRE's Service Bot's ragdoll controller was destroyed by a cell
    // unload, flying the Vertibird; nothing told whether FNVVR had touched a Havok body or a ragdoll before): FNVVR's own touches of Havok
    // bodies, ragdolls and actors' physics (made / removed / moved / its motion changed / pushed), the last 32, each place and reference
    // once a second at most, written with every crash and hang
    struct HavokTouch { LONG frame; DWORD tick; DWORD thread; uint32_t formId; char text[100]; };
    HavokTouch    g_havokTouches[32] = { };
    volatile LONG g_havokTouchNext = 0;
    volatile LONG g_havokTouchCount = 0;

    void putHavokTouches() {
      char line[300];
      std::snprintf(line, sizeof(line), "  FNVVR's last touches of Havok bodies / ragdolls (%ld this session; oldest first; frame, ms ago, thread, the reference):\r\n",
        static_cast<long>(g_havokTouchCount));
      put(line);
      LONG next = g_havokTouchNext;
      DWORD now = GetTickCount();

      for (LONG i = 0; i < 32; i++) {
        const HavokTouch& t = g_havokTouches[(next + i) % 32];

        if (!t.text[0])
          continue;

        std::snprintf(line, sizeof(line), "    #%ld %lums thread %lu ref %08lX %s\r\n", static_cast<long>(t.frame), static_cast<unsigned long>(now - t.tick),
          static_cast<unsigned long>(t.thread), static_cast<unsigned long>(t.formId), t.text);
        put(line);
      }
    }

    void putTrace() {
      putPhysicsNote();
      putHavokTouches();
      putScripts();
      put("  the FNVVR's last actions (oldest first; frame, ms ago):\r\n");
      LONG next = g_traceNext;
      DWORD now = GetTickCount();
      char line[256];

      for (LONG i = 0; i < TraceCount; i++) {
        const TraceEntry& e = g_trace[(next + i) % TraceCount];

        if (!e.text[0])
          continue;

        std::snprintf(line, sizeof(line), "    #%ld %lums %s\r\n", static_cast<long>(e.frame), static_cast<unsigned long>(now - e.tick), e.text);
        put(line);
      }

      // 06/12 (crash 0x00DD80E5, fnv-re\crash-0612-9d80e5.md): the scene actions, the cell changes and the writes into projectiles
      put("  FNVVR's last scene actions (models, nodes; no scripts; oldest first; frame, ms ago):\r\n");
      next = g_objTraceNext;
      uint32_t shown = 0;

      for (LONG i = 0; i < 64; i++) {
        const TraceEntry& e = g_objTrace[(next + i) % 64];

        if (!e.text[0])
          continue;

        std::snprintf(line, sizeof(line), "    #%ld %lums %s\r\n", static_cast<long>(e.frame), static_cast<unsigned long>(now - e.tick), e.text);
        put(line);
        shown++;
      }

      if (!shown)
        put("    none this session\r\n");

      put("  the player's last cell changes (oldest first; frame, ms ago, the cell and its worldspace: pointer, form id):\r\n");
      next = g_cellChangeNext;
      shown = 0;

      for (LONG i = 0; i < 8; i++) {
        const CellChange& c = g_cellChanges[(next + i) % 8];

        if (!c.tick)
          continue;

        std::snprintf(line, sizeof(line), "    #%ld %lums cell %08lX (%08lX), worldspace %08lX (%08lX)\r\n", static_cast<long>(c.frame),
          static_cast<unsigned long>(now - c.tick), static_cast<unsigned long>(c.cell), static_cast<unsigned long>(c.cellId),
          static_cast<unsigned long>(c.world), static_cast<unsigned long>(c.worldId));
        put(line);
        shown++;
      }

      if (!shown)
        put("    none seen\r\n");

      // read without the lock (a crash may come inside it): a torn entry at worst
      put("  FNVVR's writes into game projectiles (the last 32 pointers; pointer, its id then, what, how many, first / last ms ago, its id NOW):\r\n");
      shown = 0;

      for (const ProjWrite& w : g_projWrites) {
        if (!w.p)
          continue;

        uint32_t idNow = 0;
        SIZE_T got = 0;
        const bool readOk = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(w.p + 0x0C), &idNow, 4, &got) && got == 4;
        std::snprintf(line, sizeof(line), "    %08lX id %08lX %s x%lu, first %lums last %lums ago; now %s%08lX%s\r\n", static_cast<unsigned long>(w.p),
          static_cast<unsigned long>(w.id), w.what ? w.what : "?", static_cast<unsigned long>(w.count), static_cast<unsigned long>(now - w.first),
          static_cast<unsigned long>(now - w.last), readOk ? "id " : "NOT READABLE ", static_cast<unsigned long>(idNow),
          readOk && idNow != w.id ? " - ANOTHER OBJECT THERE NOW" : "");
        put(line);
        shown++;
      }

      if (!shown)
        put("    none this session\r\n");
    }

    // 27/10: the process's address space now: in use (committed and reserved), free, its largest free block (MB)
    void putMemory(void (*out)(const char*)) {
      uintptr_t used = 0, freeBytes = 0, largest = 0;
      MEMORY_BASIC_INFORMATION mbi;

      for (uintptr_t at = 0x10000; at < 0xFFFF0000u; ) {
        if (!VirtualQuery(reinterpret_cast<const void*>(at), &mbi, sizeof(mbi)) || !mbi.RegionSize)
          break;

        if (mbi.State == MEM_FREE) {
          freeBytes += mbi.RegionSize;
          largest = mbi.RegionSize > largest ? mbi.RegionSize : largest;
        } else {
          used += mbi.RegionSize;
        }

        uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;

        if (next <= at)
          break;

        at = next;
      }

      char line[160];
      std::snprintf(line, sizeof(line), "  memory: %lu MB in use, %lu MB free (largest block %lu MB); thread %lu\r\n",
        static_cast<unsigned long>(used >> 20), static_cast<unsigned long>(freeBytes >> 20),
        static_cast<unsigned long>(largest >> 20), static_cast<unsigned long>(GetCurrentThreadId()));
      out(line);
    }

    // "module+offset" of an address in a loaded module's image, false otherwise
    bool where(uintptr_t address, char* out, size_t size) {
      HMODULE module = nullptr;

      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(address), &module) || !module)
        return false;

      char path[MAX_PATH] = { };
      GetModuleFileNameA(module, path, MAX_PATH);
      const char* name = std::strrchr(path, '\\');
      name = name ? name + 1 : path;
      std::snprintf(out, size, "%s+0x%lX (0x%08lX)", name, static_cast<unsigned long>(address - reinterpret_cast<uintptr_t>(module)),
        static_cast<unsigned long>(address));
      return true;
    }

    // A code address: in a module, in memory that executes
    bool isCode(uintptr_t address) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) || info.State != MEM_COMMIT
       || info.Type != MEM_IMAGE)
        return false;

      return info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
    }

    LONG g_logged = 0;

    // 02/12 (crash 11:32 at FalloutNV+0x1E0F27 in ScriptRunner::Run, the player's 12 ga coin shot ammunition's item script: the
    // script locals' effect data (+0x10) read non-null and written at 0x5E0F16, read again at 0x5E0F21 as NULL on the same
    // thread with nothing between = ANOTHER thread changed those locals at that moment, which one not known): the other
    // threads as the crash came, copied first thing in the crash block (each held a moment, as the hang watch does), written
    // at the block's end with the values they hold that the crash's registers (or the script run's objects) hold too
    struct OtherThread {
      DWORD    id;
      uint32_t regs[9];   // eax ebx ecx edx esi edi ebp esp eip
      uint32_t words;
      uint32_t stack[0x400];
    };

    constexpr uint32_t OtherThreadSlots = 64;
    OtherThread        g_others[OtherThreadSlots];
    uint32_t           g_otherCount = 0;
    volatile LONG      g_otherDumps = 0;

    void captureOtherThreads() {
      g_otherCount = 0;
#ifdef _M_IX86
      if (InterlockedIncrement(&g_otherDumps) > 2)
        return;

      HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);

      if (snapshot == INVALID_HANDLE_VALUE)
        return;

      THREADENTRY32 entry = { };
      entry.dwSize = sizeof(entry);
      DWORD self = GetCurrentThreadId();
      DWORD process = GetCurrentProcessId();

      for (BOOL more = Thread32First(snapshot, &entry); more && g_otherCount < OtherThreadSlots; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self)
          continue;

        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID);

        if (!thread)
          continue;

        OtherThread& o = g_others[g_otherCount];
        o.id = entry.th32ThreadID;
        o.words = 0;
        CONTEXT ctx = { };
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        bool got = false;

        if (SuspendThread(thread) != DWORD(-1)) {
          if (GetThreadContext(thread, &ctx)) {
            got = true;
            MEMORY_BASIC_INFORMATION region = { };

            if (VirtualQuery(reinterpret_cast<LPCVOID>(ctx.Esp), &region, sizeof(region)) && region.State == MEM_COMMIT
             && !(region.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
              uintptr_t end = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;

              for (uintptr_t p = ctx.Esp; p + 4 <= end && o.words < 0x400; p += 4)
                o.stack[o.words++] = *reinterpret_cast<const uint32_t*>(p);
            }
          }

          ResumeThread(thread);
        }

        CloseHandle(thread);

        if (!got)
          continue;

        o.regs[0] = ctx.Eax; o.regs[1] = ctx.Ebx; o.regs[2] = ctx.Ecx; o.regs[3] = ctx.Edx; o.regs[4] = ctx.Esi;
        o.regs[5] = ctx.Edi; o.regs[6] = ctx.Ebp; o.regs[7] = ctx.Esp; o.regs[8] = ctx.Eip;
        g_otherCount++;
      }

      CloseHandle(snapshot);
#endif
    }

    // keys: the values to look for in the other threads (the crash's registers, the script run's objects), named
    void putOtherThreads(const uintptr_t* keys, const char* const* keyNames, uint32_t keyCount) {
      if (!g_otherCount)
        return;

      char line[320];
      char at[256];
      static const char* regNames[] = { "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp" };
      std::snprintf(line, sizeof(line), "  the other threads as the crash came (%lu; where each was, its registers, the crash's values it holds, the calls on its stack):\r\n",
        static_cast<unsigned long>(g_otherCount));
      put(line);

      for (uint32_t t = 0; t < g_otherCount; t++) {
        const OtherThread& o = g_others[t];

        if (!where(o.regs[8], at, sizeof(at)))
          std::snprintf(at, sizeof(at), "0x%08lX", static_cast<unsigned long>(o.regs[8]));

        std::snprintf(line, sizeof(line), "  -- thread %lu at %s; eax %08lX ebx %08lX ecx %08lX edx %08lX esi %08lX edi %08lX ebp %08lX esp %08lX\r\n",
          static_cast<unsigned long>(o.id), at, static_cast<unsigned long>(o.regs[0]), static_cast<unsigned long>(o.regs[1]),
          static_cast<unsigned long>(o.regs[2]), static_cast<unsigned long>(o.regs[3]), static_cast<unsigned long>(o.regs[4]),
          static_cast<unsigned long>(o.regs[5]), static_cast<unsigned long>(o.regs[6]), static_cast<unsigned long>(o.regs[7]));
        put(line);

        // the crash's values it holds (in a register or on its stack)
        uint32_t matches = 0;

        for (uint32_t k = 0; k < keyCount && matches < 8; k++) {
          if (keys[k] < 0x10000)
            continue;

          for (uint32_t r = 0; r < 7 && matches < 8; r++) {
            if (o.regs[r] != keys[k])
              continue;

            std::snprintf(line, sizeof(line), "    HOLDS %08lX (the crash's %s) in its %s\r\n", static_cast<unsigned long>(keys[k]), keyNames[k], regNames[r]);
            put(line);
            matches++;
          }

          for (uint32_t i = 0; i < o.words && matches < 8; i++) {
            if (o.stack[i] != keys[k])
              continue;

            std::snprintf(line, sizeof(line), "    HOLDS %08lX (the crash's %s) at its [esp+0x%04lX]\r\n", static_cast<unsigned long>(keys[k]), keyNames[k],
              static_cast<unsigned long>(i * 4));
            put(line);
            matches++;
          }
        }

        for (uint32_t i = 0, found = 0; i < o.words && found < 10; i++) {
          if (!isCode(o.stack[i]) || !where(o.stack[i], at, sizeof(at)))
            continue;

          std::snprintf(line, sizeof(line), "    [esp+0x%04lX] %s\r\n", static_cast<unsigned long>(i * 4), at);
          put(line);
          found++;
        }
      }
    }

    // 02/12 (the second crash, 12:29 at 0x005E0F16, ScriptRunner::Run of the player's 20 ga pulse slug item script: the
    // runner's locals (+8) changed under the run, 0E2D98AC -> 0E240064, on the same thread with no call between = another
    // thread used the SAME runner). The game shares one runner through ScriptRunManager (0x011CAED0: +0 the shared runner,
    // +4 the one in use; the counter 0x011CAEDC). Run (0x005E2590) takes it only when its InterlockedIncrement of the counter
    // gives 1 (else a runner of its own); InitActionList (0x005E2730) takes it when the shared runner's script (+0x14) is
    // NULL, a test then a set that are not one step, and no counter. Script::InitActionList (0x005AC190, its call at
    // 0x005AC1CF) is called by TES::AttachModel, TESObjectCELL::AttachModels, TESObjectREFR::UpdateReference3D, ... (the
    // 3D of references and cells, which may be attached off the game's thread); the 27/10 crashes at 0x005E11DC were
    // InitActionList on a thread other than the game's. Not proven for this crash (the other thread had finished when the
    // crash block was written): each call of ScriptRunManager::InitActionList (both its call sites) recorded here - the
    // thread, the script, owner, locals, the shared runner then, its calls, in progress or done - and written with a crash
    struct InitCall {
      volatile LONG busy;
      DWORD         thread;
      int64_t       start, end;
      uint32_t      script, owner, locals, sharedRunner, sharedScript;
      uint32_t      chain[6];
    };

    constexpr uint32_t  InitCallSlots = 128;
    InitCall            g_initCalls[InitCallSlots];
    volatile LONG       g_initCallNext = 0;
    constexpr uintptr_t ScriptRunManagerAddress = 0x011CAED0;
    constexpr uintptr_t ScriptRunCounter        = 0x011CAEDC;
    constexpr uintptr_t InitActionListFunction  = 0x005E2730;
    constexpr uintptr_t InitActionListSites[2]  = { 0x005AC1CF, 0x005AA05A };
    uintptr_t           g_initActionListReached[2] = { InitActionListFunction, InitActionListFunction };
    using InitActionListFn = bool (__fastcall*)(void* manager, void* unused, void* script, void* owner, void* locals);

    // 04/12 (user: the crash 04/12 01:12:15 at 0x005E0F16 PROVED the race): thread 22548, NOT the game's, the game's own
    // background task thread (BSTaskThread_ThreadProc 0x00C42DA0 -> BSTaskManagerThread::ThreadUpdate 0x00C410B0), loading an
    // exterior cell: TESWorldSpace::LoadCell (0x00585B30) -> CellLoading::Cell::InitItem (0x00542D40) -> BGSSaveLoadGame::LoadForm
    // (0x008495D0, the save's changes of a reference) -> ExtraDataList::LoadGame (0x00428150) -> ScriptLocals::LoadGame (0x005A9F20,
    // its call 0x005AA05A) -> ScriptRunManager::InitActionList (0x005E2730), for the harvestable plants New Vegas Drivables.esm
    // (index 0x0C) placed (refs 0C09xxxx; BarrelCactusScript 0010AB6C, PricklyPearCactusScript 0010AB6E, HoneyMesquiteScript
    // 001093CC, BananaYuccaScript 001093CD, CoyoteTobaccoScript 000FB0EF), wrote its locals 0F346A64 into the SHARED runner's +8
    // while the game's thread was inside ScriptRunner::Run on it (Dragon's Breath 05000ABC; the run counter 1) -> its +8->+0x10
    // read NULL -> the crash. Disasm (FalloutNV.mem): Run (0x005E2590) takes the shared runner only when InterlockedIncrement of
    // 0x011CAEDC gives 1 (0x005E25BC..0x005E25CC), else 0x005E266D: its own runner; InitActionList only tests the shared runner's
    // +0x14 (0x005E2850) with no counter; the shared runner (0x011CAED0 +0) is reached by nothing else (0x011CAED0 read only by
    // ScriptRunManager::Instance 0x005E2513/0x005E2531 and its atexit; Instance's 6 callers call only Run (4) and InitActionList (2:
    // 0x005AA05A, 0x005AC1CF, both hooked here)). THE GUARD: InitActionList takes the counter as Run does: 1 -> the game's
    // InitActionList (the shared runner, now held: a Run meanwhile gets 2 and its own runner); more -> a runner of its own, made
    // exactly as the game's own InitActionList does when the shared one is busy (0x005E27B7..0x005E2821: 0x00401000(0xA4) the game's
    // heap, the ctor 0x005E0C60, ScriptRunner::InitActionList 0x005E1160 (thiscall, 3 args), 0x00401030 frees it; the runner holds
    // nothing more to free: the game frees it with no destructor) - the path the game already took on that thread whenever the
    // shared runner was busy (the 82.5 ms-ago calls of the crash). Then the counter given back (InterlockedDecrement, as 0x005E270F)
    constexpr uintptr_t ScriptRunnerSize       = 0xA4;
    constexpr uintptr_t GameAllocFunction      = 0x00401000;
    constexpr uintptr_t GameFreeFunction       = 0x00401030;
    constexpr uintptr_t ScriptRunnerCtor       = 0x005E0C60;
    constexpr uintptr_t ScriptRunnerInitAction = 0x005E1160;
    using GameAllocFn      = void* (__cdecl*)(uint32_t size);
    using GameFreeFn       = void (__cdecl*)(void* memory);
    using RunnerCtorFn     = void* (__fastcall*)(void* runner, void* unused);
    using RunnerInitFn     = bool (__fastcall*)(void* runner, void* unused, void* script, void* owner, void* locals);

    volatile LONG  g_runnerGuardOn       = 1;   // d3d9.vrScriptRunnerGuard (read in vr_system.cpp)
    volatile LONG  g_runnerGuardPlaced   = 0;   // both call sites redirected
    // 04/12 b: the state line once both the key was read and the hooks were placed (the key comes first: see vrScriptRunnerGuardConfigure)
    volatile LONG  g_runnerGuardConfigured = 0;
    volatile LONG  g_runnerGuardTried      = 0;
    volatile LONG  g_runnerGuardLogged     = 0;

    void logScriptRunnerGuardState() {
      if (!g_runnerGuardConfigured || !g_runnerGuardTried || InterlockedExchange(&g_runnerGuardLogged, 1))
        return;

      if (!g_runnerGuardOn)
        Logger::info("VR: Script runner guard off (d3d9.vrScriptRunnerGuard False): ScriptRunManager::InitActionList takes the shared runner as the game does");
      else if (!g_runnerGuardPlaced)
        Logger::warn("VR: Script runner guard NOT installed: the InitActionList call sites 0x5aa05a / 0x5ac1cf are not both ours (see 'VR: Crash log: the game's ScriptRunManager::InitActionList')");
      else
        Logger::info("VR: Script runner guard installed (d3d9.vrScriptRunnerGuard True): ScriptRunManager::InitActionList (calls 0x5aa05a, 0x5ac1cf) takes the "
          "run counter 0x11caedc as Run does; the shared runner only when it gives 1, else a runner of its own (as the game makes one when the shared "
          "one is busy) - the background cell loader's InitActionList can no longer change a running script's runner (the crash at 0x5e0f16)");
    }

    volatile DWORD g_gameThreadId       = 0;   // set by the first vrHangWatchFrame
    volatile LONG  g_guardShared         = 0;   // this window: on the shared runner (the counter gave 1)
    volatile LONG  g_guardDivertedOff    = 0;   // this window: a runner of its own, NOT the game's thread
    volatile LONG  g_guardDivertedGame   = 0;   // this window: a runner of its own, the game's thread (inside a Run: as the game did)
    volatile LONG  g_guardDivertedTotal  = 0;
    volatile LONG  g_guardWindowStart    = 0;   // GetTickCount of the window's start (0 = none yet)

    bool initActionListOwnRunner(void* script, void* owner, void* locals) {
      void* runner = reinterpret_cast<GameAllocFn>(GameAllocFunction)(ScriptRunnerSize);

      if (!runner)
        return true;

      reinterpret_cast<RunnerCtorFn>(ScriptRunnerCtor)(runner, nullptr);
      reinterpret_cast<RunnerInitFn>(ScriptRunnerInitAction)(runner, nullptr, script, owner, locals);
      reinterpret_cast<GameFreeFn>(GameFreeFunction)(runner);
      return true;   // the game's InitActionList always gives true (0x005E2839)
    }

    void scriptRunnerGuardWindow() {
      DWORD now   = GetTickCount();
      LONG  start = g_guardWindowStart;

      if (!start) {
        InterlockedCompareExchange(&g_guardWindowStart, LONG(now | 1), 0);
        return;
      }

      if (now - DWORD(start) < 60000 || InterlockedCompareExchange(&g_guardWindowStart, LONG(now | 1), start) != start)
        return;

      LONG shared = InterlockedExchange(&g_guardShared, 0);
      LONG off    = InterlockedExchange(&g_guardDivertedOff, 0);
      LONG game   = InterlockedExchange(&g_guardDivertedGame, 0);

      if (off || game)
        Logger::info(str::format("VR: Script runner guard over 60 s: ", off, " InitActionList call(s) off the game's thread given a runner of their own "
          "(the shared one held by a run; ", game, " on the game's thread inside a run, as the game did), ", shared, " on the shared runner; ",
          g_guardDivertedTotal, " diverted in the session (d3d9.vrScriptRunnerGuard)"));
    }

    template<uint32_t I>
    __attribute__((noinline, optimize("no-omit-frame-pointer")))
    bool __fastcall initActionListRecorded(void* manager, void* unused, void* script, void* owner, void* locals) {
      LONG at = (InterlockedIncrement(&g_initCallNext) - 1) % LONG(InitCallSlots);
      InitCall& e = g_initCalls[at < 0 ? at + LONG(InitCallSlots) : at];
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      e.busy   = 1;
      e.thread = GetCurrentThreadId();
      e.start  = now.QuadPart;
      e.end    = 0;
      e.script = uint32_t(reinterpret_cast<uintptr_t>(script));
      e.owner  = uint32_t(reinterpret_cast<uintptr_t>(owner));
      e.locals = uint32_t(reinterpret_cast<uintptr_t>(locals));
      uintptr_t shared = *reinterpret_cast<const volatile uintptr_t*>(ScriptRunManagerAddress);
      e.sharedRunner = uint32_t(shared);
      e.sharedScript = shared ? *reinterpret_cast<const volatile uint32_t*>(shared + 0x14) : 0;
      void* frames[6] = { };
      USHORT got = RtlCaptureStackBackTrace(1, 6, frames, nullptr);

      for (uint32_t i = 0; i < 6; i++)
        e.chain[i] = i < got ? uint32_t(reinterpret_cast<uintptr_t>(frames[i])) : 0;

      bool result;

      // 04/12: the guard (see g_runnerGuardOn): the counter taken as Run takes it
      if (g_runnerGuardOn && g_runnerGuardPlaced) {
        if (InterlockedIncrement(reinterpret_cast<volatile LONG*>(ScriptRunCounter)) == 1) {
          result = reinterpret_cast<InitActionListFn>(g_initActionListReached[I])(manager, nullptr, script, owner, locals);
          InterlockedIncrement(&g_guardShared);
        } else {
          result = initActionListOwnRunner(script, owner, locals);
          InterlockedIncrement(GetCurrentThreadId() == g_gameThreadId ? &g_guardDivertedGame : &g_guardDivertedOff);
          InterlockedIncrement(&g_guardDivertedTotal);
        }

        InterlockedDecrement(reinterpret_cast<volatile LONG*>(ScriptRunCounter));
        scriptRunnerGuardWindow();
      } else {
        result = reinterpret_cast<InitActionListFn>(g_initActionListReached[I])(manager, nullptr, script, owner, locals);
      }

      QueryPerformanceCounter(&now);
      e.end  = now.QuadPart;
      e.busy = 0;
      return result;
    }

    void placeInitActionListRecord() {
      const void* hooks[2] = { reinterpret_cast<const void*>(&initActionListRecorded<0>), reinterpret_cast<const void*>(&initActionListRecorded<1>) };
      std::string text;
      uint32_t placedCount = 0;

      for (uint32_t i = 0; i < 2; i++) {
        uintptr_t target = 0;

        if (!VrGameMemory::callTarget(InitActionListSites[i], &target) || !target) {
          text += str::format(" 0x", std::hex, InitActionListSites[i], std::dec, " not a call;");
          continue;
        }

        g_initActionListReached[i] = target;
        bool placed = VrGameMemory::redirectCall(InitActionListSites[i], target, hooks[i]);
        placedCount += placed ? 1 : 0;
        text += str::format(" 0x", std::hex, InitActionListSites[i], " -> 0x", target, std::dec, placed ? "" : " NOT redirected",
          target != InitActionListFunction ? " (chained: another plugin's)" : "", ";");
      }

      Logger::info(std::string("VR: Crash log: the game's ScriptRunManager::InitActionList calls recorded (the shared script runner; a crash shows who used it):") + text);

      // 04/12: the guard only with both call sites ours (a call not through them would still take the shared runner unguarded)
      g_runnerGuardPlaced = placedCount == 2 ? 1 : 0;
      InterlockedExchange(&g_runnerGuardTried, 1);
      logScriptRunnerGuardState();
    }

    // 26/10: the hang watch: the game's thread and its frames
    // 03/12 j (the 1c8d hang: 'frames STOPPED 9 s' in the log, then Windows' 'not responding' and the process killed by the user before
    // 10 s: no record): the first record at 4 s
    constexpr DWORD HangFirstMs  = 4000;
    constexpr DWORD HangSecondMs = 30000;
    volatile LONG g_frames    = 0;

    // 05/12 (perf-0512 round 2b): FNVVR's own Havok bodies (vrCrashHavokBody), printed in a crash record inside Havok
    struct OwnHavokBody {
      volatile uintptr_t body   = 0;
      volatile uint32_t  formId = 0;
      volatile LONG      frame  = 0;
      volatile DWORD     tick   = 0;
      const char*        what   = nullptr;
    };

    OwnHavokBody g_ownHavok[16];

    // 05/12 (perf-0512 round 2c): the last 64 Havok bodies FNVVR changed or took out (vrCrashHavokBodyEvent)
    struct HavokBodyEvent {
      uintptr_t   body   = 0;
      uint32_t    formId = 0;
      LONG        frame  = 0;
      DWORD       tick   = 0;
      const char* what   = nullptr;
    };

    HavokBodyEvent g_havokEvents[64];
    volatile LONG  g_havokEventNext = 0;
    HANDLE        g_gameThread = nullptr;
    uintptr_t     g_stackBase  = 0;
    bool          g_watching   = false;
    uint32_t      g_hangStack[0x1000];

    void open() {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      char path[MAX_PATH] = { };
      const char* slash = std::strrchr(exe, '\\');
      std::snprintf(path, sizeof(path), "%.*sfnvvr_crash.log", slash ? int(slash - exe + 1) : 0, exe);
      g_file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    // Where the game's thread is: copied while it is held, written once it goes on
    void writeHang(DWORD stuckMs) {
#ifdef _M_IX86
      CONTEXT c = { };
      c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
      uint32_t count = 0;

      if (SuspendThread(g_gameThread) == DWORD(-1))
        return;

      bool got = GetThreadContext(g_gameThread, &c);

      if (got) {
        for (uintptr_t p = c.Esp; p + 4 <= g_stackBase && count < 0x1000; p += 4)
          g_hangStack[count++] = *reinterpret_cast<const uint32_t*>(p);
      }

      ResumeThread(g_gameThread);

      if (!got)
        return;

      open();

      if (g_file == INVALID_HANDLE_VALUE)
        return;

      char line[512];
      char at[256] = "?";
      SYSTEMTIME now;
      GetLocalTime(&now);
      where(c.Eip, at, sizeof(at));
      std::snprintf(line, sizeof(line), "\r\n==== %04u-%02u-%02u %02u:%02u:%02u hang: no frame for %lu s, the game's thread at %s\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, static_cast<unsigned long>(stuckMs / 1000), at);
      put(line);
      putMemory(&put);
      putTrace();
      std::snprintf(line, sizeof(line), "  eax %08lX ebx %08lX ecx %08lX edx %08lX esi %08lX edi %08lX ebp %08lX esp %08lX eip %08lX\r\n",
        c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp, c.Esp, c.Eip);
      put(line);

      for (uint32_t i = 0, found = 0; i < count && found < 48; i++) {
        if (!isCode(g_hangStack[i]) || !where(g_hangStack[i], at, sizeof(at)))
          continue;

        std::snprintf(line, sizeof(line), "  [esp+0x%04lX] %s\r\n", static_cast<unsigned long>(i * 4), at);
        put(line);
        found++;
      }

      // 06/11 (a freeze at 23:43: the game's thread in EnterCriticalSection, its owner not seen): the critical sections its
      // stack points at, held by another thread (RTL_CRITICAL_SECTION: LockCount +4, RecursionCount +8, OwningThread +C)
      for (uint32_t i = 0, shown = 0; i < count && i < 96 && shown < 6; i++) {
        uintptr_t p = g_hangStack[i];

        // 23/11 (stack words taken for pointers): asked of the system now, aligned (as impactKind's crash fix)
        if (p < 0x10000 || (p & 3) || !VrGameMemory::readableNow(p, 24))
          continue;

        const uint32_t* cs = reinterpret_cast<const uint32_t*>(p);
        DWORD game = GetThreadId(g_gameThread);

        if (cs[3] > 4 && cs[3] < 0x100000 && cs[3] != game && cs[2] >= 1 && cs[2] < 64 && int32_t(cs[1]) < -1 && !(cs[3] & 3)) {
          std::snprintf(line, sizeof(line), "  critical section %08lX on its stack: held by thread %lu, recursion %lu, lock count %ld\r\n",
            static_cast<unsigned long>(p), static_cast<unsigned long>(cs[3]), static_cast<unsigned long>(cs[2]), static_cast<long>(int32_t(cs[1])));
          put(line);
          shown++;
        }
      }

      // 06/11 (a freeze at 23:08: the game's thread waiting for its AI task threads, 0x008C74A2, the one stuck not seen): the
      // other threads too, a few times a session, not when the game only waits for its window's focus (0x0086B636). Each one
      // copied while held, written once it goes on
      {
        static LONG dumps = 0;
        bool focus = false;

        for (uint32_t i = 0; i < count && i < 128; i++)
          focus |= g_hangStack[i] == 0x0086B636;

        HANDLE snapshot = !focus && InterlockedIncrement(&dumps) <= 3
          ? CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0) : INVALID_HANDLE_VALUE;

        if (snapshot != INVALID_HANDLE_VALUE) {
          static uint32_t stack[0x800];
          THREADENTRY32 entry = { };
          entry.dwSize = sizeof(entry);
          DWORD self = GetCurrentThreadId();
          DWORD game = GetThreadId(g_gameThread);

          for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
            if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == self || entry.th32ThreadID == game)
              continue;

            HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID);

            if (!thread)
              continue;

            CONTEXT other = { };
            other.ContextFlags = CONTEXT_CONTROL;
            uint32_t words = 0;

            if (SuspendThread(thread) != DWORD(-1)) {
              MEMORY_BASIC_INFORMATION region = { };

              if (GetThreadContext(thread, &other)
               && VirtualQuery(reinterpret_cast<LPCVOID>(other.Esp), &region, sizeof(region)) && region.State == MEM_COMMIT) {
                uintptr_t end = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;

                for (uintptr_t p = other.Esp; p + 4 <= end && words < 0x800; p += 4)
                  stack[words++] = *reinterpret_cast<const uint32_t*>(p);
              }

              ResumeThread(thread);
            }

            CloseHandle(thread);

            if (!words)
              continue;

            where(other.Eip, at, sizeof(at));
            std::snprintf(line, sizeof(line), "  -- thread %lu at %s\r\n", static_cast<unsigned long>(entry.th32ThreadID), at);
            put(line);

            for (uint32_t i = 0, found = 0; i < words && found < 12; i++) {
              if (!isCode(stack[i]) || !where(stack[i], at, sizeof(at)))
                continue;

              std::snprintf(line, sizeof(line), "    [esp+0x%04lX] %s\r\n", static_cast<unsigned long>(i * 4), at);
              put(line);
              found++;
            }
          }

          CloseHandle(snapshot);
        }
      }

      FlushFileBuffers(g_file);
      CloseHandle(g_file);
      g_file = INVALID_HANDLE_VALUE;
#else
      (void)stuckMs;
#endif
    }

    // 12/11 (the game stays alive after the window closes, holding the VR session: its shutdown waits with no limit for the
    // audio thread to stop, WinMain +0x46B7D1 -> StopAudioThread, while that thread loops in Sleep(1)): the quit flag
    // (OSGlobals at 0x011DEA0C, its byte +1, as New Vegas Co-op reads it) read with the memory asked of the system, not SEH
    constexpr uintptr_t OsGlobalsAddress = 0x011DEA0C;
    // 12/11 (user: the headset stayed frozen on its last frame the 10 s the process hung closing): the VR session ends once the
    // quit flag is set and no frame came for 1.5 s (a worker thread: the shutdown must not hold the watchdog), the process ends
    // at 3 s (was 10)
    constexpr DWORD     ExitEndSessionMs = 1500;
    constexpr DWORD     ExitHangMs       = 3000;

    bool gameQuitting() {
      if (!VrGameMemory::readableNow(OsGlobalsAddress, sizeof(uintptr_t)))
        return false;

      uintptr_t os = *reinterpret_cast<const uintptr_t*>(OsGlobalsAddress);
      return os && VrGameMemory::readableNow(os, 2) && *reinterpret_cast<const uint8_t*>(os + 1) != 0;
    }

    // 12/11: the VR session ended from its own thread (the runtime's shutdown may wait a moment); defined in vr_system.cpp
    DWORD WINAPI endSessionThread(void*) {
      vrSystemEndForExit("flag");
      return 0;
    }

    DWORD WINAPI watchHangs(void*) {
      LONG seen = g_frames;
      DWORD since = GetTickCount();
      uint32_t reported = 0;
      bool sessionEnding = false;

      for (;;) {
        // 12/11: a quarter second (was 1 s): the quit is answered within 1.5 s and 3 s of no frames
        Sleep(250);
        LONG frames = g_frames;

        if (frames != seen) {
          seen     = frames;
          since    = GetTickCount();
          reported = 0;
          continue;
        }

        DWORD stuck = GetTickCount() - since;

        if ((reported == 0 && stuck >= HangFirstMs) || (reported == 1 && stuck >= HangSecondMs)) {
          reported++;
          writeHang(stuck);
        }

        // 12/11: the quit flag set and no frame for 1.5 s: the main thread is stuck in its shutdown (the audio stop's wait) and
        // draws no more: the VR session ends here, on a thread of its own, so the headset leaves the last frame at once
        if (stuck >= ExitEndSessionMs && !sessionEnding && gameQuitting()) {
          sessionEnding = true;
          Logger::info(str::format("VR: Exit: no frames for ", stuck, " ms with the quit flag set - ending the VR session from the watchdog"));

          if (HANDLE thread = CreateThread(nullptr, 0, &endSessionThread, nullptr, 0, nullptr))
            CloseHandle(thread);
        }

        // The game's quit flag set and no frame for 3 s: the shutdown is hung (NVCoop's guard waits 12 s): the process ends
        if (stuck >= ExitHangMs && gameQuitting()) {
          // (where the main thread waits, once, for the next time)
          if (reported == 0) {
            reported++;
            writeHang(stuck);
          }

          Logger::warn(str::format("VR: Exit: no frames ", stuck / 1000, " s after quit - ending the process"));
          TerminateProcess(GetCurrentProcess(), 0);
        }
      }
    }

    void write(EXCEPTION_POINTERS* info, const char* kind);

    volatile LONG g_jipSurvived = 0;

    // First, before anyone handles it (others may replace the unhandled filter later): an access violation or a
    // bad instruction, the first few of a session
    constexpr uintptr_t FaceGenReads[3] = { 0x0065B2B2, 0x0065B2D6, 0x0065B2FD };
    constexpr uintptr_t FaceGenLoopOut  = 0x0065B32A;

    bool faceGenRead(uintptr_t at) {
      return at == FaceGenReads[0] || at == FaceGenReads[1] || at == FaceGenReads[2];
    }

    void nameFaceGenFile(uintptr_t ebp);

    LONG WINAPI first(EXCEPTION_POINTERS* info) {
      DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;

      // 04/11 (crashes 28/10, 02/11, 04/11 at jip_nvse.dll+0x57400, on the AI's thread): JIP LN's BaseExtraList::GetByType
      // walking a weapon's extra list gone bad under it (GetEntryDataModFlagsHook, a float where a node was): answered
      // "not found", through its own way out (the list's lock let go there), the game goes on. Only with its code as known
      if (code == EXCEPTION_ACCESS_VIOLATION && info->ContextRecord) {
        static const uintptr_t jip = reinterpret_cast<uintptr_t>(GetModuleHandleA("jip_nvse.dll"));
        static constexpr uint8_t Compare[] = { 0x38, 0x50, 0x04 };   // cmp [eax+4], dl
        static constexpr uint8_t Next[]    = { 0x8B, 0x40, 0x08 };   // mov eax, [eax+8]
        static constexpr uint8_t WayOut[]  = { 0xBA, 0x20, 0x39, 0x1C, 0x01 };   // mov edx, the lock
        uintptr_t at = info->ContextRecord->Eip;

        if (jip && (at == jip + 0x57400 || at == jip + 0x57405)
         && !std::memcmp(reinterpret_cast<const void*>(jip + 0x57400), Compare, sizeof(Compare))
         && !std::memcmp(reinterpret_cast<const void*>(jip + 0x57405), Next, sizeof(Next))
         && !std::memcmp(reinterpret_cast<const void*>(jip + 0x5740C), WayOut, sizeof(WayOut))) {
          info->ContextRecord->Eax = 0;
          info->ContextRecord->Eip = DWORD(jip + 0x5740C);

          if (InterlockedIncrement(&g_jipSurvived) <= 3)
            write(info, "JIP LN's extra list gone bad: answered not found, the game goes on");

          return EXCEPTION_CONTINUE_EXECUTION;
        }
      }

      // 06/11 (crash 22:45 at FalloutNV.exe+0x6ECF50, on the audio thread, with bEnableEnviroEffectsOnPC on): a sound marked
      // for the room's reverb, with no DirectSound buffer, given its effect (m_pBuffer8->SetFX, on no object): the effect and
      // its parameters left out, on to the function's end. The call's three arguments so far taken back off the stack
      if (code == EXCEPTION_ACCESS_VIOLATION && info->ContextRecord && info->ContextRecord->Eip == 0x00AECF50
       && info->ContextRecord->Edx == 0
       && !std::memcmp(reinterpret_cast<const void*>(0x00AECF50), "\x8B\x12\x51\x8B\x42\x54", 6)
       && !std::memcmp(reinterpret_cast<const void*>(0x00AED059), "\x8B\x8D\x48\xFF\xFF\xFF\xE8", 7)) {
        static LONG survived = 0;
        info->ContextRecord->Esp += 12;
        info->ContextRecord->Eip = 0x00AED059;

        if (InterlockedIncrement(&survived) <= 3)
          write(info, "a sound without a buffer given the room's reverb: left out, the game goes on");

        return EXCEPTION_CONTINUE_EXECUTION;
      }

      // 06/11: past the end of a morph's vertices (see faceGenRead), off the end of what is mapped: the rest of the loop left
      // out, that head part as far as it went
      if (code == EXCEPTION_ACCESS_VIOLATION && info->ContextRecord && faceGenRead(info->ContextRecord->Eip)
       && !std::memcmp(reinterpret_cast<const void*>(FaceGenReads[0]), "\x0F\xBF\x00", 3)
       && !std::memcmp(reinterpret_cast<const void*>(FaceGenLoopOut), "\xE9", 1)) {
        static LONG survived = 0;
        nameFaceGenFile(info->ContextRecord->Ebp);
        info->ContextRecord->Eip = DWORD(FaceGenLoopOut);

        if (InterlockedIncrement(&survived) <= 3)
          write(info, "a head part's morphs read past their end: that loop left, the game goes on");

        return EXCEPTION_CONTINUE_EXECUTION;
      }

      // 05/11 (crash at jip_nvse.dll+0x1BA28 with UsedLunch's 3D Wounds, which asks on every hit): JIP LN's GetHitNode reads
      // the projectile of the actor's last hit, gone by then: answered "NULL", its default (ebx), by its own way out (pop
      // esi). The wound of that shot is skipped, as the mod does for a "NULL"
      if (code == EXCEPTION_ACCESS_VIOLATION && info->ContextRecord) {
        static const uintptr_t jip = reinterpret_cast<uintptr_t>(GetModuleHandleA("jip_nvse.dll"));
        static constexpr uint8_t ReadTable[] = { 0x8B, 0x06, 0x81, 0xB8, 0x24, 0x02, 0x00, 0x00 };   // mov eax, [esi]; cmp [eax+0x224]
        static constexpr uint8_t WayOut[]    = { 0x5E, 0x53 };                                       // pop esi; push ebx
        uintptr_t at = info->ContextRecord->Eip;

        if (jip && at >= jip + 0x1BA26 && at <= jip + 0x1BA5F
         && !std::memcmp(reinterpret_cast<const void*>(jip + 0x1BA26), ReadTable, sizeof(ReadTable))
         && !std::memcmp(reinterpret_cast<const void*>(jip + 0x1BA70), WayOut, sizeof(WayOut))) {
          info->ContextRecord->Eip = DWORD(jip + 0x1BA70);

          if (InterlockedIncrement(&g_jipSurvived) <= 3)
            write(info, "JIP LN's GetHitNode: the hit's projectile is gone: answered NULL, the game goes on");

          return EXCEPTION_CONTINUE_EXECUTION;
        }
      }

      // 18/11 (the friend's close: 0xC0000096, a privileged instruction in no known module, caught by nobody): logged too
      if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_STACK_OVERFLOW
           || code == EXCEPTION_PRIV_INSTRUCTION)
       && InterlockedIncrement(&g_logged) <= 3)
        write(info, "first chance");

      return EXCEPTION_CONTINUE_SEARCH;
    }

    LONG WINAPI filter(EXCEPTION_POINTERS* info) {
      // 30/10: the session's log kept as it was (the game's next start writes over FalloutNV_d3d9.log)
      static volatile LONG copied = 0;

      if (InterlockedExchange(&copied, 1) == 0) {
        char exe[MAX_PATH] = { };
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        const char* slash = std::strrchr(exe, '\\');
        char from[MAX_PATH] = { }, to[MAX_PATH] = { };
        std::snprintf(from, sizeof(from), "%.*sFalloutNV_d3d9.log", slash ? int(slash - exe + 1) : 0, exe);
        std::snprintf(to, sizeof(to), "%.*sFalloutNV_d3d9_crash.log", slash ? int(slash - exe + 1) : 0, exe);
        // 12/11: the crash copy of the last session kept as ...crash.previous.log
        char previous[MAX_PATH] = { };
        std::snprintf(previous, sizeof(previous), "%.*sFalloutNV_d3d9_crash.previous.log", slash ? int(slash - exe + 1) : 0, exe);
        MoveFileExA(to, previous, MOVEFILE_REPLACE_EXISTING);
        CopyFileA(from, to, FALSE);
      }

      write(info, "unhandled");
      return g_previous ? g_previous(info) : EXCEPTION_CONTINUE_SEARCH;
    }

    // 05/12 round 5 (perf-0512; the dashboard: 'the crash record does not say what the game was doing'): FNVVR's last frame and its
    // last 'VR: Stats' lines, then the log's last lines (DXVK writes and flushes each line: <exe>_d3d9.log beside the game, or DXVK_LOG_PATH)
    char g_logTail[16384 + 1];

    void putBytes(const char* text, DWORD size) {
      DWORD written = 0;
      WriteFile(g_file, text, size, &written, nullptr);
    }

    void putGameContext() {
      static char text[1400];
      text[0] = 0;
      vrStatsCrashContext(text, sizeof(text));
      put("  the game as it was (FNVVR): ");
      put(text);
      put("\r\n");
    }

    void putLogTail(uint32_t lines) {
      char exe[MAX_PATH] = { }, dir[MAX_PATH] = { }, path[MAX_PATH * 2] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      const char* slash = std::strrchr(exe, '\\');
      const char* base = slash ? slash + 1 : exe;
      const char* dot = std::strrchr(base, '.');
      int baseLen = dot ? int(dot - base) : int(std::strlen(base));
      DWORD n = GetEnvironmentVariableA("DXVK_LOG_PATH", dir, MAX_PATH);

      if (n && n < MAX_PATH && !std::strcmp(dir, "none"))
        return;

      if (n && n < MAX_PATH) {
        size_t len = std::strlen(dir);
        std::snprintf(path, sizeof(path), "%s%s%.*s_d3d9.log", dir, len && dir[len - 1] != '/' && dir[len - 1] != '\\' ? "\\" : "", baseLen, base);
      } else {
        std::snprintf(path, sizeof(path), "%.*s%.*s_d3d9.log", slash ? int(slash - exe + 1) : 0, exe, baseLen, base);
      }

      HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (h == INVALID_HANDLE_VALUE) {
        put("  the log's last lines: not read (the log not opened)\r\n");
        return;
      }

      LARGE_INTEGER size = { };
      DWORD got = 0;

      if (GetFileSizeEx(h, &size) && size.QuadPart > 0) {
        LARGE_INTEGER at = { };
        at.QuadPart = size.QuadPart > 16384 ? size.QuadPart - 16384 : 0;

        if (SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && !ReadFile(h, g_logTail, 16384, &got, nullptr))
          got = 0;
      }

      CloseHandle(h);
      g_logTail[got] = 0;
      DWORD end = got, start = 0;
      uint32_t seen = 0;

      while (end > 0 && (g_logTail[end - 1] == '\n' || g_logTail[end - 1] == '\r'))
        end--;

      for (DWORD i = end; i > 0; i--) {
        if (g_logTail[i - 1] == '\n' && ++seen == lines) {
          start = i;
          break;
        }
      }

      char line[200];
      std::snprintf(line, sizeof(line), "  the log's last %u lines (%.120s):\r\n", lines, path);
      put(line);

      for (DWORD i = start; i < end; ) {
        DWORD j = i;

        while (j < end && g_logTail[j] != '\n')
          j++;

        DWORD k = j > i && g_logTail[j - 1] == '\r' ? j - 1 : j;
        put("  | ");
        putBytes(g_logTail + i, k - i);
        put("\r\n");
        i = j + 1;
      }
    }

    void write(EXCEPTION_POINTERS* info, const char* kind) {
      // 02/12: the other threads first, before anything slow (see captureOtherThreads); only for a real crash (not the ones
      // answered and gone on from), at most two a session
      g_otherCount = 0;

      if (kind && (std::strcmp(kind, "first chance") == 0 || std::strcmp(kind, "unhandled") == 0))
        captureOtherThreads();
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      char path[MAX_PATH] = { };
      const char* slash = std::strrchr(exe, '\\');
      std::snprintf(path, sizeof(path), "%.*sfnvvr_crash.log", slash ? int(slash - exe + 1) : 0, exe);
      g_file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (g_file != INVALID_HANDLE_VALUE && info && info->ExceptionRecord && info->ContextRecord) {
        char line[512];
        char at[256] = "?";
        SYSTEMTIME now;
        GetLocalTime(&now);
        const EXCEPTION_RECORD& record = *info->ExceptionRecord;
        const CONTEXT& c = *info->ContextRecord;
        where(reinterpret_cast<uintptr_t>(record.ExceptionAddress), at, sizeof(at));

        std::snprintf(line, sizeof(line), "\r\n==== %04u-%02u-%02u %02u:%02u:%02u crash 0x%08lX at %s\r\n",
          now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, record.ExceptionCode, at);
        put(line);
        putMemory(&put);

        if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2) {
          std::snprintf(line, sizeof(line), "  %s 0x%08lX\r\n", record.ExceptionInformation[0] ? "writing" : "reading",
            static_cast<unsigned long>(record.ExceptionInformation[1]));
          put(line);
        }

#ifdef _M_IX86
        std::snprintf(line, sizeof(line), "  eax %08lX ebx %08lX ecx %08lX edx %08lX esi %08lX edi %08lX ebp %08lX esp %08lX eip %08lX\r\n",
          c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp, c.Esp, c.Eip);
        put(line);

        // The stack, up to its base: what points into code is where calls came from
        auto* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
        uintptr_t top  = c.Esp;
        uintptr_t base = reinterpret_cast<uintptr_t>(tib->StackBase);
        uint32_t found = 0;

        // 02/12 (the 11:32 crash's 48 were all inside ScriptRunner::Run's own 0x784-byte frame, its caller not reached): 96
        for (uintptr_t p = top; p + 4 <= base && p < top + 0x4000 && found < 96; p += 4) {
          uintptr_t value = *reinterpret_cast<const uintptr_t*>(p);

          if (!isCode(value) || !where(value, at, sizeof(at)))
            continue;

          std::snprintf(line, sizeof(line), "  [esp+0x%04lX] %s\r\n", static_cast<unsigned long>(p - top), at);
          put(line);
          found++;
        }

        // 04/12 (crash 00:44:59 at 0x00DD80E5, writing 0xC: hkLargeBlockAllocator's free tree with a NULL link, reached from
        // hkFreeListAllocator::blockFreeBatch <- hkThreadMemory::onRowFull <- ~bhkRagdollController, a cell unloaded): inside Havok's own
        // heap (hkThreadMemory 0xD2C000-0xD2C800, hkFreeListAllocator 0xD5F750-0xD60500, hkLargeBlockAllocator 0xDD7650-0xDD9300) the heap
        // was broken BEFORE: what is freed now is the victim, whoever freed it twice or wrote into it after its free is not on this stack
        {
          const uintptr_t eip = c.Eip;
          const char* heap = (eip >= 0x00DD7650 && eip < 0x00DD9300) ? "hkLargeBlockAllocator"
                           : (eip >= 0x00D5F750 && eip < 0x00D60500) ? "hkFreeListAllocator"
                           : (eip >= 0x00D2C000 && eip < 0x00D2C800) ? "hkThreadMemory" : nullptr;

          if (heap) {
            std::snprintf(line, sizeof(line), "  HAVOK'S HEAP BROKEN (the crash inside %s): a block freed twice or written after its free, EARLIER; "
              "what is being freed now is the victim. See FNVVR's Havok touches below and the other threads\r\n", heap);
            put(line);

            // The object being freed when it is a ragdoll controller (its destructor 0x00C7D900 on the stack): which one, its owner is
            // among the forms listed below (a reference of type 3B/3C with this controller at +0xAC)
            for (uintptr_t p = top; p + 4 <= base && p < top + 0x200; p += 4) {
              uintptr_t value = *reinterpret_cast<const uintptr_t*>(p);
              MEMORY_BASIC_INFORMATION mbi = { };

              if (value < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(value), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT
               || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || value + 4 > reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize)
                continue;

              if (*reinterpret_cast<const uintptr_t*>(value) == 0x010C4DDC) {
                std::snprintf(line, sizeof(line), "  a bhkRagdollController in the stack at esp+0x%03lX: %08lX (its actor below: a reference whose +0xAC is it)\r\n",
                  static_cast<unsigned long>(p - top), static_cast<unsigned long>(value));
                put(line);
                break;
              }
            }

            // 07/12 (crash 17:39:24 at 0x00D2C5DA, d3d9.vrHavokHeapWatchLarge): an ALLOCATION from hkThreadMemory::blockAlloc 0x00D2C5A0
            // (ecx the thread memory, edx its row, eax the row's head = the link the block handed out before held): said so, and the
            // thread memory's 17 rows (size, count, head; each list walked: its nodes until one is not readable, not 16-aligned, or its
            // large chunk's header 12 bytes before says free), so the record tells which rows were broken and whether the watch saw this one
            if (g_hkWatchLarge) {
              auto readU32 = [] (uintptr_t a, uint32_t& v) {
                SIZE_T got = 0;
                return a >= 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(a), &v, 4, &got) && got == 4;
              };
              const bool alloc = eip >= 0x00D2C5A0 && eip < 0x00D2C5FB;
              const uintptr_t tm = alloc ? uintptr_t(c.Ecx) : uintptr_t(g_hkWatchTm);

              if (alloc) {
                uint32_t size = 0;
                readU32(tm + 0x94 + (c.Edx & 0x1F) * 4, size);
                std::snprintf(line, sizeof(line), "  an ALLOCATION (hkThreadMemory::blockAlloc) found it: the thread memory %08lX, row %lu (%lu-byte blocks), the row's head "
                  "%08lX = the link the block handed out BEFORE held, overwritten after that block's free; the watch walks the thread memory %08lX%s\r\n",
                  static_cast<unsigned long>(tm), static_cast<unsigned long>(c.Edx), static_cast<unsigned long>(size), static_cast<unsigned long>(c.Eax),
                  static_cast<unsigned long>(g_hkWatchTm), tm == g_hkWatchTm ? " (the same)" : " (ANOTHER one: the watch did not see this cache)");
                put(line);
              }

              uint32_t vt = 0, slot1 = 0;

              if (tm && readU32(tm, vt) && readU32(vt + 4, slot1) && slot1 == 0x00D2C3C0) {
                put("  the thread memory's rows (row: block size, count, head; the list walked: nodes good, the first bad one):\r\n");

                for (uint32_t r = 0; r < 17; r++) {
                  uint32_t size = 0, head = 0, count = 0;

                  if (!readU32(tm + 0x94 + r * 4, size) || !readU32(tm + 0x0C + r * 8, head) || !readU32(tm + 0x10 + r * 8, count))
                    break;

                  uint32_t good = 0, prev = 0, node = head, bad = 0;
                  const char* why = "";

                  while (node && good < 4096) {
                    uint32_t next = 0, hdr = 0;

                    if (node & 0xF) { bad = node; why = "not 16-aligned"; break; }
                    if (!readU32(node, next)) { bad = node; why = "not readable"; break; }
                    if (size > 0x280 && (!readU32(node - 12, hdr) || !(hdr & 2) || (hdr & ~3u) < size)) { bad = node; why = "its large chunk's header does not say in use"; break; }

                    good++;
                    prev = node;
                    node = next;
                  }

                  std::snprintf(line, sizeof(line), "    row %2lu: %5lu bytes, count %lu, head %08lX: %lu good%s%s%s\r\n", static_cast<unsigned long>(r),
                    static_cast<unsigned long>(size), static_cast<unsigned long>(count), static_cast<unsigned long>(head), static_cast<unsigned long>(good),
                    bad ? ", BROKEN at " : "", bad ? why : "", good > count + 1 ? ", LONGER THAN ITS COUNT (a block freed twice)" : "");
                  put(line);

                  if (bad) {
                    std::snprintf(line, sizeof(line), "      the bad link 0x%08lX, held by %s%08lX\r\n", static_cast<unsigned long>(bad), prev ? "the node " : "the head ",
                      static_cast<unsigned long>(prev ? prev : tm + 0x0C + r * 8));
                    put(line);
                  }
                }
              }
            }
          }
        }

        // 05/12 (perf-0512 round 2b; crash 20:17:56 at 0x00CFE112, hkAgentNnMachine_InternalDeallocateEntry, fnv-re\crash-0512-cfe112.md:
        // the record could not tell which rigid bodies were involved): inside Havok (the crash, or a return on the stack, in the exe's
        // 0x00C60000-0x00D30000), every register / stack value that is an hkpRigidBody or its collidable (vtable 0x010C7888 at v or at
        // v-0x10), the moved agent entry's two collidables ([eax+0x10], [eax+0x14]) and ebp: the body, its motion type (+0xE8), its filter
        // (+0x2C: layer & 0x7F, group >> 16), userData (+0x0C, the bhkRigidBody), its node (bhkUtilFunctions::GetNiAVObject 0x00C7FA90's own
        // reads, redone here without calling it: the entity's property 0x01267B70 (+0x78 data, +0x7C count, 16 bytes each, value at +8)
        // -> +8), the node's name and its root's; then FNVVR's own bodies (vrCrashHavokBody). All reads checked; no game code called
        {
          auto ok = [] (uintptr_t a, size_t n) {
            MEMORY_BASIC_INFORMATION mbi = { };
            return a >= 0x10000 && a + n > a && VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT
              && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && a + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
          };
          auto u32 = [&ok] (uintptr_t a, uint32_t& v) {
            if (!ok(a, 4))
              return false;
            v = *reinterpret_cast<const uint32_t*>(a);
            return true;
          };
          auto name = [&ok] (uintptr_t node, char* out, size_t size) {
            std::snprintf(out, size, "?");
            uintptr_t text = 0;

            if (!ok(node + 0x08, 4) || !(text = *reinterpret_cast<const uintptr_t*>(node + 0x08)))
              return;

            size_t i = 0;

            for (; i + 1 < size && ok(text + i, 1); i++) {
              char ch = *reinterpret_cast<const char*>(text + i);

              if (!ch)
                break;

              out[i] = (ch >= 32 && ch < 127) ? ch : '?';
            }

            out[i] = 0;
          };
          constexpr uintptr_t HavokFrom = 0x00C60000, HavokTo = 0x00D30000, RigidBodyVtable = 0x010C7888, NodeProperty = 0x01267B70;
          bool inHavok = c.Eip >= HavokFrom && c.Eip < HavokTo;

          for (uintptr_t p = top; !inHavok && p + 4 <= base && p < top + 0x4000; p += 4) {
            uintptr_t value = *reinterpret_cast<const uintptr_t*>(p);
            inHavok = value >= HavokFrom && value < HavokTo && isCode(value);
          }

          if (inHavok) {
            struct Seen { uintptr_t value; char from[24]; };
            Seen seen[40];
            uint32_t count = 0;
            auto add = [&] (uintptr_t value, const char* from) {
              if (count < 40 && value >= 0x10000) {
                seen[count].value = value;
                std::snprintf(seen[count].from, sizeof(seen[count].from), "%s", from);
                count++;
              }
            };
            const uintptr_t regs[7] = { c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp };
            const char* const regNames[7] = { "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp" };

            for (uint32_t r = 0; r < 7; r++)
              add(regs[r], regNames[r]);

            uint32_t a = 0, b = 0;

            if (u32(c.Eax + 0x10, a))
              add(a, "[eax+0x10] (entry A)");

            if (u32(c.Eax + 0x14, b))
              add(b, "[eax+0x14] (entry B)");

            // 05/12 (perf-0512 round 2c; 21:22: entry A 0x1E66B710 was not readable as a body, so not listed): both dumped as they are,
            // 0x40 bytes from the collidable - 0x10 (where its rigid body would start), readable or not
            for (uint32_t e = 0; e < 2; e++) {
              uint32_t v = e ? b : a;
              std::snprintf(line, sizeof(line), "  HAVOK entry %c's collidable %08lX: %s", e ? 'B' : 'A', static_cast<unsigned long>(v),
                ok(v - 0x10, 0x40) ? "readable, from -0x10:" : "NOT readable (freed or decommitted)");
              put(line);

              if (ok(v - 0x10, 0x40)) {
                for (uint32_t k = 0; k < 0x40; k += 4) {
                  std::snprintf(line, sizeof(line), " %08lX", static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(v - 0x10 + k)));
                  put(line);
                }
              }

              put("\r\n");
            }

            for (uintptr_t p = top; p + 4 <= base && p < top + 0x400 && count < 40; p += 4) {
              char from[24];
              std::snprintf(from, sizeof(from), "esp+0x%03lX", static_cast<unsigned long>(p - top));
              add(*reinterpret_cast<const uintptr_t*>(p), from);
            }

            uintptr_t bodies[24] = { };
            uint32_t bodyCount = 0;
            std::snprintf(line, sizeof(line), "  HAVOK at the crash: the rigid bodies the registers and the stack hold (perf-0512 2b):\r\n");
            put(line);

            for (uint32_t i = 0; i < count && bodyCount < 24; i++) {
              uintptr_t v = seen[i].value, body = 0;
              uint32_t vt = 0;

              if (u32(v, vt) && vt == RigidBodyVtable)
                body = v;
              else if (u32(v - 0x10, vt) && vt == RigidBodyVtable)
                body = v - 0x10;

              if (!body || std::find(bodies, bodies + bodyCount, body) != bodies + bodyCount)
                continue;

              bodies[bodyCount++] = body;
              uint8_t motion = ok(body + 0xE8, 1) ? *reinterpret_cast<const uint8_t*>(body + 0xE8) : 0xFF;
              uint32_t filter = 0, user = 0, props = 0, propCount = 0, node = 0;
              int16_t quality = ok(body + 0x2A, 2) ? *reinterpret_cast<const int16_t*>(body + 0x2A) : int16_t(-1);
              u32(body + 0x2C, filter);
              u32(body + 0x0C, user);

              if (u32(body + 0x78, props) && u32(body + 0x7C, propCount) && props && propCount < 64) {
                for (uint32_t k = 0; k < propCount; k++) {
                  uint32_t key = 0, value = 0;

                  if (u32(props + k * 16, key) && key == NodeProperty && u32(props + k * 16 + 8, value) && value) {
                    u32(value + 8, node);
                    break;
                  }
                }
              }

              char nodeName[48], rootName[48];
              std::snprintf(rootName, sizeof(rootName), "?");
              name(node, nodeName, sizeof(nodeName));
              uint32_t up = node, parent = 0;

              for (uint32_t d = 0; up && d < 40 && u32(up + 0x18, parent) && parent; d++)
                up = parent;

              if (up && up != node)
                name(up, rootName, sizeof(rootName));

              std::snprintf(line, sizeof(line), "    %s: hkpRigidBody %08lX (collidable %08lX): motion type %u, quality %d, filter %08lX (layer %lu, group %lu), userData "
                "(bhkRigidBody) %08lX, node %08lX '%s', its root %08lX '%s'\r\n", seen[i].from, static_cast<unsigned long>(body),
                static_cast<unsigned long>(body + 0x10), uint32_t(motion), int(quality), static_cast<unsigned long>(filter), static_cast<unsigned long>(filter & 0x7F),
                static_cast<unsigned long>(filter >> 16), static_cast<unsigned long>(user), static_cast<unsigned long>(node), node ? nodeName : "-",
                static_cast<unsigned long>(up), up && up != node ? rootName : "-");
              put(line);
            }

            if (!bodyCount)
              put("    none found\r\n");

            // FNVVR's own bodies (registered by their owners with vrCrashHavokBody)
            uint32_t own = 0;

            for (const OwnHavokBody& o : g_ownHavok) {
              if (!o.body)
                continue;

              own++;
              uint8_t motion = ok(o.body + 0xE8, 1) ? *reinterpret_cast<const uint8_t*>(o.body + 0xE8) : 0xFF;
              bool held = std::find(bodies, bodies + bodyCount, uintptr_t(o.body)) != bodies + bodyCount;
              std::snprintf(line, sizeof(line), "  FNVVR's Havok bodies at the crash: %s form %08lX hkpRigidBody %08lX, motion type %u (now), last moved %ld frames / %lu ms ago%s\r\n",
                o.what ? o.what : "?", static_cast<unsigned long>(o.formId), static_cast<unsigned long>(o.body), uint32_t(motion),
                long(g_frames - o.frame), static_cast<unsigned long>(GetTickCount() - o.tick), held ? " - ONE OF THE BODIES ABOVE" : "");
              put(line);
            }

            if (!own)
              put("  FNVVR's Havok bodies at the crash: none registered (the own cars' riding boxes are registered by vr_own_car.cpp through vrCrashHavokBody once it calls it)\r\n");

            // 05/12 (perf-0512 round 2c): the last Havok bodies FNVVR changed or took out, newest first; one that is entry A / B or a body
            // listed above is marked (the dead body found = the cause proven)
            {
              LONG next = g_havokEventNext;
              uint32_t shown = 0;

              for (LONG k = 1; k <= 64 && next - k >= 0; k++) {
                const HavokBodyEvent& h = g_havokEvents[(next - k) % 64];

                if (!h.what)
                  continue;

                const bool isA = h.body && (h.body == uintptr_t(a) - 0x10 || h.body == uintptr_t(a));
                const bool isB = h.body && (h.body == uintptr_t(b) - 0x10 || h.body == uintptr_t(b));
                const bool listed = std::find(bodies, bodies + bodyCount, h.body) != bodies + bodyCount;
                std::snprintf(line, sizeof(line), "  FNVVR's Havok body change %ld frames / %lu ms ago: %s, form %08lX, hkpRigidBody %08lX%s\r\n",
                  long(g_frames - h.frame), static_cast<unsigned long>(GetTickCount() - h.tick), h.what, static_cast<unsigned long>(h.formId),
                  static_cast<unsigned long>(h.body), isA ? " - IT IS ENTRY A" : isB ? " - IT IS ENTRY B" : listed ? " - ONE OF THE BODIES ABOVE" : "");
                put(line);
                shown++;
              }

              if (!shown)
                put("  FNVVR's Havok body changes: none recorded\r\n");
            }
          }
        }

        // 02/12: the script run's objects (when the crash is in ScriptRunner::Run), looked for in the other threads too
        uintptr_t runKeys[5] = { };

        // 10/11 (a crash at FalloutNV+0x159456 ~10 s after loads, in a cell's object scripts): the game's forms the stack
        // and the registers point at (a vtable in the game's .rdata, the form's type at +4, its id at +C; a reference's base
        // form at +20), so the object (and its plugin, the id's top byte) is known
        {
          auto readable = [] (uintptr_t a, size_t n) {
            if (a < 0x10000)
              return false;

            MEMORY_BASIC_INFORMATION mbi = { };

            if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
              return false;

            if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))
              return false;

            return a + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
          };

          auto isForm = [&] (uintptr_t a) {
            if (!readable(a, 0x24))
              return false;

            uintptr_t vt = *reinterpret_cast<const uintptr_t*>(a);
            return vt >= 0x01000000 && vt < 0x01200000;
          };

          uintptr_t seen[24] = { };
          uint32_t shown = 0;
          const uintptr_t regs[] = { c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp };
          put("  the game's forms near the crash (where: form id, type; a reference's base id, type):\r\n");

          auto show = [&] (const char* where, uintptr_t a) {
            if (shown >= 24 || !isForm(a))
              return;

            for (uint32_t i = 0; i < shown; i++) {
              if (seen[i] == a)
                return;
            }

            seen[shown++] = a;
            uint32_t id = *reinterpret_cast<const uint32_t*>(a + 0x0C);
            uint32_t type = *reinterpret_cast<const uint8_t*>(a + 0x04);
            char text[200];

            if (type >= 0x3A && type <= 0x3C && isForm(*reinterpret_cast<const uintptr_t*>(a + 0x20))) {
              uintptr_t b = *reinterpret_cast<const uintptr_t*>(a + 0x20);
              std::snprintf(text, sizeof(text), "    %s: %08lX type %02lX, base %08lX type %02lX (at %08lX)\r\n", where,
                static_cast<unsigned long>(id), static_cast<unsigned long>(type),
                static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(b + 0x0C)),
                static_cast<unsigned long>(*reinterpret_cast<const uint8_t*>(b + 0x04)), static_cast<unsigned long>(a));
            } else {
              std::snprintf(text, sizeof(text), "    %s: %08lX type %02lX (at %08lX)\r\n", where,
                static_cast<unsigned long>(id), static_cast<unsigned long>(type), static_cast<unsigned long>(a));
            }

            put(text);
          };

          // 10/11: the crash at FalloutNV+0x159456 (Get3D on a bad reference while the cell's references are walked,
          // TESObjectCELL 0x54C740 keeps it at [its ebp - 0xC]): that reference, found along the ebp chain
          if (c.Eip == 0x00559456) {
            uintptr_t fp = c.Ebp;

            for (uint32_t k = 0; k < 12 && readable(fp, 8); k++) {
              uintptr_t ret = *reinterpret_cast<const uintptr_t*>(fp + 4);
              uintptr_t up  = *reinterpret_cast<const uintptr_t*>(fp);

              if (ret >= 0x0054C740 && ret < 0x0054CA00 && readable(up - 0xC, 8)) {
                uintptr_t ref  = *reinterpret_cast<const uintptr_t*>(up - 0xC);
                uintptr_t next = *reinterpret_cast<const uintptr_t*>(up - 0x8);
                char text[256];
                std::snprintf(text, sizeof(text), "  the cell's reference walked: %08lX (next list node %08lX)\r\n",
                  static_cast<unsigned long>(ref), static_cast<unsigned long>(next));
                put(text);

                if (readable(ref, 0x48)) {
                  std::snprintf(text, sizeof(text), "    vtable %08lX, type %02lX, form id %08lX, flags %08lX, base %08lX, 3D state %08lX, cell %08lX\r\n",
                    static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(ref)),
                    static_cast<unsigned long>(*reinterpret_cast<const uint8_t*>(ref + 4)),
                    static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(ref + 0xC)),
                    static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(ref + 0x8)),
                    static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(ref + 0x20)),
                    static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(ref + 0x64)),
                    static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(ref + 0x40)));
                  put(text);
                  show("the reference", ref);
                }

                break;
              }

              if (up <= fp)
                break;

              fp = up;
            }
          }

          const char* names[] = { "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp" };

          for (uint32_t i = 0; i < 7; i++)
            show(names[i], regs[i]);

          for (uintptr_t p = top; p + 4 <= base && p < top + 0x400; p += 4) {
            char where[24];
            std::snprintf(where, sizeof(where), "esp+0x%03lX", static_cast<unsigned long>(p - top));
            show(where, *reinterpret_cast<const uintptr_t*>(p));
          }

          // 02/12: the ebp chain (the game's functions keep a frame; it ends at one without, as ours built without frame pointers)
          {
            put("  the ebp chain (each frame's return; it ends at a function without a frame):\r\n");
            uintptr_t fp = c.Ebp;

            for (uint32_t k = 0; k < 32 && fp >= top && fp + 8 <= base; k++) {
              uintptr_t ret = *reinterpret_cast<const uintptr_t*>(fp + 4);
              uintptr_t up  = *reinterpret_cast<const uintptr_t*>(fp);
              char text[320];

              if (isCode(ret) && where(ret, at, sizeof(at))) {
                std::snprintf(text, sizeof(text), "  [frame %lu, ebp %08lX] %s\r\n", static_cast<unsigned long>(k), static_cast<unsigned long>(fp), at);
                put(text);
              } else {
                std::snprintf(text, sizeof(text), "  [frame %lu, ebp %08lX] returns to %08lX, not code: the chain ends\r\n", static_cast<unsigned long>(k),
                  static_cast<unsigned long>(fp), static_cast<unsigned long>(ret));
                put(text);
                break;
              }

              if (up <= fp)
                break;

              fp = up;
            }
          }

          // 06/12 (crash 01:15:15 at 0x0084E3AA in BGSSaveLoadGame::CheckInitialData, fnv-re\crash-0612-44e3aa.md): the inventories'
          // temporary reference now and at the last load's start / end, and whether it is a register's form (then the reference with no
          // base the load met IS it: its id taken by a created reference of the save being loaded)
          {
            const LoadIds now = readLoadIds();
            const char* rnames[] = { "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp" };
            const char* inReg = nullptr;

            for (uint32_t i = 0; i < 7 && now.ref; i++) {
              if (regs[i] == now.ref) {
                inReg = rnames[i];
                break;
              }
            }

            char text[400];
            std::snprintf(text, sizeof(text), "  the inventories' temporary reference (0x011C6444): %08lX, id %08lX, type %02lX, base %08lX%s%s; the next created id %08lX\r\n",
              static_cast<unsigned long>(now.ref), static_cast<unsigned long>(now.id), static_cast<unsigned long>(now.type),
              static_cast<unsigned long>(now.base), inReg ? " - IT IS THE FORM IN " : "", inReg ? inReg : "", static_cast<unsigned long>(now.nextId));
            put(text);

            for (uint32_t k = 0; k < 2; k++) {
              const LoadIds& l = g_loadIds[k];

              if (!l.set) {
                std::snprintf(text, sizeof(text), "    at the last load's %s: none seen this session\r\n", k ? "end" : "start");
              } else {
                std::snprintf(text, sizeof(text), "    at the last load's %s (%lu ms ago): %08lX, id %08lX, type %02lX, base %08lX; the next created id %08lX\r\n",
                  k ? "end" : "start", static_cast<unsigned long>(GetTickCount() - l.tick), static_cast<unsigned long>(l.ref),
                  static_cast<unsigned long>(l.id), static_cast<unsigned long>(l.type), static_cast<unsigned long>(l.base),
                  static_cast<unsigned long>(l.nextId));
              }

              put(text);
            }

            // the game's CheckInitialData (0x00849D00-0x0084A360) compares an existing reference's base id with the save's: its return
            // 0x00849DED right over the faulting GetFormID (0x0084E3A0)
            bool inCheck = c.Eip >= 0x00849D00 && c.Eip < 0x0084A360;

            for (uintptr_t p = top; !inCheck && p + 4 <= base && p < top + 0x10; p += 4)
              inCheck = *reinterpret_cast<const uintptr_t*>(p) == 0x00849DED;

            if (inCheck) {
              put("  in BGSSaveLoadGame::CheckInitialData (a save loading): a reference of this game with the save's created id has NO base; edx above = that reference\r\n");

              // 06/12 second crash (01:55:55, FF0013B7): who that reference is: its vtable (the plain TESObjectREFR's or a subclass), its flags,
              // its cell, its extra data and its place (the inventories' temporary reference has no cell)
              uint32_t vt = 0, fl = 0, cell = 0, extra = 0, pos[3] = { };

              if (peek32(c.Edx, vt)) {
                peek32(c.Edx + 0x08, fl);
                peek32(c.Edx + 0x40, cell);
                peek32(c.Edx + 0x48, extra);
                peek32(c.Edx + 0x30, pos[0]);
                peek32(c.Edx + 0x34, pos[1]);
                peek32(c.Edx + 0x38, pos[2]);
                float p[3];
                std::memcpy(p, pos, sizeof(p));
                std::snprintf(text, sizeof(text), "    that reference (edx %08lX): vtable %08lX, flags %08lX, cell %08lX, first extra %08lX, at %.0f %.0f %.0f%s\r\n",
                  static_cast<unsigned long>(c.Edx), static_cast<unsigned long>(vt), static_cast<unsigned long>(fl), static_cast<unsigned long>(cell),
                  static_cast<unsigned long>(extra), double(p[0]), double(p[1]), double(p[2]),
                  c.Edx == now.ref ? " - the inventories' temporary reference" : "");
                put(text);
              }
            }
          }

          // 02/12 (crash 11:32 at 0x005E0F27): inside the game's ScriptRunner::Run (0x005E0D20, ebp frame: the runner at
          // [ebp-0x774]; script +8, owner +C, locals +10, container +14, partial +18, effect start +1C, finish +20): what it
          // runs and the locals as they are now (+0 the script, +0x10 the effect data the crash read as NULL)
          if (c.Eip >= 0x005E0D20 && c.Eip < 0x005E1130 && readable(c.Ebp - 0x774, 0x774 + 0x24)) {
            uintptr_t fp = c.Ebp;
            uintptr_t runner    = *reinterpret_cast<const uintptr_t*>(fp - 0x774);
            uintptr_t script    = *reinterpret_cast<const uintptr_t*>(fp + 0x08);
            uintptr_t owner     = *reinterpret_cast<const uintptr_t*>(fp + 0x0C);
            uintptr_t locals    = *reinterpret_cast<const uintptr_t*>(fp + 0x10);
            uintptr_t container = *reinterpret_cast<const uintptr_t*>(fp + 0x14);
            auto idOf = [&] (uintptr_t a) -> unsigned long { return isForm(a) ? *reinterpret_cast<const uint32_t*>(a + 0x0C) : 0xFFFFFFFFul; };
            unsigned long runnerLocals = readable(runner + 8, 4) ? *reinterpret_cast<const uint32_t*>(runner + 8) : 0xFFFFFFFFul;
            unsigned long scriptType = readable(script + 0x28, 2) ? *reinterpret_cast<const uint16_t*>(script + 0x28) : 0xFFFFul;
            char text[400];
            std::snprintf(text, sizeof(text), "  ScriptRunner::Run: runner %08lX (its locals now %08lX), script %08lX (id %08lX, type %04lX), owner %08lX (id %08lX), "
              "locals %08lX, container %08lX (id %08lX), partial %u, effect start %u, finish %u\r\n",
              static_cast<unsigned long>(runner), runnerLocals, static_cast<unsigned long>(script), idOf(script), scriptType,
              static_cast<unsigned long>(owner), idOf(owner), static_cast<unsigned long>(locals), static_cast<unsigned long>(container), idOf(container),
              unsigned(*reinterpret_cast<const uint8_t*>(fp + 0x18)), unsigned(*reinterpret_cast<const uint8_t*>(fp + 0x1C)),
              unsigned(*reinterpret_cast<const uint8_t*>(fp + 0x20)));
            put(text);
            show("the run's script", script);
            show("the run's owner", owner);
            show("the run's container", container);

            if (readable(locals, 0x14)) {
              const uint32_t* l = reinterpret_cast<const uint32_t*>(locals);
              std::snprintf(text, sizeof(text), "    the locals now: +0 %08lX (script id %08lX%s), +4 %08lX, +8 %08lX, +C %08lX, +10 (effect data) %08lX\r\n",
                static_cast<unsigned long>(l[0]), idOf(l[0]), l[0] == script ? ", the run's" : ", NOT the run's script",
                static_cast<unsigned long>(l[1]), static_cast<unsigned long>(l[2]), static_cast<unsigned long>(l[3]), static_cast<unsigned long>(l[4]));
              put(text);
            } else {
              put("    the locals: not readable now\r\n");
            }

            runKeys[0] = locals;
            runKeys[1] = runner;
            runKeys[2] = script;
            runKeys[3] = owner;
            runKeys[4] = container;
          }

          // 02/12 (crash 12:29): inside ScriptRunner::InitActionList (0x005E1160, ebp frame: the runner at [ebp-0x744]; script
          // +8, owner +C, locals +10), the other user of the shared runner
          if (c.Eip >= 0x005E1160 && c.Eip < 0x005E1390 && readable(c.Ebp - 0x744, 0x744 + 0x14)) {
            uintptr_t fp = c.Ebp;
            uintptr_t runner = *reinterpret_cast<const uintptr_t*>(fp - 0x744);
            uintptr_t script = *reinterpret_cast<const uintptr_t*>(fp + 0x08);
            uintptr_t owner  = *reinterpret_cast<const uintptr_t*>(fp + 0x0C);
            uintptr_t locals = *reinterpret_cast<const uintptr_t*>(fp + 0x10);
            char text[300];
            std::snprintf(text, sizeof(text), "  ScriptRunner::InitActionList: runner %08lX, script %08lX (id %08lX), owner %08lX (id %08lX), locals %08lX\r\n",
              static_cast<unsigned long>(runner), static_cast<unsigned long>(script),
              isForm(script) ? static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(script + 0x0C)) : 0xFFFFFFFFul,
              static_cast<unsigned long>(owner), isForm(owner) ? static_cast<unsigned long>(*reinterpret_cast<const uint32_t*>(owner + 0x0C)) : 0xFFFFFFFFul,
              static_cast<unsigned long>(locals));
            put(text);
            runKeys[0] = locals;
            runKeys[1] = runner;
            runKeys[2] = script;
            runKeys[3] = owner;
          }

          // 02/12: the shared script runner now (ScriptRunManager 0x011CAED0: +0 shared, +4 in use; the counter 0x011CAEDC) and
          // the script its locals belong to now (another run's, if another one took it), then the InitActionList calls of
          // the last second on every thread (see InitCall), newest first: RUNNING = still inside it as the crash came
          {
            auto idOf = [&] (uintptr_t a) -> unsigned long { return isForm(a) ? *reinterpret_cast<const uint32_t*>(a + 0x0C) : 0xFFFFFFFFul; };
            uintptr_t shared  = *reinterpret_cast<const volatile uintptr_t*>(ScriptRunManagerAddress);
            uintptr_t inUse   = *reinterpret_cast<const volatile uintptr_t*>(ScriptRunManagerAddress + 4);
            long      counter = *reinterpret_cast<const volatile LONG*>(ScriptRunCounter);
            char text[400];

            if (runKeys[1] || (c.Eip >= 0x005E0D20 && c.Eip < 0x005E2900)) {
              uintptr_t sharedScript = 0, sharedLocals = 0, localsScript = 0;

              if (shared && readable(shared, 0x18)) {
                sharedScript = *reinterpret_cast<const uintptr_t*>(shared + 0x14);
                sharedLocals = *reinterpret_cast<const uintptr_t*>(shared + 0x08);
                localsScript = readable(sharedLocals, 4) ? *reinterpret_cast<const uintptr_t*>(sharedLocals) : 0;
              }

              std::snprintf(text, sizeof(text), "  the shared script runner now: %08lX%s (its script +14 %08lX id %08lX; its locals +8 %08lX, whose script %08lX id %08lX), "
                "the runner in use %08lX, the run counter %ld\r\n",
                static_cast<unsigned long>(shared), runKeys[1] && runKeys[1] == shared ? " = THE CRASH'S RUNNER" : runKeys[1] ? " (not the crash's runner)" : "",
                static_cast<unsigned long>(sharedScript), idOf(sharedScript), static_cast<unsigned long>(sharedLocals),
                static_cast<unsigned long>(localsScript), idOf(localsScript), static_cast<unsigned long>(inUse), counter);
              put(text);

              if (runKeys[1] && runKeys[1] != shared && readable(runKeys[1], 0x18)) {
                uintptr_t l  = *reinterpret_cast<const uintptr_t*>(runKeys[1] + 0x08);
                uintptr_t ls = readable(l, 4) ? *reinterpret_cast<const uintptr_t*>(l) : 0;
                std::snprintf(text, sizeof(text), "  the crash's runner now: its script +14 %08lX id %08lX; its locals +8 %08lX, whose script %08lX id %08lX\r\n",
                  static_cast<unsigned long>(*reinterpret_cast<const uintptr_t*>(runKeys[1] + 0x14)), idOf(*reinterpret_cast<const uintptr_t*>(runKeys[1] + 0x14)),
                  static_cast<unsigned long>(l), static_cast<unsigned long>(ls), idOf(ls));
                put(text);
              }
            }

            LARGE_INTEGER now, frequency;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&frequency);
            DWORD gameThread = g_gameThread ? GetThreadId(g_gameThread) : 0;
            uintptr_t runnerLocalsNow = runKeys[1] && readable(runKeys[1] + 8, 4) ? *reinterpret_cast<const uintptr_t*>(runKeys[1] + 8) : 0;
            LONG next = g_initCallNext;
            uint32_t shown = 0;
            std::snprintf(text, sizeof(text), "  ScriptRunManager::InitActionList calls of the last second (%ld in the session; newest first; the game's thread %lu):\r\n",
              static_cast<long>(next), static_cast<unsigned long>(gameThread));
            put(text);

            for (LONG k = 1; k <= LONG(InitCallSlots) && shown < 24; k++) {
              LONG slot = (next - k) % LONG(InitCallSlots);
              const InitCall& e = g_initCalls[slot < 0 ? slot + LONG(InitCallSlots) : slot];

              if (!e.start)
                continue;

              double ago = double(now.QuadPart - e.start) * 1000.0 / double(frequency.QuadPart);

              if (!e.busy && ago > 1000.0)
                continue;

              char took[48];

              if (e.busy)
                std::snprintf(took, sizeof(took), "RUNNING");
              else
                std::snprintf(took, sizeof(took), "took %.3f ms", double(e.end - e.start) * 1000.0 / double(frequency.QuadPart));

              std::snprintf(text, sizeof(text), "    thread %lu%s, %.3f ms ago, %s: script %08lX id %08lX, owner %08lX id %08lX, locals %08lX%s; the shared runner then %08lX%s busy with %08lX id %08lX; calls",
                static_cast<unsigned long>(e.thread), e.thread == gameThread ? " (the game's)" : " (NOT the game's)", ago, took,
                static_cast<unsigned long>(e.script), idOf(e.script), static_cast<unsigned long>(e.owner), idOf(e.owner), static_cast<unsigned long>(e.locals),
                runnerLocalsNow && e.locals == runnerLocalsNow ? " = THE CRASH'S RUNNER'S LOCALS NOW" : "",
                static_cast<unsigned long>(e.sharedRunner), runKeys[1] && e.sharedRunner == runKeys[1] ? " (the crash's)" : "",
                static_cast<unsigned long>(e.sharedScript), idOf(e.sharedScript));
              put(text);

              for (uint32_t i = 0; i < 6 && e.chain[i]; i++) {
                if (!where(e.chain[i], at, sizeof(at)))
                  std::snprintf(at, sizeof(at), "0x%08lX", static_cast<unsigned long>(e.chain[i]));

                put(" ");
                put(at);
              }

              put("\r\n");
              shown++;
            }
          }
        }

        putTrace();

        // 26/10: a deep stack (a loop calling itself), the calls at its base too: where the loop started from. 30/11 (the stack overflow
        // of 30/11 21:17: the 40 calls from base-0x3000 up were all still the loop, its start not shown): read from the base DOWN, the 64
        // calls nearest it (the thread's start, the main loop, then whoever began the loop), at most 0x10000 under it
        if (base > top + 0x8000) {
          put("  ... the stack's base (nearest the base first):\r\n");
          found = 0;

          for (uintptr_t p = base - 4; p >= base - 0x10000 && p > top + 0x8000 && found < 64; p -= 4) {
            uintptr_t value = *reinterpret_cast<const uintptr_t*>(p);

            if (!isCode(value) || !where(value, at, sizeof(at)))
              continue;

            std::snprintf(line, sizeof(line), "  [base-0x%04lX] %s\r\n", static_cast<unsigned long>(base - p), at);
            put(line);
            found++;
          }
        }

        // 02/12: the other threads as the crash came (captured at the top of write), with the crash's values they hold
        {
          const uintptr_t keys[] = { c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi,
            record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2 ? uintptr_t(record.ExceptionInformation[1]) : 0,
            runKeys[0], runKeys[1], runKeys[2], runKeys[3], runKeys[4] };
          const char* const keyNames[] = { "eax", "ebx", "ecx", "edx", "esi", "edi", "faulting address",
            "script run's locals", "script runner", "script run's script", "script run's owner", "script run's container" };
          uintptr_t usable[12] = { };

          // code addresses are no object (many threads hold them)
          for (uint32_t i = 0; i < 12; i++)
            usable[i] = isCode(keys[i]) ? 0 : keys[i];

          putOtherThreads(usable, keyNames, 12);
        }
#endif

        // 05/12 round 5 (perf-0512): what the game was doing, and the log's last 40 lines
        putGameContext();
        putLogTail(40);

        FlushFileBuffers(g_file);
      }

      if (g_file != INVALID_HANDLE_VALUE)
        CloseHandle(g_file);

      g_file = INVALID_HANDLE_VALUE;
    }

  }


  void vrLoadIdsNote(bool start) {
    const LoadIds l = readLoadIds();
    g_loadIds[start ? 0 : 1] = l;

    char text[400];
    std::snprintf(text, sizeof(text), "VR: Load ids (%s): the inventories' temporary reference (0x011C6444) %08lX, id %08lX, type %02lX, base %08lX; the next created id %08lX",
      start ? "a load starts" : "the load is over", static_cast<unsigned long>(l.ref), static_cast<unsigned long>(l.id),
      static_cast<unsigned long>(l.type), static_cast<unsigned long>(l.base), static_cast<unsigned long>(l.nextId));
    Logger::info(text);
  }


  void vrCrashScriptEnter(const char* text) {
    const char* t = text ? text : "?";
    std::snprintf(g_ourScriptNow, sizeof(g_ourScriptNow), "%s", t);
    g_ourScriptThread = GetCurrentThreadId();
    InterlockedIncrement(&g_ourScriptDepth);
    LONG slot = (InterlockedIncrement(&g_scriptCallNext) - 1) % 16;
    ScriptCall& c = g_scriptCalls[slot < 0 ? slot + 16 : slot];
    c.frame = g_frames;
    c.tick = GetTickCount();
    std::snprintf(c.text, sizeof(c.text), "%s", t);

    for (char* p = c.text; *p; p++) {
      if (*p == '\n' || *p == '\r')
        *p = ';';
    }
  }


  void vrCrashScriptLeave() {
    if (InterlockedDecrement(&g_ourScriptDepth) < 0)
      InterlockedExchange(&g_ourScriptDepth, 0);
  }


  // 11/12 (havokdiag): see g_ovOn
  namespace {
    struct OvName { char text[40]; uint32_t count; };
    OvName   g_ovNames[8] = { };
    SRWLOCK  g_ovLock = SRWLOCK_INIT;
    int      g_ovKnown = 0;
    DWORD    g_ovWinTick = 0;
    LONG     g_ovWinCalls = 0, g_ovWinHits = 0, g_ovLogged = 0;

    bool ovSectionKnown() {
      if (g_ovKnown)
        return g_ovKnown > 0;

      static const uint8_t LockCall[] = { 0x6A, 0x00, 0xB9, 0x84, 0x3D, 0x1C, 0x01, 0xE8 };   // TES::LockHavokUpdateMT: push 0; mov ecx, 0x011C3D84; call

      if (!VrGameMemory::matches(0x00453880, LockCall, sizeof(LockCall))) {
        g_ovKnown = -1;
        Logger::warn("VR: Havok overlap: NOT measured: TES::LockHavokUpdateMT (0x00453880) is not the expected 'mov ecx, 0x011C3D84; call'");
        return false;
      }

      // not cached until the game has made its section
      if (!VrGameMemory::readable(0x011C3D84, sizeof(CRITICAL_SECTION)) || !reinterpret_cast<const CRITICAL_SECTION*>(0x011C3D84)->DebugInfo)
        return false;

      g_ovKnown = 1;
      Logger::info("VR: Havok overlap: measured (d3d9.vrHavokOverlapLog): each FNVVR physics call (vrCrashPhysicsBegin / vrCrashHavokTouch) "
        "reads the owner of the game's Havok update section 0x011C3D84; one held by another thread = the call ran DURING the game's Havok step "
        "(lines 'VR: Havok overlap:' for the first 40, 'VR: Stats havok_overlap:' every 5 s)");
      return true;
    }

    void ovNote(const char* text) {
      if (!g_ovOn || !ovSectionKnown())
        return;

      const volatile CRITICAL_SECTION* cs = reinterpret_cast<const volatile CRITICAL_SECTION*>(0x011C3D84);
      DWORD owner = DWORD(reinterpret_cast<uintptr_t>(cs->OwningThread));
      DWORD self = GetCurrentThreadId();
      bool hit = owner != 0 && owner != self;
      LONG calls = InterlockedIncrement(&g_ovCalls);
      LONG hits = hit ? InterlockedIncrement(&g_ovHits) : g_ovHits;
      DWORD now = GetTickCount();
      bool logHit = false, logWin = false;
      std::string top;
      LONG winCalls = 0, winHits = 0;
      double winS = 0.0;

      AcquireSRWLockExclusive(&g_ovLock);

      if (!g_ovWinTick)
        g_ovWinTick = now;

      g_ovWinCalls++;

      if (hit) {
        g_ovWinHits++;
        logHit = g_ovLogged < 40;

        if (logHit)
          g_ovLogged++;

        // grouped by the text up to its first digit (the numbers of a call differ each time)
        char key[40] = { };
        const char* t = text ? text : "?";

        for (uint32_t i = 0; i + 1 < sizeof(key) && t[i] && !(t[i] >= '0' && t[i] <= '9'); i++)
          key[i] = t[i];

        uint32_t slot = 0, least = ~0u;

        for (uint32_t i = 0; i < 8; i++) {
          if (std::strcmp(g_ovNames[i].text, key) == 0) { slot = i; least = 0; break; }
          if (g_ovNames[i].count < least) { least = g_ovNames[i].count; slot = i; }
        }

        if (std::strcmp(g_ovNames[slot].text, key) != 0) {
          std::memcpy(g_ovNames[slot].text, key, sizeof(key));
          g_ovNames[slot].count = 0;
        }

        g_ovNames[slot].count++;
      }

      if (now - g_ovWinTick >= 5000) {
        logWin = true;
        winS = double(now - g_ovWinTick) / 1000.0;
        winCalls = g_ovWinCalls;
        winHits = g_ovWinHits;

        for (uint32_t i = 0; i < 8; i++) {
          if (g_ovNames[i].count)
            top += str::format(top.empty() ? "" : " | ", g_ovNames[i].text, " x", g_ovNames[i].count);

          g_ovNames[i] = OvName();
        }

        g_ovWinTick = now;
        g_ovWinCalls = 0;
        g_ovWinHits = 0;
      }

      ReleaseSRWLockExclusive(&g_ovLock);

      if (logHit)
        Logger::info(str::format("VR: Havok overlap: '", text ? text : "?", "' ran while the game's Havok step held its section (thread ", owner,
          ", this one ", self, ", frame ", g_frames, ") (#", hits, " of ", calls, " calls)"));

      if (logWin)
        Logger::info(str::format("VR: Stats havok_overlap: win=", winS, " calls=", winCalls, " during_step=", winHits, " total_calls=", calls,
          " total_during_step=", hits, " during_step_by_call=", top.empty() ? std::string("-") : top));
    }
  }


  void vrCrashPhysicsBegin(const char* text) {
    ovNote(text);   // 11/12 (havokdiag)
    PhysicsNote& n = g_physicsNote;
    n.running = 1;
    n.frame = g_frames;
    n.tick = GetTickCount();
    n.thread = GetCurrentThreadId();
    InterlockedIncrement(&g_physicsCalls);
    std::snprintf(n.text, sizeof(n.text), "%s", text ? text : "?");
  }


  void vrCrashPhysicsEnd() {
    g_physicsNote.running = 0;
  }


  void vrCrashHavokBody(uint32_t slot, uintptr_t body, uint32_t formId, const char* what) {
    if (slot >= std::size(g_ownHavok))
      return;

    OwnHavokBody& o = g_ownHavok[slot];
    o.what   = what;
    o.formId = formId;
    o.frame  = g_frames;
    o.tick   = GetTickCount();
    o.body   = body;
  }


  void vrCrashHavokBodyEvent(uintptr_t body, uint32_t formId, const char* what) {
    LONG slot = InterlockedIncrement(&g_havokEventNext) - 1;
    HavokBodyEvent& h = g_havokEvents[slot % 64];
    h.what   = nullptr;
    h.body   = body;
    h.formId = formId;
    h.frame  = g_frames;
    h.tick   = GetTickCount();
    h.what   = what;
  }


  void vrCrashHavokTouch(const char* what, uint32_t formId) {
    // 04/12: the same place (the text's pointer) on the same reference once a second at most, so a drag each frame does not fill the ring
    static const char* seenWhat[16] = { };
    static uint32_t    seenId[16]   = { };
    static DWORD       seenTick[16] = { };
    DWORD now = GetTickCount();
    uint32_t at = uint32_t((reinterpret_cast<uintptr_t>(what) >> 2) ^ formId ^ (formId >> 12)) % 16;

    InterlockedIncrement(&g_havokTouchCount);
    ovNote(what);   // 11/12 (havokdiag)

    if (seenWhat[at] == what && seenId[at] == formId && now - seenTick[at] < 1000)
      return;

    seenWhat[at] = what;
    seenId[at]   = formId;
    seenTick[at] = now;

    LONG slot = (InterlockedIncrement(&g_havokTouchNext) - 1) % 32;
    HavokTouch& t = g_havokTouches[slot < 0 ? slot + 32 : slot];
    t.frame  = g_frames;
    t.tick   = now;
    t.thread = GetCurrentThreadId();
    t.formId = formId;
    std::snprintf(t.text, sizeof(t.text), "%s", what ? what : "?");
  }


  void vrCrashTrace(const char* what, const char* detail) {
    // a repeated script (the same name) once each 10 s
    if (what && detail && what[0] == 's' && std::strcmp(what, "script") == 0) {
      static uint32_t seenHash[32] = { };
      static DWORD    seenTick[32] = { };
      uint32_t hash = 2166136261u;

      for (const char* c = detail; *c && c - detail < 200; c++)
        hash = (hash ^ uint8_t(*c)) * 16777619u;

      DWORD now = GetTickCount();
      uint32_t at = hash % 32;

      if (seenHash[at] == hash && now - seenTick[at] < 10000)
        return;

      seenHash[at] = hash;
      seenTick[at] = now;
    }

    LONG slot = (InterlockedIncrement(&g_traceNext) - 1) % TraceCount;
    TraceEntry& e = g_trace[slot < 0 ? slot + TraceCount : slot];
    e.frame = g_frames;
    e.tick = GetTickCount();
    std::snprintf(e.text, sizeof(e.text), "%s%s%s", what ? what : "", detail ? ": " : "", detail ? detail : "");

    for (char* c = e.text; *c; c++) {
      if (*c == '\n' || *c == '\r')
        *c = ' ';
    }

    // 06/12 (crash 0x00DD80E5): the scene actions kept apart too (not the scripts and the desktop lines that fill the ring above)
    if (what && std::strcmp(what, "script") != 0 && std::strcmp(what, "desktop") != 0) {
      LONG o = (InterlockedIncrement(&g_objTraceNext) - 1) % 64;
      TraceEntry& t = g_objTrace[o < 0 ? o + 64 : o];
      t.frame = e.frame;
      t.tick = e.tick;
      std::memcpy(t.text, e.text, sizeof(t.text));
    }
  }


  void vrCrashProjectileWrite(const char* what, uintptr_t projectile, uint32_t formId) {
    if (!projectile)
      return;

    const DWORD now = GetTickCount();
    AcquireSRWLockExclusive(&g_projWriteLock);
    ProjWrite* slot = nullptr;

    for (ProjWrite& w : g_projWrites) {
      if (w.p == projectile && w.id == formId && w.what == what) {
        slot = &w;
        break;
      }
    }

    if (!slot) {
      slot = &g_projWrites[g_projWriteNext++ % 32];
      *slot = ProjWrite { projectile, formId, what, g_frames, now, now, 0 };
    }

    slot->last = now;
    slot->count++;
    ReleaseSRWLockExclusive(&g_projWriteLock);
  }


  namespace { void exitWatchFrame(); }   // 07/12 (perf0712), below

  void vrHangWatchFrame() {
    InterlockedIncrement(&g_frames);
    exitWatchFrame();   // 07/12 (perf0712): the last frame's time, the game thread's stack guarantee
    vrDesktopNoteFrame();
    vrDrivablesChuteGuardFrame();

    // 06/12 (crash 0x00DD80E5): the player's cell (player 0x011DEA3C, its cell +0x40; the cell's worldspace +0xC0), a change kept
    {
      uint32_t player = 0, cell = 0;

      if (peek32(0x011DEA3C, player) && player && peek32(player + 0x40, cell) && cell && cell != g_cellNow) {
        g_cellNow = cell;
        CellChange c = { g_frames, GetTickCount(), cell, 0, 0, 0 };
        peek32(cell + 0x0C, c.cellId);

        if (peek32(cell + 0xC0, c.world) && c.world)
          peek32(c.world + 0x0C, c.worldId);

        LONG at = (InterlockedIncrement(&g_cellChangeNext) - 1) % 8;
        g_cellChanges[at < 0 ? at + 8 : at] = c;
      }
    }

    if (g_watching)
      return;

    g_watching = true;

    // This thread, and its stack's base (the stack is read up to it)
    auto* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
    g_stackBase = reinterpret_cast<uintptr_t>(tib->StackBase);

    // 04/12: the game's thread's id, for the script runner guard's count
    g_gameThreadId = GetCurrentThreadId();

    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_gameThread,
          THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
      return;

    if (HANDLE thread = CreateThread(nullptr, 0, &watchHangs, nullptr, 0, nullptr))
      CloseHandle(thread);
  }


  // 07/12 (perf0712; the session's end at 13:10:07: the d3d9 log and NVCoop's stopped mid-fight on full lines, no crash record, no hang
  // record (the process was gone within 4 s of its last frame), no WER event (a stack overflow gives none on this PC: 09/11, 20/11, 30/11),
  // no 'Exit:' line): how the process ends, written where it can be from inside:
  // - ExitProcess / exit() / _exit() (the C library's fatal paths, a plugin): the DLL's detach runs the C library's atexit list on the
  //   calling thread: that thread, the quit flag and the calls on its stack go to fnvvr_crash.log ('==== ... exit:'). Not written for
  //   TerminateProcess (our own 3 s end after a quit, logged as 'Exit:'; Task Manager; another program) nor a stack overflow the kernel ends.
  // - a stack overflow on the game's thread: SetThreadStackGuarantee keeps N KB for the exception's handling, so the crash record
  //   ('first chance' 0xC00000FD) has room to be written (the dispatch of the exception itself needs the stack it lacks)
  namespace {
    volatile DWORD g_lastFrameTick   = 0;
    volatile LONG  g_exitRecordOn    = 0;
    volatile LONG  g_exitRecordAdded = 0;
    volatile LONG  g_stackWantKb     = 0;    // d3d9.vrStackGuaranteeKb
    LONG           g_stackDoneKb     = -1;   // what was asked on the game's thread (-1: not yet)
    uint32_t       g_stackReserveKb  = 0;
    uint32_t       g_stackLoggedKb   = 0;
    uint32_t       g_stackFrames     = 0;
    ULONG          g_stackGuarantee  = 0;    // bytes, as the system has it

    // The calling thread's stack committed so far (NT_TIB StackLimit only moves down: the deepest use since the thread started)
    uint32_t stackUsedKb() {
      auto* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
      uintptr_t limit = reinterpret_cast<uintptr_t>(tib->StackLimit);
      uintptr_t base  = reinterpret_cast<uintptr_t>(tib->StackBase);
      return base > limit ? uint32_t((base - limit) >> 10) : 0;
    }

    uint32_t stackReservedKb() {
      auto* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
      MEMORY_BASIC_INFORMATION info = { };
      uintptr_t base = reinterpret_cast<uintptr_t>(tib->StackBase);

      if (!VirtualQuery(tib->StackLimit, &info, sizeof(info)) || !info.AllocationBase)
        return 0;

      return uint32_t((base - reinterpret_cast<uintptr_t>(info.AllocationBase)) >> 10);
    }

    // On the game's thread, once a frame (vrHangWatchFrame)
    void exitWatchFrame() {
      g_lastFrameTick = GetTickCount();
      LONG want = g_stackWantKb;

      if (want != g_stackDoneKb) {
        g_stackDoneKb = want;
        using GuaranteeFn = BOOL (WINAPI*)(PULONG);
        static GuaranteeFn guarantee = reinterpret_cast<GuaranteeFn>(
          reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadStackGuarantee")));
        ULONG before = 0;
        bool ok = false;

        if (guarantee) {
          ULONG size = 0;
          guarantee(&size);   // 0: asks the current one
          before = size;

          if (want > 0) {
            size = ULONG(want) * 1024u;
            ok = guarantee(&size) != 0;
          }

          size = 0;
          guarantee(&size);
          g_stackGuarantee = size;
        }

        g_stackReserveKb = stackReservedKb();
        g_stackLoggedKb  = stackUsedKb();
        Logger::info(str::format("VR: Exit watch: the game thread's stack guarantee ", want > 0 ? (ok ? "set" : "NOT set") : "left as it was",
          " (d3d9.vrStackGuaranteeKb ", want, "): ", g_stackGuarantee / 1024u, " KB now (", before / 1024u, " KB before); its stack ", g_stackReserveKb,
          " KB reserved, ", g_stackLoggedKb, " KB used at most so far"));
      }

      // the deepest use, logged as it grows by 64 KB (a growth towards the reservation's end shows a stack overflow coming)
      if (++g_stackFrames % 900 == 0) {
        uint32_t used = stackUsedKb();

        if (used >= g_stackLoggedKb + 64) {
          g_stackLoggedKb = used;
          Logger::info(str::format("VR: Exit watch: the game thread's stack used ", used, " KB at most so far, of ", g_stackReserveKb,
            " KB reserved (", g_stackGuarantee / 1024u, " KB of it kept for a stack overflow's record)"));
        }
      }
    }

    // The C library's atexit list, run by the DLL's detach on the thread that called ExitProcess (every other thread already ended):
    // no lock, no heap, no logger (a thread gone may hold them); the file written as write() does
    void exitRecord() {
      if (!g_exitRecordOn)
        return;

      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      char path[MAX_PATH] = { };
      const char* slash = std::strrchr(exe, '\\');
      std::snprintf(path, sizeof(path), "%.*sfnvvr_crash.log", slash ? int(slash - exe + 1) : 0, exe);
      HANDLE before = g_file;
      g_file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (g_file == INVALID_HANDLE_VALUE) {
        g_file = before;
        return;
      }

      char line[512];
      SYSTEMTIME now;
      GetLocalTime(&now);
      const DWORD self = GetCurrentThreadId();
      const bool quitting = gameQuitting();
      const DWORD last = g_lastFrameTick;

      std::snprintf(line, sizeof(line), "\r\n==== %04u-%02u-%02u %02u:%02u:%02u exit: the process ends through ExitProcess / exit() (the DLL's detach), %s\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
        quitting ? "the game's quit flag set (a quit from the game)" : "the game's quit flag NOT set (not the game's own quit: who called it is below)");
      put(line);
      std::snprintf(line, sizeof(line), "  thread %lu (%s); frames %ld, the last %lu ms ago; the game thread's stack used %lu KB at most of %lu KB (guarantee %lu KB)\r\n",
        static_cast<unsigned long>(self), self == g_gameThreadId ? "the game's thread" : "not the game's thread", static_cast<long>(g_frames),
        static_cast<unsigned long>(last ? GetTickCount() - last : 0), static_cast<unsigned long>(g_stackLoggedKb),
        static_cast<unsigned long>(g_stackReserveKb), static_cast<unsigned long>(g_stackGuarantee / 1024u));
      put(line);
      putMemory(&put);

#ifdef _M_IX86
      // The calls on this thread's stack (the detach's own first: the loader, the C library; then ExitProcess and who called it)
      put("  the calls on its stack (from here up):\r\n");
      auto* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
      volatile uintptr_t here = 0;
      uintptr_t top  = reinterpret_cast<uintptr_t>(&here);
      uintptr_t base = reinterpret_cast<uintptr_t>(tib->StackBase);
      uint32_t found = 0;

      for (uintptr_t p = top & ~uintptr_t(3); p + 4 <= base && p < top + 0x10000 && found < 96; p += 4) {
        uintptr_t value = *reinterpret_cast<const uintptr_t*>(p);
        char at[256];

        if (value < 0x10000 || !isCode(value) || !where(value, at, sizeof(at)))
          continue;

        std::snprintf(line, sizeof(line), "  [esp+0x%04lX] %s\r\n", static_cast<unsigned long>(p - top), at);
        put(line);
        found++;
      }
#endif

      FlushFileBuffers(g_file);
      CloseHandle(g_file);
      g_file = before;
    }
  }


  void vrExitWatchConfigure(bool record, int32_t stackGuaranteeKb) {
    g_exitRecordOn = record ? 1 : 0;
    g_stackWantKb  = std::max<int32_t>(0, std::min<int32_t>(stackGuaranteeKb, 256));

    if (record && InterlockedExchange(&g_exitRecordAdded, 1) == 0)
      std::atexit(&exitRecord);

    Logger::info(str::format("VR: Exit watch: an end through ExitProcess / exit() written to fnvvr_crash.log ", record ? "ON" : "off",
      " (d3d9.vrExitRecord); the game thread's stack kept for a stack overflow's record: ", int32_t(g_stackWantKb), " KB (d3d9.vrStackGuaranteeKb; 0 = the system's)"));
  }


  namespace {
    // 02/11 (three closes at FalloutNV.exe+0xAC7C62, exception 0xC0000417, none in this log: the C library's invalid
    // parameter, which ends the process at once): its handler call (in _invalid_parameter_noinfo, 0xEC7C5D) taken
    // over: the code addresses on the stack written here (who asked), then it returns, the C function then returning
    // its error as it does with a handler that returns, the game going on
    constexpr uintptr_t InvalidParameterCall   = 0x00EC7C5D;
    constexpr uintptr_t InvalidParameterTarget = 0x00EC7C30;
    LONG g_invalidParameters = 0;

    // 06/11 (crash at FalloutNV.exe+0x25B2B2, in every session since the mods were deployed; the C library's "invalid
    // parameter" each time before it): BSFaceGenModel::ApplyMorphs 0x0065A970, its last loop goes past the end of a morph's
    // vertices when a mod's head part has more vertices than its .egm. Its three reads; the loop's way out; the model at
    // [ebp-0x114], its geometry model at +8, whose first field is the .egm's name
    // The .egm named in the log, each one once
    void nameFaceGenFile(uintptr_t ebp) {
      static char seen[8][160] = { };

      if (!ebp || !VrGameMemory::readable(ebp - 0x114, 4))
        return;

      uintptr_t model = *reinterpret_cast<const uintptr_t*>(ebp - 0x114);

      if (!model || !VrGameMemory::readable(model + 8, 4))
        return;

      uintptr_t geometry = *reinterpret_cast<const uintptr_t*>(model + 8);

      if (!geometry || !VrGameMemory::readable(geometry, 4))
        return;

      const char* name = *reinterpret_cast<const char* const*>(geometry);

      if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 16))
        return;

      char text[160] = { };
      std::strncpy(text, name, sizeof(text) - 1);

      for (auto& s : seen) {
        if (!std::strcmp(s, text))
          return;

        if (!s[0]) {
          std::strcpy(s, text);

          if (g_file == INVALID_HANDLE_VALUE)
            open();

          if (g_file != INVALID_HANDLE_VALUE) {
            char line[256];
            std::snprintf(line, sizeof(line), "\r\n==== a head part with more vertices than its morphs (a mod's mesh and .egm do not match): %s\r\n", text);
            put(line);
          }

          return;
        }
      }
    }

    void __cdecl invalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
      LONG n = InterlockedIncrement(&g_invalidParameters);

      // Called through the morph's iterator: its frame's saved ebp just before the way back into ApplyMorphs
      {
        auto* from = static_cast<const uintptr_t*>(__builtin_frame_address(0));

        for (uint32_t i = 1; i < 0x30; i++) {
          if (faceGenRead(from[i])) {
            nameFaceGenFile(from[i - 1]);
            break;
          }
        }
      }

      if (n > 20)
        return;

      if (g_file == INVALID_HANDLE_VALUE)
        open();

      if (g_file == INVALID_HANDLE_VALUE)
        return;

      SYSTEMTIME t;
      GetLocalTime(&t);
      char line[256];
      std::snprintf(line, sizeof(line), "\r\n==== %04u-%02u-%02u %02u:%02u:%02u invalid parameter in the C library (#%ld): "
        "returned instead of closing the game, asked from:\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
        static_cast<long>(n));
      put(line);

      auto* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
      auto* sp  = static_cast<const uintptr_t*>(__builtin_frame_address(0));
      auto  top = reinterpret_cast<const uintptr_t*>(tib->StackBase);
      uint32_t shown = 0;

      for (uint32_t i = 0; sp + i < top && i < 0x400 && shown < 24; i++) {
        uintptr_t v = sp[i];
        char at[200];

        if (isCode(v) && where(v, at, sizeof(at))) {
          std::snprintf(line, sizeof(line), "  [esp+0x%04lX] %s\r\n", static_cast<unsigned long>(i * 4), at);
          put(line);
          shown++;
        }
      }
    }
  }


  void vrInstallCrashLog() {
    if (g_installed)
      return;

    g_installed = true;
    g_previous  = SetUnhandledExceptionFilter(&filter);
    AddVectoredExceptionHandler(1, &first);

    // 02/11: the C library's invalid parameter no longer closes the game (see invalidParameter)
    VrGameMemory::redirectCall(InvalidParameterCall, InvalidParameterTarget, reinterpret_cast<const void*>(&invalidParameter));

    // 02/12: who used the shared script runner (see InitCall)
    placeInitActionListRecord();
  }


  void vrScriptRunnerGuardConfigure(bool on) {
    g_runnerGuardOn = on ? 1 : 0;

    // 04/12 b (log 144f: a false 'NOT installed'): the key is read (vr_system.cpp, before `new VrSystem`) BEFORE the hooks are placed
    // (vrInstallCrashLog in VrSystem's constructor); the guard itself was on from the hooks' placing (the flag already 1), only the
    // line was wrong. Now the line is written once both have happened, whichever comes last
    InterlockedExchange(&g_runnerGuardConfigured, 1);
    logScriptRunnerGuardState();
  }



  // 04/12 (crash 19:19:05 at 0x009F8099, AI thread 1; study in fnv-re\crash-0x9F8099.md): SpectatorPackage::Update called the vtable of
  // a threat's source actor already freed (vtable 0, flags Deleted + Disabled, FF001470, a New Vegas Drivables driver, base 0017B586).
  // The game cleans a spectator's threats when an actor goes (ProcessLists::NullOutTargetRef 0x0096F600 -> SpectatorPackage::
  // HandleDeletedActor 0x009F8420) only if the spectator's CURRENT package is the spectator one and he is not fleeing; otherwise the
  // dead pointer stays. The guard: HighProcess::ProcessObserveCombat (0x008DB810, the only user of the threat list, through its vtable
  // slot 0x01087B0C) first looks at each threat's source and target; one that is not a live actor (its vtable not Character 0x01086A6C,
  // Creature 0x010870AC or PlayerCharacter 0x0108AA3C, all three proven by the executable's RTTI) is handed to the game's own
  // HandleDeletedActor, which only compares pointers (never reads the actor) and does what the game does: the entry with it as source
  // removed, the target cleared where it is the target. d3d9.vrSpectatorGuard (default True)
  namespace {

    constexpr uintptr_t ObserveCombatSlot        = 0x01087B0C;   // HighProcess vtable (0x01087864) + 0x2A8
    constexpr uintptr_t ObserveCombatFunction    = 0x008DB810;   // HighProcess::ProcessObserveCombat, __thiscall (process; actor), ret 4
    constexpr uintptr_t SpectatorHandleDeleted   = 0x009F8420;   // SpectatorPackage::HandleDeletedActor, __thiscall (package; actor), ret 4
    constexpr uintptr_t SpectatorThreatGetAt     = 0x009F8A80;   // BSSimpleArray<SpectatorThreatInfo,1024>::GetAt, __thiscall (array; index), ret 4
    constexpr uint32_t  ProcessCurrentPackageAt  = 0x27C;        // the process's vtable: its current package (as 0x008DB84C does)
    constexpr uint32_t  PackageTypeAt            = 0x20;         // TESPackage's type byte (0x0041CA90)
    constexpr uint8_t   PackageTypeSpectator     = 0x18;
    constexpr uint32_t  SpectatorThreatsAt       = 0xA0;         // the package's BSSimpleArray<SpectatorThreatInfo,1024>
    constexpr uintptr_t SpectatorThreatsVtable   = 0x01093980;   // its vtable (RTTI .?AV?$BSSimpleArray@VSpectatorThreatInfo@@$0EAA@@@)
    constexpr uint32_t  SpectatorThreatsSizeAt   = 0x08;         // its size (0x0044DDC0)
    constexpr uintptr_t ActorVtables[3]          = { 0x01086A6C, 0x010870AC, 0x0108AA3C };   // Character, Creature, PlayerCharacter

    using ObserveCombatFn   = void (__fastcall*)(void* process, void* unused, void* actor);
    using HandleDeletedFn   = void (__fastcall*)(void* package, void* unused, void* actor);
    using ThreatGetAtFn     = uint8_t* (__fastcall*)(void* threats, void* unused, uint32_t index);

    volatile LONG      g_spectatorGuardOn      = 0;
    volatile uintptr_t g_observeCombatPrevious = 0;   // what the slot held: the game's function, or a plugin's over it
    volatile LONG      g_spectatorRemoved      = 0;   // dead threat pointers handed to the game's cleanup in the session

    bool spectatorReadable(uintptr_t address, size_t size) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!address || !VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT
       || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;

      return address + size >= address && address + size <= reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
    }

    bool spectatorLiveActor(uintptr_t actor) {
      if (!spectatorReadable(actor, 0x10))
        return false;

      uintptr_t vtable = *reinterpret_cast<const volatile uintptr_t*>(actor);
      return vtable == ActorVtables[0] || vtable == ActorVtables[1] || vtable == ActorVtables[2];
    }

    uint32_t spectatorFormId(uintptr_t form) {
      return spectatorReadable(form, 0x10) ? *reinterpret_cast<const volatile uint32_t*>(form + 0xC) : 0;
    }

    // The spectator's threats looked at; a dead source or target handed to the game's HandleDeletedActor (it changes the array: look again)
    void spectatorCleanThreats(uint8_t* process, uint8_t* owner) {
      if (!spectatorReadable(uintptr_t(process), 4))
        return;

      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(process);

      if (!spectatorReadable(vtable + ProcessCurrentPackageAt, 4))
        return;

      using CurrentPackageFn = uint8_t* (__fastcall*)(void* process, void* unused);
      uint8_t* package = reinterpret_cast<CurrentPackageFn>(*reinterpret_cast<const uintptr_t*>(vtable + ProcessCurrentPackageAt))(process, nullptr);

      if (!package || !spectatorReadable(uintptr_t(package), SpectatorThreatsAt + 0x10)
       || package[PackageTypeAt] != PackageTypeSpectator
       || *reinterpret_cast<const uintptr_t*>(package + SpectatorThreatsAt) != SpectatorThreatsVtable)
        return;

      void* threats = package + SpectatorThreatsAt;

      for (uint32_t pass = 0; pass < 64; pass++) {
        uint32_t  size = *reinterpret_cast<const uint32_t*>(package + SpectatorThreatsAt + SpectatorThreatsSizeAt);
        uintptr_t dead = 0;
        bool      asSource = false;

        for (uint32_t i = 0; i < size && i < 1024 && !dead; i++) {
          uint8_t* entry = reinterpret_cast<ThreatGetAtFn>(SpectatorThreatGetAt)(threats, nullptr, i);

          if (!entry)
            continue;

          uintptr_t source = *reinterpret_cast<const uintptr_t*>(entry);
          uintptr_t target = *reinterpret_cast<const uintptr_t*>(entry + 4);

          if (source && !spectatorLiveActor(source))
            dead = source, asSource = true;
          else if (target && !spectatorLiveActor(target))
            dead = target;
        }

        if (!dead)
          return;

        LONG n = InterlockedIncrement(&g_spectatorRemoved);
        uint32_t deadVtable = spectatorReadable(dead, 4) ? *reinterpret_cast<const volatile uint32_t*>(dead) : 0xFFFFFFFFu;

        if (n <= 5 || n % 50 == 0)
          Logger::warn(str::format("VR: Spectator guard: a dead actor in a spectator's threats (", asSource ? "the source" : "the target",
            ", 0x", std::hex, dead, ", its form id ", spectatorFormId(dead), " as the memory still says, vtable ", deadVtable,
            "): handed to the game's SpectatorPackage::HandleDeletedActor; the spectator ", spectatorFormId(uintptr_t(owner)),
            ", his package ", spectatorFormId(uintptr_t(package)), std::dec, ", thread ", GetCurrentThreadId(), "; ", n,
            " in the session (d3d9.vrSpectatorGuard; the crash it stops: 0x9f8099)"));

        reinterpret_cast<HandleDeletedFn>(SpectatorHandleDeleted)(package, nullptr, reinterpret_cast<void*>(dead));
      }
    }

    __attribute__((noinline))
    void __fastcall observeCombatGuarded(void* process, void* unused, void* actor) {
      if (g_spectatorGuardOn)
        spectatorCleanThreats(reinterpret_cast<uint8_t*>(process), reinterpret_cast<uint8_t*>(actor));

      reinterpret_cast<ObserveCombatFn>(g_observeCombatPrevious)(process, nullptr, actor);
    }

  }


  void vrSpectatorGuardConfigure(bool on) {
    static volatile LONG configured = 0;

    if (InterlockedExchange(&configured, 1))
      return;

    if (!on) {
      Logger::info("VR: Spectator guard off (d3d9.vrSpectatorGuard False): a spectator's threats are used as the game leaves them (the crash at 0x9f8099)");
      return;
    }

    uintptr_t previous = 0;

    if (!VrGameMemory::redirectVirtualChained(ObserveCombatSlot, ObserveCombatFunction,
        reinterpret_cast<const void*>(&observeCombatGuarded), &previous) || !previous) {
      Logger::warn(str::format("VR: Spectator guard NOT installed: HighProcess::ProcessObserveCombat's vtable slot 0x", std::hex, ObserveCombatSlot,
        " holds 0x", spectatorReadable(ObserveCombatSlot, 4) ? *reinterpret_cast<const uintptr_t*>(ObserveCombatSlot) : 0,
        std::dec, " (not the game's 0x8db810 nor a module's code)"));
      return;
    }

    g_observeCombatPrevious = previous;
    g_spectatorGuardOn      = 1;
    Logger::info(str::format("VR: Spectator guard installed (d3d9.vrSpectatorGuard True): HighProcess::ProcessObserveCombat (slot 0x", std::hex,
      ObserveCombatSlot, ", was 0x", previous, std::dec, previous != ObserveCombatFunction ? ", a plugin's: chained" : ", the game's",
      ") first hands a spectator's dead threat actors (not a live Character / Creature / PlayerCharacter) to the game's "
      "SpectatorPackage::HandleDeletedActor (the crash at 0x9f8099)"));
  }



  // 05/12 (crash 01:06:45 at NewVegasDrivables.dll+0x343B18; study in fnv-re\crash-drivables-343B18.md): the mod's ReleaseParachute
  // (run EVERY frame while the player is dying or dead) finds its canopy node "DrvChuteCanopy" with BSUtilities::GetObjectByName
  // (0x004AAE30 -> 0x00C4B310), which first asks the skeleton's NiControllerManager palette (raw pointers, refilled with every named
  // node by Animation::ReloadTargets) and only then the scene. The canopy, hung on the skeleton while the palette was refilled, stays
  // in it after the mod detached and freed it: the next frames got the freed node, and its reused memory's "parent" was called. The
  // guard: the mod's two calls of 0x004AAE30 for "DrvChuteCanopy" (ReleaseParachute +0x343B00, SpliceCanopy +0x345F35, both
  // `mov eax, 0x4AAE30; call eax`) get our function as the immediate (only when NewVegasDrivables.dll is loaded and the bytes are
  // exactly the expected ones): it looks in the scene only (what 0x00C4B310 does when the palette has no entry) and, where the palette
  // holds another pointer for the name, sets the palette to the scene's answer (SetAVObject(name, NULL) = the entry removed).
  // d3d9.vrDrivablesChuteGuard (default True)
  namespace {

    constexpr uintptr_t GetObjectByNameCdecl     = 0x004AAE30;   // BSUtilities::GetObjectByName(root, name), cdecl (what the mod calls)
    constexpr uintptr_t NiControllerManagerRtti  = 0x011F36AC;   // the RTTI 0x00C4B348 asks the node's controllers for
    constexpr uintptr_t ObjectGetController      = 0x00A5C570;   // NiObjectNET::GetController, __thiscall (object; rtti), ret 4
    constexpr uintptr_t GlobalStringAdd          = 0x00A5B690;   // NiGlobalStringTable::AddString(const char*), cdecl, the handle
    constexpr uintptr_t GlobalStringEmpty        = 0x0109B220;   // the empty string's handle (never released)
    constexpr uint32_t  ManagerPaletteAt         = 0x78;         // NiControllerManager's NiAVObjectPalette (0x00C4B387)
    constexpr uint32_t  PaletteGetAt             = 0x8C;         // its vtable: GetAVObject(const NiFixedString&) (0x00A2EE00), ret 4
    constexpr uint32_t  PaletteSetAt             = 0x90;         // SetAVObject(const NiFixedString&, NiAVObject*) (0x00A2EE40), ret 8
    constexpr uint32_t  NodeGetObjectByNameAt    = 0x9C;         // NiAVObject's vtable: the scene search (0x00C4B3F6)

    constexpr uint32_t  ChuteNameRva             = 0x0060AFA8;   // "DrvChuteCanopy" in NewVegasDrivables.dll (preferred base 0x10000000)

    struct ChuteSite {
      const char* what;
      uint32_t    pushRva;     // `push offset "DrvChuteCanopy"`; the root pushed next; then `mov eax, 0x4AAE30; call eax; add esp, 8`
      uint8_t     rootPush;    // 0x50 push eax / 0x56 push esi
    };

    constexpr ChuteSite ChuteSites[2] = {
      { "ReleaseParachute", 0x00343AFA, 0x50 },
      { "SpliceCanopy",     0x00345F2F, 0x56 },
    };

    using GetControllerFn = uint8_t* (__fastcall*)(void* object, void* unused, uintptr_t rtti);
    using AddStringFn     = char* (__cdecl*)(const char* text);
    using PaletteGetFn    = uint8_t* (__fastcall*)(void* palette, void* unused, char** name);
    using PaletteSetFn    = void (__fastcall*)(void* palette, void* unused, char** name, void* object);
    using NodeByNameFn    = uint8_t* (__fastcall*)(void* node, void* unused, char** name);

    volatile LONG g_chuteGuardWanted  = 0;   // the key True: installed when the mod is loaded
    volatile LONG g_chuteGuardDone    = 0;   // tried with the mod loaded (installed or skipped)
    volatile LONG g_chuteGuardFrames  = 0;
    volatile LONG g_chuteStaleFixed   = 0;   // palette entries that were not the scene's node, in the session

    __attribute__((noinline))
    uint8_t* __cdecl chuteGetObjectByName(uint8_t* root, const char* name) {
      if (!root || !name)
        return nullptr;

      char* handle = reinterpret_cast<AddStringFn>(GlobalStringAdd)(name);

      // The scene's answer (the game's own search, as 0x00C4B310 does after the palette)
      uintptr_t rootVtable = *reinterpret_cast<const uintptr_t*>(root);
      uint8_t* object = reinterpret_cast<NodeByNameFn>(*reinterpret_cast<const uintptr_t*>(rootVtable + NodeGetObjectByNameAt))(root, nullptr, &handle);

      // The palette's: only compared (a hash lookup, the pointer never read); set to the scene's when it differs
      if (uint8_t* manager = reinterpret_cast<GetControllerFn>(ObjectGetController)(root, nullptr, NiControllerManagerRtti)) {
        if (uint8_t* palette = *reinterpret_cast<uint8_t* const*>(manager + ManagerPaletteAt)) {
          uintptr_t paletteVtable = *reinterpret_cast<const uintptr_t*>(palette);
          uint8_t* listed = reinterpret_cast<PaletteGetFn>(*reinterpret_cast<const uintptr_t*>(paletteVtable + PaletteGetAt))(palette, nullptr, &handle);

          if (listed && listed != object) {
            reinterpret_cast<PaletteSetFn>(*reinterpret_cast<const uintptr_t*>(paletteVtable + PaletteSetAt))(palette, nullptr, &handle, object);

            LONG n = InterlockedIncrement(&g_chuteStaleFixed);

            if (n <= 20 || n % 100 == 0)
              Logger::warn(str::format("VR: Drivables chute guard: the skeleton's animation palette held a stale \"", name, "\" (0x", std::hex,
                uintptr_t(listed), ", the scene has ", object ? str::format("0x", std::hex, uintptr_t(object)) : std::string("none"), std::dec, "): ",
                object ? "set to the scene's node" : "entry removed", "; the mod gets the scene's answer; ", n,
                " in the session (d3d9.vrDrivablesChuteGuard; the crash it stops: NewVegasDrivables.dll+0x343b18)"));
          }
        }
      }

      if (handle && handle != *reinterpret_cast<char* const*>(GlobalStringEmpty))
        InterlockedDecrement(reinterpret_cast<volatile LONG*>(handle - 8));

      return object;
    }

    void chuteGuardTryInstall(bool fromConfigure) {
      if (!g_chuteGuardWanted || g_chuteGuardDone)
        return;

      HMODULE module = GetModuleHandleA("NewVegasDrivables.dll");

      if (!module) {
        if (fromConfigure)
          Logger::info("VR: Drivables chute guard waiting: NewVegasDrivables.dll not loaded yet (looked for again every 120 frames)");
        return;
      }

      if (InterlockedExchange(&g_chuteGuardDone, 1))
        return;

      uintptr_t base = reinterpret_cast<uintptr_t>(module);
      uintptr_t nameAt = base + ChuteNameRva;
      static const char chuteName[] = "DrvChuteCanopy";

      if (!VrGameMemory::matchesExact(nameAt, reinterpret_cast<const uint8_t*>(chuteName), sizeof(chuteName))) {
        Logger::warn(str::format("VR: Drivables chute guard NOT installed: NewVegasDrivables.dll at 0x", std::hex, base,
          " has no \"DrvChuteCanopy\" at +0x", ChuteNameRva, std::dec, " (another version of the mod: both sites skipped)"));
        return;
      }

      uint32_t wrapper = uint32_t(reinterpret_cast<uintptr_t>(&chuteGetObjectByName));
      uint32_t installed = 0;

      for (const ChuteSite& site : ChuteSites) {
        uintptr_t at = base + site.pushRva;

        // 68 <name> <push root> B8 30 AE 4A 00 FF D0 83 C4 08
        uint8_t expected[16] = { 0x68, 0, 0, 0, 0, site.rootPush, 0xB8, 0, 0, 0, 0, 0xFF, 0xD0, 0x83, 0xC4, 0x08 };
        uint32_t name32 = uint32_t(nameAt);
        uint32_t game32 = uint32_t(GetObjectByNameCdecl);
        std::memcpy(expected + 1, &name32, 4);
        std::memcpy(expected + 7, &game32, 4);

        bool matched = VrGameMemory::matchesExact(at, expected, sizeof(expected));
        bool patched = false;

        if (matched) {
          uint8_t oldCall[5] = { 0xB8, 0, 0, 0, 0 };
          uint8_t newCall[5] = { 0xB8, 0, 0, 0, 0 };
          std::memcpy(oldCall + 1, &game32, 4);
          std::memcpy(newCall + 1, &wrapper, 4);
          patched = VrGameMemory::replaceBytes(at + 6, oldCall, newCall, sizeof(newCall));
        }

        if (patched)
          installed++;

        Logger::info(str::format("VR: Drivables chute guard, ", site.what, " (NewVegasDrivables.dll+0x", std::hex, site.pushRva + 6,
          ", at 0x", at + 6, "): bytes ", matched ? "match" : "DO NOT match (skipped)", matched ? (patched ? ", patched" : ", NOT patched (the write failed)") : "",
          std::dec));
      }

      if (installed)
        Logger::info(str::format("VR: Drivables chute guard installed (d3d9.vrDrivablesChuteGuard True) at ", installed,
          " of 2 sites: the mod's \"DrvChuteCanopy\" lookups search the scene only, and a stale palette entry is replaced (the crash at "
          "NewVegasDrivables.dll+0x343b18)"));
      else
        Logger::warn("VR: Drivables chute guard NOT installed: no site had the expected bytes");
    }

  }


  void vrDrivablesChuteGuardConfigure(bool on) {
    static volatile LONG configured = 0;

    if (InterlockedExchange(&configured, 1))
      return;

    if (!on) {
      Logger::info("VR: Drivables chute guard off (d3d9.vrDrivablesChuteGuard False): the mod's canopy lookups go through the animation palette "
        "(the crash at NewVegasDrivables.dll+0x343b18)");
      return;
    }

    InterlockedExchange(&g_chuteGuardWanted, 1);
    chuteGuardTryInstall(true);
  }


  void vrDrivablesChuteGuardFrame() {
    if (!g_chuteGuardWanted || g_chuteGuardDone)
      return;

    if (InterlockedIncrement(&g_chuteGuardFrames) % 120 == 0)
      chuteGuardTryInstall(false);
  }



  // 05/12 (crash 01:53:52 at 0x00B70975; study in fnv-re\crash-B70975.md): BSShaderLightingProperty::SetLight1x2x (0x00B70820, cdecl
  // (index, ShadowSceneLight*, darkness)) was given a light already freed (a first-person skinned mesh's list still had it; its memory a
  // sound's by then): the light's NiLight (+0xF8) read 0, and the game reads its +0xC4 without a test. The guard: its two calls (ShadowLightShader::
  // InitPass 0x00B78B60, the pass in EBP; BSShaderLightingProperty::SetLight 0x00B713AF) go through a thunk; a light that is not readable, or
  // whose vtable is not ShadowSceneLight's (0x010B7EB8: written by its constructor 0x00B9FDA0, slot 0 its scalar deleting destructor
  // 0x00BA00E0, size 0x250; the class has no RTTI; its destructor leaves NiRefObject's 0x0101DCE4), or not ambient (+0xF4 0) with no
  // NiLight (+0xF8 0), is given as NULL: the game's own 'no light' path (0x00B7083C: that slot's colour set to the default, return).
  // d3d9.vrStaleLightGuard (default True)
  extern "C" void __cdecl vrStaleLightCheck(uint32_t index, uint8_t* light, uint32_t darkness, uintptr_t pass, uint32_t site);
  extern "C" void vrStaleLightThunkInitPass();
  extern "C" void vrStaleLightThunkSetLight();

  // At entry: [esp] the return, [esp+4] index, [esp+8] light, [esp+0xC] darkness (cdecl, the caller pops 0xC). Pushed: the site, the
  // context (InitPass: EBP = its BSRenderPass; SetLight: none), then darkness, light and index again (each 0x14 up after the pushes before)
  asm(
    ".text\n"
    ".globl _vrStaleLightThunkInitPass\n"
    "_vrStaleLightThunkInitPass:\n"
    "  pushl $0\n"
    "  pushl %ebp\n"
    "  pushl 0x14(%esp)\n"
    "  pushl 0x14(%esp)\n"
    "  pushl 0x14(%esp)\n"
    "  call _vrStaleLightCheck\n"
    "  addl $0x14, %esp\n"
    "  ret\n"
    ".globl _vrStaleLightThunkSetLight\n"
    "_vrStaleLightThunkSetLight:\n"
    "  pushl $1\n"
    "  pushl $0\n"
    "  pushl 0x14(%esp)\n"
    "  pushl 0x14(%esp)\n"
    "  pushl 0x14(%esp)\n"
    "  call _vrStaleLightCheck\n"
    "  addl $0x14, %esp\n"
    "  ret\n");

  namespace {

    constexpr uintptr_t SetLight1x2x           = 0x00B70820;   // BSShaderLightingProperty::SetLight1x2x, cdecl (index, light, darkness)
    constexpr uintptr_t ShadowSceneLightVtable = 0x010B7EB8;
    constexpr uint32_t  SceneLightAmbientAt    = 0xF4;         // bAmbientLight (0x00B70886)
    constexpr uint32_t  SceneLightNiLightAt    = 0xF8;         // spLight (0x00B70880)
    constexpr uint32_t  SceneLightSize         = 0x250;

    struct StaleLightSite {
      const char* what;
      uintptr_t   at;          // the context bytes' start
      uintptr_t   call;        // the E8 call of SetLight1x2x
      uint8_t     bytes[16];
      uint32_t    size;
    };

    const StaleLightSite StaleLightSites[2] = {
      // push ecx; fstp [esp]; push edi; push esi; call 0xB70820; movzx eax, word [ebp+4]
      { "ShadowLightShader::InitPass", 0x00B78B5A, 0x00B78B60,
        { 0x51, 0xD9, 0x1C, 0x24, 0x57, 0x56, 0xE8, 0xBB, 0x7C, 0xFF, 0xFF, 0x0F, 0xB7, 0x45, 0x04 }, 15 },
      // push edx; push eax; call 0xB70820; add esp, 0xC; ret
      { "BSShaderLightingProperty::SetLight", 0x00B713AD, 0x00B713AF,
        { 0x52, 0x50, 0xE8, 0x6C, 0xF4, 0xFF, 0xFF, 0x83, 0xC4, 0x0C, 0xC3 }, 11 },
    };

    using SetLight1x2xFn = void (__cdecl*)(uint32_t index, void* light, float darkness);

    volatile LONG g_staleLightOn   = 0;
    volatile LONG g_staleLightHits = 0;

    // 05/12 (perf-0512): d3d9.vrStaleLightFastCheck; the checks and the readability tests counted and timed (game's thread, plain counters)
    volatile LONG g_staleFast       = 1;
    uint64_t      g_staleChecks     = 0;
    uint64_t      g_staleReads      = 0;
    int64_t       g_staleReadTicks  = 0;

    // The last readable regions seen by this thread in this frame (the lights sit in a few heap blocks: one VirtualQuery for many lights)
    struct StaleLightRegion { uintptr_t start; uintptr_t end; LONG frame; };
    thread_local StaleLightRegion t_lightRegions[4] = { { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 } };
    thread_local uint32_t         t_lightRegionNext = 0;

    bool staleLightReadable(uintptr_t address, size_t size) {
      LONG frame = g_frames;

      if (!address || address + size < address)
        return false;

      for (const StaleLightRegion& r : t_lightRegions) {
        if (r.frame == frame && address >= r.start && address + size <= r.end)
          return true;
      }

      MEMORY_BASIC_INFORMATION info = { };
      LARGE_INTEGER queryFrom, queryTo;
      QueryPerformanceCounter(&queryFrom);
      SIZE_T queried = VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info));
      QueryPerformanceCounter(&queryTo);
      g_staleReads++;
      g_staleReadTicks += queryTo.QuadPart - queryFrom.QuadPart;

      if (!queried || info.State != MEM_COMMIT
       || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;

      uintptr_t start = reinterpret_cast<uintptr_t>(info.BaseAddress);
      uintptr_t end   = start + info.RegionSize;
      t_lightRegions[t_lightRegionNext++ % 4] = { start, end, frame };
      return address + size <= end;
    }

    // 05/12 (perf-0512, d3d9.vrStaleLightFastCheck): one test a light a frame, by copying it (ReadProcessMemory gives FALSE on a page that
    // cannot be read: no region walk, unlike VirtualQuery, 0.07-0.16 ms a call here). Stricter than the regions: each pointer itself, each frame
    struct StaleLightSeen { uintptr_t light; LONG frame; bool ok; };
    thread_local StaleLightSeen t_lightSeen[256] = { };

    bool staleLightReadableFast(uintptr_t address, size_t size) {
      LONG frame = g_frames;

      if (!address || address + size < address || size > SceneLightSize)
        return false;

      StaleLightSeen& seen = t_lightSeen[(address >> 4) & 255];

      if (seen.light == address && seen.frame == frame)
        return seen.ok;

      uint8_t copy[SceneLightSize];
      SIZE_T got = 0;
      LARGE_INTEGER readFrom, readTo;
      QueryPerformanceCounter(&readFrom);
      bool ok = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), copy, size, &got) && got == size;
      QueryPerformanceCounter(&readTo);
      g_staleReads++;
      g_staleReadTicks += readTo.QuadPart - readFrom.QuadPart;
      seen = { address, frame, ok };
      return ok;
    }

    // Every 1800 frames (the game's thread): the checks, the tests and their time, for the next log to prove the gain
    void staleLightStats() {
      static LONG from = -1;
      static LARGE_INTEGER frequency = { };
      LONG frame = g_frames;

      if (from < 0) {
        from = frame;
        QueryPerformanceFrequency(&frequency);
        return;
      }

      LONG frames = frame - from;

      if (frames < 1800)
        return;

      double ms = frequency.QuadPart ? double(g_staleReadTicks) * 1000.0 / double(frequency.QuadPart) : 0.0;
      Logger::info(str::format("VR: Stale light guard over ", frames, " frames: ", double(g_staleChecks) / frames, " lights checked a frame, ",
        double(g_staleReads) / frames, g_staleFast ? " read a frame (ReadProcessMemory, each light once a frame)" : " VirtualQuery a frame (4 regions a frame)",
        " in ", ms / frames, " ms a frame (", g_staleReads ? ms * 1000.0 / double(g_staleReads) : 0.0, " us each); ", g_staleLightHits,
        " given as NULL in the session (d3d9.vrStaleLightFastCheck ", g_staleFast ? "True" : "False", ")"));
      from = frame;
      g_staleChecks = 0;
      g_staleReads = 0;
      g_staleReadTicks = 0;
    }

    void staleLightLog(uint32_t index, uintptr_t light, uintptr_t vtable, uintptr_t niLight, uint8_t ambient, bool readable,
        uintptr_t pass, uint32_t site) {
      LONG n = InterlockedIncrement(&g_staleLightHits);
      vrStatsCount(VrStat::GuardsFired);   // 05/12 (perf-0512 round 2)
      vrStatsEvent("guard", str::format("which=stale_light count=", n));

      if (n > 10 && n % 100 != 0)
        return;

      // The pass's mesh and its name (InitPass's pass: +0 the geometry, +9 its light count); only on a hit, each read checked
      uintptr_t mesh = 0, meshVtable = 0, name = 0;
      std::string meshName = "?";
      uint32_t lights = 0;

      if (pass && VrGameMemory::readableNow(pass, 0x10)) {
        mesh   = *reinterpret_cast<const uintptr_t*>(pass);
        lights = *reinterpret_cast<const uint8_t*>(pass + 9);
      }

      if (mesh && VrGameMemory::readableNow(mesh, 0xC)) {
        meshVtable = *reinterpret_cast<const uintptr_t*>(mesh);
        name       = *reinterpret_cast<const uintptr_t*>(mesh + 8);

        if (name && VrGameMemory::readableNow(name, 1)) {
          char text[48] = { };
          for (uint32_t i = 0; i + 1 < sizeof(text) && VrGameMemory::readableNow(name + i, 1); i++) {
            char c = *reinterpret_cast<const char*>(name + i);
            if (!c) break;
            text[i] = (c >= 32 && c < 127) ? c : '?';
          }
          meshName = text;
        }
      }

      Logger::warn(str::format("VR: Stale light guard: ", StaleLightSites[site < 2 ? site : 0].what, " gave SetLight1x2x light #", index,
        " 0x", std::hex, light, readable ? str::format(", vtable 0x", vtable, vtable == ShadowSceneLightVtable ? " (ShadowSceneLight)" : " (NOT ShadowSceneLight)",
        ", ambient ", uint32_t(ambient), ", NiLight 0x", niLight) : std::string(", NOT readable"),
        "; the pass 0x", pass, " (", std::dec, lights, " lights), its mesh 0x", std::hex, mesh, " vtable 0x", meshVtable, std::dec, " '", meshName,
        "': given as NULL (the game's no-light path); ", n, " in the session (d3d9.vrStaleLightGuard; the crash it stops: 0xb70975)"));
    }

  }


  // used: only the thunks (asm) call it
  extern "C" __attribute__((used)) void __cdecl vrStaleLightCheck(uint32_t index, uint8_t* light, uint32_t darkness, uintptr_t pass, uint32_t site) {
    float dark;
    std::memcpy(&dark, &darkness, sizeof(dark));

    if (light && g_staleLightOn) {
      uintptr_t at = reinterpret_cast<uintptr_t>(light);
      g_staleChecks++;
      staleLightStats();
      bool readable = g_staleFast ? staleLightReadableFast(at, SceneLightSize) : staleLightReadable(at, SceneLightSize);
      uintptr_t vtable = readable ? *reinterpret_cast<const uintptr_t*>(light) : 0;
      uint8_t ambient = readable ? light[SceneLightAmbientAt] : 0;
      uintptr_t niLight = readable ? *reinterpret_cast<const uintptr_t*>(light + SceneLightNiLightAt) : 0;

      if (!readable || vtable != ShadowSceneLightVtable || (!ambient && !niLight)) {
        staleLightLog(index, at, vtable, niLight, ambient, readable, pass, site);
        light = nullptr;
      }
    }

    reinterpret_cast<SetLight1x2xFn>(SetLight1x2x)(index, light, dark);
  }


  void vrStaleLightFastCheckConfigure(bool on) {
    InterlockedExchange(&g_staleFast, on ? 1 : 0);
    Logger::info(on ? "VR: Stale light guard: each light read once a frame with ReadProcessMemory (d3d9.vrStaleLightFastCheck True; VirtualQuery cost 0.07-0.16 ms a call)"
                    : "VR: Stale light guard: lights tested with VirtualQuery, 4 regions cached a frame, as before (d3d9.vrStaleLightFastCheck False)");
  }


  void vrStaleLightGuardConfigure(bool on) {
    static volatile LONG configured = 0;

    if (InterlockedExchange(&configured, 1))
      return;

    if (!on) {
      Logger::info("VR: Stale light guard off (d3d9.vrStaleLightGuard False): SetLight1x2x takes the lights as the game's lists give them (the crash at 0xb70975)");
      return;
    }

    const void* thunks[2] = { reinterpret_cast<const void*>(&vrStaleLightThunkInitPass), reinterpret_cast<const void*>(&vrStaleLightThunkSetLight) };
    uint32_t installed = 0;

    // On before the calls are redirected: a call reaching the thunk always finds the check on
    InterlockedExchange(&g_staleLightOn, 1);

    for (uint32_t i = 0; i < 2; i++) {
      const StaleLightSite& site = StaleLightSites[i];
      bool matched = VrGameMemory::matchesExact(site.at, site.bytes, site.size);
      bool placed  = matched && VrGameMemory::redirectCall(site.call, SetLight1x2x, thunks[i]);

      if (placed)
        installed++;

      Logger::info(str::format("VR: Stale light guard, ", site.what, " (the call at 0x", std::hex, site.call, std::dec, "): bytes ",
        matched ? "match" : "DO NOT match (skipped)", matched ? (placed ? ", redirected" : ", NOT redirected (the write failed)") : ""));
    }

    if (installed)
      Logger::info(str::format("VR: Stale light guard installed (d3d9.vrStaleLightGuard True) at ", installed, " of 2 calls: a light given to "
        "SetLight1x2x (0xb70820) that is not readable, not a ShadowSceneLight (vtable 0x10b7eb8) or without its NiLight is given as NULL "
        "(the crash at 0xb70975)"));
    else {
      InterlockedExchange(&g_staleLightOn, 0);
      Logger::warn("VR: Stale light guard NOT installed: neither call had the expected bytes");
    }
  }
  // ================================================================================================================================
  // 06/12 (crash 19:10:48 at 0x00D5FDC8, fnv-re\crash-0612-95fdc8.md: hkFreeListAllocator::blockAllocBatch walked the 128-byte blocks' free
  // list into 0x638CDC40 (inside amdvlk32.dll's code) and then 0xD4458B3C: a free block's link (its first word) had been overwritten
  // EARLIER by someone; the victim, an island split while an actor's Havok was added on a cell load, says nothing of who). The watch:
  // Havok's shared allocator (hkFreeListAllocator 0x0120442C, its pools hkFreeList 0x34 bytes each, the table by size at +0xEC) and
  // the game thread's own cache (hkThreadMemory, the TLS router 0x01268108 +0x10: 17 rows, +0xC + row*8 head / count, +0x94 + row*4
  // the row's size) walked under the allocator's own lock (+0x04, as blockAllocBatch takes it): every free node must be an element of
  // one of its pool's blocks (hkFreeList::Block {next, size, start, numElements} from m_blocks +0x0C and m_freeBlocks +0x10, read once
  // per change of the list), the list no longer than its count. Run on the game's main loop at its start, after each FNVVR job queued
  // for it and at its end (vr_nvse.cpp) and around our car's MoveRefToNewSpace: the first broken link is written with WHEN it broke
  // (between which two checks) into the log and as a record in fnvvr_crash.log with FNVVR's last actions. Reads only; d3d9.vrHavokHeapWatch
  namespace {
    constexpr uintptr_t kHkAllocator       = 0x0120442C;
    constexpr uintptr_t kHkAllocatorVtable = 0x010D1464;
    constexpr uintptr_t kHkPool128         = 0x01204944;
    constexpr uintptr_t kHkRouterTls       = 0x01268108;
    constexpr uintptr_t kHkAllocateBlock   = 0x00D2C3C0;   // hkThreadMemory's vtable slot 1
    constexpr uint32_t  kHkPoolSlots       = 41;

    struct HkRange { uintptr_t start, end; };
    struct HkPool {
      uintptr_t pool = 0;
      uint32_t  elem = 0;
      uintptr_t blocksHead = 0, freeBlocksHead = 0;
      int       total = -1;
      bool      blocksOk = false;
      uint32_t  longest = 0;
      std::vector<HkRange> ranges;
    };

    volatile LONG g_hkWatchOn = 0;
    bool          g_hkWatchReady = false, g_hkWatchFailed = false;
    HkPool        g_hkPools[kHkPoolSlots];
    uint32_t      g_hkPoolCount = 0;
    uint32_t      g_hkSlotPool[kHkPoolSlots] = { };
    uint32_t      g_hkReports = 0;
    uintptr_t     g_hkLastHolder = 0, g_hkLastValue = 0;
    std::string   g_hkLastCleanPhase = "none yet";
    DWORD         g_hkLastCleanTick = 0;
    LONG          g_hkLastCleanFrame = 0;
    uint64_t      g_hkChecks = 0, g_hkNodes = 0;
    double        g_hkMsSum = 0.0, g_hkMsMax = 0.0;
    DWORD         g_hkStatsTick = 0;

    bool hkPeek(uintptr_t a, void* out, size_t n) {
      SIZE_T got = 0;
      return a >= 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(a), out, n, &got) && got == n;
    }

    template<typename T> T hkRd(uintptr_t a) { return *reinterpret_cast<const T*>(a); }

    bool hkWatchSetup() {
      if (g_hkWatchReady || g_hkWatchFailed)
        return g_hkWatchReady;

      uint32_t vt = 0, p128 = 0;
      bool ok = hkPeek(kHkAllocator, &vt, 4) && vt == kHkAllocatorVtable && hkPeek(kHkAllocator + 0xEC + 8 * 4, &p128, 4) && p128 == kHkPool128;

      if (!ok) {
        g_hkWatchFailed = true;
        Logger::warn(str::format("VR: Havok heap watch NOT started: the allocator at 0x", std::hex, kHkAllocator, " reads vtable 0x", vt,
          " and pool(128) 0x", p128, " (expected 0x", kHkAllocatorVtable, " / 0x", kHkPool128, ")"));
        return false;
      }

      for (uint32_t i = 0; i < kHkPoolSlots; i++) {
        uintptr_t pool = hkRd<uintptr_t>(kHkAllocator + 0xEC + i * 4);
        uint32_t j = 0;

        for (; j < g_hkPoolCount && g_hkPools[j].pool != pool; j++) { }

        if (j == g_hkPoolCount) {
          g_hkPools[j].pool = pool;
          g_hkPools[j].elem = hkRd<uint32_t>(pool + 4);
          g_hkPoolCount++;
        }

        g_hkSlotPool[i] = j;
      }

      g_hkWatchReady = true;
      Logger::info(str::format("VR: Havok heap watch ON (d3d9.vrHavokHeapWatch): ", g_hkPoolCount, " pools of Havok's shared allocator and the game "
        "thread's cache walked at the main loop's start, after each FNVVR job on it and at its end, and around our car's MoveRefToNewSpace; "
        "a broken free list is logged as 'VR: Havok heap BROKEN' with when it broke (the crash 0x00D5FDC8)"));
      return true;
    }

    // the pool's blocks read again when its lists changed (under the allocator's lock)
    bool hkPoolBlocks(HkPool& p, std::string& why) {
      uintptr_t head = hkRd<uintptr_t>(p.pool + 0x0C), freeHead = hkRd<uintptr_t>(p.pool + 0x10);
      int total = hkRd<int>(p.pool + 0x2C);

      if (p.blocksOk && head == p.blocksHead && freeHead == p.freeBlocksHead && total == p.total)
        return true;

      p.ranges.clear();
      p.blocksOk = false;

      for (int list = 0; list < 2; list++) {
        uintptr_t b = list ? freeHead : head;

        for (uint32_t n = 0; b && n < 200000; n++) {
          uint32_t hdr[4] = { };

          if (!hkPeek(b, hdr, sizeof(hdr))) {
            why = str::format("its ", list ? "free " : "", "block list holds 0x", std::hex, b, " (not readable)");
            return false;
          }

          // the elements inside the block itself (its header read: next, size, start, count), else the list is not believed
          uintptr_t start = hdr[2], end = start + uintptr_t(hdr[3]) * p.elem;

          if (!hdr[3] || start < b + 16 || hdr[1] > 0x4000000 || end > b + hdr[1] || end <= start) {
            why = str::format("its ", list ? "free " : "", "block 0x", std::hex, b, " has a header that does not hold together (size 0x", hdr[1],
              ", start 0x", hdr[2], ", ", std::dec, hdr[3], " elements)");
            return false;
          }

          p.ranges.push_back({ start, end });

          b = hdr[0];
        }
      }

      std::sort(p.ranges.begin(), p.ranges.end(), [] (const HkRange& a, const HkRange& b) { return a.start < b.start; });
      p.blocksHead = head;
      p.freeBlocksHead = freeHead;
      p.total = total;
      p.blocksOk = true;
      return true;
    }

    bool hkInPool(const HkPool& p, uintptr_t node) {
      auto it = std::upper_bound(p.ranges.begin(), p.ranges.end(), node, [] (uintptr_t v, const HkRange& r) { return v < r.start; });

      if (it == p.ranges.begin())
        return false;

      --it;
      return node < it->end && (node - it->start) % p.elem == 0;
    }

    std::string hkWhatValue(uintptr_t v) {
      HMODULE module = nullptr;
      char name[MAX_PATH] = { };

      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(v), &module)
       && module && GetModuleFileNameA(module, name, MAX_PATH)) {
        const char* slash = std::strrchr(name, '\\');
        return str::format("inside ", slash ? slash + 1 : name, "+0x", std::hex, v - reinterpret_cast<uintptr_t>(module));
      }

      MEMORY_BASIC_INFORMATION mbi = { };

      if (v < 0x10000 || !VirtualQuery(reinterpret_cast<LPCVOID>(v), &mbi, sizeof(mbi)))
        return "not an address";

      return mbi.State != MEM_COMMIT ? "not committed memory" : (v & 0xF) ? "committed memory, not 16-aligned" : "committed memory outside this pool's blocks";
    }

    // the walk of one list; false and `out` filled when broken
    bool hkWalk(const HkPool& p, uintptr_t head, uint32_t count, const char* where, std::string& out, uintptr_t& holder, uintptr_t& value, uint32_t& nodes) {
      uintptr_t prev = 0, node = head;
      uint32_t steps = 0;

      while (node) {
        if (!hkInPool(p, node)) {
          holder = prev;
          value = node;
          std::string bytes;

          if (prev) {
            uint32_t n = std::min<uint32_t>(p.elem, 128) / 4;

            for (uint32_t i = 0; i < n; i++)
              bytes += str::format(i ? " " : "", std::hex, std::setw(8), std::setfill('0'), hkRd<uint32_t>(prev + i * 4));
          }

          std::string was;

          if (prev) {
            uint32_t w1 = hkRd<uint32_t>(prev + 4), w3 = hkRd<uint32_t>(prev + 0xC);
            was = str::format("; its old contents: +4 0x", std::hex, w1, " (a Havok object's size 0x", w1 & 0xFFFF, ", count ", std::dec, w1 >> 16,
              "), +0xC ", w3, w3 <= 30 ? " (an hkpShape's type if it was a shape: 6 = convex vertices)" : "");
          }

          out = str::format(where, " ", p.elem, "-byte blocks: node #", steps, " ", prev ? str::format("0x", std::hex, prev) : std::string("(the head)"),
            " links to 0x", std::hex, node, " (", hkWhatValue(node), ")", was, prev ? "; its bytes: " + bytes : std::string());
          return false;
        }

        nodes++;

        if (++steps > count + 1) {
          holder = node;
          value = node;
          out = str::format(where, " ", p.elem, "-byte blocks: the list is longer than its count ", count, " (a loop: a block freed twice), at node 0x", std::hex, node);
          return false;
        }

        prev = node;
        node = hkRd<uintptr_t>(node);
      }

      return true;
    }

    // 07/12 (crash 17:39:24 at 0x00D2C5DA): a row of the thread's cache over 640 bytes: its blocks come from hkLargeBlockAllocator
    // (hkLargeBlockAllocator::alloc 0x00DD84C0; IsChunkInPageList 0x00DD8910: the payload 16-aligned, the chunk 16 bytes before it, its
    // head at +4 = size | 2 while in use; a block kept in the cache is in use for that allocator). Each node: 16-aligned, readable, its
    // chunk in use and not smaller than the row; the list no longer than its count
    uint32_t g_hkLargeLongest[17] = { }, g_hkLargeSize[17] = { };

    bool hkWalkLarge(uint32_t size, uintptr_t head, uint32_t count, std::string& out, uintptr_t& holder, uintptr_t& value, uint32_t& nodes) {
      uintptr_t prev = 0, node = head;
      uint32_t steps = 0;

      while (node) {
        uint32_t hdr = 0, link = 0;
        const char* bad = (node & 0xF) ? "not 16-aligned"
                        : (!hkPeek(node - 12, &hdr, 4) || !hkPeek(node, &link, 4)) ? "not readable"
                        : !(hdr & 2) ? "its chunk's header says FREE (given back to hkLargeBlockAllocator while still in this list)"
                        : (hdr & ~3u) < size ? "its chunk's header is smaller than the row" : nullptr;

        if (bad) {
          holder = prev;
          value = node;
          std::string bytes;

          if (prev) {
            for (uint32_t i = 0; i < 32; i++)
              bytes += str::format(i ? " " : "", std::hex, std::setw(8), std::setfill('0'), hkRd<uint32_t>(prev + i * 4));
          }

          out = str::format("the game thread's cache of ", size, "-byte blocks (hkLargeBlockAllocator's): node #", steps, " ",
            prev ? str::format("0x", std::hex, prev) : std::string("(the head)"), " links to 0x", std::hex, node, " (", bad, "; ", hkWhatValue(node), ")",
            prev ? str::format("; its chunk's head 0x", std::hex, hkRd<uint32_t>(prev - 12), "; its first 128 bytes: ", bytes) : std::string());
          return false;
        }

        nodes++;

        if (++steps > count + 1) {
          holder = node;
          value = node;
          out = str::format("the game thread's cache of ", size, "-byte blocks (hkLargeBlockAllocator's): the list is longer than its count ", count,
            " (a loop: a block freed twice), at node 0x", std::hex, node);
          return false;
        }

        prev = node;
        node = link;
      }

      return true;
    }

    void hkRecord(const char* text) {
      if (g_file != INVALID_HANDLE_VALUE)
        return;   // a crash record being written

      open();

      if (g_file == INVALID_HANDLE_VALUE)
        return;

      SYSTEMTIME now;
      GetLocalTime(&now);
      char line[256];
      std::snprintf(line, sizeof(line), "\r\n==== %04u-%02u-%02u %02u:%02u:%02u Havok heap BROKEN (found by the watch, no crash yet)\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
      put(line);
      put("  ");
      put(text);
      put("\r\n");
      putMemory(&put);
      putTrace();
      FlushFileBuffers(g_file);
      CloseHandle(g_file);
      g_file = INVALID_HANDLE_VALUE;
    }
  }


  // ================================================================================================================================
  // 11/12 (havokdiag; the three crashes of 11/12 00:04:57 / 00:08:05 / 00:09:54 at 0x00DD80E5/E8, hkLargeBlockAllocator's unlink of a
  // FREE neighbour chunk (0x00DD80D0) called from its free (0x00DD89FD the chunk before, 0x00DD8A35 the chunk after) with garbage links
  // (0xBE015165 / 0x0C3B3E13, 0x8000FFFF / 0x0000FFFF, 0xC7000093) or a garbage prev_foot (the chunk at 0x0044382C): a large block's chunk
  // header written over; the watch above walked only the shared pools up to 640 bytes and the thread's cache, never this allocator).
  // hkLargeBlockAllocator 0x01204454 (hkFreeListAllocator 0x0120442C's server at +0x28, used under its lock +0x04): +0x10 the top chunk,
  // +0x14 its size, +0x18 + i*4 the 32 tree bins, +0xA4 the page list's sentinel (page +0x04 next, +0x10 first chunk, +0x14 end; its
  // footer chunk end - 0x10). A chunk: +0 prev_foot, +4 head (size | 1 previous in use | 2 in use), +8 fd, +0xC bk, payload at +0x10.
  // Each chunk walked page by page: size 16-aligned, >= 0x20, inside the page; its 'previous in use' bit as the chunk before; a free one
  // (not the top) followed by a chunk whose prev_foot is its size, no two free side by side, its fd/bk chunks of a page whose bk/fd is it.
  // The first broken chunk is reported with the chunk BEFORE it (the likely overrun: its size, first words, the C++ class of its vtable).
  // Reads only, under the allocator's lock. d3d9.vrHavokHeapWatchLba (True): its cost logged each 60 s; over budget it walks only at the
  // main loop's start (> 0.25 ms a walk) or at every 8th of them (> 1 ms)
  namespace {
    constexpr uintptr_t kHkLba = 0x01204454;
    constexpr uintptr_t kHkLbaVtable = 0x010D7C34;

    volatile LONG g_lbaOn = 1;
    int           g_lbaMode = 0;        // 0 every check, 1 only the main loop's start, 2 every 8th main loop start
    uint32_t      g_lbaStartCount = 0;
    bool          g_lbaReady = false, g_lbaFailed = false;
    uint64_t      g_lbaWalks = 0, g_lbaChunks = 0, g_lbaPagesSeen = 0;
    double        g_lbaMsSum = 0.0, g_lbaMsMax = 0.0;
    uint64_t      g_lbaTotalWalks = 0;
    double        g_lbaTotalMs = 0.0;

    struct LbaPage { uintptr_t page, first, end; bool ok; };
    std::vector<LbaPage> g_lbaPages;
    std::vector<uintptr_t> g_lbaPageKey;

    // the class name of a vtable in the exe (MSVC RTTI: vtable - 4 -> its locator, +0xC the type descriptor, its name at +8)
    std::string hkClassOf(uint32_t vt) {
      if (vt < 0x00401000 || vt >= 0x01300000)
        return std::string();

      uint32_t col = 0, td = 0;
      char name[72] = { };

      if (!hkPeek(vt - 4, &col, 4) || !hkPeek(col + 12, &td, 4) || !hkPeek(td + 8, name, sizeof(name) - 1) || std::strncmp(name, ".?A", 3) != 0)
        return std::string();

      return name;
    }

    std::string hkChunkWords(uintptr_t payload, uint32_t words) {
      std::string out;

      for (uint32_t i = 0; i < words; i++) {
        uint32_t w = 0;

        if (!hkPeek(payload + i * 4, &w, 4))
          break;

        out += str::format(i ? " " : "", std::hex, std::setw(8), std::setfill('0'), w);
      }

      uint32_t vt = 0;
      std::string cls = hkPeek(payload, &vt, 4) ? hkClassOf(vt) : std::string();
      return out + (cls.empty() ? std::string() : str::format(" (its first word a vtable of ", cls, ")"));
    }

    // the page list read again (and each page's range checked committed) when it changed
    bool lbaPages(std::string& why) {
      std::vector<uintptr_t> key;
      uintptr_t sentinel = kHkLba + 0xA4, page = hkRd<uintptr_t>(kHkLba + 0xA8);

      for (uint32_t n = 0; page != sentinel; n++) {
        uint32_t hdr[6] = { };

        if (n > 4096 || !hkPeek(page, hdr, sizeof(hdr))) {
          why = str::format("the page list holds 0x", std::hex, page, n > 4096 ? " (over 4096 pages: a loop)" : " (not readable)");
          return false;
        }

        key.push_back(page);
        key.push_back(hdr[4]);
        key.push_back(hdr[5]);
        page = hdr[1];
      }

      if (key == g_lbaPageKey)
        return true;

      g_lbaPageKey = key;
      g_lbaPages.clear();
      g_lbaPagesSeen++;

      for (size_t i = 0; i < key.size(); i += 3) {
        LbaPage p = { key[i], key[i + 1], key[i + 2], false };
        // committed from the first chunk to the end (once per change of the list; VirtualQuery is costly)
        uintptr_t a = p.first;
        p.ok = p.first && p.end > p.first + 0x20 && !(p.first & 0xF) && !(p.end & 0xF);

        while (p.ok && a < p.end) {
          MEMORY_BASIC_INFORMATION mbi = { };

          if (!VirtualQuery(reinterpret_cast<LPCVOID>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            p.ok = false;
            break;
          }

          a = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        }

        if (!p.ok)
          Logger::warn(str::format("VR: Havok heap watch: hkLargeBlockAllocator's page 0x", std::hex, p.page, " (chunks 0x", p.first, "..0x", p.end,
            ") is not committed memory all through: not walked"));

        g_lbaPages.push_back(p);
      }

      std::sort(g_lbaPages.begin(), g_lbaPages.end(), [] (const LbaPage& a, const LbaPage& b) { return a.first < b.first; });
      return true;
    }

    bool lbaInPages(uintptr_t c) {
      if (c & 0xF)
        return false;

      auto it = std::upper_bound(g_lbaPages.begin(), g_lbaPages.end(), c, [] (uintptr_t v, const LbaPage& p) { return v < p.first; });

      if (it == g_lbaPages.begin())
        return false;

      --it;
      return it->ok && c + 0x10 <= it->end;
    }

    std::string lbaChunkText(uintptr_t c) {
      uint32_t w[4] = { };

      if (!hkPeek(c, w, sizeof(w)))
        return str::format("0x", std::hex, c, " (not readable)");

      return str::format("0x", std::hex, c, " (prev_foot 0x", w[0], ", head 0x", w[1], " = size 0x", w[1] & ~3u, (w[1] & 2) ? " IN USE" : " FREE",
        (w[1] & 1) ? ", previous in use" : ", previous FREE", ", fd 0x", w[2], ", bk 0x", w[3], ")");
    }

    // false and `out` filled when broken
    bool lbaWalk(std::string& out, uintptr_t& holder, uintptr_t& value, uint32_t& chunks) {
      std::string why;

      if (!lbaPages(why)) {
        out = "hkLargeBlockAllocator: " + why;
        holder = kHkLba;
        return false;
      }

      uintptr_t top = hkRd<uintptr_t>(kHkLba + 0x10);
      uint32_t topSize = hkRd<uint32_t>(kHkLba + 0x14);

      for (const LbaPage& p : g_lbaPages) {
        if (!p.ok)
          continue;

        uintptr_t footer = p.end - 0x10, c = p.first, prev = 0, prevPrev = 0;
        bool prevInUse = true, prevFree = false;

        while (c != footer) {
          bool isTop = c == top;
          uint32_t head = hkRd<uint32_t>(c + 4);
          uint32_t size = isTop ? topSize : (head & ~3u);
          bool inUse = !isTop && (head & 2);
          const char* bad = nullptr;
          std::string more;

          if (c + 0x10 > footer || (size & 0xF) || size < 0x20 || c + size > footer + (isTop ? 0x10u : 0u))
            bad = "its size does not fit the page";
          else if (prev && !isTop && bool(head & 1) != prevInUse)
            bad = prevInUse ? "its 'previous in use' bit is CLEAR but the chunk before is in use" : "its 'previous in use' bit is SET but the chunk before is free";
          else if (!inUse && !isTop) {
            uintptr_t fd = hkRd<uintptr_t>(c + 8), bk = hkRd<uintptr_t>(c + 0xC);

            if (prevFree)
              bad = "free right after a free chunk (never left so by its free)";
            else if (hkRd<uint32_t>(c + size) != size)
              bad = "free, but the next chunk's prev_foot is not its size";
            else if (!lbaInPages(fd) || !lbaInPages(bk))
              bad = "free, its fd / bk not chunks of its pages";
            else if (hkRd<uintptr_t>(fd + 0xC) != c || hkRd<uintptr_t>(bk + 8) != c)
              bad = "free, its fd's bk / bk's fd is not it";
          }

          if (bad) {
            holder = prev;
            value = c;
            out = str::format("hkLargeBlockAllocator's chunk #", chunks, " ", lbaChunkText(c), isTop ? " (the top chunk)" : "", ": ", bad,
              "; the chunk BEFORE it (", prev ? "the likely overrun" : "none: the page's first", ") ", prev ? lbaChunkText(prev) : std::string("-"),
              prev ? str::format(", its first payload words ", hkChunkWords(prev + 0x10, 8)) : std::string(),
              prevPrev ? str::format("; the one before that ", lbaChunkText(prevPrev), ", its first words ", hkChunkWords(prevPrev + 0x10, 4)) : std::string(),
              "; this chunk's first payload words ", hkChunkWords(c + 0x10, 8), "; the page 0x", std::hex, p.page, " (0x", p.first, "..0x", p.end, ")");
            return false;
          }

          chunks++;
          prevPrev = prev;
          prev = c;
          prevInUse = inUse;
          prevFree = !inUse;

          if (isTop)
            break;   // the top is the last chunk of its page

          c += size;
        }
      }

      return true;
    }

    bool lbaSetup() {
      if (g_lbaReady || g_lbaFailed)
        return g_lbaReady;

      uint32_t vt = 0;

      if (!hkPeek(kHkLba, &vt, 4) || vt != kHkLbaVtable || hkRd<uintptr_t>(kHkAllocator + 0x28) != kHkLbaVtable) {
        g_lbaFailed = true;
        Logger::warn(str::format("VR: Havok heap watch: hkLargeBlockAllocator NOT walked: 0x", std::hex, kHkLba, " reads vtable 0x", vt, " (expected 0x", kHkLbaVtable, ")"));
        return false;
      }

      g_lbaReady = true;
      Logger::info("VR: Havok heap watch: hkLargeBlockAllocator (0x01204454, the blocks over 640 bytes) walked chunk by chunk too (d3d9.vrHavokHeapWatchLba): "
        "a broken chunk header is 'VR: Havok heap BROKEN: hkLargeBlockAllocator's chunk ...' with the chunk before it; cost in 'VR: Havok heap watch: ... large allocator' each 60 s");
      return true;
    }

    // the walk's cadence after the cost seen (once a minute)
    void lbaBudget() {
      if (!g_lbaWalks)
        return;

      double avg = g_lbaMsSum / double(g_lbaWalks);
      int want = avg > 1.0 ? 2 : avg > 0.25 ? std::max(g_lbaMode, 1) : g_lbaMode;

      if (want != g_lbaMode) {
        Logger::warn(str::format("VR: Havok heap watch: hkLargeBlockAllocator's walk costs ", avg, " ms (longest ", g_lbaMsMax, "): now walked ",
          want == 1 ? "only at the main loop's start" : "at every 8th main loop start", " (d3d9.vrHavokHeapWatchLba False turns it off)"));
        g_lbaMode = want;
      }
    }

    // ---- 11/12 (havokdiag): the grid's cells after a load: TES::LoadGame (0x004595E0) gives each grid cell the id the save holds for
    // that place (cell->SetFormID, vtable +0x128 = 0x00485C10); a save made with a larger uGridsToLoad puts the ids one row / column off
    // (vrGridLoadGuard only skips the places past the grid). Checked on the main loop when the grid's cells change: each loaded cell a
    // CELL (type 0x39), the ids unique, LookupFormByID(id) the same cell. d3d9.vrGridCellCheck (True)
    constexpr uintptr_t kTes = 0x011DEA10;
    constexpr uintptr_t kLookupForm = 0x004839C0;
    volatile LONG g_gridOn = 1;
    std::vector<uintptr_t> g_gridSeen;
    uint32_t g_gridChanges = 0, g_gridWrong = 0;

    void gridCheck() {
      uintptr_t tes = 0, grid = 0, cells = 0;
      uint32_t size = 0;

      if (!hkPeek(kTes, &tes, 4) || !tes || !hkPeek(tes + 8, &grid, 4) || !grid || !hkPeek(grid + 0xC, &size, 4) || !hkPeek(grid + 0x10, &cells, 4)
       || !size || size > 15 || !cells)
        return;

      std::vector<uintptr_t> now(size * size);

      if (!hkPeek(cells, now.data(), now.size() * sizeof(uintptr_t)) || now == g_gridSeen)
        return;

      g_gridSeen = now;
      g_gridChanges++;
      std::vector<uint32_t> ids;
      std::string wrong;
      uint32_t loaded = 0;

      for (uint32_t i = 0; i < now.size(); i++) {
        uintptr_t cell = now[i];

        if (!cell)
          continue;

        uint8_t type = 0;
        uint32_t id = 0;

        if (!hkPeek(cell + 4, &type, 1) || !hkPeek(cell + 0xC, &id, 4)) {
          wrong += str::format(wrong.empty() ? "" : "; ", "place ", i / size, ",", i % size, ": 0x", std::hex, cell, " not readable");
          continue;
        }

        loaded++;

        if (type != 0x39)
          wrong += str::format(wrong.empty() ? "" : "; ", "place ", i / size, ",", i % size, ": 0x", std::hex, cell, " type 0x", uint32_t(type), " (not a CELL)");

        if (std::find(ids.begin(), ids.end(), id) != ids.end())
          wrong += str::format(wrong.empty() ? "" : "; ", "place ", i / size, ",", i % size, ": id ", std::hex, id, " held by two cells");

        ids.push_back(id);
        uintptr_t found = reinterpret_cast<uintptr_t (__cdecl*)(uint32_t)>(kLookupForm)(id);

        if (found != cell)
          wrong += str::format(wrong.empty() ? "" : "; ", "place ", i / size, ",", i % size, ": cell 0x", std::hex, cell, " id ", id, " but LookupFormByID(",
            id, ") = 0x", found);
      }

      if (!wrong.empty()) {
        if (++g_gridWrong <= 20)
          Logger::warn(str::format("VR: Grid cells WRONG (d3d9.vrGridCellCheck; grid ", size, " x ", size, ", ", loaded, " loaded): ", wrong));
      } else if (g_gridChanges <= 3 || g_gridChanges % 20 == 0) {
        Logger::info(str::format("VR: Grid cells: grid ", size, " x ", size, ", ", loaded, " cells loaded, ids unique, each id's form the same cell (change #",
          g_gridChanges, "; d3d9.vrGridCellCheck)"));
      }
    }
  }


  void vrHavokHeapWatchConfigure(bool on) {
    InterlockedExchange(&g_hkWatchOn, on ? 1 : 0);
    Logger::info(on ? "VR: Havok heap watch asked (d3d9.vrHavokHeapWatch True): starts on the main loop"
                    : "VR: Havok heap watch off (d3d9.vrHavokHeapWatch False)");
    // 11/12 (havokdiag): the three diagnostics' keys, read here (vr_system.cpp untouched)
    const Config uc = Config::getUserConfig(true);
    bool lba = uc.getOption<bool>("d3d9.vrHavokHeapWatchLba", true);
    bool overlap = uc.getOption<bool>("d3d9.vrHavokOverlapLog", true);
    bool grid = uc.getOption<bool>("d3d9.vrGridCellCheck", true);
    InterlockedExchange(&g_lbaOn, lba ? 1 : 0);
    InterlockedExchange(&g_ovOn, overlap ? 1 : 0);
    InterlockedExchange(&g_gridOn, grid ? 1 : 0);
    Logger::info(str::format("VR: Havok diagnostics (havokdiag 11/12): d3d9.vrHavokHeapWatchLba ", lba ? "True" : "False",
      " (hkLargeBlockAllocator walked with the watch", on ? "" : "; the watch itself off", "), d3d9.vrHavokOverlapLog ", overlap ? "True" : "False",
      " (FNVVR's physics calls during the game's Havok step), d3d9.vrGridCellCheck ", grid ? "True" : "False", " (the grid's cell ids after a load)"));
  }


  void vrHavokHeapWatchLargeConfigure(bool on) {
    InterlockedExchange(&g_hkWatchLarge, on ? 1 : 0);
    Logger::info(on ? "VR: Havok heap watch: the game thread's rows over 640 bytes walked too and listed in a Havok heap crash (d3d9.vrHavokHeapWatchLarge True; the crash 0x00D2C5DA)"
                    : "VR: Havok heap watch: the rows over 640 bytes NOT walked (d3d9.vrHavokHeapWatchLarge False)");
  }


  void vrHavokHeapWatch(const char* phase, const char* detail) {
    // 11/12 (havokdiag): the main loop's start, once per call there
    bool loopStart = phase && std::strncmp(phase, "the main loop's start", 21) == 0;

    if (loopStart && g_gridOn)
      gridCheck();

    if (!g_hkWatchOn || !hkWatchSetup())
      return;

    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceCounter(&t0);
    std::string broken;
    uintptr_t holder = 0, value = 0;
    uint32_t nodes = 0;
    auto* cs = reinterpret_cast<CRITICAL_SECTION*>(kHkAllocator + 4);
    EnterCriticalSection(cs);

    for (uint32_t i = 0; i < g_hkPoolCount && broken.empty(); i++) {
      HkPool& p = g_hkPools[i];

      if (p.elem < 16 || p.elem > 0x280)
        continue;

      std::string why;

      if (!hkPoolBlocks(p, why)) {
        broken = str::format("the shared pool of ", p.elem, "-byte blocks: ", why);
        holder = p.pool;
        break;
      }

      uint32_t count = uint32_t(std::max(0, hkRd<int>(p.pool + 0x28)));
      uint32_t before = nodes;
      hkWalk(p, hkRd<uintptr_t>(p.pool), count, "the shared pool of", broken, holder, value, nodes);
      p.longest = std::max(p.longest, nodes - before);
    }

    // the game thread's own cache (only on it: the main loop)
    if (broken.empty()) {
      DWORD tls = hkRd<DWORD>(kHkRouterTls);
      uintptr_t router = reinterpret_cast<uintptr_t>(TlsGetValue(tls)), tm = 0, slot1 = 0;
      uint32_t mem[0xD8 / 4] = { };

      if (router && hkPeek(router + 0x10, &tm, 4) && tm && hkPeek(tm, mem, sizeof(mem)) && hkPeek(mem[0] + 4, &slot1, 4) && slot1 == kHkAllocateBlock) {
        // 07/12: which thread memory (the crash 17:39:24's was 0x0120507C), said once and when it changes
        if (tm != g_hkWatchTm) {
          g_hkWatchTm = tm;
          std::string rows;

          for (uint32_t r = 0; r < 17; r++)
            rows += str::format(r ? " " : "", mem[(0x94 + r * 4) / 4]);

          Logger::info(str::format("VR: Havok heap watch: the game thread's cache (hkThreadMemory) at 0x", std::hex, tm, std::dec, ", its rows' block sizes ", rows,
            "; the rows over 640 bytes ", g_hkWatchLarge ? "walked too (d3d9.vrHavokHeapWatchLarge)" : "NOT walked (d3d9.vrHavokHeapWatchLarge False)"));
        }

        for (uint32_t r = 0; r < 17 && broken.empty(); r++) {
          uint32_t size = mem[(0x94 + r * 4) / 4];
          uintptr_t head = mem[(0x0C + r * 8) / 4];
          int count = int(mem[(0x10 + r * 8) / 4]);

          if (!head || !size)
            continue;

          // 07/12 (crash 17:39:24 at 0x00D2C5DA: this cache's 2048-byte row, head 0x1D): the rows over 640 bytes, blocks of
          // hkLargeBlockAllocator (payload 16-aligned, the chunk's head 12 bytes before it: size | 2 while in use), d3d9.vrHavokHeapWatchLarge
          if (size > 0x280) {
            if (g_hkWatchLarge && size <= 0x2000) {
              uint32_t before = nodes;
              hkWalkLarge(size, head, uint32_t(std::max(0, count)), broken, holder, value, nodes);
              g_hkLargeLongest[r] = std::max(g_hkLargeLongest[r], nodes - before);
              g_hkLargeSize[r] = size;
            }

            continue;
          }

          HkPool& p = g_hkPools[g_hkSlotPool[(size + 15) >> 4]];
          std::string why;

          if (p.elem < 16 || !hkPoolBlocks(p, why))
            continue;

          hkWalk(p, head, uint32_t(std::max(0, count)), "the game thread's cache of", broken, holder, value, nodes);
        }
      }
    }

    // 11/12 (havokdiag): hkLargeBlockAllocator, under the same lock (d3d9.vrHavokHeapWatchLba), at the cadence its cost allows
    if (broken.empty() && g_lbaOn && lbaSetup()) {
      bool walk = g_lbaMode == 0 || (loopStart && (g_lbaMode == 1 || (g_lbaStartCount++ % 8) == 0));

      if (walk) {
        LARGE_INTEGER l0, l1;
        QueryPerformanceCounter(&l0);
        uint32_t chunks = 0;
        lbaWalk(broken, holder, value, chunks);
        QueryPerformanceCounter(&l1);
        LARGE_INTEGER lf;
        QueryPerformanceFrequency(&lf);
        double lms = double(l1.QuadPart - l0.QuadPart) * 1000.0 / double(lf.QuadPart);
        g_lbaWalks++;
        g_lbaChunks += chunks;
        g_lbaMsSum += lms;
        g_lbaMsMax = std::max(g_lbaMsMax, lms);
        g_lbaTotalWalks++;
        g_lbaTotalMs += lms;
      }
    }

    LeaveCriticalSection(cs);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    double ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart);
    g_hkChecks++;
    g_hkNodes += nodes;
    g_hkMsSum += ms;
    g_hkMsMax = std::max(g_hkMsMax, ms);
    DWORD now = GetTickCount();
    std::string at = str::format(phase ? phase : "?", detail ? str::format(" (", detail, ")") : std::string());

    if (broken.empty()) {
      g_hkLastCleanPhase = at;
      g_hkLastCleanTick = now;
      g_hkLastCleanFrame = g_frames;
    } else if ((holder != g_hkLastHolder || value != g_hkLastValue) && g_hkReports < 12) {
      g_hkLastHolder = holder;
      g_hkLastValue = value;
      g_hkReports++;
      std::string text = str::format("VR: Havok heap BROKEN: ", broken, ". Seen at: ", at, " (frame ", g_frames, "); the last clean check: ",
        g_hkLastCleanPhase, ", ", now - g_hkLastCleanTick, " ms and ", g_frames - g_hkLastCleanFrame, " frame(s) before: it broke between the two");
      Logger::err(text);
      hkRecord(text.c_str());
    }

    if (!g_hkStatsTick)
      g_hkStatsTick = now;

    if (now - g_hkStatsTick >= 60000) {
      std::string longest;

      for (uint32_t i = 0; i < g_hkPoolCount; i++) {
        if (g_hkPools[i].elem >= 16 && g_hkPools[i].elem <= 0x280)
          longest += str::format(longest.empty() ? "" : " ", g_hkPools[i].elem, ":", g_hkPools[i].longest, "/", g_hkPools[i].ranges.size());
      }

      // 07/12: the thread's rows over 640 bytes (d3d9.vrHavokHeapWatchLarge): longest list seen
      std::string large;

      for (uint32_t r = 0; r < 17; r++) {
        if (g_hkLargeSize[r])
          large += str::format(large.empty() ? "" : " ", g_hkLargeSize[r], ":", g_hkLargeLongest[r]);

        g_hkLargeLongest[r] = 0;
      }

      if (g_hkWatchLarge)
        longest += str::format("; the thread's rows over 640 bytes, longest list: ", large.empty() ? std::string("none used") : large);

      // 11/12 (havokdiag): hkLargeBlockAllocator's walk (counted inside the ms a check above too)
      if (g_lbaOn && g_lbaReady) {
        longest += str::format("; large allocator (d3d9.vrHavokHeapWatchLba): ", g_lbaWalks, " walks, ", g_lbaWalks ? g_lbaChunks / g_lbaWalks : 0,
          " chunks a walk in ", g_lbaPages.size(), " pages, ", g_lbaWalks ? g_lbaMsSum / double(g_lbaWalks) : 0.0, " ms a walk (longest ", g_lbaMsMax,
          "), mode ", g_lbaMode == 0 ? "every check" : g_lbaMode == 1 ? "main loop start only" : "every 8th main loop start");
        lbaBudget();
        g_lbaWalks = 0;
        g_lbaChunks = 0;
        g_lbaMsSum = 0.0;
        g_lbaMsMax = 0.0;
      }

      Logger::info(str::format("VR: Havok heap watch: ", g_hkChecks, " checks in 60 s, ", g_hkChecks ? g_hkNodes / g_hkChecks : 0, " nodes a check, ",
        g_hkChecks ? g_hkMsSum / double(g_hkChecks) : 0.0, " ms a check (longest ", g_hkMsMax, "), broken reports ", g_hkReports,
        "; per pool size: longest list / blocks ", longest));
      g_hkStatsTick = now;
      g_hkChecks = 0;
      g_hkNodes = 0;
      g_hkMsSum = 0.0;
      g_hkMsMax = 0.0;
    }
  }

}
