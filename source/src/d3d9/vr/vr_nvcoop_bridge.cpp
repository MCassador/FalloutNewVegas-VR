#include <cstddef>
// 11/11 (nvcoop-plano-nosso.md, steps 0 and 2; the audit: our down, the guest/host and the join were guessed from the
// controls, the health, the co-op's port and its log, and were wrong twice): our New Vegas Co-op fork (0.1.11-fnvvr3 on,
// C:\src\nvcoop-src branch fnvvr) exports NVCoopVR_GetApi, plain C. NVCoop.dll is loaded by xNVSE after us: looked for
// every 5 s until found. With the official New Vegas Co-op (no export) nothing here knows anything and vr_net's guesses
// stay. The two programs stay separate (its license): only these calls cross. Every step logged ("VR: Net: bridge: ...").
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_nvcoop_bridge.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_nvse.h"

#include <map>
#include <mutex>
#include <vector>

namespace dxvk {

  namespace {

    // A copy of the fork's src/fnvvr_coop_api.h (through API version 12): keep the two equal; fields only ever added at the end
#pragma pack(push, 4)
    struct ApiState {
      uint32_t frame;
      uint32_t tick;
      uint32_t role;      // 0 none, 1 host, 2 guest
      uint32_t join;      // 0 none, 1 connecting, 2 waiting for the welcome, 3 fixing mods, 4 joined, 5 rejected, 6 disconnected
      uint32_t flags;
      uint32_t myId;
      uint32_t players;
      uint32_t protocol;
      uint32_t downedMs;
      uint32_t vrBusy;
    };

    struct ApiPlayer {
      uint32_t id;
      uint32_t character;
      uint32_t flags;
      char     name[64];
    };

    using ApiMatchEvent = VrNvcoopMatchEvent;

