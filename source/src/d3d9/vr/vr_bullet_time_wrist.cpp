// 06/12 d (user: the Wrist Boy add-on, a bullet time made for another VR mod, "native in ours" as a third choice of the VR menu's
// "Camera lenta: modo", "Pulso (Wrist Boy)"): its behaviour REWRITTEN from its readme and ini (its source read only to understand
// what it does: no code, no plugin, no sound file of it). Everything here is the game's own code or ours, proven in fnv-decomp and
// the game's machine code (fnv-re\FalloutNV.mem):
//
//  - the world's speed: the game's global time multiplier, BSTimer::SetGlobalTimeMultiplier 0x00AA4DB0 with "now" (the add-on
//    mode's setter, vr_bullet_time_addon.cpp vrBulletTimeSetGameTime), eased over d3d9.vrBulletTimeWristRampSeconds (0.20 s)
//  - absolute bullet mode (the bullet-time button toggles it, the VR menu's button row): the world at 0.15, or with "time follows
//    motion" (on) at 0.002 standing still up to 0.5 at 2.5 m/s of the head in the game's world (07/12: one point, walking included,
//    as the add-on's game camera) and both hands (against the head), sampled by the game's main loop, at least 0.5 while the right
//    trigger is held and 0.4 s after; it steps aside while the game's own
//    kill camera runs (PlayerCharacter::SetSlowMoCamera 0x0093E530 keeps its timer at the player's +0xE18; PlayerCharacter::
//    Update 0x0093E860 sets the multiplier's target to 0.3 meanwhile, then RestoreGlobalTimeMultiplierCache 0x0093E840 puts back
//    the target cached at 0x011AC3A8) and carries on once it is over
//  - sandevistan: the player's walking at 0.33 of his normal speed while the world crawls, by his speed multiplier alone (SetAV /
//    SetSpeedMult SpeedMult, as our own bullet time's compensation): the game moves him, collisions and all
//  - action points: a full bar lasts 3.0 + 0.6 x Agility s (the max AP: ActorValueOwner's permanent value, vtable +0x1C; Agility
//    10 and ActionPoints 12 by its current value, +0x0C), drained only by motion (deadzone 0.05 m/s, x1 at 1 m/s, at most x2),
//    scaled by the perks' factor of the weapon's cost; each shot costs what V.A.T.S. charges for it with the perks and traits
//    (ActionPoints::GetWeaponAttackActionPoints 0x0066DCE0, __cdecl (weapon), float in ST0: the weapon's AP or its attack's game
//    setting, then BGSEntryPoint 0x28 through 0x005E58F0 on the player), counted from the ammunition (our shot-count fix: the clip
//    dropping, else the player's projectiles); reloads cost nothing; melee is paid by the motion drain only; it ends when the AP
//    run out
//  - wrist slow motion (its own VR menu row "Camera lenta no pulso", any mode): the right hand at our Pip-Boy's wrist SCREEN (not a
//    loot panel) slows the world to 0.25, 0.35 s more after it leaves, with the Pip-Boy's raise / lower sounds
//  - looting at full speed: the loot panel up (the hand pointing at a container or a body) or a game menu: speed 1 meanwhile
//  - sounds: the game's own sound forms played as system sounds that ignore the time scale: BSAudioManager::ProcessSoundUpdates
//    0x00ADDDD0 slows every sound's frequency by the global multiplier (0x011AC3A0, at least 0.25) unless its flags (+0x08) hold
//    0x400000, 0x100000, 0x800, 0x20 (system) or 0x200000 (0x00ADE94E..0x00ADE9B9): real time, never slowed
//  - co-op: time is never slowed with another player; instead the hand at the wrist cuts the hits the player takes by 50 %
//    (Actor::HitMe, the add-on mode's hook: the HitData's health damage +0x14)
//
// Only the game's main loop touches the game; the render thread only reads the controllers and the button.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include <windows.h>

