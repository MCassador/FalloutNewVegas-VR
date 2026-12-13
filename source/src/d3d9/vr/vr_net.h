#pragma once

#include <functional>
#include <string>
#include <vector>

#include "vr_types.h"
#include "vr_game_space.h"
#include "vr_weapon_aim.h"
#include "vr_match_mode.h"
#include "vr_match_killfeed.h"

namespace dxvk {

  class VrAircraft;
  struct VrRemotePose;

  /**
   * \brief Sets the link up, once, from the configuration
   * \param [in] enabled d3d9.vrNet: talks to the other players' FNVVR
   * \param [in] mirror d3d9.vrNetMirror: for a test alone: what we send comes back
   *    as another player's, a moment later and to the side
   * \param [in] bot d3d9.vrNetBot: for a test alone: an NPC flies an aircraft round
   *    the player, drawn the way another player's is
   */
  void vrNetConfigure(bool enabled, bool mirror, bool bot);

  /**
   * \brief The simulated pilot of d3d9.vrNetBot is on: the VR menu's Tests tab commands him
   */
  bool vrNetBotEnabled();

  /**
   * \brief A projectile was made: a shot of the player or of the mod's gun may hit another player's aircraft, which is only drawn
   *
   * From any thread that makes projectiles.
   */
  void vrNetNoteShot(void* shooter, void* weapon, float x, float y, float z, float heading, float pitch);

  /**
   * \brief A frame of the link between the players' FNVVR
   *
   * 09/11 (user: "he his and I mine, all in sync"): New Vegas Co-op shares the
   * game's world and the players' walking characters; what our VR adds to them (flying
   * the Vertibird) it cannot know. This sends it on a channel of Steam's of its own (the
   * mod reads channel 0 only), found by the mod's own sign of a game hosted, and draws
   * the others' aircraft with their characters out of sight meanwhile.
   *
   * Only on the game's main thread.
   *
   * \param [in] aircraft Our aircraft
   * \param [in] busy The player has his own reasons for his controls to be off
   * \param [in] dt Time since the last frame, in seconds
   */
  void vrNetUpdate(const VrAircraft& aircraft, bool busy, float dt);

  /**
   * \brief 10/11 (the review: the kills, cuts, pushes and drags of the other player were done inside the frame's drawing,
   *        while the AI threads cast their rays; the hands' own go through the game's main loop since the 28/10 crash):
   *        the other player's doings to NPCs, from xNVSE's main loop
   */
  void vrNetOnMainLoop();

  /**
   * \brief 10/11 (MODWVR's idea: a game frozen, not crashed, left nothing): the game's main loop beats here; 20 s
   *        without a beat (not loading), FNVVR-travou-*.dmp and where the main thread stands go to the log
   */
  void vrHangBeat(bool loading);

  /**
   * \brief How to cast a ray in the game's physics: from, to, the share of the way to what it hit; false if nothing
   */
  void vrNetSetRay(std::function<bool(const VrVector3&, const VrVector3&, float&)> ray);

  /**
   * \brief 10/11: the game's Havok ray (the one set above): 1 met something (share of the way), 0 clear, -1 none set
   */
  int vrNetRay(const VrVector3& from, const VrVector3& to, float& share);

  /**
   * \brief Lets go of what is drawn (a game is being loaded)
   */
  void vrNetForget();

  /**
   * \brief 09/11: the player's aircraft, shot down, left by its pilot in the air: its wreck falls on where it was, drawn as another's aircraft
   *        is (and sent so to the other player), until the ground, where it blows up and lies a while
   */
  void vrNetOwnWreck(const VrVector3& eyes, const VrVector3& right, const VrVector3& forward, const VrVector3& up, const VrVector3& velocity);

  /**
   * \brief 09/11: the test pilot shot down has jumped: his NPC (once), where he jumped and his heading, for the parachute's riders
   */
  bool vrNetTakeBotJumper(uintptr_t& actor, VrVector3& from, float& yaw);

  /**
   * \brief 09/11: the test pilot's NPC is down from his parachute: the wreck can go
   */
  void vrNetBotJumperDown();

  /**
   * \brief 09/11 (user, co-op: "each one seeing the other's hand moving"): our headset and controllers this frame (in
   *        our game's world), sent 30 times a second; has false when there is nothing to show (a menu, flying)
   */
  void vrNetSetOwnPose(bool has, const VrRemotePose& pose);

  /// 10/11 (user: "when I'm dying it's bugged"): New Vegas Co-op has us down (its lying clip, the controls off, the health
  /// at 1), or we are dead: our body under the headset left to the game
  bool vrNetOwnDowned();

  /// 10/11: we joined another player's co-op game (his game runs the story; New Vegas Co-op detaches our quests' scripts)
  bool vrNetIsGuest();