    struct Api {
      uint32_t version;
      uint32_t size;
      const char* (__cdecl* Version)();
      uint32_t (__cdecl* GetState)(ApiState* out, uint32_t size);
      uint32_t (__cdecl* GetPlayers)(ApiPlayer* out, uint32_t most, uint32_t itemSize);
      void (__cdecl* SetVrBusy)(uint32_t bits);
      uint32_t (__cdecl* IsCutsceneHiding)();
      // (fnvvr4) the main menu's Host Co-op / Join Co-op, run as if clicked
      uint32_t (__cdecl* RequestHost)();
      uint32_t (__cdecl* RequestJoin)();
      // 11/11 (passo 8, fnvvr5) our VR hits done by New Vegas Co-op as its own
      uint32_t (__cdecl* ReportHit)(uint32_t npcRefId, float damage, uint32_t flags);
      // 11/11 (passo 5, fnvvr6) where we draw another player: New Vegas Co-op's puppet walks his character there
      uint32_t (__cdecl* SetPlayerTarget)(uint32_t who, uint32_t space, float x, float y, float z, float heading, uint32_t ageMs, uint32_t flags);
      // 11/11 (passo 3/4/1, fnvvr8) our refs left alone, its NPC map, our moves not a group travel, our scripts trusted
      uint32_t (__cdecl* IgnoreRef)(uint32_t refId, uint32_t on);
      uint32_t (__cdecl* OurRefOf)(uint32_t hostRef);
      uint32_t (__cdecl* HostRefOf)(uint32_t ourRef);
      uint32_t (__cdecl* RebasePlace)(uint32_t windowMs, uint32_t why);
      uint32_t (__cdecl* TrustScript)(const void* script);
      // 11/11 (fnvvr11, API 2): one connection through our relay server: the VR channel over the co-op's ENet, the room
      // list and join from the server, the connection's state, reviving from the VR controllers
      uint32_t (__cdecl* SendVr)(uint32_t playerId, const void* data, uint32_t size, uint32_t reliable);
      uint32_t (__cdecl* ReadVr)(void* out, uint32_t most, uint32_t* playerId);
      uint32_t (__cdecl* ListRooms)(VrNvcoopRoom* out, uint32_t most);
      uint32_t (__cdecl* JoinRoom)(const uint8_t* roomId, const char* password);
      uint32_t (__cdecl* ConnectionInfo)(VrNvcoopConn* out);
      uint32_t (__cdecl* HoldRevive)(uint32_t ms);
      uint32_t (__cdecl* GetReviveState)(VrNvcoopRevive* out);
      uint32_t (__cdecl* DragToggle)();
      // 11/11 (fnvvr13, API 3): an attacker counted as our own player (the XRE Vertibird's gun source, our BT)
      uint32_t (__cdecl* SetOwnedShooter)(uint32_t refId, uint32_t on);
      // 12/11 (fnvvr17, API 4): the VR text chat, our own names / DOWNED over the players
      uint32_t (__cdecl* SendChat)(const char* utf8);
      uint32_t (__cdecl* ReadChat)(uint32_t afterSeq, VrNvcoopChat* out, uint32_t itemSize);
      uint32_t (__cdecl* SetFnvvrDrawsTags)(uint32_t on);
      // 12/11 (fnvvr21, API 5): the host panel (vr_host_panel.cpp); the structs are VrNvcoopPanelInfo / VrNvcoopPanelPlayer
      uint32_t (__cdecl* GetPanel)(VrNvcoopPanelInfo* info, VrNvcoopPanelPlayer* out, uint32_t max, uint32_t itemSize);
      uint32_t (__cdecl* Kick)(uint32_t playerId);
      uint32_t (__cdecl* GoTo)(uint32_t playerId);
      uint32_t (__cdecl* SetMic)(uint32_t on);
      uint32_t (__cdecl* GetMic)(void);
      uint32_t (__cdecl* StopHosting)(void);
      uint32_t (__cdecl* Leave)(void);
      // API v6: larger capacity for the next VR match session only.
      uint32_t (__cdecl* SetVrMatchCapacity)(uint32_t on);
      // API v7: host-enforced TDM/FFA damage policy; mode 0 disables it.
      uint32_t (__cdecl* SetVrMatchCombat)(uint32_t mode, uint32_t ncrMask, uint32_t legionMask);
      // API v8: host-side player downs for scoreboard K/D.
      uint32_t (__cdecl* ReadVrMatchEvents)(ApiMatchEvent* out, uint32_t max, uint32_t itemSize);
      // API v9: the host travels the co-op group to a match arena through the normal group-travel path.
      uint32_t (__cdecl* RequestHostTravel)(uint32_t space, float x, float y, float z, float heading);
      // API v10: host-only arena bot setup/readiness.
      uint32_t (__cdecl* ConfigureVrMatchBots)(const VrNvcoopMatchBot* bots, uint32_t count);
      uint32_t (__cdecl* ReadVrMatchBots)(VrNvcoopMatchBotState* out, uint32_t max, uint32_t itemSize);
      // API v11: local player checkpoint, kit, and restore.
      uint32_t (__cdecl* PrepareVrMatchPlayer)(uint32_t playerClass, uint32_t team);
      uint32_t (__cdecl* ReadVrMatchPlayerStatus)(void);
      uint32_t (__cdecl* ApplyVrMatchPlayerKit)(void);
      uint32_t (__cdecl* RestoreVrMatchPlayer)(void);
      // API v12: request an in-game relay host without opening the load menu.
      uint32_t (__cdecl* RequestHostInGame)(void);
      // API v13 (15/11, PvP separate from co-op; PVP-DESIGN.md section 8)
      uint32_t (__cdecl* HostPvp)(const VrNvcoopPvpRoom* room);
      uint32_t (__cdecl* ListPvpRooms)(VrNvcoopPvpRoomInfo* out, uint32_t max, uint32_t itemSize);
      uint32_t (__cdecl* JoinPvpRoom)(const uint8_t* roomId, const char* password);
      uint32_t (__cdecl* LeavePvp)(void);
      uint32_t (__cdecl* GetPvpStatus)(VrNvcoopPvpStatus* out);
      // API v14 (15/11): the player's typed PvP name, before HostPvp / JoinPvpRoom
      uint32_t (__cdecl* SetPvpPlayerName)(const char* utf8);
      // API v15 (NVCoop fnvvr23f): the class whose weapon NVCoop gives (start, join, respawn, change)
      uint32_t (__cdecl* SetPvpPlayerClass)(uint32_t playerClass);
      // API v16 (NVCoop fnvvr23l): before a REVANCHE, on each game (bots and bodies re-placed by the host, everyone healed)
      uint32_t (__cdecl* PvpResetRound)(void);
      // API v17 (NVCoop fnvvr23n, PVP-DESIGN.md 8b): the scoreboard's mute (the co-op's voice, here only), FNVVR's PvP items
      uint32_t (__cdecl* SetPlayerMuted)(uint32_t playerId, uint32_t muted);
      uint32_t (__cdecl* IsPlayerMuted)(uint32_t playerId);
      uint32_t (__cdecl* PvpChangeItem)(uint32_t formId, int32_t delta);
      uint32_t (__cdecl* SetPvpPlayerWeapon)(uint32_t choice);
      uint32_t (__cdecl* ReadPvpHitDetails)(VrNvcoopPvpHitDetail* out, uint32_t max, uint32_t itemSize);
      // API v20 (16/11, PVP-DESIGN.md 9): our next respawn's place (FNVVR picks it: far from enemies, near allies), the
      // respawn protection (ms; ended by our first shot), the bots' difficulty (host: 0 easy, 1 normal, 2 hard)
      uint32_t (__cdecl* SetPvpRespawnPoint)(float x, float y, float z, float heading);
      uint32_t (__cdecl* SetPvpSpawnProtection)(uint32_t ms);
      uint32_t (__cdecl* SetPvpBotDifficulty)(uint32_t level);
      // API v21 (NVCoop fnvvr24c): King of the Hill (host), our respawn protection's ms left
      uint32_t (__cdecl* SetPvpKoth)(uint32_t on);
      uint32_t (__cdecl* ReadPvpKoth)(VrNvcoopPvpKoth* out);
      uint32_t (__cdecl* GetPvpProtectionMs)(void);
      // API v22 (fnvvr24d): another arena without a new room (the map vote)
      uint32_t (__cdecl* SetPvpRoomArena)(uint32_t arena);
      // API v23 (17/11, PVP-DESIGN.md 10): a blade kill from behind: NVCoop kills the victim (a player or a bot, by its ref
      // in our game) crediting our player, in the game that owns it
      uint32_t (__cdecl* PvpBackstab)(uint32_t victimRef);
      // API v24 (17/11, PVP-DESIGN.md 10): Capture the Flag, the host's logic (NVCoopVrPvpCtf, 84 bytes)
      uint32_t (__cdecl* SetPvpCtf)(uint32_t on);
      uint32_t (__cdecl* ReadPvpCtf)(VrNvcoopPvpCtf* out);
      uint32_t (__cdecl* PvpCtfTouch)(uint32_t team, uint32_t playerId);
      // API v25 (17/11): the Capture the Flag match's goal (captures to win, 1 to 10; returns 1 if kept)
      uint32_t (__cdecl* SetPvpCtfGoal)(uint32_t goal);
      // API v26-v29 (17/11, PVP-DESIGN.md 11): Elimination (no respawn), Horde, Juggernaut, weapon mods
      uint32_t (__cdecl* SetPvpNoRespawn)(uint32_t on);
      uint32_t (__cdecl* PvpRespawnNow)(uint32_t flags);
      uint32_t (__cdecl* SetPvpHorde)(uint32_t on);
      uint32_t (__cdecl* PvpHordeWave)(uint32_t wave, uint32_t count, uint32_t kinds, uint32_t healthPct);
      uint32_t (__cdecl* ReadPvpHorde)(VrNvcoopPvpHorde* out);
      uint32_t (__cdecl* SetPvpJuggernaut)(uint32_t playerId);
      uint32_t (__cdecl* SetPvpPlayerWeaponMods)(uint32_t mods);
      // API v30 (17/11): The Strip's zone (Elimination's rounds alternate RUA 1 / RUA 2)
      uint32_t (__cdecl* SetPvpStripZone)(uint32_t zone);
      // API v31 (17/11): the freeze between rounds
      uint32_t (__cdecl* SetPvpFreeze)(uint32_t on);
    };
    // The size before the fnvvr4 fields: an fnvvr3 bridge still fits
    constexpr uint32_t ApiBaseSize = uint32_t(offsetof(Api, RequestHost));
    // The size an fnvvr5 bridge (ReportHit) has at least; fnvvr3/fnvvr4 are smaller and still fit without it
    constexpr uint32_t ApiReportHitSize = uint32_t(offsetof(Api, ReportHit) + sizeof(void*));
    // 11/11 (passo 5): the size an fnvvr4 bridge (RequestHost/RequestJoin) has at least (it was sizeof(Api): with each
    // field added an older bridge would have lost them)
    constexpr uint32_t ApiRequestSize = uint32_t(offsetof(Api, RequestJoin) + sizeof(void*));
    // 11/11 (passo 5): the size an fnvvr6 bridge (SetPlayerTarget) has at least
    constexpr uint32_t ApiTargetSize = uint32_t(offsetof(Api, SetPlayerTarget) + sizeof(void*));
    // 11/11 (passo 3): the size an fnvvr8 bridge (IgnoreRef ... TrustScript) has at least
    constexpr uint32_t ApiFnvvr8Size = uint32_t(offsetof(Api, TrustScript) + sizeof(void*));
    // 11/11: the size an fnvvr11 bridge (API 2: SendVr ... DragToggle) has at least
    constexpr uint32_t ApiFnvvr11Size = uint32_t(offsetof(Api, DragToggle) + sizeof(void*));
    // 11/11: an fnvvr13 bridge (API 3: SetOwnedShooter)
    constexpr uint32_t ApiFnvvr13Size = uint32_t(offsetof(Api, SetOwnedShooter) + sizeof(void*));
    // 12/11: an fnvvr17 bridge (API 4: SendChat, ReadChat, SetFnvvrDrawsTags)
    constexpr uint32_t ApiFnvvr17Size = uint32_t(offsetof(Api, SetFnvvrDrawsTags) + sizeof(void*));
    // 12/11: an fnvvr21 bridge (API 5: the host panel; size 140 = 8 + 33 pointers)
    constexpr uint32_t ApiFnvvr21Size = uint32_t(offsetof(Api, Leave) + sizeof(void*));
    constexpr uint32_t ApiMatchCapacitySize = uint32_t(offsetof(Api, SetVrMatchCapacity) + sizeof(void*));
    constexpr uint32_t ApiMatchCombatSize = uint32_t(offsetof(Api, SetVrMatchCombat) + sizeof(void*));
    constexpr uint32_t ApiMatchEventsSize = uint32_t(offsetof(Api, ReadVrMatchEvents) + sizeof(void*));
    constexpr uint32_t ApiMatchTravelSize = uint32_t(offsetof(Api, RequestHostTravel) + sizeof(void*));
    constexpr uint32_t ApiMatchBotsSize = uint32_t(offsetof(Api, ReadVrMatchBots) + sizeof(void*));
    constexpr uint32_t ApiMatchPlayerSize = uint32_t(offsetof(Api, RestoreVrMatchPlayer) + sizeof(void*));
    constexpr uint32_t ApiMatchHostInGameSize = uint32_t(offsetof(Api, RequestHostInGame) + sizeof(void*));
    constexpr uint32_t ApiPvpSize = uint32_t(offsetof(Api, GetPvpStatus) + sizeof(void*));
    constexpr uint32_t ApiPvpNameSize = uint32_t(offsetof(Api, SetPvpPlayerName) + sizeof(void*));
    constexpr uint32_t ApiPvpClassSize = uint32_t(offsetof(Api, SetPvpPlayerClass) + sizeof(void*));
    constexpr uint32_t ApiPvpResetSize = uint32_t(offsetof(Api, PvpResetRound) + sizeof(void*));
    constexpr uint32_t ApiPvp17Size = uint32_t(offsetof(Api, PvpChangeItem) + sizeof(void*));
    constexpr uint32_t ApiPvp18Size = uint32_t(offsetof(Api, SetPvpPlayerWeapon) + sizeof(void*));
    constexpr uint32_t ApiPvp19Size = uint32_t(offsetof(Api, ReadPvpHitDetails) + sizeof(void*));
    constexpr uint32_t ApiPvp20Size = uint32_t(offsetof(Api, SetPvpBotDifficulty) + sizeof(void*));
    constexpr uint32_t ApiPvp21Size = uint32_t(offsetof(Api, GetPvpProtectionMs) + sizeof(void*));
    constexpr uint32_t ApiPvp22Size = uint32_t(offsetof(Api, SetPvpRoomArena) + sizeof(void*));
    constexpr uint32_t ApiPvp23Size = uint32_t(offsetof(Api, PvpBackstab) + sizeof(void*));
    constexpr uint32_t ApiPvp24Size = uint32_t(offsetof(Api, PvpCtfTouch) + sizeof(void*));
    constexpr uint32_t ApiPvp25Size = uint32_t(offsetof(Api, SetPvpCtfGoal) + sizeof(void*));
    constexpr uint32_t ApiPvp26Size = uint32_t(offsetof(Api, PvpRespawnNow) + sizeof(void*));
    constexpr uint32_t ApiPvp27Size = uint32_t(offsetof(Api, ReadPvpHorde) + sizeof(void*));
    constexpr uint32_t ApiPvp28Size = uint32_t(offsetof(Api, SetPvpJuggernaut) + sizeof(void*));
    constexpr uint32_t ApiPvp29Size = uint32_t(offsetof(Api, SetPvpPlayerWeaponMods) + sizeof(void*));
    constexpr uint32_t ApiPvp30Size = uint32_t(offsetof(Api, SetPvpStripZone) + sizeof(void*));
    constexpr uint32_t ApiPvp31Size = uint32_t(offsetof(Api, SetPvpFreeze) + sizeof(void*));
#pragma pack(pop)

