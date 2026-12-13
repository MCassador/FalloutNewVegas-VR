// 11/11 (user: "the BT's weapon to call it does not show up for us at the start"): TitanFallout gives its Titan Drop
// Marker only after its first-load message box grants the TitanPerk, and both are quest scripts: New Vegas Co-op stops
// quest scripts in a guest's game and skips the start's message boxes. So FNVVR grants the perk (and the marker, if none
// is carried) once per character, when TitanFallout.esp is loaded and the player lacks the perk.
#include <algorithm>
#include <atomic>
#include <string>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_nvcoop_bridge.h"
#include "vr_nvse.h"
#include "vr_net.h"

namespace dxvk {

  namespace {
    // TitanFallout.esp's own form ids (TitanPerk PERK 0x001C27, WeapTitanMarker WEAP 0x000DC3)
    constexpr int TitanPerkId  = 0x001C27;
    constexpr int TitanMarkId  = 0x000DC3;

    void*  g_script = nullptr;
    bool   g_tried  = false;
    bool   g_done   = false;
    double g_wait   = 5.0;
    int    g_tries  = 0;

    // 11/11 (user: "now I have two of them"): the marker is no longer given with the perk: TitanFallout's own quest
    // gives one once the perk is there (it runs in a solo game and for the host). FNVVR looks again this long after the
    // load: none carried (the quest did not run: a co-op guest) gives one, more than one takes the extra ones away
    constexpr double MarkerCheckAfter = 40.0;

    void*  g_markScript = nullptr;
    bool   g_markTried  = false;
    bool   g_markDone   = false;
    double g_markWait   = MarkerCheckAfter;
    int    g_markTries  = 0;

    // 11/11 (user: call the Vertibird as the Drop Marker calls BT): FNVVR's own flare (FNVVR - Chamar Vertibird.esp, its
    // weapon 0x000801) given once per game loaded when it and XRocket.esp are loaded and none is carried: only looked at
    // and added, never more than one (the Drop Marker's double)
    constexpr int FlareWeaponId = 0x000801;

    void*  g_flareScript = nullptr;
    bool   g_flareTried  = false;
    bool   g_flareDone   = false;
    double g_flareWait   = 8.0;
    int    g_flareTries  = 0;

    // 13/11 (user, co-op: "for my friend the BT's weapon and the Vertibird's do not show up"; the friend's logs: he left,
    // began a Quick Start game and joined again: "no Titan Drop Marker and no Titan perk: none given" 13 s after; New
    // Vegas Co-op detaches the guest's quest scripts, so TitanFallout's first-load perk and marker never come): with
    // d3d9.vrCallItemsRecheck (on) the three checks run again every minute in game (a join, a new character, a lost item),
    // a character with neither the perk nor the marker gets both, and every result change and failure is logged
    bool   g_recheck = true;
    constexpr double RecheckEvery = 60.0;
    int    g_flareSaid = -1;
    int    g_markSaid  = -1;
    int    g_perkSaid  = -1;

    // 13/11 (the review of the recheck): a co-op guest's marker looked at 10 s after the load, not 40 (TitanFallout's quest
    // never gives it there, so there is nothing to wait for); a session joined or left (New Vegas Co-op's role changed: a
    // guest's new Quick Start character joining, a host starting to host) looks at all three again within seconds
    constexpr double GuestMarkerAfter = 10.0;
    int    g_roleSeen = -2;
    std::atomic<double> g_grantDt { 0.0 };

    uintptr_t playerRef();

    void checkSoon(bool guest) {
      g_done      = false;
      g_wait      = std::min(g_wait, 3.0);
      g_flareDone = false;
      g_flareWait = std::min(g_flareWait, 4.0);
      g_markDone  = false;
      g_markWait  = std::min(g_markWait, guest ? GuestMarkerAfter : MarkerCheckAfter);
    }