  /// 10/11: another player's FNVVR is linked (co-op): what changes one world alone (its time) is left out
  bool vrNetHasPeers();

  /// 11/11: we were downed (New Vegas Co-op) while piloting: the aircraft is to be left now (once)
  bool vrNetTakeDownedEject();

  /// 11/11 (user: "my knife thrown at my friend blew his head off here, he is fine in his game"): \p actor is another
  /// player's character (the co-op's copy of him, or his body streamed while down): not cut, blown up nor stuck here
  bool vrNetIsPeerCharacter(uintptr_t actor);

  /// 13/11 (co-op PvP, vr_pvp_hits.cpp): sent to the player whose character \p actor is (false: none known); to all;
  /// the character drawn for a player (0: none). The game's thread (vrNetUpdate) only
  bool vrNetSendToCharacterOwner(uintptr_t actor, const void* data, uint32_t size);
  void vrNetSendToAllPeers(const void* data, uint32_t size);
  /// 15/11 (online PvP): a hit of ours on another player's character may be sent: always outside a PvP match; in one,
  /// only while it runs, on an enemy (TDM) or anyone playing (FFA), never on or by someone still choosing
  bool vrNetMatchHitAllowed(uintptr_t actor);
  /// 15/11 (PvP stage 1, PVP-DESIGN.md): the VR-owned match of a PvP session (NVCoop API 13), host authoritative; a
  /// co-op session never carries one. The game's thread (vrNetUpdate / the PvP screen) only.
  enum class VrMatchStartStatus : uint8_t { None, Warmup, Traveling, WaitingPeers, Active, Finished, Failed };
  enum class VrMatchError : uint8_t {
    NoError, ApiUnsupported, TravelRejected, TravelTimeout, PlayerMissing, SpawnFailed,
    ReturnFailed, NotHost, NotInSession, PlayerDowned, NotReady
  };
  struct VrMatchRuntimeStatus {
    VrMatchStartStatus status = VrMatchStartStatus::None;
    VrMatchError error = VrMatchError::NoError;
    bool canRetry = false;
    bool canCancel = false;
    bool allReady = false;
    uint8_t readyPlayers = 0;
    uint8_t connectedPlayers = 0;
  };
  /// The host, in his PvP room's lobby: a new round with these settings (bots filled, everyone in the lobby)
  bool vrNetMatchConfigure(const VrMatchSettings& settings);
  /// The PvP screen's "Criar partida": applied when the NVCoop PvP room reaches its lobby (vrNetUpdate)
  void vrNetPvpSetHostSettings(const VrMatchSettings& settings);
  bool vrNetMatchRefreshRoster();
  /// Our own player's choices (a guest asks the host; the host applies them)
  bool vrNetMatchSetClass(VrMatchClass playerClass);
  /// 16/11 catalog (PVP-DESIGN.md 8b): slot 0 = the class's primary, 1 = the slot-3 pistol; index 0..5
  bool vrNetMatchBuyWeapon(uint8_t slot, uint8_t index);
  /// 17/11 (PVP-DESIGN.md 11.9): a catalog weapon's form id in this game (a DLC's by its load index), 0 its plugin not loaded
  uint32_t vrNetCatalogForm(const VrMatchWeaponOption* option);
  /// 17/11 (ACESSÓRIOS, PVP-DESIGN.md 11.4): the weapon form's mod slot (0..2): its IMOD form and its effect (WEAPON_MOD_EFFECT:
  /// 14 scope, 11 silencer, 2 bigger magazine...); false none. Its price in the arsenal
  bool vrNetWeaponMod(uint32_t weaponForm, uint8_t mod, uint32_t& imodForm, uint32_t& effect);
  uint16_t vrNetWeaponModPrice(uint32_t effect);
  /// 17/11: the weapon's mods logged once ("arsenal: <name> mods: n (...)", with the raw slots read)
  void vrNetLogWeaponMods(uint32_t weaponForm, const char* name);
  /// 17/11: buy that mod slot of the equipped weapon (slot 0 primary, 1 pistol); host-authoritative (guest: FVM1 kind 16)
  bool vrNetMatchBuyMod(uint8_t slot, uint8_t mod);
  bool vrNetMatchSetTeam(VrMatchTeam team);
  bool vrNetMatchSetReady(bool ready);
  bool vrNetMatchLocalReady();
  /// Our id in the match (host 0), 0xFF none
  uint8_t vrNetMatchLocalId();
  bool vrNetMatchStart();
  VrMatchRuntimeStatus vrNetMatchRuntimeStatus();
  bool vrNetMatchBotsReady(uint32_t* ready, uint32_t* total, uint32_t* failed);
  bool vrNetMatchRetryTravel();
  bool vrNetMatchCancelTravel();
  bool vrNetMatchRematch();
  /// 16/11: a killstreak reward still given or ending (out of the vehicle, dismissed, its item taken): the round's choices wait
  bool vrNetPvpRewardEnding();
  /// 16/11: the reward's end wants us out of BT (the renderer runs the B-held exit once)
  bool vrNetTakePvpTitanExit();
  /// 17/11: the match not running while we fly the Vertibird: out by its own way (taken once)
  bool vrNetTakePvpAircraftExit();
  /// 17/11: every PvP state of ours cleared (leaving PvP / back at the main menu), what was cleared logged
  void vrNetPvpLeftCleanup(const char* why);
  /// 16/11: a killstreak reward's end begun (out of the vehicle first)
  void vrNetPvpEndRewards(const char* why);
  /// 16/11 (end screen): VOLTAR A SALA (and after 60 s without a choice): the pre-match lobby, teams and classes kept
  bool vrNetMatchBackToLobby();
  /// The host's time left on the results before the lobby comes by itself (60000 elsewhere)
  uint32_t vrNetMatchFinishedMsLeft();
  /// Leave PvP (NVCoop ends the session, back to the main menu, no save)
  bool vrNetPvpLeave();
  bool vrNetMatchEnabled();
  /// d3d9.vrPvpMedals: final awards and confirmed-headshot telemetry in PvP only.
  void vrNetPvpMedalsConfigure(bool enabled);
  bool vrNetPvpMedalsEnabled();
  /// 16/11: a loaded plugin's load index (vr_stereo_renderer.cpp): -2 not loaded, -1 the game's list not read
  int32_t vrLoadedPluginIndex(const char* file);
  /// 16/11 (MODWVR's scoreboard MUTE): that player's FNVVR voice not played here (New Vegas Co-op id)
  void vrNetPvpSetMuted(uint8_t playerId, bool muted);
  bool vrNetPvpMuted(uint8_t playerId);
  /// 16/11 (killstreaks): our kills since we last died this round, the reward running (1 BT, 2 Vertibird) and its time left
  bool vrNetPvpStreak(uint32_t& streak, uint32_t& rewardKind, uint32_t& rewardMsLeft);
  /// 16/11 (arsenal ESPECIAIS): buy BT (1) / Vertibird (2) from the host; every press logged with its outcome
  bool vrNetMatchBuySpecial(uint8_t kind);
  /// Our BT cooldown left after our last BT special (ms), 0 none
  uint32_t vrNetPvpSpecialCooldownMs();
  /// 16/11 (API v20): the respawn protection's time left since our respawn (ms; NVCoop ends it earlier at our first shot)
  uint32_t vrNetPvpProtectionMs();

