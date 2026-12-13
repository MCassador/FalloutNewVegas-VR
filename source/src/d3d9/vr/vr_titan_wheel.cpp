// 13/11 (user: "give our BT (TitanFallout's) the companion command wheel, like the new BT-7274 has"; "just copy and paste it to
// the new one"): the game's Companion Commands wheel for TitanFallout's BT. How it works: vr_titan_wheel.h.
#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_nvse.h"
#include "vr_titan_wheel.h"

namespace dxvk {

  // vr_weapon_hand.cpp: our own TitanFallout BT nearest the player with nobody in it (0 none), its distance (m); the VR menu's
  // BT orders (0 follow, 1 stay, 2 dismiss) and what they show (0 follows, 1 stays, 2 dismissed, 3 no BT of ours near, 4 piloted)
  uintptr_t vrTitanWheelTarget(float& metres);
  void vrTitanOrder(uint32_t order);
  uint32_t vrTitanOrderState();
  bool vrOptionsMenuEnglish();

  namespace {

    // CompanionWheelMenu (menu 1075): the open one (0x011D92B8, set by OpenCompanionMenu 0x00754DE0, cleared by its destructor),
    // its vtable (ctor 0x00754B40), tiles[16] at +0x28 (tile 0 aggressive, tile 2 wait/follow), its companion, and its four
    // toggles' bytes (+0x6D aggressive, +0x6F "following": the wheel reads them from the companion's script variables
    // FollowerSwitchAggressive and Waiting, -1 when the script has none, as TitanFallout's); Tile's int setter 0x00700320
    // (__thiscall: the value id 0x100F, the int)
    constexpr uintptr_t WheelMenuGlobal    = 0x011D92B8;
    constexpr uintptr_t WheelMenuVtable    = 0x01071D0C;
    constexpr uintptr_t WheelTiles         = 0x28;
    constexpr uintptr_t WheelCompanion     = 0x68;
    constexpr uintptr_t WheelAggressive    = 0x6D;
    constexpr uintptr_t WheelFollowing     = 0x6F;
    constexpr uint32_t  TileValueId        = 0x100F;
    constexpr uintptr_t TileSetInt         = 0x00700320;
    constexpr uint8_t   TileSetIntPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x6A, 0x01, 0xDB, 0x45, 0x0C };
    using TileSetIntFn = void (__fastcall*)(uintptr_t tile, void* unused, uint32_t id, int32_t value);

