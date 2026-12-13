#include "vr_match_mode.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dxvk {

  namespace {

    // 16/11: PVP-DESIGN.md 8b (NVCoop fnvvr23u) exactly; FalloutNV.esm weapons, index = the v18 SetPvpPlayerWeapon byte
    constexpr VrMatchWeaponOption MatchWeapons[3][VrMatchWeaponOptions] = {
      // 17/11 (PVP-DESIGN.md 11.9; ids read from the user's .esm files): 6-9 added; a DLC's by its plugin's own id
      {{0x0008F21E, "Assault Carbine", 0}, {0x000E9C3B, "Service Rifle", 500}, {0x00106FEA, "Marksman Carbine", 1000},
       {0x000906DF, "Light Machine Gun", 1500}, {0x00004336, "Laser Rifle", 2000}, {0x00004344, "Plasma Rifle", 2500},
       {0x000CD539, "Trail Carbine", 800}, {0x00106FEB, "All-American", 1600},
       {0x0000DD79, "Survivalist's Rifle", 1700, "HonestHearts.esm"}, {0x00000806, "Bozar", 1900, "GunRunnersArsenal.esm"}},
      {{0x0008ED0B, "Hunting Shotgun", 0}, {0x0008ED0A, "Riot Shotgun", 500}, {0x000E393B, "Single Shotgun", 1000},
       {0x000CD53A, "Caravan Shotgun", 1500}, {0x0000434C, "Sawed-Off Shotgun", 2000}, {0x0008ED0C, "Lever-Action Shotgun", 2500}},
      // the Anti-Materiel Rifle 2500 -> 2000 (user: near the BT's price, never above its normal 2000)
      {{0x00004353, "Sniper Rifle", 0}, {0x0007EA24, "Varmint Rifle", 500}, {0x00004333, "Hunting Rifle", 1000},
       {0x0008F21A, "Cowboy Repeater", 1500}, {0x00121148, "Brush Gun", 1800}, {0x0008F21C, "Anti-Materiel Rifle", 2000},
       {0x000E5B17, "Ratslayer", 1300}, {0x0000080C, "Paciencia", 1500, "GunRunnersArsenal.esm"},
       {0x001429E1, "Gobi Campaign Scout Rifle", 1700}, {0x000112BA, "Christine's COS Silencer Rifle", 1900, "OldWorldBlues.esm"}},
    };
    constexpr VrMatchWeaponOption MatchPistols[VrMatchPistolOptions] = {
      {0x000E3778, "9mm Pistol", 0}, {0x0000434F, "10mm Pistol", 300}, {0x0008F216, ".357 Magnum Revolver", 600},
      {0x00004335, "Laser Pistol", 900}, {0x0008F215, ".44 Magnum Revolver", 1200}, {0x0008F214, "Hunting Revolver", 1500},
    };

    constexpr uint8_t MatchMagic[4] = { 'F', 'V', 'M', '1' };
    // v2 added the arena id; v3 Traveling; v4 round/settings/ready; v5 credits and active class weapon; v6 per-class unlocks;
    // v7 the 6-per-class catalog: primary + pistol choice, a 6-bit unlock mask per class and one for the pistols;
    // v8 the special in use (ESPECIAIS: BT / Vertibird); v9 host streak/headshot statistics and final medal winners.
    // Older builds drop newer snapshots instead of misreading the player rows.
    constexpr uint8_t MatchWireVersion = 12;   // 17/11 v10: the backstabs and their medal; v11: the weapons' mods (+16 bytes a row); v12: 10 primaries (16-bit unlocks)
    constexpr uint8_t MatchSnapshotKind = 1;
    constexpr uint32_t MatchHeaderSize = 36 + VrMatchMedalCount;
    constexpr uint32_t MatchPlayerSize = 27 + 16 + 3;
    constexpr uint32_t MatchWireSize = MatchHeaderSize + VrMatchPlayerLimit * MatchPlayerSize;
    constexpr uint8_t PlayerReady = 1;
    constexpr uint8_t PlayerJoining = 2;   // 15/11 join in progress (v4's flags byte, bit 1)

    void write16(std::vector<uint8_t>& out, uint16_t value) {
      out.push_back(uint8_t(value));
      out.push_back(uint8_t(value >> 8));
    }

    void write32(std::vector<uint8_t>& out, uint32_t value) {
      out.push_back(uint8_t(value));
      out.push_back(uint8_t(value >> 8));
      out.push_back(uint8_t(value >> 16));
      out.push_back(uint8_t(value >> 24));
    }

    uint16_t read16(const uint8_t*& data) {
      uint16_t value = uint16_t(data[0]) | uint16_t(uint16_t(data[1]) << 8);
      data += 2;
      return value;
    }

    uint32_t read32(const uint8_t*& data) {
      uint32_t value = uint32_t(data[0]) | (uint32_t(data[1]) << 8)
        | (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
      data += 4;
      return value;
    }

    bool valid(const VrMatchSnapshot& state) {
      if (state.mode > VrMatchMode::Juggernaut || state.arena > VrMatchArena::Strip
          || state.phase > VrMatchPhase::Traveling
          || state.playerCount > VrMatchPlayerLimit
          || state.botCount > VrMatchBotLimit
          || state.maxPlayers > VrMatchPlayerLimit)
        return false;

      if ((state.mode == VrMatchMode::None) != (state.phase == VrMatchPhase::None))
        return false;

      for (uint32_t i = 0; i < state.playerCount; ++i) {
        const VrMatchPlayer& player = state.players[i];
        if (player.playerClass > VrMatchClass::Sniper || player.team > VrMatchTeam::None)
          return false;
        if (player.currentStreak > player.bestStreak || player.bestStreak > player.kills)
          return false;
        if (player.weaponChoice >= VrMatchWeaponOptions || player.pistolChoice >= VrMatchPistolOptions || player.credits > 10000
            || (player.pistolUnlocks & ~0x3Fu) || (player.primaryUnlocks[0] & ~0x3FFu) || (player.primaryUnlocks[1] & ~0x3FFu)
            || (player.primaryUnlocks[2] & ~0x3FFu))
          return false;
        if (!vrMatchPrimaryOwned(player, player.playerClass, player.weaponChoice) || !vrMatchPistolOwned(player, player.pistolChoice))
          return false;
        if (player.special > VrMatchSpecialPowerArmor || (player.special && player.bot))
          return false;
        if (((player.primaryMods[0] | player.primaryMods[1] | player.primaryMods[2]) & ~0x3FFFFFFFu) || (player.pistolMods & ~0x3FFFFu))
          return false;
        // Humans are NVCoop player ids 0..15; bots the reserved 0x80.. range
        if (player.bot ? (player.id < VrMatchBotIdFirst || player.id >= VrMatchBotIdFirst + 0x20) : player.id >= VrMatchPlayerLimit)
          return false;
        for (uint32_t j = 0; j < i; ++j)
          if (state.players[j].id == player.id)
            return false;
        // In FFA the team is only the player's NCR/Legion appearance choice ("VISUAL"), never a damage team.
        if (state.mode != VrMatchMode::None && player.team == VrMatchTeam::None)
          return false;
      }
      const VrMatchMedalWinners expected = state.phase == VrMatchPhase::Finished
        ? vrMatchMedalWinners(state) : VrMatchMedalWinners{ };
      for (uint32_t i = 0; i < VrMatchMedalCount; ++i)
        if (state.medals.ids[i] != expected.ids[i])
          return false;
      return true;
    }

    uint16_t defaultScore(VrMatchMode mode) {
      return mode == VrMatchMode::TeamDeathmatch ? VrMatchTeamKillLimit
           : mode == VrMatchMode::FreeForAll ? VrMatchFreeForAllKillLimit : mode == VrMatchMode::KingOfTheHill ? VrMatchKothScoreLimit : mode == VrMatchMode::CaptureTheFlag ? VrMatchCtfScoreLimit
           : mode == VrMatchMode::Elimination ? VrMatchEliminationScoreLimit : mode == VrMatchMode::Horde ? VrMatchHordeScoreLimit
           : mode == VrMatchMode::Juggernaut ? VrMatchJuggernautScoreLimit : 0;
    }

  }

  VrMatchMedalWinners vrMatchMedalWinners(const VrMatchSnapshot& snapshot) {
    VrMatchMedalWinners winners;
    const VrMatchPlayer* best[VrMatchMedalCount] = { };
    for (uint32_t i = 0; i < snapshot.playerCount && i < VrMatchPlayerLimit; ++i) {
      const VrMatchPlayer& player = snapshot.players[i];
      // A player who left after participating remains eligible; a waiting late joiner does not.
      if (player.joining)
        continue;
      auto award = [&] (VrMatchMedal medal, uint16_t value, bool ascending = false) {
        uint32_t category = uint32_t(medal);
        const VrMatchPlayer* previous = best[category];
        uint16_t previousValue = !previous ? 0 : medal == VrMatchMedal::MostKills ? previous->kills
          : medal == VrMatchMedal::BestStreak ? previous->bestStreak
          : medal == VrMatchMedal::MostHeadshots ? previous->headshots
          : medal == VrMatchMedal::Backstabs ? previous->backstabs : previous->deaths;
        if (!previous || (ascending ? value < previousValue : value > previousValue)
            || (value == previousValue && player.id < previous->id))
          best[category] = &player;
      };
      if (player.kills)
        award(VrMatchMedal::MostKills, player.kills);
      if (player.bestStreak)
        award(VrMatchMedal::BestStreak, player.bestStreak);
      if (player.headshots)
        award(VrMatchMedal::MostHeadshots, player.headshots);
      if (player.backstabs)
        award(VrMatchMedal::Backstabs, player.backstabs);
      if (player.kills || player.deaths)
        award(VrMatchMedal::FewestDeaths, player.deaths, true);
      const uint32_t mvpCategory = uint32_t(VrMatchMedal::Mvp);
      const VrMatchPlayer* mvp = best[mvpCategory];
      if (player.kills && (!mvp || player.kills > mvp->kills
          || (player.kills == mvp->kills && (player.deaths < mvp->deaths
          || (player.deaths == mvp->deaths && (player.bestStreak > mvp->bestStreak
          || (player.bestStreak == mvp->bestStreak && player.id < mvp->id)))))))
        best[mvpCategory] = &player;
    }
    for (uint32_t i = 0; i < VrMatchMedalCount; ++i)
      if (best[i])
        winners.ids[i] = best[i]->id;
    return winners;
  }

  const VrMatchWeaponOption* vrMatchWeaponOption(VrMatchClass playerClass, uint8_t choice) {
    if (playerClass > VrMatchClass::Sniper || choice >= VrMatchWeaponOptions)
      return nullptr;
    const VrMatchWeaponOption& option = MatchWeapons[uint8_t(playerClass)][choice];
    return option.formId ? &option : nullptr;
  }

  const VrMatchWeaponOption* vrMatchPistolOption(uint8_t choice) {
    return choice < VrMatchPistolOptions ? &MatchPistols[choice] : nullptr;
  }

  bool vrMatchSerializeSnapshot(const VrMatchSnapshot& state, std::vector<uint8_t>& out) {
    if (!valid(state))
      return false;

    out.clear();
    out.reserve(MatchWireSize);
    out.insert(out.end(), MatchMagic, MatchMagic + sizeof(MatchMagic));
    out.push_back(MatchWireVersion);
    out.push_back(MatchSnapshotKind);
    out.push_back(uint8_t(state.arena));
    out.push_back(0);
    write32(out, state.revision);
    out.push_back(uint8_t(state.mode));
    out.push_back(uint8_t(state.phase));
    out.push_back(state.botsEnabled ? 1 : 0);
    out.push_back(state.playerCount);
    write32(out, state.secondsLeft);
    write16(out, state.ncrScore);
    write16(out, state.legionScore);
    write32(out, state.roundId);
    write16(out, state.timeLimitSeconds);
    write16(out, state.scoreLimit);
    out.push_back(state.maxPlayers);
    out.push_back(state.botCount);
    write16(out, 0);
    for (uint32_t i = 0; i < VrMatchMedalCount; ++i)
      out.push_back(state.medals.ids[i]);

    for (uint32_t i = 0; i < VrMatchPlayerLimit; ++i) {
      const VrMatchPlayer& player = state.players[i];
      out.push_back(player.id);
      out.push_back(uint8_t(player.playerClass));
      out.push_back(uint8_t(player.team));
      out.push_back(player.bot ? 1 : 0);
      out.push_back(player.connected ? 1 : 0);
      out.push_back(uint8_t((player.ready ? PlayerReady : 0) | (player.joining ? PlayerJoining : 0)));
      write16(out, player.kills);
      write16(out, player.deaths);
      write16(out, player.currentStreak);
      write16(out, player.bestStreak);
      write16(out, player.headshots);
      write16(out, player.backstabs);
      write16(out, player.credits);
      out.push_back(player.weaponChoice);
      out.push_back(player.pistolChoice);
      write16(out, player.primaryUnlocks[0]);
      write16(out, player.primaryUnlocks[1]);
      write16(out, player.primaryUnlocks[2]);
      out.push_back(player.pistolUnlocks);
      out.push_back(player.special);
      write32(out, player.primaryMods[0]);
      write32(out, player.primaryMods[1]);
      write32(out, player.primaryMods[2]);
      write32(out, player.pistolMods);
    }

    return out.size() == MatchWireSize;
  }

  bool vrMatchDeserializeSnapshot(const uint8_t* data, uint32_t size, VrMatchSnapshot& out) {
    if (!data || size != MatchWireSize || std::memcmp(data, MatchMagic, sizeof(MatchMagic))
        || data[4] != MatchWireVersion || data[5] != MatchSnapshotKind || data[7])
      return false;

    const uint8_t* cursor = data + 8;
    VrMatchSnapshot state;
    state.arena = VrMatchArena(data[6]);
    state.revision = read32(cursor);
    state.mode = VrMatchMode(*cursor++);
    state.phase = VrMatchPhase(*cursor++);
    uint8_t bots = *cursor++;
    state.playerCount = *cursor++;
    state.secondsLeft = read32(cursor);
    state.ncrScore = read16(cursor);
    state.legionScore = read16(cursor);
    state.roundId = read32(cursor);
    state.timeLimitSeconds = read16(cursor);
    state.scoreLimit = read16(cursor);
    state.maxPlayers = *cursor++;
    state.botCount = *cursor++;
    if (bots > 1 || read16(cursor))
      return false;
    state.botsEnabled = bots != 0;
    for (uint32_t i = 0; i < VrMatchMedalCount; ++i)
      state.medals.ids[i] = *cursor++;

    for (uint32_t i = 0; i < VrMatchPlayerLimit; ++i) {
      VrMatchPlayer& player = state.players[i];
      player.id = *cursor++;
      player.playerClass = VrMatchClass(*cursor++);
      player.team = VrMatchTeam(*cursor++);
      uint8_t bot = *cursor++, connected = *cursor++, flags = *cursor++;
      player.kills = read16(cursor);
      player.deaths = read16(cursor);
      player.currentStreak = read16(cursor);
      player.bestStreak = read16(cursor);
      player.headshots = read16(cursor);
      player.backstabs = read16(cursor);
      player.credits = read16(cursor);
      player.weaponChoice = *cursor++;
      player.pistolChoice = *cursor++;
      player.primaryUnlocks[0] = read16(cursor);
      player.primaryUnlocks[1] = read16(cursor);
      player.primaryUnlocks[2] = read16(cursor);
      player.pistolUnlocks = *cursor++;
      player.special = *cursor++;
      player.primaryMods[0] = read32(cursor);
      player.primaryMods[1] = read32(cursor);
      player.primaryMods[2] = read32(cursor);
      player.pistolMods = read32(cursor);
      if (bot > 1 || connected > 1 || (flags & ~(PlayerReady | PlayerJoining)))
        return false;
      player.bot = bot != 0;
      player.connected = connected != 0;
      player.ready = (flags & PlayerReady) != 0;
      player.joining = (flags & PlayerJoining) != 0;
    }

    if (!valid(state))
      return false;

    out = state;
    return true;
  }

  bool VrMatchModeState::configure(const VrMatchSettings& settings, uint32_t roundId) {
    if (settings.mode == VrMatchMode::None || settings.mode > VrMatchMode::Juggernaut
        || settings.arena > VrMatchArena::Strip)
      return false;

    reset();
    m_state.mode = settings.mode;
    m_state.arena = settings.arena;
    m_state.phase = VrMatchPhase::Warmup;
    m_state.roundId = roundId;
    m_state.botsEnabled = settings.botsEnabled && settings.botCount;
    m_state.botCount = uint8_t(std::min<uint32_t>(settings.botCount, VrMatchBotLimit));
    m_state.maxPlayers = uint8_t(std::clamp<uint32_t>(settings.maxPlayers, 2, VrMatchPlayerLimit));
    m_state.timeLimitSeconds = uint16_t(std::clamp<uint32_t>(settings.timeLimitSeconds, 60, 3600));
    m_state.scoreLimit = settings.scoreLimit ? settings.scoreLimit : defaultScore(settings.mode);
    // 17/11 Horde: no clock (it ends when every human is down)
    if (settings.mode == VrMatchMode::Horde) {
      m_state.timeLimitSeconds = 3600;
      m_state.scoreLimit = VrMatchHordeScoreLimit;
    }
    changed();
    return true;
  }

  bool VrMatchModeState::addPlayer(uint8_t id, bool bot, VrMatchClass playerClass) {
    if ((m_state.phase != VrMatchPhase::Warmup && m_state.phase != VrMatchPhase::Traveling
        && m_state.phase != VrMatchPhase::Active) || playerClass > VrMatchClass::Sniper)
      return false;

    if (VrMatchPlayer* existing = find(id)) {
      if (existing->connected || existing->bot != bot)
        return false;
      // A returning human keeps class, team and score. New arrivals in Active are still rejected by the roster owner.
      existing->connected = true;
      existing->ready = false;
      // 16/11 (review S6): back in a running match: chooses and spawns as a late joiner (a bot of his side leaves then;
      // no damage meanwhile)
      if (m_state.phase == VrMatchPhase::Active && !existing->bot)
        existing->joining = true;
      changed();
      return true;
    }
    if (m_state.phase != VrMatchPhase::Warmup && m_state.phase != VrMatchPhase::Traveling)
      return false;

    if (!bot) {
      uint32_t humans = 0;
      for (uint32_t i = 0; i < m_state.playerCount; ++i)
        humans += !m_state.players[i].bot;
      if (humans >= m_state.maxPlayers)
        return false;
      // A full roster gives a bot's place to the human
      if (m_state.playerCount >= VrMatchPlayerLimit) {
        for (uint32_t i = m_state.playerCount; i-- > 0; ) {
          if (m_state.players[i].bot) {
            for (uint32_t n = i + 1; n < m_state.playerCount; ++n)
              m_state.players[n - 1] = m_state.players[n];
            m_state.players[--m_state.playerCount] = VrMatchPlayer{ };
            break;
          }
        }
      }
    }
    if (m_state.playerCount >= VrMatchPlayerLimit)
      return false;

    VrMatchPlayer player;
    player.id = id;
    player.playerClass = playerClass;
    player.team = vrMatchOneSide(m_state.mode) ? VrMatchTeam::NCR : vrMatchTeamMode(m_state.mode) ? balancedTeam() : VrMatchTeam::NCR;
    player.bot = bot;
    player.connected = true;
    player.ready = bot;
    m_state.players[m_state.playerCount++] = player;
    rebalanceBots();
    changed();
    return true;
  }

  uint32_t VrMatchModeState::fillBots() {
    if (m_state.phase != VrMatchPhase::Warmup)
      return 0;

    uint32_t humans = 0, bots = 0;
    for (uint32_t i = 0; i < m_state.playerCount; ++i)
      (m_state.players[i].bot ? bots : humans)++;

    uint32_t wanted = m_state.botsEnabled ? std::min<uint32_t>(m_state.botCount, VrMatchBotLimit) : 0;
    wanted = std::min<uint32_t>(wanted, humans < VrMatchPlayerLimit ? VrMatchPlayerLimit - humans : 0);
    uint32_t changes = 0;

    // Too many (humans joined, or bots switched off): the last bots leave
    while (bots > wanted) {
      for (uint32_t i = m_state.playerCount; i-- > 0; ) {
        if (m_state.players[i].bot) {
          for (uint32_t n = i + 1; n < m_state.playerCount; ++n)
            m_state.players[n - 1] = m_state.players[n];
          m_state.players[--m_state.playerCount] = VrMatchPlayer{ };
          break;
        }
      }
      --bots;
      ++changes;
    }

    // Too few: the free ids of the reserved range, so they never collide with NVCoop's player ids
    for (uint32_t i = 0; bots < wanted && i < 0x20; ++i) {
      uint8_t id = uint8_t(VrMatchBotIdFirst + i);
      if (find(id))
        continue;
      if (addPlayer(id, true, VrMatchClass((m_state.playerCount + i) % 3))) {
        ++bots;
        ++changes;
      }
    }

    if (changes) {
      rebalanceBots();
      changed();
    }
    return changes;
  }

  bool VrMatchModeState::removePlayer(uint8_t id) {
    if (m_state.phase == VrMatchPhase::None || m_state.phase == VrMatchPhase::Finished)
      return false;

    VrMatchPlayer* player = find(id);
    if (!player || !player->connected)
      return false;

    if (m_state.phase == VrMatchPhase::Warmup || (m_state.phase == VrMatchPhase::Traveling && player->bot)) {
      uint32_t index = uint32_t(player - m_state.players);
      for (uint32_t i = index + 1; i < m_state.playerCount; ++i)
        m_state.players[i - 1] = m_state.players[i];
      m_state.players[--m_state.playerCount] = VrMatchPlayer{ };
      rebalanceBots();
      changed();
      return true;
    }

    player->connected = false;
    player->ready = false;
    stopSpecial(*player);
    changed();
    return true;
  }

  bool VrMatchModeState::setClass(uint8_t id, VrMatchClass playerClass) {
    VrMatchPlayer* player = find(id);
    // 16/11 (MODWVR's death screen): in a running match a human changes class for his next respawn
    bool live = m_state.phase == VrMatchPhase::Active && player && !player->bot;
    if (!player || !player->connected || (m_state.phase != VrMatchPhase::Warmup && !live) || playerClass > VrMatchClass::Sniper)
      return false;

    if (player->playerClass == playerClass)
      return true;

    player->playerClass = playerClass;
    player->weaponChoice = 0;
    if (m_state.phase == VrMatchPhase::Warmup)
      player->ready = player->bot;
    changed();
    return true;
  }

  bool VrMatchModeState::setTeam(uint8_t id, VrMatchTeam team) {
    VrMatchPlayer* player = find(id);
    bool joiner = m_state.phase == VrMatchPhase::Active && player && player->joining;
    // 16/11: FFA's team is only the look (LOOK: NCR/LEGION), changed any time in a running match
    bool look = m_state.phase == VrMatchPhase::Active && player && !player->bot && m_state.mode == VrMatchMode::FreeForAll;
    if (!player || !player->connected || (m_state.phase != VrMatchPhase::Warmup && !joiner && !look) || team > VrMatchTeam::Legion)
      return false;

    if (player->team == team)
      return true;
    // 17/11 Horde / Juggernaut: one side for all (the Juggernaut's set by the host, forceTeam)
    if (vrMatchOneSide(m_state.mode) && team != VrMatchTeam::NCR)
      return false;

    // A joiner may take either side (even against the host); the lobby keeps the humans within one
    if (vrMatchTeamMode(m_state.mode) && !player->bot && !joiner) {
      int32_t ncr = 0, legion = 0;
      for (uint32_t i = 0; i < m_state.playerCount; ++i) {
        const VrMatchPlayer& other = m_state.players[i];
        if (other.bot || !other.connected)
          continue;
        ncr += other.team == VrMatchTeam::NCR;
        legion += other.team == VrMatchTeam::Legion;
      }
      int32_t before = std::abs(ncr - legion);
      int32_t after = team == VrMatchTeam::NCR ? std::abs((ncr + 1) - (legion - 1)) : std::abs((ncr - 1) - (legion + 1));
      if (after > 1 && after >= before)
        return false;
    }

    player->team = team;
    player->ready = player->bot;
    rebalanceBots();
    changed();
    return true;
  }

  bool VrMatchModeState::setReady(uint8_t id, bool ready) {
    VrMatchPlayer* player = find(id);
    if (!player || player->bot || !player->connected || m_state.phase != VrMatchPhase::Warmup)
      return false;

    if (player->ready != ready) {
      player->ready = ready;
      changed();
    }
    return true;
  }

  bool VrMatchModeState::addLatePlayer(uint8_t id) {
    if (m_state.phase != VrMatchPhase::Active || id >= VrMatchPlayerLimit || find(id))
      return false;

    uint32_t humans = 0, ncr = 0, legion = 0;
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      const VrMatchPlayer& player = m_state.players[i];
      if (player.bot || !player.connected)
        continue;
      ++humans;
      ncr += player.team == VrMatchTeam::NCR;
      legion += player.team == VrMatchTeam::Legion;
    }
    if (humans >= m_state.maxPlayers)
      return false;

    // A full roster: the last bot's row goes (its actor goes with the next bot roster)
    if (m_state.playerCount >= VrMatchPlayerLimit) {
      for (uint32_t i = m_state.playerCount; i-- > 0; ) {
        if (m_state.players[i].bot) {
          for (uint32_t n = i + 1; n < m_state.playerCount; ++n)
            m_state.players[n - 1] = m_state.players[n];
          m_state.players[--m_state.playerCount] = VrMatchPlayer{ };
          break;
        }
      }
      if (m_state.playerCount >= VrMatchPlayerLimit)
        return false;
    }

    VrMatchPlayer player;
    player.id = id;
    player.team = vrMatchTeamMode(m_state.mode) && legion < ncr ? VrMatchTeam::Legion : VrMatchTeam::NCR;
    player.connected = true;
    player.joining = true;
    m_state.players[m_state.playerCount++] = player;
    changed();
    return true;
  }

  bool VrMatchModeState::spawnLatePlayer(uint8_t id, uint8_t& botRemoved) {
    botRemoved = 0;
    VrMatchPlayer* player = find(id);
    if (m_state.phase != VrMatchPhase::Active || !player || player->bot || !player->connected || !player->joining)
      return false;

    player->joining = false;
    player->ready = true;
    VrMatchTeam team = player->team;
    bool tdm = vrMatchTeamMode(m_state.mode);

    // Bots fill only the empty places: one of his side (any in FFA) leaves
    for (uint32_t i = m_state.playerCount; i-- > 0; ) {
      const VrMatchPlayer& bot = m_state.players[i];
      if (!bot.bot || !bot.connected || (tdm && bot.team != team))
        continue;
      botRemoved = bot.id;
      for (uint32_t n = i + 1; n < m_state.playerCount; ++n)
        m_state.players[n - 1] = m_state.players[n];
      m_state.players[--m_state.playerCount] = VrMatchPlayer{ };
      break;
    }

    changed();
    return true;
  }

  uint8_t VrMatchModeState::refillBot(VrMatchTeam team) {
    if (m_state.phase != VrMatchPhase::Active || !m_state.botsEnabled || m_state.playerCount >= VrMatchPlayerLimit)
      return 0;

    uint32_t humans = 0, bots = 0;
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      const VrMatchPlayer& player = m_state.players[i];
      if (!player.connected)
        continue;
      (player.bot ? bots : humans)++;
    }

    uint32_t wanted = std::min<uint32_t>(std::min<uint32_t>(m_state.botCount, VrMatchBotLimit),
      humans < VrMatchPlayerLimit ? VrMatchPlayerLimit - humans : 0);
    if (bots >= wanted)
      return 0;

    for (uint32_t i = 0; i < 0x20; ++i) {
      uint8_t id = uint8_t(VrMatchBotIdFirst + i);
      if (find(id))
        continue;
      VrMatchPlayer bot;
      bot.id = id;
      bot.playerClass = VrMatchClass((m_state.playerCount + i) % 3);
      bot.team = vrMatchTeamMode(m_state.mode) ? (team == VrMatchTeam::Legion ? VrMatchTeam::Legion : VrMatchTeam::NCR)
                                                             : VrMatchTeam::NCR;
      bot.bot = true;
      bot.connected = true;
      bot.ready = true;
      m_state.players[m_state.playerCount++] = bot;
      changed();
      return id;
    }
    return 0;
  }

  bool VrMatchModeState::restorePlayer(uint8_t id, VrMatchTeam team, VrMatchClass playerClass, bool ready) {
    VrMatchPlayer* player = find(id);
    if (!player || player->bot || m_state.phase != VrMatchPhase::Warmup || team > VrMatchTeam::Legion
        || playerClass > VrMatchClass::Sniper)
      return false;

    player->team = team;
    player->playerClass = playerClass;
    player->ready = ready;
    rebalanceBots();
    changed();
    return true;
  }

  bool VrMatchModeState::allReady(uint8_t exceptId) const {
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      const VrMatchPlayer& player = m_state.players[i];
      if (!player.bot && player.connected && player.id != exceptId && !player.ready)
        return false;
    }
    return true;
  }

  bool VrMatchModeState::start(bool requesterIsHost) {
    if (!requesterIsHost || m_state.phase != VrMatchPhase::Warmup || !m_state.playerCount)
      return false;

    m_state.phase = VrMatchPhase::Traveling;
    m_state.secondsLeft = 0;
    m_secondsAccum = 0.0f;
    changed();
    return true;
  }

  bool VrMatchModeState::cancelStart() {
    if (m_state.phase != VrMatchPhase::Traveling)
      return false;

    m_state.phase = VrMatchPhase::Warmup;
    for (uint32_t i = 0; i < m_state.playerCount; ++i)
      m_state.players[i].ready = m_state.players[i].bot;
    changed();
    return true;
  }

  bool VrMatchModeState::restartTravel() {
    if (m_state.phase != VrMatchPhase::Traveling)
      return false;

    changed();
    return true;
  }

  bool VrMatchModeState::activate() {
    if (m_state.phase != VrMatchPhase::Traveling)
      return false;

    m_state.phase = VrMatchPhase::Active;
    m_state.secondsLeft = m_state.timeLimitSeconds ? m_state.timeLimitSeconds : VrMatchRoundSeconds;
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      m_state.players[i].special = VrMatchSpecialNone;
      m_state.players[i].specialLeft = m_state.players[i].btCooldown = 0.0f;
    }
    m_secondsAccum = 0.0f;
    changed();
    return true;
  }

  bool VrMatchModeState::recordKill(uint8_t killerId, uint8_t victimId, bool headshot) {
    if (m_state.phase != VrMatchPhase::Active || killerId == victimId)
      return false;

    VrMatchPlayer* killer = find(killerId);
    VrMatchPlayer* victim = find(victimId);
    if (!killer || !victim || !killer->connected || !victim->connected || killer->joining || victim->joining)
      return false;

    if (vrMatchTeamMode(m_state.mode) && killer->team == victim->team)
      return false;

    if (killer->kills < UINT16_MAX)
      ++killer->kills;
    if (killer->currentStreak < UINT16_MAX)
      ++killer->currentStreak;
    killer->bestStreak = std::max(killer->bestStreak, killer->currentStreak);
    if (headshot && killer->headshots < UINT16_MAX)
      ++killer->headshots;
    killer->credits = uint16_t((std::min)(uint32_t(killer->credits) + 100u, 10000u));
    if (victim->deaths < UINT16_MAX)
      ++victim->deaths;
    victim->currentStreak = 0;
    stopSpecial(*victim);

    // King of the Hill: the team score is the zone's (setKothScore), kills only credits (17/11: and the other set scores)
    if (vrMatchScoreBySetter(m_state.mode)) {
    } else if (vrMatchTeamMode(m_state.mode)) {
      uint16_t& score = killer->team == VrMatchTeam::NCR ? m_state.ncrScore : m_state.legionScore;
      if (score < UINT16_MAX)
        ++score;
      if (score >= scoreToWin())
        m_state.phase = VrMatchPhase::Finished;
    } else if (killer->kills >= scoreToWin()) {
      m_state.phase = VrMatchPhase::Finished;
    }

    changed();
    return true;
  }

  bool VrMatchModeState::buyWeapon(uint8_t playerId, uint8_t slot, uint8_t index) {
    if (m_state.phase != VrMatchPhase::Active || slot > 1 || index >= (slot ? VrMatchPistolOptions : VrMatchWeaponOptions))
      return false;
    VrMatchPlayer* player = find(playerId);
    if (!player || player->bot || !player->connected || player->joining || player->playerClass > VrMatchClass::Sniper)
      return false;
    // The price is the catalog's (host side), never the requester's
    const VrMatchWeaponOption* option = slot ? vrMatchPistolOption(index) : vrMatchWeaponOption(player->playerClass, index);
    if (!option)
      return false;
    uint8_t& choice = slot ? player->pistolChoice : player->weaponChoice;
    uint32_t unlocks = slot ? player->pistolUnlocks : player->primaryUnlocks[uint8_t(player->playerClass)];
    if (choice == index)
      return false;
    bool owned = index == 0 || (unlocks & (1u << index));
    if (!owned) {
      if (player->credits < option->price)
        return false;
      player->credits = uint16_t(player->credits - option->price);
      if (slot)
        player->pistolUnlocks = uint8_t(player->pistolUnlocks | (1u << index));
      else
        player->primaryUnlocks[uint8_t(player->playerClass)] = uint16_t(unlocks | (1u << index));
    }
    choice = index;
    changed();
    return true;
  }

  bool VrMatchModeState::recordDeath(uint8_t victimId) {
    if (m_state.phase != VrMatchPhase::Active)
      return false;

    VrMatchPlayer* victim = find(victimId);
    if (!victim || !victim->connected || victim->joining)
      return false;

    if (victim->deaths < UINT16_MAX)
      ++victim->deaths;
    victim->currentStreak = 0;
    stopSpecial(*victim);
    changed();
    return true;
  }

  bool VrMatchModeState::recordHeadshot(uint8_t shooterId, uint8_t victimId, bool allowFinished) {
    if ((m_state.phase != VrMatchPhase::Active && !(allowFinished && m_state.phase == VrMatchPhase::Finished))
        || shooterId == victimId)
      return false;
    VrMatchPlayer* shooter = find(shooterId);
    const VrMatchPlayer* victim = find(victimId);
    if (!shooter || !victim || !shooter->connected || !victim->connected || shooter->joining || victim->joining
        || (vrMatchTeamMode(m_state.mode) && shooter->team == victim->team)
        || shooter->headshots == UINT16_MAX)
      return false;
    ++shooter->headshots;
    changed();
    return true;
  }

  bool VrMatchModeState::recordBackstab(uint8_t attackerId, uint8_t victimId) {
    if (m_state.phase != VrMatchPhase::Active || attackerId == victimId)
      return false;
    VrMatchPlayer* attacker = find(attackerId);
    const VrMatchPlayer* victim = find(victimId);
    if (!attacker || !victim || attacker->bot || !attacker->connected || attacker->joining || victim->joining
        || (vrMatchTeamMode(m_state.mode) && attacker->team == victim->team) || attacker->backstabs == UINT16_MAX)
      return false;
    ++attacker->backstabs;
    changed();
    return true;
  }

  bool VrMatchModeState::setKothScore(uint16_t ncr, uint16_t legion) {
    if (!vrMatchScoreBySetter(m_state.mode) || m_state.phase != VrMatchPhase::Active
        || (m_state.ncrScore == ncr && m_state.legionScore == legion))
      return false;
    m_state.ncrScore = ncr;
    m_state.legionScore = legion;
    if (ncr >= scoreToWin() || legion >= scoreToWin())
      m_state.phase = VrMatchPhase::Finished;
    changed();
    return true;
  }

  bool VrMatchModeState::stopSpecial(VrMatchPlayer& player) {
    if (!player.special)
      return false;
    if (player.special == VrMatchSpecialBt)
      player.btCooldown = float(VrMatchSpecialRules[VrMatchSpecialBt].cooldown);
    player.special = VrMatchSpecialNone;
    player.specialLeft = 0.0f;
    player.specialArrived = false;
    return true;
  }

  bool VrMatchModeState::specialArrive(uint8_t playerId, uint8_t kind) {
    VrMatchPlayer* player = find(playerId);
    if (!player || player->special != kind || player->specialArrived || kind > VrMatchSpecialPowerArmor)
      return false;
    player->specialArrived = true;
    // (18/11: a rule of 0 s lasts until his death or the round's end)
    float seconds = float(m_state.mode == VrMatchMode::Juggernaut && kind == VrMatchSpecialBt ? VrMatchJuggernautSeconds : vrMatchSpecialRule(kind).seconds);
    player->specialLeft = seconds > 0.0f ? seconds : 1.0e9f;
    return true;
  }

  bool VrMatchModeState::buyMod(uint8_t playerId, uint8_t slot, uint8_t mod, uint16_t price) {
    VrMatchPlayer* player = find(playerId);
    if (m_state.phase != VrMatchPhase::Active || !player || player->bot || !player->connected || player->joining || slot > 1 || mod > 2
        || player->playerClass > VrMatchClass::Sniper || vrMatchModOwned(*player, slot, mod) || player->credits < price)
      return false;
    uint32_t bit = 1u << (3u * (slot ? player->pistolChoice : player->weaponChoice) + mod);
    (slot ? player->pistolMods : player->primaryMods[uint8_t(player->playerClass)]) |= bit;
    player->credits = uint16_t(player->credits - price);
    changed();
    return true;
  }

  bool VrMatchModeState::forceTeam(uint8_t id, VrMatchTeam team) {
    VrMatchPlayer* player = find(id);
    if (!player || team > VrMatchTeam::Legion || player->team == team)
      return false;
    player->team = team;
    changed();
    return true;
  }

  bool VrMatchModeState::addHordeKills(uint8_t id, uint16_t kills, uint16_t creditsEach) {
    VrMatchPlayer* player = find(id);
    if (!player || !kills || m_state.phase != VrMatchPhase::Active)
      return false;
    player->kills = uint16_t(std::min<uint32_t>(uint32_t(player->kills) + kills, UINT16_MAX));
    player->currentStreak = uint16_t(std::min<uint32_t>(uint32_t(player->currentStreak) + kills, UINT16_MAX));
    player->bestStreak = std::max(player->bestStreak, player->currentStreak);
    player->credits = uint16_t(std::min<uint32_t>(uint32_t(player->credits) + uint32_t(kills) * creditsEach, 10000u));
    changed();
    return true;
  }

  bool VrMatchModeState::addCredits(uint8_t id, uint16_t credits) {
    VrMatchPlayer* player = find(id);
    if (!player || !credits)
      return false;
    player->credits = uint16_t(std::min<uint32_t>(uint32_t(player->credits) + credits, 10000u));
    changed();
    return true;
  }

  bool VrMatchModeState::grantSpecial(uint8_t id, uint8_t kind) {
    VrMatchPlayer* player = find(id);
    if (!player || player->bot || !player->connected || m_state.phase != VrMatchPhase::Active || kind != VrMatchSpecialBt)
      return false;
    player->special = kind;
    player->specialLeft = float(VrMatchJuggernautCallWindow);
    player->specialArrived = false;
    player->btCooldown = 0.0f;
    changed();
    return true;
  }

  void VrMatchModeState::tickSpecials(float seconds) {
    bool any = false;
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      VrMatchPlayer& player = m_state.players[i];
      if (player.btCooldown > 0.0f)
        player.btCooldown = std::max(player.btCooldown - seconds, 0.0f);
      if (!player.special)
        continue;
      player.specialLeft -= seconds;
      if (player.specialLeft <= 0.0f || !player.connected)
        any |= stopSpecial(player);
    }
    if (any)
      changed();
  }

  float VrMatchModeState::specialCooldown(uint8_t playerId) const {
    const VrMatchPlayer* player = find(playerId);
    return player ? player->btCooldown : 0.0f;
  }

  const char* VrMatchModeState::buySpecial(uint8_t playerId, uint8_t kind) {
    if (kind != VrMatchSpecialBt && kind != VrMatchSpecialVertibird && kind != VrMatchSpecialPowerArmor)
      return "especial desconhecido";
    if (m_state.phase != VrMatchPhase::Active)
      return "partida nao ativa";
    VrMatchPlayer* player = find(playerId);
    if (!player || player->bot || !player->connected || player->joining)
      return "jogador fora da partida";
    const VrMatchSpecialRule& rule = vrMatchSpecialRule(kind);
    if (player->special)
      return "ja tem um especial em uso";
    if (kind == VrMatchSpecialVertibird && m_state.arena != VrMatchArena::Strip)
      return "Vertibird so na THE STRIP (rua)";
    if (player->kills < rule.kills)
      return "abates insuficientes";
    if (player->credits < rule.price)
      return "creditos insuficientes";
    if (kind == VrMatchSpecialBt && player->btCooldown > 0.0f)
      return "BT em recarga";
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      const VrMatchPlayer& other = m_state.players[i];
      if (other.special != kind)
        continue;
      if (kind == VrMatchSpecialVertibird)
        return "outro Vertibird em uso na partida";
      if (vrMatchTeamMode(m_state.mode) && other.team == player->team)
        return kind == VrMatchSpecialPowerArmor ? "outra armadura atomica em uso na equipe" : "outro BT em uso na equipe";
    }
    player->credits = uint16_t(player->credits - rule.price);
    player->special = kind;
    player->specialLeft = float(VrMatchSpecialCallWindow);   // to call it; its own time from its arrival
    player->specialArrived = false;
    changed();
    return nullptr;
  }

  void VrMatchModeState::tick(float seconds) {
    if (m_state.phase != VrMatchPhase::Active || !std::isfinite(seconds) || seconds <= 0.0f)
      return;

    tickSpecials(std::min(seconds, 1.0f));

    if (!m_state.secondsLeft) {
      m_state.phase = VrMatchPhase::Finished;
      changed();
      return;
    }

    float accumulated = m_secondsAccum + seconds;
    uint32_t elapsed = uint32_t(std::min(float(std::floor(accumulated)), float(m_state.secondsLeft)));
    if (!elapsed)
    {
      m_secondsAccum = accumulated;
      return;
    }

    m_state.secondsLeft -= elapsed;
    m_secondsAccum = m_state.secondsLeft ? accumulated - float(elapsed) : 0.0f;
    if (!m_state.secondsLeft)
      m_state.phase = VrMatchPhase::Finished;
    changed();
  }

  void VrMatchModeState::finish() {
    if (m_state.phase == VrMatchPhase::Warmup || m_state.phase == VrMatchPhase::Traveling
        || m_state.phase == VrMatchPhase::Active) {
      m_state.phase = VrMatchPhase::Finished;
      changed();
    }
  }

  void VrMatchModeState::reset() {
    uint32_t revision = m_state.revision + 1;
    m_state = VrMatchSnapshot{ };
    m_state.revision = revision;
    m_secondsAccum = 0.0f;
  }

  bool VrMatchModeState::applySnapshot(const VrMatchSnapshot& snapshot) {
    if (!valid(snapshot))
      return false;
    // A new round (a new host, a rematch) is taken whatever its revision; within a round only newer revisions
    if (snapshot.roundId == m_state.roundId && int32_t(snapshot.revision - m_state.revision) <= 0)
      return false;

    m_state = snapshot;
    m_secondsAccum = 0.0f;
    return true;
  }

  uint16_t VrMatchModeState::scoreToWin() const {
    return m_state.scoreLimit ? m_state.scoreLimit : defaultScore(m_state.mode);
  }

  VrMatchPlayer* VrMatchModeState::find(uint8_t id) {
    for (uint32_t i = 0; i < m_state.playerCount; ++i)
      if (m_state.players[i].id == id)
        return &m_state.players[i];
    return nullptr;
  }

  const VrMatchPlayer* VrMatchModeState::find(uint8_t id) const {
    for (uint32_t i = 0; i < m_state.playerCount; ++i)
      if (m_state.players[i].id == id)
        return &m_state.players[i];
    return nullptr;
  }

  VrMatchTeam VrMatchModeState::balancedTeam() const {
    uint32_t ncr = 0, legion = 0;
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      if (m_state.players[i].bot)
        continue;
      ncr += m_state.players[i].team == VrMatchTeam::NCR;
      legion += m_state.players[i].team == VrMatchTeam::Legion;
    }
    return ncr <= legion ? VrMatchTeam::NCR : VrMatchTeam::Legion;
  }

  // TDM, before the start: the humans stay where they chose; the bots fill the smaller side first
  void VrMatchModeState::rebalanceBots() {
    if (!vrMatchTeamMode(m_state.mode) || m_state.phase != VrMatchPhase::Warmup)
      return;
    // 17/11 Horde / Juggernaut: the bots are on the humans' side (allies / hunters)
    if (vrMatchOneSide(m_state.mode)) {
      for (uint32_t i = 0; i < m_state.playerCount; ++i)
        if (m_state.players[i].bot)
          m_state.players[i].team = VrMatchTeam::NCR;
      return;
    }

    uint32_t ncr = 0, legion = 0;
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      const VrMatchPlayer& player = m_state.players[i];
      if (player.bot || !player.connected)
        continue;
      ncr += player.team == VrMatchTeam::NCR;
      legion += player.team == VrMatchTeam::Legion;
    }
    for (uint32_t i = 0; i < m_state.playerCount; ++i) {
      VrMatchPlayer& player = m_state.players[i];
      if (!player.bot)
        continue;
      player.team = ncr <= legion ? VrMatchTeam::NCR : VrMatchTeam::Legion;
      (player.team == VrMatchTeam::NCR ? ncr : legion)++;
    }
  }

  void VrMatchModeState::changed() {
    if (m_state.phase == VrMatchPhase::Finished)
      m_state.medals = vrMatchMedalWinners(m_state);
    ++m_state.revision;
  }

}