    void watchRole() {
      int role = vrNvcoopRole();

      if (role == g_roleSeen)
        return;

      if (g_roleSeen != -2)
        Logger::info(str::format("VR: Titan: the call items: New Vegas Co-op's role ", g_roleSeen, " -> ", role,
          " (0 none, 1 host, 2 guest): perk, Drop Marker and flare looked at again in a few seconds"));
      else if (role == 2)
        Logger::info("VR: Titan: the call items: a co-op guest's game: the Drop Marker looked at 10 s after the load (its quest does not run here)");

      g_roleSeen = role;

      if (g_recheck)
        checkSoon(role == 2);
    }

    void flareTick(float dt) {
      if (g_flareDone)
        return;

      g_flareWait -= dt;

      if (g_flareWait > 0.0)
        return;

      g_flareWait = 10.0;

      if (!g_flareTried) {
        g_flareTried = true;
        // 11/11 (log: "did not compile", with rW/iX, as other scripts with rW/rS): only the names already proven in the
        // game's compiler (rWho iM iI rR iVal, the Vertibird's scripts); XRocket.esp is the call ESP's master
        std::string text = std::string("ref rWho\nint iM\nint iI\nref rR\nint iVal\nBegin Function { rWho }\n")
          + "set iM to GetModIndex \"FNVVR - Chamar Vertibird.esp\"\n"
          + "if iM >= 255\nSetFunctionValue 5\nreturn\nendif\n"
          + "set iI to " + std::to_string(FlareWeaponId) + "\n"
          + "set rR to BuildRef iM iI\n"
          + "if IsFormValid rR == 0\nSetFunctionValue 3\nreturn\nendif\n"
          + "set iVal to rWho.GetItemCount rR\n"
          + "if iVal > 0\nSetFunctionValue 1\nreturn\nendif\n"
          + "rWho.AddItem rR 1 1\nSetFunctionValue 2\nEnd\n";
        g_flareScript = vrNvseCompile(text.c_str());

        if (!g_flareScript)
          Logger::warn("VR: Vertibird call: the flare's check did not compile: it is not given by FNVVR");
      }

      uintptr_t player = playerRef();

      if (!g_flareScript || !player)
        return;

      double result = -1.0;

      if (!vrNvseNumber(g_flareScript, reinterpret_cast<void*>(player), result)) {
        ++g_flareTries;

        if (g_recheck && g_flareTries <= 3)
          Logger::warn(str::format("VR: Vertibird call: the flare's check did not run (try ", g_flareTries, "): again in 10 s"));

        if (g_flareTries >= 5) {
          g_flareDone = !g_recheck;
          g_flareWait = RecheckEvery;
          g_flareTries = 0;
          Logger::warn(g_recheck ? "VR: Vertibird call: the flare's check could not run (5 tries): tried again in a minute"
                                 : "VR: Vertibird call: the flare's check could not run (5 tries): given up for this game");
        }

        return;
      }

      int r = int(result + 0.5);
      g_flareDone = !g_recheck;
      g_flareWait = RecheckEvery;
      g_flareTries = 0;

      if (g_recheck && r == g_flareSaid && r != 2)
        return;

      g_flareSaid = r;
      Logger::info(r == 0 ? "VR: Vertibird call: XRocket.esp is not loaded: no flare given"
                 : r == 5 ? "VR: Vertibird call: FNVVR - Chamar Vertibird.esp is not loaded: no flare given (enable it in MO2)"
                 : r == 1 ? "VR: Vertibird call: the flare (Sinalizador do Vertibird) is carried already"
                 : r == 2 ? "VR: Vertibird call: the flare (Sinalizador do Vertibird) given, in the Pip-Boy's weapons"
                          : "VR: Vertibird call: the flare's weapon was not found in FNVVR - Chamar Vertibird.esp (another version?)");
    }