  /// 17/11 (user: a soft glow on a protected player's body): the other players, as we draw them, whose spawn protection is on (their pose says so), by match id,
  /// with a point at their chest in the game's world; how many were written
  struct VrNetGlow {
    uint8_t   id = 0;
    VrVector3 chest = { };
  };
  uint32_t vrNetProtectedGlows(VrNetGlow* out, uint32_t most);
  /// 16/11 (3-2-1): the start countdown's second shown now (3, 2, 1), 0 none
  uint32_t vrNetPvpCountdown();
  /// 16/11 King of the Hill (NVCoop v21; a guest's from the host's FVM1 kind 5): the zone in the game's world
  struct VrNetKoth {
    bool      active = false;
    uint8_t   zone = 0, holder = 0;          ///< holder: 0 nobody, 1 NCR, 2 Legion, 3 contested
    uint8_t   presence[2] = { };             ///< NCR, Legion inside now
    uint16_t  score[2] = { };                ///< NCR, Legion: seconds held alone
    uint16_t  secondsLeft = 0;               ///< before the zone moves
    VrVector3 at = { };
    float     radius = 0.0f;
    uint32_t  roundId = 0, receivedAt = 0;
  };
  bool vrNetPvpKoth(VrNetKoth& out);
  /// 17/11 Capture the Flag (NVCoop v24; a guest's from the host's FVM1 kind 15): flags and bases in the game's world
  struct VrNetCtf {
    bool      active = false;
    uint8_t   state[2] = { };              ///< NCR's, Legion's flag: 0 home, 1 carried, 2 dropped
    uint8_t   carrier[2] = { 0xFF, 0xFF }; ///< match id carrying it, 0xFF nobody
    VrVector3 flag[2] = { }, home[2] = { };
    uint8_t   captures[2] = { };
    uint32_t  roundId = 0, receivedAt = 0;
    /// 17/11: carried by another player we draw: flag[] is then his hand's place (his hand as drawn here), not the point NVCoop gives
    bool      inHand[2] = { };
  };
  bool vrNetPvpCtf(VrNetCtf& out);
  /// 17/11 (PVP-DESIGN.md 11.5): Elimination / Horde / Juggernaut's state (the host's; a guest's from FVM1 kind 16)
  struct VrNetModeExtra {
    bool     active = false;
    uint8_t  mode = 0;            ///< VrMatchMode
    uint8_t  stage = 0;           ///< 0 fighting, 1 round / wave over, 2 buying (between)
    uint8_t  number = 0;          ///< Elimination round / Horde wave
    uint8_t  jugId = 0xFF;        ///< the Juggernaut's match id, 0xFF none
    uint16_t secondsLeft = 0;     ///< of the stage
    uint8_t  alive[2] = { };      ///< NCR, Legion
    uint16_t enemiesLeft = 0, enemiesTotal = 0;
    uint32_t roundId = 0, downMask = 0, receivedAt = 0;
    uint8_t  jugTime5[16] = { };  ///< per snapshot row: seconds as Juggernaut / 5
  };
  bool vrNetPvpModeExtra(VrNetModeExtra& out);
  /// 17/11 (ASSISTIR O ALIADO): our living teammates' heads in this game (humans: their characters; bots: their refs)
  struct VrNetSpectateTarget { uint8_t id = 0; bool bot = false; VrVector3 head = { }; };
  uint32_t vrNetSpectateTargets(VrNetSpectateTarget* out, uint32_t most);
  /// 17/11: who the renderer's spectate camera follows now (0xFF none), and his name / side (0 NCR, 1 Legion) for our down panel
  void vrNetSetSpectated(uint8_t id, bool bot);
  bool vrNetSpectated(std::string& name, uint8_t& team);
  /// Our hand touched that team's flag (0 NCR, 1 Legion): take the enemy's, return our dropped one (the host decides)
  void vrNetPvpCtfTouch(uint8_t team);
  /// 16/11 map vote (round's end, NVCoop v22): our vote; the host's counts (0..2) and ours (-1 none)
  bool vrNetMatchVoteArena(VrMatchArena arena);
  /// 17/11: our blade kill from behind on that match id, counted by the host (medal "PELAS COSTAS")
  void vrNetMatchBackstab(uint8_t victimId);
  bool vrNetMatchArenaVotes(uint8_t counts[3], int& mine);
  /// The special's call item (TitanFallout's marker / the Vertibird flare), 0 its plugin not loaded
  uint32_t vrNetPvpSpecialForm(uint8_t kind);
  /// Our special BT's health in % of its lowered maximum while the BT special runs; false unknown
  bool vrNetPvpSpecialBtHealth(int32_t& percent);
  /// 15/11: d3d9.vrPvpPerf: lighter decals and the always-on Pip-Boy paused while in a PvP session
  void vrNetPvpPerfConfigure(bool enabled);
  /// 16/11: d3d9.vrPvpNoHudMessages: the game's HUD notices dropped while in a PvP session
  void vrNetPvpQuietConfigure(bool enabled);
  /// 15/11 (PvP respawn, d3d9.vrPvpRespawnFix): the body's parts collapsed to \p count (it had \p most): in a PvP match the
  /// player's 3D is asked again (JIP's Update3D on the main loop), at most once each 5 s and 3 times in a row
  void vrNetBodyPartsLost(uint32_t count, uint32_t most);
  void vrNetPvpRespawnFixConfigure(bool enabled);
  /// 16/11: in a PvP match (d3d9.vrPvpRespawnFix): a respawn is instant for the view (no 1.5 s hold, no third person)
  bool vrNetPvpInstantRespawn();
  /// 16/11: we were down (New Vegas Co-op) less than \p seconds ago
  bool vrNetDownWithin(double seconds);
  /// 15/11 (join in progress): a guest who joined a running match: choosing team/class, his spawn's countdown (msLeft),
  /// being placed; None otherwise (also once placed)
  enum class VrMatchLateJoin : uint8_t { None, Choosing, Countdown, Placing };
  VrMatchLateJoin vrNetMatchLateJoin(uint32_t& msLeft);
  /// The late joiner's choice is made: the host spawns him in (one bot of his side leaves)
  bool vrNetMatchLateSpawn();
  /// Our Steam persona name (UTF-8), "" without Steam
  std::string vrNetSteamName();
  void vrNetMatchSetEnabled(bool enabled);
  bool vrNetMatchSnapshot(VrMatchSnapshot& out);
  bool vrNetMatchKillFeed(VrMatchKillFeedModel& out);
  bool vrNetMatchRecordKill(uint8_t killer, uint8_t victim);
  bool vrNetMatchRecordDeath(uint8_t victim);
  uintptr_t vrNetPeerCharacterOf(uint64_t peerId);

