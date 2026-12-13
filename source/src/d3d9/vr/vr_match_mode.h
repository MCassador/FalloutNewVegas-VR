#pragma once

#include <cstdint>
#include <vector>

namespace dxvk {

  constexpr uint32_t VrMatchPlayerLimit = 16;
  constexpr uint32_t VrMatchRoundSeconds = 600;
  constexpr uint32_t VrMatchTeamKillLimit = 100;
  constexpr uint32_t VrMatchFreeForAllKillLimit = 30;
  constexpr uint32_t VrMatchBotIdFirst = 0x80;
  // 15/11 (NVCoop: 8 bots + the casino = 41 FPS in the test): most bots a PvP match fills
  constexpr uint32_t VrMatchBotLimit = 8;

  // 17/11 (PVP-DESIGN.md 11): 5 Elimination (no respawn, best of 5), 6 Horde (co-op waves), 7 Juggernaut (one in the BT)
  enum class VrMatchMode : uint8_t { None, TeamDeathmatch, FreeForAll, KingOfTheHill, CaptureTheFlag, Elimination, Horde, Juggernaut };
  /// 16/11 (King of the Hill, PVP-DESIGN.md 9): the team modes (teams, team spawns, no friendly fire)
  inline bool vrMatchTeamMode(VrMatchMode mode) {
    return mode == VrMatchMode::TeamDeathmatch || mode == VrMatchMode::KingOfTheHill || mode == VrMatchMode::CaptureTheFlag
        || mode == VrMatchMode::Elimination || mode == VrMatchMode::Horde || mode == VrMatchMode::Juggernaut;
  }
  /// 17/11: the modes whose score is not the kills (the host sets it: zone seconds, captures, rounds, waves, Juggernaut points)
  inline bool vrMatchScoreBySetter(VrMatchMode mode) {
    return mode == VrMatchMode::KingOfTheHill || mode == VrMatchMode::CaptureTheFlag || mode == VrMatchMode::Elimination
        || mode == VrMatchMode::Horde || mode == VrMatchMode::Juggernaut;
  }
  /// 17/11: everybody on one side (NCR) but the host's choice (Horde: all; Juggernaut: the Juggernaut alone on the Legion's)
  inline bool vrMatchOneSide(VrMatchMode mode) {
    return mode == VrMatchMode::Horde || mode == VrMatchMode::Juggernaut;
  }
  /// 17/11: Elimination's goal (rounds won, best of 5), Horde's (the wave reached; ends when all are down), Juggernaut's points
  constexpr uint16_t VrMatchEliminationScoreLimit = 3;
  constexpr uint16_t VrMatchHordeScoreLimit = 99;
  constexpr uint16_t VrMatchJuggernautScoreLimit = 30;
  /// 17/11 Juggernaut: the BT's own time after it arrived (s), its call window (s)
  constexpr uint16_t VrMatchJuggernautSeconds = 240;
  constexpr uint16_t VrMatchJuggernautCallWindow = 60;
  /// King of the Hill's goal: seconds of sole control of the zone (NVCoop v21 ReadPvpKoth's score)
  constexpr uint16_t VrMatchKothScoreLimit = 120;
  /// 17/11 Capture the Flag (NVCoop v24): captures to win
  constexpr uint16_t VrMatchCtfScoreLimit = 3;
  // The arena id is match state: every peer receives it from the host before play.
  // 16/11: The Strip's street outside The Tops (worldspace 0x0013B308), NVCoop arena id 2
  enum class VrMatchArena : uint8_t { TheTops, UltraLuxe, Strip };
  // Traveling ("going to the spawns": each player placed at his team's point and confirmed) is appended to keep the
  // wire values of Active and Finished.
  enum class VrMatchPhase : uint8_t { None, Warmup, Active, Finished, Traveling };
  enum class VrMatchClass : uint8_t { Assault, Shotgun, Sniper };
  enum class VrMatchTeam : uint8_t { NCR, Legion, None };

  enum class VrMatchMedal : uint8_t { MostKills, BestStreak, MostHeadshots, FewestDeaths, Mvp, Backstabs, Count };
  constexpr uint32_t VrMatchMedalCount = uint32_t(VrMatchMedal::Count);
  constexpr uint8_t VrMatchNoMedalWinner = 0xFF;
  struct VrMatchMedalWinners {
    uint8_t ids[VrMatchMedalCount] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
  };

