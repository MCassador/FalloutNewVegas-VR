#include <cstdint>
#include <string>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_state.h"
#include "vr_live_pipboy.h"

namespace dxvk {

  namespace {

    using IsInStartMenuFn = bool (__cdecl*)();
    using IsPipBoyShownFn = bool (__cdecl*)();
    using IsMenuActiveFn  = bool (__cdecl*)(uint32_t menuId, uint32_t unused);

    // 29/10: the menus Real Time Menus keeps the world running in (the game's flag cleared there), and the boxes shown
    // over them: Message, Container, Dialog, LockPick, Quantity, Barter, Hacking, Computers, RepairServices,
    // CompanionWheel, Recipe; (user: the Pip-Boy open as a little screen, Real Time Menus keeping the world running in
    // it) the Pip-Boy's: Inventory, Stats, Map; (user: V.A.T.S.'s buttons do nothing, as the menus did) V.A.T.S.;
    // (user, print: the weapon mod editor opened cut up) the weapon mods' and the repair menu opened from the Pip-Boy
    constexpr uint32_t LiveMenus[] = { 0x3E9, 0x3F0, 0x3F1, 0x3F6, 0x3F8, 0x41D, 0x41F, 0x421, 0x422, 0x433, 0x435,
                                       0x3EA, 0x3EB, 0x3FF, 0x420, 0x425, 0x40B };

    // Any of the live menus open but the Pip-Boy's own (Inventory, Stats, Map)
    bool otherMenuOpen() {
      for (uint32_t id : LiveMenus) {
        if (id != 0x3EA && id != 0x3EB && id != 0x3FF && reinterpret_cast<IsMenuActiveFn>(VrGame::IsMenuActive)(id, 0))
          return true;
      }

      return false;
    }

    uint32_t g_liveMenuId = 0;

    bool liveMenuOpen() {
      for (uint32_t id : LiveMenus) {
        if (reinterpret_cast<IsMenuActiveFn>(VrGame::IsMenuActive)(id, 0)) {
          g_liveMenuId = id;
          return true;
        }
      }

      g_liveMenuId = 0;
      return false;
    }

  }


  bool VrGameState::initialize() {
    m_available = VrGameMemory::matches(VrGame::IsInStartMenu,
        VrGame::IsInStartMenuPrologue, sizeof(VrGame::IsInStartMenuPrologue))
      && VrGameMemory::matches(VrGame::IsPipBoyShown,
        VrGame::IsPipBoyShownPrologue, sizeof(VrGame::IsPipBoyShownPrologue))
      && VrGameMemory::readable(VrGame::LoadingMenu, sizeof(uintptr_t))
      && VrGameMemory::readable(VrGame::MenuMode, sizeof(uint8_t));

    return m_available;
  }