  /// 11/11: this PC hosts the co-op: the router asked (UPnP) to open \p coopPort (UDP/TCP) and \p coopPort + 1 (UDP), on a thread; once
  void vrNetUpnpOpen(uint16_t coopPort);

  /// 11/11 (the review M2): this PC no longer hosts: the router's ports closed (on the UPnP thread; also when the game quits)
  void vrNetUpnpClose();

  /// 11/11 (the review M1): a line for the log from the room list's or UPnP's thread, written by the game's thread
  /// (vrNetThreadLogDrain) so those threads never hold the Logger's lock; nothing once the game quits
  void vrNetThreadSay(bool warn, const std::string& text);
  void vrNetThreadLogDrain();

  /// 11/11 (the review M1): the game said it quits (OSGlobals' quitGame) or the DLL is going down. Any thread
  bool vrNetGameQuitting();
  /// 21/11: d3d9.vrQuitCheckCached (test, off): the OSGlobals object checked by VirtualQuery once per pointer, not at every present
  void vrNetQuitCheckCachedConfigure(bool enabled);

  /// 11/11 (the review A3): \p form is a reference (form type 0x3A-0x40 or 0x69) with its vtable in the game's executable
  bool vrNetFormIsReference(const void* form);

  /// 11/11: this PC's public address as its router said (UPnP), empty until known
  std::string vrNetPublicAddress();