#include "vr_bullet_time.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_sound.h"
#include "vr_manual_reload.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_weapon_drawn.h"
#include "vr_weapon_hand.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  float vrBulletTimePlayerAp();                 // vr_bullet_time.cpp
  void  vrBulletTimeChargeAp(float points);     // vr_bullet_time.cpp
  bool  vrNetHasPeers();                        // vr_net.cpp

  namespace {

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    VrBulletTimeWristConfig g_cfg;
    std::atomic<bool> g_row = { false };

    // ---- what the render thread sees (taken on the game's main loop) -------------------------------------------------
    std::atomic<bool>      g_handAt    = { false };   // the right hand at the wrist's screen now
    std::atomic<bool>      g_looting   = { false };   // the loot panel up or a game menu
    std::atomic<bool>      g_inGame    = { false };
    std::atomic<bool>      g_firing    = { false };   // the right trigger held
    std::atomic<bool>      g_playing   = { false };   // 07/12: in the game or with our Pip-Boy up (the world runs under it)
    std::atomic<uint32_t>  g_toggles   = { 0 };       // presses of the button that switch absolute bullet mode

    // 07/12 (the add-on's source, its motion): the latest head and hands, sampled by the game's main loop as it samples the
    // game camera and the controller poses; the head in the game's world (units), each hand against the head in the room (metres)
    struct MotionSample {
      bool      head = false;
      VrVector3 headWorld = { };
      bool      hand[2] = { false, false };
      VrVector3 rel[2] = { };
      uint32_t  recentres = 0;
    };

    std::mutex   g_sampleLock;
    MotionSample g_sample;
    std::atomic<float>     g_defence   = { 1.0f };    // co-op: the share of a hit's health damage the player takes

    ULONGLONG nowMs() {
      return GetTickCount64();
    }

    // ---- the game ------------------------------------------------------------------------------------------------------
    constexpr uintptr_t TimeCurrent         = 0x011AC3A0;
    constexpr uintptr_t TimeTarget          = 0x011AC3A4;
    constexpr uintptr_t TimeCache           = 0x011AC3A8;
    constexpr uintptr_t KillCameraTimer     = 0xE18;
    constexpr uintptr_t AttackActionPoints  = 0x0066DCE0;
    constexpr uint8_t   AttackActionPointsPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x83, 0x7D, 0x08, 0x00 };
    constexpr uint32_t  AvAgility           = 10;
    constexpr uint32_t  HitHealth           = 0x14;

    using GetAvFloatFn = float (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);
    using GetAvIntFn   = int   (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, 4) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    bool loading() {
      return VrGameMemory::readable(VrGame::LoadingMenu, 4) && rd<uintptr_t>(VrGame::LoadingMenu, 0);
    }

    float timeNow() {
      return VrGameMemory::readable(TimeCurrent, 12) ? rd<float>(TimeCurrent, 0) : 1.0f;
    }

    float timeTarget() {
      return VrGameMemory::readable(TimeCurrent, 12) ? rd<float>(TimeTarget, 0) : 1.0f;
    }

    float killCamera(uintptr_t pc) {
      return pc && VrGameMemory::readable(pc + KillCameraTimer, 4) ? rd<float>(pc, KillCameraTimer) : 0.0f;
    }

    bool alive(uintptr_t pc) {
      return pc && VrGameMemory::readable(pc + VrGame::ActorLifeState, 4) && rd<uint32_t>(pc, VrGame::ActorLifeState) == 0;
    }

    // ActorValueOwner (the actor's +0xA4): the full value ("healing stops at", +0x1C); 07/12 the current whole one at +0x08 (readRate)
    int avFull(uintptr_t pc, uint32_t index) {
      uintptr_t values = pc + VrGame::ActorValueOwnerBase;
      uintptr_t table = rd<uintptr_t>(values, 0);
      return reinterpret_cast<GetAvIntFn>(rd<uintptr_t>(table, VrGame::AvOwnerPermanentIntSlot))(values, nullptr, index);
    }

    // What V.A.T.S. charges for one attack of the weapon, with the player's perks and traits (0 unknown)
    float attackCost(uintptr_t weapon, bool* known = nullptr) {
      static int found = -1;

      if (found < 0) {
        found = VrGameMemory::matches(AttackActionPoints, AttackActionPointsPrologue, sizeof(AttackActionPointsPrologue)) ? 1 : 0;
        Logger::info(found ? "VR: Bullet time (Pulso): a shot's AP as V.A.T.S. charges it, perks and traits included (0x0066DCE0)"
                           : "VR: Bullet time (Pulso): the game's V.A.T.S. AP cost (0x0066DCE0) not where expected, shots cost nothing");
      }

      if (found <= 0)
        return 0.0f;

      if (known)
        *known = true;

      float cost = reinterpret_cast<float (__cdecl*)(uintptr_t)>(AttackActionPoints)(weapon);
      return std::isfinite(cost) && cost >= 0.0f && cost < 10000.0f ? cost : 0.0f;
    }

    // ---- sounds: the game's own, real time -----------------------------------------------------------------------------
    // 07/12 (the add-on's source): its volume keys, the wrist's on top; the file each form plays logged once (the add-on plays
    // fx\ui\vats\ui_vats_enter/exit.wav and fx\ui\pipboy\ui_pipboy_access_up/down.wav)
    void playSound(const char* editorId, bool wrist) {
      if (!g_cfg.sound)
        return;

      const uint8_t* sound = vrFindGameSound(editorId);
      static uint32_t missing = 0;

      if (!sound) {
        if (missing++ < 5)
          Logger::warn(str::format("VR: Bullet time (Pulso): the game's sound ", editorId, " not found, none played"));
        return;
      }

      static std::string told;

      if (told.find(editorId) == std::string::npos) {
        told += std::string(editorId) + ";";
        Logger::info(str::format("VR: Bullet time (Pulso): sound ", editorId, " plays '", vrGameSoundFile(sound), "' in real time"));
      }

      float volume = std::clamp(g_cfg.soundVolume * (wrist ? g_cfg.wristSoundVolume : 1.0f), 0.0f, 1.0f);
      vrPlayGameSound(sound, VrGame::SoundFlag2D | VrGame::SoundFlagSystem | VrGame::SoundFlagOneShot | VrGame::SoundFlagIgnoreTimescale,
        VrVector3(), volume, 1.0f);
    }

    // ---- the main loop's state -----------------------------------------------------------------------------------------
    struct State {
      bool      abs        = false;   // absolute bullet mode on
      bool      engaged    = false;   // the game's speed is ours
      float     pos        = 1.0f;    // where the ease is
      float     set        = 1.0f;    // what we last set
      bool      instant    = false;
      uint32_t  announced  = 0;       // 0 nothing, 1 wrist, 2 absolute
      ULONGLONG lastWant   = 0;
      ULONGLONG yieldSince = 0;
      ULONGLONG backSince  = 0;
      ULONGLONG fireAt     = 0;
      ULONGLONG absAt      = 0;
      bool      fireSeen   = false;
      bool      foreignSaid = false;
      // 07/12: motion as the add-on measures it: the head in the world (walking included) and both hands against the head
      VrVector3 prevHead   = { };
      VrVector3 prevRel[2] = { };
      bool      haveHead   = false;
      bool      haveHand[2] = { false, false };
      uint32_t  recentres  = 0;
      float     headM      = 0.0f;    // m/s, smoothed
      float     handsM     = 0.0f;
      bool      motionOk   = false;
      float     motion     = 0.0f;
      bool      shotsMelee = false;   // the melee option: an attack running (its start charged once)
      // the stats window: the game's speed reached
      float     winMin     = 1.0f;
      double    winSum     = 0.0;
      uint32_t  winFrames  = 0;
      uint32_t  winStill   = 0;       // frames with the motion inside the deadzone (the add-on: the world at MotionTimeStill)
      double    winStillSum = 0.0;
      // action points
      float     apAcc      = 0.0f;
      float     rate       = 0.0f;
      float     costMult   = 1.0f;
      ULONGLONG rateAt     = 0;
      // shots
      uintptr_t weapon     = 0;
      int32_t   rounds     = -1;
      uint32_t  fired      = 0;
      uint32_t  heldShots  = 0;
      ULONGLONG shotsSince = 0;
      ULONGLONG nextPoll   = 0;
      // the player's speed multiplier (sandevistan)
      bool      fast       = false;
      double    kept       = 100.0;
      float     walkScale  = 1.0f;
      ULONGLONG speedAt    = 0;
      // stats for the log
      float     drained    = 0.0f;
      float     shotAp     = 0.0f;
      uint32_t  shots      = 0;
      ULONGLONG statsAt    = 0;
      uint32_t  runs       = 0;
      // no regeneration
      bool      regenOff   = false;
      double    regenKept  = -1.0;
    } g;

    // ---- sandevistan: the player's speed multiplier --------------------------------------------------------------------
    void* g_getSpeed = nullptr;
    void* g_setSpeed = nullptr;
    void* g_getRegen = nullptr;
    void* g_setRegen = nullptr;

    void compile() {
      static bool made = false;

      if (made)
        return;

      made = true;
      g_getSpeed = vrNvseCompile("ref rWho\nfloat fOld\nBegin Function { rWho }\nset fOld to rWho.GetAV SpeedMult\nSetFunctionValue fOld\nEnd\n");
      g_setSpeed = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iS\nBegin Function { rWho, fA, fB, fC }\n"
        "set iS to fA\nrWho.SetAV SpeedMult iS\nrWho.SetSpeedMult iS\nEnd\n");
      g_getRegen = vrNvseCompile("ref rWho\nfloat fOld\nBegin Function { rWho }\n"
        "set fOld to GetNumericGameSetting \"fActionPointsRestoreRate\"\nSetFunctionValue fOld\nEnd\n");
      g_setRegen = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
        "SetNumericGameSetting \"fActionPointsRestoreRate\" fA\nEnd\n");
      Logger::info(str::format("VR: Bullet time (Pulso): scripts: speed ", g_getSpeed && g_setSpeed ? "ok" : "NOT compiled (no sandevistan)",
        ", AP restore rate ", g_getRegen && g_setRegen ? "ok" : "NOT compiled (regeneration left on)"));
    }

    // scale 1 = his own speed back
    void playerSpeed(uintptr_t pc, float scale, ULONGLONG now, const char* why) {
      if (!g_getSpeed || !g_setSpeed || !pc)
        return;

      bool want = scale > 1.001f || scale < 0.999f;

      if (!want) {
        if (g.fast) {
          vrNvseRunRefNumbers(g_setSpeed, reinterpret_cast<void*>(pc), float(g.kept), 0.0f, 0.0f);
          Logger::info(str::format("VR: Bullet time (Pulso): sandevistan off, the player's speed back to ", g.kept, " (", why, ")"));
          g.fast = false;
          g.walkScale = 1.0f;
        }
        return;
      }

      if (!g.fast) {
        double old = 100.0;

        if (vrNvseNumber(g_getSpeed, reinterpret_cast<void*>(pc), old) && old >= 1.0 && old < 1000.0)
          g.kept = old;

        g.fast = true;
        g.walkScale = 0.0f;
        Logger::info(str::format("VR: Bullet time (Pulso): sandevistan on, the player's speed ", g.kept, " kept (", why, ")"));
      }

      // 07/12 (the add-on scales the walking every frame): a change of 1 % or more, at most every 33 ms
      if (std::fabs(scale - g.walkScale) < 0.01f * std::max(g.walkScale, 0.01f) || now - g.speedAt < 33)
        return;

      g.speedAt = now;
      g.walkScale = scale;
      vrNvseRunRefNumbers(g_setSpeed, reinterpret_cast<void*>(pc), float(g.kept * double(scale)), 0.0f, 0.0f);
    }

    // ---- no action point regeneration (off by default) -----------------------------------------------------------------
    void regen(uintptr_t pc, bool off) {
      off = off && g_cfg.noRegen;

      if (off == g.regenOff || !g_getRegen || !g_setRegen || !pc)
        return;

      if (off) {
        double v = -1.0;

        if (!vrNvseNumber(g_getRegen, reinterpret_cast<void*>(pc), v) || !(v >= 0.0 && v < 100.0)) {
          static bool said = false;

          if (!said) {
            said = true;
            Logger::warn("VR: Bullet time (Pulso): the AP restore rate not read, regeneration left on");
          }
          return;
        }

        g.regenKept = v;
        vrNvseRunRefNumbers(g_setRegen, reinterpret_cast<void*>(pc), 0.0f, 0.0f, 0.0f);
        Logger::info(str::format("VR: Bullet time (Pulso): AP regeneration off (fActionPointsRestoreRate ", v, " -> 0)"));
      } else if (g.regenKept >= 0.0) {
        vrNvseRunRefNumbers(g_setRegen, reinterpret_cast<void*>(pc), float(g.regenKept), 0.0f, 0.0f);
        Logger::info(str::format("VR: Bullet time (Pulso): AP regeneration back (fActionPointsRestoreRate ", g.regenKept, ")"));
      }

      g.regenOff = off;
    }

    // ---- the game's speed ----------------------------------------------------------------------------------------------
    // 07/12: as the game's console command SetGlobalTimeMultiplier (the add-on's way), proven in fnv-re\FalloutNV.mem: its handler
    // 0x005D5560 calls BSTimer::SetGlobalTimeMultiplier 0x00AA4DB0 (timer 0x011F6394) with "now" = 1, then writes its optional second
    // argument (0 when left out) to the audio manager's +0x184 (singleton 0x011F6EF0 from 0x00AD9060, written by 0x005D5610), the flag
    // BSAudioManager::ProcessSoundUpdates reads at 0x00ADDE71: 0 = the game's sounds follow the world's speed (at least 0.25)
    constexpr uintptr_t AudioSoundsIgnoreTime = 0x011F6EF0 + 0x184;

    void setTime(float value) {
      value = std::round(value * 1000.0f) / 1000.0f;

      if (vrBulletTimeSetGameTime(value)) {
        g.set = value;

        if (VrGameMemory::readable(AudioSoundsIgnoreTime, 1) && rd<uint8_t>(AudioSoundsIgnoreTime, 0)) {
          uint8_t zero = 0;
          std::memcpy(reinterpret_cast<void*>(AudioSoundsIgnoreTime), &zero, 1);
          Logger::info("VR: Bullet time (Pulso): the game's sounds follow the world's speed again (audio +0x184 -> 0, as the console's sgtm)");
        }
      }
    }

    bool foreignSpeed(uintptr_t pc) {
      return killCamera(pc) > 0.0f || std::fabs(timeTarget() - g.set) > 0.01f;
    }

    // Given back: 1 (when it is still ours: 07/12, as the add-on, never over a speed the game set, its death or kill camera), the kill
    // camera's cache cleared of our speed
    void release(uintptr_t pc, bool setOne, const char* why) {
      if (g.engaged && setOne && foreignSpeed(pc)) {
        Logger::info(str::format("VR: Bullet time (Pulso): the game's speed ", timeNow(), " (target ", timeTarget(), ") is not ours (", g.set,
          "): left to whoever set it"));
        setOne = false;
      }

      if (g.engaged && setOne)
        setTime(1.0f);

      if (VrGameMemory::readable(TimeCache, 4) && killCamera(pc) <= 0.0f) {
        float cache = rd<float>(TimeCache, 0);

        if (cache > 0.0f && cache < 0.999f) {
          float one = 1.0f;
          std::memcpy(reinterpret_cast<void*>(TimeCache), &one, sizeof(one));
          Logger::info(str::format("VR: Bullet time (Pulso): the kill camera's cached speed ", cache, " -> 1 (ours, left there)"));
        }
      }

      // 08/12 (tempo0812; log 0003-veic 14000-14082): a kill camera begun while our 0.5 ran cached it (RestoreGlobalTimeMultiplierCache
      // 0x0093E840 puts it back when the camera ends); we gave back at 0.3 (camera running, "left to whoever set it"), the cache was left
      // alone (camera > 0) and the camera's end set 0.5 with no owner. Cleared here (the camera's own 0.3 goes on, then 1).
      if (g_cfg.killCacheFix && (g.engaged || g.yieldSince) && VrGameMemory::readable(TimeCache, 4) && killCamera(pc) > 0.0f) {
        float cache = rd<float>(TimeCache, 0);

        if (cache > 0.0f && cache < 0.999f) {
          float one = 1.0f;
          std::memcpy(reinterpret_cast<void*>(TimeCache), &one, sizeof(one));
          Logger::info(str::format("VR: Bullet time (Pulso): the running kill camera had cached our speed ", cache, " -> 1 (it would bring ",
            cache, " back with no owner; d3d9.vrPulsoKillCacheFix)"));
        }
      }

      if (g.engaged)
        Logger::info(str::format("VR: Bullet time (Pulso): the game's speed given back", setOne ? " (1)" : " (left to whoever set it)", ": ", why,
          "; now ", timeNow(), " (target ", timeTarget(), ")"));

      g.engaged    = false;
      g.pos        = 1.0f;
      g.set        = 1.0f;
      g.yieldSince = 0;
      g.backSince  = 0;
      playerSpeed(pc, 1.0f, nowMs(), why);
      regen(pc, false);
    }

    void announce(uint32_t mode) {
      if (mode == g.announced)
        return;

      if (mode == 2)
        playSound("UIVATSEnter", false);
      else if (g.announced == 2)
        playSound("UIVATSExit", false);
      else
        playSound(mode == 1 ? "UIPipBoyAccessUp" : "UIPipBoyAccessDown", true);

      g.announced = mode;
    }

    // 07/12 (the add-on's source): only the button's press jumps straight to the next speed; any other end (AP out, the mode
    // changed...) eases back over the ramp
    void absOff(const char* why, bool instant = false) {
      if (!g.abs)
        return;

      g.abs = false;
      g.instant = g.instant || instant;
      Logger::info(str::format("VR: Bullet time (Pulso): absolute bullet mode OFF (", why, instant ? ", at once" : ", eased", ") after ", float(nowMs() - g.absAt) / 1000.0f,
        " s: ", g.drained, " AP by motion, ", g.shots, " shot(s) ", g.shotAp, " AP; AP now ", vrBulletTimePlayerAp()));
    }

    // ---- action points -------------------------------------------------------------------------------------------------
    // 07/12 (the add-on's source): the drain is on with BaseSeconds / SecondsPerAgility or the fixed ActionPointsPerSecond, never in the test
    bool drainOn() {
      return !g_cfg.testInfiniteAp && (g_cfg.baseSeconds > 0.0f || g_cfg.perAgility > 0.0f || g_cfg.apPerSecond > 0.0f);
    }

    void readRate(uintptr_t pc) {
      // 07/12 (the add-on's source): Agility and the AP as whole numbers (ActorValueOwner +0x08, the current value; +0x1C the full one);
      // unreadable: the fixed rate, else 10 a second; without BaseSeconds / SecondsPerAgility the fixed rate alone
      uintptr_t values = pc + VrGame::ActorValueOwnerBase;
      int agility = reinterpret_cast<GetAvIntFn>(rd<uintptr_t>(rd<uintptr_t>(values, 0), VrGame::AvOwnerIntSlot))(values, nullptr, AvAgility);
      int full = avFull(pc, VrGame::AvActionPoints);
      float seconds = std::max(0.5f, g_cfg.baseSeconds + g_cfg.perAgility * float(agility));

      if (g_cfg.baseSeconds <= 0.0f && g_cfg.perAgility <= 0.0f)
        g.rate = g_cfg.apPerSecond;
      else if (full > 0 && full < 5000 && agility > -50 && agility < 100)
        g.rate = float(full) / seconds;
      else
        g.rate = g_cfg.apPerSecond > 0.0f ? g_cfg.apPerSecond : 10.0f;

      // the perks' factor: what V.A.T.S. charges for the weapon against its own cost (07/12: as the add-on, 0 when it charges nothing)
      int32_t type = -1;
      uintptr_t weapon = reinterpret_cast<uintptr_t>(VrWeaponDrawn::equippedWeapon(type));
      float base = weapon ? vrBulletTimeWeaponBaseAp(weapon) : 0.0f;
      bool known = false;
      float charged = weapon ? attackCost(weapon, &known) : 0.0f;
      float mult = base > 0.5f && known ? std::clamp(charged / base, 0.0f, 4.0f) : 1.0f;

      static uint32_t logs = 0;

      if (logs++ < 20 || std::fabs(mult - g.costMult) > 0.005f)
        Logger::info(str::format("VR: Bullet time (Pulso): AP ", vrBulletTimePlayerAp(), " of ", full, ", Agility ", agility, ": a full bar lasts ",
          seconds, " s (", g.rate, " AP/s at 1 m/s of motion); perks make AP costs x", mult, " (the weapon's ", base, " -> ", charged, ")"));

      g.costMult = mult;
    }

    float motionFactor() {
      if (!g.motionOk)
        return 1.0f;

      float m = std::max(0.0f, g.motion - g_cfg.motionDead);
      return std::clamp(m / std::max(g_cfg.motionFull, 0.01f), g_cfg.motionMin, g_cfg.motionMax);
    }

    // The shots fired since the last poll (the clip dropping, else the player's projectiles), their V.A.T.S. AP
    float shotCost(ULONGLONG now, bool counting) {
      int32_t type = -1;
      uintptr_t weapon = reinterpret_cast<uintptr_t>(VrWeaponDrawn::equippedWeapon(type));
      int32_t rounds = vrPlayerClipRounds();
      uint32_t fired = vrPlayerProjectileCount();
      uint32_t newShots = fired - g.fired;
      g.fired = fired;
      // 07/12 (the add-on's source: shots are counted from the ammunition; a weapon without it - hand-to-hand, melee, thrown, mines:
      // the WEAP animation types 0-2 and 10-13 - is paid by the motion drain only, or with MeleeAttacksCostAP each attack the game
      // starts: the player's action, high process +0x2EC, entering ANIMATION_ACTION 2..6, Attack to AttackThrowAttach, fnv-decomp
      // include/ANIMATION_ACTION.h). An attack already running when the counting starts is not charged
      const bool gun = type >= 3 && type <= 9;
      int32_t action = VrWeaponDrawn::playerAction();
      bool attacking = action >= 2 && action <= 6;

      if (!counting || weapon != g.weapon) {
        g.weapon = weapon;
        g.rounds = rounds;
        g.heldShots = 0;
        g.shotsSince = 0;
        g.shotsMelee = true;
        return 0.0f;
      }

      if (!gun) {
        bool start = attacking && !g.shotsMelee;
        g.shotsMelee = attacking;
        g.heldShots = 0;
        g.shotsSince = 0;
        g.rounds = rounds;

        if (!g_cfg.meleeCost || !start)
          return 0.0f;

        float cost = attackCost(weapon) * g_cfg.shotMult;
        g.shots++;
        g.shotAp += cost;
        static uint32_t meleeLogs = 0;

        if (meleeLogs++ < 30)
          Logger::info(str::format("VR: Bullet time (Pulso): an attack without ammunition (type ", type, "): ", cost, " AP (MeleeAttacksCostAP)"));

        return cost;
      }

      if (newShots && newShots < 1000) {
        g.heldShots += newShots;

        if (!g.shotsSince)
          g.shotsSince = now;
      }

      uint32_t pellets = 1, use = 1;

      if (weapon && VrGameMemory::readable(weapon + 0x102, 0x20)) {
        pellets = std::max<uint32_t>(rd<uint8_t>(weapon, 0x11E), 1);   // projectiles a shot (0x00525B20)
        use     = std::max<uint32_t>(rd<uint8_t>(weapon, 0x102), 1);   // rounds a shot
      }

      uint32_t n = 0;
      const char* how = "";

      if (rounds >= 0 && g.rounds >= 0 && rounds < g.rounds) {
        // the clip dropped (a reload only raises it: free)
        uint32_t used = uint32_t(std::min(g.rounds - rounds, 64));
        n = std::max<uint32_t>(1, (used + use / 2) / use);
        how = "the clip";
        g.heldShots = 0;
        g.shotsSince = 0;
      } else if (g.heldShots > 0 && now - g.shotsSince >= 150) {
        // 06/12 c (our fix: some weapons' clip never reads lower): the shots from the projectiles, 150 ms after them
        n = std::min<uint32_t>((g.heldShots + pellets - 1) / pellets, 32);
        how = "the projectiles";
        g.heldShots = 0;
        g.shotsSince = 0;
      }

      g.rounds = rounds;

      if (!n)
        return 0.0f;

      float per = attackCost(weapon) * g_cfg.shotMult;
      float cost = per * float(n);
      g.shots += n;
      g.shotAp += cost;
      static uint32_t logs = 0;

      if (logs++ < 30)
        Logger::info(str::format("VR: Bullet time (Pulso): ", n, " shot(s) from ", how, ": ", cost, " AP (", per, " a shot, as V.A.T.S. with perks; ",
          use, " round(s), ", pellets, " projectile(s) a shot)"));

      return cost;
    }

  }


  // ---- the add-on mode's file gives these (vr_bullet_time_addon.cpp) ----------------------------------------------------


  void vrBulletTimeWristConfigure(const VrBulletTimeWristConfig& config) {
    g_cfg = config;
    g_row = config.wristRow;
    Logger::info(str::format("VR: Bullet time (Pulso, the Wrist Boy add-on's behaviour): ease ", config.ramp, " s; absolute bullet mode: world ",
      config.absScale, ", walking ", config.absPlayer, " of normal (sandevistan), time follows motion ", config.follow ? "on" : "off", " (still ",
      config.still, ", ", config.moving, " at ", config.fullSpeed, " m/s, firing at least ", config.firing, " + ", config.firingLinger,
      " s); AP: ", config.baseSeconds, " + ", config.perAgility, " x Agility s a bar, motion drain ", config.motionDrain ? "on" : "off", " (deadzone ",
      config.motionDead, ", x1 at ", config.motionFull, " m/s, ", config.motionMin, " to ", config.motionMax, "), shots ", config.shotsCost ? "cost" : "free",
      " (x", config.shotMult, "), ends at 0 AP ", config.endNoAp ? "yes" : "no", ", no regeneration ", config.noRegen ? "yes" : "no",
      "; wrist row ", config.wristRow ? "on" : "off", " (world ", config.wristScale, ", linger ", config.linger, " s, walking ", config.wristPlayer,
      "); loot at full speed ", config.lootFull ? "yes" : "no", "; sounds ", config.sound ? "on" : "off", "; co-op defence ", config.defence ? "on" : "off",
      " (", config.defenceCut * 100.0f, " % less damage at the wrist)"));
    // 07/12 (the audit against the add-on's source)
    Logger::info(str::format("VR: Bullet time (Pulso): as the add-on's source: motion = the head's place in the world (walking included) + both hands ",
      "against the head, measured each pass of the game's main loop and smoothed over 0.15 s; fixed AP/s ", config.apPerSecond, " (with no Agility terms); ",
      "infinite AP test ", config.testInfiniteAp ? "ON" : "off", "; melee/thrown attacks cost AP ", config.meleeCost ? "yes" : "no (motion pays)",
      "; volume ", config.soundVolume, " (wrist x", config.wristSoundVolume, "); sandevistan only above 0.01 of the world's speed; only the button's ",
      "press ends it at once (anything else eases back)"));
  }


  void vrBulletTimeWristSetRow(bool on, const char* source) {
    if (g_row.exchange(on) != on)
      Logger::info(str::format("VR: Bullet time: wrist slow motion ", on ? "ON" : "off", " (", source, ")"));
  }


  bool vrBulletTimeWristRow() {
    return g_row.load();
  }


  // 07/12 (spidy0712): for the hit stop (vr_punch_feel.cpp), read on the game's main loop as g is written
  bool vrBulletTimeWristEngaged() {
    return g.engaged || g.abs;
  }


  bool vrBulletTimeWristDefenceWanted() {
    return g_cfg.defence;
  }


  void vrBulletTimeWristHand(bool atScreen, bool looting) {
    static bool was = false;

    if (atScreen != was) {
      was = atScreen;
      static uint32_t logs = 0;

      if ((g_row.load() || vrBulletTimeMode() == 2) && logs++ < 40)
        Logger::info(str::format("VR: Bullet time (Pulso): the right hand ", atScreen ? "AT" : "away from", " the wrist's screen"));
    }

    g_handAt  = atScreen;
    g_looting = looting;
  }


  void vrBulletTimeWristHead(bool tracked, const VrVector3& world) {
    std::lock_guard<std::mutex> lock(g_sampleLock);
    g_sample.head = tracked && std::isfinite(world.x) && std::isfinite(world.y) && std::isfinite(world.z);
    g_sample.headWorld = world;
  }


  void vrBulletTimeWristFrame(const VrInputState& input, VrGameStateKind state, float dt, bool pressed) {
    static ULONGLONG handSeen = 0;
    ULONGLONG now = nowMs();

    g_inGame = state == VrGameStateKind::InGame;
    g_playing = state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy;
    // 07/12: the right trigger as the game takes it, or as our Pip-Boy takes it (its menu actions)
    g_firing = input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::MenuRightTrigger);

    if (g_handAt.load())
      handSeen = now;

    // The button (absolute bullet mode): not with the hand at the wrist (0.7 s after it), on a loot panel or out of the game
    if (pressed) {
      bool nearWrist = handSeen && now - handSeen < 700;

      if (vrBulletTimeMode() != 2) {
        // only the Pulso mode's
      } else if (nearWrist || g_looting.load() || state != VrGameStateKind::InGame) {
        static uint32_t logs = 0;

        if (logs++ < 20)
          Logger::info(str::format("VR: Bullet time (Pulso): the button left alone (", nearWrist ? "the hand at the wrist" : g_looting.load()
            ? "a loot panel or menu" : "not in the game", ")"));
      } else {
        g_toggles++;
      }
    }

    // 07/12 (the add-on's source): the hands against the head in the room (metres), kept for the game's main loop, which measures
    // the motion at its own pace as the add-on does (before: measured here every drawn frame, the tracking's jitter over a shorter
    // time made the world run faster than the add-on's standing still)
    (void)dt;
    std::lock_guard<std::mutex> lock(g_sampleLock);

    if (input.recentred)
      g_sample.recentres++;

    for (uint32_t h = 0; h < 2; h++) {
      const VrControllerState& c = input.controllers[h];
      g_sample.hand[h] = input.isHeadTracked && c.isActive;

      if (g_sample.hand[h])
        g_sample.rel[h] = c.gripPose.position - input.headPose.position;
    }
  }


  void vrBulletTimeWristOnPlayerHit(uint8_t* hit) {
    float share = g_defence.load();

    if (share >= 0.999f || !hit)
      return;

    uintptr_t h = reinterpret_cast<uintptr_t>(hit);
    float health = rd<float>(h, HitHealth);

    if (!(health > 0.0f))
      return;

    float cut = health * share;
    std::memcpy(reinterpret_cast<void*>(h + HitHealth), &cut, sizeof(cut));
    static std::atomic<uint32_t> logs = { 0 };

    if (logs++ < 30)
      Logger::info(str::format("VR: Bullet time (Pulso): co-op defence: a hit on the player ", health, " -> ", cut, " health (the hand at the wrist)"));
  }


  bool vrBulletTimeWristDefenceOn() {
    return g_defence.load() < 0.999f;
  }


  void vrBulletTimeWristOnMainLoop() {
    static auto lastTime = std::chrono::steady_clock::now();
    auto clockNow = std::chrono::steady_clock::now();
    float dt = std::clamp(std::chrono::duration<float>(clockNow - lastTime).count(), 0.0f, 0.1f);
    lastTime = clockNow;
    ULONGLONG now = nowMs();

    const bool pulso = vrBulletTimeMode() == 2;
    const bool row   = g_row.load();
    uintptr_t pc = player();

    // Nothing to do: no player, loading, or neither the mode nor the row
    if (!pc || loading() || !alive(pc) || (!pulso && !row && !g.engaged && !g.abs && !g.fast)) {
      if (g.abs)
        absOff(!pc ? "no player" : loading() ? "loading" : !alive(pc) ? "the player is dead" : "the mode changed");

      if (g.engaged || g.fast)
        release(pc, true, !pc ? "no player" : loading() ? "loading" : "over");

      // a load or no player: the next player's speed is his save's own (nothing of ours to give back to him)
      if (g.fast && (!pc || loading())) {
        g.fast = false;
        g.walkScale = 1.0f;
        Logger::warn("VR: Bullet time (Pulso): sandevistan dropped with no player / a load (the speed not given back to that player)");
      }

      g.announced = 0;
      g.haveHead = false;
      g.haveHand[0] = g.haveHand[1] = false;
      g_toggles = 0;
      g_defence = 1.0f;
      return;
    }

    compile();
    const bool coop = vrNetHasPeers();
    const bool hand = g_handAt.load();
    const bool inGame = g_inGame.load();

    // Co-op: time never slowed (it would slow every player's world); the hand at the wrist cuts the hits instead
    if (coop) {
      static bool said = false;

      if (!said) {
        said = true;
        Logger::info(str::format("VR: Bullet time (Pulso): another player here: no slow motion; co-op defence ", g_cfg.defence ? "on" : "off"));
      }

      if (g.abs)
        absOff("another player joined");

      if (g.engaged || g.fast)
        release(pc, true, "another player joined");

      if (hand)
        g.lastWant = now;

      bool defend = g_cfg.defence && (pulso || row) && (hand || (g.lastWant && float(now - g.lastWant) < g_cfg.linger * 1000.0f));
      float share = defend ? 1.0f - std::clamp(g_cfg.defenceCut, 0.0f, 0.9f) : 1.0f;

      if ((share < 0.999f) != (g_defence.load() < 0.999f))
        Logger::info(str::format("VR: Bullet time (Pulso): co-op defence ", share < 0.999f ? "ON" : "off", " (hits x", share, ")"));

      g_defence = share;
      uint32_t asked = g_toggles.exchange(0);

      if (asked) {
        static uint32_t logs = 0;

        if (logs++ < 10)
          Logger::info("VR: Bullet time (Pulso): not in co-op (another player's world would not slow); no sound (as the add-on)");
      }

      g.announced = 0;
      return;
    }

    if (g_defence.load() < 0.999f) {
      g_defence = 1.0f;
      Logger::info("VR: Bullet time (Pulso): co-op over: defence off, slow motion available again");
    }

    // 07/12 (the add-on's source, its motion exactly): each pass of the game's main loop, over the real time since the last one,
    // (a) the head: how far it moved in the game's world (the head in the room, walking, anything carrying the player, as one point;
    // the add-on reads the game camera, placed from the headset), (b) each hand: how far it moved against the head in the room;
    // a jump of 2 m or more or faster than 10 m/s (a load, a teleport, a recentre) counts as nothing; the head and the hands each
    // smoothed over about 0.15 s (k = dt / (0.15 + dt)); the motion = head + hands, m/s. No head: no motion (the world at
    // AbsoluteTimeScale, the drain at its plain rate)
    {
      MotionSample s;
      {
        std::lock_guard<std::mutex> lock(g_sampleLock);
        s = g_sample;
      }

      if (s.recentres != g.recentres) {
        g.recentres = s.recentres;
        g.haveHead = false;
        g.haveHand[0] = g.haveHand[1] = false;
      }

      if (dt > 0.0f) {
        if (!s.head) {
          g.motionOk = false;
          g.haveHead = false;
        } else {
          float hs = g.haveHead ? vrLength(s.headWorld - g.prevHead) / VrGameUnitsPerMetre : 0.0f;

          if (hs >= 2.0f || hs / dt > 10.0f)
            hs = 0.0f;

          float hn = 0.0f;

          for (uint32_t h = 0; h < 2; h++) {
            if (!s.hand[h]) {
              g.haveHand[h] = false;
              continue;
            }

            float d = g.haveHand[h] ? vrLength(s.rel[h] - g.prevRel[h]) : 0.0f;

            if (d < 2.0f && d / dt < 10.0f)
              hn += d;

            g.prevRel[h] = s.rel[h];
            g.haveHand[h] = true;
          }

          g.prevHead = s.headWorld;
          g.haveHead = true;
          float k = dt / (0.15f + dt);
          g.headM  += (hs / dt - g.headM) * k;
          g.handsM += (hn / dt - g.handsM) * k;
          g.motion = g.headM + g.handsM;
          g.motionOk = true;
        }
      }
    }

    // The button: absolute bullet mode on / off
    if (!pulso)
      absOff("the mode changed");

    for (uint32_t asked = g_toggles.exchange(0); asked && pulso; asked--) {
      if (g.abs) {
        absOff("the button", true);
        continue;
      }

      float ap = vrBulletTimePlayerAp();
      float cur = timeNow(), target = timeTarget();
      float camera = killCamera(pc);

      // 07/12 (the add-on's source): the AP checked only with a drain on, refusals silent
      if (g_cfg.endNoAp && drainOn() && ap < 1.0f) {
        Logger::info(str::format("VR: Bullet time (Pulso): not started, ", ap, " AP (no sound, as the add-on)"));
      } else if (vrBulletTimeIsActive() || camera > 0.0f || (!g.engaged && (std::fabs(cur - 1.0f) > 0.01f || std::fabs(target - 1.0f) > 0.01f))) {
        Logger::info(str::format("VR: Bullet time (Pulso): not started, the game already runs at ", cur, " (target ", target, camera > 0.0f
          ? str::format(", its kill camera ", camera, " s left") : std::string(), "): theirs, left alone (no sound, as the add-on)"));
      } else {
        g.abs = true;
        g.absAt = now;
        g.drained = g.shotAp = 0.0f;
        g.shots = 0;
        g.rateAt = 0;
        g.apAcc = 0.0f;
        g.runs++;
        g.fireSeen = false;
        Logger::info(str::format("VR: Bullet time (Pulso): absolute bullet mode ON (", g.runs, "), AP ", ap, ", world ", g_cfg.follow
          ? str::format("following motion (", g_cfg.still, " still to ", g_cfg.moving, ")") : str::format("at ", g_cfg.absScale),
          ", walking ", g_cfg.absPlayer, " of normal"));
      }
    }

    // Out of action points
    if (g.abs && g_cfg.endNoAp && drainOn() && vrBulletTimePlayerAp() < 1.0f) {
      absOff("the AP ran out");
    }

    // Wrist slow motion: the hand at the wrist's screen, a little longer after it leaves; never with another bullet time running
    bool want = row && hand && inGame && !vrBulletTimeIsActive();

    if (want)
      g.lastWant = now;

    bool wrist = want || (row && g.lastWant && !vrBulletTimeIsActive() && float(now - g.lastWant) < g_cfg.linger * 1000.0f);
    uint32_t mode = g.abs ? 2 : wrist ? 1 : 0;

    // Our bullet time or the add-on mode's took the game's speed
    if (g.engaged && vrBulletTimeIsActive()) {
      absOff("another bullet time began");
      release(pc, false, "another bullet time began");
      g.announced = 0;
      return;
    }

    if (!g.engaged) {
      if (!mode) {
        // 07/12 (the add-on's source): nothing announced here (its end was announced while it eased back, or it was dropped silently)
        g.foreignSaid = false;
        return;
      }

      float cur = timeNow(), target = timeTarget();

      if (std::fabs(cur - 1.0f) > 0.01f || std::fabs(target - 1.0f) > 0.01f || killCamera(pc) > 0.0f || vrBulletTimeIsActive()) {
        if (!g.foreignSaid) {
          g.foreignSaid = true;
          Logger::info(str::format("VR: Bullet time (Pulso): slow motion wanted, but the game already runs at ", cur, " (target ", target,
            ") - left alone"));
        }

        absOff("the game was already slowed");
        return;
      }

      g.engaged = true;
      g.pos = g.set = 1.0f;
      g.foreignSaid = false;
      Logger::info(str::format("VR: Bullet time (Pulso): slow motion starts (", mode == 2 ? "absolute bullet mode" : "wrist", ")"));
    } else {
      float target = timeTarget(), cur = timeNow();
      float camera = killCamera(pc);
      bool foreign = camera > 0.0f || std::fabs(target - g.set) > 0.01f;

      if (foreign || g.yieldSince) {
        if (mode == 2 && g_cfg.follow) {
          // Time follows motion: step aside while the game's own slow motion lasts (its kill camera), then carry on
          if (!g.yieldSince) {
            g.yieldSince = now;
            g.backSince = 0;
            Logger::info(str::format("VR: Bullet time (Pulso): the game's speed became ", cur, " (target ", target, ") while ours was ", g.set,
              camera > 0.0f ? str::format(" (its kill camera, ", camera, " s)") : std::string(), " - waiting until it is over"));
          }

          // 07/12 (the add-on's source): ours again once the game's speed is back to normal and the wait has lasted 150 ms, or at once
          // when the speed is back to ours; else waiting (up to 15 s), the player's own speed meanwhile
          if (foreign && camera <= 0.0f && cur >= 0.999f && now - g.yieldSince >= 150) {
            Logger::info(str::format("VR: Bullet time (Pulso): the game's speed back to normal (", cur, ") after ", float(now - g.yieldSince) / 1000.0f,
              " s - absolute bullet mode carries on"));
            g.yieldSince = 0;
            g.set = g.pos = cur;
          } else if (!foreign) {
            Logger::info(str::format("VR: Bullet time (Pulso): the game's speed back to ours (", g.set, ") after ", float(now - g.yieldSince) / 1000.0f,
              " s - absolute bullet mode carries on"));
            g.yieldSince = 0;
          } else if (now - g.yieldSince < 15000) {
            playerSpeed(pc, 1.0f, now, "the game's own slow motion");
            return;
          } else {
            Logger::info(str::format("VR: Bullet time (Pulso): the game's speed stayed ", cur, " for 15 s - left to whoever set it"));
            absOff("the game kept its own speed");
            release(pc, false, "the game kept its own speed");
            g.announced = 0;   // 07/12: silently, as the add-on
            return;
          }
        } else {
          absOff("the game's speed changed");
          release(pc, false, str::format("the game's speed became ", cur, " (target ", target, ") while ours was ", g.set).c_str());
          g.announced = 0;     // 07/12: silently, as the add-on (no exit sound)
          return;
        }
      }
    }

    announce(mode);

    // The speed wanted
    float absGoal = g_cfg.absScale;

    // 07/12 (the add-on's source): without the head's place, AbsoluteTimeScale
    if (mode == 2 && g_cfg.follow && g.motionOk) {
      float m = std::max(0.0f, g.motion - g_cfg.motionDead);
      float f = std::min(1.0f, m / std::max(g_cfg.fullSpeed, 0.01f));
      absGoal = g_cfg.still + (g_cfg.moving - g_cfg.still) * f;

      if (g_firing.load()) {
        g.fireAt = now;
        g.fireSeen = true;
      }

      if (g.fireSeen && g_cfg.firing > absGoal && float(now - g.fireAt) <= g_cfg.firingLinger * 1000.0f)
        absGoal = g_cfg.firing;

      // steps of 0.01 (0.001 below 0.05): fewer changes
      absGoal = absGoal >= 0.05f ? std::round(absGoal * 100.0f) / 100.0f : std::round(absGoal * 1000.0f) / 1000.0f;
      absGoal = std::clamp(absGoal, 0.002f, 0.99f);
    }

    float goal = mode == 2 ? absGoal : mode == 1 ? g_cfg.wristScale : 1.0f;
    const bool looting = g_cfg.lootFull && mode && g_looting.load();

    {
      static bool was = false;

      if (looting != was) {
        was = looting;
        Logger::info(str::format("VR: Bullet time (Pulso): looting ", looting ? "begins: normal speed meanwhile" : "over: slow motion resumes"));
      }
    }

    if (looting)
      goal = 1.0f;

    // Ease toward it
    if (g_cfg.ramp <= 0.001f || g.instant) {
      g.pos = goal;
      g.instant = false;
    } else {
      float low = std::min(g_cfg.wristScale, g_cfg.absScale);

      if (g_cfg.follow)
        low = std::min(low, g_cfg.still);

      float step = (1.0f - low) * dt / g_cfg.ramp;
      g.pos = g.pos < goal ? std::min(goal, g.pos + step) : std::max(goal, g.pos - step);
    }

    if ((g.pos == goal && std::fabs(g.set - goal) > 0.0005f) || std::fabs(g.pos - g.set) >= 0.03f)
      setTime(g.pos);

    // Sandevistan: walking at its share of normal while the world runs slower (never slower than the world), in the game only
    {
      float share = mode == 2 ? g_cfg.absPlayer : mode == 1 ? g_cfg.wristPlayer : 0.0f;
      float base = timeNow();
      float scale = 1.0f;

      // 07/12 (the add-on's source): only above 0.01 of the world's speed; below, walking at the world's speed (nearly frozen)
      if (share > 0.0f && goal < 0.999f && base > 0.01f && g_playing.load())
        scale = std::min(200.0f, (mode == 2 && g_cfg.follow ? std::max(base, share) : share) / base);

      playerSpeed(pc, scale, now, mode == 2 ? "absolute bullet mode" : "wrist slow motion");
    }

    // Action points: drained by motion, and by each shot, while absolute bullet mode slows the world (not while looting)
    // 07/12: also with our Pip-Boy up (the add-on's world keeps running at its wrist screen); the drain as its source (drainOn)
    bool paying = mode == 2 && goal < 0.999f && g_playing.load();

    if (paying && drainOn()) {
      if (!g.rateAt || now - g.rateAt >= 1000) {
        g.rateAt = now;
        readRate(pc);
      }

      float factor = g_cfg.motionDrain ? motionFactor() : 1.0f;
      g.apAcc += g.rate * dt * factor * g.costMult;

      if (g.apAcc >= 1.0f) {
        float whole = std::floor(g.apAcc);
        g.apAcc -= whole;
        g.drained += whole;
        vrBulletTimeChargeAp(whole);
      }
    } else if (!mode) {
      g.apAcc = 0.0f;
    }

    regen(pc, paying);

    if (now >= g.nextPoll) {
      g.nextPoll = now + 35;
      float cost = shotCost(now, paying && g_cfg.shotsCost && !g_cfg.testInfiniteAp);

      if (cost > 0.0f)
        vrBulletTimeChargeAp(cost);
    }

    // Now and then, what it does. 07/12: the game's speed reached over the window, and while standing still (the motion within the
    // deadzone: the add-on's world is then at exactly MotionTimeStill)
    if (mode == 2) {
      float cur = timeNow();
      g.winMin = std::min(g.winMin, cur);
      g.winSum += cur;
      g.winFrames++;

      if (g.motionOk && g.motion <= g_cfg.motionDead && !looting && !g_firing.load()) {
        g.winStill++;
        g.winStillSum += cur;
      }
    }

    if (mode && now - g.statsAt >= 2000) {
      g.statsAt = now;
      static uint32_t logs = 0;

      if (logs++ < 150)
        Logger::info(str::format("VR: Bullet time (Pulso): ", mode == 2 ? "absolute" : "wrist", ": motion ", g.motionOk ? g.motion : -1.0f, " m/s (head ",
          g.headM, " in the world, hands ", g.handsM, ") -> world ", goal, " (now ", timeNow(), ")", looting ? " looting" : "",
          mode == 2 && g.winFrames ? str::format("; last 2 s: game speed min ", g.winMin, " avg ", float(g.winSum / g.winFrames), ", standing still ",
            g.winStill, " of ", g.winFrames, " passes", g.winStill ? str::format(" at avg ", float(g.winStillSum / g.winStill)) : std::string(),
            " (the add-on still: ", g_cfg.still, ")") : std::string(),
          "; walking x", g.fast ? g.walkScale : 1.0f, " (speed ", g.fast ? g.kept * double(g.walkScale) : g.kept, "); AP ", vrBulletTimePlayerAp(),
          ", drained ", g.drained, ", shots ", g.shots, " (", g.shotAp, " AP)"));

      g.winMin = 1.0f;
      g.winSum = g.winStillSum = 0.0;
      g.winFrames = g.winStill = 0;
    }

    // Over: the speed eased back to 1, then given back
    if (!mode && g.pos >= 1.0f)
      release(pc, true, "slow motion over");
  }

}