    uintptr_t playerRef() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    void markerTick(float dt) {
      if (g_markDone)
        return;

      g_markWait -= dt;

      if (g_markWait > 0.0)
        return;

      g_markWait = 10.0;

      if (!g_markTried) {
        g_markTried = true;
        std::string text = std::string("ref rWho\nint iM\nref rP\nref rM\nint iVal\nBegin Function { rWho }\n")
          + "set iM to GetModIndex \"TitanFallout.esp\"\n"
          + "if iM >= 255\nSetFunctionValue 0\nreturn\nendif\n"
          + "set rP to BuildRef iM " + std::to_string(TitanPerkId) + "\n"
          + "set rM to BuildRef iM " + std::to_string(TitanMarkId) + "\n"
          + "if IsFormValid rM == 0\nSetFunctionValue 3\nreturn\nendif\n"
          + "set iVal to rWho.GetItemCount rM\n"
          + "if iVal > 1\nset iVal to iVal - 1\nrWho.RemoveItem rM iVal 1\nset iVal to iVal + 10\nSetFunctionValue iVal\nreturn\nendif\n"
          + "if iVal == 1\nSetFunctionValue 1\nreturn\nendif\n"
          + (g_recheck
              ? std::string("if IsFormValid rP\nif rWho.HasPerk rP == 0\nrWho.AddPerk rP\nrWho.AddItem rM 1 1\nSetFunctionValue 6\nreturn\nendif\nendif\n")
              : std::string("if IsFormValid rP\nif rWho.HasPerk rP == 0\nSetFunctionValue 4\nreturn\nendif\nendif\n"))
          + "rWho.AddItem rM 1 1\nSetFunctionValue 2\nEnd\n";
        g_markScript = vrNvseCompile(text.c_str());

        if (!g_markScript)
          Logger::warn("VR: Titan: the Drop Marker's check did not compile: its count is not looked after by FNVVR");
      }

      uintptr_t player = playerRef();

      if (!g_markScript || !player)
        return;

      double result = -1.0;

      if (!vrNvseNumber(g_markScript, reinterpret_cast<void*>(player), result)) {
        ++g_markTries;

        if (g_recheck && g_markTries <= 3)
          Logger::warn(str::format("VR: Titan: the Drop Marker's check did not run (try ", g_markTries, "): again in 10 s"));

        if (g_markTries >= 5) {
          g_markDone = !g_recheck;
          g_markWait = RecheckEvery;
          g_markTries = 0;
          Logger::warn(g_recheck ? "VR: Titan: the Drop Marker's check could not run (5 tries): tried again in a minute"
                                 : "VR: Titan: the Drop Marker's check could not run (5 tries): given up for this game");
        }

        return;
      }

      int r = int(result + 0.5);
      g_markDone = !g_recheck;
      g_markWait = RecheckEvery;
      g_markTries = 0;

      // Given or taken away is always said; the same answer again is not
      if (g_recheck && r == g_markSaid && r != 2 && r != 6 && r < 10)
        return;

      g_markSaid = r;

      if (r >= 10)
        Logger::info(str::format("VR: Titan: ", r - 10 + 1, " Titan Drop Markers were carried: ", r - 10, " taken away, one kept"));
      else
        Logger::info(r == 0 ? "VR: Titan: TitanFallout.esp is not loaded: no Drop Marker to look after"
                   : r == 1 ? "VR: Titan: one Titan Drop Marker carried, as it should be"
                   : r == 2 ? "VR: Titan: no Titan Drop Marker 40 s after the load (its quest did not give it: a co-op guest?): one given"
                   : r == 4 ? "VR: Titan: no Titan Drop Marker and no Titan perk: none given"
                   : r == 6 ? "VR: Titan: no Titan Drop Marker and no Titan perk (a new character, or a co-op guest's: TitanFallout's quest does not run there): both given by FNVVR (d3d9.vrCallItemsRecheck)"
                            : "VR: Titan: TitanFallout's Drop Marker form was not found at its id (another TitanFallout version?)");
    }
  }


