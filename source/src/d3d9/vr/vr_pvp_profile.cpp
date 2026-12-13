#include "vr_pvp_profile.h"

#include <windows.h>

#include <algorithm>
#include <mutex>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  namespace {

    constexpr uint32_t HistoryMost = 20;
    std::mutex          g_lock;
    bool                g_loaded = false;
    VrPvpProfileSummary g_profile;
    uint32_t            g_lastRound = 0;

    std::string path() {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string folder(exe);
      folder = folder.substr(0, folder.find_last_of("\\/") + 1) + "fnvvr";
      CreateDirectoryA(folder.c_str(), nullptr);
      return folder + "\\pvp_profile.ini";
    }

    uint32_t readNumber(const std::string& file, const char* key) {
      return GetPrivateProfileIntA("Perfil", key, 0, file.c_str());
    }

    void writeNumber(const std::string& file, const char* key, uint32_t value) {
      WritePrivateProfileStringA("Perfil", key, std::to_string(value).c_str(), file.c_str());
    }

    void derive(VrPvpProfileSummary& p) {
      p.level = 1 + p.xp / 1000;
      p.title = p.level < 3 ? 0 : p.level < 6 ? 1 : p.level < 10 ? 2 : 3;
    }

    void load() {
      if (g_loaded)
        return;
      g_loaded = true;
      std::string file = path();
      g_profile.xp = readNumber(file, "Xp");
      g_profile.matches = readNumber(file, "Partidas");
      g_profile.wins = readNumber(file, "Vitorias");
      g_profile.kills = readNumber(file, "Abates");
      g_profile.deaths = readNumber(file, "Mortes");
      g_lastRound = readNumber(file, "UltimaRodada");
      g_profile.hordeBest = readNumber(file, "HordaMelhorOnda");
      for (uint32_t i = 1; i <= HistoryMost; i++) {
        char line[160] = { };
        GetPrivateProfileStringA("Historico", str::format("P", i).c_str(), "", line, sizeof(line), file.c_str());
        if (line[0])
          g_profile.history.push_back(line);
      }
      derive(g_profile);
      Logger::info(str::format("VR: PvP: perfil ", file, ": nivel ", g_profile.level, ", XP ", g_profile.xp, ", ", g_profile.matches,
        " partidas, ", g_profile.history.size(), " no historico"));
    }

  }


  void vrPvpProfileRecord(const VrMatchSnapshot& snapshot, uint8_t self) {
    std::lock_guard<std::mutex> lock(g_lock);
    load();
    if (!snapshot.roundId || snapshot.roundId == g_lastRound)
      return;
    const VrMatchPlayer* me = nullptr;
    for (uint32_t i = 0; i < snapshot.playerCount; i++)
      if (!snapshot.players[i].bot && snapshot.players[i].id == self)
        me = &snapshot.players[i];
    if (!me || me->joining)
      return;

    bool won = false;
    if (snapshot.mode == VrMatchMode::Horde) {
      // 17/11: no win in the Horde: the wave reached (a new best counts as one)
      won = snapshot.ncrScore > g_profile.hordeBest;
      if (won) {
        Logger::info(str::format("VR: PvP: perfil: Hordas: melhor onda ", g_profile.hordeBest, " -> ", snapshot.ncrScore));
        g_profile.hordeBest = snapshot.ncrScore;
      }
    } else if (vrMatchTeamMode(snapshot.mode)) {
      uint16_t ours = me->team == VrMatchTeam::Legion ? snapshot.legionScore : snapshot.ncrScore;
      uint16_t theirs = me->team == VrMatchTeam::Legion ? snapshot.ncrScore : snapshot.legionScore;
      won = ours > theirs;
    } else {
      uint16_t best = 0, bestCount = 0;
      for (uint32_t i = 0; i < snapshot.playerCount; i++) {
        uint16_t k = snapshot.players[i].kills;
        if (k > best) { best = k; bestCount = 1; } else if (k == best) bestCount++;
      }
      won = me->kills == best && best > 0 && bestCount == 1;
    }

    uint32_t gained = 50 + 10u * me->kills + (won ? 100u : 0u);
    g_profile.xp += gained;
    g_profile.matches++;
    g_profile.wins += won ? 1 : 0;
    g_profile.kills += me->kills;
    g_profile.deaths += me->deaths;
    uint32_t levelWas = g_profile.level;
    derive(g_profile);
    g_lastRound = snapshot.roundId;

    SYSTEMTIME t = { };
    GetLocalTime(&t);
    const char* arena = snapshot.arena == VrMatchArena::UltraLuxe ? "ULTRA-LUXE" : snapshot.arena == VrMatchArena::Strip ? "THE STRIP" : "THE TOPS";
    std::string line = str::format(t.wDay < 10 ? "0" : "", t.wDay, "/", t.wMonth < 10 ? "0" : "", t.wMonth, " ", t.wHour < 10 ? "0" : "", t.wHour,
      ":", t.wMinute < 10 ? "0" : "", t.wMinute, " ", snapshot.mode == VrMatchMode::FreeForAll ? "FFA" : snapshot.mode == VrMatchMode::KingOfTheHill ? "REI"
      : snapshot.mode == VrMatchMode::CaptureTheFlag ? "CTF" : snapshot.mode == VrMatchMode::Elimination ? "ELIM"
      : snapshot.mode == VrMatchMode::Horde ? str::format("HORDA ONDA ", snapshot.ncrScore).c_str() : snapshot.mode == VrMatchMode::Juggernaut ? "JUG" : "TDM", " ", arena, " ",
      me->kills, "/", me->deaths, " ", won ? "V" : "D", " +", gained, "XP");
    g_profile.history.insert(g_profile.history.begin(), line);
    if (g_profile.history.size() > HistoryMost)
      g_profile.history.resize(HistoryMost);

    std::string file = path();
    writeNumber(file, "Xp", g_profile.xp);
    writeNumber(file, "Partidas", g_profile.matches);
    writeNumber(file, "Vitorias", g_profile.wins);
    writeNumber(file, "Abates", g_profile.kills);
    writeNumber(file, "Mortes", g_profile.deaths);
    writeNumber(file, "UltimaRodada", g_lastRound);
    writeNumber(file, "HordaMelhorOnda", g_profile.hordeBest);
    for (uint32_t i = 0; i < HistoryMost; i++)
      WritePrivateProfileStringA("Historico", str::format("P", i + 1).c_str(), i < g_profile.history.size() ? g_profile.history[i].c_str() : nullptr, file.c_str());
    Logger::info(str::format("VR: PvP: perfil: rodada ", snapshot.roundId, " gravada: ", line, "; nivel ", g_profile.level,
      g_profile.level != levelWas ? " (SUBIU)" : "", ", XP ", g_profile.xp));
  }


  VrPvpProfileSummary vrPvpProfileGet() {
    std::lock_guard<std::mutex> lock(g_lock);
    load();
    return g_profile;
  }

}