  /// 11/11: the public address a DHT node says it sees us at (when UPnP gives none)
  void vrNetNotePublicSeen(const std::string& address);

  /// 11/11 (user: "rooms without Steam, as MODWVR's"): a co-op host found by the DHT or the LAN
  struct VrNetRoom {
    uint32_t    ip = 0;       // network order
    uint16_t    port = 0;     // the co-op's
    std::string name;
    std::string address;
    uint32_t    seen = 0;     // GetTickCount
    // 11/11 (one connection): a room on our relay server (joined by its id through New Vegas Co-op, no address)
    bool        server = false;
    uint8_t     serverId[8] = { };
    uint32_t    players = 0;
    bool        locked = false;
  };

  void vrNetLobbyStart();
  void vrNetLobbyHosting(bool hosting, uint16_t coopPort);
  void vrNetLobbySearch();
  std::vector<VrNetRoom> vrNetLobbyRooms();

  /// 11/11 (the rooms' screen): this PC hosts (its room announced, no rooms looked for meanwhile)
  bool vrNetLobbyIsHosting();
  /// 11/11: a look for rooms asked or under way
  bool vrNetLobbySearching();
  /// 11/11: \p room joined: JoinAddress set, New Vegas Co-op's own Join Co-op run (at the main menu only).
  /// 0 run; 1 a join already under way (\p why: what tells it; the address set for the next one); 2 Join Co-op not found
  int vrNetLobbyJoin(const VrNetRoom& room, std::string& why);
  /// 11/11: New Vegas Co-op's own Host Co-op run (at the main menu only); false if not found
  bool vrNetLobbyHost();

  /// 11/11: New Vegas Co-op's own Join Co-op dialog (a Steam friend's game, by IP, the last IP)
  bool vrNetLobbyJoinDialog();
  /// 11/11: a join under way (ours, or New Vegas Co-op's log says so); \p address the one we set last
  bool vrNetLobbyJoinUnderWay(std::string& why, std::string& address);
  /// 11/11: the rooms' screen asked to open (the main menu's button, the VR menu's Online tab); \p from said in the log
  void vrNetLobbyScreenRequest(const char* from);
  bool vrNetLobbyScreenTakeRequest(std::string& from);
  /// 15/11 (PvP stage 1): the PvP screen (vr_pvp_screen.cpp), asked by the main menu's "PvP", the rooms screen's PVP button
  /// or the VR menu's Online tab; taken by the renderer
  void vrNetPvpScreenRequest(const char* from);
  bool vrNetPvpScreenTakeRequest(std::string& from);
  /// 11/11: the renderer can show the rooms' screen now (called each frame it can); else the main menu's button shows the message box
  void vrNetLobbyScreenAlive();

  /// 11/11: the address the co-op's Join Co-op uses (NVCoop.ini JoinAddress) set to \p address
  void vrNetCoopJoinSet(const std::string& address);

  /// 11/11: "Salas Online" on the game's main menu (MODWVR's way: the start menu's option set-up call taken)
  void vrNetMainMenuInstall();

  /// 11/11 (plano A): the cells' scripted references checked before the game runs them (a freed one taken out, logged)
  void vrNetCellScriptGuardInstall();

  /// 10/11: our melee blow struck \p actor (a guest's: its health lost sent to the host's game)
  void vrNetNoteMeleeHit(uintptr_t actor);

  /// 11/11 (passo 8, d3d9.vrNetHitsViaCoop, on by default): our VR hits on NPCs go to New Vegas Co-op's own hits through
  /// its bridge (ReportHit) instead of our channel's Damage/Kill acts, when the bridge has it (off: the old way, to compare)
  void vrNetHitsViaCoop(bool on);