  void vrTitanGrantRecheck(bool on) {
    g_recheck = on;
    Logger::info(on ? "VR: Titan: the call items (TitanFallout's perk and Drop Marker, the Vertibird's flare) looked at again every minute in game; neither perk nor marker: both given (d3d9.vrCallItemsRecheck)"
                    : "VR: Titan: the call items looked at once per game loaded, as before (d3d9.vrCallItemsRecheck=False)");
  }


  void vrTitanGrantReset() {
    g_flareSaid = g_markSaid = g_perkSaid = -1;
    g_done  = false;
    g_wait  = 5.0;
    g_tries = 0;
    g_markDone  = false;
    g_markWait  = MarkerCheckAfter;
    g_markTries = 0;
    g_flareDone  = false;
    g_flareWait  = 8.0;
    g_flareTries = 0;
    // 13/11: the role looked at again (a guest's 10 s marker); time from the last game not carried over
    g_roleSeen   = -2;
    g_grantDt    = 0.0;
  }


  namespace {
    void grantTickNow(float dt);
    std::atomic<bool>   g_grantQueued { false };
  }


  // 12/11 (a crash on an AI thread walking the player's inventory, after our scripts changed it from the frame): the grants'
  // scripts (the perk, the marker, the flare: AddItem and the like) run on the game's main loop, where the AI is not running
  void vrTitanGrantTick(bool inGame, float dt) {
    if (!inGame)
      return;

    double was = g_grantDt.load();
    while (!g_grantDt.compare_exchange_weak(was, was + dt)) { }

    if (g_grantQueued.exchange(true))
      return;

    vrNvseRunOnMainLoop([] {
      g_grantQueued = false;
      float step = float(g_grantDt.exchange(0.0));
      grantTickNow(step);
    }, "the Titan's perk, marker and flare");
  }


  namespace {
  // 16/11 (user, PvP: "the Vertibird and the Titan appear in the Pip-Boy: only with the kills"; logs-1611 duasarmas
  // L1785/L2110: the marker and the flare given on the PvP character): in a PvP session no grant runs; every 5 s the
  // Titan Drop Marker and the Vertibird flare carried are taken by NVCoop's PvpChangeItem, but the active reward's
  void pvpSweep(float dt) {
    static double wait = 0.0;
    static void* countScript = nullptr;
    static bool tried = false;
    wait -= dt;
    if (wait > 0.0)
      return;
    wait = 5.0;

    if (!tried) {
      tried = true;
      // How many of a plugin's own form (the plugin's index and the form's own id as numbers in an array)
      countScript = vrNvseCompile("ref rWho\nint iM\nref rI\nfloat fIndex\nfloat fId\nfloat fUnused\nfloat fUnusedB\n"
        "Begin Function { rWho, fIndex, fId, fUnused, fUnusedB }\nset iM to fIndex\nset rI to BuildRef iM fId\n"
        "if IsFormValid rI == 0\nSetFunctionValue 0\nreturn\nendif\nSetFunctionValue (rWho.GetItemCount rI)\nEnd\n");
      if (!countScript)
        Logger::warn("VR: PvP: the call items' count script did not compile: the Titan marker / flare are not cleared in PvP");
    }

    uintptr_t player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    if (!countScript || !player)
      return;

    uint32_t streak = 0, reward = 0, left = 0;
    vrNetPvpStreak(streak, reward, left);

    struct Item { const char* plugin; uint32_t id; uint32_t reward; const char* what; };
    const Item items[2] = { { "TitanFallout.esp", uint32_t(TitanMarkId), 1, "Titan Drop Marker" },
                            { "FNVVR - Chamar Vertibird.esp", uint32_t(FlareWeaponId), 2, "Vertibird flare" } };
    for (const Item& item : items) {
      int32_t index = vrLoadedPluginIndex(item.plugin);
      if (index < 0)
        continue;
      double count = 0.0;
      if (!vrNvseNumberRefNumbers(countScript, reinterpret_cast<void*>(player), float(index), float(item.id), 0.0f, 0.0f, count))
        continue;
      int32_t keep = reward == item.reward && left ? 1 : 0;
      int32_t extra = int32_t(count) - keep;
      if (extra > 0 && vrNvcoopPvpChangeItem((uint32_t(index) << 24) | item.id, -extra))
        Logger::info(str::format("VR: PvP: ", item.what, " x", extra, " taken from the PvP character (only a killstreak reward gives it)"));
    }
  }

