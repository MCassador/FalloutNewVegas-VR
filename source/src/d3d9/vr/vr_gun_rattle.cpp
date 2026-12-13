#include "vr_gun_rattle.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_audio_device.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_weapon_hand.h"

namespace dxvk {

  namespace {

    // The levels: 0 light, 1 medium, 2 hard
    constexpr uint32_t Levels = 3;
    constexpr const char* LevelNames[Levels]  = { "light", "medium", "hard" };
    // MODWVR's sound forms' static attenuation (SNDD: 1762, 1674, 1586 hundredths of dB)
    constexpr float       LevelDb[Levels]     = { -17.62f, -16.74f, -15.86f };
    constexpr const char* SoundDir            = "Data\\Sound\\fx\\FNVVR\\GunRattle\\";
    // Our voices of vr_audio_device.cpp for it (36-39: none of the vehicles' 0-35), one after the other so sounds overlap
    constexpr uint32_t FirstVoice = 36, VoiceCount = 4;
    // The game's animation types of a firearm: 3 pistol .. 9 launcher (not hand to hand, melee, thrown or placed)
    constexpr int32_t FirstGunType = 3, LastGunType = 9;
    constexpr uint32_t MostStrokeLines = 300;

    VrGunRattleConfig g_cfg;
    bool g_on = true;
    bool g_configured = false;
    std::array<std::vector<std::string>, Levels> g_files;   // Data\Sound\... paths
    std::array<int32_t, Levels> g_lastFile = { -1, -1, -1 };
    bool g_preloaded = false;
    std::mt19937 g_random { 0x6A7Eu };
    uint32_t g_voice = 0;

    // The stroke detector (as MODWVR's tick: its 'Hist', 'Seg', 'Score', 'Cool')
    uint32_t  g_hist = 0;
    VrVector3 g_lastPos = { };
    VrVector3 g_lastVel = { };
    float     g_seg = 0.0f;       // the stroke's highest speed, squared (m/s)
    float     g_score = 0.0f;
    float     g_cool = 0.0f;
    float     g_lastHeading = 0.0f;
    bool      g_hasHeading = false;
    LARGE_INTEGER g_lastSample = { };
    LARGE_INTEGER g_freq = { };

    // Counted for 'VR: Stats gun_rattle'
    uint32_t g_played[Levels] = { };
    uint32_t g_weak = 0, g_quietShot = 0, g_quietCool = 0, g_turnSkips = 0, g_jumpSkips = 0;
    uint32_t g_framesGun = 0, g_framesNoGun = 0, g_framesSeat = 0, g_samples = 0, g_repeats = 0;
    double   g_playMsMax = 0.0, g_playMsSum = 0.0;
    uint32_t g_strokeLines = 0, g_statLines = 0, g_strokes = 0;
    LARGE_INTEGER g_statsSince = { };

    void resetTracking() {
      g_hist = 0;
      g_seg = 0.0f;
      g_score = 0.0f;
    }

    std::string gameDir() {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string dir = exe;
      return dir.substr(0, dir.find_last_of("\\/") + 1);
    }

    void findFiles() {
      std::string dir = gameDir();

      for (uint32_t l = 0; l < Levels; l++) {
        g_files[l].clear();
        std::string folder = std::string(SoundDir) + LevelNames[l] + "\\";
        WIN32_FIND_DATAA found = { };
        HANDLE find = FindFirstFileA((dir + folder + "*.wav").c_str(), &found);

        if (find == INVALID_HANDLE_VALUE)
          continue;

        do {
          if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            g_files[l].push_back(folder + found.cFileName);
        } while (FindNextFileA(find, &found));

        FindClose(find);
        std::sort(g_files[l].begin(), g_files[l].end());
      }
    }

    bool anyFiles() {
      return !g_files[0].empty() || !g_files[1].empty() || !g_files[2].empty();
    }

    // A level with no files plays the nearest one that has some
    int32_t levelWithFiles(int32_t level) {
      static const int32_t Order[Levels][Levels] = { { 0, 1, 2 }, { 1, 0, 2 }, { 2, 1, 0 } };

      for (int32_t l : Order[level])
        if (!g_files[l].empty())
          return l;

      return -1;
    }

    // At random, never the same file twice in a row
    int32_t pickFile(int32_t level) {
      const auto& files = g_files[level];

      if (files.size() <= 1)
        return files.empty() ? -1 : 0;

      int32_t pick = int32_t(std::uniform_int_distribution<uint32_t>(0, uint32_t(files.size()) - 2)(g_random));

      if (pick >= g_lastFile[level])
        pick++;

      g_lastFile[level] = pick;
      return pick;
    }

