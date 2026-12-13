#include "vr_pvp_feedback.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_net.h"
#include "vr_nvcoop_bridge.h"
#include "vr_nvse.h"
#include "vr_weapon_hand.h"
#include "vr_game_sound.h"
#include "vr_melee_swing.h"

namespace dxvk {

  bool vrClimbEnsureLoop();

  namespace {

    // The game's ActorHitData (as vr_decals / vr_pvp_hits read it)
    constexpr uintptr_t HitDataShooter  = 0x00;
    constexpr uintptr_t HitDataTarget   = 0x04;
    constexpr uintptr_t HitDataPart     = 0x10;
    constexpr uintptr_t HitDataImpactAt = 0x38;
    constexpr uintptr_t RefRenderState  = 0x64;
    constexpr uintptr_t RenderStateRoot = 0x14;

    // Marker kinds
    enum : int { MarkNone = 0, MarkHit = 1, MarkHead = 2, MarkKill = 3, MarkHeadKill = 4, MarkBackstab = 5 };

    bool     g_hitMarkers = true;
    bool     g_backstab = true;          // 17/11 d3d9.vrPvpBackstab
    uint64_t g_backstabLastMs = 0;
    float    g_volume = 0.5f;
    bool     g_deathCam = true;
    bool     g_teamOutline = true;
    uint32_t g_outlineShader = 0x146;   // FalloutNV.esm LifeDetected

    struct Events {
      uint32_t  hits = 0, kills = 0, deaths = 0, backstabs = 0;
      uint64_t  hitMs = 0, killMs = 0, deathMs = 0;
      VrVector3 hitAt = { };
      bool      hitHead = false;
      bool      killHead = false;
      uint8_t   killer = 0xFF;
      std::string killerName, weapon;
    };
    std::mutex g_lock;
    Events     g_events;

    // 17/11 bullet whiz: shots of others waiting for the game's thread (head distance, sound)
    struct ShotSeen { uintptr_t shooter; VrVector3 from, way; };
    bool                  g_whiz = true;
    std::atomic<bool>     g_whizMatch { false };
    std::mutex            g_shotLock;
    std::vector<ShotSeen> g_shots;
    uint64_t              g_whizLastMs = 0;
    uint32_t              g_whizLogs = 0;

    // 16/11 the round's accuracy: projectiles and enemy hits counted from the round's start, frozen at its end
    uint32_t g_accRound = 0, g_accShots0 = 0, g_accHits0 = 0, g_accShots = 0, g_accHits = 0;
    bool     g_accLive = false;

    uint64_t nowMs() {
      return GetTickCount64();
    }

    template <typename T>
    T rd(uintptr_t at, uintptr_t offset) {
      return VrGameMemory::readable(at + offset, sizeof(T)) ? *reinterpret_cast<const T*>(at + offset) : T();
    }

    uintptr_t gamePlayer() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    uint32_t formIdOf(uintptr_t form) {
      return form ? rd<uint32_t>(form, VrGame::FormId) : 0;
    }