    using GetApiFn = const Api* (__cdecl*)(uint32_t wanted);

    constexpr uint32_t ApiVersion = 1;

    constexpr uint32_t FlagInGame       = 1u << 0;
    constexpr uint32_t FlagJoining      = 1u << 1;
    constexpr uint32_t FlagLoading      = 1u << 2;
    constexpr uint32_t FlagWaitHostLoad = 1u << 3;
    constexpr uint32_t FlagDowned       = 1u << 4;
    constexpr uint32_t FlagGameOver     = 1u << 5;
    constexpr uint32_t FlagCutscene     = 1u << 6;
    constexpr uint32_t FlagWorldLoaded  = 1u << 7;
    constexpr uint32_t FlagVrBusySeen   = 1u << 8;

    constexpr uint32_t PlayerDowned = 1u << 0;

    constexpr uint32_t MostPlayers = 16;

    std::atomic<const Api*> g_api { nullptr };
    bool     g_noBridge   = false;  // NVCoop.dll there without the export: the official one, not looked for again
    uint32_t g_nextLook   = 0;
    bool     g_saidAbsent = false;

    const Api* api() {
      return g_api.load(std::memory_order_acquire);
    }

    bool state(ApiState& out) {
      const Api* a = api();
      out = { };
      return a && a->GetState && a->GetState(&out, sizeof(out)) != 0;
    }

    const char* roleName(uint32_t role) {
      return role == 1 ? "host" : role == 2 ? "guest" : "no co-op";
    }

    const char* joinName(uint32_t join) {
      static const char* const names[] = { "none", "connecting", "waiting for the welcome", "fixing mods", "joined", "rejected", "disconnected" };
      return join < 7 ? names[join] : "?";
    }

    std::string busyNames(uint32_t bits) {
      if (!bits)
        return "none";

      std::string out;
      const char* names[] = { "piloting", "riding", "Titan", "parachute", "ejecting", "not a scene" };

      for (uint32_t i = 0; i < 6; i++) {
        if (bits & (1u << i))
          out += (out.empty() ? "" : ", ") + std::string(names[i]);
      }

      return out;
    }

    // 11/11 (passo 3/1, fnvvr8): our refs and scripts, kept until the bridge is there and sent again when found
    std::mutex                      g_oursLock;
    std::map<uint32_t, std::string> g_ourRefs;
    std::vector<const void*>        g_ourScripts;
    uint32_t                        g_ourRefLogs = 0, g_ourRefQuiet = 0, g_ourRefLogAt = 0;

    bool hasFnvvr8(const Api* a) {
      return a && a->size >= ApiFnvvr8Size && a->IgnoreRef && a->OurRefOf && a->HostRefOf && a->RebasePlace && a->TrustScript;
    }

    // Everything kept so far, to a bridge just found
    void sendKept(const Api* a) {
      if (!hasFnvvr8(a))
        return;

      std::lock_guard<std::mutex> lock(g_oursLock);
      uint32_t refs = 0, scripts = 0;

      for (const auto& [id, what] : g_ourRefs)
        refs += a->IgnoreRef(id, 1) ? 1 : 0;

      for (const void* s : g_ourScripts)
        scripts += a->TrustScript(s) ? 1 : 0;

      Logger::info(str::format("VR: Net: bridge: sent what we kept: ", refs, " of our refs left alone, ", scripts, " of our scripts trusted"));
    }

    void look() {
      uint32_t now = GetTickCount();

      if (api() || g_noBridge || (g_nextLook && int32_t(now - g_nextLook) < 0))
        return;

      g_nextLook = now + 5000;
      HMODULE module = GetModuleHandleA("NVCoop.dll");

      if (!module) {
        if (!g_saidAbsent) {
          g_saidAbsent = true;
          Logger::info("VR: Net: bridge: NVCoop.dll not loaded (yet): looked for every 5 s; the old guesses meanwhile");
        }

        return;
      }

      auto getApi = reinterpret_cast<GetApiFn>(reinterpret_cast<void*>(GetProcAddress(module, "NVCoopVR_GetApi")));

      if (!getApi) {
        g_noBridge = true;
        Logger::info("VR: Net: bridge: not found = the official New Vegas Co-op (NVCoop.dll has no NVCoopVR_GetApi): the old guesses stay");
        return;
      }

      const Api* a = getApi(ApiVersion);

      if (!a || a->version < ApiVersion || a->size < ApiBaseSize || !a->GetState || !a->GetPlayers || !a->SetVrBusy || !a->IsCutsceneHiding) {
        g_noBridge = true;
        Logger::warn(str::format("VR: Net: bridge: NVCoop.dll's bridge does not fit (v", a ? a->version : 0u, ", ", a ? a->size : 0u,
          " bytes; we need v", ApiVersion, ", ", ApiBaseSize, "): the old guesses stay"));
        return;
      }

      g_api.store(a, std::memory_order_release);
      Logger::info(str::format("VR: Net: bridge: found, NVCoop.dll ", a->Version ? a->Version() : "?", ", bridge v", a->version,
        " (", a->size, " bytes): New Vegas Co-op's own role, join, down and players are used"));
      Logger::info(a->size >= ApiReportHitSize && a->ReportHit
        ? "VR: Net: bridge: ReportHit there (fnvvr5 on): our VR hits go to New Vegas Co-op's own hits (d3d9.vrNetHitsViaCoop)"
        : "VR: Net: bridge: no ReportHit (an NVCoop.dll older than fnvvr5): our VR hits go by our own channel as before");
      Logger::info(a->size >= ApiTargetSize && a->SetPlayerTarget
        ? "VR: Net: bridge: SetPlayerTarget there (fnvvr6 on): New Vegas Co-op's puppet walks the other player's character toward where we draw him (d3d9.vrNetPuppetViaCoop)"
        : "VR: Net: bridge: no SetPlayerTarget (an NVCoop.dll older than fnvvr6): his character moved by New Vegas Co-op's own position, our nudge as before");
      Logger::info(hasFnvvr8(a)
        ? "VR: Net: bridge: IgnoreRef, OurRefOf/HostRefOf, RebasePlace, TrustScript there (fnvvr8 on): our refs left alone, its NPC map used, our moves no group travel, our scripts trusted"
        : "VR: Net: bridge: no IgnoreRef/NPC map/RebasePlace/TrustScript (an NVCoop.dll older than fnvvr8): the old NPC search, its travel check and script mirroring as before");
      Logger::info(a->size >= ApiFnvvr17Size && a->SendChat && a->ReadChat && a->SetFnvvrDrawsTags
        ? "VR: Net: bridge: SendChat, ReadChat, SetFnvvrDrawsTags there (fnvvr17 on): the VR text chat, and our own names / DOWNED over the players hide the co-op's"
        : "VR: Net: bridge: no SendChat/ReadChat/SetFnvvrDrawsTags (an NVCoop.dll older than fnvvr17): no VR text chat; the co-op's flat names stay beside ours");
      sendKept(a);
    }