  /// 16/11 (PVP-DESIGN.md 8b, NVCoop fnvvr23u): 6 primaries per class + 6 pistols for slot 3; index 0 is the free starter
  /// 17/11 (PVP-DESIGN.md 11.9): 10 primaries per class (the shotguns 6), 6 pistols
  constexpr uint8_t VrMatchWeaponOptions = 10;
  constexpr uint8_t VrMatchPistolOptions = 6;
  /// \p formId: FalloutNV.esm's, or with \p plugin the plugin's own (low 24 bits; its load index found in the game, vrNetCatalogForm)
  struct VrMatchWeaponOption { uint32_t formId = 0; const char* name = ""; uint16_t price = 0; const char* plugin = nullptr; };
  const VrMatchWeaponOption* vrMatchWeaponOption(VrMatchClass playerClass, uint8_t choice);
  const VrMatchWeaponOption* vrMatchPistolOption(uint8_t choice);

  /// 16/11 (arsenal ESPECIAIS, replaces the free 15/25 killstreak rewards): bought from the host with credits once the
  /// player has the match kills; BT: one per team at a time (TDM; FFA one each), 60 s cooldown for the player after it;
  /// Vertibird: THE STRIP only, one in the whole match at a time
  /// 18/11: 3 the power armour (T-45d + helmet put down open in front of him; until his death or the round's end; one per team)
  enum : uint8_t { VrMatchSpecialNone = 0, VrMatchSpecialBt = 1, VrMatchSpecialVertibird = 2, VrMatchSpecialPowerArmor = 3 };
  struct VrMatchSpecialRule { uint16_t price; uint16_t kills; uint16_t seconds; uint16_t cooldown; };
  /// 16/11: after buying, this long to call it (the marker / the flare); its own time starts at its arrival
  constexpr uint16_t VrMatchSpecialCallWindow = 45;
  constexpr VrMatchSpecialRule VrMatchSpecialRules[3] = { { 0, 0, 0, 0 }, { 1000, 10, 90, 60 }, { 1000, 10, 60, 0 } };  // TEMPORARIO 16/11 (gravacao): normal = { 2000, 10, 90, 60 }, { 3000, 20, 60, 0 }
  /// 18/11 the power armour special: price, kills; seconds 0 = until his death or the round's end; no cooldown
  constexpr VrMatchSpecialRule VrMatchSpecialPowerArmorRule = { 1000, 10, 0, 0 };  // TEMPORARIO 18/11 (como o BT temporario): final sugerido = { 2000, 10, 0, 0 }
  /// 18/11: the rule of any special (the power armour's apart from the BT / Vertibird table)
  inline const VrMatchSpecialRule& vrMatchSpecialRule(uint8_t kind) {
    return kind == VrMatchSpecialPowerArmor ? VrMatchSpecialPowerArmorRule : VrMatchSpecialRules[kind <= 2 ? kind : 0];
  }
  /// 18/11: the power armour special's forms (FalloutNV.esm): T-45d body and helmet
  constexpr uint32_t VrMatchPowerArmorBody = 0x00014E13, VrMatchPowerArmorHelmet = 0x00014C08;

  /// 15/11 (PVP-DESIGN.md, "Criar partida"): the host's choices for a PvP match
  struct VrMatchSettings {
    VrMatchMode  mode = VrMatchMode::TeamDeathmatch;
    VrMatchArena arena = VrMatchArena::TheTops;
    bool         botsEnabled = true;
    uint8_t      botCount = 4;           ///< 0..VrMatchBotLimit
    uint8_t      maxPlayers = 8;         ///< humans and bots together, 2..16
    uint16_t     timeLimitSeconds = VrMatchRoundSeconds;
    uint16_t     scoreLimit = VrMatchTeamKillLimit;
    uint8_t      botDifficulty = 1;      ///< 16/11 (API v20): 0 easy, 1 normal, 2 hard; host only, not on the wire
  };

  struct VrMatchPlayer {
    uint8_t id = 0;
    VrMatchClass playerClass = VrMatchClass::Assault;
    VrMatchTeam team = VrMatchTeam::None;
    uint16_t kills = 0;
    uint16_t deaths = 0;
    uint16_t currentStreak = 0;
    uint16_t bestStreak = 0;
    uint16_t headshots = 0;     ///< host-confirmed shots to the head, including nonlethal hits
    uint16_t backstabs = 0;     ///< 17/11 (FVM1 v10): blade kills from behind (medal "PELAS COSTAS")
    uint16_t credits = 0;       ///< match wallet; the host awards and spends it
    uint8_t weaponChoice = 0;   ///< class-specific PvP primary 0..5; zero is the free default
    uint8_t pistolChoice = 0;   ///< slot-3 pistol 0..5; zero is the free 9mm
    uint16_t primaryUnlocks[3] = { };  ///< per class (Assault/Shotgun/Sniper): bit i = primary i bought this match (bit 0 implicit; FVM1 v12: 16 bits)
    uint8_t pistolUnlocks = 0;  ///< bit i = pistol i bought this match (bit 0 implicit)
    /// 17/11 (FVM1 v11, ACESSÓRIOS): the weapons' mods bought this match: per class, bits 3i..3i+2 = mod slots 1-3 of primary i
    uint32_t primaryMods[3] = { };
    uint32_t pistolMods = 0;    ///< bits 3i..3i+2 = mod slots 1-3 of pistol i
    bool bot = false;
    bool connected = false;
    bool ready = false;      ///< pre-match lobby: "PRONTO" (bots always ready)
    bool joining = false;    ///< 15/11: joined a running match, still choosing team/class (no spawn, no PvP)
    uint8_t special = 0;     ///< 16/11 (FVM1 v8): the special in use (VrMatchSpecialBt / VrMatchSpecialVertibird), 0 none
    // the host's own clocks (not on the wire): the special's seconds left, the BT cooldown after it
    float specialLeft = 0.0f;
    float btCooldown = 0.0f;
    bool  specialArrived = false;   ///< 16/11: its time runs from the BT's landing / the Vertibird's arrival
  };

