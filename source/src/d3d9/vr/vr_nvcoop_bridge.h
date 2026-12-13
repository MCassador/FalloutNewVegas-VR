#pragma once

#include <cstdint>
#include <string>

namespace dxvk {
  struct VrNvcoopPvpHitDetail {
    uint32_t sequence = 0, victimRef = 0, hitLocation = 0, reserved = 0;
  };
  static_assert(sizeof(VrNvcoopPvpHitDetail) == 16, "NVCoop API v19 hit detail");
  bool vrNvcoopHasPvpHitDetails();
  uint32_t vrNvcoopReadPvpHitDetails(VrNvcoopPvpHitDetail* out, uint32_t max);

  struct VrNvcoopMatchEvent { uint8_t killer = 0xFF, victim = 0, reserved[2] = { }; };
#pragma pack(push, 4)
  // NVCoop v11 match bot payload: id 0x80..0x9F, team 1=NCR/2=Legion,
  // class 0..2, mode 1=TDM/2=FFA, enemyPlayerMask uses only human player IDs 0..15.
  struct VrNvcoopMatchBot { uint8_t id, team, playerClass, mode; uint16_t enemyPlayerMask, reserved; uint32_t space; float x, y, z, heading; };
  // status 0=waiting, 1=actor/equipment/position accepted, 2=configuring, 3=failed.
  struct VrNvcoopMatchBotState { uint8_t id, status, team, playerClass; uint32_t hostRef, localRef; };
#pragma pack(pop)

  /**
   * 11/11 (nvcoop-plano-nosso.md, steps 0 and 2): our New Vegas Co-op fork (0.1.11-fnvvr3 on) exports NVCoopVR_GetApi:
   * its own role, join, down and players, so FNVVR stops guessing them. With the official New Vegas Co-op (no export)
   * every function here says "not known" and the old guesses stay. Any thread.
   */

  /** SetVrBusy bits (fnvvr_coop_api.h NVCOOPVR_BUSY_*): our movement controls off for a VR reason, not a cutscene */
  constexpr uint32_t VrNvcoopBusyPiloting  = 1u << 0;
  constexpr uint32_t VrNvcoopBusyRiding    = 1u << 1;
  constexpr uint32_t VrNvcoopBusyTitan     = 1u << 2;
  constexpr uint32_t VrNvcoopBusyParachute = 1u << 3;
  constexpr uint32_t VrNvcoopBusyEjecting  = 1u << 4;
  // 11/11 (user: "knocked down by the monsters, in third person, we vanish for each other"): our controls off but not a
  // cutscene (knocked down, getting up, just in or out of a vehicle, the first seconds of any): the others stay shown
  constexpr uint32_t VrNvcoopBusyNotScene  = 1u << 5;

  /** 11/11 (passo 8, fnvvr5) vrNvcoopReportHit flags (fnvvr_coop_api.h NVCOOPVR_HIT_*): bit 0 it died here of it; the
   *  kind (logs) in bits 8-15 */
  constexpr uint32_t VrNvcoopHitKilled   = 1u << 0;
  constexpr uint32_t VrNvcoopHitGun      = 1u << 8;
  constexpr uint32_t VrNvcoopHitThrown   = 2u << 8;
  constexpr uint32_t VrNvcoopHitMelee    = 3u << 8;
  constexpr uint32_t VrNvcoopHitAircraft = 4u << 8;
  constexpr uint32_t VrNvcoopHitHands    = 5u << 8;

  /// 11/11 (passo 5, fnvvr6) vrNvcoopSetPlayerTarget flags (fnvvr_coop_api.h NVCOOPVR_TARGET_*)
  constexpr uint32_t VrNvcoopTargetByRef   = 1u << 0;  ///< \p who is a character's ref id (the mirror test's actor), not a player id
  constexpr uint32_t VrNvcoopTargetHeading = 1u << 1;  ///< \p heading holds (radians, as the game's rotZ)
  // 11/11 (fnvvr13): he lies down there / sits there (the stand-in held at the spot), and we pose his bones (no lying clip)
  constexpr uint32_t VrNvcoopTargetDowned  = 1u << 2;
  constexpr uint32_t VrNvcoopTargetSeated  = 1u << 3;
  constexpr uint32_t VrNvcoopTargetBones   = 1u << 4;

