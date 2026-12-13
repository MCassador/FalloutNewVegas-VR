#include <chrono>
#include <cstdint>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_live_pipboy.h"
#include "vr_bullet_time.h"

namespace dxvk {

  namespace {

    // Main::bInMenuMode
    constexpr uintptr_t MenuMode = 0x011DEA2B;

    // Called right after the main loop writes it (mov [MenuMode], dl / al), at the frame's start
    constexpr uintptr_t AfterMenuFlag = 0x007050D0;
    constexpr uintptr_t AfterMenuFlagSites[] = { 0x0086E6E7, 0x0086E7CE };

    // The frame's drawing (the menu's path while the flag is set: it draws the Pip-Boy's screen)
    constexpr uintptr_t RenderDispatch     = 0x0086F450;
    constexpr uintptr_t RenderDispatchSite = 0x0086E8FD;

    // iNumHWThreads:General's value (the AI's helper threads; 1 the single-thread path), and set while they run a job
    constexpr uintptr_t AiThreads     = 0x011C3EA4 + 4;
    constexpr uintptr_t AiThreadsBusy = 0x011DFA19;

    // InterfaceManager*, its Pip-Boy's mode (3 fully open)
    constexpr uintptr_t InterfaceManager = 0x011D8A80;
    constexpr uintptr_t PipBoyModeOffset = 0x4BC;
    constexpr int32_t   PipBoyOpen       = 3;

    using AfterMenuFlagFn  = uint8_t (__cdecl*)();
    using RenderDispatchFn = void (__thiscall*)(void* self);

    bool    g_installed = false;
    bool    g_enabled   = true;
    bool    g_cleared   = false;
    int32_t g_savedThreads = -1;
    // 12/11 (user approved a perf test: the open Pip-Boy 22.9 ms a frame against 16.7 closed, the game's part 9.5 against 4.9):
    // d3d9.vrLivePipBoyOneAiThread, default False: the AI keeps the game's thread count with the Pip-Boy open. RISK: the
    // single thread was added on 28/10 because the first live Pip-Boy (a different hook) HUNG twice (the Pip-Boy menu's path
    // waited for the AI threads the running world had started); the current hook (LIME's way, the flag cleared after the main
    // loop records it) was never run without it
    bool    g_oneAiThread  = false;
    bool    g_liveOpen     = false;

    volatile uint8_t& menuMode() {
      return *reinterpret_cast<volatile uint8_t*>(MenuMode);
    }

    int32_t pipBoyMode() {
      auto manager = *reinterpret_cast<const uint8_t* const*>(InterfaceManager);
      return manager ? *reinterpret_cast<const int32_t*>(manager + PipBoyModeOffset) : 0;
    }

    uint8_t __cdecl afterMenuFlag() {
      auto threads = reinterpret_cast<volatile int32_t*>(AiThreads);
      bool idle = *reinterpret_cast<volatile const uint8_t*>(AiThreadsBusy) == 0;
      bool want = g_enabled && pipBoyMode() == PipBoyOpen;
      g_cleared = false;

      // 12/11 (perf test, user approved): the AI's thread count left as the game has it (d3d9.vrLivePipBoyOneAiThread = False)
      if (!g_oneAiThread) {
        if (want) {
          if (!g_liveOpen) {
            g_liveOpen = true;
            Logger::info(str::format("VR: The Pip-Boy is open, the world keeps running (the AI threads as the game has them: ", *threads,
              "; d3d9.vrLivePipBoyOneAiThread = False)"));
          }

          menuMode() = 0;
          g_cleared  = true;
        } else if (g_liveOpen) {
          g_liveOpen = false;
          Logger::info("VR: The Pip-Boy closed, the world's menu pause is the game's again");
        }

        // A switch of the key while it was on one thread: its count given back once the AI is idle
        if (g_savedThreads >= 0 && idle) {
          *threads = g_savedThreads;
          g_savedThreads = -1;
        }

        return reinterpret_cast<AfterMenuFlagFn>(AfterMenuFlag)();
      }

      if (want) {
        if (g_savedThreads < 0 && idle) {
          g_savedThreads = *threads;
          *threads = 1;
          Logger::info(str::format("VR: The Pip-Boy is open, the world keeps running (the AI on one thread meanwhile, it had ",
            g_savedThreads, ")"));
        }

        // Only once the AI is on its single-thread path
        if (g_savedThreads >= 0) {
          menuMode() = 0;
          g_cleared  = true;
        }
      } else if (g_savedThreads >= 0 && idle) {
        *threads = g_savedThreads;
        g_savedThreads = -1;
        Logger::info("VR: The Pip-Boy closed, the world's menu pause is the game's again");
      }

      return reinterpret_cast<AfterMenuFlagFn>(AfterMenuFlag)();
    }