  void grantTickNow(float dt) {
    // 16/11: in a PvP session (loading, the room, the lobby, the match, leaving) the PvP rules, not the grants
    VrNvcoopPvpStatus pvp;
    if (vrNvcoopGetPvpStatus(pvp) && pvp.phase >= VrNvcoopPvpLoadingCharacter && pvp.phase <= VrNvcoopPvpLeaving) {
      // review A10: NVCoop's PvpChangeItem takes items only in the lobby or the match
      if (pvp.phase == VrNvcoopPvpLobby || pvp.phase == VrNvcoopPvpMatch)
        pvpSweep(dt);
      return;
    }

    watchRole();
    markerTick(dt);
    flareTick(dt);

    if (g_done)
      return;

    g_wait -= dt;

    if (g_wait > 0.0)
      return;

    g_wait = 10.0;

    if (!g_tried) {
      g_tried = true;
      std::string text = std::string("ref rWho\nint iM\nref rP\nref rM\nBegin Function { rWho }\n")
        + "set iM to GetModIndex \"TitanFallout.esp\"\n"
        + "if iM >= 255\nSetFunctionValue 0\nreturn\nendif\n"
        + "set rP to BuildRef iM " + std::to_string(TitanPerkId) + "\n"
        + "set rM to BuildRef iM " + std::to_string(TitanMarkId) + "\n"
        + "if IsFormValid rP == 0\nSetFunctionValue 3\nreturn\nendif\n"
        + "if rWho.HasPerk rP\nSetFunctionValue 1\nreturn\nendif\n"
        + "rWho.AddPerk rP\n"
        + "SetFunctionValue 2\nEnd\n";
      g_script = vrNvseCompile(text.c_str());

      if (!g_script)
        Logger::warn("VR: Titan: the TitanFallout perk's script did not compile: its marker is not given by FNVVR");
    }

    uintptr_t player = playerRef();

    if (!g_script || !player)
      return;

    double result = -1.0;

    if (!vrNvseNumber(g_script, reinterpret_cast<void*>(player), result)) {
      ++g_tries;

      if (g_recheck && g_tries <= 3)
        Logger::warn(str::format("VR: Titan: the TitanFallout perk's check did not run (try ", g_tries, "): again in 10 s"));

      if (g_tries >= 5) {
        g_done = !g_recheck;
        g_wait = RecheckEvery;
        g_tries = 0;
        Logger::warn(g_recheck ? "VR: Titan: the TitanFallout perk's check could not run (5 tries): tried again in a minute"
                               : "VR: Titan: the TitanFallout perk's check could not run (5 tries): given up for this game");
      }

      return;
    }

    int r = int(result + 0.5);
    g_done = !g_recheck;
    g_wait = RecheckEvery;
    g_tries = 0;

    if (g_recheck && r == g_perkSaid && r != 2)
      return;

    g_perkSaid = r;
    Logger::info(r == 0 ? "VR: Titan: TitanFallout.esp is not loaded: no Titan perk to give"
               : r == 1 ? "VR: Titan: the player already has TitanFallout's perk (its marker comes from its own quest)"
               : r == 2 ? "VR: Titan: TitanFallout's perk given by FNVVR (its Drop Marker is looked at 40 s after the load)"
                        : "VR: Titan: TitanFallout's perk form was not found at its id (another TitanFallout version?)");
  }
  }

}