  /// 11/11 (passo 3/4, fnvvr8) vrNvcoopRebasePlace why bits (fnvvr_coop_api.h NVCOOPVR_REBASE_*; logs only)
  constexpr uint32_t VrNvcoopRebaseEject     = 1u << 0;
  constexpr uint32_t VrNvcoopRebaseRide      = 1u << 1;
  constexpr uint32_t VrNvcoopRebasePad       = 1u << 2;
  constexpr uint32_t VrNvcoopRebaseParachute = 1u << 3;
  constexpr uint32_t VrNvcoopRebaseTitan     = 1u << 4;
  constexpr uint32_t VrNvcoopRebaseOther     = 1u << 5;

  struct VrNvcoopPlayer {
    uint32_t id;         ///< New Vegas Co-op's player id (host = 0)
    uint32_t character;  ///< ref id of his co-op character in our game, 0 = none
    bool     downed;
    char     name[64];
  };

  /**
   * \brief Once a frame: looks for NVCoop.dll's bridge (every 5 s until found), tells it what keeps our controls off
   *        (VrNvcoopBusy* bits; it holds 1 s) and logs what it says as it changes ("VR: Net: bridge: ...")
   */
  void vrNvcoopTick(uint32_t busyBits);

  /** \brief Our fork's bridge is there (false: not loaded yet, or the official New Vegas Co-op) */
  bool vrNvcoopPresent();

  // 11/11 (fnvvr11, API 2): a copy of the fork's structs (4-byte packing; keep equal to src/fnvvr_coop_api.h)
#pragma pack(push, 4)
  struct VrNvcoopRoom {
    uint8_t  id[8];
    char     name[48];
    uint32_t players;
    uint32_t locked;
    uint32_t seenAgoMs;
  };

  constexpr uint32_t VrNvcoopConnNone = 0, VrNvcoopConnDirect = 1, VrNvcoopConnRelay = 2, VrNvcoopConnConnecting = 3;

  struct VrNvcoopConn {
    uint32_t state;
    uint32_t pingMs;
    uint32_t serverReached;
    uint32_t serverPingMs;
    uint32_t publicIp;
    uint32_t publicPort;
    uint32_t relayPeers;
    uint32_t directPeers;
    char     publicAddr[24];
    char     room[48];
  };

  constexpr uint32_t VrNvcoopReviveNone = 0, VrNvcoopReviveCan = 1, VrNvcoopReviving = 2, VrNvcoopGiveCan = 3,
                     VrNvcoopGiving = 4, VrNvcoopDragging = 5;

  struct VrNvcoopRevive {
    uint32_t kind;
    uint32_t playerId;
    char     name[32];
    float    progress;
    uint32_t weAreDowned;
    float    bleedOutSecondsLeft;
    uint32_t heldByVr;
  };
#pragma pack(pop)
  static_assert(sizeof(VrNvcoopRoom) == 68 && sizeof(VrNvcoopConn) == 104 && sizeof(VrNvcoopRevive) == 56, "the fork's API 2 structs");