    void playStroke(float speed, const VrVector3& muzzle, const VrGameCameraPose* head) {
      int32_t level = speed >= g_cfg.hardMs ? 2 : speed >= g_cfg.mediumMs ? 1 : 0;
      int32_t played = levelWithFiles(level);
      int32_t file = played >= 0 ? pickFile(played) : -1;

      if (file < 0)
        return;

      // Louder by the stroke's speed inside its level: -3 dB at the level's start, its own at the next level's (hard: at 1.5 times)
      float from = level == 0 ? g_cfg.minMs : level == 1 ? g_cfg.mediumMs : g_cfg.hardMs;
      float to   = level == 0 ? g_cfg.mediumMs : level == 1 ? g_cfg.hardMs : g_cfg.hardMs * 1.5f;
      float t    = to > from ? std::clamp((speed - from) / (to - from), 0.0f, 1.0f) : 1.0f;
      float db   = LevelDb[played] + g_cfg.volumeDb - 3.0f * (1.0f - t);

      // The side: the gun against the head's right, full at 35 cm
      float side = 0.0f;

      if (head && g_cfg.panDb > 0.0f) {
        side = vrDot(muzzle - head->position, head->right) / (0.35f * VrGameUnitsPerMetre);
        side = std::isfinite(side) ? std::clamp(side, -1.0f, 1.0f) : 0.0f;
      }

      uint32_t voice = FirstVoice + (g_voice++ % VoiceCount);
      const std::string& path = g_files[played][file];
      LARGE_INTEGER t0, t1;
      QueryPerformanceCounter(&t0);
      vrAudioOncePanned(voice, path.c_str(), db, 1.0f, side * g_cfg.panDb);
      QueryPerformanceCounter(&t1);
      double ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_freq.QuadPart);
      g_playMsMax = std::max(g_playMsMax, ms);
      g_playMsSum += ms;
      g_played[played]++;

      if (g_cfg.logStrokes && g_strokeLines < MostStrokeLines) {
        g_strokeLines++;
        Logger::info(str::format("VR: Gun rattle: stroke ", std::round(speed * 100.0f) / 100.0f, " m/s -> ", LevelNames[played], ", '",
          path.substr(path.find_last_of('\\') + 1), "'", played != level ? str::format(" (no ", LevelNames[level], " files)") : std::string(),
          " (", std::round(db * 10.0f) / 10.0f, " dB, pan ", std::round(side * g_cfg.panDb * 10.0f) / 10.0f, " dB, voice ", voice, ", ",
          ms, " ms", g_strokeLines == MostStrokeLines ? "; the last stroke line this session" : "", ")"));
      }
    }

    void stats() {
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);

      if (!g_statsSince.QuadPart) {
        g_statsSince = now;
        return;
      }

      double win = double(now.QuadPart - g_statsSince.QuadPart) / double(g_freq.QuadPart);

      if (win < 10.0)
        return;

      if (g_framesGun && g_statLines < 2000) {
        g_statLines++;
        uint32_t plays = g_played[0] + g_played[1] + g_played[2];
        Logger::info(str::format("VR: Stats gun_rattle: win=", win, " on=", g_on ? 1 : 0, " light=", g_played[0], " medium=", g_played[1],
          " hard=", g_played[2], " weak=", g_weak, " quiet_shot=", g_quietShot, " quiet_cooldown=", g_quietCool, " turn_skips=", g_turnSkips,
          " jump_skips=", g_jumpSkips, " frames_gun=", g_framesGun, " frames_no_gun=", g_framesNoGun, " frames_seat=", g_framesSeat,
          " samples=", g_samples, " repeated_samples=", g_repeats, " play_ms_avg=", plays ? g_playMsSum / plays : 0.0, " play_ms_max=", g_playMsMax));
      }