  /// 11/11 (passo 5, d3d9.vrNetPuppetViaCoop, on by default): the other player's co-op character walked by New Vegas Co-op's
  /// puppet toward where we draw his feet (its bridge's SetPlayerTarget), our own "brought to his feet" off (off: the old way)
  void vrNetPuppetViaCoop(bool on);

  /// 13/11 (online: "do the correct sync of the BT; jumping is kind of buggy"; on by default): d3d9.vrTitanNetJump (our
  /// jump's curve sent as FNB3, his drawn on it, legs held in the air), d3d9.vrTitanNetGround (his BT put on our ground
  /// when not in his jump), d3d9.vrTitanNetHideCopy (the co-op's copy of his BT hidden while his is drawn as a picture)
  void vrNetTitanSync(bool jump, bool ground, bool hideCopy);

  /// 13/11 (online BT-7274, d3d9.vrTitanNetBt7274, on by default): our BT drawn by our game as BT-7274 goes bone by bone
  /// (FNB5) with its following shots; the other player's drawn here as BT-7274 from his (BT7274.NIF needed here)
  void vrNetTitanBt7274(bool on);

  /// 12/11 (d3d9.vrNetNpcEpochs, on by default): one owner per shared NPC and per part cut off one, with epochs (FNO1
  /// claims and releases, the owner and epoch in each NPC pose and piece packet; older or not-the-owner's ones dropped);
  /// off: who sends an NPC by the old timing (the last hand; within 0.2 s the host)
  void vrNetNpcEpochs(bool on);

  /// 12/11 (d3d9.vrNetAnimCheck, on by default): the other player's body and his NPCs as drawn here checked for
  /// rubber-banding, sliding and T-poses, counted in the log every 10 s ("VR: Net: animcheck:")
  void vrNetAnimCheck(bool on);

  /// 14/11: d3d9.vrNetNpcAmbientSticky (the host's ambient NPC set kept, fewer swaps between his bones and the co-op's copy)
  /// and d3d9.vrNetCorpseGrabLocal (a dead NPC drawn from our physics 3 s after the other game's last bones, ours to grab);
  /// vrNetGrabMissed: a hand's grab found nothing (logged when a body the other game draws was near it)
  void vrNetNpcAmbientSticky(bool on);
  void vrNetCorpseGrabLocal(bool on);
  void vrNetGrabMissed(uint32_t hand, const VrVector3& at);

  /// 13/11 (d3d9.vrNetRideFix, on by default): riding in another player's aircraft, our eyes stay in his seat with a menu
  /// or the Pip-Boy open and the game-seat eye height is off; his riding poses out of our cabin and his missing body there
  /// held from his last in it; his seated body's eyes may lean further
  void vrNetRideFix(bool on);
  bool vrNetRideFixOn();

  /// 13/11 (d3d9.vrNetRemotePipFix, on by default): our held Pip-Boy sent in our sent hand's frame (his drawn in his), his
  /// forearm's full sleeve shown when his Pip-Boy is off his wrist
  void vrNetRemotePipFix(bool on);
  bool vrNetRemotePipFixOn();

  /**
   * \brief 10/11 (user: "ride in the aircraft with my friend"): riding in another player's aircraft, its left seat: where the
   *        eyes go (as a cockpit's), turned with it
   */
  bool vrNetRideSeat(VrGameCameraPose& seat);

  /// 10/11: riding in another player's aircraft
  bool vrNetRiding();

  /// 22/11 (co-op): online, flying our airplane in its cockpit view: our pose may be sent (in the airplane's frame, PosePiloting)
  bool vrNetPlanePoseReady();

  /// 12/11: another player rides in our aircraft (his pose says so)
  bool vrNetPeerRidesOurs();

  /// 10/11 (user: "walking in the cabin"): riding, walked away from the seat (standing); the left stick walks us in his cabin
  bool vrNetRideStanding();
  void vrNetRideMove(float stickX, float stickY, const VrVector3& look, float dt);

  /// 12/11: riding and standing in his cabin: the way we walk in it (the game's axes) and how fast (m/s), for the legs
  bool vrNetRideWalk(VrVector3& way, float& speed);

  /// 12/11: the seat of our aircraft another player riding in it sits in (from his pose): 1 the left, 0 the right, -1 none
  int32_t vrNetPeerRideSeatIn();

  /// 11/11 (user: "a button to raise him without the keyboard"): the VR Activate (A) held this frame: near a downed (or
  /// hurt) friend, New Vegas Co-op's revive (give-Stimpak) hold goes on as if E were held (its API 2 HoldRevive)
  void vrNetReviveInput(bool activateHeld);