  /// 11/11 (fnvvr11): the bridge has API 2 (VR channel over the co-op, rooms on our server, connection, VR revive)
  bool vrNvcoopHasApi2();
  /// A VR datagram to a co-op player (0xFF = everyone), over the co-op's ENet (unreliable unless \p reliable). Any thread.
  bool vrNvcoopSendVr(uint32_t playerId, const void* data, uint32_t size, bool reliable);
  /// The next VR datagram received (its bytes; 0 = none), \p playerId its sender's co-op id
  uint32_t vrNvcoopReadVr(void* out, uint32_t most, uint32_t& playerId);
  /// The rooms on our relay server (cached ~2 s; refreshed in the background); how many were written
  uint32_t vrNvcoopListRooms(VrNvcoopRoom* out, uint32_t most);
  /// Join that room (the co-op's whole join flow, next main-thread frame); true taken
  bool vrNvcoopJoinRoom(const uint8_t* roomId, const char* password);
  /// The connection: VrNvcoopConn* state, -1 no API 2
  int vrNvcoopConnection(VrNvcoopConn* out);
  /// Counts as holding Activate for the co-op's revive / give-Stimpak hold for \p ms (capped 1000)
  bool vrNvcoopHoldRevive(uint32_t ms);
  /// What a revive would do now: VrNvcoopRevive* kind, -1 no API 2
  int vrNvcoopReviveState(VrNvcoopRevive* out);
  /// Drag or let go the downed friend (as Z)
  bool vrNvcoopDragToggle();
  /// 11/11 (fnvvr13): \p refId's hits count as our player's (friendly fire rules apply); false: refused or no such bridge
  bool vrNvcoopSetOwnedShooter(uint32_t refId, bool on, const char* what);
  /// 13/11 (co-op PvP): one of the shooters told above as ours (our BT, the Vertibird's gun), whatever the bridge said
  bool vrNvcoopIsOwnedShooter(uint32_t refId);

  // 12/11 (fnvvr17, API 4): the co-op's text chat from our VR chat (vr_net_chat.cpp), and our own names / DOWNED over the
  // players. A copy of the fork's NVCoopVrChat (keep equal to src/fnvvr_coop_api.h)
#pragma pack(push, 4)
  struct VrNvcoopChat {
    uint32_t seq;        ///< 1.. growing; the next ReadChat after it
    uint32_t playerId;   ///< the sender's co-op id (host = 0)
    uint32_t tick;       ///< GetTickCount() when the co-op took it
    uint32_t flags;      ///< VrNvcoopChatOurs
    char     name[64];   ///< UTF-8, ended with 0
    char     text[176];  ///< ASCII (the co-op's chat folds and cleans it), ended with 0
  };
#pragma pack(pop)
  static_assert(sizeof(VrNvcoopChat) == 256, "the fork's API 4 NVCoopVrChat");
  constexpr uint32_t VrNvcoopChatOurs = 1u << 0;   ///< a line we sent, not one heard

  /// The bridge has API 4 (fnvvr17: SendChat, ReadChat, SetFnvvrDrawsTags)
  bool vrNvcoopHasChat();
  /// A chat line (UTF-8; the co-op folds accents to ASCII) said as the co-op's Y chat. Any thread.
  /// 1 queued, 0 refused (empty after cleaning, too many waiting), -1 no such function (an NVCoop.dll older than fnvvr17)
  int vrNvcoopSendChat(const char* utf8);
  /// The oldest chat line kept (the co-op's last 32, heard and ours) after \p afterSeq: its seq, 0 = none newer or no API 4
  uint32_t vrNvcoopReadChat(uint32_t afterSeq, VrNvcoopChat& out);
  /**
   * \brief 12/11: we draw the other players' names and DOWNED over them ourselves (the VR menu's "Nome em cima do outro"):
   *    \p on true tells New Vegas Co-op (SetFnvvrDrawsTags) to hide its flat names over heads and its DOWNED countdown
   *    (NVCoop.ini VrOwnsTags=1; the compass marks stay); false shows them again. Any thread, cheap: call it when the option
   *    changes or every frame. Kept here and sent by vrNvcoopTick when it changed or the bridge was (found) again.
   *    Until anyone calls it the wish is true (our names are on by default).
   */
  void vrNvcoopSetDrawsTags(bool on);

  // 12/11 (fnvvr21, API 5): the host panel (vr_host_panel.cpp). A copy of the fork's NVCoopVrPanelInfo / NVCoopVrPanelPlayer
  // (keep equal to src/fnvvr_coop_api.h)
#pragma pack(push, 4)
  struct VrNvcoopPanelInfo {
    uint32_t frame;       ///< the snapshot's frame; 0 = nothing published yet
    uint32_t role;        ///< 0 none, 1 host, 2 guest
    uint32_t connected;   ///< "N": players in the game, us and the host counted
    uint32_t joining;     ///< connections still joining (a host only)
    uint32_t maxPlayers;  ///< "M": 5
    uint32_t entries;     ///< entries in all (connected + joining)
  };