      g_statsSince = now;
      g_played[0] = g_played[1] = g_played[2] = 0;
      g_weak = g_quietShot = g_quietCool = g_turnSkips = g_jumpSkips = 0;
      g_framesGun = g_framesNoGun = g_framesSeat = g_samples = g_repeats = 0;
      g_playMsMax = g_playMsSum = 0.0;
    }

  }


  void vrGunRattleConfigure(const VrGunRattleConfig& config) {
    g_cfg = config;
    g_on = config.enabled;
    g_configured = true;
    QueryPerformanceFrequency(&g_freq);
    findFiles();

    std::string where = gameDir() + SoundDir;

    if (!anyFiles()) {
      Logger::info(str::format("VR: Gun rattle: off: no sound files in ", where, "light|medium|hard\\*.wav (the user's own copy; ",
        "C:\\src\\fnv-re\\gunrattle-ref\\COPIAR-BARULHO-ARMA.cmd puts them there)"));
      return;
    }

    Logger::info(str::format("VR: Gun rattle: ", g_on ? "on" : "off", " (d3d9.vrGunRattle; the VR menu's row wins once chosen): light ",
      g_files[0].size(), ", medium ", g_files[1].size(), ", hard ", g_files[2].size(), " files in ", where, "; strokes from ", g_cfg.minMs,
      " m/s, medium from ", g_cfg.mediumMs, ", hard from ", g_cfg.hardMs, " m/s, ", g_cfg.need, " in a row, cooldown ", g_cfg.cooldownS,
      " s, snap-turn over ", g_cfg.turnSkipDeg, " deg ignored, quiet ", g_cfg.quietShotS, " s after a shot, volume ", g_cfg.volumeDb,
      " dB, side ", g_cfg.panDb, " dB; firearms only (types ", FirstGunType, "-", LastGunType, "), on foot, voices ", FirstVoice, "-",
      FirstVoice + VoiceCount - 1));
  }


  void vrSetGunRattleOn(bool on, const char* why) {
    if (on != g_on)
      Logger::info(str::format("VR: Gun rattle: ", on ? "on" : "off", " (", why, ")", on && !anyFiles() ? "; no sound files: stays silent" : ""));

    g_on = on;
    resetTracking();
  }


  bool vrGunRattleOn() {
    return g_on;
  }


  void vrGunRattleFrame(bool playing, bool onFoot, const VrGameCameraPose* head) {
    if (!g_configured || !g_on || !anyFiles())
      return;

    stats();

    if (!playing) {
      resetTracking();
      return;
    }

    if (!onFoot) {
      g_framesSeat++;
      resetTracking();
      return;
    }

    VrVector3 muzzle, way;
    bool barrel = false;
    int32_t type = vrWeaponHandGunType();

    if (type < FirstGunType || type > LastGunType || !vrWeaponHandAimRay(muzzle, way, &barrel) || !barrel) {
      g_framesNoGun++;
      resetTracking();
      return;
    }

    g_framesGun++;

    // The gun's files read off the game's thread once (about 3 MB), at the first gun in the hand
    if (!g_preloaded) {
      g_preloaded = true;

      for (const auto& files : g_files)
        for (const std::string& path : files)
          vrAudioPreload(path.c_str());
    }

    const uint8_t* player = VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<uint8_t* const*>(VrGame::Player) : nullptr;

    if (!player || !VrGameMemory::readable(uintptr_t(player) + VrGame::RefPitch, VrGame::RefLocation - VrGame::RefPitch + 12)) {
      resetTracking();
      return;
    }

    float heading = *reinterpret_cast<const float*>(player + VrGame::RefHeading);
    VrVector3 origin = *reinterpret_cast<const VrVector3*>(player + VrGame::RefLocation);

    // The muzzle relative to the player, his turn taken out: walking and turning move nothing
    VrVector3 rel = muzzle - origin;
    float c = std::cos(heading), s = std::sin(heading);
    VrVector3 pos = { (rel.x * c - rel.y * s) / VrGameUnitsPerMetre, (rel.x * s + rel.y * c) / VrGameUnitsPerMetre, rel.z / VrGameUnitsPerMetre };

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    // The same place as the last sample (a frame the game did not run: frame generation, a hitch): wait for the next one
    if (g_hist >= 1 && vrLength(pos - g_lastPos) < 1e-5f) {
      g_repeats++;
      return;
    }

    float dt = g_hist >= 1 ? float(double(now.QuadPart - g_lastSample.QuadPart) / double(g_freq.QuadPart)) : 0.0f;
    float turn = 0.0f;

    if (g_hasHeading) {
      turn = std::fabs(heading - g_lastHeading) * 57.29578f;

      if (turn > 180.0f)
        turn = 360.0f - std::fmod(turn, 360.0f);
    }

    g_lastHeading = heading;
    g_hasHeading = true;
    g_samples++;

    if (g_cool > 0.0f && g_hist >= 1)
      g_cool -= dt;

    // A snap-turn, a jump of the hand (a teleport, a load) or a sample too far apart: start again
    if (turn > g_cfg.turnSkipDeg || (g_hist >= 1 && (dt < 0.004f || dt > 0.25f || vrLength(pos - g_lastPos) > 0.6f))) {
      if (turn > g_cfg.turnSkipDeg)
        g_turnSkips++;
      else if (g_hist >= 1)
        g_jumpSkips++;

      resetTracking();
      g_hist = 1;
      g_lastPos = pos;
      g_lastSample = now;
      return;
    }

    if (g_hist >= 1) {
      VrVector3 vel = (pos - g_lastPos) * (1.0f / dt);
      float sp2 = vrDot(vel, vel);

      if (g_hist >= 2) {
        g_seg = std::max(g_seg, sp2);

        // The gun just changed direction: that ends one stroke
        if (vrDot(vel, g_lastVel) < 0.0f) {
          float minSq = g_cfg.minMs * g_cfg.minMs;

          if (g_seg >= minSq) {
            g_strokes++;
            g_score = std::min(g_score + 1.0f, float(g_cfg.need) + 2.0f);

            if (g_cfg.quietShotS > 0.0f && vrPlayerFiredWithin(g_cfg.quietShotS))
              g_quietShot++;
            else if (g_score >= float(g_cfg.need) && g_cool > 0.0f)
              g_quietCool++;
            else if (g_score >= float(g_cfg.need)) {
              playStroke(std::sqrt(g_seg), muzzle, head);
              g_cool = g_cfg.cooldownS;
            }
          } else if (g_seg >= minSq * 0.25f) {
            g_weak++;
          }

          g_seg = 0.0f;
        }

        g_score = std::max(0.0f, g_score - dt * g_cfg.decayPerS);
      } else {
        g_seg = sp2;
        g_score = 0.0f;
      }

      g_lastVel = vel;
      g_hist = 2;
    } else {
      g_hist = 1;
    }

    g_lastPos = pos;
    g_lastSample = now;
  }

}