  /// 12/11 (co-op, the audit fnvvr16: the co-op's names and "DOWNED" on the flat HUD): another co-op player's plate in VR
  struct VrNetTag {
    uint32_t    id = 0;
    std::string name;
    /// Over his head, in the game's world (its units)
    VrVector3   head = { };
    bool        downed = false;
    bool        dragged = false;
    /// His bleed-out's seconds left (counted here as New Vegas Co-op counts them), -1 not known
    float       bleedLeft = -1.0f;
    /// Our revive's hold on him (A), 0 to 1; -1 none
    float       reviving = -1.0f;
  };

  /// 12/11: the other co-op players to put a plate over (none while New Vegas Co-op hides them as a cutscene, nor one
  /// hidden, dead or not drawn here); how many were written. The game's thread.
  uint32_t vrNetTags(VrNetTag* out, uint32_t most);

  /// 12/11: we are down (co-op): our bleed-out's seconds left (-1 not known), the friend's revive on us as his FNVVR
  /// sends it (-1 none) and his name
  struct VrNetOwnDown {
    float       bleedLeft = -1.0f;
    float       friendProgress = -1.0f;
    std::string friendName;
  };
  bool vrNetOwnDownState(VrNetOwnDown& out);

  /// 11/11: lying down, our own body as posed this frame sent bone by bone (called right after the body is posed)
  void vrNetSendOwnBodyBones();

  /// 10/11: an XRE platform lift started here (which, the floor it leaves): for the other player's game
  void vrNetNoteLift(uint8_t index, uint8_t floor);

  /// 10/11: just out of a ride in the air (once): the parachute opens by itself
  bool vrNetTakeRideEject();

  /// 10/11: our body as we see it this frame (nullptr: not shown), sent with our pose
  struct VrBodyShared;
  void vrNetSetOwnBody(const VrBodyShared* body);

  /**
   * \brief 09/11: the other players' characters posed as their headsets and hands, before the eyes are drawn
   *        (vrRemoteBodyRestore puts them back). Only on the game's main thread.
   */
  void vrNetPoseOthers(float dt);

  /**
   * \brief 09/11 (user: "if we cut off a leg, an arm of an NPC, it must show for both"): our hands (or the Titan's) cut
   *        off a part with the game's dismember: the same is done to his copy of that NPC
   */
  void vrNetNoteDismember(uintptr_t actor, uint32_t kind, int32_t part);

  /**
   * \brief 11/11 (co-op, parts glitching): the part (0-14, the game's body part) is off him in the game's own limb list
   *        (ExtraDismemberedLimbs' mask): cut or blown up already. Game thread
   */
  bool vrNetLimbGone(uintptr_t actor, int32_t part);

  /**
   * \brief 11/11 (co-op): his bones were drawn as the other player's game sends them in the last half second (an NPC,
   *        not a player's character or a Titan); his death reaction here is let go then. Any thread
   */
  bool vrNetNpcPosedFromOther(uintptr_t actor);

  /**
   * \brief 09/11 (user: "the physics synchronized"): a hand of ours took a body (a corpse's part, an object): its
   *        reference, the body and the point held in its frame (Havok units); sent with our pose while held
   */
  void vrNetNoteGrab(uint32_t hand, uintptr_t ref, const void* body, const VrVector3& local);

  /// 09/11: that hand let go
  void vrNetNoteRelease(uint32_t hand);

  /**
   * \brief 09/11: what another player's hand holds: the same reference (its id, or its kind and where it was for one
   *        made while playing), its ragdoll's body (-1: its first body), the point held in that body's frame (Havok
   *        units) and where his hand is in our world (game units)
   */
  struct VrNetRemoteGrab {
    uint32_t  key   = 0;
    uint32_t  ref   = 0;
    uint32_t  base  = 0;
    int32_t   index = -1;
    VrVector3 at     = { };
    VrVector3 local  = { };
    VrVector3 target = { };
  };

  /// 09/11: the other players' hands' holds now, at most \p most; their count
  uint32_t vrNetRemoteGrabs(VrNetRemoteGrab* out, uint32_t most);

  /**
   * \brief 11/11 (user: "a piece cut off lands in a different place for each one; can the host send the pieces' places
   *        as it does the bodies"; "he and I can take the fallen head in the hand and it shows right"): a hand of ours
   *        took a part cut off an NPC (\p piece: its 'DismemberedLimbN' node under his root): ours to send while held, in
   *        the hand's frame, then until it lies still once let go (vrNetNoteRelease)
   */
  void vrNetNotePieceGrab(uint32_t hand, uintptr_t actor, uintptr_t piece);

  /// 11/11: the parts cut off held in our hands read as drawn now (after the hands placed them, before the eyes), in our
  /// hands' frames as our pose sends them. Main thread
  void vrNetCapturePieces();

  /**
   * \brief 11/11: a part cut off an NPC as the other player's game has it: our piece's bones (those with a body), where
   *        they go this frame (game units, our world), their bodies and each body's place and turn in its bone's frame
   */
  constexpr uint32_t VrNetPieceBones = 6;