  struct VrNvcoopPanelPlayer {
    uint32_t id;          ///< his player id (host = 0), or a joining connection's (>= 0x100)
    uint32_t flags;       ///< VrNvcoopPanel*
    uint32_t pingMs;      ///< round trip from here to him; 0 = not known
    char     name[64];    ///< UTF-8, ended with 0
  };
#pragma pack(pop)
  static_assert(sizeof(VrNvcoopPanelInfo) == 24 && sizeof(VrNvcoopPanelPlayer) == 76, "the fork's API 5 structs");

  constexpr uint32_t VrNvcoopPanelHost      = 1u << 0;
  constexpr uint32_t VrNvcoopPanelSelf      = 1u << 1;
  constexpr uint32_t VrNvcoopPanelJoining   = 1u << 2;
  constexpr uint32_t VrNvcoopPanelDowned    = 1u << 3;
  constexpr uint32_t VrNvcoopPanelRunsFnvvr = 1u << 4;
  constexpr uint32_t VrNvcoopPanelCanGoTo   = 1u << 5;
  constexpr uint32_t VrNvcoopPanelCanKick   = 1u << 6;
  constexpr uint32_t VrNvcoopMicOn          = 1u << 0;   ///< GetMic: not muted by SetMic
  constexpr uint32_t VrNvcoopMicCoopVoice   = 1u << 1;   ///< the co-op's own voice chat is live
  constexpr uint32_t VrNvcoopMicFnvvrOwns   = 1u << 2;   ///< only FNVVR's own voice is live

  /// The bridge has API 5 (version >= 5, size >= 140, the seven panel functions): the host panel works
  bool vrNvcoopHasPanel();
  /// Up to \p most entries (the host first); \p info filled; returns the entries copied. 0 and info.role 0 without API 5 or session.
  uint32_t vrNvcoopGetPanel(VrNvcoopPanelInfo& info, VrNvcoopPanelPlayer* out, uint32_t most);
  /// 1 queued, 0 refused (the reason in NVCoop.log "Api: ..."), -1 no API 5
  int vrNvcoopKick(uint32_t playerId);
  int vrNvcoopGoTo(uint32_t playerId);
  int vrNvcoopStopHosting();
  int vrNvcoopLeave();
  /// SetMic(on): the value before (0/1), -1 no API 5
  int vrNvcoopSetMic(bool on);
  /// GetMic's bits (VrNvcoopMic*), 0 without API 5
  uint32_t vrNvcoopGetMic();

  /// 11/11 (fnvvr4): New Vegas Co-op's Host Co-op / Join Co-op run through the bridge (they are off the main menu):
  /// 1 run, 0 refused, -1 no such bridge (an older or the official NVCoop.dll: look for the menu option instead)
  int vrNvcoopRequestHost();
  int vrNvcoopRequestJoin();
  /// API v12: queue relay hosting from an already loaded single-player world, without opening the load menu.
  /// False if unavailable or refused; the caller should wait for role=host/session before configuring a VR match.
  bool vrNvcoopRequestHostInGame();
  /// API v6: request 16 slots for the next VR match host/join, leaving normal co-op at five.
  bool vrNvcoopSetMatchCapacity(bool on);
  /// Host-owned TDM/FFA damage policy; mode 0 disables, 1=TDM, 2=FFA, team masks use co-op player IDs.
  bool vrNvcoopSetMatchCombat(uint32_t mode, uint32_t ncrMask, uint32_t legionMask);
  uint32_t vrNvcoopReadMatchEvents(VrNvcoopMatchEvent* out, uint32_t max);