    // 12/11 (fnvvr17): our names / DOWNED over the players: wanted (1 until told), and what the bridge was last told
    std::atomic<int> g_drawsTagsWanted { 1 };
    int              g_drawsTagsSent = -1;   // vrNvcoopTick's thread only
    const Api*       g_drawsTagsTo   = nullptr;

    bool hasFnvvr17(const Api* a) {
      return a && a->size >= ApiFnvvr17Size && a->SendChat && a->ReadChat && a->SetFnvvrDrawsTags;
    }

  }


  void vrNvcoopTick(uint32_t busyBits) {
    look();
    const Api* a = api();

    if (!a)
      return;

    a->SetVrBusy(busyBits);

    // 12/11 (fnvvr17): our names / DOWNED over the players: told when it changed or to a bridge (found) again
    {
      int wanted = g_drawsTagsWanted.load();

      if (hasFnvvr17(a) && (wanted != g_drawsTagsSent || a != g_drawsTagsTo)) {
        uint32_t was = a->SetFnvvrDrawsTags(wanted ? 1u : 0u);
        Logger::info(str::format("VR: Net: bridge: SetFnvvrDrawsTags(", wanted, ") sent (the co-op had ", was, "): ", wanted
          ? "we draw the names and DOWNED over the players, the co-op's flat ones hidden (NVCoop.ini VrOwnsTags=1; its compass marks stay)"
          : "the co-op's own names and DOWNED over the players shown"));
        g_drawsTagsSent = wanted;
        g_drawsTagsTo = a;
      }
    }

    static uint32_t sentBusy = 0;

    if (busyBits != sentBusy) {
      Logger::info(str::format("VR: Net: bridge: busy flags sent: ", busyNames(busyBits), " (was ", busyNames(sentBusy), ")"));
      sentBusy = busyBits;
    }

    ApiState s;

    if (!state(s))
      return;

    static bool     first = true;
    static ApiState last = { };

    if (first || s.role != last.role || s.join != last.join || ((s.flags ^ last.flags) & FlagInGame))
      Logger::info(str::format("VR: Net: bridge: role ", roleName(s.role), ", join ", joinName(s.join), (s.flags & FlagInGame) ? ", in a session" : ", not in a session",
        ", our id ", s.myId, ", protocol ", s.protocol));

    if (first || ((s.flags ^ last.flags) & (FlagDowned | FlagGameOver | FlagWaitHostLoad)))
      Logger::info(str::format("VR: Net: bridge: New Vegas Co-op says we are ", (s.flags & FlagDowned) ? "down" : "up",
        (s.flags & FlagGameOver) ? ", the game is over" : "", (s.flags & FlagWaitHostLoad) ? ", waiting for the host to load a save" : ""));

    if (!first && ((s.flags ^ last.flags) & (FlagJoining | FlagLoading | FlagWorldLoaded)))
      Logger::info(str::format("VR: Net: bridge: ", (s.flags & FlagJoining) ? "joining" : "not joining", ", ",
        (s.flags & FlagLoading) ? "loading" : "not loading", ", ", (s.flags & FlagWorldLoaded) ? "a world loaded" : "no world"));

    if (first || ((s.flags ^ last.flags) & (FlagCutscene | FlagVrBusySeen)))
      Logger::info(str::format("VR: Net: bridge: the others' characters ", (s.flags & FlagCutscene) ? "HIDDEN as a cutscene (our controls off, no VR reason)"
        : (s.flags & FlagVrBusySeen) ? "shown: our controls off by our vehicle, not a cutscene" : "not hidden"));

    // The others, said as they change (who, his character, down)
    {
      static ApiPlayer had[MostPlayers] = { };
      static uint32_t  hadCount = 0;
      ApiPlayer now[MostPlayers] = { };
      uint32_t count = a->GetPlayers(now, MostPlayers, sizeof(ApiPlayer));
      count = count < MostPlayers ? count : MostPlayers;

      bool changed = count != hadCount;

      for (uint32_t i = 0; i < count && !changed; i++)
        changed = now[i].id != had[i].id || now[i].character != had[i].character || now[i].flags != had[i].flags;

      if (changed) {
        std::string list;

        for (uint32_t i = 0; i < count; i++) {
          now[i].name[sizeof(now[i].name) - 1] = 0;
          list += str::format(i ? "; " : "", now[i].id, " ", now[i].name, " (character ", std::hex, now[i].character, std::dec,
            (now[i].flags & PlayerDowned) ? ", down" : "", ")");
        }

        Logger::info(str::format("VR: Net: bridge: ", count, " other player(s)", count ? ": " : "", list));
        std::memcpy(had, now, sizeof(had));
        hadCount = count;
      }
    }

    // 11/11 (passo 3/1): what we keep for New Vegas Co-op, said every 30 s when it changed
    {
      static uint32_t nextAt = 0, saidRefs = ~0u, saidScripts = ~0u;
      uint32_t now = GetTickCount();

      if (int32_t(now - nextAt) >= 0) {
        nextAt = now + 30000;
        uint32_t refs, scripts;
        {
          std::lock_guard<std::mutex> lock(g_oursLock);
          refs = uint32_t(g_ourRefs.size());
          scripts = uint32_t(g_ourScripts.size());
        }

        if (refs != saidRefs || scripts != saidScripts) {
          saidRefs = refs;
          saidScripts = scripts;
          Logger::info(str::format("VR: Net: bridge: ", scripts, " of our scripts ", hasFnvvr8(a) ? "trusted" : "kept (not trusted: no TrustScript)",
            ", ", refs, " of our refs ", hasFnvvr8(a) ? "left alone by New Vegas Co-op" : "kept (no IgnoreRef)"));
        }
      }
    }

    first = false;
    last = s;
  }


  int vrNvcoopRequestHost() {
    // 11/11 (user: "HOSPEDAR does nothing"): at the main menu the bridge had not been looked for yet (vrNvcoopTick runs
    // in game only): looked for now
    if (!api() && !g_noBridge) {
      g_nextLook = 0;
      look();
    }

    const Api* a = api();

    if (!a || a->size < ApiRequestSize || !a->RequestHost)
      return -1;

    return a->RequestHost() ? 1 : 0;
  }


  bool vrNvcoopRequestHostInGame() {
    const Api* a = api();
    bool sent = a && a->version >= 12 && a->size >= ApiMatchHostInGameSize && a->RequestHostInGame
      && a->RequestHostInGame() != 0;
    if (!sent)
      Logger::warn("VR: Net: bridge: in-game host request refused (NVCoop bridge API v12 required or request not accepted)");
    return sent;
  }

  bool vrNvcoopSetMatchCapacity(bool on) {
    if (!api() && !g_noBridge) {
      g_nextLook = 0;
      look();
    }

    const Api* a = api();
    if (!a || a->version < 8 || a->size < ApiMatchCapacitySize || !a->SetVrMatchCapacity)
      return false;
    return a->SetVrMatchCapacity(on ? 1u : 0u) != 0;
  }

  bool vrNvcoopSetMatchCombat(uint32_t mode, uint32_t ncrMask, uint32_t legionMask) {
    if (!api() && !g_noBridge) {
      g_nextLook = 0;
      look();
    }

    const Api* a = api();
    if (!a || a->version < 7 || a->size < ApiMatchCombatSize || !a->SetVrMatchCombat)
      return false;
    return a->SetVrMatchCombat(mode, ncrMask, legionMask) != 0;
  }

  uint32_t vrNvcoopReadMatchEvents(VrNvcoopMatchEvent* out, uint32_t max) {
    if (!out || !max)
      return 0;
    const Api* a = api();
    if (!a || a->version < 8 || a->size < ApiMatchEventsSize || !a->ReadVrMatchEvents)
      return 0;
    return a->ReadVrMatchEvents(out, max, sizeof(ApiMatchEvent));
  }

  bool vrNvcoopHasPvpHitDetails() {
    const Api* a = api();
    return a && a->version >= 19 && a->size >= ApiPvp19Size && a->ReadPvpHitDetails;
  }

  uint32_t vrNvcoopReadPvpHitDetails(VrNvcoopPvpHitDetail* out, uint32_t max) {
    const Api* a = api();
    if (!out || !max || !vrNvcoopHasPvpHitDetails())
      return 0;
    return (std::min)(a->ReadPvpHitDetails(out, max, sizeof(VrNvcoopPvpHitDetail)), max);
  }


