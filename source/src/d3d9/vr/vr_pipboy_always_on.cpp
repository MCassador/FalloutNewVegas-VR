#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <vector>

#include <windows.h>

#include "../d3d9_include.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_device_probe.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_live_pipboy.h"
#include "vr_pipboy_always_on.h"
#include "vr_pipboy_glass.h"

namespace dxvk {

  double vrGameThreadCyclesPerMs();   // vr_render_passes.cpp (06/12): the game's thread's cycles a ms when computing all along

  namespace {

    using Clock = std::chrono::steady_clock;

    using HeapFn        = void* (__cdecl*)(size_t size);
    using MethodFn      = void  (__thiscall*)(void* object);
    using DrawFn        = void  (__thiscall*)(void* menu, void* texture, uint32_t clearFlags, void* target);
    using AssignFn      = void* (__thiscall*)(void* pointer, void* object);
    using MenuByClassFn = uint8_t* (__cdecl*)(uint32_t id);
    using UpdateInvFn   = void  (__cdecl*)();
    using ColorsFn      = void* (__cdecl*)();
    using GetColorFn    = bool  (__thiscall*)(void* colors, int32_t id, float* rgb);

    // Tile_GetMenuByClass (@fnv 0x00a09030, __cdecl id): the menu's TileMenu, from the array at 0x011F3508
    constexpr uintptr_t MenuByClass = 0x00A09030;
    constexpr uint8_t   MenuByClassPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x81, 0x7D, 0x08, 0xE9, 0x03, 0x00, 0x00, 0x7C };
    // StatsMenu::InitializeStatsMenu (@fnv 0x007dcc80, __thiscall on the StatsMenu): what ShowStatsMenu refreshes
    constexpr uintptr_t InitializeStatsMenu = 0x007DCC80;
    constexpr uint8_t   InitializeStatsMenuPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x4D, 0xFC, 0xE8 };
    // InventoryMenu_UpdateInventoryMenu (@fnv 0x00782a90, __cdecl): the list rebuilt from the player
    constexpr uintptr_t UpdateInventoryMenu = 0x00782A90;
    constexpr uint8_t   UpdateInventoryMenuPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x58, 0xBA, 0xF0, 0x00, 0x64, 0xA1 };
    // SystemColorManager_GetInstance (@fnv 0x00718b60) and SystemColorManager::GetColor (@fnv 0x00719060): colour 4 is
    // the Pip-Boy's (FOPipboyManager_ResetColors, @fnv 0x007f7f40), 3 the terminal's
    constexpr uintptr_t SystemColors    = 0x00718B60;
    constexpr uint8_t   SystemColorsPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xCB, 0x09, 0xF1, 0x00, 0x64, 0xA1 };
    constexpr uintptr_t SystemColorGet  = 0x00719060;
    constexpr uint8_t   SystemColorGetPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xF8, 0x8B, 0x45, 0x08 };
    constexpr int32_t   PipBoyColour    = 4;

    constexpr uint32_t  StatsMenuId     = 1003;
    constexpr uint32_t  InventoryMenuId = 1002;
    constexpr uint32_t  MapMenuId       = 1023;
    constexpr uint32_t  RepairMenuId    = 1035;
    constexpr uint32_t  ItemModMenuId   = 1061;

    // TileMenu: its Menu (Tile_GetMenu, @fnv 0x00a03c90, reads +0x3C). Menu: its TileMenu, id and fade state
    // (Menu::InstantFadeOut, @fnv 0x00a1d9e0, compares +0x24 with 4)
    constexpr uintptr_t TileMenuMenu    = 0x3C;
    constexpr uintptr_t MenuTile        = 0x04;
    constexpr uintptr_t MenuIdOffset    = 0x20;
    constexpr uintptr_t MenuFadeState   = 0x24;
    constexpr uint32_t  FadeShown       = 1;
    constexpr uint32_t  FadeHidden      = 4;
    constexpr uint32_t  FadingIn        = 8;   // 2: fading out

    // FORenderedMenu (FORenderedMenu.h; +0xC0 asserted in interface_rebase_types_FOPipboyManager.h): the colour Render
    // clears with (BackgroundColor, SetQuad), the tint DoEffect gives (m_kMenuLightColor, SetTintColor), Render's accumulator
    constexpr uintptr_t RenderedBackground  = 0xA8;
    constexpr uintptr_t RenderedTint        = 0xC0;
    constexpr uintptr_t RenderedAccumulator = 0xD4;
    // FORenderedTerminal: its root's place, kept by Initialize and given to the root by Draw (@fnv 0x007ff7c0)
    constexpr uintptr_t RendererRootPlace   = 0xD8;

    // OSGlobals*, its quit flag at +1 (as vr_crash_log reads it)
    constexpr uintptr_t OsGlobals = 0x011DEA0C;

    constexpr uintptr_t ImageStart = 0x00400000;
    constexpr uintptr_t ImageEnd   = 0x01300000;

    // Pacing (seconds)
    constexpr float TickEvery       = 0.1f;    // 10 Hz at most
    constexpr float StatsEvery      = 1.0f;
    constexpr float InventoryCheck  = 0.5f;
    constexpr float InventoryStable = 0.5f;
    constexpr float RebuildEvery    = 1.0f;
    // 22/11 (the log: 'list refreshed (435 entries, 56-60 ms)' then 'Hitch: pass 1 took 57-60 ms', every 2-15 s while
    // shooting, the wrist near the face): a rebuild that took this long (ms) waits for the inventory still this long and
    // this long from the last one (s)
    constexpr double SlowRebuildMs  = 20.0;
    // 06/12 (perf, sombras card; log 1536-1910 L3611: the session's first rebuild, 493 entries, 77.27 ms, 2 s after the real Pip-Boy closed:
    // its cost not known yet, so not paced as slow): before the first rebuild the cost is taken from the entries (0.13 ms each: 22/11 435
    // entries 56-60 ms, 06/12 493 entries 77 ms)
    constexpr double GuessMsPerEntry = 0.13;
    // 06/12 (perf, sombras card; L24649 'drew Items ... 109.24 ms max', its pass at 3 % of the thread busy): a draw over this is logged with
    // what the thread did in it
    constexpr double SlowDrawMs     = 20.0;
    constexpr float SlowStable      = 3.0f;
    float SlowRebuildEvery = 120.0f;   // 06/12 (perf-0512 round 24; user: option a): d3d9.vrPipBoyItemsRebuildS (30 = before)
    constexpr float ClosedWait      = 0.75f;
    constexpr float ViewStale       = 0.5f;
    constexpr float TabCheckEvery   = 0.25f;
    constexpr float CostEvery       = 5.0f;
    constexpr float SkipLogEvery    = 3.0f;
    constexpr uint32_t MaxFailures  = 3;

    // ---- the guard: a fault inside a game call goes back to the call's start (as vr_teammate_guard), the chain of
    // the game's exception frames put back as it was

    struct Guarded {
      void*    jump[5];
      uint32_t exceptionChain;
    };

    __thread Guarded* t_guarded = nullptr;
    volatile uintptr_t g_faultAt   = 0;
    volatile DWORD     g_faultCode = 0;

    uint32_t exceptionChain() {
      uint32_t value;
      asm volatile("movl %%fs:0, %0" : "=r"(value));
      return value;
    }

    void setExceptionChain(uint32_t value) {
      asm volatile("movl %0, %%fs:0" : : "r"(value) : "memory");
    }

    void __attribute__((noreturn)) recoverGuarded() {
      __builtin_longjmp(t_guarded->jump, 1);
    }

    LONG WINAPI guardHandler(EXCEPTION_POINTERS* info) {
      if (!t_guarded || !info || !info->ExceptionRecord || !info->ContextRecord)
        return EXCEPTION_CONTINUE_SEARCH;

      DWORD code = info->ExceptionRecord->ExceptionCode;

      if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_INT_DIVIDE_BY_ZERO
       && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;

      g_faultAt   = reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress);
      g_faultCode = code;
      info->ContextRecord->Eip = reinterpret_cast<DWORD>(&recoverGuarded);
      return EXCEPTION_CONTINUE_EXECUTION;
    }

    using GuardedFn = void (*)(void* context);

    bool __attribute__((noinline)) runGuarded(GuardedFn fn, void* context) {
      Guarded guarded;
      guarded.exceptionChain = exceptionChain();

      if (__builtin_setjmp(guarded.jump) == 0) {
        t_guarded = &guarded;
        fn(context);
        t_guarded = nullptr;
        return true;
      }

      t_guarded = nullptr;
      setExceptionChain(guarded.exceptionChain);
      return false;
    }

    // ---- state

    struct MenuRef {
      uint8_t* tile = nullptr;
      uint8_t* menu = nullptr;
      uint8_t* node = nullptr;
      uint32_t fade = 0;
    };

    struct AlwaysOn {
      std::atomic<bool> wanted { false };
      bool              logged     = false;
      int               supported  = -1;
      bool              off        = false;
      bool              saidStaysOff = false;
      bool              handlerSet = false;
      VrGameStateKind   state      = VrGameStateKind::Unknown;

      // The wrist's screen (from the gaze, each frame)
      bool              inView     = false;
      bool              lying      = false;
      Clock::time_point viewAt     = { };

      // The real Pip-Boy
      uint32_t          lastTab    = 0;
      bool              realOpen   = false;
      bool              closedSet  = false;
      Clock::time_point closedAt   = { };
      Clock::time_point tabAt      = { };

      // Our renderer: a FORenderedTerminal of our own (as the console's), never freed
      uint8_t*          renderer   = nullptr;
      bool              colourWarned = false;
      bool              fadeLogged = false;

      // Pacing and data
      Clock::time_point tickAt     = { };
      Clock::time_point statsAt    = { };
      Clock::time_point rebuildAt  = { };
      bool              statsFresh = false;
      bool              invFresh   = false;
      bool              invHas     = false;
      uint64_t          invSig     = 0;
      bool              invPending = false;
      Clock::time_point invChangedAt = { };
      Clock::time_point invCheckAt = { };
      uint32_t          invEntries = 0;     // 06/12 (perf, sombras card): the entries the watch last counted
      // 06/12 (perf, sombras card): the player's cell and when it last changed (for the slow draw's line)
      uint32_t          cellId     = 0;
      Clock::time_point cellAt     = { };
      uint32_t          failures   = 0;
      uint32_t          failLogs   = 0;
      uint32_t          listLogs   = 0;
      uint32_t          drawnTab   = 0;
      bool              readStats  = false;
      bool              readItems  = false;

      // Cost over CostEvery
      Clock::time_point costAt     = { };
      uint32_t          draws      = 0;
      uint32_t          drawsStats = 0;
      uint32_t          drawsItems = 0;
      double            drawMs     = 0.0;
      double            drawMax    = 0.0;
      uint32_t          statsRuns  = 0;
      double            statsMs    = 0.0;
      uint32_t          listRuns   = 0;
      double            listMs     = 0.0;
      uint32_t          skips      = 0;

      // Skips' log
      const char*       skipReason = nullptr;
      Clock::time_point skipLogAt  = { };
      uint32_t          skipLogs   = 0;
    };

    AlwaysOn a;

    template<typename T>
    T& field(void* object, uintptr_t offset) {
      return *reinterpret_cast<T*>(static_cast<uint8_t*>(object) + offset);
    }

    template<typename Fn>
    Fn game(uintptr_t address) {
      return reinterpret_cast<Fn>(address);
    }

    template<typename Fn>
    Fn method(void* object, uintptr_t slot) {
      return *reinterpret_cast<Fn*>(field<uint8_t*>(object, 0) + slot);
    }

    float seconds(Clock::duration d) {
      return std::chrono::duration<float>(d).count();
    }

    double millis(Clock::time_point from, Clock::time_point to) {
      return std::chrono::duration<double, std::milli>(to - from).count();
    }

    // 05/12 (perf-0512, d3d9.vrPipBoyAlwaysOnCopyCheck): readable now, told by copying the bytes (ReadProcessMemory gives FALSE on a page
    // that cannot be read) instead of VirtualQuery (0.07-0.16 ms a call here; 3-18 calls a tick in the shadow pass)
    bool g_copyCheck = true;

    bool now(uintptr_t address, size_t size) {
      if (!address)
        return false;

      if (g_copyCheck && size <= 512 && address + size >= address) {
        uint8_t copy[512];
        SIZE_T got = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), copy, size, &got) && got == size;
      }

      return VrGameMemory::readableNow(address, size);
    }

    bool inImage(uintptr_t value) {
      return value >= ImageStart && value < ImageEnd;
    }

    uint8_t* interfaceManager() {
      return *reinterpret_cast<uint8_t* const*>(VrGame::InterfaceManager);
    }

    const char* tabName(uint32_t id) {
      switch (id) {
        case StatsMenuId:     return "Stats";
        case InventoryMenuId: return "Items";
        case MapMenuId:       return "Map";
        default:              return "none";
      }
    }

    bool supported() {
      if (a.supported >= 0)
        return a.supported != 0;

      struct Prologue {
        uintptr_t      address;
        const uint8_t* bytes;
        size_t         size;
      };

      const Prologue prologues[] = {
        { MenuByClass,                  MenuByClassPrologue,                  sizeof(MenuByClassPrologue) },
        { InitializeStatsMenu,          InitializeStatsMenuPrologue,          sizeof(InitializeStatsMenuPrologue) },
        { UpdateInventoryMenu,          UpdateInventoryMenuPrologue,          sizeof(UpdateInventoryMenuPrologue) },
        { SystemColors,                 SystemColorsPrologue,                 sizeof(SystemColorsPrologue) },
        { SystemColorGet,               SystemColorGetPrologue,               sizeof(SystemColorGetPrologue) },
        { VrGame::TerminalConstruct,    VrGame::TerminalConstructPrologue,    sizeof(VrGame::TerminalConstructPrologue) },
        { VrGame::HeapAllocate,         VrGame::HeapAllocatePrologue,         sizeof(VrGame::HeapAllocatePrologue) },
        { VrGame::NiPointerAssign,      VrGame::NiPointerAssignPrologue,      sizeof(VrGame::NiPointerAssignPrologue) },
      };

      bool ok = true;

      for (const auto& prologue : prologues)
        ok = ok && VrGameMemory::matches(prologue.address, prologue.bytes, prologue.size);

      ok = ok && VrGameMemory::readable(VrGame::InterfaceManager, sizeof(uintptr_t))
              && VrGameMemory::readable(VrGame::InventoryMenuInstance, sizeof(uintptr_t))
              && VrGameMemory::readable(VrGame::MenuMode, 1)
              && VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t));

      a.supported = ok ? 1 : 0;
      return ok;
    }

    void turnOff(const std::string& why) {
      if (a.off)
        return;

      a.off = true;
      Logger::warn(str::format("VR: Pip-Boy always on: turned itself off: ", why,
        " (for this session; the glass shows the last image kept, as before)"));
    }

    void fail(const char* why) {
      a.failures++;

      if (a.failLogs < 30) {
        a.failLogs++;
        Logger::warn(str::format("VR: Pip-Boy always on: failed (", a.failures, " of ", MaxFailures, " in a row): ", why));
      }

      if (a.failures >= MaxFailures)
        turnOff(str::format(MaxFailures, " failures in a row, the last: ", why));
    }

    std::string faultText(const char* what) {
      return str::format("a fault (code 0x", std::hex, uint32_t(g_faultCode), " at 0x", uint32_t(g_faultAt), std::dec,
        ") ", what);
    }

    void noteSkip(const char* reason, Clock::time_point at) {
      a.skips++;

      if (a.skipReason && !std::strcmp(a.skipReason, reason))
        return;

      if (a.skipLogs >= 300 || (a.skipLogAt != Clock::time_point() && seconds(at - a.skipLogAt) < SkipLogEvery))
        return;

      a.skipLogs++;
      a.skipReason = reason;
      a.skipLogAt  = at;
      Logger::info(str::format("VR: Pip-Boy always on: skipped: ", reason));
    }

    /// The menu of that class, checked: its TileMenu and Menu point at each other, its id is the class, its node is one
    bool menuOf(uint32_t id, MenuRef& out, const char*& why) {
      uint8_t* tile = game<MenuByClassFn>(MenuByClass)(id);

      if (!tile) {
        why = "the menu is not created (Tile_GetMenuByClass gave none)";
        return false;
      }

      uintptr_t t = reinterpret_cast<uintptr_t>(tile);

      if (!now(t, TileMenuMenu + sizeof(uintptr_t)) || !inImage(field<uintptr_t>(tile, 0))) {
        why = "the menu's tile cannot be read";
        return false;
      }

      uint8_t* menu = field<uint8_t*>(tile, TileMenuMenu);
      uint8_t* node = field<uint8_t*>(tile, VrGame::TileNode);

      if (!now(reinterpret_cast<uintptr_t>(menu), MenuFadeState + sizeof(uint32_t)) || !inImage(field<uintptr_t>(menu, 0))
       || field<uint8_t*>(menu, MenuTile) != tile || field<uint32_t>(menu, MenuIdOffset) != id) {
        why = "the menu's tile and menu do not match";
        return false;
      }

      if (!now(reinterpret_cast<uintptr_t>(node), VrGame::ObjectFlags + sizeof(uint32_t)) || !inImage(field<uintptr_t>(node, 0))) {
        why = "the menu has no node";
        return false;
      }

      out.tile = tile;
      out.menu = menu;
      out.node = node;
      out.fade = field<uint32_t>(menu, MenuFadeState);
      return true;
    }

    /// While the real Pip-Boy is open: the tab shown (fading in or shown), Repair and Item Mod counted as Items
    void noteTab(Clock::time_point at) {
      if (a.tabAt != Clock::time_point() && seconds(at - a.tabAt) < TabCheckEvery)
        return;

      a.tabAt = at;

      const uint32_t ids[] = { StatsMenuId, InventoryMenuId, MapMenuId, RepairMenuId, ItemModMenuId };

      for (uint32_t id : ids) {
        MenuRef m;
        const char* why = nullptr;

        if (!menuOf(id, m, why) || (m.fade != FadeShown && m.fade != FadingIn))
          continue;

        uint32_t tab = id == RepairMenuId || id == ItemModMenuId ? InventoryMenuId : id;

        if (tab != a.lastTab)
          Logger::info(str::format("VR: Pip-Boy always on: the tab in use in the real Pip-Boy is ", tabName(tab)));

        a.lastTab = tab;
        return;
      }
    }

    // ---- the game's calls, each run guarded

    struct CreateCall {
      uint8_t* node = nullptr;
      uint8_t* menu = nullptr;
    };

    /// 12/11 fix: Initialize (@fnv 0x007feeb0) reads the menu root (+0x14) near its end, `this+0xD8 = root's local
    /// translation`, then moves the root to (30490, 0, 0) (0x01078BB0) out of the HUD's view; with no root it faulted
    /// at 0x007FF52C (the first test's log). The console assigns its node before Initialize; here the tab's menu node
    /// is lent for it, its local translation put back right after (Draw puts it at +0xD8 itself, set per draw)
    void createCall(void* context) {
      auto& c = *static_cast<CreateCall*>(context);
      void* memory = game<HeapFn>(VrGame::HeapAllocate)(VrGame::TerminalSize);

      if (!memory)
        return;

      game<MethodFn>(VrGame::TerminalConstruct)(memory);
      c.menu = static_cast<uint8_t*>(memory);

      game<AssignFn>(VrGame::NiPointerAssign)(c.menu + VrGame::TerminalMenuRoot, c.node);
      method<MethodFn>(c.menu, VrGame::TerminalInitialize)(c.menu);
      game<AssignFn>(VrGame::NiPointerAssign)(c.menu + VrGame::TerminalMenuRoot, nullptr);
    }

    struct DrawCall {
      uint8_t* renderer;
      void*    target;
    };

    void drawCall(void* context) {
      auto& c = *static_cast<DrawCall*>(context);
      method<DrawFn>(c.renderer, VrGame::TerminalDraw)(c.renderer, c.target, 1, nullptr);
    }

    void statsCall(void* context) {
      reinterpret_cast<void (__thiscall*)(void*)>(InitializeStatsMenu)(context);
    }

    void listCall(void*) {
      game<UpdateInvFn>(UpdateInventoryMenu)();
    }

    struct ColourCall {
      float rgb[3] = { };
      bool  found  = false;
    };

    void colourCall(void* context) {
      auto& c = *static_cast<ColourCall*>(context);
      void* colors = game<ColorsFn>(SystemColors)();
      c.found = colors && game<GetColorFn>(SystemColorGet)(colors, PipBoyColour, c.rgb);
    }

    /// Our FORenderedTerminal, made once: constructed and initialized as the console makes its own (its monitor's model
    /// loaded), not opened (its model is not put in the world): only its Render is used
    bool ensureRenderer(uint8_t* node) {
      if (a.renderer)
        return true;

      CreateCall c;
      c.node = node;

      // The lent node's place, put back whatever happens (Initialize moves it out of view)
      float place[3];
      std::memcpy(place, node + VrGame::ObjectLocalTranslation, sizeof(place));

      bool ok = runGuarded(&createCall, &c);
      std::memcpy(node + VrGame::ObjectLocalTranslation, place, sizeof(place));

      if (!ok) {
        if (c.menu && field<void*>(c.menu, VrGame::TerminalMenuRoot) == node)
          game<AssignFn>(VrGame::NiPointerAssign)(c.menu + VrGame::TerminalMenuRoot, nullptr);

        turnOff(faultText("making the renderer (FORenderedTerminal)"));
        return false;
      }

      Logger::info(str::format("VR: Pip-Boy always on: the renderer initialized with the menu's node lent (its place ",
        place[0], " ", place[1], " ", place[2], " kept)"));

      if (!c.menu || !field<bool>(c.menu, VrGame::TerminalInitialized) || !field<void*>(c.menu, RenderedAccumulator)) {
        turnOff(c.menu ? "the renderer (FORenderedTerminal) did not initialize" : "no memory for the renderer");
        return false;
      }

      a.renderer = c.menu;
      Logger::info("VR: Pip-Boy always on: its renderer is made (a FORenderedTerminal of its own, never opened)");
      return true;
    }

    /// The Pip-Boy's colour (4) as clear colour and tint, as FOPipboyManager_ResetColors sets them (alpha 0)
    void setPipBoyColour() {
      ColourCall c;

      if (!runGuarded(&colourCall, &c) || !c.found) {
        if (!a.colourWarned)
          Logger::warn("VR: Pip-Boy always on: the Pip-Boy's colour (4) was not found, the terminal's tint is kept");

        a.colourWarned = true;
        return;
      }

      float colour[4] = { c.rgb[0], c.rgb[1], c.rgb[2], 0.0f };
      std::memcpy(a.renderer + RenderedBackground, colour, sizeof(colour));
      std::memcpy(a.renderer + RenderedTint, colour, sizeof(colour));
    }

    void refreshStats(const MenuRef& m, Clock::time_point at) {
      auto start = Clock::now();
      bool ok = runGuarded(&statsCall, m.menu);
      auto end = Clock::now();

      if (!ok) {
        turnOff(faultText("refreshing the Stats menu (InitializeStatsMenu)"));
        return;
      }

      a.statsAt    = at;
      a.statsFresh = true;
      a.statsRuns++;
      a.statsMs += millis(start, end);
    }

    // 22/11: the last rebuild's cost (ms), for the pacing of the next
    double g_lastListMs = 0.0;

    void rebuildList(const MenuRef& m, Clock::time_point at) {
      uint8_t* instance = *reinterpret_cast<uint8_t* const*>(VrGame::InventoryMenuInstance);

      if (instance != m.menu) {
        fail("the inventory menu is not the game's InventoryMenu instance");
        return;
      }

      auto start = Clock::now();
      bool ok = runGuarded(&listCall, nullptr);
      auto end = Clock::now();

      if (!ok) {
        turnOff(faultText("rebuilding the inventory list (UpdateInventoryMenu)"));
        return;
      }

      double ms = millis(start, end);
      uint64_t sig = 0;
      uint32_t entries = 0;
      // 06/12 round 24 (perf-0512): each rebuild with its cost and the time since the last (or since the real Pip-Boy closed)
      double since = a.rebuildAt == Clock::time_point() ? -1.0 : double(seconds(at - a.rebuildAt));
      static uint32_t s_rebuildLogs = 0;

      if (s_rebuildLogs < 300) {
        s_rebuildLogs++;
        Logger::info(str::format("VR: Pip-Boy always on: Items list rebuilt in ", int(ms * 100.0 + 0.5) / 100.0, " ms, ",
          since < 0.0 ? std::string("the first") : str::format(int(since + 0.5), " s since the last"), " (slow lists at most every ",
          SlowRebuildEvery, " s, d3d9.vrPipBoyItemsRebuildS)"));
      }

      a.invHas     = vrPlayerInventorySignature(sig, entries);
      a.invSig     = sig;
      a.invPending = false;
      a.invFresh   = true;
      a.rebuildAt  = at;
      a.listRuns++;
      a.listMs += ms;
      g_lastListMs = ms;

      static bool saidSlow = false;

      if (ms > SlowRebuildMs && !saidSlow) {
        saidSlow = true;
        Logger::info(str::format("VR: Pip-Boy always on: the Items list's rebuild took ", int(ms * 100.0 + 0.5) / 100.0, " ms (", entries,
          " entries): rebuilt after ", SlowStable, " s without inventory changes and ", SlowRebuildEvery, " s from the last (a hitch each time)"));
      }

      if (a.listLogs < 60) {
        a.listLogs++;
        Logger::info(str::format("VR: Pip-Boy always on: list refreshed (inventory changed; ", entries, " entries, ",
          int(ms * 100.0 + 0.5) / 100.0, " ms)"));
      }
    }

    /// Debug, once per tab: the drawn texture read back once (a GPU wait), its pixels compared with its corner (the
    /// clear colour): how many of a 32x32 grid differ
    std::string readBack(void* target) {
      auto* texture = static_cast<IDirect3DTexture9*>(vrPipBoyGlassD3DOf(target));

      if (!texture)
        return "no Direct3D texture";

      IDirect3DSurface9* surface = nullptr;
      IDirect3DSurface9* copy    = nullptr;
      IDirect3DDevice9*  device  = nullptr;
      D3DSURFACE_DESC    desc    = { };
      std::string        result  = "not read";

      if (SUCCEEDED(texture->GetSurfaceLevel(0, &surface)) && surface && SUCCEEDED(surface->GetDesc(&desc))
       && SUCCEEDED(texture->GetDevice(&device)) && device
       && SUCCEEDED(device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr))
       && copy && SUCCEEDED(device->GetRenderTargetData(surface, copy))) {
        D3DLOCKED_RECT locked = { };

        if (SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY)) && locked.pBits) {
          bool four = desc.Format == D3DFMT_A8R8G8B8 || desc.Format == D3DFMT_X8R8G8B8;

          if (four) {
            auto pixel = [&](uint32_t x, uint32_t y) {
              return reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(locked.pBits) + size_t(y) * locked.Pitch)[x];
            };

            // 12/11: the corner is the clear colour only at the very edge (the glass's mask); the background the menu sits on is
            // the commonest sampled colour. Counted: the samples that differ from it, and a hash of all of them (Stats and
            // Items must differ in it, the first test's counts were the same for both: it only saw the background and the mask)
            std::vector<uint32_t> samples;
            samples.reserve(64 * 64);
            uint64_t hash = 1469598103934665603ull;
            uint32_t opaque = 0;

            for (uint32_t j = 0; j < 64; j++) {
              for (uint32_t i = 0; i < 64; i++) {
                uint32_t p = pixel((i * 2 + 1) * desc.Width / 128, (j * 2 + 1) * desc.Height / 128);
                samples.push_back(p & 0xFFFFFFu);
                opaque += (p >> 24) ? 1 : 0;
                hash = (hash ^ p) * 1099511628211ull;
              }
            }

            std::vector<uint32_t> sorted = samples;
            std::sort(sorted.begin(), sorted.end());
            uint32_t background = 0, best = 0;

            for (size_t i = 0; i < sorted.size();) {
              size_t k = i;

              while (k < sorted.size() && sorted[k] == sorted[i])
                k++;

              if (k - i > best) {
                best = uint32_t(k - i);
                background = sorted[i];
              }

              i = k;
            }

            uint32_t differ = uint32_t(samples.size()) - best;
            result = str::format(differ > 8 ? "yes" : "no", " (", differ, " of ", samples.size(), " sampled differ from the background 0x",
              std::hex, background, std::dec, ", ", opaque, " with alpha, hash ", std::hex, uint32_t(hash ^ (hash >> 32)), std::dec, ")");
          } else {
            result = str::format("format ", uint32_t(desc.Format), " not compared");
          }

          copy->UnlockRect();
        }
      }

      if (copy)    copy->Release();
      if (device)  device->Release();
      if (surface) surface->Release();

      return str::format("into texture 0x", std::hex, reinterpret_cast<uintptr_t>(texture), std::dec, " (", desc.Width,
        "x", desc.Height, ", format ", uint32_t(desc.Format), "), glass texture 0x", std::hex,
        reinterpret_cast<uintptr_t>(vrPipBoyGlassShownD3D()), std::dec, ", non-empty pixels: ", result);
    }

    void draw(const MenuRef& m, uint32_t tab, void* target) {
      if (!ensureRenderer(m.node))
        return;

      setPipBoyColour();

      // FORenderedTerminal's Draw (@fnv 0x007ff7c0) puts its root at +0xD8 (the place kept by Initialize) and updates
      // it: the node's own place given, so it stays where the game has it
      float place[3];
      std::memcpy(place, m.node + VrGame::ObjectLocalTranslation, sizeof(place));
      std::memcpy(a.renderer + RendererRootPlace, place, sizeof(place));

      // The node's own culling, put back after (Render shows it for its pass and culls it again)
      uint32_t& flags = field<uint32_t>(m.node, VrGame::ObjectFlags);
      uint32_t  saved = flags;

      game<AssignFn>(VrGame::NiPointerAssign)(a.renderer + VrGame::TerminalMenuRoot, m.node);
      // DoEffect reads the drawn tile's height (trait 0xFB0) for a menu other than the Pip-Boy
      field<void*>(a.renderer, VrGame::TerminalMenuTile) = m.tile;

      DrawCall c = { a.renderer, target };
      // 06/12 (perf, sombras card): what this thread did in a slow draw (its cycles, the textures made, the process' file reads and faults)
      ULONG64 cycles0 = 0;
      QueryThreadCycleTime(GetCurrentThread(), &cycles0);
      const uint32_t texMade0 = g_vrProbeCount[0];
      const double   texMs0   = g_vrProbeMs[0];
      IO_COUNTERS io0 = { };
      GetProcessIoCounters(GetCurrentProcess(), &io0);
      auto start = Clock::now();
      bool ok = runGuarded(&drawCall, &c);
      auto end = Clock::now();

      field<void*>(a.renderer, VrGame::TerminalMenuTile) = nullptr;
      game<AssignFn>(VrGame::NiPointerAssign)(a.renderer + VrGame::TerminalMenuRoot, nullptr);
      flags = (flags & ~VrGame::ObjectFlagAppCulled) | (saved & VrGame::ObjectFlagAppCulled);
      std::memcpy(m.node + VrGame::ObjectLocalTranslation, place, sizeof(place));

      if (!ok) {
        turnOff(faultText(str::format("drawing the ", tabName(tab), " menu").c_str()));
        return;
      }

      double ms = millis(start, end);
      vrPipBoyGlassLiveDrawn();

      if (ms > SlowDrawMs) {
        static uint32_t slowLogs = 0;

        if (slowLogs < 60) {
          slowLogs++;
          ULONG64 cycles1 = 0;
          QueryThreadCycleTime(GetCurrentThread(), &cycles1);
          IO_COUNTERS io1 = { };
          GetProcessIoCounters(GetCurrentProcess(), &io1);
          const double perMs = vrGameThreadCyclesPerMs();
          const double busy = perMs > 0.0 && cycles1 > cycles0 ? 100.0 * double(cycles1 - cycles0) / ms / perMs : -1.0;
          const double sinceCell = a.cellAt == Clock::time_point() ? -1.0 : double(seconds(end - a.cellAt));
          Logger::info(str::format("VR: Pip-Boy always on: a slow ", tabName(tab), " draw, ", int(ms * 100.0 + 0.5) / 100.0, " ms: this thread busy ",
            busy < 0.0 ? std::string("?") : str::format(int(busy + 0.5), " %"), " of it (the rest waited: a lock, the disk), textures made in it ",
            g_vrProbeCount[0] - texMade0, " in ", int((g_vrProbeMs[0] - texMs0) * 100.0 + 0.5) / 100.0, " ms, the process' file reads ",
            io1.ReadOperationCount - io0.ReadOperationCount, " (", (io1.ReadTransferCount - io0.ReadTransferCount) / 1024, " KB), the player's cell ",
            str::format(std::hex, a.cellId), std::dec, sinceCell < 0.0 ? std::string(" (no change seen)") : str::format(" changed ", int(sinceCell * 10.0 + 0.5) / 10.0, " s ago"),
            "; the Items list ", a.invEntries, " entries (", slowLogs == 60 ? "the last such line)" : "at most 60 lines)"));
        }
      }

      a.failures   = 0;
      a.skipReason = nullptr;
      a.draws++;
      (tab == StatsMenuId ? a.drawsStats : a.drawsItems)++;
      a.drawMs += ms;
      a.drawMax = std::max(a.drawMax, ms);

      if (tab != a.drawnTab) {
        a.drawnTab = tab;
        Logger::info(str::format("VR: Pip-Boy always on: drew ", tabName(tab), " (first since the tab changed, ",
          int(ms * 100.0 + 0.5) / 100.0, " ms)"));
      }

      // Debug (this test): once per tab, the result read back
      bool& checked = tab == StatsMenuId ? a.readStats : a.readItems;

      if (!checked) {
        checked = true;
        Logger::info(str::format("VR: Pip-Boy always on: drew ", tabName(tab), " ", readBack(target),
          "; the node at ", place[0], " ", place[1], " ", place[2], ", fade state ", m.fade));
      }
    }

    void logCost(Clock::time_point at) {
      if (a.costAt == Clock::time_point()) {
        a.costAt = at;
        return;
      }

      float span = seconds(at - a.costAt);

      if (span < CostEvery)
        return;

      if (a.draws || a.statsRuns || a.listRuns) {
        const char* tab = a.drawsStats >= a.drawsItems ? "Stats" : "Items";

        Logger::info(str::format("VR: Pip-Boy always on: drew ", tab, " at ", int(a.draws / span * 10.0f + 0.5f) / 10.0f,
          " Hz, ", a.draws ? int(a.drawMs / a.draws * 100.0 + 0.5) / 100.0 : 0.0, " ms avg (",
          int(a.drawMax * 100.0 + 0.5) / 100.0, " ms max) over ", int(span + 0.5f), " s (Stats ", a.drawsStats,
          ", Items ", a.drawsItems, "); stats refreshed ", a.statsRuns, "x (",
          a.statsRuns ? int(a.statsMs / a.statsRuns * 100.0 + 0.5) / 100.0 : 0.0, " ms avg), list refreshed ",
          a.listRuns, "x (", a.listRuns ? int(a.listMs / a.listRuns * 100.0 + 0.5) / 100.0 : 0.0, " ms avg); ",
          a.skips, " ticks skipped"));
      }

      a.costAt = at;
      a.draws = a.drawsStats = a.drawsItems = a.statsRuns = a.listRuns = a.skips = 0;
      a.drawMs = a.drawMax = a.statsMs = a.listMs = 0.0;
    }

    bool quitting() {
      // 21/11: the remembered check (the game's OSGlobals live the whole session; VirtualQuery costs ~1 ms here)
      if (!VrGameMemory::readable(OsGlobals, sizeof(uintptr_t)))
        return false;

      uintptr_t os = *reinterpret_cast<const uintptr_t*>(OsGlobals);
      return os && VrGameMemory::readable(os, 2) && *reinterpret_cast<const uint8_t*>(os + 1) != 0;
    }

    bool playerControlsOff() {
      uintptr_t player = *reinterpret_cast<const uintptr_t*>(VrGame::Player);

      if (!player || !VrGameMemory::readable(player + VrGame::PlayerDisabledControls, 1))   // 21/11: remembered check (as above)
        return false;

      return (*reinterpret_cast<const uint8_t*>(player + VrGame::PlayerDisabledControls) & 1) != 0;
    }

    /// Why nothing may be drawn now (null: it may)
    const char* gate(bool consoleShown, Clock::time_point at) {
      if (a.state == VrGameStateKind::Unknown || a.state == VrGameStateKind::Loading || a.state == VrGameStateKind::MainMenu)
        return "not in the game (loading or the main menu)";

      if (a.state != VrGameStateKind::InGame)
        return "a menu is open (or the Pip-Boy)";

      if (quitting())
        return "the game is quitting";

      uint8_t* manager = interfaceManager();

      if (!manager)
        return "no interface";

      if (field<uint32_t>(manager, VrGame::InterfacePipBoyState) != 0)
        return "the real Pip-Boy is open, opening or closing";

      if (a.closedSet && seconds(at - a.closedAt) < ClosedWait)
        return "the real Pip-Boy has just closed";

      if (*reinterpret_cast<const uint8_t*>(VrGame::MenuMode))
        return "the game is in menu mode";

      if (field<uint8_t>(manager, VrGame::InterfaceInRenderedMenu) || field<void*>(manager, VrGame::InterfaceRenderedMenu))
        return "a rendered menu (a terminal) is up";

      if (consoleShown)
        return "the console's terminal is shown";

      if (a.lying)
        return "the player is lying down";

      if (a.viewAt == Clock::time_point() || seconds(at - a.viewAt) > ViewStale || !a.inView)
        return "the wrist's screen is not in view";

      if (playerControlsOff())
        return "the player's controls are off (a cutscene)";

      return nullptr;
    }

  }


  // 06/12 round 24 (perf-0512): the slow Items list's rebuild at most every \p seconds
  void vrSetPipBoyItemsRebuildS(float seconds) {
    SlowRebuildEvery = std::clamp(seconds, 5.0f, 3600.0f);
    Logger::info(str::format("VR: Pip-Boy always on: a slow Items list (over ", SlowRebuildMs, " ms to rebuild) rebuilt at most every ", SlowRebuildEvery,
      " s on the closed glass (d3d9.vrPipBoyItemsRebuildS; 30 = before 06/12; the real Pip-Boy's own list stays immediate)"));
  }


  void vrSetPipBoyAlwaysOn(bool enabled) {
    bool before = a.wanted.exchange(enabled);

    if (!a.logged || before != enabled)
      Logger::info(enabled ? "VR: Pip-Boy always on: on (test: the closed glass shows the game's hidden Pip-Boy menu, live)"
                           : "VR: Pip-Boy always on: off");

    a.logged = true;

    if (enabled && a.off && !a.saidStaysOff) {
      a.saidStaysOff = true;
      Logger::info("VR: Pip-Boy always on: it turned itself off earlier this session and stays off until the game restarts");
    }
  }


  bool vrPipBoyAlwaysOnHealthy() {
    return a.wanted && !a.off && supported();
  }


  void vrPipBoyAlwaysOnSetView(bool screenInView, bool lying) {
    a.inView = screenInView;
    a.lying  = lying;
    a.viewAt = Clock::now();
  }


  // 15/11 (PvP, d3d9.vrPvpPerf): its menu draws (0.36 ms, 8 a second) and list rebuilds (3.6-4 ms) paused in a match
  static std::atomic<bool> g_pvpPause { false };

  void vrPipBoyAlwaysOnPvpPause(bool pause) {
    g_pvpPause = pause;
  }

  void vrPipBoyAlwaysOnFrame(VrGameStateKind state) {
    a.state = state;

    if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
      a.statsFresh = false;
      a.invFresh   = false;
      a.invHas     = false;
      a.invPending = false;
    }

    if (!a.wanted || a.off || g_pvpPause || !supported())
      return;

    auto at = Clock::now();
    uint8_t* manager = interfaceManager();
    uint32_t pipBoy  = manager ? field<uint32_t>(manager, VrGame::InterfacePipBoyState) : 0;

    // 06/12 (perf, sombras card): the player's cell, for the slow draw's line (TESObjectREFR +0x40 parent cell, its form id)
    if (state == VrGameStateKind::InGame) {
      uintptr_t player = VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
      uintptr_t cell = player && VrGameMemory::readable(player + 0x40, 4) ? *reinterpret_cast<const uintptr_t*>(player + 0x40) : 0;
      uint32_t id = cell && VrGameMemory::readable(cell + VrGame::FormId, 4) ? *reinterpret_cast<const uint32_t*>(cell + VrGame::FormId) : 0;

      if (id && id != a.cellId) {
        a.cellId = id;
        a.cellAt = at;
      }
    }

    if (pipBoy != 0) {
      a.realOpen = true;

      if (pipBoy == 3)
        noteTab(at);
    } else if (a.realOpen) {
      // Closed: the game's lists were current while it was open (the live watch rebuilds the list meanwhile)
      a.realOpen   = false;
      a.closedSet  = true;
      a.closedAt   = at;
      a.statsFresh = true;
      a.statsAt    = at;
      a.invFresh   = true;
      a.invHas     = false;
      a.invPending = false;
      a.rebuildAt  = at;   // 06/12 round 24: the game's own list was current at the close: the slow rebuild's wait counts from here
    }

    // Closed, the Items tab last used: the player's inventory watched (twice a second) for a rebuild before a draw
    if (pipBoy == 0 && state == VrGameStateKind::InGame && a.lastTab == InventoryMenuId
     && (a.invCheckAt == Clock::time_point() || seconds(at - a.invCheckAt) >= InventoryCheck)) {
      a.invCheckAt = at;
      uint64_t sig = 0;
      uint32_t entries = 0;

      if (vrPlayerInventorySignature(sig, entries)) {
        a.invEntries = entries;

        if (!a.invHas) {
          a.invHas = true;
          a.invSig = sig;
        } else if (sig != a.invSig) {
          a.invSig       = sig;
          a.invPending   = true;
          a.invChangedAt = at;
        }
      }
    }
  }


  void vrPipBoyAlwaysOnBeforeMenuDraw() {
    // DoEffect's fields (FORenderedMenu.h, read at 0x007FBEF4..0x007FC008)
    constexpr uintptr_t BlurRadius     = 0x40;
    constexpr uintptr_t BlurIntensity  = 0x44;
    constexpr uintptr_t ScanlineScale  = 0x48;
    constexpr uintptr_t DoScanlines    = 0x4C;
    constexpr uintptr_t PulseIntensity = 0x8C;   // added to the blur intensity
    constexpr uintptr_t PulseRadius    = 0x90;   // added to the blur radius
    static bool     matchedThisOpen = false;
    static uint32_t matchLogs       = 0;
    static bool     saidNoRenderer  = false;

    // 21/11 (the FPS sampler: the game's thread found 557 times in 900 frames in this function's VirtualQuery, inside the shadow pass;
    // VirtualQuery costs ~1 ms in this process): the interface manager (the game's, for the whole session) and the Pip-Boy's rendered
    // menu (made once) checked with the remembered check, not a fresh VirtualQuery each call
    uint8_t* manager = interfaceManager();
    uint8_t* pipBoy  = manager && VrGameMemory::readable(reinterpret_cast<uintptr_t>(manager) + VrGame::InterfaceRenderedMenu, sizeof(void*))
      ? field<uint8_t*>(manager, VrGame::InterfaceRenderedMenu) : nullptr;

    if (!pipBoy || pipBoy != reinterpret_cast<uint8_t* (__cdecl*)()>(VrGame::GetPipBoy)() || !field<uint8_t>(manager, VrGame::InterfaceInRenderedMenu)
     || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(pipBoy), RenderedTint + 16)) {
      matchedThisOpen = false;
      return;
    }

    if (!vrPipBoyGlassMatchEffect())
      return;

    if (!a.renderer) {
      if (!saidNoRenderer) {
        saidNoRenderer = true;
        Logger::info("VR: Pip-Boy screen: the open menu's effect NOT matched yet: the always-on renderer is not made (always on off, or not drawn yet this session); the game's Pip-Boy effect kept");
      }

      return;
    }

    if (!matchedThisOpen && matchLogs < 40) {
      matchLogs++;
      const float* tint = reinterpret_cast<const float*>(pipBoy + RenderedTint);
      const float* ours = reinterpret_cast<const float*>(a.renderer + RenderedTint);
      Logger::info(str::format("VR: Pip-Boy screen: the open menu's effect set to the closed glass's: blur radius ",
        field<float>(pipBoy, BlurRadius), " -> ", field<float>(a.renderer, BlurRadius), ", blur intensity ",
        field<float>(pipBoy, BlurIntensity), " -> ", field<float>(a.renderer, BlurIntensity), ", scanlines ",
        uint32_t(field<uint8_t>(pipBoy, DoScanlines)), "/", field<float>(pipBoy, ScanlineScale), " -> ",
        uint32_t(field<uint8_t>(a.renderer, DoScanlines)), "/", field<float>(a.renderer, ScanlineScale), ", pulse +",
        field<float>(pipBoy, PulseIntensity), "/+", field<float>(pipBoy, PulseRadius), " -> +",
        field<float>(a.renderer, PulseIntensity), "/+", field<float>(a.renderer, PulseRadius), "; tint (Pip-Boy ",
        tint[0], " ", tint[1], " ", tint[2], ", glass ", ours[0], " ", ours[1], " ", ours[2], ")"));
    }

    matchedThisOpen = true;
    field<float>(pipBoy, BlurRadius)     = field<float>(a.renderer, BlurRadius);
    field<float>(pipBoy, BlurIntensity)  = field<float>(a.renderer, BlurIntensity);
    field<float>(pipBoy, ScanlineScale)  = field<float>(a.renderer, ScanlineScale);
    field<uint8_t>(pipBoy, DoScanlines)  = field<uint8_t>(a.renderer, DoScanlines);
    field<float>(pipBoy, PulseIntensity) = field<float>(a.renderer, PulseIntensity);
    field<float>(pipBoy, PulseRadius)    = field<float>(a.renderer, PulseRadius);
  }


  void vrPipBoyAlwaysOnCopyCheckConfigure(bool on) {
    g_copyCheck = on;
    Logger::info(on ? "VR: Pip-Boy always on: its memory tests by a copy (d3d9.vrPipBoyAlwaysOnCopyCheck True; VirtualQuery 0.07-0.16 ms a call)"
                    : "VR: Pip-Boy always on: its memory tests by VirtualQuery, as before (d3d9.vrPipBoyAlwaysOnCopyCheck False)");
  }


  void vrPipBoyAlwaysOnOffscreen(bool consoleShown) {
    // 16/11 (logs-1611 luneta-renascer L8939: "drew Stats at 7 Hz" with the PvP pause on): the draws are here, the pause
    // only stopped vrPipBoyAlwaysOnFrame's watch
    if (!a.wanted || a.off || g_pvpPause)
      return;

    auto at = Clock::now();

    if (a.tickAt != Clock::time_point() && seconds(at - a.tickAt) < TickEvery)
      return;

    a.tickAt = at;
    logCost(at);

    if (!supported()) {
      turnOff("the game's functions were not found where expected (another version or plugin?)");
      return;
    }

    if (!a.handlerSet) {
      a.handlerSet = true;

      // First of the handlers: it acts only inside our own guarded calls
      if (!AddVectoredExceptionHandler(1, &guardHandler)) {
        turnOff("its crash guard could not be installed");
        return;
      }
    }

    if (const char* skip = gate(consoleShown, at)) {
      noteSkip(skip, at);
      return;
    }

    uint32_t tab = a.lastTab ? a.lastTab : StatsMenuId;

    if (tab == MapMenuId) {
      noteSkip("the Map tab is not drawn in this version: the glass keeps the last image", at);
      return;
    }

    const char* glassWhy = nullptr;
    void* target = vrPipBoyGlassLiveTarget(&glassWhy);

    if (!target) {
      if (glassWhy && std::strstr(glassWhy, "borrowed"))
        fail(glassWhy);
      else
        noteSkip(glassWhy ? glassWhy : "the glass is not ready", at);

      return;
    }

    MenuRef m;
    const char* why = nullptr;

    if (!menuOf(tab, m, why)) {
      fail(why);
      return;
    }

    // Not while it fades in or out (the real Pip-Boy's tab change or close); hidden (4) as the game leaves it, or shown
    if (m.fade != FadeHidden && m.fade != FadeShown) {
      noteSkip("the menu is fading in or out", at);
      return;
    }

    if (!a.fadeLogged) {
      a.fadeLogged = true;
      Logger::info(str::format("VR: Pip-Boy always on: the ", tabName(tab), " menu found closed with fade state ", m.fade,
        m.fade == FadeHidden ? " (hidden, as preloaded)" : " (shown)", ", its node ",
        (field<uint32_t>(m.node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? "culled" : "not culled"));
    }

    // The data first; the draw on a later tick, after the interface has applied the new values to the tiles
    if (tab == StatsMenuId && (!a.statsFresh || seconds(at - a.statsAt) >= StatsEvery)) {
      refreshStats(m, at);
      return;
    }

    // 06/12 (perf, sombras card): before the session's first rebuild its cost is guessed from the entries (L3611: 493 entries, 77 ms, unpaced)
    const double listMs = g_lastListMs > 0.0 ? g_lastListMs : a.invEntries * GuessMsPerEntry;
    bool slowList = listMs > SlowRebuildMs;
    static bool saidGuess = false;

    if (g_lastListMs <= 0.0 && slowList && !saidGuess) {
      saidGuess = true;
      Logger::info(str::format("VR: Pip-Boy always on: the Items list not rebuilt yet this session, ", a.invEntries, " entries: taken as a slow list (~",
        int(listMs + 0.5), " ms guessed at ", GuessMsPerEntry, " ms an entry), paced as one (at most every ", SlowRebuildEvery, " s)"));
    }

    // 22/11 (crashes applying a weapon mod): never under the Item Mod / Repair menu's entry (vr_live_pipboy.cpp)
    const char* heldWait = nullptr;
    const bool held = tab == InventoryMenuId && vrPipBoyMenuHoldsListItem(&heldWait);
    static bool saidHeld = false;

    if (held && !saidHeld)
      Logger::info(str::format("VR: Pip-Boy always on: the list's rebuild waits (", heldWait, ")"));

    saidHeld = held;

    if (tab == InventoryMenuId && !held && (!a.invFresh || (a.invPending && seconds(at - a.invChangedAt) >= (slowList ? SlowStable : InventoryStable)
     && (a.rebuildAt == Clock::time_point() || seconds(at - a.rebuildAt) >= (slowList ? SlowRebuildEvery : RebuildEvery))))) {
      rebuildList(m, at);
      return;
    }

    draw(m, tab, target);
  }

}