  /// 11/11 (passo 8, fnvvr5): the bridge takes our VR hits (ReportHit), done by New Vegas Co-op as its own hit
  /// listener's (a guest's: on the host's NPC as his character's; the host's: its threat and kill credit)
  bool vrNvcoopCanReportHit();

  /// 11/11 (passo 8): \p npcRefId as seen in our game (a guest's copy's id: New Vegas Co-op maps it to the host's),
  /// \p damage the health it lost here, \p flags VrNvcoopHit*. Any thread (queued, done on its next frame).
  /// 1 queued, 0 refused, -1 no such function (an older or the official NVCoop.dll: our own channel's damage instead)
  int vrNvcoopReportHit(uint32_t npcRefId, float damage, uint32_t flags);

  /// 11/11 (passo 5, fnvvr6): the bridge walks the other players' characters toward where we draw them (SetPlayerTarget)
  bool vrNvcoopCanSetTarget();

  /// 11/11 (passo 5, nvcoop-plano-nosso.md 2.1): where we draw another player's feet now (our world, game units), his cell
  /// (an interior's form id, the worldspace's outside), his heading (VrNvcoopTargetHeading), how long ago his newest pose
  /// came (ms). New Vegas Co-op's puppet walks his character there while we keep sending (250 ms), its own position else.
  /// Any thread. 1 kept, 0 refused, -1 no such function (an older or the official NVCoop.dll: our own nudge instead)
  int vrNvcoopSetPlayerTarget(uint32_t who, uint32_t space, float x, float y, float z, float heading, uint32_t ageMs, uint32_t flags);

  /// 11/11 (passo 3, fnvvr8): a ref we made or own (the test follower, the Titan's stand-in, the trade chest, a dropped
  /// magazine, a stuck knife...): \p on New Vegas Co-op leaves it alone (not shared, held still, put back, copied, nor
  /// switched off as a co-op character left in the save); off = an ordinary ref again. Kept here and sent again when the
  /// bridge is found (or found again). Any thread. Logs "VR: Net: bridge: ours ...".
  void vrNvcoopIgnoreRef(uint32_t refId, bool on, const char* what);
  /// The same by the reference's pointer (its form id read)
  void vrNvcoopIgnorePointer(const void* ref, bool on, const char* what);
  /// The same for one our script keeps in an aux variable of \p owner's (runs a script: the game's main loop only)
  void vrNvcoopIgnoreAux(const void* owner, const char* auxName, const char* what);

  /// 11/11 (passo 3, fnvvr8): New Vegas Co-op's own NPC map is there (OurRefOf / HostRefOf)
  bool vrNvcoopCanMapRefs();
  /// The NPC in our game for the host's \p hostRef (host: the same id; guest: the co-op's copy); 0 = not known
  uint32_t vrNvcoopOurRefOf(uint32_t hostRef);
  /// The host's id of our \p ourRef (host: the same id; guest: what our copy stands for); 0 = not known
  uint32_t vrNvcoopHostRefOf(uint32_t ourRef);

  /// 11/11 (passo 4, fnvvr8): we are about to move our player far on purpose (\p why VrNvcoopRebase*): for \p windowMs
  /// New Vegas Co-op takes his jump as a new place, with no group travel. Any thread. False: no such function (older or
  /// official NVCoop.dll: its travel check as before).
  bool vrNvcoopRebasePlace(uint32_t windowMs, uint32_t why, const char* what);

  /// 11/11 (passo 1, fnvvr8): a script we compiled, trusted by New Vegas Co-op like its own (not repeated on the friends
  /// by the host, not refused on a guest). Kept and sent when the bridge is found. Any thread.
  void vrNvcoopTrustScript(const void* script);