  int vrNvcoopRequestJoin() {
    // 11/11 (user: "HOSPEDAR does nothing"): at the main menu the bridge had not been looked for yet (vrNvcoopTick runs
    // in game only): looked for now
    if (!api() && !g_noBridge) {
      g_nextLook = 0;
      look();
    }

    const Api* a = api();

    if (!a || a->size < ApiRequestSize || !a->RequestJoin)
      return -1;

    return a->RequestJoin() ? 1 : 0;
  }


  bool vrNvcoopCanReportHit() {
    const Api* a = api();
    return a && a->size >= ApiReportHitSize && a->ReportHit;
  }


  int vrNvcoopReportHit(uint32_t npcRefId, float damage, uint32_t flags) {
    const Api* a = api();

    if (!a || a->size < ApiReportHitSize || !a->ReportHit)
      return -1;

    return a->ReportHit(npcRefId, damage, flags) ? 1 : 0;
  }


  bool vrNvcoopCanSetTarget() {
    const Api* a = api();
    return a && a->size >= ApiTargetSize && a->SetPlayerTarget;
  }


  int vrNvcoopSetPlayerTarget(uint32_t who, uint32_t space, float x, float y, float z, float heading, uint32_t ageMs, uint32_t flags) {
    const Api* a = api();

    if (!a || a->size < ApiTargetSize || !a->SetPlayerTarget)
      return -1;

    return a->SetPlayerTarget(who, space, x, y, z, heading, ageMs, flags) ? 1 : 0;
  }


  void vrNvcoopIgnoreRef(uint32_t refId, bool on, const char* what) {
    if (!refId)
      return;

    const Api* a = api();
    bool sent = false;
    bool changed = false;
    {
      std::lock_guard<std::mutex> lock(g_oursLock);

      if (on)
        changed = g_ourRefs.emplace(refId, what ? what : "ours").second;
      else
        changed = g_ourRefs.erase(refId) != 0;

      // A long session's magazines: forgotten here (New Vegas Co-op drops the ones gone from the game itself).
      // 11/11 (the review B7: the lowest id went first, the trade chest's or the follower's before old magazines): a
      // magazine, a knife or a weapon let go of first (not the one just added); the lowest id only when there is none
      if (g_ourRefs.size() > 4096) {
        auto drop = g_ourRefs.end();

        for (auto it = g_ourRefs.begin(); it != g_ourRefs.end(); ++it) {
          if (it->first != refId && (it->second.find("magazine") != std::string::npos || it->second.find("knife") != std::string::npos
                                  || it->second.find("let go of") != std::string::npos)) {
            drop = it;
            break;
          }
        }

        g_ourRefs.erase(drop != g_ourRefs.end() ? drop : g_ourRefs.begin());
      }

      if (!changed)
        return;

      if (hasFnvvr8(a))
        sent = a->IgnoreRef(refId, on ? 1 : 0) != 0;

      uint32_t now = GetTickCount();

      if (g_ourRefLogs < 40 || now - g_ourRefLogAt > 10000) {
        g_ourRefLogs++;
        g_ourRefLogAt = now;
        Logger::info(str::format("VR: Net: bridge: ours ", on ? "now: " : "no longer: ", std::hex, refId, std::dec, " (", what ? what : "?", ")",
          on ? (sent ? ": New Vegas Co-op leaves it alone" : a ? ": kept (this NVCoop.dll has no IgnoreRef)" : ": kept for when the bridge is found")
             : (sent ? ": an ordinary ref again for New Vegas Co-op" : ""),
          g_ourRefQuiet ? str::format(" (", g_ourRefQuiet, " more like it not written)") : std::string()));
        g_ourRefQuiet = 0;
      } else {
        g_ourRefQuiet++;
      }
    }
  }


  void vrNvcoopIgnorePointer(const void* ref, bool on, const char* what) {
    uintptr_t at = reinterpret_cast<uintptr_t>(ref);

    if (!at || !VrGameMemory::readable(at, VrGame::FormId + sizeof(uint32_t)))
      return;

    vrNvcoopIgnoreRef(*reinterpret_cast<const uint32_t*>(at + VrGame::FormId), on, what);
  }


  void vrNvcoopIgnoreAux(const void* owner, const char* auxName, const char* what) {
    static std::map<std::string, void*> getters;

    if (!owner || !auxName)
      return;

    void*& getter = getters[auxName];

    if (!getter) {
      getter = vrNvseCompile((std::string("ref rWho\nref rX\nBegin Function { rWho }\nlet rX := rWho.AuxVarGetRef \"") + auxName
        + "\"\nSetFunctionValue rX\nEnd\n").c_str());

      if (!getter) {
        Logger::warn(str::format("VR: Net: bridge: the reading of ", auxName, " did not compile: not told to New Vegas Co-op"));
        getter = reinterpret_cast<void*>(uintptr_t(1));
      }
    }

    if (getter == reinterpret_cast<void*>(uintptr_t(1)))
      return;

    void* form = nullptr;

    if (vrNvseForm(getter, const_cast<void*>(owner), form) && form)
      vrNvcoopIgnorePointer(form, true, what);
  }


  bool vrNvcoopCanMapRefs() {
    return hasFnvvr8(api());
  }


  uint32_t vrNvcoopOurRefOf(uint32_t hostRef) {
    const Api* a = api();
    return hostRef && hasFnvvr8(a) ? a->OurRefOf(hostRef) : 0;
  }


  uint32_t vrNvcoopHostRefOf(uint32_t ourRef) {
    const Api* a = api();
    return ourRef && hasFnvvr8(a) ? a->HostRefOf(ourRef) : 0;
  }


  bool vrNvcoopRebasePlace(uint32_t windowMs, uint32_t why, const char* what) {
    const Api* a = api();
    bool sent = hasFnvvr8(a) && a->RebasePlace(windowMs, why) != 0;
    static uint32_t logs = 0, lastAt = 0, quiet = 0;
    uint32_t now = GetTickCount();

    if (logs < 40 || now - lastAt > 5000) {
      logs++;
      lastAt = now;
      Logger::info(str::format("VR: Net: bridge: we move our player (", what ? what : "?", "): ",
        sent ? str::format("New Vegas Co-op told first, no group travel for ", windowMs, " ms")
             : a ? std::string("this NVCoop.dll has no RebasePlace (its travel check as before)") : std::string("no bridge"),
        quiet ? str::format(" (", quiet, " more not written)") : std::string()));
      quiet = 0;
    } else {
      quiet++;
    }

    return sent;
  }


  void vrNvcoopTrustScript(const void* script) {
    if (!script)
      return;

    const Api* a = api();
    std::lock_guard<std::mutex> lock(g_oursLock);
    g_ourScripts.push_back(script);

    if (hasFnvvr8(a))
      a->TrustScript(script);
  }


  bool vrNvcoopPresent() {
    return api() != nullptr;
  }


  // 11/11 (fnvvr11, API 2)
  namespace {
    const Api* api2() {
      // 11/11 (the friend's log: the rooms screen opened at the main menu, 0 rooms, the bridge never looked for: vrNvcoopTick
      // runs in game only, Host looked for it, a list didn't): looked for here too (every 5 s at most)
      look();
      const Api* a = api();
      return a && a->size >= ApiFnvvr11Size && a->SendVr && a->ReadVr && a->ListRooms && a->JoinRoom && a->ConnectionInfo
          && a->HoldRevive && a->GetReviveState && a->DragToggle ? a : nullptr;
    }
  }


  bool vrNvcoopHasApi2() {
    return api2() != nullptr;
  }


  bool vrNvcoopSendVr(uint32_t playerId, const void* data, uint32_t size, bool reliable) {
    const Api* a = api2();
    return a && data && size && a->SendVr(playerId, data, size, reliable ? 1u : 0u) != 0;
  }


  uint32_t vrNvcoopReadVr(void* out, uint32_t most, uint32_t& playerId) {
    const Api* a = api2();
    playerId = 0xFF;
    return a && out && most ? a->ReadVr(out, most, &playerId) : 0;
  }


  uint32_t vrNvcoopListRooms(VrNvcoopRoom* out, uint32_t most) {
    const Api* a = api2();
    return a && out && most ? a->ListRooms(out, most) : 0;
  }