    uintptr_t g_renderDispatchReached = RenderDispatch;

    void __fastcall renderDispatch(void* self, void* unused) {
      // 01/11: the bullet time's first-person model shown again right before the frame is drawn (the game culls it in
      // its update each frame meanwhile)
      vrBulletTimeBeforeDraw();

      bool restore = g_cleared && menuMode() == 0;

      if (restore)
        menuMode() = 1;

      reinterpret_cast<RenderDispatchFn>(g_renderDispatchReached)(self);

      if (restore)
        menuMode() = 0;
    }

  }


  bool vrInstallLivePipBoy() {
    if (g_installed)
      return true;

    if (!VrGameMemory::readable(AiThreads, sizeof(int32_t)) || !VrGameMemory::readable(InterfaceManager, sizeof(uintptr_t))
     || !VrGameMemory::callTarget(RenderDispatchSite, &g_renderDispatchReached)
     || !VrGameMemory::redirectCall(RenderDispatchSite, g_renderDispatchReached, reinterpret_cast<const void*>(&renderDispatch))) {
      Logger::warn("VR: The frame's drawing call is not where it was found (another mod?), the Pip-Boy pauses the game");
      return false;
    }

    uint32_t hooked = 0;

    for (uintptr_t site : AfterMenuFlagSites)
      hooked += VrGameMemory::redirectCall(site, AfterMenuFlag, reinterpret_cast<const void*>(&afterMenuFlag)) ? 1 : 0;

    g_installed = true;
    Logger::info(str::format("VR: The world can keep running with the Pip-Boy open (", hooked, " of 2 menu flag hooks)"));
    return hooked > 0;
  }