  /** \brief -1 not known (no bridge, nothing published yet), 0 no co-op, 1 host, 2 guest (joining or joined) */
  int vrNvcoopRole();
  /// The API snapshot's local player id (New Vegas Co-op reserves id 0 for its host); 0xFFFFFFFF if unknown.
  uint32_t vrNvcoopMyId();
  // Request the co-op host to travel the session to a loaded cell/worldspace. NVCoop queues this to its main thread and
  // lets its normal group-travel flow carry the guests. API v9; false when the bridge/session cannot accept it.
  bool vrNvcoopRequestHostTravel(uint32_t space, float x, float y, float z, float heading);
  bool vrNvcoopConfigureMatchBots(const VrNvcoopMatchBot* bots, uint32_t count);
  uint32_t vrNvcoopReadMatchBots(VrNvcoopMatchBotState* out, uint32_t max);
  bool vrNvcoopPrepareMatchPlayer(uint8_t playerClass, uint8_t team);
  uint32_t vrNvcoopMatchPlayerStatus();
  bool vrNvcoopApplyMatchPlayerKit();
  bool vrNvcoopRestoreMatchPlayer();

  // 15/11 (PVP-DESIGN.md / PVP-DESIGN-NVCOOP.md, API v13): a PvP session, separate from co-op (its own relay room version
  // "1080-fnvvr-pvp", its own character save, back to the main menu when it ends). A copy of the fork's structs (4-byte
  // packing; the contract is written in PVP-DESIGN.md section 8; keep equal to src/fnvvr_coop_api.h)
#pragma pack(push, 4)
  struct VrNvcoopPvpRoom {          ///< HostPvp's request
    uint32_t size;                  ///< sizeof(VrNvcoopPvpRoom)
    uint32_t mode;                  ///< 1 TDM, 2 FFA
    uint32_t arena;                 ///< 0 The Tops (0x0010D2D4), 1 Ultra-Luxe (0x0010D4ED)
    uint32_t maxPlayers;            ///< humans, 2..16
    uint32_t bots;                  ///< 0..8 (the host's FNVVR sends the roster itself: ConfigureVrMatchBots)
    uint32_t timeLimitSeconds;
    uint32_t scoreLimit;
    uint32_t reserved;
    char     name[48];              ///< UTF-8
    char     password[16];          ///< "" none
  };

  struct VrNvcoopPvpRoomInfo {      ///< ListPvpRooms' entries (PvP rooms only)
    uint8_t  id[8];                 ///< JoinPvpRoom takes it
    char     name[48];
    uint32_t mode, arena, players, maxPlayers, locked, pingMs, seenAgoMs, phase;
  };

  struct VrNvcoopPvpStatus {        ///< GetPvpStatus
    uint32_t size;                  ///< the caller's sizeof(VrNvcoopPvpStatus)
    uint32_t phase;                 ///< VrNvcoopPvp*
    uint32_t errorCode;             ///< 0 none
    uint32_t role;                  ///< 0 none, 1 host, 2 guest
    char     errorText[128];        ///< UTF-8, the last error (shown on the PvP screen)
  };
#pragma pack(pop)
  static_assert(sizeof(VrNvcoopPvpRoom) == 96 && sizeof(VrNvcoopPvpRoomInfo) == 88 && sizeof(VrNvcoopPvpStatus) == 144,
    "the fork's API 13 structs");

  constexpr uint32_t VrNvcoopPvpNone = 0, VrNvcoopPvpLoadingCharacter = 1, VrNvcoopPvpStartingRoom = 2,
                     VrNvcoopPvpLobby = 3, VrNvcoopPvpMatch = 4, VrNvcoopPvpLeaving = 5, VrNvcoopPvpError = 9;