  bool vrNvcoopJoinRoom(const uint8_t* roomId, const char* password) {
    const Api* a = api2();
    bool taken = a && roomId && a->JoinRoom(roomId, password) != 0;
    Logger::info(str::format("VR: Net: bridge: JoinRoom ", a ? (taken ? "taken" : "refused") : "not there (an NVCoop.dll older than fnvvr11)"));
    return taken;
  }


  int vrNvcoopConnection(VrNvcoopConn* out) {
    const Api* a = api2();
    VrNvcoopConn none = { };
    return a ? int(a->ConnectionInfo(out ? out : &none)) : -1;
  }


  bool vrNvcoopHoldRevive(uint32_t ms) {
    const Api* a = api2();
    return a && a->HoldRevive(ms) != 0;
  }


  int vrNvcoopReviveState(VrNvcoopRevive* out) {
    const Api* a = api2();
    VrNvcoopRevive none = { };
    return a ? int(a->GetReviveState(out ? out : &none)) : -1;
  }


  bool vrNvcoopDragToggle() {
    const Api* a = api2();
    return a && a->DragToggle() != 0;
  }


  // 13/11 (co-op PvP): the shooters told as ours, whatever the bridge said (a hit by one of them on another player is ours)
  namespace {
    std::atomic<uint32_t> g_ownedShooters[8] = { };
  }

  bool vrNvcoopIsOwnedShooter(uint32_t refId) {
    for (const auto& s : g_ownedShooters)
      if (refId && s.load() == refId)
        return true;

    return false;
  }

  bool vrNvcoopSetOwnedShooter(uint32_t refId, bool on, const char* what) {
    for (auto& s : g_ownedShooters) {
      uint32_t was = s.load();

      if (refId && (on ? was == 0 || was == refId : was == refId)) {
        s.store(on ? refId : 0u);

        if (on)
          break;
      }
    }

    const Api* a = api2();
    bool kept = a && a->size >= ApiFnvvr13Size && a->SetOwnedShooter && refId && a->SetOwnedShooter(refId, on ? 1u : 0u) != 0;
    Logger::info(str::format("VR: Net: bridge: ", what ? what : "a shooter", " (", std::hex, refId, std::dec, ") ", on ? "is" : "is no longer",
      " ours for New Vegas Co-op's hits: ", kept ? "kept" : a && a->size >= ApiFnvvr13Size ? "refused" : "no SetOwnedShooter (an NVCoop.dll older than fnvvr13)"));
    return kept;
  }


  // 12/11 (fnvvr17, API 4)
  bool vrNvcoopHasChat() {
    return hasFnvvr17(api2());
  }


  int vrNvcoopSendChat(const char* utf8) {
    const Api* a = api2();

    if (!hasFnvvr17(a)) {
      Logger::info("VR: Net: bridge: SendChat not there (an NVCoop.dll older than fnvvr17): the line not sent");
      return -1;
    }

    uint32_t queued = utf8 ? a->SendChat(utf8) : 0;
    Logger::info(str::format("VR: Net: bridge: SendChat \"", utf8 ? utf8 : "", "\": ", queued ? "queued by the co-op" : "refused by the co-op"));
    return queued ? 1 : 0;
  }


  uint32_t vrNvcoopReadChat(uint32_t afterSeq, VrNvcoopChat& out) {
    const Api* a = api();
    out = { };

    if (!hasFnvvr17(a))
      return 0;

    static bool first = true;

    if (first) {
      first = false;
      Logger::info(str::format("VR: Net: bridge: ReadChat first asked (after line ", afterSeq, "): the co-op leaves its chat over heads and notes to us while we ask"));
    }

    uint32_t seq = a->ReadChat(afterSeq, &out, uint32_t(sizeof(out)));
    out.name[sizeof(out.name) - 1] = 0;
    out.text[sizeof(out.text) - 1] = 0;
    return seq;
  }


  void vrNvcoopSetDrawsTags(bool on) {
    int was = g_drawsTagsWanted.exchange(on ? 1 : 0);

    if (was != (on ? 1 : 0))
      Logger::info(str::format("VR: Net: bridge: our names / DOWNED over the players ", on ? "ON" : "OFF", ": the co-op's flat ones ",
        on ? "to be hidden" : "to be shown", hasFnvvr17(api()) ? " (sent next frame)" : " (kept: no bridge with SetFnvvrDrawsTags yet)"));
  }


  // 12/11 (fnvvr21, API 5): the host panel's calls; each is the bridge's own, logged by the panel (vr_host_panel.cpp) and in NVCoop.log
  namespace {
    const Api* api5() {
      look();
      const Api* a = api();
      return a && a->version >= 5 && a->size >= ApiFnvvr21Size && a->GetPanel && a->Kick && a->GoTo && a->SetMic && a->GetMic
          && a->StopHosting && a->Leave ? a : nullptr;
    }
  }


  bool vrNvcoopHasPanel() {
    return api5() != nullptr;
  }


  uint32_t vrNvcoopGetPanel(VrNvcoopPanelInfo& info, VrNvcoopPanelPlayer* out, uint32_t most) {
    info = { };
    const Api* a = api5();

    if (!a)
      return 0;

    uint32_t entries = a->GetPanel(&info, out, out ? most : 0, uint32_t(sizeof(VrNvcoopPanelPlayer)));
    uint32_t copied = out ? std::min(std::min(entries, info.entries), most) : 0;

    for (uint32_t i = 0; i < copied; i++)
      out[i].name[sizeof(out[i].name) - 1] = 0;

    return copied;
  }


  int vrNvcoopKick(uint32_t playerId) {
    const Api* a = api5();
    return a ? (a->Kick(playerId) ? 1 : 0) : -1;
  }


  int vrNvcoopGoTo(uint32_t playerId) {
    const Api* a = api5();
    return a ? (a->GoTo(playerId) ? 1 : 0) : -1;
  }


  int vrNvcoopStopHosting() {
    const Api* a = api5();
    return a ? (a->StopHosting() ? 1 : 0) : -1;
  }


  int vrNvcoopLeave() {
    const Api* a = api5();
    return a ? (a->Leave() ? 1 : 0) : -1;
  }


  int vrNvcoopSetMic(bool on) {
    const Api* a = api5();
    return a ? (a->SetMic(on ? 1u : 0u) ? 1 : 0) : -1;
  }


  uint32_t vrNvcoopGetMic() {
    const Api* a = api5();
    return a ? a->GetMic() : 0;
  }


  int vrNvcoopRole() {
    ApiState s;
    return state(s) ? int(s.role) : -1;
  }


  uint32_t vrNvcoopMyId() {
    ApiState s;
    return state(s) ? s.myId : 0xFFFFFFFFu;
  }


  bool vrNvcoopInSession() {
    ApiState s;
    return state(s) && (s.flags & FlagInGame);
  }


  bool vrNvcoopRequestHostTravel(uint32_t space, float x, float y, float z, float heading) {
    const Api* a = api();
    bool sent = a && a->version >= 9 && a->size >= ApiMatchTravelSize && a->RequestHostTravel
      && a->RequestHostTravel(space, x, y, z, heading) != 0;
    if (!sent)
      Logger::warn("VR: Match: host arena travel was not accepted (NVCoop bridge API v9 required)");
    return sent;
  }

  bool vrNvcoopConfigureMatchBots(const VrNvcoopMatchBot* bots, uint32_t count) {
    const Api* a = api();
    return a && a->version >= 10 && a->size >= ApiMatchBotsSize && a->ConfigureVrMatchBots
      && a->ConfigureVrMatchBots(bots, count) != 0;
  }

  uint32_t vrNvcoopReadMatchBots(VrNvcoopMatchBotState* out, uint32_t max) {
    const Api* a = api();
    return a && a->version >= 10 && a->size >= ApiMatchBotsSize && a->ReadVrMatchBots && out && max
      ? a->ReadVrMatchBots(out, max, sizeof(VrNvcoopMatchBotState)) : 0;
  }

  bool vrNvcoopPrepareMatchPlayer(uint8_t playerClass, uint8_t team) {
    const Api* a = api();
    return a && a->version >= 11 && a->size >= ApiMatchPlayerSize && a->PrepareVrMatchPlayer
      && a->PrepareVrMatchPlayer(uint32_t(playerClass), uint32_t(team)) != 0;
  }

  uint32_t vrNvcoopMatchPlayerStatus() {
    const Api* a = api();
    return a && a->version >= 11 && a->size >= ApiMatchPlayerSize && a->ReadVrMatchPlayerStatus
      ? a->ReadVrMatchPlayerStatus() : 5u;
  }