  VrGameStateKind VrGameState::read() const {
    if (!m_available)
      return VrGameStateKind::Unknown;

    // The main menu is checked first: the loading screen shown while the
    // game starts still exists behind it
    if (reinterpret_cast<IsInStartMenuFn>(VrGame::IsInStartMenu)()) {
      m_wasPipBoy = false;
      return VrGameStateKind::MainMenu;
    }

    if (*reinterpret_cast<const uintptr_t*>(VrGame::LoadingMenu)) {
      m_wasPipBoy = false;
      return VrGameStateKind::Loading;
    }

    // 28/10: the Pip-Boy open with the world running, the flag cleared by us; 29/10 (user: the pause menu cut up as
    // the HUD with New Vegas Co-op, which keeps the world running in it and clears the flag): the pause menu while it
    // exists (in game it is made when it opens)
    bool mode    = *reinterpret_cast<const uint8_t*>(VrGame::MenuMode) != 0;
    bool cleared = vrLivePipBoyCleared();
    bool start   = VrGameMemory::readable(VrGame::StartMenuGlobal, sizeof(uintptr_t))
                && *reinterpret_cast<const uintptr_t*>(VrGame::StartMenuGlobal);
    bool live    = liveMenuOpen();

    if (mode || cleared || start || live) {
      bool pipBoy = reinterpret_cast<IsPipBoyShownFn>(VrGame::IsPipBoyShown)();
      bool startShown = reinterpret_cast<IsMenuActiveFn>(VrGame::IsMenuActive)(0x3F5, 0);
      m_why = (mode ? 1u : 0u) | (cleared ? 2u : 0u) | (start ? 4u : 0u) | (live ? 8u : 0u) | (pipBoy ? 16u : 0u) | (startShown ? 32u : 0u);

      // 12/11 (user: in his Vertibird, invisible and stuck; the log: "menu", only the HUD open, the menu mode 0): no
      // menu shows, none is in the menu mode, the Pip-Boy is shut: a pause menu's object left over (New Vegas Co-op keeps
      // the world running in it) or the live Pip-Boy's flag left set holds no menu. After 1.5 s of that, the game
      // 12/11 review: also once the Pip-Boy was the last state (its closing kept as the Pip-Boy below, 29/10): a close that
      // never ends (the same left-over signs, no menu mode) held "Pip-Boy" for good; let go after 3 s (a close takes under 1)
      if (!mode && !live && !pipBoy && !startShown) {
        uint32_t now = GetTickCount();

        if (!m_staleSince)
          m_staleSince = now ? now : 1;

        if (now - m_staleSince >= (m_wasPipBoy ? 3000u : 1500u)) {
          if (!m_staleSaid) {
            m_staleSaid = true;
            Logger::warn(str::format("VR: Game state: \"menu\" with no menu shown for ", now - m_staleSince, " ms (",
              start ? "a pause menu's object left with no pause menu shown" : "", start && cleared ? ", " : "",
              cleared ? "the live Pip-Boy's flag left set with the Pip-Boy shut" : "", m_wasPipBoy ? ", after the Pip-Boy closed" : "",
              "): taken as in game"));
          }

          m_wasPipBoy = false;
          return VrGameStateKind::InGame;
        }
      } else {
        if (m_staleSaid)
          Logger::info("VR: Game state: a real menu again (the left-over menu signs no longer the only ones)");

        m_staleSince = 0;
        m_staleSaid  = false;
      }

      // 29/10 (user: walking back with the Pip-Boy open and closing it, the hand stays where it was, stretched back;
      // the log: Pip-Boy, then menu a moment, then the game): the Pip-Boy closing is the Pip-Boy still (the arms placed
      // at the controllers), until the game is back or another menu opens over it
      if (!pipBoy && m_wasPipBoy && !otherMenuOpen() && !(VrGameMemory::readable(VrGame::StartMenuGlobal, sizeof(uintptr_t))
        && *reinterpret_cast<const uintptr_t*>(VrGame::StartMenuGlobal)))
        pipBoy = true;

      m_wasPipBoy = pipBoy;
      return pipBoy ? VrGameStateKind::PipBoy : VrGameStateKind::Menu;
    }

    m_wasPipBoy = false;
    m_staleSince = 0;

    if (m_staleSaid) {
      m_staleSaid = false;
      Logger::info("VR: Game state: the left-over menu signs gone");
    }

    return VrGameStateKind::InGame;
  }


  std::string VrGameState::why() const {
    return str::format("menu mode ", (m_why & 1) ? 1 : 0, ", live Pip-Boy flag ", (m_why & 2) ? 1 : 0,
      ", a pause menu's object ", (m_why & 4) ? 1 : 0, " (shown ", (m_why & 32) ? 1 : 0, "), a live menu ", (m_why & 8) ? 1 : 0,
      ", the Pip-Boy shown ", (m_why & 16) ? 1 : 0);
  }


  const char* VrGameState::name(VrGameStateKind kind) {
    switch (kind) {
      case VrGameStateKind::MainMenu: return "main menu";
      case VrGameStateKind::Loading:  return "loading";
      case VrGameStateKind::Menu:     return "menu";
      case VrGameStateKind::PipBoy:   return "Pip-Boy";
      case VrGameStateKind::InGame:   return "in game";
      default:                        return "unknown";
    }
  }


  // 02/12: the live menu found open by the last read (0: none), for the frame gen's skip reasons
  uint32_t vrGameStateLiveMenuId() {
    return g_liveMenuId;
  }

}