  void vrLivePipBoyKeepHook() {
    // 11/11 (read statically from RealTimeMenus.dll): once the game runs, Real Time Menus writes its own call over the
    // frame's drawing call (0x0086E8FD -> its function, which sets the frozen background's flag with the Pip-Boy open
    // and otherwise jumps to the game's 0x0086F450): ours was left out, so the menu flag was not set back for the
    // drawing and the bullet time's model was not shown again before it. Ours is put back in front, calling theirs.
    static uint32_t puts = 0;

    if (!g_installed || puts >= 20)
      return;

    uintptr_t now = 0;

    if (!VrGameMemory::callTarget(RenderDispatchSite, &now) || now == reinterpret_cast<uintptr_t>(&renderDispatch))
      return;

    if (!VrGameMemory::redirectCall(RenderDispatchSite, now, reinterpret_cast<const void*>(&renderDispatch)))
      return;

    g_renderDispatchReached = now;
    puts++;

    HMODULE module = nullptr;
    char path[MAX_PATH] = { };

    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCSTR>(now), &module) && module)
      GetModuleFileNameA(module, path, MAX_PATH);

    Logger::info(str::format("VR: Pip-Boy: the frame's drawing call (0x0086E8FD) was taken over after ours by ",
      path[0] ? path : "no module", " (0x", std::hex, now, std::dec, "): ours put back in front, it calls that one (",
      puts, ")"));
  }


  void vrSetLivePipBoyEnabled(bool enabled) {
    if (enabled != g_enabled)
      Logger::info(enabled ? "VR: The world keeps running with the Pip-Boy open" : "VR: The Pip-Boy pauses the game");

    g_enabled = enabled;
  }


  void vrSetLivePipBoyOneAiThread(bool one) {
    g_oneAiThread = one;
    Logger::info(one ? "VR: Live Pip-Boy: the AI on one thread while it is open (d3d9.vrLivePipBoyOneAiThread = True, as before)"
                     : "VR: Live Pip-Boy: the AI keeps the game's thread count while it is open (d3d9.vrLivePipBoyOneAiThread = False; perf test - if opening the Pip-Boy ever hangs the game, set it True)");
  }


  bool vrLivePipBoyCleared() {
    return g_cleared;
  }


  namespace {
    bool g_inFront = false;
  }


  void vrSetPipBoyInFront(bool front) {
    if (front != g_inFront)
      Logger::info(front ? "VR: The Pip-Boy's screen opens in front of the player" : "VR: The Pip-Boy's screen is on the wrist");

    g_inFront = front;
  }


  bool vrPipBoyInFront() {
    return g_inFront;
  }


  namespace {

    // 12/11 (crash 18:04: InventoryMenu_FilterFunc on a freed entry, the Pip-Boy open with the world running): the
    // player's inventory watched while the Pip-Boy's inventory menu is up; a change rebuilds the menu's list the way the
    // game does after a drop (InventoryMenu_UpdateInventoryMenu, @fnv 0x00782a90: PopulateInventoryList from the
    // player, ApplyFilter, sort, the selection cleared, the page state loaded back)
    constexpr uintptr_t ExtraListGetByType = 0x00410220;
    constexpr uint8_t   ExtraListGetByTypePrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x89, 0x4D, 0xF4 };
    constexpr uintptr_t RefExtraList       = 0x44;
    constexpr uint32_t  ExtraContainerType = 0x15;

    constexpr uintptr_t UpdateInventoryMenu = 0x00782A90;
    constexpr uint8_t   UpdateInventoryMenuPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x58, 0xBA, 0xF0, 0x00, 0x64, 0xA1 };

    using ExtraByTypeFn    = uint8_t* (__fastcall*)(void* list, void* unused, uint32_t type);
    using UpdateInvMenuFn  = void (__cdecl*)();
    using IsTopMenuFn      = uint32_t (__cdecl*)(uint32_t menuId);
    using WheelVisibleFn   = uint32_t (__fastcall*)(uint8_t* wheel, void* unused);

    bool g_listRefresh = true;

    struct InventoryWatch {
      int      available = -1;
      uint8_t* menu      = nullptr;
      bool     has       = false;
      uint64_t sig       = 0;
      bool     pending   = false;
      bool     saidWait  = false;
      float    since     = 1.0f;
      uint32_t refreshes = 0;
      uint32_t logs      = 0;
    } g_inv;

    bool rd(const void* at, size_t size) {
      return at && VrGameMemory::readable(reinterpret_cast<uintptr_t>(at), size);
    }

    template<typename T>
    T field(const uint8_t* at, uint32_t offset) {
      return *reinterpret_cast<const T*>(at + offset);
    }

    // The player's inventory changes (ExtraContainerChanges' data: the entry list, owner, total weight): every entry's
    // node, form, count and its extra data lists hashed; false if something cannot be read
    bool inventorySignature(uint64_t& sig, uint32_t& entries) {
      if (!VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)))
        return false;

      auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

      if (!player)
        return false;

      uint8_t* extra = reinterpret_cast<ExtraByTypeFn>(ExtraListGetByType)(player + RefExtraList, nullptr, ExtraContainerType);

      if (!rd(extra, 0x10))
        return false;

      auto data = field<uint8_t*>(extra, 0x0C);

      if (!rd(data, 0x10))
        return false;

      uint64_t h = 1469598103934665603ull;
      auto mix = [&h] (uint32_t v) { h ^= v; h *= 1099511628211ull; };

      mix(uint32_t(reinterpret_cast<uintptr_t>(data)));
      mix(field<uint32_t>(data, 8));
      entries = 0;

      auto node = field<uint8_t*>(data, 0);

      for (uint32_t i = 0; node && i < 4096; i++) {
        if (!rd(node, 8))
          return false;

        auto item = field<uint8_t*>(node, 0);
        mix(uint32_t(reinterpret_cast<uintptr_t>(node)));
        mix(uint32_t(reinterpret_cast<uintptr_t>(item)));

        if (item) {
          if (!rd(item, 12))
            return false;

          entries++;
          auto ext = field<uint8_t*>(item, 0);
          mix(uint32_t(reinterpret_cast<uintptr_t>(ext)));
          mix(field<uint32_t>(item, 4));
          mix(field<uint32_t>(item, 8));

          for (uint32_t j = 0; ext && j < 256; j++) {
            if (!rd(ext, 8))
              return false;

            mix(field<uint32_t>(ext, 0));
            ext = field<uint8_t*>(ext, 4);
          }
        }

        node = field<uint8_t*>(node, 4);
      }

      sig = h;
      return true;
    }

    // 22/11 (crashes 14:32:14 and 14:35:28 applying a weapon mod in the Pip-Boy, Weapons of the New Millenia): the Item
    // Mod menu keeps the inventory list's entry it was opened on (InitItemModMenu, @fnv 0x00784710, from InventoryMenu's
    // selection, in 0x011D9F58) and reads it on its clicks (ItemModMenu::DoClick, @fnv 0x007838a0: 0x00783A98 on Back,
    // ItemModItem 0x00783BF3 on Apply); the Repair menu the same (0x011DA760). The entry is the list box's own
    // (PopulateInventoryList, @fnv 0x00719ef0, sets the list's flag 1 and RemoveAll then deletes the items): any
    // UpdateInventoryMenu (0x00782A90) under the menu frees it. Both crashes read it freed and reused (its extra list
    // "Colt" = 0x746C6F43; a form 0x199E0073 and extra list 0x0009D500). Our rebuild's IsTopMenu(Inventory) test did not
    // see the Item Mod menu: it is one of the Pip-Boy's 'main four', not on the menu stack (Menu+0x14 = 0 in the dump),
    // so IsTopMenuID (@fnv 0x00702450) answers the inventory tile's _visible, still 1 while the inventory fades out.
    // The game clears both item globals going back to the list (0x007048F0: ResetItemModMenu 0x007846A0 /
    // ResetRepairMenu 0x007B6FB0, before its own UpdateInventoryMenu).
    struct HeldItemMenu {
      uint32_t    id;
      uintptr_t   instance;
      uintptr_t   item;
      const char* name;
      const char* wait;
    };

    constexpr HeldItemMenu HeldItemMenus[] = {
      { 1061, 0x011D9F54, 0x011D9F58, "Item Mod",
        "the Item Mod menu holds the list's entry being modded: a rebuild would free it (d3d9.vrItemModGuard)" },
      { 1035, 0x011DA75C, 0x011DA760, "Repair",
        "the Repair menu holds the list's entry being repaired: a rebuild would free it (d3d9.vrItemModGuard)" },
    };

    // Menu_IsMenuVisible (@fnv 0x007027b0): one byte per menu id, the menu tile's _visible
    constexpr uintptr_t MenuVisibleFlags  = 0x011F308F;
    // InventoryMenu::m_kItemList (ListBox<ItemChange*> at +0xB8): its first node {ListBoxItem*, next} at +4;
    // ListBoxItem {tile, entry}; an entry {extra lists' node {ExtraDataList*, next}, count, form}
    constexpr uintptr_t InventoryMenuList = 0xB8;

    bool g_itemModGuard = true;

    struct HeldWatch {
      uintptr_t item      = 0;
      uintptr_t form      = 0;
      uintptr_t extra     = 0;
      bool      known     = false;
      uintptr_t saidStale = 0;
    };

    HeldWatch g_held[2];
    uint32_t  g_heldLogs = 0;

    uintptr_t readPtr(uintptr_t at) {
      return at && VrGameMemory::readable(at, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(at) : 0;
    }

    // A live entry's form (+8) and its first extra list (+0: the node {ExtraDataList*, next})
    bool entryKey(uintptr_t entry, uintptr_t& form, uintptr_t& extra) {
      if (!entry || !VrGameMemory::readable(entry, 12))
        return false;

      form = *reinterpret_cast<const uintptr_t*>(entry + 8);
      uintptr_t node = *reinterpret_cast<const uintptr_t*>(entry);
      extra = node ? readPtr(node) : 0;
      return true;
    }

    // The inventory list's entries: `item` itself if it is one (only compared, never read), else (form != 0) the
    // entry of that form whose first extra list is `extra`; 0 if none. `count`: the entries walked
    uintptr_t inventoryListFind(uintptr_t inventoryMenu, uintptr_t item, uintptr_t form, uintptr_t extra, uint32_t* count) {
      uintptr_t node = inventoryMenu + InventoryMenuList + 4;
      uint32_t n = 0;
      uintptr_t found = 0;

      for (uint32_t i = 0; node && i < 8192 && VrGameMemory::readable(node, 8); i++) {
        uintptr_t lbItem = *reinterpret_cast<const uintptr_t*>(node);

        if (lbItem && VrGameMemory::readable(lbItem, 8)) {
          uintptr_t entry = *reinterpret_cast<const uintptr_t*>(lbItem + 4);

          if (entry) {
            n++;

            if (item && entry == item) {
              found = entry;
              break;
            }

            uintptr_t f = 0, x = 0;

            if (!item && form && entryKey(entry, f, x) && f == form && x == extra) {
              found = entry;
              break;
            }
          }
        }

        node = *reinterpret_cast<const uintptr_t*>(node + 4);
      }

      if (count)
        *count = n;

      return found;
    }

    // Each frame with the Pip-Boy open: the Item Mod / Repair menu's entry must still be in the inventory list. If the
    // game rebuilt the list under it (a script's EquipItem / RemoveItem with the world running, Interface::UpdateInventory
    // @fnv 0x00704af0), the menu is pointed at the same stack in the new list (same form, same ExtraDataList)
    void checkHeldItems() {
      uintptr_t inventoryMenu = readPtr(VrGame::InventoryMenuInstance);

      for (size_t i = 0; i < 2; i++) {
        const HeldItemMenu& m = HeldItemMenus[i];
        HeldWatch& w = g_held[i];
        uintptr_t instance = readPtr(m.instance);
        uintptr_t item = readPtr(m.item);
        bool shown = VrGameMemory::readable(MenuVisibleFlags + m.id, 1)
                  && *reinterpret_cast<const uint8_t*>(MenuVisibleFlags + m.id);

        if (!inventoryMenu || !instance || !item || !shown) {
          w = HeldWatch();
          continue;
        }

        if (inventoryListFind(inventoryMenu, item, 0, 0, nullptr)) {
          uintptr_t form = 0, extra = 0;

          if (entryKey(item, form, extra)) {
            w.item  = item;
            w.form  = form;
            w.extra = extra;
            w.known = true;
          }

          w.saidStale = 0;
          continue;
        }

        if (w.saidStale == item)
          continue;

        w.saidStale = item;
        uint32_t entries = 0;

        if (!w.known || w.item != item) {
          if (g_heldLogs++ < 40)
            Logger::warn(str::format("VR: Item mod guard: the ", m.name, " menu's entry 0x", std::hex, item, std::dec,
              " is not in the inventory list and was never seen in it: nothing done (its next click may crash)"));
          continue;
        }

        uintptr_t fresh = inventoryListFind(inventoryMenu, 0, w.form, w.extra, &entries);

        if (fresh) {
          *reinterpret_cast<uintptr_t*>(m.item) = fresh;

          if (g_heldLogs++ < 40)
            Logger::warn(str::format("VR: Item mod guard: the inventory list was rebuilt under the ", m.name,
              " menu (not by FNVVR: its rebuild waits for this menu); the entry 0x", std::hex, item,
              " was freed with it, the menu now uses the same stack in the new list (0x", fresh, ", form 0x", w.form,
              ", extra list 0x", w.extra, std::dec, ", ", entries, " entries walked)"));

          w.item = fresh;
          w.saidStale = 0;
        } else {
          if (g_heldLogs++ < 40)
            Logger::warn(str::format("VR: Item mod guard: the inventory list was rebuilt under the ", m.name,
              " menu and its entry 0x", std::hex, item, " freed; no stack of form 0x", w.form, " with extra list 0x",
              w.extra, std::dec, " in the new list (", entries, " entries): nothing done (its next click may crash)"));

          w.known = false;
        }
      }
    }

  }


  bool vrPlayerInventorySignature(uint64_t& sig, uint32_t& entries) {
    static int available = -1;

    if (available < 0)
      available = VrGameMemory::matches(ExtraListGetByType, ExtraListGetByTypePrologue, sizeof(ExtraListGetByTypePrologue)) ? 1 : 0;

    return available && inventorySignature(sig, entries);
  }


  void vrSetItemModGuard(bool enabled) {
    g_itemModGuard = enabled;
    Logger::info(enabled
      ? "VR: Item mod guard: on (d3d9.vrItemModGuard): FNVVR's inventory list rebuilds wait while the Item Mod / Repair menu holds an entry of the list, and that entry is checked each frame"
      : "VR: Item mod guard: off (d3d9.vrItemModGuard = False): the 21/11 behaviour");
  }


  bool vrPipBoyMenuHoldsListItem(const char** wait) {
    if (!g_itemModGuard)
      return false;

    for (const HeldItemMenu& m : HeldItemMenus) {
      if (readPtr(m.instance) && readPtr(m.item)) {
        if (wait)
          *wait = m.wait;

        return true;
      }
    }

    return false;
  }


  void vrSetPipBoyListRefresh(bool enabled) {
    static bool first = true;

    if (first || enabled != g_listRefresh)
      Logger::info(enabled ? "VR: Pip-Boy: the inventory list is rebuilt when the inventory changes with it open (PipBoyListRefresh=1)"
                           : "VR: Pip-Boy: the inventory list is the game's, not rebuilt (PipBoyListRefresh=0)");

    first = false;
    g_listRefresh = enabled;
  }


  void vrLivePipBoyInventoryWatch(bool open, bool menuOver, float dt) {
    g_inv.since += dt;

    if (open && g_itemModGuard)
      checkHeldItems();

    if (g_inv.available < 0) {
      g_inv.available = VrGameMemory::matches(ExtraListGetByType, ExtraListGetByTypePrologue, sizeof(ExtraListGetByTypePrologue))
        && VrGameMemory::matches(UpdateInventoryMenu, UpdateInventoryMenuPrologue, sizeof(UpdateInventoryMenuPrologue))
        && VrGameMemory::matches(VrGame::IsTopMenu, VrGame::IsTopMenuPrologue, sizeof(VrGame::IsTopMenuPrologue))
        && VrGameMemory::matches(VrGame::HotKeyWheelVisible, VrGame::HotKeyWheelVisiblePrologue, sizeof(VrGame::HotKeyWheelVisiblePrologue))
        && VrGameMemory::readable(VrGame::InventoryMenuInstance, sizeof(uintptr_t)) ? 1 : 0;

      if (!g_inv.available)
        Logger::warn("VR: Pip-Boy: the inventory list's rebuild was not found (another version?), the list is the game's");
    }

    uint8_t* menu = g_inv.available && g_listRefresh && open && VrGameMemory::readable(InterfaceManager, sizeof(uintptr_t))
                 && pipBoyMode() == PipBoyOpen ? *reinterpret_cast<uint8_t* const*>(VrGame::InventoryMenuInstance) : nullptr;

    // A new inventory menu is built from the inventory as it is now
    if (!menu || menu != g_inv.menu) {
      g_inv.menu     = menu;
      g_inv.has      = false;
      g_inv.pending  = false;
      g_inv.saidWait = false;

      if (!menu)
        return;
    }

    uint64_t sig = 0;
    uint32_t entries = 0;

    if (!inventorySignature(sig, entries))
      return;

    if (!g_inv.has) {
      g_inv.has = true;
      g_inv.sig = sig;
      return;
    }

    if (sig != g_inv.sig) {
      g_inv.sig = sig;
      g_inv.pending = true;
    }

    if (!g_inv.pending || g_inv.since < 0.25f)
      return;

    // Not under a count box (its callback reads the selection the rebuild clears), another menu on top or the
    // inventory's hotkey wheel: it waits
    const char* wait = nullptr;
    const char* held = nullptr;

    if (vrPipBoyMenuHoldsListItem(&held))
      wait = held;
    else if (menuOver)
      wait = "a menu over the Pip-Boy";
    else if (!(reinterpret_cast<IsTopMenuFn>(VrGame::IsTopMenu)(VrGame::InventoryMenuId) & 0xFF))
      wait = "another menu on top of the inventory";
    else if (reinterpret_cast<WheelVisibleFn>(VrGame::HotKeyWheelVisible)(menu + VrGame::InventoryMenuHotKeyWheel, nullptr) & 0xFF)
      wait = "its hotkey wheel shown";

    if (wait) {
      if (!g_inv.saidWait && g_inv.logs < 60) {
        g_inv.logs++;
        Logger::info(str::format("VR: Pip-Boy: inventory changed - the list's rebuild waits (", wait, ")"));
      }

      g_inv.saidWait = true;
      return;
    }

    auto start = std::chrono::steady_clock::now();
    reinterpret_cast<UpdateInvMenuFn>(UpdateInventoryMenu)();
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

    g_inv.pending  = false;
    g_inv.saidWait = false;
    g_inv.since    = 0.0f;
    g_inv.refreshes++;

    if (g_inv.logs < 60 || g_inv.refreshes % 50 == 0) {
      g_inv.logs++;
      Logger::info(str::format("VR: Pip-Boy: inventory changed - list refreshed (", entries, " entries, ",
        int(ms * 10.0 + 0.5) / 10.0, " ms, ", g_inv.refreshes, " so far)"));
    }
  }

}