    // The Activate command (0x005B59F0): its flag 0 skips the OnActivate block (checked before it is used)
    constexpr uintptr_t ActivateCommand    = 0x005B59F0;
    constexpr uint8_t   ActivateCommandPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };

    // What the wheel/dialogue asks (FNVVRBTPedido, set by the plugin's result scripts)
    constexpr int AskStay      = 1;
    constexpr int AskFollow    = 2;
    constexpr int AskAggressive = 3;
    constexpr int AskPassive   = 4;
    constexpr int AskDismiss   = 5;
    constexpr int AskRepair    = 6;

    // The trigger that pressed the VR menu's row let go this long before the wheel opens; how long a request waits for the game
    // (s); the wheel's watch: the request read this often, the watch ended this long after the last menu
    constexpr float ReleaseTime   = 0.35f;
    constexpr float RequestMaxWait = 10.0f;
    constexpr float PollEvery     = 0.1f;
    constexpr float QuietEnd      = 4.0f;
    constexpr float OpenSeenWait  = 2.0f;

    enum class Phase { Idle, Release, Opening, Armed };

    bool              g_on    = true;
    float             g_range = 60.0f;
    std::atomic<bool> g_asked { false };
    std::string       g_askedFrom;
    Phase             g_phase = Phase::Idle;
    float             g_wait  = 0.0f;
    float             g_held  = 0.0f;
    uintptr_t         g_target = 0;
    uint32_t          g_targetId = 0;
    bool              g_fixed  = false;
    bool              g_seen   = false;
    float             g_quiet  = 0.0f;
    float             g_poll   = 0.0f;
    float             g_sinceOpen = 0.0f;
    float             g_aggression = 1.0f;
    uint32_t          g_opens  = 0;

    // 14/11 (user: "I want that clicking B near it opens the wheel"): B on foot near our BT. Keys; how often the nearness is looked
    // at (s); no press counts this long after getting out of the Titan (getting out is B held there)
    bool      g_button     = true;
    float     g_buttonRange = 4.0f;
    bool      g_hint       = true;
    bool      g_menuRow    = false;
    constexpr float NearEvery   = 0.1f;
    constexpr float ExitLockout = 2.0f;
    bool      g_bWas       = false;   // B held last frame (anywhere)
    bool      g_bRaw       = false;   // B held now (for the wait before the wheel opens: B is the menus' Back)
    bool      g_bTaken     = false;   // this press of B is ours (kept from the game until let go)
    bool      g_pilotWas   = false;
    float     g_lockout    = 0.0f;
    float     g_nearWait   = 0.0f;
    bool      g_near       = false;
    float     g_nearMetres = 0.0f;
    uint32_t  g_nearLogs   = 0;
    uint32_t  g_bOpens     = 0;

    // The scripts: the actions on BT (no plugin needed), the plugin's globals (compiles only with FNVVR - BT Comandos.esp), the messages
    void* g_actScript = nullptr;
    void* g_cmdScript = nullptr;
    void* g_sayScript = nullptr;
    bool  g_actTried  = false;
    bool  g_cmdTried  = false;
    bool  g_sayTried  = false;

    uintptr_t playerRef() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    uint32_t formId(uintptr_t form) {
      return form && VrGameMemory::readable(form + VrGame::FormId, 4) ? *reinterpret_cast<const uint32_t*>(form + VrGame::FormId) : 0;
    }

    bool menuMode() {
      return VrGameMemory::readable(VrGame::MenuMode, 1) && *reinterpret_cast<const uint8_t*>(VrGame::MenuMode) != 0;
    }

    void compileScripts() {
      if (!g_actTried) {
        g_actTried = true;
        // (names only of those proven in the game's compiler: rBT fA fB fC fD fV)
        g_actScript = vrNvseCompile(
          "ref rBT\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\n"
          "Begin Function { rBT, fA, fB, fC, fD }\n"
          "if IsFormValid rBT == 0\nSetFunctionValue 0\nreturn\nendif\n"
          "if fA == 0\n"
          "if rBT.GetDead\nSetFunctionValue 3\nreturn\nendif\n"
          "if rBT.GetPlayerTeammate == 0\nSetFunctionValue 2\nreturn\nendif\n"
          "rBT.Activate player 0\nSetFunctionValue 1\nreturn\nendif\n"
          "if fA == 1\nset fV to rBT.GetAV Aggression\nSetFunctionValue fV\nreturn\nendif\n"
          "if fA == 2\nrBT.SetAV Aggression fB\nset fV to rBT.GetAV Aggression\nSetFunctionValue fV\nreturn\nendif\n"
          "if fA == 3\n"
          "if player.GetItemCount SpareParts < 1\nSetFunctionValue 2\nreturn\nendif\n"
          "player.RemoveItem SpareParts 1 1\nrBT.RestoreAV Health 100\nPlaySound UIRepairWeapon\n"
          "set fV to rBT.GetHealthPercentage\nset fV to fV + 10\nSetFunctionValue fV\nreturn\nendif\n"
          "SetFunctionValue -1\nEnd\n");
        Logger::info(str::format("VR: Titan wheel: BT's actions script (open the wheel by Activate with the flag 0, aggression, repair) ",
          g_actScript ? "compiled" : "did NOT compile (no wheel)"));
      }

      if (!g_cmdTried) {
        g_cmdTried = true;
        g_cmdScript = vrNvseCompile(
          "ref rBT\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\n"
          "Begin Function { rBT, fA, fB, fC, fD }\n"
          "if fA == 1\nset fV to FNVVRBTPedido\nset FNVVRBTPedido to 0\nSetFunctionValue fV\nreturn\nendif\n"
          "if fA == 2\nset FNVVRBTEspera to fB\nSetFunctionValue 1\nreturn\nendif\n"
          "SetFunctionValue -1\nEnd\n");
        Logger::info(str::format("VR: Titan wheel: the plugin's globals (FNVVRBTPedido, FNVVRBTEspera) ",
          g_cmdScript ? "found: FNVVR - BT Comandos.esp is loaded, the wheel's buttons and the dialogue's orders work"
                      : "NOT found (FNVVR - BT Comandos.esp is not loaded?): the wheel opens, but only its stimpak button does something"));
      }

      if (!g_sayTried) {
        g_sayTried = true;
        g_sayScript = vrNvseCompile(
          "ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "if fB == 0\n"
          "if fA == 1\nMessageEx \"Nenhum BT seu por perto\"\n"
          "elseif fA == 2\nMessageEx \"Saia do BT antes\"\n"
          "elseif fA == 3\nMessageEx \"BT muito danificado: nao recebe ordens\"\n"
          "elseif fA == 4\nMessageEx \"Ative 'FNVVR - BT Comandos.esp' no MO2 para os comandos\"\n"
          "elseif fA == 5\nMessageEx \"BT reparado (-1 Spare Parts)\"\n"
          "elseif fA == 6\nMessageEx \"Sem Spare Parts para reparar o BT\"\n"
          "elseif fA == 7\nMessageEx \"BT: agressivo\"\n"
          "elseif fA == 8\nMessageEx \"BT: passivo\"\n"
          "elseif fA == 9\nMessageEx \"Roda do BT desligada (d3d9.vrTitanWheel)\"\n"
          "elseif fA == 10\nMessageEx \"BT destruido\"\n"
          "elseif fA == 11\nMessageEx \"A roda do BT nao abriu\"\n"
          "endif\n"
          "else\n"
          "if fA == 1\nMessageEx \"No BT of yours nearby\"\n"
          "elseif fA == 2\nMessageEx \"Get out of BT first\"\n"
          "elseif fA == 3\nMessageEx \"BT is too damaged to take orders\"\n"
          "elseif fA == 4\nMessageEx \"Enable 'FNVVR - BT Comandos.esp' in MO2 for the commands\"\n"
          "elseif fA == 5\nMessageEx \"BT repaired (-1 Spare Parts)\"\n"
          "elseif fA == 6\nMessageEx \"No Spare Parts to repair BT\"\n"
          "elseif fA == 7\nMessageEx \"BT: aggressive\"\n"
          "elseif fA == 8\nMessageEx \"BT: passive\"\n"
          "elseif fA == 9\nMessageEx \"BT's wheel is off (d3d9.vrTitanWheel)\"\n"
          "elseif fA == 10\nMessageEx \"BT is destroyed\"\n"
          "elseif fA == 11\nMessageEx \"BT's wheel did not open\"\n"
          "endif\n"
          "endif\nEnd\n");
      }
    }

    void say(int code) {
      compileScripts();
      uintptr_t player = playerRef();

      if (g_sayScript && player)
        vrNvseRunRefNumbers(g_sayScript, reinterpret_cast<void*>(player), float(code), vrOptionsMenuEnglish() ? 1.0f : 0.0f, 0.0f);
    }

    // The actions script on BT: its answer (-1 did not run)
    double act(uintptr_t bt, float mode, float value = 0.0f) {
      double result = -1.0;

      if (!g_actScript || !vrNvseNumberRefNumbers(g_actScript, reinterpret_cast<void*>(bt), mode, value, 0.0f, 0.0f, result))
        return -1.0;

      return result;
    }

    // The plugin's globals: mode 1 reads and clears the request, 2 sets FNVVRBTEspera
    double command(float mode, float value = 0.0f) {
      double result = -1.0;

      if (!g_cmdScript || !vrNvseNumberRefNumbers(g_cmdScript, reinterpret_cast<void*>(g_target), mode, value, 0.0f, 0.0f, result))
        return -1.0;

      return result;
    }

    void setWaiting(bool stays) {
      if (g_cmdScript)
        command(2.0f, stays ? 1.0f : 0.0f);
    }

    void reset(const char* why) {
      if (g_phase != Phase::Idle && why)
        Logger::info(str::format("VR: Titan wheel: the wheel's watch ended (", why, ")"));

      g_phase  = Phase::Idle;
      g_target = 0;
      g_fixed  = false;
      g_seen   = false;
    }

    // The open wheel's companion is our BT: its bytes and tiles from BT's real state (once)
    void fixWheel() {
      if (g_fixed || !VrGameMemory::readable(WheelMenuGlobal, 4))
        return;

      uintptr_t menu = *reinterpret_cast<const uintptr_t*>(WheelMenuGlobal);

      if (!menu || !VrGameMemory::readableNow(menu, 0x80))
        return;

      if (*reinterpret_cast<const uintptr_t*>(menu) != WheelMenuVtable)
        return;

      uintptr_t companion = *reinterpret_cast<const uintptr_t*>(menu + WheelCompanion);

      if (!g_seen) {
        g_seen = true;
        Logger::info(str::format("VR: Titan wheel: the Companion Commands wheel is open (", g_sinceOpen, " s after the activation), its companion 0x",
          std::hex, formId(companion), std::dec, companion == g_target ? " = our BT" : " - NOT our BT (left as the game made it)"));
      }

      if (companion != g_target)
        return;

      g_fixed = true;
      bool stays = vrTitanOrderState() == 1;
      bool aggressive = g_aggression >= 1.0f;
      uint8_t wasFollowing = *reinterpret_cast<const uint8_t*>(menu + WheelFollowing);
      uint8_t wasAggressive = *reinterpret_cast<const uint8_t*>(menu + WheelAggressive);
      *reinterpret_cast<uint8_t*>(menu + WheelFollowing)  = stays ? 0 : 1;
      *reinterpret_cast<uint8_t*>(menu + WheelAggressive) = aggressive ? 1 : 0;
      const char* tiles = "not set (Tile's setter not as expected)";

      if (VrGameMemory::matches(TileSetInt, TileSetIntPrologue, sizeof(TileSetIntPrologue))) {
        uintptr_t tile0 = *reinterpret_cast<const uintptr_t*>(menu + WheelTiles);
        uintptr_t tile2 = *reinterpret_cast<const uintptr_t*>(menu + WheelTiles + 2 * 4);

        if (tile0)
          reinterpret_cast<TileSetIntFn>(TileSetInt)(tile0, nullptr, TileValueId, aggressive ? 1 : 0);

        // The game's own: tile 2's value is "not following" (OpenCompanionMenu: !followerWait)
        if (tile2)
          reinterpret_cast<TileSetIntFn>(TileSetInt)(tile2, nullptr, TileValueId, stays ? 1 : 0);

        tiles = "set";
      }

      Logger::info(str::format("VR: Titan wheel: the wheel shows BT's state: ", stays ? "staying" : "following", " (the game read ",
        int(wasFollowing), " from its missing Waiting), ", aggressive ? "aggressive" : "passive", " (Aggression ", g_aggression, ", the game read ",
        int(wasAggressive), "); tiles ", tiles));
    }

    void handle(int asked) {
      uint32_t id = formId(g_target);

      switch (asked) {
        case AskStay:
        case AskFollow:
        case AskDismiss: {
          uint32_t order = asked == AskStay ? 1u : asked == AskFollow ? 0u : 2u;
          vrTitanOrder(order);
          setWaiting(asked == AskStay);
          Logger::info(str::format("VR: Titan wheel: BT 0x", std::hex, id, std::dec, " asked to ",
            asked == AskStay ? "wait here" : asked == AskFollow ? "follow" : "leave (dismissed)",
            ": the VR menu's BT order given (it runs once the menus are closed; tags 'VR: Titan: BT told to')"));
          break;
        }

        case AskAggressive:
        case AskPassive: {
          float want = asked == AskAggressive ? 1.0f : 0.0f;
          double now = act(g_target, 2.0f, want);
          g_aggression = now >= 0.0 ? float(now) : g_aggression;
          Logger::info(str::format("VR: Titan wheel: BT 0x", std::hex, id, std::dec, " made ", asked == AskAggressive ? "aggressive" : "passive",
            ": SetAV Aggression ", want, ", now ", now));
          say(asked == AskAggressive ? 7 : 8);
          break;
        }

        case AskRepair: {
          uintptr_t bt = g_target;
          vrNvseRunOnMainLoop([bt, id] {
            double r = act(bt, 3.0f);
            Logger::info(str::format("VR: Titan wheel: BT 0x", std::hex, id, std::dec, " repair: ",
              r >= 10.0 ? str::format("1 Spare Parts used, RestoreAV Health 100, health now ", int((r - 10.0) * 100.0 + 0.5), "%")
              : r == 2.0 ? std::string("no Spare Parts carried") : str::format("the script did not run (", r, ")")));
            say(r >= 10.0 ? 5 : r == 2.0 ? 6 : 11);
          }, "the BT wheel's repair");
          break;
        }

        default:
          Logger::warn(str::format("VR: Titan wheel: unknown request ", asked, " in FNVVRBTPedido (another version of the plugin?): nothing done"));
      }
    }

    void openWheel() {
      // 14/11 (log of 13/11: "asked ..., but the player pilots BT: not opened" 743 times, a message each frame for 10 s): one try per
      // request; a refusal ends it
      reset(nullptr);
      float metres = 0.0f;
      uintptr_t bt = vrTitanWheelTarget(metres);
      uint32_t state = vrTitanOrderState();

      if (!bt) {
        Logger::info(str::format("VR: Titan wheel: asked (", g_askedFrom, "), but ", state == 4 ? "the player pilots BT" : "no BT of ours (TitanFallout's, nobody in it) is here",
          ": not opened"));
        say(state == 4 ? 2 : 1);
        return;
      }

      if (metres > g_range) {
        Logger::info(str::format("VR: Titan wheel: asked (", g_askedFrom, "), our BT 0x", std::hex, formId(bt), std::dec, " is ", metres,
          " m away (d3d9.vrTitanWheelRange ", g_range, "): not opened"));
        say(1);
        return;
      }

      if (!VrGameMemory::matches(ActivateCommand, ActivateCommandPrologue, sizeof(ActivateCommandPrologue))) {
        Logger::warn("VR: Titan wheel: the game's Activate command is not as expected (another executable?): not opened");
        say(11);
        return;
      }

      g_phase    = Phase::Opening;
      g_target   = bt;
      g_targetId = formId(bt);
      uint32_t opens = ++g_opens;

      vrNvseRunOnMainLoop([bt, metres, state, opens] {
        if (g_phase != Phase::Opening || g_target != bt)
          return;

        compileScripts();

        if (!g_actScript) {
          reset(nullptr);
          say(11);
          return;
        }

        double aggression = act(bt, 1.0f);
        g_aggression = aggression >= 0.0 ? float(aggression) : 1.0f;

        // Our plugin's lines ("Follow me." or "Wait here.") follow BT's real order; a request left over is dropped
        double left = g_cmdScript ? command(1.0f) : -1.0;
        setWaiting(state == 1);

        double r = act(bt, 0.0f);
        int answer = int(r + (r >= 0.0 ? 0.5 : -0.5));
        Logger::info(str::format("VR: Titan wheel: open #", opens, " (", g_askedFrom, ") on our BT 0x", std::hex, g_targetId, std::dec, ", ", metres,
          " m away, ", state == 1 ? "told to stay" : "following", ", Aggression ", g_aggression, "; plugin ", g_cmdScript ? "loaded" : "NOT loaded",
          left > 0.0 ? str::format(" (an old request ", left, " dropped)") : std::string(), ": ",
          answer == 1 ? "rBT.Activate player 0 run (the game's default activation of a teammate: the wheel)"
          : answer == 2 ? "BT is not the player's teammate now (TitanFallout's script: health 100 or less): no wheel"
          : answer == 3 ? "BT is dead" : answer == 0 ? "the reference is gone" : "the script did not run"));

        if (answer != 1) {
          reset(nullptr);
          say(answer == 2 ? 3 : answer == 3 ? 10 : 11);
          return;
        }

        if (!g_cmdScript)
          say(4);

        g_phase     = Phase::Armed;
        g_fixed     = false;
        g_seen      = false;
        g_quiet     = 0.0f;
        g_poll      = 0.0f;
        g_sinceOpen = 0.0f;
      }, "the BT wheel's opening");
    }

  }


  void vrTitanWheelConfigure(bool on, float range) {
    g_on    = on;
    g_range = std::clamp(range, 5.0f, 500.0f);
    Logger::info(str::format("VR: Titan wheel: the Companion Commands wheel for TitanFallout's BT ", on ? "on" : "OFF", " (d3d9.vrTitanWheel), opened by B near BT",
      " (or the VR menu's row, if shown) on our BT up to ", g_range, " m away (d3d9.vrTitanWheelRange); its orders need FNVVR - BT Comandos.esp"));
  }


  void vrTitanWheelRequest(const char* from) {
    g_askedFrom = from ? from : "?";
    g_asked.store(true);
    Logger::info(str::format("VR: Titan wheel: asked (", g_askedFrom, ")"));
  }


  void vrTitanWheelConfigureButton(bool button, float range, bool hint, bool menuRow) {
    g_button      = button;
    g_buttonRange = std::clamp(range, 1.0f, 30.0f);
    g_hint        = hint;
    g_menuRow     = menuRow;
    Logger::info(str::format("VR: Titan wheel: B on foot within ", g_buttonRange, " m of our unpiloted TitanFallout BT opens it ",
      button ? "(on" : "(OFF", ", d3d9.vrTitanWheelButton; d3d9.vrTitanWheelButtonRange); that press of B does not jump; none for ", ExitLockout,
      " s after getting out of the Titan; hint at the right hand ", hint ? "on" : "off", " (d3d9.vrTitanWheelHint); the VR menu's row ",
      menuRow ? "shown" : "hidden", " (d3d9.vrTitanWheelMenuRow)"));
  }


  bool vrTitanWheelMenuRow() {
    return g_menuRow;
  }


  bool vrTitanWheelButton(bool b, bool y, bool onFoot, bool piloting, float dt) {
    g_bRaw = b;
    bool press = b && !g_bWas;
    g_bWas = b;

    // Getting out of the Titan is B held: nothing for a moment after it, and the press held through it is never ours
    if (g_pilotWas && !piloting) {
      g_lockout = ExitLockout;
      Logger::info(str::format("VR: Titan wheel: out of the Titan: B does not open the wheel for ", ExitLockout, " s",
        b ? " (B still held: that press stays the game's)" : ""));
    }

    g_pilotWas = piloting;
    g_lockout  = std::max(0.0f, g_lockout - dt);

    // Our press: kept from the game until let go
    if (g_bTaken) {
      if (b)
        return true;

      g_bTaken = false;
    }

    bool usable = g_on && g_button && onFoot && !piloting;

    // Who is near, now and then (our own TitanFallout BT, nobody in it; the nearest)
    g_nearWait -= dt;

    if (!usable) {
      g_near = false;
    } else if (g_nearWait <= 0.0f || press) {
      g_nearWait = NearEvery;
      float metres = 0.0f;
      uintptr_t bt = vrTitanWheelTarget(metres);
      bool isNear = bt && metres <= g_buttonRange;

      if (isNear != g_near && g_nearLogs < 40) {
        g_nearLogs++;
        Logger::info(isNear ? str::format("VR: Titan wheel: our BT 0x", std::hex, formId(bt), std::dec, " is ", metres, " m away: B opens its wheel (no jump with B here)")
                          : str::format("VR: Titan wheel: our BT is no longer within ", g_buttonRange, " m: B jumps again"));
      }

      g_near       = isNear;
      g_nearMetres = metres;
    }

    if (!press || !usable || !g_near)
      return false;

    if (y) {
      Logger::info("VR: Titan wheel: B pressed near BT with Y held (the VR menu's Y+B): left to the VR menu");
      return false;
    }

    if (g_lockout > 0.0f) {
      Logger::info(str::format("VR: Titan wheel: B pressed near BT ", ExitLockout - g_lockout, " s after getting out of the Titan: left to the game (jump)"));
      return false;
    }

    g_bTaken = true;

    if (g_phase == Phase::Opening) {
      Logger::info("VR: Titan wheel: B pressed near BT while its wheel opens: kept from the game, nothing more");
      return true;
    }

    g_bOpens++;
    Logger::info(str::format("VR: Titan wheel: B pressed ", g_nearMetres, " m from our BT (open by B #", g_bOpens,
      "): the wheel asked, B kept from the game (no jump) until let go; it opens once B is let go"));
    vrTitanWheelRequest("B near BT");
    return true;
  }


  std::string vrTitanWheelHint() {
    if (!g_hint || !g_near || g_phase != Phase::Idle || g_lockout > 0.0f)
      return std::string();

    return vrOptionsMenuEnglish() ? "B) BT commands" : "B) Comandos do BT";
  }


  bool vrTitanWheelTick(VrGameStateKind state, float dt, bool buttonsHeld) {
    if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
      reset("a load or the main menu");
      g_asked.store(false);

      // The plugin may be there after this load (it was not in the main menu): its globals looked for again
      if (!g_cmdScript)
        g_cmdTried = false;

      return false;
    }

    bool closeVrMenu = false;

    if (g_asked.exchange(false)) {
      if (!g_on) {
        Logger::info("VR: Titan wheel: asked, but d3d9.vrTitanWheel is False: nothing done");
        say(9);
      } else if (g_phase == Phase::Opening) {
        Logger::info("VR: Titan wheel: asked again while it opens: ignored");
      } else {
        reset(g_phase == Phase::Armed ? "asked again" : nullptr);
        g_phase = Phase::Release;
        g_wait  = 0.0f;
        g_held  = 0.0f;
        closeVrMenu = true;
      }
    }

    switch (g_phase) {
      case Phase::Idle:
        break;

      case Phase::Release:
        // The VR menu closed, the trigger that pressed its row let go, no game menu: then the wheel
        // (14/11: B too, the press that asked it: on the wheel B is Back and would close it at once)
        g_wait += dt;
        g_held = buttonsHeld || g_bRaw ? 0.0f : g_held + dt;

        if (g_wait > RequestMaxWait) {
          Logger::info(str::format("VR: Titan wheel: asked, but in ", RequestMaxWait, " s the game was not free (a menu, a button held): dropped"));
          reset(nullptr);
          break;
        }

        if (state == VrGameStateKind::InGame && g_held >= ReleaseTime && !menuMode())
          openWheel();

        break;

      case Phase::Opening:
        break;

      case Phase::Armed: {
        g_sinceOpen += dt;
        fixWheel();

        if (!g_seen && g_sinceOpen > OpenSeenWait) {
          g_seen = true;
          Logger::warn(str::format("VR: Titan wheel: the wheel was not seen ", OpenSeenWait, " s after the activation (the game did not open it)"));
          say(11);
        }

        bool inMenu = state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy || menuMode();
        g_quiet = inMenu ? 0.0f : g_quiet + dt;
        g_poll -= dt;

        if (g_poll <= 0.0f && g_cmdScript) {
          g_poll = PollEvery;
          double asked = command(1.0f);
          int code = int(asked + 0.5);

          if (code > 0)
            handle(code);
        }

        if (g_quiet > QuietEnd)
          reset("no menu for a while");

        break;
      }
    }

    return closeVrMenu;
  }

}