  bool vrNvcoopApplyMatchPlayerKit() {
    const Api* a = api();
    return a && a->version >= 11 && a->size >= ApiMatchPlayerSize && a->ApplyVrMatchPlayerKit
      && a->ApplyVrMatchPlayerKit() != 0;
  }

  bool vrNvcoopRestoreMatchPlayer() {
    const Api* a = api();
    return a && a->version >= 11 && a->size >= ApiMatchPlayerSize && a->RestoreVrMatchPlayer
      && a->RestoreVrMatchPlayer() != 0;
  }


  // 15/11 (API v13): the PvP session. Looked for at the main menu too (the PvP screen opens there)
  namespace {
    const Api* apiPvp() {
      if (!api() && !g_noBridge)
        look();
      const Api* a = api();
      return a && a->version >= 13 && a->size >= ApiPvpSize && a->HostPvp && a->ListPvpRooms && a->JoinPvpRoom
          && a->LeavePvp && a->GetPvpStatus ? a : nullptr;
    }
  }

  bool vrNvcoopHasPvp() {
    return apiPvp() != nullptr;
  }

  bool vrNvcoopHostPvp(const VrNvcoopPvpRoom& room) {
    const Api* a = apiPvp();
    VrNvcoopPvpRoom copy = room;
    copy.size = sizeof(copy);
    bool taken = a && a->HostPvp(&copy) != 0;
    Logger::info(str::format("VR: PvP: bridge: HostPvp ", a ? (taken ? "taken" : "refused") : "not there (NVCoop API 13 needed)"));
    return taken;
  }

  uint32_t vrNvcoopListPvpRooms(VrNvcoopPvpRoomInfo* out, uint32_t most) {
    const Api* a = apiPvp();
    return a && out && most ? std::min(a->ListPvpRooms(out, most, sizeof(VrNvcoopPvpRoomInfo)), most) : 0;
  }

  bool vrNvcoopJoinPvpRoom(const uint8_t* roomId, const char* password) {
    const Api* a = apiPvp();
    bool taken = a && roomId && a->JoinPvpRoom(roomId, password ? password : "") != 0;
    Logger::info(str::format("VR: PvP: bridge: JoinPvpRoom ", a ? (taken ? "taken" : "refused") : "not there (NVCoop API 13 needed)"));
    return taken;
  }

  bool vrNvcoopLeavePvp() {
    const Api* a = apiPvp();
    bool taken = a && a->LeavePvp() != 0;
    Logger::info(str::format("VR: PvP: bridge: LeavePvp ", a ? (taken ? "taken" : "refused") : "not there"));
    return taken;
  }

  bool vrNvcoopGetPvpStatus(VrNvcoopPvpStatus& out) {
    out = { };
    out.size = sizeof(out);
    const Api* a = apiPvp();
    if (!a || !a->GetPvpStatus(&out)) {
      out = { };
      return false;
    }
    out.errorText[sizeof(out.errorText) - 1] = 0;
    return true;
  }