    uintptr_t formById(uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool lookup = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      return lookup && id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id)) : 0;
    }

    uintptr_t rootOf(uintptr_t actor) {
      uintptr_t state = rd<uintptr_t>(actor, RefRenderState);
      return state ? rd<uintptr_t>(state, RenderStateRoot) : 0;
    }

    // 16/11 (logs-1611: "0 com contorno" all match on the host): a bot's ref in this game: NVCoop leaves localRef 0 on
    // the host (its own actor is hostRef); a guest's copy by OurRefOf
    uint32_t botRefOf(const VrNvcoopMatchBotState& bot) {
      if (bot.localRef)
        return bot.localRef;
      if (vrNvcoopRole() == 1)
        return bot.hostRef;
      return vrNvcoopOurRefOf(bot.hostRef);
    }

    const VrMatchPlayer* rowOf(const VrMatchSnapshot& snapshot, uint8_t id, bool bot) {
      for (uint32_t i = 0; i < snapshot.playerCount; i++)
        if (snapshot.players[i].bot == bot && snapshot.players[i].id == id)
          return &snapshot.players[i];
      return nullptr;
    }

    /// The match's row of an actor of this game (another player's character, a bot), nullptr none
    const VrMatchPlayer* rowOfActor(const VrMatchSnapshot& snapshot, uintptr_t actor) {
      uint32_t ref = formIdOf(actor);
      if (!ref)
        return nullptr;
      VrNvcoopPlayer players[16] = { };
      uint32_t count = std::min(vrNvcoopPlayers(players, 16), 16u);
      for (uint32_t i = 0; i < count; i++)
        if (players[i].character == ref)
          return rowOf(snapshot, uint8_t(players[i].id), false);
      VrNvcoopMatchBotState bots[32] = { };
      uint32_t botCount = std::min(vrNvcoopReadMatchBots(bots, 32), 32u);
      for (uint32_t i = 0; i < botCount; i++)
        if (botRefOf(bots[i]) == ref)
          return rowOf(snapshot, bots[i].id, true);
      return nullptr;
    }

    /// A player's or a bot's actor in this game (the match id), 0 none
    uintptr_t actorOfId(uint8_t id) {
      if (id < 16) {
        if (id == vrNetMatchLocalId())
          return gamePlayer();
        VrNvcoopPlayer players[16] = { };
        uint32_t count = std::min(vrNvcoopPlayers(players, 16), 16u);
        for (uint32_t i = 0; i < count; i++)
          if (players[i].id == id)
            return formById(players[i].character);
        return 0;
      }
      VrNvcoopMatchBotState bots[32] = { };
      uint32_t botCount = std::min(vrNvcoopReadMatchBots(bots, 32), 32u);
      for (uint32_t i = 0; i < botCount; i++)
        if (bots[i].id == id)
          return formById(botRefOf(bots[i]));
      return 0;
    }

    // UTF-8 (the co-op's names) to the font's one byte per character (Latin-1), as vr_net_tags
    std::string oneByte(const std::string& text) {
      std::string out;
      const unsigned char* p = reinterpret_cast<const unsigned char*>(text.c_str());
      for (; *p; p++) {
        if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
          out += char(((p[0] & 0x1F) << 6) | (p[1] & 0x3F));
          p++;
        } else if (p[0] >= 0x80) {
          if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) p += 2;
          else if ((p[0] & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) p += 3;
          out += '?';
        } else {
          out += char(*p);
        }
      }
      return out;
    }

    std::string upper(std::string text) {
      for (char& c : text)
        if (c >= 'a' && c <= 'z')
          c = char(c - 'a' + 'A');
      return text;
    }

    // ---- The sounds: made here (no file), played on a few voices of the system's output ----

    constexpr uint32_t Rate = 44100;
    using OpenFn   = MMRESULT (WINAPI*)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
    using HeaderFn = MMRESULT (WINAPI*)(HWAVEOUT, LPWAVEHDR, UINT);
    using ResetFn  = MMRESULT (WINAPI*)(HWAVEOUT);

    struct Voice {
      HWAVEOUT             device = nullptr;
      WAVEHDR              header = { };
      std::vector<int16_t> samples;
      bool                 queued = false;
    };

    struct Sound {
      bool tried = false, ready = false;
      OpenFn open = nullptr;
      HeaderFn prepare = nullptr, unprepare = nullptr, write = nullptr;
      ResetFn reset = nullptr;
      std::array<Voice, 3> voices;
      uint32_t next = 0;
      std::vector<int16_t> clips[6];
    } g_sound;

    // A tone's sum: each (start s, length s, Hz) with a fast attack and an exponential fall
    std::vector<int16_t> makeClip(std::initializer_list<std::array<float, 3>> tones, float gain) {
      float total = 0.0f;
      for (const auto& t : tones)
        total = std::max(total, t[0] + t[1]);
      uint32_t frames = uint32_t(total * Rate) + 1;
      std::vector<float> mono(frames, 0.0f);
      for (const auto& t : tones) {
        uint32_t start = uint32_t(t[0] * Rate), length = uint32_t(t[1] * Rate);
        for (uint32_t i = 0; i < length && start + i < frames; i++) {
          float s = float(i) / Rate;
          float env = std::min(1.0f, s / 0.002f) * std::exp(-5.0f * s / t[1]);
          mono[start + i] += env * (std::sin(6.2831853f * t[2] * s) + 0.3f * std::sin(6.2831853f * 2.0f * t[2] * s));
        }
      }
      std::vector<int16_t> out(frames * 2);
      for (uint32_t i = 0; i < frames; i++)
        out[2 * i] = out[2 * i + 1] = int16_t(std::clamp(mono[i] * gain * 20000.0f, -32767.0f, 32767.0f));
      return out;
    }

    bool soundInit() {
      Sound& s = g_sound;
      if (s.tried)
        return s.ready;
      s.tried = true;
      HMODULE winmm = LoadLibraryA("winmm.dll");
      if (winmm) {
        s.open      = reinterpret_cast<OpenFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutOpen")));
        s.prepare   = reinterpret_cast<HeaderFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutPrepareHeader")));
        s.unprepare = reinterpret_cast<HeaderFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutUnprepareHeader")));
        s.write     = reinterpret_cast<HeaderFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutWrite")));
        s.reset     = reinterpret_cast<ResetFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutReset")));
      }
      if (!s.open || !s.prepare || !s.unprepare || !s.write || !s.reset) {
        Logger::warn("VR: PvP: marcadores sem som (winmm ausente)");
        return false;
      }
      WAVEFORMATEX format = { };
      format.wFormatTag = WAVE_FORMAT_PCM;
      format.nChannels = 2;
      format.nSamplesPerSec = Rate;
      format.wBitsPerSample = 16;
      format.nBlockAlign = 4;
      format.nAvgBytesPerSec = Rate * 4;
      for (Voice& v : s.voices)
        if (s.open(&v.device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
          v.device = nullptr;
      s.ready = s.voices[0].device != nullptr;
      s.clips[MarkHit]      = makeClip({ { 0.0f, 0.035f, 1900.0f } }, 0.8f);
      s.clips[MarkHead]     = makeClip({ { 0.0f, 0.045f, 2700.0f }, { 0.012f, 0.04f, 3600.0f } }, 0.75f);
      s.clips[MarkKill]     = makeClip({ { 0.0f, 0.07f, 950.0f }, { 0.06f, 0.11f, 1450.0f } }, 0.9f);
      s.clips[MarkBackstab] = makeClip({ { 0.0f, 0.12f, 160.0f }, { 0.02f, 0.09f, 3200.0f }, { 0.08f, 0.18f, 520.0f } }, 0.95f);   // 17/11: pelas costas
      s.clips[MarkHeadKill] = makeClip({ { 0.0f, 0.06f, 1450.0f }, { 0.05f, 0.07f, 2200.0f }, { 0.1f, 0.13f, 2900.0f } }, 0.85f);
      Logger::info(s.ready ? "VR: PvP: marcadores: sons gerados (acerto, cabeca, abate, abate na cabeca)" : "VR: PvP: marcadores: saida de som nao abriu");
      return s.ready;
    }

    void playMark(int kind) {
      if (g_volume <= 0.0f || kind <= MarkNone || kind > MarkBackstab || !soundInit())
        return;
      Sound& s = g_sound;
      Voice& v = s.voices[s.next++ % s.voices.size()];
      if (!v.device)
        return;
      if (v.queued) {
        s.reset(v.device);
        s.unprepare(v.device, &v.header, sizeof(v.header));
        v.queued = false;
      }
      const std::vector<int16_t>& clip = s.clips[kind];
      v.samples.resize(clip.size());
      for (size_t i = 0; i < clip.size(); i++)
        v.samples[i] = int16_t(float(clip[i]) * std::clamp(g_volume, 0.0f, 1.0f));
      v.header = { };
      v.header.lpData = reinterpret_cast<LPSTR>(v.samples.data());
      v.header.dwBufferLength = DWORD(v.samples.size() * 2);
      if (s.prepare(v.device, &v.header, sizeof(v.header)) == MMSYSERR_NOERROR
       && s.write(v.device, &v.header, sizeof(v.header)) == MMSYSERR_NOERROR)
        v.queued = true;
    }

    // ---- The teammates' outline (the game's effect shader), on the main loop ----

    std::map<uint32_t, uintptr_t> g_outlined;   // ref id -> the 3D root it was given on
    bool g_outlineJob = false;
    uint32_t g_outlineSaid = 0xFFFFFFFF;

    void outlineJob() {
      static void* script = nullptr;
      static bool tried = false;
      if (!tried) {
        tried = true;
        script = vrNvseCompile("ref rWho\nref rBT\nfloat fA\nBegin Function { rWho, rBT, fA }\n"
                               "if fA == 1\nrWho.pms rBT\nelse\nrWho.sms rBT\nendif\nEnd\n");
        Logger::info(str::format("VR: PvP: contorno dos aliados: script pms/sms ", script ? "compilado" : "NAO compilou (sem contorno)"));
      }
      auto t0 = std::chrono::steady_clock::now();
      // 16/11 (leaving PvP: the world is about to be unloaded): no effect call on refs then; the world takes them away
      if (!vrNvcoopInPvp() || !vrNvcoopInSession()) {
        if (!g_outlined.empty())
          Logger::info(str::format("VR: PvP: contorno dos aliados: ", g_outlined.size(), " esquecidos sem sms (saindo do PvP)"));
        g_outlined.clear();
        g_outlineJob = false;
        return;
      }
      uintptr_t shader = formById(g_outlineShader);
      if (!script || !shader) {
        g_outlineJob = false;
        return;
      }

      // The teammates wanted now: their ref ids and 3D roots
      std::map<uint32_t, uintptr_t> wanted;
      VrMatchSnapshot snapshot;
      bool tdm = g_teamOutline && vrNetMatchSnapshot(snapshot) && snapshot.phase == VrMatchPhase::Active
              && vrMatchTeamMode(snapshot.mode);
      const VrMatchPlayer* me = tdm ? rowOf(snapshot, vrNetMatchLocalId(), false) : nullptr;
      if (me) {
        VrNvcoopPlayer players[16] = { };
        uint32_t count = std::min(vrNvcoopPlayers(players, 16), 16u);
        VrNvcoopMatchBotState bots[32] = { };
        uint32_t botCount = std::min(vrNvcoopReadMatchBots(bots, 32), 32u);
        for (uint32_t i = 0; i < snapshot.playerCount; i++) {
          const VrMatchPlayer& row = snapshot.players[i];
          if (row.team != me->team || (!row.bot && row.id == me->id) || !row.connected || row.joining)
            continue;
          uint32_t ref = 0;
          if (row.bot) {
            for (uint32_t b = 0; b < botCount; b++)
              if (bots[b].id == row.id)
                ref = botRefOf(bots[b]);
          } else {
            for (uint32_t p = 0; p < count; p++)
              if (players[p].id == row.id)
                ref = players[p].character;
          }
          uintptr_t actor = formById(ref);
          uintptr_t root = actor ? rootOf(actor) : 0;
          if (!root || rd<uint32_t>(actor, VrGame::ActorLifeState) != 0)
            continue;
          wanted[ref] = root;
        }
      }

      uint32_t given = 0, taken = 0;
      for (auto it = g_outlined.begin(); it != g_outlined.end(); ) {
        auto found = wanted.find(it->first);
        if (found == wanted.end() || found->second != it->second) {
          uintptr_t actor = formById(it->first);
          if (actor && rootOf(actor))
            vrNvseRunRefRefNumber(script, reinterpret_cast<void*>(actor), reinterpret_cast<void*>(shader), 0.0f);
          taken++;
          it = g_outlined.erase(it);
        } else {
          ++it;
        }
      }
      for (const auto& w : wanted) {
        if (g_outlined.count(w.first))
          continue;
        uintptr_t actor = formById(w.first);
        if (actor && vrNvseRunRefRefNumber(script, reinterpret_cast<void*>(actor), reinterpret_cast<void*>(shader), 1.0f)) {
          g_outlined[w.first] = w.second;
          given++;
        }
      }
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      if (given || taken || g_outlined.size() != g_outlineSaid) {
        g_outlineSaid = uint32_t(g_outlined.size());
        Logger::info(str::format("VR: PvP: contorno dos aliados (efeito ", std::hex, g_outlineShader, std::dec, "): ", g_outlined.size(),
          " com contorno (+", given, " -", taken, "), checagem ", ms, " ms"));
      }
      g_outlineJob = false;
    }

    // ---- Painting ----

    // An "x" of four arms with a gap in the middle (the shooters' hit marker), in a size x size square
    void paintCross(VrPaintList& list, float size, float gap, float thick, const VrColour& colour) {
      float c = 0.5f * size, reach = 0.5f * size - 2.0f;
      const float dirs[4][2] = { { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 } };
      for (const auto& d : dirs) {
        float ux = d[0] * 0.7071f, uy = d[1] * 0.7071f, px = -uy * 0.5f * thick, py = ux * 0.5f * thick;
        float ax = c + ux * gap, ay = c + uy * gap, bx = c + ux * reach, by = c + uy * reach;
        list.fillTriangle(ax + px, ay + py, bx + px, by + py, bx - px, by - py, colour);
        list.fillTriangle(ax + px, ay + py, bx - px, by - py, ax - px, ay - py, colour);
      }
    }

    constexpr uint32_t MarkerSize = 128, CardWidth = 640, CardHeight = 300, TagWidth = 512, TagHeight = 160;

  }


  void vrPvpFeedbackConfigure(bool hitMarkers, float volume, bool deathCam, bool teamOutline, uint32_t outlineShader) {
    g_hitMarkers = hitMarkers;
    g_volume = std::clamp(volume, 0.0f, 1.0f);
    g_deathCam = deathCam;
    g_teamOutline = teamOutline;
    g_outlineShader = outlineShader ? outlineShader : 0x146;
    Logger::info(str::format("VR: PvP: marcadores de acerto/abate ", hitMarkers ? "ligados" : "desligados", " (d3d9.vrPvpHitMarkers, volume ", g_volume,
      "); camera da morte ", deathCam ? "ligada" : "desligada", " (d3d9.vrPvpDeathCam); contorno dos aliados ", teamOutline ? "ligado" : "desligado",
      " (d3d9.vrPvpTeamOutline, efeito 0x", std::hex, g_outlineShader, std::dec, ")"));
  }


  void vrPvpFeedbackHit(uintptr_t actor, const uint8_t* hitData) {
    if (!g_hitMarkers || !hitData || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(hitData), HitDataImpactAt + sizeof(VrVector3)))
      return;
    uintptr_t target = *reinterpret_cast<const uintptr_t*>(hitData + HitDataTarget);
    target = target ? target : actor;
    uintptr_t shooter = *reinterpret_cast<const uintptr_t*>(hitData + HitDataShooter);
    uintptr_t pc = gamePlayer();
    if (!target || target == pc || !shooter || !(shooter == pc || vrNvcoopIsOwnedShooter(formIdOf(shooter))))
      return;

    VrMatchSnapshot snapshot;
    if (!vrNetMatchSnapshot(snapshot) || snapshot.phase != VrMatchPhase::Active)
      return;
    const VrMatchPlayer* row = rowOfActor(snapshot, target);
    const VrMatchPlayer* me = rowOf(snapshot, vrNetMatchLocalId(), false);
    if (!row || !me || row->joining || (vrMatchTeamMode(snapshot.mode) && row->team == me->team))
      return;

    int32_t part = *reinterpret_cast<const int32_t*>(hitData + HitDataPart);
    VrVector3 at = *reinterpret_cast<const VrVector3*>(hitData + HitDataImpactAt);

    // 17/11 (d3d9.vrPvpBackstab): a blade's blow (no projectile; a knife, not a blunt weapon nor the fists) from within 60
    // degrees of his back kills at once: NVCoop v23 does it in the game that owns him, crediting us; the host counts it
    VrVector3 touched;
    bool blade = !*reinterpret_cast<const uintptr_t*>(hitData + 0x08) && vrMeleeDealingAt(touched) && !vrMeleeWeaponIsBlunt() && !vrMeleeBothFists();
    if (g_backstab && blade && VrGameMemory::readable(target + 0x24, 24) && VrGameMemory::readable(pc + VrGame::RefLocation, 12)) {
      float heading = rd<float>(target, 0x2C);
      VrVector3 victimAt = rd<VrVector3>(target, VrGame::RefLocation), us = rd<VrVector3>(pc, VrGame::RefLocation);
      float dx = us.x - victimAt.x, dy = us.y - victimAt.y, len = std::sqrt(dx * dx + dy * dy);
      float facing = len > 1e-3f ? (std::sin(heading) * dx + std::cos(heading) * dy) / len : 1.0f;
      if (facing < -0.5f) {
        uint64_t t = nowMs();
        if (t - g_backstabLastMs > 1500) {
          g_backstabLastMs = t;
          uint32_t ref = formIdOf(target);
          bool done = vrNvcoopPvpBackstab(ref);
          Logger::info(str::format("VR: PvP: PELAS COSTAS: faca em ", row->bot ? "bot " : "jogador ", uint32_t(row->id), " (", std::acos(std::clamp(-facing, -1.0f, 1.0f)) * 57.29578f,
            " graus das costas): ", done ? "NVCoop matou" : "NVCoop < 23: golpe normal"));
          if (done) {
            vrNetMatchBackstab(row->id);
            std::lock_guard<std::mutex> lock(g_lock);
            g_events.backstabs++;
          }
        }
      }
    }

    std::lock_guard<std::mutex> lock(g_lock);
    g_events.hits++;
    g_events.hitMs = nowMs();
    g_events.hitAt = at;
    g_events.hitHead = part == 1 || part == 2 || part == 13;
  }


  void vrPvpFeedbackBackstabConfigure(bool on) {
    g_backstab = on;
    Logger::info(str::format("VR: PvP: faca pelas costas mata ", on ? "ligado" : "desligado", " (d3d9.vrPvpBackstab; NVCoop API 23)"));
  }

  void vrPvpFeedbackWhizConfigure(bool on) {
    g_whiz = on;
    Logger::info(str::format("VR: PvP: zumbido de bala perto da cabeca ", on ? "ligado" : "desligado", " (d3d9.vrPvpBulletWhiz; o FXBulletWhiz do jogo)"));
  }

  void vrPvpFeedbackShot(uintptr_t shooter, const VrVector3& from, const VrVector3& way) {
    if (!g_whiz || !g_whizMatch.load() || !shooter)
      return;
    std::lock_guard<std::mutex> lock(g_shotLock);
    if (g_shots.size() < 64)
      g_shots.push_back({ shooter, from, way });
  }

  void vrPvpFeedbackKill(uint8_t killer, uint8_t victim, const std::string& killerName, const std::string& weapon) {
    uint8_t self = vrNetMatchLocalId();
    if (self == 0xFF || killer == victim)
      return;
    std::lock_guard<std::mutex> lock(g_lock);
    uint64_t t = nowMs();
    if (killer == self) {
      g_events.kills++;
      g_events.killMs = t;
      g_events.killHead = g_events.hitHead && t - g_events.hitMs < 1500;
    }
    if (victim == self) {
      g_events.deaths++;
      g_events.deathMs = t;
      g_events.killer = killer;
      g_events.killerName = killerName;
      g_events.weapon = weapon;
    }
  }


  VrPvpFeedback::VrPvpFeedback(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_images(images), m_markerList(MarkerSize, MarkerSize), m_cardList(CardWidth, CardHeight), m_tagList(TagWidth, TagHeight),
    m_zoneList(512, 512), m_zoneLabelList(512, 160), m_flagList(256, 512), m_baseList(512, 512), m_glowList(256, 256) {
    m_glow[0] = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpGlow1);
    m_glow[1] = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpGlow2);
    m_glow[2] = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpGlow3);
    m_flag[0] = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpFlagNcr);
    m_flag[1] = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpFlagLegion);
    m_base[0] = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpBaseNcr);
    m_base[1] = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpBaseLegion);
    m_zone      = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpZone);
    m_zoneLabel = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpZoneLabel);
    m_marker = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpMarker);
    m_card   = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpDeathCard);
    m_tag    = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PvpKillerTag);
  }


  bool vrPvpFeedbackRoundAccuracy(uint32_t& shots, uint32_t& hits) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_accLive) {
      shots = vrPlayerProjectileCount() - g_accShots0;
      hits = g_events.hits - g_accHits0;
    } else {
      shots = g_accShots;
      hits = g_accHits;
    }
    return g_accRound != 0;
  }


  void VrPvpFeedback::hide() {
    if (m_marker->shown()) m_marker->hide();
    if (m_card->shown()) m_card->hide();
    if (m_tag->shown()) m_tag->hide();
    if (m_zone->shown()) m_zone->hide();
    if (m_zoneLabel->shown()) m_zoneLabel->hide();
    for (int t = 0; t < 2; t++) {
      if (m_flag[t]->shown()) m_flag[t]->hide();
      if (m_base[t]->shown()) m_base[t]->hide();
    }
    for (int g = 0; g < 3; g++) {
      if (m_glow[g]->shown()) m_glow[g]->hide();
    }
    m_deathStart = 0;
  }


  // 17/11 (user: "a soft spawn-protection glow on his body"): while another player's spawn protection is on (his pose says so, vrNetProtectedGlows), a soft
  // glow in his team's colour round his chest, a panel facing us; teammates only (a panel is seen through walls: an enemy's would give him away); off the moment
  // his protection ends (his pose stops saying it)
  void VrPvpFeedback::updateGlow(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking) {
    VrNetGlow glows[3];
    uint32_t count = 0;
    VrMatchSnapshot snapshot;

    if (vrNetMatchSnapshot(snapshot) && snapshot.phase == VrMatchPhase::Active && vrMatchTeamMode(snapshot.mode)) {
      VrNetGlow all[8];
      uint32_t found = vrNetProtectedGlows(all, 8);
      VrMatchTeam mine = VrMatchTeam::None;

      for (uint32_t i = 0; i < snapshot.playerCount; i++) {
        if (!snapshot.players[i].bot && snapshot.players[i].id == vrNetMatchLocalId())
          mine = snapshot.players[i].team;
      }

      for (uint32_t g = 0; g < found && count < 3; g++) {
        for (uint32_t i = 0; i < snapshot.playerCount; i++) {
          if (!snapshot.players[i].bot && snapshot.players[i].id == all[g].id && snapshot.players[i].team == mine && mine != VrMatchTeam::None) {
            glows[count++] = all[g];
            break;
          }
        }
      }
    }

    const double seconds = double(nowMs()) / 1000.0;

    for (uint32_t g = 0; g < 3; g++) {
      if (g >= count) {
        if (m_glow[g]->shown()) m_glow[g]->hide();
        m_glowDrawn[g].clear();
        continue;
      }

      VrVector3 at = toTracking(glows[g].chest);

      if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) {
        if (m_glow[g]->shown()) m_glow[g]->hide();
        continue;
      }

      // The team's colour (NCR blue, Legion red, as the flags), concentric rings fading out: a soft round glow
      VrMatchTeam team = VrMatchTeam::None;

      for (uint32_t i = 0; i < snapshot.playerCount; i++) {
        if (!snapshot.players[i].bot && snapshot.players[i].id == glows[g].id)
          team = snapshot.players[i].team;
      }

      const bool legion = team == VrMatchTeam::Legion;
      const std::string key = legion ? "L" : "N";

      if (m_glowDrawn[g] != key) {
        const VrColour base = legion ? VrColour { 1.0f, 0.3f, 0.2f, 1.0f } : VrColour { 0.35f, 0.6f, 1.0f, 1.0f };
        m_glowList.clear();

        for (int ring = 0; ring < 16; ring++) {
          float outer = 126.0f - float(ring) * 7.0f;
          float inner = outer - 7.5f;
          m_glowList.fillSector(128.0f, 128.0f, std::max(inner, 0.0f), outer, 0.0f, 6.2831853f, base.faded(0.03f + 0.012f * float(ring)));
        }

        if (m_glow[g]->paint(m_glowList))
          m_glowDrawn[g] = key;
      }

      float pulse = 0.5f + 0.5f * float(std::sin(seconds * 5.0));
      VrPose pose = vrComputePanelPoseTowards(head, at, vrLength(at - head.position), 0.3f);
      pose.position = at;
      m_glow[g]->show(pose, 0.95f + 0.1f * pulse);
    }

    if (count != m_glowSaid) {
      m_glowSaid = count;
      Logger::info(str::format("VR: PvP: spawn protection glow: ", count, " teammate(s) glowing (drawn from his pose's flag; teammates only)"));
    }
  }


  bool VrPvpFeedback::deathCamBusy() const {
    return g_deathCam && m_deathStart && nowMs() - m_deathStart < 2500;
  }


  // 16/11 King of the Hill: a ring flat on the ground at the zone (its radius), the holder's colour (NCR blue, Legion red,
  // contested amber, free white), and a label over its middle facing us. Overlays: seen through walls too (a marker)
  void VrPvpFeedback::updateZone(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking, bool english) {
    VrNetKoth koth;
    const VrPaintFont* font = m_images.font();
    if (!vrNetPvpKoth(koth) || !font) {
      if (m_zone->shown()) m_zone->hide();
      if (m_zoneLabel->shown()) m_zoneLabel->hide();
      return;
    }
    const VrColour colour = koth.holder == 1 ? VrColour { 0.3f, 0.55f, 1.0f, 0.85f } : koth.holder == 2 ? VrColour { 1.0f, 0.25f, 0.2f, 0.85f }
                          : koth.holder == 3 ? VrColour { 1.0f, 0.78f, 0.2f, 0.85f } : VrColour { 1.0f, 1.0f, 1.0f, 0.6f };
    std::string key = str::format(uint32_t(koth.holder));
    if (m_zoneDrawn != key) {
      m_zoneList.clear();
      m_zoneList.fillSector(256.0f, 256.0f, 236.0f, 252.0f, 0.0f, 6.2831853f, colour);
      m_zoneList.fillSector(256.0f, 256.0f, 0.0f, 236.0f, 0.0f, 6.2831853f, colour.faded(0.12f));
      if (m_zone->paint(m_zoneList))
        m_zoneDrawn = key;
    }
    VrVector3 centre = toTracking(koth.at + VrVector3 { 0.0f, 0.0f, 0.06f * VrGameUnitsPerMetre });
    float radius = koth.radius / VrGameUnitsPerMetre;
    if (!std::isfinite(centre.x) || !std::isfinite(radius) || radius <= 0.0f) {
      m_zone->hide();
      return;
    }
    // Flat: the panel's +Z (its face) turned up (-90 degrees about X)
    VrPose flat;
    flat.position = centre;
    flat.orientation = VrQuaternion { -0.70710678f, 0.0f, 0.0f, 0.70710678f };
    m_zone->show(flat, 2.0f * radius);

    std::string holder = koth.holder == 1 ? "NCR" : koth.holder == 2 ? "LEGIAO" : koth.holder == 3 ? (english ? "CONTESTED" : "DISPUTADA") : (english ? "FREE" : "LIVRE");
    std::string labelKey = str::format(holder, "|", uint32_t(koth.presence[0]), "|", uint32_t(koth.presence[1]), "|", koth.secondsLeft);
    if (m_zoneLabelDrawn != labelKey) {
      float w = 512.0f, h = 160.0f;
      m_zoneLabelList.clear();
      m_zoneLabelList.fillRoundedRect(8.0f, 8.0f, w - 8.0f, h - 8.0f, 30.0f, VrColour { 0.0f, 0.0f, 0.0f, 0.6f });
      m_zoneLabelList.drawTextBlock(*font, str::format(english ? "ZONE: " : "ZONA: ", holder), 0.5f * w, 0.36f * h, w - 40.0f, 1.6f, 0.7f, 1, colour);
      m_zoneLabelList.drawTextBlock(*font, str::format("NCR ", uint32_t(koth.presence[0]), "  x  ", uint32_t(koth.presence[1]), english ? " LEGION  -  " : " LEGIAO  -  ",
        koth.secondsLeft, " S"), 0.5f * w, 0.72f * h, w - 40.0f, 1.1f, 0.6f, 1, VrColour { 1.0f, 1.0f, 1.0f, 0.9f });
      if (m_zoneLabel->paint(m_zoneLabelList))
        m_zoneLabelDrawn = labelKey;
    }
    VrVector3 top = centre + VrVector3 { 0.0f, 3.0f, 0.0f };
    float distance = vrLength(top - head.position);
    float width = std::clamp(0.04f * distance, 0.6f, 3.0f);
    VrPose pose = vrComputePanelPoseTowards(head, top, distance, 1.05f);
    pose.position = top;
    m_zoneLabel->show(pose, width);
  }

  // 17/11 Capture the Flag (NVCoop v24): each flag upright where it is (at the carrier's place when carried; ours in
  // our hand), each base a ring on the ground, team colours (NCR blue, Legion red). A grip pressed with the hand within
  // 0.6 m of a flag touches it (the host takes the enemy's flag into our hand or returns our own dropped one)
  void VrPvpFeedback::updateCtf(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking, bool english,
                                const VrPose* hands[2], const bool grips[2]) {
    VrNetCtf ctf;
    if (!vrNetPvpCtf(ctf)) {
      for (int t = 0; t < 2; t++) {
        if (m_flag[t]->shown()) m_flag[t]->hide();
        if (m_base[t]->shown()) m_base[t]->hide();
      }
      return;
    }
    const VrColour colours[2] = { VrColour { 0.3f, 0.55f, 1.0f, 0.95f }, VrColour { 1.0f, 0.25f, 0.2f, 0.95f } };
    const uint8_t self = vrNetMatchLocalId();
    for (int t = 0; t < 2; t++) {
      std::string key = str::format(uint32_t(ctf.state[t]));
      if (m_flagDrawn[t] != key) {
        m_flagList.clear();
        m_flagList.fillRect(20.0f, 20.0f, 34.0f, 500.0f, VrColour { 0.85f, 0.85f, 0.85f, 1.0f });          // the pole
        m_flagList.fillTriangle(34.0f, 24.0f, 240.0f, 110.0f, 34.0f, 200.0f, colours[t]);                     // the cloth
        if (ctf.state[t] == 2)
          m_flagList.fillRect(34.0f, 210.0f, 230.0f, 230.0f, VrColour { 1.0f, 1.0f, 1.0f, 0.6f });            // dropped: a bar
        if (m_flag[t]->paint(m_flagList))
          m_flagDrawn[t] = key;
      }
      // Carried by us: in the hand that took it (the right one when unknown)
      VrVector3 at = toTracking(ctf.flag[t]);
      bool ours = ctf.state[t] == 1 && ctf.carrier[t] == self && hands;
      // 17/11: carried by another player: in his hand as we draw him (vrNetPvpCtf puts his hand's place in flag[])
      const bool inHand = !ours && ctf.state[t] == 1 && ctf.inHand[t];
      if (ours && hands[1])
        at = hands[1]->position + VrVector3 { 0.0f, 0.35f, 0.0f };
      else if (inHand)
        at = at + VrVector3 { 0.0f, 0.35f, 0.0f };
      else if (ctf.state[t] != 1)
        at = at + VrVector3 { 0.0f, 0.6f, 0.0f };
      else
        at = at + VrVector3 { 0.0f, 2.1f, 0.0f };   // over the carrier's head
      if (std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z)) {
        VrPose pose = vrComputePanelPoseTowards(head, at, vrLength(at - head.position), 0.3f);
        pose.position = at;
        m_flag[t]->show(pose, (ours || inHand) ? 0.35f : 0.6f);
      }

      // The base: a ring in the team's colour
      std::string baseKey = str::format(t);
      if (m_baseDrawn[t] != baseKey) {
        m_baseList.clear();
        m_baseList.fillSector(256.0f, 256.0f, 226.0f, 252.0f, 0.0f, 6.2831853f, colours[t]);
        m_baseList.fillSector(256.0f, 256.0f, 0.0f, 226.0f, 0.0f, 6.2831853f, colours[t].faded(0.12f));
        if (m_base[t]->paint(m_baseList))
          m_baseDrawn[t] = baseKey;
      }
      VrVector3 home = toTracking(ctf.home[t] + VrVector3 { 0.0f, 0.0f, 0.06f * VrGameUnitsPerMetre });
      if (std::isfinite(home.x)) {
        VrPose flat;
        flat.position = home;
        flat.orientation = VrQuaternion { -0.70710678f, 0.0f, 0.0f, 0.70710678f };
        m_base[t]->show(flat, 3.0f);
      }

      // A grip at a flag that is not carried, or at the enemy's at their base: touched
      if (hands && grips && ctf.state[t] != 1) {
        VrVector3 flagAt = toTracking(ctf.flag[t]) + VrVector3 { 0.0f, 0.6f, 0.0f };
        for (int h = 0; h < 2; h++) {
          bool press = grips[h] && !m_gripWas[h];
          if (press && hands[h] && vrLength(hands[h]->position - flagAt) < 0.8f) {
            Logger::info(str::format("VR: PvP: Bandeira: a mao ", h ? "direita" : "esquerda", " tocou a bandeira da ", t ? "Legiao" : "NCR",
              " (", ctf.state[t] == 2 ? "no chao" : "na base", ")"));
            vrNetPvpCtfTouch(uint8_t(t));
          }
        }
      }
    }
    for (int h = 0; h < 2; h++)
      m_gripWas[h] = grips && grips[h];
  }

  void VrPvpFeedback::update(const VrPose& head, const VrPose* aim, const std::function<VrVector3(const VrVector3&)>& toTracking,
                             bool english, const VrPose* hands[2], const bool grips[2]) {
    updateCtf(head, toTracking, english, hands, grips);
    updateGlow(head, toTracking);

    VrMatchSnapshot snapshot;
    bool active = vrNetMatchSnapshot(snapshot) && snapshot.phase == VrMatchPhase::Active;
    uint64_t now = nowMs();

    // 17/11 bullet whiz: an enemy's round passing within 1 m of our head (not a hit: over 15 cm), the game's FXBulletWhiz at
    // the point it passed (3D: heard from its side); one every 120 ms at most
    g_whizMatch = active && g_whiz;
    {
      std::vector<ShotSeen> shots;
      {
        std::lock_guard<std::mutex> lock(g_shotLock);
        shots.swap(g_shots);
      }
      uintptr_t pc = gamePlayer();
      if (active && pc && !shots.empty() && VrGameMemory::readable(pc + VrGame::RefLocation, sizeof(VrVector3))) {
        const float u = VrGameUnitsPerMetre;
        VrVector3 headAt = rd<VrVector3>(pc, VrGame::RefLocation) + VrVector3 { 0.0f, 0.0f, 1.6f * u };
        const VrMatchPlayer* me = rowOf(snapshot, vrNetMatchLocalId(), false);
        static const uint8_t* whiz = vrFindGameSound("FXBulletWhiz");
        for (const ShotSeen& shot : shots) {
          float length = vrLength(shot.way);
          if (!whiz || length < 1e-4f || !std::isfinite(length))
            continue;
          VrVector3 way = shot.way * (1.0f / length);
          float t = vrDot(headAt - shot.from, way);
          if (t < 1.0f * u || t > 200.0f * u)
            continue;
          VrVector3 passAt = shot.from + way * t;
          float d = vrLength(passAt - headAt);
          if (d < 0.15f * u || d > 1.0f * u)
            continue;
          const VrMatchPlayer* row = rowOfActor(snapshot, shot.shooter);
          bool enemy = row && me && !(vrMatchTeamMode(snapshot.mode) && row->team == me->team);
          if (!enemy || now - g_whizLastMs < 120)
            continue;
          g_whizLastMs = now;
          int32_t id = vrPlayGameSound(whiz, VrGame::SoundFlag3D | VrGame::SoundFlagOneShot, passAt, 1.0f, 1.0f);
          if (g_whizLogs++ < 10)
            Logger::info(str::format("VR: PvP: zumbido: tiro de ", row->bot ? "bot " : "jogador ", uint32_t(row->id), " passou a ", d / u * 100.0f,
              " cm da cabeca, ", t / u, " m do cano (", id >= 0 ? "FXBulletWhiz tocado" : "som NAO tocado", ")"));
        }
      }
    }

    // The round's accuracy: started with a new active round, frozen when it is not active any more
    {
      std::lock_guard<std::mutex> lock(g_lock);
      if (active && (!g_accLive || g_accRound != snapshot.roundId)) {
        g_accLive = true;
        g_accRound = snapshot.roundId;
        g_accShots0 = vrPlayerProjectileCount();
        g_accHits0 = g_events.hits;
      } else if (!active && g_accLive) {
        g_accLive = false;
        g_accShots = vrPlayerProjectileCount() - g_accShots0;
        g_accHits = g_events.hits - g_accHits0;
        Logger::info(str::format("VR: PvP: precisao da rodada ", g_accRound, ": ", g_accHits, " acertos em inimigos / ", g_accShots, " projeteis"));
      }
    }

    // The teammates' outline: checked each second on the main loop (also once more to take it off after the match)
    if (active && !m_warm) {
      m_warm = true;
      if (g_hitMarkers)
        soundInit();
      const VrColour clear = { 0.0f, 0.0f, 0.0f, 0.0f };
      m_markerList.clear();
      m_cardList.clear();
      m_tagList.clear();
      m_markerList.fillRect(0.0f, 0.0f, 1.0f, 1.0f, clear);
      m_cardList.fillRect(0.0f, 0.0f, 1.0f, 1.0f, clear);
      m_tagList.fillRect(0.0f, 0.0f, 1.0f, 1.0f, clear);
      m_marker->paint(m_markerList);
      m_card->paint(m_cardList);
      m_tag->paint(m_tagList);
      Logger::info("VR: PvP: marcadores/cartao da morte: paineis e sons preparados no inicio da partida");
    }

    uint32_t tick = GetTickCount();
    if ((active || !g_outlined.empty()) && !g_outlineJob && int32_t(tick - m_outlineAt) >= 0 && vrNvseAvailable() && vrClimbEnsureLoop()) {
      m_outlineAt = tick + 1000;
      g_outlineJob = true;
      vrNvseRunOnMainLoop([] { outlineJob(); }, "PvP: teammate outline");
    }

    updateZone(head, toTracking, english);

    Events events;
    {
      std::lock_guard<std::mutex> lock(g_lock);
      events = g_events;
    }

    // 17/11: our blade kill from behind: its own sound
    {
      static uint32_t backstabsSeen = 0;
      if (events.backstabs != backstabsSeen) {
        backstabsSeen = events.backstabs;
        playMark(MarkBackstab);
      }
    }

    // ---- Hit / kill marker ----
    if (events.kills != m_killSeen) {
      m_killSeen = events.kills;
      if (g_hitMarkers && active && now - events.killMs < 2000) {
        m_markerKind = events.killHead ? MarkHeadKill : MarkKill;
        m_markerUntil = now + 350;
        m_markerHasWorld = now - events.hitMs < 1500;
        m_markerWorld = events.hitAt;
        playMark(m_markerKind);
      }
    }
    if (events.hits != m_hitSeen) {
      m_hitSeen = events.hits;
      bool killShowing = m_markerUntil > now && m_markerKind == MarkHeadKill;
      if (g_hitMarkers && active && !killShowing) {
        m_markerKind = events.hitHead ? MarkHead : MarkHit;
        m_markerUntil = now + 150;
        m_markerHasWorld = true;
        m_markerWorld = events.hitAt;
        playMark(m_markerKind);
      }
    }

    // 16/11 (user: not an "x" on every hit): the "x" only for the head (hit and kill); the sounds stay for all
    // 17/11 (user: remove the "x" altogether, keep only the sound): never drawn; the sounds above still play
    constexpr bool DrawHitX = false;
    if (DrawHitX && m_markerUntil > now && (m_markerKind == MarkHead || m_markerKind == MarkHeadKill)) {
      std::string key = str::format(m_markerKind);
      if (m_markerDrawn != key) {
        m_markerList.clear();
        const VrColour white = { 1.0f, 1.0f, 1.0f, 0.95f }, amber = { 1.0f, 0.78f, 0.2f, 1.0f }, red = { 1.0f, 0.15f, 0.12f, 1.0f };
        float s = float(MarkerSize);
        bool kill = m_markerKind >= MarkKill;
        const VrColour& colour = m_markerKind == MarkHit ? white : m_markerKind == MarkHead ? amber : red;
        paintCross(m_markerList, kill ? s : 0.72f * s, kill ? 14.0f : 10.0f, kill ? 12.0f : 8.0f, VrColour { 0.0f, 0.0f, 0.0f, 0.5f });
        paintCross(m_markerList, kill ? s - 6.0f : 0.72f * s - 6.0f, kill ? 15.0f : 11.0f, kill ? 8.0f : 5.0f, colour);
        if (m_markerKind == MarkHeadKill)
          paintCross(m_markerList, 0.55f * s, 6.0f, 6.0f, amber);
        if (m_marker->paint(m_markerList))
          m_markerDrawn = key;
      }
      // Where the shot hit, held at a constant angular size (about 2.5 degrees; a kill 4)
      VrVector3 at = m_markerHasWorld ? toTracking(m_markerWorld) : VrVector3 { };
      VrVector3 way = at - head.position;
      float distance = vrLength(way);
      if (!m_markerHasWorld || !std::isfinite(distance) || distance < 0.3f) {
        const VrPose& from = aim ? *aim : head;
        VrVector3 forward = vrRotate(from.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
        at = from.position + forward * 4.0f;
        way = at - head.position;
        distance = vrLength(way);
      }
      // Drawn nearer than the hit when far (an overlay is over the scene anyway): the same look, a steadier picture
      float shown = std::min(distance, 6.0f);
      VrVector3 centre = head.position + way * (shown / std::max(distance, 0.001f));
      float width = shown * (m_markerKind >= MarkKill ? 0.07f : 0.045f);
      VrPose pose = vrComputePanelPoseTowards(head, centre, shown, 1.4f);
      pose.position = centre;
      m_marker->show(pose, width);
    } else if (m_marker->shown()) {
      m_marker->hide();
    }

    // ---- Death cam: the card in front of us and the plate over the killer ----
    bool down = active && vrNvcoopOwnDowned() == 1;
    if (g_deathCam && down && !m_wasDown) {
      m_deathStart = now;
      m_cardPose = vrComputePanelPose(head, 1.3f);
      m_cardPose.position.y += 0.22f;
      Logger::info(str::format("VR: PvP: camera da morte: ", now - events.deathMs < 3000
        ? str::format("abatido por ", events.killerName, " (", events.weapon, ")") : std::string("matador ainda nao conhecido")));
    }
    m_wasDown = down;
    if (!down && m_deathStart && now - m_deathStart > 600)
      m_deathStart = std::min<uint64_t>(m_deathStart, now - 2000);   // got up early: the fade out now

    const VrPaintFont* font = m_images.font();
    uint64_t age = m_deathStart ? now - m_deathStart : UINT64_MAX;
    if (!g_deathCam || !font || age >= 2500) {
      if (m_card->shown()) m_card->hide();
      if (m_tag->shown()) m_tag->hide();
      if (age >= 2500)
        m_deathStart = 0;
      return;
    }

    float alpha = std::min(1.0f, float(age) / 300.0f) * std::min(1.0f, float(2500 - age) / 500.0f);
    int step = std::max(1, int(std::lround(alpha * 8.0f)));
    float a = float(step) / 8.0f;
    bool known = events.deathMs + 3000 > m_deathStart && events.deathMs < m_deathStart + 2500;
    uintptr_t killer = known ? actorOfId(events.killer) : 0;
    VrVector3 killerAt = { };
    bool killerSeen = false;
    if (killer && VrGameMemory::readable(killer, VrGame::RefLocation + sizeof(VrVector3))) {
      VrVector3 feet = rd<VrVector3>(killer, VrGame::RefLocation);
      killerAt = toTracking(feet + VrVector3 { 0.0f, 0.0f, 1.95f * VrGameUnitsPerMetre });
      killerSeen = std::isfinite(killerAt.x) && std::isfinite(killerAt.y) && std::isfinite(killerAt.z);
    }

    // Where he is from us: ahead / left / right / behind and how far
    std::string where;
    float metres = 0.0f;
    if (killerSeen) {
      VrVector3 v = killerAt - head.position;
      v.y = 0.0f;
      metres = vrLength(v);
      VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      VrVector3 right = vrRotate(head.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
      float angle = std::atan2(vrDot(v, right), vrDot(v, forward)) * 57.29578f;
      where = std::fabs(angle) < 35.0f ? (english ? "AHEAD" : "A FRENTE")
            : std::fabs(angle) > 135.0f ? (english ? "BEHIND YOU" : "ATRAS DE VOCE")
            : angle > 0.0f ? (english ? "TO YOUR RIGHT" : "A SUA DIREITA") : (english ? "TO YOUR LEFT" : "A SUA ESQUERDA");
      where = str::format(where, " - ", int(metres + 0.5f), " M");
    }

    std::string name = known ? upper(oneByte(events.killerName)) : std::string(english ? "..." : "...");
    std::string weapon = known && !events.weapon.empty() ? upper(events.weapon) : std::string();
    std::string key = str::format(step, "|", name, "|", weapon, "|", where, "|", english ? 1 : 0);
    if (m_cardDrawn != key) {
      float w = float(CardWidth), h = float(CardHeight);
      m_cardList.clear();
      m_cardList.fillRoundedRect(8.0f, 8.0f, w - 8.0f, h - 8.0f, 26.0f, VrColour { 0.08f, 0.0f, 0.0f, 0.78f }.faded(a));
      m_cardList.drawTextBlock(*font, english ? "KILLED BY" : "ABATIDO POR", 0.5f * w, 0.18f * h, w - 60.0f, 1.3f, 0.6f, 1,
        VrColour { 1.0f, 0.85f, 0.8f, 1.0f }.faded(a));
      m_cardList.drawTextBlock(*font, name, 0.5f * w, 0.42f * h, w - 60.0f, 2.2f, 0.8f, 1, VrColour { 1.0f, 0.25f, 0.2f, 1.0f }.faded(a));
      if (!weapon.empty())
        m_cardList.drawTextBlock(*font, weapon, 0.5f * w, 0.64f * h, w - 60.0f, 1.2f, 0.6f, 1, VrColour { 1.0f, 0.78f, 0.2f, 1.0f }.faded(a));
      if (!where.empty())
        m_cardList.drawTextBlock(*font, where, 0.5f * w, 0.84f * h, w - 60.0f, 1.1f, 0.6f, 1, VrColour { 1.0f, 1.0f, 1.0f, 0.9f }.faded(a));
      if (m_card->paint(m_cardList))
        m_cardDrawn = key;
    }
    m_card->show(m_cardPose, 0.62f);

    if (killerSeen && known) {
      std::string tagKey = str::format(step, "|", name);
      if (m_tagDrawn != tagKey) {
        float w = float(TagWidth), h = float(TagHeight);
        m_tagList.clear();
        m_tagList.fillRoundedRect(16.0f, 8.0f, w - 16.0f, 0.62f * h, 0.2f * h, VrColour { 0.25f, 0.0f, 0.0f, 0.8f }.faded(a));
        m_tagList.drawTextBlock(*font, name, 0.5f * w, 0.33f * h, w - 64.0f, 1.6f, 0.7f, 1, VrColour { 1.0f, 0.3f, 0.25f, 1.0f }.faded(a));
        m_tagList.fillTriangle(0.5f * w - 26.0f, 0.68f * h, 0.5f * w + 26.0f, 0.68f * h, 0.5f * w, h - 6.0f, VrColour { 1.0f, 0.2f, 0.15f, 1.0f }.faded(a));
        if (m_tag->paint(m_tagList))
          m_tagDrawn = tagKey;
      }
      float distance = vrLength(killerAt - head.position);
      float width = std::clamp(0.035f * distance, 0.35f, 2.0f);
      float height = width * float(TagHeight) / float(TagWidth);
      VrVector3 centre = killerAt + VrVector3 { 0.0f, 0.5f * height, 0.0f };
      VrPose pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), 1.05f);
      pose.position = centre;
      m_tag->show(pose, width);
    } else if (m_tag->shown()) {
      m_tag->hide();
    }
  }

}