  /// Index 0 of each slot is free; the others once bought in this match (the primaries per class)
  inline bool vrMatchPrimaryOwned(const VrMatchPlayer& player, VrMatchClass playerClass, uint8_t index) {
    return index < VrMatchWeaponOptions && uint8_t(playerClass) < 3
        && (index == 0 || (player.primaryUnlocks[uint8_t(playerClass)] & (1u << index)));
  }
  inline bool vrMatchPistolOwned(const VrMatchPlayer& player, uint8_t index) {
    return index < VrMatchPistolOptions && (index == 0 || (player.pistolUnlocks & (1u << index)));
  }
  /// NVCoop v18 SetPvpPlayerWeapon value: bits 0-7 primary, bits 8-15 pistol
  inline uint32_t vrMatchWeaponCode(const VrMatchPlayer& player) {
    return uint32_t(player.weaponChoice) | (uint32_t(player.pistolChoice) << 8);
  }
  /// 17/11 NVCoop v29 SetPvpPlayerWeaponMods value: the current primary's mods (bits 0-2), the current pistol's (bits 8-10)
  inline uint32_t vrMatchModCode(const VrMatchPlayer& player) {
    uint32_t primary = uint8_t(player.playerClass) < 3 ? (player.primaryMods[uint8_t(player.playerClass)] >> (3u * player.weaponChoice)) & 7u : 0u;
    return primary | (((player.pistolMods >> (3u * player.pistolChoice)) & 7u) << 8);
  }
  /// 17/11: that mod slot (0..2) of the equipped weapon (slot 0 primary, 1 pistol) bought
  inline bool vrMatchModOwned(const VrMatchPlayer& player, uint8_t slot, uint8_t mod) {
    return mod < 3 && ((vrMatchModCode(player) >> (slot ? 8u : 0u)) & (1u << mod)) != 0;
  }

  struct VrMatchSnapshot {
    VrMatchMode mode = VrMatchMode::None;
    VrMatchArena arena = VrMatchArena::TheTops;
    VrMatchPhase phase = VrMatchPhase::None;
    uint32_t revision = 0;
    // 15/11: a new id each configure (new session or rematch): a guest takes the first snapshot of a new round whatever
    // its revision (a new host's revisions start low)
    uint32_t roundId = 0;
    uint32_t secondsLeft = 0;
    uint16_t ncrScore = 0;
    uint16_t legionScore = 0;
    uint16_t timeLimitSeconds = VrMatchRoundSeconds;
    uint16_t scoreLimit = 0;
    uint8_t maxPlayers = VrMatchPlayerLimit;
    uint8_t botCount = 0;
    uint8_t playerCount = 0;
    bool botsEnabled = false;
    VrMatchMedalWinners medals; ///< final, host-computed winners; all 0xFF until the round ends
    VrMatchPlayer players[VrMatchPlayerLimit] = { };
  };

  /// Deterministic medal results for participating players (humans and bots); spectators and empty stats excluded.
  VrMatchMedalWinners vrMatchMedalWinners(const VrMatchSnapshot& snapshot);

  // Versioned wire form. It intentionally serializes fields instead of copying C++ structs,
  // so padding/bool layout cannot change the packet between builds.
  bool vrMatchSerializeSnapshot(const VrMatchSnapshot& snapshot, std::vector<uint8_t>& out);
  bool vrMatchDeserializeSnapshot(const uint8_t* data, uint32_t size, VrMatchSnapshot& out);