  bool vrNvcoopSetPvpPlayerName(const std::string& utf8) {
    const Api* a = apiPvp();
    bool taken = a && a->version >= 14 && a->size >= ApiPvpNameSize && a->SetPvpPlayerName
      && a->SetPvpPlayerName(utf8.c_str()) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpPlayerName '", utf8, "' ", taken ? "taken"
      : a && a->version >= 14 ? "refused" : "not there (NVCoop API 14 needed; NVCoop's own name used)"));
    return taken;
  }

  bool vrNvcoopSetPvpPlayerClass(uint32_t playerClass) {
    const Api* a = apiPvp();
    bool taken = a && a->version >= 15 && a->size >= ApiPvpClassSize && a->SetPvpPlayerClass
      && a->SetPvpPlayerClass(playerClass) != 0;
    static const char* const Names[] = { "Assault Carbine", "Hunting Shotgun", "Sniper Rifle", "none" };
    Logger::info(str::format("VR: PvP: bridge: SetPvpPlayerClass ", playerClass, " (", playerClass < 4 ? Names[playerClass] : "?", ") ",
      taken ? "taken" : a && a->version >= 15 ? "refused" : "not there (NVCoop API 15 needed: no class weapon given)"));
    return taken;
  }

  bool vrNvcoopPvpResetRound() {
    const Api* a = apiPvp();
    bool taken = a && a->version >= 16 && a->size >= ApiPvpResetSize && a->PvpResetRound && a->PvpResetRound() != 0;
    Logger::info(str::format("VR: PvP: bridge: PvpResetRound ", taken ? "taken" : a && a->version >= 16 ? "refused" : "not there (NVCoop API 16 needed)"));
    return taken;
  }

  namespace {
    const Api* apiPvp17() {
      const Api* a = apiPvp();
      return a && a->version >= 17 && a->size >= ApiPvp17Size && a->SetPlayerMuted && a->IsPlayerMuted && a->PvpChangeItem ? a : nullptr;
    }
  }

  bool vrNvcoopSetPlayerMuted(uint32_t playerId, bool muted) {
    const Api* a = apiPvp17();
    if (!a)
      return false;
    a->SetPlayerMuted(playerId, muted ? 1u : 0u);
    return true;
  }

  int vrNvcoopIsPlayerMuted(uint32_t playerId) {
    const Api* a = apiPvp17();
    return a ? int(a->IsPlayerMuted(playerId) != 0) : -1;
  }

  bool vrNvcoopPvpChangeItem(uint32_t formId, int32_t delta) {
    const Api* a = apiPvp17();
    bool taken = a && formId && a->PvpChangeItem(formId, delta) != 0;
    Logger::info(str::format("VR: PvP: bridge: PvpChangeItem ", std::hex, formId, std::dec, " ", delta > 0 ? "+" : "", delta, ": ",
      taken ? "queued" : a ? "refused" : "not there (NVCoop API 17 needed)"));
    return taken;
  }

  bool vrNvcoopHasPvp20() {
    const Api* a = api();
    return a && a->version >= 20 && a->size >= ApiPvp20Size && a->SetPvpRespawnPoint && a->SetPvpSpawnProtection && a->SetPvpBotDifficulty;
  }

  bool vrNvcoopSetPvpRespawnPoint(float x, float y, float z, float heading) {
    const Api* a = api();
    return vrNvcoopHasPvp20() && a->SetPvpRespawnPoint(x, y, z, heading) != 0;
  }

  bool vrNvcoopSetPvpSpawnProtection(uint32_t ms) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp20() && a->SetPvpSpawnProtection(ms) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpSpawnProtection ", ms, " ms: ", taken ? "aceito" : "recusado/API < 20"));
    return taken;
  }

  bool vrNvcoopSetPvpBotDifficulty(uint32_t level) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp20() && a->SetPvpBotDifficulty(level) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpBotDifficulty ", level, ": ", taken ? "aceito" : "recusado/API < 20"));
    return taken;
  }

  bool vrNvcoopHasPvp21() {
    const Api* a = api();
    return a && a->version >= 21 && a->size >= ApiPvp21Size && a->SetPvpKoth && a->ReadPvpKoth && a->GetPvpProtectionMs;
  }

  bool vrNvcoopSetPvpKoth(bool on) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp21() && a->SetPvpKoth(on ? 1 : 0) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpKoth ", on ? 1 : 0, ": ", taken ? "aceito" : "recusado/API < 21"));
    return taken;
  }

  bool vrNvcoopReadPvpKoth(VrNvcoopPvpKoth& out) {
    const Api* a = api();
    out = VrNvcoopPvpKoth();
    out.size = sizeof(VrNvcoopPvpKoth);
    return vrNvcoopHasPvp21() && a->ReadPvpKoth(&out) != 0;
  }

  int32_t vrNvcoopPvpProtectionMs() {
    const Api* a = api();
    return vrNvcoopHasPvp21() ? int32_t(a->GetPvpProtectionMs()) : -1;
  }

  bool vrNvcoopSetPvpRoomArena(uint32_t arena) {
    const Api* a = api();
    bool taken = a && a->version >= 22 && a->size >= ApiPvp22Size && a->SetPvpRoomArena && a->SetPvpRoomArena(arena) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpRoomArena ", arena, ": ", taken ? "na fila" : "recusado/API < 22"));
    return taken;
  }

  bool vrNvcoopPvpBackstab(uint32_t victimRef) {
    const Api* a = api();
    bool taken = a && a->version >= 23 && a->size >= ApiPvp23Size && a->PvpBackstab && a->PvpBackstab(victimRef) != 0;
    Logger::info(str::format("VR: PvP: bridge: PvpBackstab ", std::hex, victimRef, std::dec, ": ", taken ? "aceito" : "recusado/API < 23"));
    return taken;
  }

  bool vrNvcoopHasPvp24() {
    const Api* a = api();
    return a && a->version >= 24 && a->size >= ApiPvp24Size && a->SetPvpCtf && a->ReadPvpCtf && a->PvpCtfTouch;
  }

  bool vrNvcoopSetPvpCtfGoal(uint32_t goal) {
    const Api* a = api();
    goal = std::clamp<uint32_t>(goal, 1, 10);
    bool taken = a && a->version >= 25 && a->size >= ApiPvp25Size && a->SetPvpCtfGoal && a->SetPvpCtfGoal(goal) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpCtfGoal ", goal, ": ", taken ? "aceito" : "recusado/API < 25"));
    return taken;
  }

  bool vrNvcoopSetPvpCtf(bool on) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp24() && a->SetPvpCtf(on ? 1 : 0) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpCtf ", on ? 1 : 0, ": ", taken ? "aceito" : "recusado/API < 24"));
    return taken;
  }

  bool vrNvcoopReadPvpCtf(VrNvcoopPvpCtf& out) {
    const Api* a = api();
    out = VrNvcoopPvpCtf();
    out.size = sizeof(VrNvcoopPvpCtf);
    return vrNvcoopHasPvp24() && a->ReadPvpCtf(&out) != 0;
  }

  bool vrNvcoopPvpCtfTouch(uint32_t team, uint32_t playerId) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp24() && a->PvpCtfTouch(team, playerId) != 0;
    Logger::info(str::format("VR: PvP: bridge: PvpCtfTouch equipe ", team, " jogador ", playerId, ": ", taken ? "aceito" : "recusado"));
    return taken;
  }

  bool vrNvcoopHasPvp22() {
    const Api* a = api();
    return a && a->version >= 22 && a->size >= ApiPvp22Size && a->SetPvpRoomArena;
  }

  // 17/11 API v26-v29 (PVP-DESIGN.md 11)
  bool vrNvcoopHasPvp26() {
    const Api* a = api();
    return a && a->version >= 26 && a->size >= ApiPvp26Size && a->SetPvpNoRespawn && a->PvpRespawnNow;
  }

  bool vrNvcoopSetPvpNoRespawn(bool on) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp26() && a->SetPvpNoRespawn(on ? 1 : 0) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpNoRespawn ", on ? 1 : 0, ": ", taken ? "aceito" : "recusado/API < 26"));
    return taken;
  }

  bool vrNvcoopPvpRespawnNow(uint32_t flags) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp26() && a->PvpRespawnNow(flags) != 0;
    Logger::info(str::format("VR: PvP: bridge: PvpRespawnNow ", flags, ": ", taken ? "aceito" : "recusado/API < 26"));
    return taken;
  }

  bool vrNvcoopHasPvp27() {
    const Api* a = api();
    return a && a->version >= 27 && a->size >= ApiPvp27Size && a->SetPvpHorde && a->PvpHordeWave && a->ReadPvpHorde;
  }

  bool vrNvcoopSetPvpHorde(bool on) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp27() && a->SetPvpHorde(on ? 1 : 0) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpHorde ", on ? 1 : 0, ": ", taken ? "aceito" : "recusado/API < 27"));
    return taken;
  }

  bool vrNvcoopPvpHordeWave(uint32_t wave, uint32_t count, uint32_t kinds, uint32_t healthPct) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp27() && a->PvpHordeWave(wave, count, kinds, healthPct) != 0;
    Logger::info(str::format("VR: PvP: bridge: PvpHordeWave onda ", wave, ", ", count, " inimigos, tipos ", kinds, ", vida ", healthPct, "%: ",
      taken ? "aceito" : "recusado/API < 27"));
    return taken;
  }

  bool vrNvcoopReadPvpHorde(VrNvcoopPvpHorde& out) {
    const Api* a = api();
    out = VrNvcoopPvpHorde();
    out.size = sizeof(VrNvcoopPvpHorde);
    return vrNvcoopHasPvp27() && a->ReadPvpHorde(&out) != 0;
  }

  bool vrNvcoopHasPvp28() {
    const Api* a = api();
    return a && a->version >= 28 && a->size >= ApiPvp28Size && a->SetPvpJuggernaut;
  }

  bool vrNvcoopSetPvpJuggernaut(uint32_t playerId) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp28() && a->SetPvpJuggernaut(playerId) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpJuggernaut ", playerId, ": ", taken ? "aceito" : "recusado/API < 28"));
    return taken;
  }

  bool vrNvcoopHasPvp31() {
    const Api* a = api();
    return a && a->version >= 31 && a->size >= ApiPvp31Size && a->SetPvpFreeze;
  }

  bool vrNvcoopSetPvpFreeze(bool on) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp31() && a->SetPvpFreeze(on ? 1 : 0) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpFreeze ", on ? 1 : 0, ": ", taken ? "aceito" : "recusado/API < 31"));
    return taken;
  }

  bool vrNvcoopHasPvp30() {
    const Api* a = api();
    return a && a->version >= 30 && a->size >= ApiPvp30Size && a->SetPvpStripZone;
  }

  bool vrNvcoopSetPvpStripZone(uint32_t zone) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp30() && a->SetPvpStripZone(zone) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpStripZone ", zone, zone ? " (RUA 2)" : " (RUA 1)", ": ", taken ? "aceito" : "recusado/API < 30"));
    return taken;
  }

  bool vrNvcoopHasPvp29() {
    const Api* a = api();
    return a && a->version >= 29 && a->size >= ApiPvp29Size && a->SetPvpPlayerWeaponMods;
  }

  bool vrNvcoopSetPvpPlayerWeaponMods(uint32_t mods) {
    const Api* a = api();
    bool taken = vrNvcoopHasPvp29() && a->SetPvpPlayerWeaponMods(mods) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpPlayerWeaponMods 0x", std::hex, mods, std::dec, ": ", taken ? "aceito" : "recusado/API < 29"));
    return taken;
  }

  bool vrNvcoopSetPvpPlayerWeapon(uint32_t choice) {
    const Api* a = api();
    bool taken = a && a->version >= 18 && a->size >= ApiPvp18Size && a->SetPvpPlayerWeapon
      && a->SetPvpPlayerWeapon(choice) != 0;
    Logger::info(str::format("VR: PvP: bridge: SetPvpPlayerWeapon ", choice, ": ", taken ? "aceito" : "recusado/API antigo"));
    return taken;
  }

  bool vrNvcoopInPvp() {
    VrNvcoopPvpStatus status;
    return vrNvcoopGetPvpStatus(status) && (status.phase == VrNvcoopPvpLobby || status.phase == VrNvcoopPvpMatch);
  }


  bool vrNvcoopJoining() {
    ApiState s;
    return state(s) && (s.flags & FlagJoining);
  }


  int vrNvcoopOwnDowned() {
    ApiState s;

    if (!state(s))
      return -1;

    if (s.flags & (FlagWaitHostLoad | FlagGameOver))
      return 1;

    if (!(s.flags & FlagInGame))
      return -1;

    return (s.flags & FlagDowned) ? 1 : 0;
  }


  bool vrNvcoopCutsceneHiding() {
    const Api* a = api();
    return a && a->IsCutsceneHiding() != 0;
  }


  uint32_t vrNvcoopPlayers(VrNvcoopPlayer* out, uint32_t most) {
    const Api* a = api();

    if (!a)
      return 0;

    ApiPlayer list[MostPlayers] = { };
    uint32_t count = a->GetPlayers(list, MostPlayers, sizeof(ApiPlayer));

    for (uint32_t i = 0; out && i < count && i < most && i < MostPlayers; i++) {
      out[i].id = list[i].id;
      out[i].character = list[i].character;
      out[i].downed = (list[i].flags & PlayerDowned) != 0;
      std::memcpy(out[i].name, list[i].name, sizeof(out[i].name));
      out[i].name[sizeof(out[i].name) - 1] = 0;
    }

    return count;
  }

}