  struct VrNetPieceTarget {
    uint32_t       count = 0;
    uintptr_t      nodes[VrNetPieceBones] = { };
    VrVector3      places[VrNetPieceBones] = { };
    VrGameRotation turns[VrNetPieceBones];
    /// bhkRigidBody and its hkpRigidBody (0: no body)
    uintptr_t      bhks[VrNetPieceBones] = { };
    uintptr_t      bodies[VrNetPieceBones] = { };
    VrVector3      bodyAt[VrNetPieceBones] = { };
    VrGameRotation bodyTurn[VrNetPieceBones];
    /// drawn exactly there this frame (in his hand, or moving in his game); lying still there; in his hand
    bool           drawn = false;
    bool           settled = false;
    bool           inHand = false;
    uint32_t       ref = 0;
    int32_t        part = -1;
  };

  /// 11/11: the parts cut off the other game sends that are here now, at most \p most; their count (none while loading)
  uint32_t vrNetPieceTargets(VrNetPieceTarget* out, uint32_t most);

  /// 11/11: what the hands' physics did with them this update, for the log's counts
  void vrNetNotePieceDrive(uint32_t driven, uint32_t moved, uint32_t lying);

  /// 11/11 (passo 3): the NPC another player's \p ref names in our game by New Vegas Co-op's own map (the bridge); 0 =
  /// not by it (no bridge, not in its map, or what it names is not usable): the old search then. Logs hits and misses.
  uintptr_t vrNetBridgeActor(uint32_t ref, uint32_t base);

  /**
   * \brief 10/11 (user, co-op: the shots where the other player aims): \p shooter is another player's character: the
   *        muzzle of the gun in his hand here and the way he aims it (the game's world). From any thread.
   */
  bool vrNetRemoteAim(const void* shooter, VrVector3& muzzle, VrVector3& way);

  /**
   * \brief 10/11 (user: "the shots don't come out exactly right"): a shot of ours as it left (the muzzle, its way; a
   *        throw's speed), sent at once: the other player's copy of our character fires exactly that one
   */
  void vrNetNoteOwnShot(const VrVector3& muzzle, const VrVector3& way, float speed, bool thrown);

  /**
   * \brief 10/11: the oldest shot of that player's not yet fired here (from any thread); false when none is waiting
   */
  bool vrNetRemoteShot(const void* shooter, VrVector3& muzzle, VrVector3& way, float& speed, bool& thrown);

  /// 10/11: \p actor is another player's character here (his FNVVR's pose found it): the hands leave it alone (a drag
  /// moved only our copy of him, against the mod's own placing)
  bool vrNetIsPlayerCharacter(uintptr_t actor);

  /**
   * \brief 10/11 (user, co-op: "hitting the NPC", everything the same for both): what our hands did to an NPC, done to
   *        his copy in the other player's game too (a push from his character there, so the NPC goes the same way)
   */
  enum class VrNetNpcAct : uint8_t {
    Push    = 1,   // force: PushActorAway's
    Stagger = 2,   // way, a: the distance (m), at: where it was hit
    Blow    = 3,   // at, way, a: the speed (m/s), b: the mass (kg)
    Kill    = 4,
    Kick    = 5,   // at, way, a: the angle (radians)
    // 10/11: health our VR took from him outside the game's own hits (bleeding, the thrown knife): New Vegas Co-op sends
    // the host only what the game's OnHit saw, so the host's NPC kept it (a: the health); done by the host only
    Damage  = 6,
    // 10/11: an arm broken by our hand (a: 0 the right, 1 the left), he lets the gun fall from the right one
    Cripple = 7,
    // 10/11 (user: "drag a living NPC as the guest"): where our hand took him (at), done by the host (its NPC is the one
    // the mod gives everyone), who holds him still meanwhile
    DragTo  = 8,
  };

  /**
   * \brief 10/11 (user, co-op: "his meshes, if I break, cut a leg, my friend sees it"): a wound our hands made (a cut, a
   *        stab's hole, a punch's bruise, the bleeding of it), made on his copy too, on the same bone at the same place
   *        of it. The bullets' holes need none: the other player's shots hit the same place there.
   * \param kind 1 a wound (a: radius, b: stretch), 2 a bruise (a: radius, b: strength), 3 bleeding
   */
  void vrNetNoteWound(uint32_t kind, uintptr_t actor, uintptr_t bone, const VrVector3& point, const VrVector3& into,
    const VrVector3& along, float a, float b);

  /// 10/11: our hand drags a living NPC to there (each step of it)
  void vrNetNoteNpcDrag(uintptr_t actor, const VrVector3& to);

  void vrNetNoteNpcAct(VrNetNpcAct act, uintptr_t actor, float force,
    const VrVector3& way = VrVector3 { }, const VrVector3& at = VrVector3 { }, float a = 0.0f, float b = 0.0f);

}