  // VR-owned match rules. The caller is responsible for host authority and reliable transport.
  class VrMatchModeState {
  public:
    bool configure(const VrMatchSettings& settings, uint32_t roundId);
    bool addPlayer(uint8_t id, bool bot, VrMatchClass playerClass = VrMatchClass::Assault);
    uint32_t fillBots();
    bool removePlayer(uint8_t id);
    bool hasPlayer(uint8_t id) const { return find(id) != nullptr; }
    bool setClass(uint8_t id, VrMatchClass playerClass);
    /// TDM: refused when it would leave the humans more than one apart; bots are moved to even the sides
    bool setTeam(uint8_t id, VrMatchTeam team);
    bool setReady(uint8_t id, bool ready);
    /// 16/11 (end screen, REVANCHE / VOLTAR A SALA): a human's team and class as in the round before, in the new lobby
    /// (no balance check: the same teams as they were), ready or not
    bool restorePlayer(uint8_t id, VrMatchTeam team, VrMatchClass playerClass, bool ready);
    /// 15/11 (join in progress): a new human while Active: joining, on the side with fewer humans until he picks
    bool addLatePlayer(uint8_t id);
    /// The joiner chose and spawns: playing; one bot of his team (TDM) or any bot (FFA) leaves, its id in \p botRemoved
    /// (0 none)
    bool spawnLatePlayer(uint8_t id, uint8_t& botRemoved);
    /// A human left a running match: a bot on his side (TDM) takes the empty place again, while bots are under the
    /// room's count; its id, 0 none
    uint8_t refillBot(VrMatchTeam team);
    /// Every connected human but \p exceptId ready (the host starts; his own "ready" is the start)
    bool allReady(uint8_t exceptId) const;
    // Warmup -> Traveling when the host starts; Traveling -> Active only after arrival acks
    bool start(bool requesterIsHost);
    /// Traveling -> Warmup (the host cancelled the start); ready marks cleared
    bool cancelStart();
    /// Traveling again (the host retried): a new revision, so every guest confirms again
    bool restartTravel();
    bool activate();
    bool recordKill(uint8_t killer, uint8_t victim, bool headshot = false);
    bool recordDeath(uint8_t victim);
    bool recordHeadshot(uint8_t shooter, uint8_t victim, bool allowFinished = false);
    /// 17/11: a blade kill from behind (the attacker's game asked NVCoop v23 for it), for the medal
    bool recordBackstab(uint8_t attacker, uint8_t victim);
    /// Host-authoritative shop purchase/equip: slot 0 = the class's primary, 1 = the pistol; price from the catalog
    bool buyWeapon(uint8_t playerId, uint8_t slot, uint8_t index);
    /// 17/11 (ACESSÓRIOS): a mod slot (0..2) of the equipped weapon (slot 0 primary, 1 pistol) bought at \p price (the host reads it
    /// from the weapon's form: vrNetWeaponModPrice)
    bool buyMod(uint8_t playerId, uint8_t slot, uint8_t mod, uint16_t price);
    /// 16/11: host-authoritative special (ESPECIAIS); nullptr bought, else the refusal's reason (for the log)
    const char* buySpecial(uint8_t playerId, uint8_t kind);
    /// The BT cooldown the host keeps for that player (s), 0 none
    float specialCooldown(uint8_t playerId) const;
    /// 16/11: the buyer's game says his BT landed / his Vertibird came: its own time starts now (host)
    bool specialArrive(uint8_t playerId, uint8_t kind);
    /// 16/11 King of the Hill (host): the teams' zone seconds from NVCoop (ReadPvpKoth); the goal ends the round
    /// (17/11: every mode of vrMatchScoreBySetter: captures, Elimination rounds, Horde waves)
    bool setKothScore(uint16_t ncr, uint16_t legion);
    /// 17/11 (host) Juggernaut: a player's side set by the host (the Juggernaut Legion, the hunters NCR), any phase
    bool forceTeam(uint8_t id, VrMatchTeam team);
    /// 17/11 (host) Horde: kills of the horde's creatures (NVCoop's killsBy) and the credits for them / for a wave lived
    bool addHordeKills(uint8_t id, uint16_t kills, uint16_t creditsEach);
    bool addCredits(uint8_t id, uint16_t credits);
    /// 17/11 (host) Juggernaut: the BT given (no price, kills or cooldown); its time from its arrival VrMatchJuggernautSeconds
    bool grantSpecial(uint8_t id, uint8_t kind);
    /// 17/11 (host): the round over now (Horde: all down; Juggernaut: the points' goal)
    void finishNow() { finish(); }
    void tick(float seconds);
    void finish();
    void reset();
    bool applySnapshot(const VrMatchSnapshot& snapshot);

    const VrMatchSnapshot& snapshot() const { return m_state; }
    uint16_t scoreToWin() const;

  private:
    VrMatchPlayer* find(uint8_t id);
    const VrMatchPlayer* find(uint8_t id) const;
    VrMatchTeam balancedTeam() const;
    void rebalanceBots();
    void changed();
    /// The special over (time, death, left): its BT cooldown begun; true when there was one
    bool stopSpecial(VrMatchPlayer& player);
    void tickSpecials(float seconds);

    VrMatchSnapshot m_state;
    float m_secondsAccum = 0.0f;
  };

}