  /// The bridge has API 13 (HostPvp ... GetPvpStatus)
  bool vrNvcoopHasPvp();
  /// From the main menu: loads the PvP character and opens a PvP room. True queued (follow GetPvpStatus)
  bool vrNvcoopHostPvp(const VrNvcoopPvpRoom& room);
  /// The PvP rooms on the relay (co-op rooms never); how many were written
  uint32_t vrNvcoopListPvpRooms(VrNvcoopPvpRoomInfo* out, uint32_t most);
  bool vrNvcoopJoinPvpRoom(const uint8_t* roomId, const char* password);
  /// Ends the PvP session (bots gone, back to the main menu, no save)
  bool vrNvcoopLeavePvp();
  /// False without API 13 (out zeroed)
  bool vrNvcoopGetPvpStatus(VrNvcoopPvpStatus& out);
  /// API v14: the name the player typed on the PvP screen (UTF-8, at most 20 letters), sent before HostPvp / JoinPvpRoom;
  /// NVCoop names the PvP character and the player with it. False without API 14
  bool vrNvcoopSetPvpPlayerName(const std::string& utf8);
  /// API v15: our class for NVCoop's weapon kit (0 Assault Carbine, 1 Hunting Shotgun, 2 Sniper Rifle, 3 none); NVCoop
  /// gives it at the start, a late join, each respawn and on a change. False without API 15
  bool vrNvcoopSetPvpPlayerClass(uint32_t playerClass);
  /// API v16: before a REVANCHE, on each game (host and guests); not for VOLTAR A SALA. False without API 16
  bool vrNvcoopPvpResetRound();
  /// API v17 (NVCoop fnvvr23n): a player's co-op voice muted here only (GetPanel's id); false without API 17
  bool vrNvcoopSetPlayerMuted(uint32_t playerId, bool muted);
  /// 1 muted, 0 not, -1 no API 17
  int vrNvcoopIsPlayerMuted(uint32_t playerId);
  /// An item given (delta > 0) or taken to our player in PvP, kept by NVCoop's PvP inventory cleaning (killstreak rewards)
  bool vrNvcoopPvpChangeItem(uint32_t formId, int32_t delta);
  /// API v18: set our class-specific primary selection (0 starter, 1 bought unlock), reapplied by NVCoop on respawn.
  bool vrNvcoopSetPvpPlayerWeapon(uint32_t choice);
  /// 16/11 API v20 (PVP-DESIGN.md 9): present?; our next respawn's place; the respawn protection; the bots' difficulty
  bool vrNvcoopHasPvp20();
  bool vrNvcoopSetPvpRespawnPoint(float x, float y, float z, float heading);
  bool vrNvcoopSetPvpSpawnProtection(uint32_t ms);
  bool vrNvcoopSetPvpBotDifficulty(uint32_t level);
  /// 16/11 API v21: King of the Hill (NVCoopVrPvpKoth, 56 bytes; the host's), the respawn protection's ms left (-1 no API)
  struct VrNvcoopPvpKoth {
    uint32_t size = 0, active = 0, zone = 0, space = 0;
    float    x = 0.0f, y = 0.0f, z = 0.0f, radius = 0.0f;
    uint32_t secondsLeft = 0, presence[2] = { }, score[2] = { }, holder = 0;
  };
  static_assert(sizeof(VrNvcoopPvpKoth) == 56, "NVCoopVrPvpKoth is 56 bytes");
  bool vrNvcoopHasPvp21();
  bool vrNvcoopSetPvpKoth(bool on);
  bool vrNvcoopReadPvpKoth(VrNvcoopPvpKoth& out);
  int32_t vrNvcoopPvpProtectionMs();
  /// API v22: the room's arena changed (the map vote), without a new room
  bool vrNvcoopHasPvp22();
  bool vrNvcoopSetPvpRoomArena(uint32_t arena);
  /// 17/11 API v23: a blade kill from behind (NVCoop kills the victim, our player credited)
  bool vrNvcoopPvpBackstab(uint32_t victimRef);
  /// 17/11 API v24: Capture the Flag (NVCoopVrPvpCtf, 84 bytes; the host's)
  struct VrNvcoopPvpCtfTeam {
    uint32_t state = 0;        ///< 0 at home, 1 carried, 2 dropped
    uint32_t carrier = 0xFF;   ///< match id (0..15 human, 0x80.. bot), 0xFF nobody
    float    x = 0.0f, y = 0.0f, z = 0.0f;           ///< the flag now (the carrier's place when carried)
    float    baseX = 0.0f, baseY = 0.0f, baseZ = 0.0f;
    uint32_t captures = 0;
  };
  struct VrNvcoopPvpCtf {
    uint32_t size = 0, active = 0, goal = 0;
    VrNvcoopPvpCtfTeam team[2];   ///< 0 NCR, 1 Legion
  };
  static_assert(sizeof(VrNvcoopPvpCtf) == 84, "NVCoopVrPvpCtf is 84 bytes");
  bool vrNvcoopHasPvp24();
  bool vrNvcoopSetPvpCtf(bool on);
  /// 17/11 API v25: the Capture the Flag goal (captures to win, 1 to 10), the host's, with each CTF match / rematch
  bool vrNvcoopSetPvpCtfGoal(uint32_t goal);
  bool vrNvcoopReadPvpCtf(VrNvcoopPvpCtf& out);
  bool vrNvcoopPvpCtfTouch(uint32_t team, uint32_t playerId);
  /// 17/11 API v26 (PVP-DESIGN.md 11.1): no respawn while on (Elimination, Horde), on every game; respawn now
  /// (flags 1: the living ones back at their point too; 2: the host's bots too)
  bool vrNvcoopHasPvp26();
  bool vrNvcoopSetPvpNoRespawn(bool on);
  bool vrNvcoopPvpRespawnNow(uint32_t flags);
  /// 17/11 API v27 (PVP-DESIGN.md 11.2): Horde, the host's (NVCoopVrPvpHorde, 56 bytes)
  struct VrNvcoopPvpHorde {
    uint32_t size = 0, active = 0, wave = 0, spawned = 0, alive = 0, killed = 0;
    uint16_t killsBy[16] = { };
  };
  static_assert(sizeof(VrNvcoopPvpHorde) == 56, "NVCoopVrPvpHorde is 56 bytes");
  bool vrNvcoopHasPvp27();
  bool vrNvcoopSetPvpHorde(bool on);
  bool vrNvcoopPvpHordeWave(uint32_t wave, uint32_t count, uint32_t kinds, uint32_t healthPct);
  bool vrNvcoopReadPvpHorde(VrNvcoopPvpHorde& out);
  /// 17/11 API v28 (PVP-DESIGN.md 11.3): the Juggernaut now (0xFF none), the host's
  bool vrNvcoopHasPvp28();
  bool vrNvcoopSetPvpJuggernaut(uint32_t playerId);
  /// 17/11 API v29 (PVP-DESIGN.md 11.4): our kit weapons' mods (bits 0-2 primary, 8-10 pistol)
  bool vrNvcoopHasPvp29();
  bool vrNvcoopSetPvpPlayerWeaponMods(uint32_t mods);
  /// 17/11 API v30 (PVP-DESIGN.md 11.7): The Strip's part for the next spawns (0 RUA 1 the main street, 1 RUA 2 north past the gate)
  bool vrNvcoopHasPvp30();
  bool vrNvcoopSetPvpStripZone(uint32_t zone);
  /// 17/11 API v31 (PVP-DESIGN.md 11.8): everyone held still (the start / Elimination's break): the local player and, on the host,
  /// the bots out of combat and not hurt
  bool vrNvcoopHasPvp31();
  bool vrNvcoopSetPvpFreeze(bool on);
  /// In a PvP session's lobby or match (phase 3 or 4)
  bool vrNvcoopInPvp();

  /** \brief In a co-op session: hosting, or a guest that has joined */
  bool vrNvcoopInSession();

  /** \brief A guest's join under way (connecting, waiting for the welcome, fixing mods) */
  bool vrNvcoopJoining();

  /** \brief -1 not known (no bridge or no session), 0 up, 1 down (New Vegas Co-op's own: down, game over, or waiting
   *         for the host to load after one) */
  int vrNvcoopOwnDowned();

  /** \brief New Vegas Co-op hides the other players' characters as a cutscene (our controls off, no VR reason) */
  bool vrNvcoopCutsceneHiding();

  /** \brief The other players (not us); returns how many there are */
  uint32_t vrNvcoopPlayers(VrNvcoopPlayer* out, uint32_t most);

}
