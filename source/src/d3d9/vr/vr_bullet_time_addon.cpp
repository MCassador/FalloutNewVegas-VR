// 06/12 (user: the Native Bullet Time add-on, made for another VR mod, "native in ours"; then: copied exactly, a menu row to
// choose ours or it): its behaviour REWRITTEN from its documentation and ini only (no code, no plugin, no esp of it; no 1111,
// no JIP LN, no JohnnyGuitar). Everything here is the game's own code, proven in fnv-decomp and the game's machine code:
//
//  - the world's speed (06/12 b, user: "EXACTLY like the mod I gave you"): the game's own global time multiplier at the
//    add-on's 30 % (its ini: "World speed as a percentage of normal", "Check and restore the target speed while active"),
//    set by BSTimer::SetGlobalTimeMultiplier 0x00AA4DB0 (__thiscall on g_timeGlobal 0x011F6394, the value, "now"; it sets
//    0x011AC3A4 target and 0x011AC3A0 now), re-applied by the time guard every 50 ms, 1 again when it ends. BSTimer::Update
//    0x00AA4EE0 multiplies every frame's step by 0x011AC3A0 (fDelta +0x0C; +0x10 the step before it): the whole world,
//    the player, his animations and the bullets in flight slow alike. Our timer's step is not slowed then (vrBulletTimeScale
//    1), nor the player sped up; none of our bullet time's extras (vr_bullet_time.cpp oursOn)
//  - the weapon's V.A.T.S. AP cost as ActionPoints::GetWeaponAttackActionPoints 0x0066DCE0 reckons it before the perks'
//    entry point 40 (Action Point Cost): its own AP when its flag +0x12C & 8 is set (+0x138), else the game setting of its
//    attack action (0x0066DBA0 by its type +0xF4, 0x0066DC70)
//  - the hits: every call of Actor::HitMe 0x0089A760 (6 calls) wrapped; its HitData's health damage +0x14 and limb damage
//    +0x20 (read by HitMe at 0x89AC78 / 0x89AE05 before DamageHealthAndFatigue, vtable +0x338, and the limb's actor value),
//    the part +0x10, the weapon +0x30, the flags +0x58; "unarmed" as HitMe tells it (0x89AA13: the weapon's skill +0x15C is
//    Unarmed 45, or no weapon and no flag 0x2000); a call the game would queue (AILinearTaskThreadManager::ShouldQueue3DTask
//    0x008C7AA0) left alone: its queued run (TaskQueueInterface 0x0087C4DA) is the one changed
//  - the perks' ranks: Actor's GetPerkRank, vtable +0x4A0 (as the HasPerk condition 0x005A4630 calls it)
//  - knock-downs: the game's PushActorAway at force 5 (the strength HitMe's own perk knock-down uses: 0x0089A760's
//    GetKnockbackSpeed(target, 5)); not when the target's process says he is already down (vtable +0x40C)
//  - kills: the player's misc stats People Killed + Creatures Killed (GetPCMiscStat, vanilla)

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "vr_bullet_time.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_manual_reload.h"
#include "vr_module_path.h"
#include "vr_nvse.h"
#include "vr_weapon_drawn.h"
#include "vr_weapon_hand.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  int32_t  vrLoadedPluginIndex(const char* file);   // vr_stereo_renderer.cpp (-2 not loaded, -1 the list not read)
  void     vrBulletTimeChargeAp(float points);      // vr_bullet_time.cpp
  float    vrBulletTimePlayerAp();                  // vr_bullet_time.cpp
  uint32_t vrBulletTimeSlowedSteps();               // vr_bullet_time.cpp

  namespace {

    VrBulletTimeAddonConfig g_cfg;
    std::atomic<uint32_t> g_mode   = { 1 };
    std::atomic<uint32_t> g_button = { 0 };

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    template<typename T>
    void wr(uintptr_t base, uintptr_t offset, const T& value) {
      std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(value));
    }

    uintptr_t playerRef() {
      return VrGameMemory::readable(VrGame::Player, 4) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    bool executable(uintptr_t fn) {
      return fn >= 0x00401000 && fn < 0x01000000;
    }

    void* formById(uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static int found = -1;

      if (found < 0)
        found = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue)) ? 1 : 0;

      return id && found > 0 ? reinterpret_cast<FormByIdFn>(VrGame::FormById)(id) : nullptr;
    }

    // ---- the perks (FalloutNV.esm; Hobbler is Dead Money's) ------------------------------------------------------------

    enum PerkIndex : uint32_t {
      MathWrath, PlasmaSpaz, BeautifulBeatdown, GrimReaper, Gunslinger, Commando, WiredReflexes, Sniper, CenterOfMass,
      Hobbler, ConcentratedFire, ParalyzingPalm, MysteriousStranger, MissFortune, FriendlyHelp, PerkCount
    };

    struct PerkInfo {
      const char* name;
      uint32_t    id;
      bool        deadMoney;
      const char* rename;   // the add-on's new display name (four of them)
    };

    const PerkInfo Perks[PerkCount] = {
      { "Math Wrath",                         0x135EC3, false, nullptr },
      { "Plasma Spaz",                        0x165AEF, false, nullptr },
      { "Beautiful Beatdown",                 0x15EADF, false, nullptr },
      { "Grim Reaper's Sprint",               0x099834, false, nullptr },
      { "Gunslinger",                         0x094EBB, false, nullptr },
      { "Commando",                           0x099828, false, nullptr },
      { "Wired Reflexes",                     0x024D5C, false, nullptr },
      { "Sniper",                             0x031DB4, false, nullptr },
      { "Center of Mass",                     0x165182, false, nullptr },
      { "Hobbler",                            0x011469, true,  nullptr },
      { "Concentrated Fire",                  0x044CAF, false, nullptr },
      { "Toppling Strike (Paralyzing Palm)",  0x044CAA, false, "Toppling Strike" },
      { "Fatal Shot (Mysterious Stranger)",   0x031DBC, false, "Fatal Shot" },
      { "Cruel Fate (Miss Fortune)",          0x137800, false, "Cruel Fate" },
      { "Favor of Fate (Friendly Help)",      0x15EAE3, false, "Favor of Fate" },
    };

    constexpr uint32_t PlasmaSpazListId = 0x165AEE;   // PlasmaSpazWeaponList (FLST)
    constexpr uint32_t FateProcsToAward = 15;
    constexpr uint32_t EffectLogs       = 5;

    void*                 g_perkForm[PerkCount] = { };
    std::atomic<uint32_t> g_rank[PerkCount];
    std::atomic<uint32_t> g_effects[PerkCount];   // effects applied (this session)

    uint32_t rank(uint32_t perk) {
      return g_rank[perk].load();
    }

    // The first few of each perk's effects logged; the rest counted ('VR: Stats bullet_time:')
    bool firstFew(uint32_t perk) {
      return ++g_effects[perk] <= EffectLogs;
    }

    // Actor::GetPerkRank (vtable +0x4A0, __thiscall: the perk, bAlt), as the HasPerk condition (0x5A4630) calls it
    uint32_t perkRankOf(uintptr_t actor, void* perk) {
      if (!actor || !perk || !VrGameMemory::readable(actor, 4))
        return 0;

      uintptr_t table = rd<uintptr_t>(actor, 0);

      if (table < 0x00400000 || table >= 0x01300000 || !VrGameMemory::readable(table + 0x4A0, 4) || !executable(rd<uintptr_t>(table, 0x4A0)))
        return 0;

      using GetPerkRankFn = uint32_t (__fastcall*)(uintptr_t self, void* unused, void* perk, uint32_t alt);
      return reinterpret_cast<GetPerkRankFn>(rd<uintptr_t>(table, 0x4A0))(actor, nullptr, perk, 0) & 0xFF;
    }

    // ---- the hits --------------------------------------------------------------------------------------------------

    using HitMeFn = void (__fastcall*)(uintptr_t actor, void* unused, uint8_t* hit, uint32_t meleeEffect);
    constexpr uintptr_t HitMe             = 0x0089A760;
    constexpr uintptr_t HitMeSites[]      = { 0x0087C4DA, 0x0089A738, 0x008B91E1, 0x009B0503, 0x009C1E96, 0x009CBDE8 };
    constexpr uintptr_t ShouldQueue3DTask = 0x008C7AA0;
    constexpr uint8_t   ShouldQueuePrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0xC6, 0x45, 0xFF, 0x00 };
    constexpr uintptr_t HitAggressor  = 0x00;
    constexpr uintptr_t HitPart       = 0x10;
    constexpr uintptr_t HitHealth     = 0x14;
    constexpr uintptr_t HitLimb       = 0x20;
    constexpr uintptr_t HitWeapon     = 0x30;
    constexpr uintptr_t HitFlags      = 0x58;
    constexpr uint32_t  HitNoWeaponNotUnarmed = 0x2000;
    constexpr uintptr_t WeaponType    = 0xF4;
    constexpr uintptr_t WeaponFlags2  = 0x12C;
    constexpr uintptr_t WeaponOwnAp   = 0x138;
    constexpr uintptr_t WeaponSkill   = 0x15C;
    constexpr int32_t   SkillEnergy   = 34;
    constexpr int32_t   SkillGuns     = 41;
    constexpr int32_t   SkillUnarmed  = 45;

    HitMeFn g_hitNext[std::size(HitMeSites)] = { };
    bool    g_hooked      = false;
    bool    g_queueCheck  = false;

    std::mutex   g_hitLock;
    std::mt19937 g_random { uint32_t(GetTickCount64()) };
    uint32_t     g_chainTarget = 0;
    int32_t      g_chainPart   = -2;
    uint32_t     g_chainHits   = 0;
    uint32_t     g_fatalProcs  = 0;   // Fatal Shot's procs (this character)
    uint32_t     g_cruelProcs  = 0;   // Cruel Fate's procs (this character)
    bool         g_fateChanged = false;
    bool         g_awardQueued = false;

    // 06/12 c (the add-on's v1.0.1: KnockdownCooldownMs 5000, CruelFateCooldownMs 3000, real time): a knock-down's cooldown per
    // target shared by Toppling Strike and Cruel Fate, Cruel Fate's global one after a successful effect; a failed effect starts
    // none (taken back by the main loop); kept across bullet time on/off, cleared when a save loads or a new game starts
    std::unordered_map<uint32_t, ULONGLONG> g_knockUntil;   // target form id -> real tick
    ULONGLONG    g_cruelUntil  = 0;
    std::atomic<uint32_t> g_knockSkips = { 0 }, g_cruelSkips = { 0 }, g_cruelUnavailable = { 0 };

    bool knockCooling(uint32_t id, ULONGLONG now) {
      auto it = g_knockUntil.find(id);
      return it != g_knockUntil.end() && now < it->second;
    }

    // What the hits leave for the game's main loop (knock-downs, limb and weapon damage, the perk given)
    enum class EffectKind : uint32_t { Knock, Limb, WeaponHalf, Award };

    struct Effect {
      EffectKind kind;
      uint32_t   target;   // form id
      uint32_t   value;    // the limb's actor value; for knocks the perk (ParalyzingPalm / MissFortune)
    };

    std::vector<Effect> g_pending;

    float roll() {
      return std::uniform_real_distribution<float>(0.0f, 1.0f)(g_random);
    }

    void incoming(uint8_t* hit) {
      uintptr_t h = reinterpret_cast<uintptr_t>(hit);
      float health = rd<float>(h, HitHealth);

      // 15. Favor of Fate: incoming hit damage x0.75 while it lasts
      if (rank(FriendlyHelp) && health > 0.0f) {
        wr<float>(h, HitHealth, health * 0.75f);

        if (firstFew(FriendlyHelp))
          Logger::info(str::format("VR: Bullet time perk Favor of Fate: a hit on the player ", health, " -> ", health * 0.75f, " health"));
      }
    }

    void outgoing(uintptr_t actor, uint8_t* hit) {
      uintptr_t h = reinterpret_cast<uintptr_t>(hit);
      uintptr_t weapon = rd<uintptr_t>(h, HitWeapon);
      uint32_t  flags  = rd<uint32_t>(h, HitFlags);
      int32_t   part   = rd<int32_t>(h, HitPart);
      float     health = rd<float>(h, HitHealth);
      float     limb   = rd<float>(h, HitLimb);
      int32_t   skill  = -1;
      int32_t   type   = -1;

      if (weapon && VrGameMemory::readable(weapon, WeaponSkill + 4)) {
        skill = rd<int32_t>(weapon, WeaponSkill);
        type  = rd<int8_t>(weapon, WeaponType);
      }

      const bool unarmed = weapon ? skill == SkillUnarmed : !(flags & HitNoWeaponNotUnarmed);
      const bool guns    = skill == SkillGuns || skill == SkillEnergy;
      const bool alive   = VrGameMemory::readable(actor + VrGame::ActorLifeState, 4) && rd<uint32_t>(actor, VrGame::ActorLifeState) == 0;
      const uint32_t id  = rd<uint32_t>(actor, VrGame::FormId);
      float mult = 1.0f, limbMult = 1.0f;
      std::string said;

      std::lock_guard<std::mutex> lock(g_hitLock);

      auto apply = [&] (uint32_t perk, float by, const char* what) {
        mult *= by;

        if (firstFew(perk))
          said += str::format(" ", Perks[perk].name, " x", by, " (", what, ")");
      };

      if (rank(BeautifulBeatdown) && unarmed)
        apply(BeautifulBeatdown, 1.10f, "unarmed");

      if (rank(Gunslinger) && guns && (type == 3 || type == 4))
        apply(Gunslinger, 1.10f, "one-handed gun");

      if (rank(Commando) && guns && type >= 5 && type <= 7)
        apply(Commando, 1.10f, "two-handed rifle");

      if (rank(Sniper) && (part == 1 || part == 2 || part == 13))
        apply(Sniper, 1.25f, "head");

      if (rank(CenterOfMass) && part == 0)
        apply(CenterOfMass, 1.15f, "torso");

      if (rank(Hobbler) && part >= 7 && part <= 12 && limb > 0.0f) {
        limbMult *= 1.5f;

        if (firstFew(Hobbler))
          said += str::format(" Hobbler limb x1.5 (", limb, " -> ", limb * 1.5f, ")");
      }

      // 11. Concentrated Fire: +5 % per earlier hit on the same target and part, at most +25 %
      if (rank(ConcentratedFire) && guns) {
        if (id == g_chainTarget && part == g_chainPart) {
          g_chainHits++;
        } else {
          g_chainTarget = id;
          g_chainPart   = part;
          g_chainHits   = 1;
        }

        uint32_t earlier = std::min<uint32_t>(g_chainHits - 1, 5);

        if (earlier)
          apply(ConcentratedFire, 1.0f + 0.05f * float(earlier), str::format("hit ", g_chainHits, " in a row").c_str());
      }

      const float fate = rank(FriendlyHelp) ? 0.20f : 0.10f;

      // 13. Fatal Shot: triple health damage
      if (rank(MysteriousStranger) && guns && alive && roll() < fate) {
        g_fatalProcs++;
        g_fateChanged = true;
        apply(MysteriousStranger, 3.0f, str::format("proc ", g_fatalProcs, ", chance ", fate).c_str());
      }

      const ULONGLONG now = GetTickCount64();

      // 14. Cruel Fate: one of five effects, each a fifth of the procs (an effect that cannot be done is not rolled again)
      // 06/12 c (v1.0.1): none while its global cooldown lasts; its knock-down not on a target in the shared knock-down cooldown
      // (that effect fails: no cooldown started, not counted); a successful one starts the global cooldown (and the knock-down's)
      if (rank(MissFortune) && guns && alive && g_cfg.cruelCooldownMs && now < g_cruelUntil) {
        if (g_cruelSkips++ < EffectLogs)
          said += str::format(" Cruel Fate: in its cooldown (", g_cruelUntil - now, " ms left), not rolled");
      } else if (rank(MissFortune) && guns && alive && roll() < fate) {
        uint32_t pick = std::min<uint32_t>(uint32_t(roll() * 5.0f), 4);
        const char* names[] = { "knock-down", "head -50", "an arm -50", "a leg -50", "his weapon's condition -50 %" };

        if (pick == 0 && g_cfg.knockdownCooldownMs && knockCooling(id, now)) {
          if (g_cruelUnavailable++ < EffectLogs)
            said += str::format(" Cruel Fate: knock-down picked but the target is in the knock-down cooldown (", g_knockUntil[id] - now,
              " ms left): failed, no cooldown");
          pick = 5;
        } else {
          g_cruelProcs++;
          g_fateChanged = true;

          if (g_cfg.cruelCooldownMs)
            g_cruelUntil = now + g_cfg.cruelCooldownMs;

          if (pick == 0 && g_cfg.knockdownCooldownMs)
            g_knockUntil[id] = now + g_cfg.knockdownCooldownMs;
        }

        switch (pick) {
          case 5: break;
          case 0: g_pending.push_back({ EffectKind::Knock, id, MissFortune }); break;
          case 1: g_pending.push_back({ EffectKind::Limb, id, 25 }); break;                          // PerceptionCondition
          case 2: g_pending.push_back({ EffectKind::Limb, id, roll() < 0.5f ? 27u : 28u }); break;   // Left/RightAttackCondition
          case 3: g_pending.push_back({ EffectKind::Limb, id, roll() < 0.5f ? 29u : 30u }); break;   // Left/RightMobilityCondition
          default: g_pending.push_back({ EffectKind::WeaponHalf, id, 0 }); break;
        }

        if (pick < 5 && firstFew(MissFortune))
          said += str::format(" Cruel Fate: ", names[pick], " (proc ", g_cruelProcs, ", chance ", fate, ")");
      }

      // 12. Toppling Strike: an unarmed hit knocks down 30 % of the time (06/12 c, v1.0.1: not a target in the shared knock-down
      // cooldown, which a successful one starts)
      if (rank(ParalyzingPalm) && unarmed && alive && g_cfg.knockdownCooldownMs && knockCooling(id, now)) {
        if (g_knockSkips++ < EffectLogs)
          said += str::format(" Toppling Strike: the target in the knock-down cooldown (", g_knockUntil[id] - now, " ms left), not rolled");
      } else if (rank(ParalyzingPalm) && unarmed && alive && roll() < 0.30f) {
        g_pending.push_back({ EffectKind::Knock, id, ParalyzingPalm });

        if (g_cfg.knockdownCooldownMs)
          g_knockUntil[id] = now + g_cfg.knockdownCooldownMs;

        if (firstFew(ParalyzingPalm))
          said += " Toppling Strike: knock-down";
      }

      // 15. Favor of Fate given after 15 procs of either
      if (!g_awardQueued && !rank(FriendlyHelp) && (g_fatalProcs >= FateProcsToAward || g_cruelProcs >= FateProcsToAward)) {
        g_awardQueued = true;
        g_pending.push_back({ EffectKind::Award, 0, 0 });
      }

      if (mult != 1.0f && health > 0.0f)
        wr<float>(h, HitHealth, health * mult);

      if (limbMult != 1.0f)
        wr<float>(h, HitLimb, limb * limbMult);

      if (!said.empty())
        Logger::info(str::format("VR: Bullet time perks on a hit (", std::hex, id, std::dec, ", part ", part, ", skill ", skill, ", type ", type,
          "): health ", health, " -> ", health > 0.0f ? health * mult : health, ";", said));
    }

    void onHit(uintptr_t actor, uint8_t* hit) {
      // 06/12 d: the Pulso mode's co-op defence (vr_bullet_time_wrist.cpp) through the same hook
      const bool perks   = g_cfg.perks && g_mode.load() == 1 && vrBulletTimeIsActive();
      const bool defence = vrBulletTimeWristDefenceOn();

      if ((!perks && !defence) || !hit || !actor)
        return;

      if (!VrGameMemory::readable(actor + VrGame::ActorProcess, 4) || !rd<uintptr_t>(actor, VrGame::ActorProcess)
       || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(hit), 0x60))
        return;

      // The game queues this one for later (an AI thread): its queued run comes through here again and is the one changed
      if (!g_queueCheck || reinterpret_cast<bool (__cdecl*)()>(ShouldQueue3DTask)())
        return;

      uintptr_t player   = playerRef();
      uintptr_t attacker = rd<uintptr_t>(reinterpret_cast<uintptr_t>(hit), HitAggressor);

      if (!player)
        return;

      if (actor == player && attacker != player) {
        if (defence)
          vrBulletTimeWristOnPlayerHit(hit);

        if (perks)
          incoming(hit);
      } else if (perks && attacker == player && actor != player) {
        outgoing(actor, hit);
      }
    }

    template<size_t I>
    void __fastcall hitHook(uintptr_t actor, void* unused, uint8_t* hit, uint32_t meleeEffect) {
      onHit(actor, hit);
      g_hitNext[I](actor, unused, hit, meleeEffect);
    }

    template<size_t I>
    void hookSite() {
      uintptr_t current = 0;

      if (VrGameMemory::callTarget(HitMeSites[I], &current) && current
       && VrGameMemory::redirectCall(HitMeSites[I], current, reinterpret_cast<const void*>(&hitHook<I>))) {
        g_hitNext[I] = reinterpret_cast<HitMeFn>(current);
        g_hooked = true;

        if (current != HitMe)
          Logger::info(str::format("VR: Bullet time perks: the Actor::HitMe call at 0x", std::hex, HitMeSites[I], " went to 0x", current,
            std::dec, " (another hook): ours first, then it"));
      } else {
        Logger::warn(str::format("VR: Bullet time perks: the Actor::HitMe call at 0x", std::hex, HitMeSites[I], std::dec,
          " not where expected: its hits get no perk"));
      }
    }

    void hookHits() {
      g_queueCheck = VrGameMemory::matches(ShouldQueue3DTask, ShouldQueuePrologue, sizeof(ShouldQueuePrologue));

      if (!g_queueCheck) {
        Logger::warn("VR: Bullet time perks: the game's ShouldQueue3DTask (0x8C7AA0) not where expected: no perk adaptations");
        return;
      }

      hookSite<0>(); hookSite<1>(); hookSite<2>(); hookSite<3>(); hookSite<4>(); hookSite<5>();
      Logger::info(g_hooked ? "VR: Bullet time perks: the game's 6 Actor::HitMe calls hooked (the 15 perk adaptations while it lasts)"
                            : "VR: Bullet time perks: no Actor::HitMe call hooked, no perk adaptations");
    }

    // ---- the weapon's AP cost --------------------------------------------------------------------------------------

    constexpr uintptr_t AttackActionOf = 0x0066DBA0;   // ActionPoints::GetAttackAction(weapon type), __cdecl
    constexpr uintptr_t AttackCostOf   = 0x0066DC70;   // the game setting fActionPointsAttack* of an action, __cdecl, float
    constexpr uint8_t   AttackActionPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0xC7, 0x45, 0xFC, 0x16 };
    constexpr uint8_t   AttackCostPrologue[]   = { 0x55, 0x8B, 0xEC, 0x51, 0xD9, 0xEE, 0xD9, 0x5D, 0xFC };

    // The weapon's V.A.T.S. AP cost before the perks (0x66DCE0 without its entry point 40); 0 unknown
    float weaponCost(uintptr_t weapon) {
      static int found = -1;

      if (found < 0) {
        found = VrGameMemory::matches(AttackActionOf, AttackActionPrologue, sizeof(AttackActionPrologue))
             && VrGameMemory::matches(AttackCostOf, AttackCostPrologue, sizeof(AttackCostPrologue)) ? 1 : 0;
        Logger::info(found ? "VR: Bullet time: the weapon's V.A.T.S. AP cost as the game reckons it (0x66DCE0's own AP or attack setting)"
                           : "VR: Bullet time: the game's AP cost functions not where expected, the fallback costs used");
      }

      if (weapon && VrGameMemory::readable(weapon, WeaponOwnAp + 4) && (rd<uint32_t>(weapon, WeaponFlags2) & 8))
        return rd<float>(weapon, WeaponOwnAp);

      if (found <= 0 || (weapon && !VrGameMemory::readable(weapon, WeaponType + 1)))
        return 0.0f;

      int32_t type = weapon ? rd<int8_t>(weapon, WeaponType) : 0;
      int32_t action = reinterpret_cast<int32_t (__cdecl*)(int32_t)>(AttackActionOf)(type);
      float cost = reinterpret_cast<float (__cdecl*)(int32_t)>(AttackCostOf)(action);
      return std::isfinite(cost) && cost > 0.0f ? cost : 0.0f;
    }

    std::vector<uintptr_t> g_plasmaList;

    bool inPlasmaList(uintptr_t weapon) {
      return weapon && std::find(g_plasmaList.begin(), g_plasmaList.end(), weapon) != g_plasmaList.end();
    }

    // BGSListForm's forms (its list at +0x18, as 0x500940 gives it: the form, the next node)
    void readPlasmaList() {
      g_plasmaList.clear();
      uintptr_t list = reinterpret_cast<uintptr_t>(formById(PlasmaSpazListId));
      uintptr_t node = list ? list + 0x18 : 0;

      for (uint32_t n = 0; node && n < 512 && VrGameMemory::readable(node, 8); n++) {
        if (uintptr_t form = rd<uintptr_t>(node, 0))
          g_plasmaList.push_back(form);

        node = rd<uintptr_t>(node, 4);
      }

      Logger::info(str::format("VR: Bullet time: PlasmaSpazWeaponList ", list ? "found" : "NOT found", ", ", g_plasmaList.size(), " weapons"));
    }

    // ---- the perks' names ------------------------------------------------------------------------------------------

    // BGSPerk: TESForm (0x18), then TESFullName (its BSStringT at +0x1C: the text, +0x20 its length, +0x22 its room)
    constexpr uintptr_t PerkNameText = 0x1C;
    constexpr uintptr_t PerkNameLen  = 0x20;

    std::string g_originalName[PerkCount];
    bool        g_renamed[PerkCount] = { };

    void renamePerks(bool want) {
      for (uint32_t i = 0; i < PerkCount; i++) {
        uintptr_t form = reinterpret_cast<uintptr_t>(g_perkForm[i]);

        if (!Perks[i].rename || !form || want == g_renamed[i] || !VrGameMemory::readableNow(form + PerkNameText, 8))
          continue;

        uintptr_t text = rd<uintptr_t>(form, PerkNameText);
        uint16_t  len  = rd<uint16_t>(form, PerkNameLen);

        if (!text || !VrGameMemory::readableNow(text, size_t(len) + 1))
          continue;

        if (want) {
          size_t n = std::strlen(Perks[i].rename);

          if (n > len) {
            static uint32_t logs = 0;

            if (logs++ < 8)
              Logger::info(str::format("VR: Bullet time: the perk '", std::string(reinterpret_cast<const char*>(text), len), "' keeps its name ('",
                Perks[i].rename, "' is longer than its text; only an in-place change is safe)"));
            continue;
          }

          g_originalName[i].assign(reinterpret_cast<const char*>(text), len);
          std::memcpy(reinterpret_cast<void*>(text), Perks[i].rename, n + 1);
          wr<uint16_t>(form, PerkNameLen, uint16_t(n));
          g_renamed[i] = true;
          Logger::info(str::format("VR: Bullet time: the perk '", g_originalName[i], "' shown as '", Perks[i].rename, "' (its name changed in place)"));
        } else {
          const std::string& old = g_originalName[i];

          // The same buffer it was taken from (its text at least as long as the new name's)
          std::memcpy(reinterpret_cast<void*>(text), old.c_str(), old.size() + 1);
          wr<uint16_t>(form, PerkNameLen, uint16_t(old.size()));
          g_renamed[i] = false;
          Logger::info(str::format("VR: Bullet time: the perk '", Perks[i].rename, "' shown as '", old, "' again (our bullet time)"));
        }
      }
    }

    // ---- the perks' descriptions (06/12 c) ----------------------------------------------------------------------------
    //
    // The add-on changes them at run time (its ini: UpdateDescriptions=1). The game reads a description from the plugin file
    // each time it is shown (TESDescription::GetDescription 0x00482E90, __thiscall: the owner form, the chunk; its text in one
    // shared buffer, 0x011C5498), so it is not kept in memory to change: GetDescription itself is hooked (its first 6 bytes, a
    // jump to ours; the original goes on from a copy of them) and for these 15 perks' own TESDescription (BGSPerk +0x24, as
    // StatsMenu and BGSPerk::GetDescription 0x005EBAC0 call it) the game's text gets our Bullet Time line under it. Our words.

    const char* const PerkTexts[PerkCount] = {
      "Bullet Time: its AP costs (the steady drain and each round fired) are 10% lower.",
      "Bullet Time: each round fired from a plasma weapon costs 20% less AP.",
      "Bullet Time: Unarmed attacks do 10% more damage.",
      "Bullet Time: every kill gives back 20 AP; at rank 2 a kill refills your AP.",
      "Bullet Time: one-handed Guns and Energy Weapons do 10% more damage.",
      "Bullet Time: two-handed Guns and Energy Weapons do 10% more damage.",
      "Bullet Time: its steady AP drain is 10% lower.",
      "Bullet Time: hits to the head do 25% more damage.",
      "Bullet Time: hits to the torso do 15% more damage.",
      "Bullet Time: hits to the legs do 50% more limb damage.",
      "Bullet Time: each further Guns or Energy Weapons hit on the same enemy and body part does 5% more damage, up to 25%.",
      "Bullet Time: Unarmed hits have a 30% chance to knock the enemy down (he gets up again).",
      "Bullet Time: Guns and Energy Weapons hits have a 10% chance to do triple damage.",
      "Bullet Time: Guns and Energy Weapons hits have a 10% chance to knock the enemy down, cripple his head, an arm or a leg, "
        "or wear out his weapon.",
      "Earned after 15 Fatal Shots or 15 Cruel Fates. Bullet Time: their chances rise to 20% and hits you take do 25% less damage.",
    };

    using GetDescriptionFn = const char* (__fastcall*)(void* self, void* unused, void* form, uint32_t chunk);
    constexpr uintptr_t GetDescription  = 0x00482E90;
    constexpr uint8_t   GetDescriptionPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x89, 0x4D, 0xF8 };
    constexpr size_t    GetDescriptionStolen = 6;   // push ebp; mov ebp, esp; sub esp, 0Ch
    constexpr uint32_t  ChunkDesc       = 0x43534544;
    constexpr uintptr_t PerkDescription = 0x24;

    GetDescriptionFn    g_descriptionOriginal = nullptr;
    std::atomic<bool>   g_descriptionsOn = { false };
    std::atomic<uint32_t> g_descriptionsShown = { 0 };

    const char* __fastcall descriptionHook(void* self, void* unused, void* form, uint32_t chunk) {
      const char* text = g_descriptionOriginal(self, unused, form, chunk);

      if (!g_descriptionsOn.load() || g_mode.load() != 1 || !g_cfg.perks || chunk != ChunkDesc || !self)
        return text;

      for (uint32_t i = 0; i < PerkCount; i++) {
        if (!g_perkForm[i] || reinterpret_cast<uintptr_t>(self) != reinterpret_cast<uintptr_t>(g_perkForm[i]) + PerkDescription)
          continue;

        thread_local std::string shown;
        shown = text ? text : "";

        if (!shown.empty())
          shown += "\n\n";

        shown += PerkTexts[i];

        if (g_descriptionsShown++ < 15)
          Logger::info(str::format("VR: Bullet time: the perk ", Perks[i].name, "'s description shown with its Bullet Time line"));

        return shown.c_str();
      }

      return text;
    }

    void hookDescriptions() {
      if (!VrGameMemory::matchesExact(GetDescription, GetDescriptionPrologue, sizeof(GetDescriptionPrologue))) {
        Logger::warn("VR: Bullet time: TESDescription::GetDescription (0x00482E90) is not the game's own (another plugin's?): the perks' descriptions "
          "left as they are");
        return;
      }

      auto* copy = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

      if (!copy)
        return;

      std::memcpy(copy, reinterpret_cast<const void*>(GetDescription), GetDescriptionStolen);
      copy[GetDescriptionStolen] = 0xE9;
      int32_t back = int32_t((GetDescription + GetDescriptionStolen) - (reinterpret_cast<uintptr_t>(copy) + GetDescriptionStolen + 5));
      std::memcpy(copy + GetDescriptionStolen + 1, &back, 4);
      FlushInstructionCache(GetCurrentProcess(), copy, 32);
      g_descriptionOriginal = reinterpret_cast<GetDescriptionFn>(copy);

      uint8_t jump[GetDescriptionStolen] = { 0xE9, 0, 0, 0, 0, 0x90 };
      int32_t to = int32_t(reinterpret_cast<uintptr_t>(&descriptionHook) - (GetDescription + 5));
      std::memcpy(jump + 1, &to, 4);

      if (!VrGameMemory::replaceBytes(GetDescription, GetDescriptionPrologue, jump, GetDescriptionStolen)) {
        Logger::warn("VR: Bullet time: TESDescription::GetDescription could not be hooked: the perks' descriptions left as they are");
        return;
      }

      g_descriptionsOn = true;
      Logger::info("VR: Bullet time: the 15 perks' descriptions get their Bullet Time line in the add-on mode (TESDescription::GetDescription "
        "0x00482E90 hooked; d3d9.vrBulletTimePerkTexts)");
    }

    // ---- the Fate counts kept per character (fnvvr\bullet_time_fate.txt) -------------------------------------------

    std::string g_character;

    std::wstring fateFile() {
      std::wstring dir = vrModuleDirectory();
      return dir.empty() ? dir : dir + L"fnvvr\\bullet_time_fate.txt";
    }

    // The file's lines (none when it is not there)
    std::vector<std::string> fateLines() {
      std::vector<std::string> lines;
      FILE* f = _wfopen(fateFile().c_str(), L"rb");

      if (!f)
        return lines;

      std::string text;
      char buffer[4096];
      size_t n;

      while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0 && text.size() < 256 * 1024)
        text.append(buffer, n);

      fclose(f);
      std::istringstream in(text);
      std::string line;

      while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
          line.pop_back();

        if (!line.empty())
          lines.push_back(line);
      }

      return lines;
    }

    void loadFate(const std::string& who) {
      g_fatalProcs = 0;
      g_cruelProcs = 0;

      for (const std::string& line : fateLines()) {
        size_t bar = line.rfind('|');
        size_t bar2 = bar == std::string::npos || bar == 0 ? std::string::npos : line.rfind('|', bar - 1);

        if (bar2 != std::string::npos && line.substr(0, bar2) == who) {
          g_fatalProcs = uint32_t(std::strtoul(line.substr(bar2 + 1, bar - bar2 - 1).c_str(), nullptr, 10));
          g_cruelProcs = uint32_t(std::strtoul(line.substr(bar + 1).c_str(), nullptr, 10));
        }
      }

      Logger::info(str::format("VR: Bullet time: Fate counts of '", who, "': Fatal Shot ", g_fatalProcs, ", Cruel Fate ", g_cruelProcs,
        " (Favor of Fate at ", FateProcsToAward, " of either; kept per character in fnvvr\\bullet_time_fate.txt, not per save)"));
    }

    void saveFate() {
      std::vector<std::string> lines;

      for (const std::string& line : fateLines()) {
        if (line.rfind(g_character + "|", 0) != 0)
          lines.push_back(line);
      }

      lines.push_back(str::format(g_character, "|", g_fatalProcs, "|", g_cruelProcs));
      FILE* f = _wfopen(fateFile().c_str(), L"wb");

      if (!f) {
        Logger::warn("VR: Bullet time: fnvvr\\bullet_time_fate.txt could not be written");
        return;
      }

      for (const auto& l : lines) {
        fwrite(l.data(), 1, l.size(), f);
        fwrite("\r\n", 1, 2, f);
      }

      fclose(f);
    }

    // ---- the main loop's state -------------------------------------------------------------------------------------

    struct Run {
      bool        on = false;
      ULONGLONG   began = 0;
      float       timeKept = 1.0f;
      ULONGLONG   nextGuard = 0, nextDrain = 0, nextPoll = 0, nextKills = 0, nextSummary = 0;
      float       timeBefore = 1.0f, targetBefore = 1.0f;   // 06/12 b: the game's multiplier when it began
      ULONGLONG   nextRatio = 0;
      uint32_t    ratioLogs = 0;
      uintptr_t   weapon = 0;
      int32_t     rounds = -1;
      uint32_t    shotsFired = 0;
      int32_t     heldRounds = 0;
      ULONGLONG   heldSince = 0;
      uint32_t    heldShots = 0;      // 06/12 c: our projectiles of the player's seen and not yet charged
      ULONGLONG   shotsSince = 0;
      uint32_t    fromShots = 0;      // rounds charged from the shots (the clip did not drop)
      double      kills = -1.0;
      bool        stopAsked = false;
      // the 5 s summary's
      float drain = 0.0f, shotAp = 0.0f, perkSaved = 0.0f;
      uint32_t drains = 0, rounds5 = 0;
    };

    Run g_run;
    // 06/12 b: the game's multiplier set by this mode (vrBulletTimeWorldScale reads it then)
    std::atomic<bool> g_multiplierSet = { false };
    std::mutex g_stopLock;
    std::string g_stopWhy;
    std::atomic<bool> g_stopWanted = { false };

    struct Totals {
      uint32_t sessions = 0, guardRestores = 0, apStops = 0, menuStops = 0, buttonStops = 0, otherStops = 0;
      uint32_t roundsCharged = 0, roundsRefused = 0, kills = 0;
      float    drain = 0.0f, shotAp = 0.0f, perkSaved = 0.0f, restored = 0.0f;
      ULONGLONG ms = 0;
    };

    Totals g_totals;
    std::mutex g_totalsLock;

    void askStop(const char* why) {
      if (g_run.stopAsked)
        return;

      g_run.stopAsked = true;
      std::lock_guard<std::mutex> lock(g_stopLock);
      g_stopWhy = why;
      g_stopWanted = true;
    }

    void* g_restoreAp  = nullptr;
    void* g_killsRead  = nullptr;
    void* g_push       = nullptr;
    void* g_limbHit    = nullptr;
    void* g_weaponHalf = nullptr;
    void* g_addPerk    = nullptr;
    void* g_nameRead   = nullptr;
    // 06/12 c (the add-on: "stored in the save; loading an older save restores its earlier progress"; its esp's two globals,
    // the fatal and the fate counts): the two counts kept on the player as JIP LN auxiliary variables (no '*': saved in
    // JIP's co-save with each save, read again after every load), as our cars keep theirs
    void* g_fateRead   = nullptr;
    void* g_fateWrite  = nullptr;

    void compileScripts() {
      g_restoreAp  = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
        "rWho.RestoreAV ActionPoints fA\nEnd\n");
      g_killsRead  = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nBegin Function { rWho }\n"
        "set fA to GetPCMiscStat \"People Killed\"\nset fB to GetPCMiscStat \"Creatures Killed\"\nset fA to fA + fB\n"
        "SetFunctionValue fA\nEnd\n");
      g_push       = vrNvseCompile("ref rA\nref rB\nfloat fN\nBegin Function { rA, rB, fN }\nrA.PushActorAway rB 5\nEnd\n");
      g_limbHit    = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
        "if fA == 25\nrWho.DamageAV PerceptionCondition fB\nelseif fA == 27\nrWho.DamageAV LeftAttackCondition fB\n"
        "elseif fA == 28\nrWho.DamageAV RightAttackCondition fB\nelseif fA == 29\nrWho.DamageAV LeftMobilityCondition fB\n"
        "elseif fA == 30\nrWho.DamageAV RightMobilityCondition fB\nendif\nEnd\n");
      g_weaponHalf = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fH\nBegin Function { rWho, fA, fB, fC, fD }\n"
        "set fH to rWho.GetEquippedCurrentHealth 5\nif fH > 0\nset fH to fH * 0.5\nrWho.SetEquippedCurrentHealth fH 5\nendif\n"
        "SetFunctionValue fH\nEnd\n");
      g_addPerk    = vrNvseCompile("ref rWho\nref rP\nfloat fN\nBegin Function { rWho, rP, fN }\nrWho.AddPerk rP\nEnd\n");
      // 06/12 c (the log: "Fate counts of '<no name>'": $ on the player's reference gave the reference's own empty name): the name of
      // his base form (TESNPC 0x7, the name chosen at the start)
      g_nameRead   = vrNvseCompile("ref rI\nref rB\nstring_var s\nBegin Function { rI }\nlet rB := rI.GetBaseObject\nlet s := $rB\n"
        "SetFunctionValue s\nEnd\n");
      g_fateRead   = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nBegin Function { rWho }\nlet fA := rWho.AuxVarGetFlt \"FNVVRBTFatal\"\n"
        "let fB := rWho.AuxVarGetFlt \"FNVVRBTCruel\"\nlet fA := fA + fB * 4096\nSetFunctionValue fA\nEnd\n");
      g_fateWrite  = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
        "rWho.AuxVarSetFlt \"FNVVRBTFatal\" fA\nrWho.AuxVarSetFlt \"FNVVRBTCruel\" fB\nEnd\n");
      Logger::info(str::format("VR: Bullet time: its scripts (vanilla/xNVSE commands): restore AP ", g_restoreAp ? "ok" : "FAILED",
        ", kills ", g_killsRead ? "ok" : "FAILED", ", push ", g_push ? "ok" : "FAILED", ", limb ", g_limbHit ? "ok" : "FAILED",
        ", weapon condition ", g_weaponHalf ? "ok" : "FAILED", ", add perk ", g_addPerk ? "ok" : "FAILED", ", name ", g_nameRead ? "ok" : "FAILED",
        ", Fate per save (JIP aux) ", g_fateRead && g_fateWrite ? "ok" : "FAILED (kept per character in fnvvr\\bullet_time_fate.txt)"));
    }

    bool fatePerSave() {
      return g_fateRead && g_fateWrite;
    }

    // 06/12 c: this save's counts (after each load, the main loop)
    void readFateOfSave() {
      double both = 0.0;
      uintptr_t player = playerRef();

      if (!fatePerSave() || !player || !vrNvseNumber(g_fateRead, reinterpret_cast<void*>(player), both) || both < 0.0)
        return;

      uint32_t v = uint32_t(both + 0.5);
      std::lock_guard<std::mutex> lock(g_hitLock);
      g_fatalProcs  = v % 4096;
      g_cruelProcs  = v / 4096;
      g_fateChanged = false;
      g_awardQueued = false;
      Logger::info(str::format("VR: Bullet time: Fate counts of this save: Fatal Shot ", g_fatalProcs, ", Cruel Fate ", g_cruelProcs,
        " (Favor of Fate at ", FateProcsToAward, " of either; kept in the save, JIP aux FNVVRBTFatal / FNVVRBTCruel on the player)"));
    }

    // 06/12 c: the counts written to the save's variables as soon as they change (the next save keeps them)
    void writeFateOfSave() {
      uint32_t fatal = 0, cruel = 0;
      {
        std::lock_guard<std::mutex> lock(g_hitLock);

        if (!g_fateChanged)
          return;

        g_fateChanged = false;
        fatal = g_fatalProcs;
        cruel = g_cruelProcs;
      }

      uintptr_t player = playerRef();
      bool ok = player && vrNvseRunRefNumbers(g_fateWrite, reinterpret_cast<void*>(player), float(fatal), float(cruel), 0.0f);
      static uint32_t logs = 0;

      if (logs++ < 20 || !ok)
        Logger::info(str::format("VR: Bullet time: Fate counts written to the save's variables: Fatal Shot ", fatal, ", Cruel Fate ", cruel,
          ok ? "" : " (FAILED)"));
    }

    // The process's knocked state (vtable +0x40C, as vr_npc_touch reads it): 0 on his feet
    uint32_t knockedState(uintptr_t actor) {
      if (!VrGameMemory::readable(actor + VrGame::ActorProcess, 4))
        return 0;

      uintptr_t process = rd<uintptr_t>(actor, VrGame::ActorProcess);

      if (!process || !VrGameMemory::readable(process, 4))
        return 0;

      uintptr_t table = rd<uintptr_t>(process, 0);

      if (table < 0x00400000 || table >= 0x01300000 || !VrGameMemory::readable(table + 0x40C, 4) || !executable(rd<uintptr_t>(table, 0x40C)))
        return 0;

      using GetKnockedFn = uint32_t (__fastcall*)(uintptr_t self, void* unused);
      return reinterpret_cast<GetKnockedFn>(rd<uintptr_t>(table, 0x40C))(process, nullptr) & 0xFF;
    }

    // 06/12 c (v1.0.1: "failed effects do not start a cooldown"): the cooldowns a failed effect started taken back
    void failedEffect(const Effect& e) {
      std::lock_guard<std::mutex> lock(g_hitLock);

      if (e.kind == EffectKind::Knock)
        g_knockUntil.erase(e.target);

      if (e.kind != EffectKind::Knock || e.value == MissFortune) {
        g_cruelUntil = 0;
        Logger::info("VR: Bullet time perk Cruel Fate: the effect failed, its cooldown not started");
      }
    }

    void runEffects() {
      std::vector<Effect> work;
      {
        std::lock_guard<std::mutex> lock(g_hitLock);
        work.swap(g_pending);
      }

      uintptr_t player = playerRef();

      for (const Effect& e : work) {
        if (e.kind == EffectKind::Award) {
          bool ok = g_addPerk && player && g_perkForm[FriendlyHelp]
            && vrNvseRunRefRefNumber(g_addPerk, reinterpret_cast<void*>(player), g_perkForm[FriendlyHelp], 0.0f);
          Logger::info(str::format("VR: Bullet time perk Favor of Fate ", ok ? "GIVEN" : "NOT given (the script failed)", " after Fatal Shot ",
            g_fatalProcs, " / Cruel Fate ", g_cruelProcs, " procs"));
          continue;
        }

        uintptr_t target = reinterpret_cast<uintptr_t>(formById(e.target));

        if (!target || !VrGameMemory::readable(target + VrGame::ActorLifeState, 4))
          continue;

        if (e.kind == EffectKind::Knock) {
          uint32_t state = knockedState(target);
          const char* who = e.value == ParalyzingPalm ? "Toppling Strike" : "Cruel Fate";

          if (state != 0) {
            Logger::info(str::format("VR: Bullet time perk ", who, ": ", std::hex, e.target, std::dec, " already down (state ", state, "), not pushed"));
            failedEffect(e);
          } else {
            bool ok = g_push && player && vrNvseRunRefRefNumber(g_push, reinterpret_cast<void*>(player), reinterpret_cast<void*>(target), 5.0f);

            if (!ok)
              failedEffect(e);

            if (g_effects[e.value].load() <= EffectLogs || !ok)
              Logger::info(str::format("VR: Bullet time perk ", who, ": ", std::hex, e.target, std::dec, ok ? " knocked down (PushActorAway 5)" : " NOT knocked down (the script failed)"));
          }
        } else if (e.kind == EffectKind::Limb) {
          bool ok = g_limbHit && vrNvseRunRefNumbers(g_limbHit, reinterpret_cast<void*>(target), float(e.value), 50.0f, 0.0f);

          if (!ok)
            failedEffect(e);

          if (g_effects[MissFortune].load() <= EffectLogs || !ok)
            Logger::info(str::format("VR: Bullet time perk Cruel Fate: ", std::hex, e.target, std::dec, " limb value ", e.value, " -50",
              ok ? "" : " NOT done (the script failed)"));
        } else if (e.kind == EffectKind::WeaponHalf) {
          double left = -1.0;
          bool ok = g_weaponHalf && vrNvseNumberRefNumbers(g_weaponHalf, reinterpret_cast<void*>(target), 0.0f, 0.0f, 0.0f, 0.0f, left);

          if (!ok || left <= 0.0)
            failedEffect(e);
          Logger::info(str::format("VR: Bullet time perk Cruel Fate: ", std::hex, e.target, std::dec, !ok ? " weapon NOT damaged (the script failed)"
            : left > 0.0 ? str::format(" weapon condition halved to ", left) : std::string(" has no weapon (not rolled again)")));
        }
      }
    }

    void refreshPerks() {
      uintptr_t player = playerRef();

      for (uint32_t i = 0; i < PerkCount; i++) {
        if (!g_perkForm[i]) {
          uint32_t id = Perks[i].id;

          if (Perks[i].deadMoney) {
            int32_t index = vrLoadedPluginIndex("DeadMoney.esm");
            id = index >= 0 ? (uint32_t(index) << 24) | id : 0;
          }

          g_perkForm[i] = id ? formById(id) : nullptr;
        }

        uint32_t r = perkRankOf(player, g_perkForm[i]);

        if (r != g_rank[i].exchange(r))
          Logger::info(str::format("VR: Bullet time: the player's perk ", Perks[i].name, " rank ", r));
      }

      static bool said = false;

      if (!said) {
        said = true;
        std::string missing;

        for (uint32_t i = 0; i < PerkCount; i++) {
          if (!g_perkForm[i])
            missing += str::format(" ", Perks[i].name);
        }

        Logger::info(str::format("VR: Bullet time: the 15 perks' forms ", missing.empty() ? std::string("all found") : "not found:" + missing));
      }
    }

    // 06/12 c: the cache the game's kill camera keeps the target in (CopyGlobalFloat 0x0093E750 writes 0x011AC3A4 there,
    // RestoreGlobalTimeMultiplierCache 0x0093E840 sets it back without "now"; FalloutNV.mem), its timer on the player
    constexpr uintptr_t TimeMultiplierCache = 0x011AC3A8;
    constexpr uintptr_t KillCameraTimer     = 0xE18;

    // 06/12 b: BSTimer::SetGlobalTimeMultiplier 0x00AA4DB0 (fnv-decomp bscore/bstimer.cpp; its prologue reads the timer's
    // +0x1C, bUseGlobalTimeMultiplierTarget) on g_timeGlobal 0x011F6394, the value, "now"
    bool setGameTimeMultiplier(float value) {
      static int found = -1;

      if (found < 0) {
        static const uint8_t Prologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xF8, 0x8B, 0x45, 0xF8, 0x8A, 0x48, 0x1C };
        found = VrGameMemory::matches(0x00AA4DB0, Prologue, sizeof(Prologue)) && VrGameMemory::readable(0x011AC3A0, 8) ? 1 : 0;

        if (!found)
          Logger::err("VR: Bullet time (add-on mode): BSTimer::SetGlobalTimeMultiplier not where expected (0x00AA4DB0), the world cannot slow");
      }

      if (found > 0) {
        using SetMultFn = void (__fastcall*)(uintptr_t timer, void* unused, float mult, uint32_t now);
        reinterpret_cast<SetMultFn>(0x00AA4DB0)(0x011F6394, nullptr, value, 1);
      }

      return found > 0;
    }

    void begin() {
      g_run = Run();
      g_run.on = true;
      ULONGLONG now = GetTickCount64();
      g_run.began = now;
      // 06/12 b: the game's global time multiplier at the add-on's world speed (was: kept where it was, our step slowing)
      bool readable = VrGameMemory::readable(0x011AC3A0, 8);
      g_run.timeBefore   = readable ? rd<float>(0x011AC3A0, 0) : 1.0f;
      g_run.targetBefore = readable ? rd<float>(0x011AC3A4, 0) : 1.0f;
      g_run.timeKept     = std::clamp(g_cfg.speed, 0.05f, 1.0f);

      if (std::fabs(g_run.timeBefore - 1.0f) > 0.001f || std::fabs(g_run.targetBefore - 1.0f) > 0.001f) {
        // 06/12 c (the log 19:10: "already 0.941529 (target 1)", right after a kill): the game's own kill camera out of V.A.T.S.
        // (PlayerCharacter::SetSlowMoCamera 0x0093E530: its timer at the player's +0xE18; PlayerCharacter::Update 0x0093E860 sets
        // the multiplier's target to 0.3 without "now" while it runs, then BSTimer::RestoreGlobalTimeMultiplierCache 0x0093E840
        // puts back the target cached at 0x011AC3A8 and the multiplier climbs to it by 10 % a frame, 0x00AA4E40)
        uintptr_t player = playerRef();
        float camera = player && VrGameMemory::readable(player + KillCameraTimer, 4) ? rd<float>(player, KillCameraTimer) : -1.0f;
        Logger::warn(str::format("VR: Bullet time (add-on mode): the game's time multiplier was ", g_run.timeBefore, " (target ", g_run.targetBefore,
          ", cached ", rd<float>(TimeMultiplierCache, 0), ") when it began: ", camera > 0.0f ? str::format("the game's kill camera still slowing (",
          camera, " s left)") : std::string(std::fabs(g_run.timeBefore - g_run.targetBefore) > 0.001f ? "still climbing back from the game's own "
          "slow motion (its kill camera, 10 % a frame)" : "changed by something else (V.A.T.S., a mod's SetGlobalTimeMultiplier)"),
          "; set to ", g_run.timeKept, " at once all the same, 1 again when it ends"));
      }

      bool set = setGameTimeMultiplier(g_run.timeKept);
      g_multiplierSet = set;

      if (set)
        Logger::info(str::format("VR: Bullet time ON (add-on mode): the game's time multiplier ", g_run.timeBefore, " -> ", rd<float>(0x011AC3A0, 0),
          " (target ", rd<float>(0x011AC3A4, 0), "): the whole world at ", g_run.timeKept * 100.0f, " %, the player, his movement, reloads, shots and the bullets "
          "in flight too; the head, hands and weapon placement in real time (ours)"));
      else
        askStop("the game's time multiplier not found");

      Logger::info("VR: Bullet time (add-on mode): no marks/labels/compensation in add-on mode (A does its own action; no limb glow, chance label, "
        "marked shots, last-shot camera or hand pull; our timer's step at 1; the player's speed and animations left as they are)");
      g_run.nextRatio = now + 500;
      g_run.nextGuard = now + g_cfg.timeGuardMs;
      g_run.nextDrain = now + g_cfg.intervalMs;
      g_run.nextPoll = now;
      g_run.nextKills = now;
      g_run.nextSummary = now + 5000;
      g_run.shotsFired = vrPlayerProjectileCount();
      int32_t type = -1;
      g_run.weapon = reinterpret_cast<uintptr_t>(VrWeaponDrawn::equippedWeapon(type));
      g_run.rounds = vrPlayerClipRounds();

      if (g_killsRead && !vrNvseNumber(g_killsRead, reinterpret_cast<void*>(playerRef()), g_run.kills))
        g_run.kills = -1.0;

      // The character's Fate counts (06/12 c: per save when JIP's variables are there, read after each load; else per character)
      std::string who;

      if (g_nameRead && vrNvseString(g_nameRead, reinterpret_cast<void*>(playerRef()), who) && who == "<no name>")
        who.clear();

      if (!fatePerSave() && !who.empty() && who != g_character) {
        std::lock_guard<std::mutex> lock(g_hitLock);
        g_character = who;
        loadFate(who);
        g_awardQueued = false;
      } else if (fatePerSave() && who != g_character) {
        g_character = who;
        Logger::info(str::format("VR: Bullet time: the character '", who.empty() ? std::string("(name not read)") : who, "': Fate counts of this save ",
          g_fatalProcs, " / ", g_cruelProcs));
      }

      std::lock_guard<std::mutex> lock(g_totalsLock);
      g_totals.sessions++;
      Logger::info(str::format("VR: Bullet time (add-on mode): the weapon's AP cost ",
        weaponCost(g_run.weapon), ", the clip ", g_run.rounds, ", kills so far ", g_run.kills));
    }

    void logStats() {
      std::lock_guard<std::mutex> lock(g_totalsLock);
      std::string perks;

      for (uint32_t i = 0; i < PerkCount; i++) {
        if (g_effects[i].load())
          perks += str::format(" ", Perks[i].name, "=", g_effects[i].load());
      }

      Logger::info(str::format("VR: Stats bullet_time: mode ", g_mode.load() ? "add-on" : "ours", ", sessions ", g_totals.sessions, ", seconds ",
        g_totals.ms / 1000, ", drain ", g_totals.drain, " AP, rounds ", g_totals.roundsCharged, " (", g_totals.shotAp, " AP; ", g_totals.roundsRefused,
        " drops with no shot not charged), perks saved ", g_totals.perkSaved, " AP, kills ", g_totals.kills, " (", g_totals.restored,
        " AP back), time guard restores ", g_totals.guardRestores, ", stops: AP ", g_totals.apStops, " menu ", g_totals.menuStops, " button ",
        g_totals.buttonStops, " other ", g_totals.otherStops, ", Fate procs ", g_fatalProcs, "/", g_cruelProcs, ", cooldown skips: Toppling Strike ", g_knockSkips.load(), " Cruel Fate ",
        g_cruelSkips.load(), " (its knock-down unavailable ", g_cruelUnavailable.load(), "); perk effects:",
        perks.empty() ? std::string(" none") : perks));
    }

    void finish() {
      {
        std::lock_guard<std::mutex> lock(g_totalsLock);
        g_totals.ms += GetTickCount64() - g_run.began;
      }

      g_run.on = false;

      // 06/12 b: the game's time back to normal
      if (g_multiplierSet.exchange(false)) {
        float was = VrGameMemory::readable(0x011AC3A0, 12) ? rd<float>(0x011AC3A0, 0) : -1.0f;
        setGameTimeMultiplier(1.0f);
        // 06/12 c: a kill camera begun while it lasted cached our 0.3 as the target to come back to: its end would slow the world
        // again after ours; the cache is the game's normal 1 now
        float cached = rd<float>(TimeMultiplierCache, 0);
        bool cacheFixed = std::fabs(cached - g_run.timeKept) < 0.001f;

        if (cacheFixed)
          wr<float>(TimeMultiplierCache, 0, 1.0f);

        uintptr_t player = playerRef();
        float camera = player && VrGameMemory::readable(player + KillCameraTimer, 4) ? rd<float>(player, KillCameraTimer) : -1.0f;
        Logger::info(str::format("VR: Bullet time OFF (add-on mode): the game's time multiplier ", was, " -> ", rd<float>(0x011AC3A0, 0),
          " (target ", rd<float>(0x011AC3A4, 0), ", cached ", cached, cacheFixed ? " -> 1: a kill camera had cached ours" : "", ")",
          camera > 0.0f ? str::format("; the game's kill camera still runs ", camera, " s (it slows the world itself, then comes back to 1)") : std::string()));
      }

      logStats();

      bool save = false;
      {
        std::lock_guard<std::mutex> lock(g_hitLock);
        save = !fatePerSave() && g_fateChanged && !g_character.empty();

        if (save)
          g_fateChanged = false;
      }

      if (save)
        saveFate();
    }

    void summary(ULONGLONG now, float ap) {
      if (now < g_run.nextSummary)
        return;

      g_run.nextSummary = now + 5000;
      Logger::info(str::format("VR: Bullet time AP (5 s): drain ", g_run.drain, " AP in ", g_run.drains, " charges, ", g_run.rounds5,
        " rounds ", g_run.shotAp, " AP, perks took off ", g_run.perkSaved, " AP; AP now ", ap, ", the weapon's cost ", weaponCost(g_run.weapon)));
      g_run.drain = g_run.shotAp = g_run.perkSaved = 0.0f;
      g_run.drains = g_run.rounds5 = 0;
    }

    float chargeOf(float base, float percent, float fallback) {
      if (g_cfg.costMode == 0)
        return fallback;

      if (base > 0.0f)
        return base * percent / 100.0f;

      return g_cfg.costMode == 2 ? 0.0f : fallback;
    }

    void tick(ULONGLONG now) {
      // The time guard: the game's own multiplier kept at the world's speed (06/12 b: it is the slow-down itself)
      if (g_cfg.timeGuard && g_multiplierSet.load() && now >= g_run.nextGuard) {
        g_run.nextGuard = now + g_cfg.timeGuardMs;
        float current = rd<float>(0x011AC3A0, 0), target = rd<float>(0x011AC3A4, 0);

        if (std::fabs(current - g_run.timeKept) > 0.001f || std::fabs(target - g_run.timeKept) > 0.001f) {
          int found = setGameTimeMultiplier(g_run.timeKept) ? 1 : 0;

          uint32_t n;
          {
            std::lock_guard<std::mutex> lock(g_totalsLock);
            n = ++g_totals.guardRestores;
          }

          if (n <= 50)
            Logger::info(str::format("VR: Bullet time guard: the game's time multiplier was ", current, " (target ", target, "), ",
              found > 0 ? "set back to " : "NOT set back (SetGlobalTimeMultiplier not where expected) to ", g_run.timeKept, " (restore ", n, ")"));
        }
      }

      // 06/12 b: the proof the world slows: the game's frame step after the multiplier (BSTimer fDelta +0x0C) against the one before
      // it (+0x10), what the world, the player's own animations (his reload) and the bullets in flight advance by
      if (now >= g_run.nextRatio && g_run.ratioLogs < 4 && VrGameMemory::readable(VrGame::AppTimer, VrGame::TimerSize)) {
        g_run.nextRatio = now + 1500;
        g_run.ratioLogs++;
        float step = rd<float>(VrGame::AppTimer, VrGame::TimerDelta), real = rd<float>(VrGame::AppTimer, VrGame::TimerStep);
        Logger::info(str::format("VR: Bullet time (add-on mode): the game's frame step ", step * 1000.0f, " ms of the real ", real * 1000.0f, " ms (",
          real > 0.0f ? step / real * 100.0f : 0.0f, " %): the world, the player's own reload and shot animations and the bullets at that speed"));
      }

      float base = weaponCost(g_run.weapon);
      const float mathWrath = rank(MathWrath) ? 0.90f : 1.0f;
      const float wired     = rank(WiredReflexes) ? 0.90f : 1.0f;

      // The continuous drain, each interval of real time
      if (g_cfg.drain && now >= g_run.nextDrain) {
        g_run.nextDrain = now + g_cfg.intervalMs;
        float cost = chargeOf(base, g_cfg.weaponPercent, g_cfg.fallbackCost);
        float paid = cost * mathWrath * wired;

        if (paid > 0.0f) {
          vrBulletTimeChargeAp(paid);
          g_run.drain += paid;
          g_run.drains++;
          g_run.perkSaved += cost - paid;
          std::lock_guard<std::mutex> lock(g_totalsLock);
          g_totals.drain += paid;
          g_totals.perkSaved += cost - paid;
        }

        if (paid < cost) {
          if (mathWrath < 1.0f && firstFew(MathWrath))
            Logger::info(str::format("VR: Bullet time perk Math Wrath: drain x0.9 (", cost, " -> ", paid, " AP)"));

          if (wired < 1.0f && firstFew(WiredReflexes))
            Logger::info(str::format("VR: Bullet time perk Wired Reflexes: drain x0.9 (", cost, " -> ", paid, " AP)"));
        }
      }

      // The rounds fired (the clip's count dropping)
      if (g_cfg.shots && now >= g_run.nextPoll) {
        g_run.nextPoll = now + g_cfg.shotPollMs;
        int32_t type = -1;
        uintptr_t weapon = reinterpret_cast<uintptr_t>(VrWeaponDrawn::equippedWeapon(type));
        int32_t rounds = vrPlayerClipRounds();
        uint32_t fired = vrPlayerProjectileCount();
        uint32_t newShots = fired - g_run.shotsFired;
        bool shot = newShots != 0;
        g_run.shotsFired = fired;

        // 06/12 c: the projectiles too, for when the clip does not drop
        if (shot && newShots < 1000) {
          g_run.heldShots += newShots;

          if (!g_run.shotsSince)
            g_run.shotsSince = now;
        }

        if (weapon != g_run.weapon) {
          g_run.weapon = weapon;
          g_run.heldRounds = 0;
          g_run.heldShots = 0;
          g_run.shotsSince = 0;
        } else if (rounds >= 0 && g_run.rounds >= 0 && rounds < g_run.rounds) {
          g_run.heldRounds += std::min<int32_t>(g_run.rounds - rounds, int32_t(g_cfg.shotMaxDelta));

          if (!g_run.heldSince)
            g_run.heldSince = now;
        }

        g_run.rounds = rounds;
        int32_t n = 0;

        if (g_run.heldRounds > 0 && (shot || g_run.heldShots > 0 || !g_cfg.shotNeedsFire)) {
          // The clip dropped with our shots (as the add-on: the rounds detected by the ammunition)
          n = std::min<int32_t>(g_run.heldRounds, int32_t(g_cfg.shotMaxDelta));
          g_run.heldShots = 0;
          g_run.shotsSince = 0;
        } else if (g_run.heldShots > 0 && g_run.heldRounds == 0 && now - g_run.shotsSince >= 150) {
          // 06/12 c (the log 19:10: Vance's 9mm SMG fired 20 real bullets in it, "0 rounds 0 AP" every 5 s, the clip read 60 at
          // each start: the clip never dropped as we read it): the rounds from the shots themselves, 150 ms after them with no
          // drop: the weapon's projectiles per shot (TESObjectWEAP +0x11E, as 0x00525B20 reads it; a shotgun's pellets are one
          // round) times its ammunition per shot (+0x102)
          uint32_t pellets = 1, use = 1;

          if (weapon && VrGameMemory::readable(weapon + 0x102, 0x20)) {
            pellets = std::max<uint32_t>(rd<uint8_t>(weapon, 0x11E), 1);
            use     = std::max<uint32_t>(rd<uint8_t>(weapon, 0x102), 1);
          }

          uint32_t launches = (g_run.heldShots + pellets - 1) / pellets;
          n = int32_t(std::min<uint32_t>(launches * use, g_cfg.shotMaxDelta));
          g_run.fromShots += uint32_t(n);
          static uint32_t logs = 0;

          if (logs++ < 10)
            Logger::info(str::format("VR: Bullet time: ", g_run.heldShots, " projectile(s) of the player's with no drop of the clip (it reads ", rounds,
              "): ", n, " round(s) charged from the shots (", pellets, " projectile(s) a shot, ", use, " round(s) a shot)"));

          g_run.heldShots = 0;
          g_run.shotsSince = 0;
        }

        if (n > 0) {
          float cost = chargeOf(base, g_cfg.shotPercent, g_cfg.shotFallback);
          float plasma = rank(PlasmaSpaz) && inPlasmaList(weapon) ? 0.80f : 1.0f;
          float paid = cost * mathWrath * plasma * float(n);
          g_run.heldRounds = 0;
          g_run.heldSince = 0;

          if (paid > 0.0f) {
            vrBulletTimeChargeAp(paid);
            g_run.shotAp += paid;
            g_run.rounds5 += uint32_t(n);
            g_run.perkSaved += cost * float(n) - paid;
            std::lock_guard<std::mutex> lock(g_totalsLock);
            g_totals.shotAp += paid;
            g_totals.roundsCharged += uint32_t(n);
            g_totals.perkSaved += cost * float(n) - paid;
          }

          if (mathWrath < 1.0f && firstFew(MathWrath))
            Logger::info(str::format("VR: Bullet time perk Math Wrath: ", n, " rounds x0.9 (", cost * float(n), " -> ", cost * float(n) * mathWrath, " AP)"));

          if (plasma < 1.0f && firstFew(PlasmaSpaz))
            Logger::info(str::format("VR: Bullet time perk Plasma Spaz: ", n, " plasma rounds x0.8, paid ", paid, " AP"));
        } else if (g_run.heldRounds > 0 && now - g_run.heldSince > 250) {
          // Rounds gone with none of our shots for 250 ms (a magazine taken out by hand): not charged
          static uint32_t logs = 0;

          if (logs++ < 10)
            Logger::info(str::format("VR: Bullet time: ", g_run.heldRounds, " rounds left the clip with no shot (a magazine taken out?), not charged"));

          std::lock_guard<std::mutex> lock(g_totalsLock);
          g_totals.roundsRefused += uint32_t(g_run.heldRounds);
          g_run.heldRounds = 0;
          g_run.heldSince = 0;
        }
      }

      // 04. Grim Reaper's Sprint: the kill statistic
      if (g_killsRead && now >= g_run.nextKills) {
        g_run.nextKills = now + 100;
        double kills = -1.0;

        if (vrNvseNumber(g_killsRead, reinterpret_cast<void*>(playerRef()), kills) && kills >= 0.0) {
          if (g_run.kills >= 0.0 && kills > g_run.kills) {
            uint32_t n = uint32_t(kills - g_run.kills + 0.5);
            uint32_t r = rank(GrimReaper);
            float back = r >= 2 ? 10000.0f : r ? 20.0f * float(n) : 0.0f;

            {
              std::lock_guard<std::mutex> lock(g_totalsLock);
              g_totals.kills += n;
            }

            if (back > 0.0f && g_restoreAp) {
              float before = vrBulletTimePlayerAp();
              vrNvseRunRefNumbers(g_restoreAp, reinterpret_cast<void*>(playerRef()), back, 0.0f, 0.0f);
              float after = vrBulletTimePlayerAp();
              {
                std::lock_guard<std::mutex> lock(g_totalsLock);
                g_totals.restored += std::max(0.0f, after - before);
              }

              if (firstFew(GrimReaper))
                Logger::info(str::format("VR: Bullet time perk Grim Reaper's Sprint (rank ", r, "): ", n, " kill(s), AP ", before, " -> ", after));
            }
          }

          g_run.kills = kills;
        }
      }
    }

  }


  void vrBulletTimeAddonConfigure(const VrBulletTimeAddonConfig& config) {
    g_cfg = config;
    g_mode = std::min(config.mode, 2u);
    g_button = std::min(config.button, 1u);
    Logger::info(str::format("VR: Bullet time: mode ", g_mode.load() == 2 ? "Pulso (as the Wrist Boy add-on)" : g_mode.load() ? "as the Native Bullet Time add-on" : "ours", " (d3d9.vrBulletTimeMode), button ",
      g_button.load() ? "right B (jump on the right stick's click)" : "the right stick's click", "; add-on mode: world ", config.speed * 100.0f,
      " %, time guard ", config.timeGuard ? "on" : "off", " every ", config.timeGuardMs, " ms, menu guard ", config.menuGuardMs, " ms, drain ",
      config.drain ? "on" : "off", " (cost mode ", config.costMode, ", ", config.weaponPercent, " % per ", config.intervalMs, " ms, fallback ",
      config.fallbackCost, "), shots ", config.shots ? "on" : "off", " (", config.shotPercent, " %, fallback ", config.shotFallback, ", poll ",
      config.shotPollMs, " ms, at most ", config.shotMaxDelta, ", only with a shot ", config.shotNeedsFire ? "yes" : "no", "), perks ",
      config.perks ? "on" : "off", " (d3d9.vrBulletTimePerks), renamed ", config.renamePerks ? "yes" : "no", ", descriptions ",
      config.perkTexts ? "yes" : "no", ", cooldowns: knock-down ", config.knockdownCooldownMs, " ms per target, Cruel Fate ",
      config.cruelCooldownMs, " ms (v1.0.1)"));

    static bool hooked = false;

    // 06/12 d: also for the Pulso mode's co-op defence (vrBulletTimeWristConfigure runs first)
    if ((config.perks || vrBulletTimeWristDefenceWanted()) && !hooked) {
      hooked = true;
      hookHits();
    }

    // 06/12 c: the perks' descriptions (the add-on's UpdateDescriptions)
    static bool described = false;

    if (config.perks && config.perkTexts && !described) {
      described = true;
      hookDescriptions();
    }
  }


  void vrBulletTimeSetMode(uint32_t mode, const char* source) {
    mode = std::min(mode, 2u);

    if (g_mode.exchange(mode) != mode)
      Logger::info(str::format("VR: Bullet time: mode ", mode == 2 ? "Pulso (as the Wrist Boy add-on: absolute bullet mode, time follows motion, sandevistan)"
        : mode ? "as the Native Bullet Time add-on (30 %, AP drain, perks)" : "ours (35 %, 15 AP to enter, no drain)",
        " (", source, ")"));
  }


  uint32_t vrBulletTimeMode() {
    return g_mode.load();
  }


  void vrBulletTimeSetButton(uint32_t button, const char* source) {
    button = std::min(button, 1u);

    if (g_button.exchange(button) != button)
      Logger::info(str::format("VR: Bullet time: button ", button ? "right B (the game's jump on the right stick's click)" : "the right stick's click (jump on B)",
        " (", source, ")"));
  }


  uint32_t vrBulletTimeButton() {
    return g_button.load();
  }


  bool vrBulletTimeOnB() {
    return g_button.load() == 1;
  }


  float vrBulletTimeModeScale() {
    return g_mode.load() == 1 ? std::clamp(g_cfg.speed, 0.05f, 1.0f) : VrBulletTimeScale;
  }


  float vrBulletTimeWorldScale() {
    // 06/12 b: the game's multiplier now (0x011AC3A0) while the add-on mode set it, else 1
    if (!g_multiplierSet.load() || !VrGameMemory::readable(0x011AC3A0, 4))
      return 1.0f;

    float now = rd<float>(0x011AC3A0, 0);
    return std::isfinite(now) ? std::clamp(now, 0.05f, 1.0f) : 1.0f;
  }


  uint32_t vrBulletTimeMenuGuardMs() {
    return g_mode.load() == 1 || vrBulletTimeOnB() ? g_cfg.menuGuardMs : 0;
  }


  bool vrBulletTimeAddonTakeStop(std::string& why) {
    if (!g_stopWanted.exchange(false))
      return false;

    std::lock_guard<std::mutex> lock(g_stopLock);
    why = g_stopWhy;
    return true;
  }


  void vrBulletTimeAddonStarted(float ap) {
    Logger::info(str::format("VR: Bullet time ON (", g_mode.load() ? "add-on mode" : "ours", "): the world at ", vrBulletTimeModeScale() * 100.0f,
      " %, AP ", ap, g_mode.load() ? "" : " (15 spent to enter)"));
  }


  void vrBulletTimeAddonStopped(const char* why, float ap) {
    Logger::info(str::format("VR: Bullet time OFF (", why, "), AP ", ap));
    {
      std::lock_guard<std::mutex> lock(g_totalsLock);
      std::string w = why;

      if (w.find("AP") != std::string::npos)
        g_totals.apStops++;
      else if (w.find("menu") != std::string::npos)
        g_totals.menuStops++;
      else if (w.find("button") != std::string::npos)
        g_totals.buttonStops++;
      else
        g_totals.otherStops++;
    }

    std::lock_guard<std::mutex> lock(g_hitLock);
    g_chainTarget = 0;
    g_chainPart   = -2;
    g_chainHits   = 0;
  }


  void vrBulletTimeAddonOnMainLoop(bool active) {
    static bool made = false;
    static ULONGLONG nextRefresh = 0;
    ULONGLONG now = GetTickCount64();
    uintptr_t player = playerRef();
    bool loading = VrGameMemory::readable(VrGame::LoadingMenu, 4) && rd<uintptr_t>(VrGame::LoadingMenu, 0);

    // 06/12 b: ended (a menu, a load, the button): the game's time given back at once, even while loading
    if (!active && g_run.on)
      finish();

    // 06/12 c: a save loaded (or a new game): its own Fate counts read again once it runs
    static bool loaded = true;

    if (!player || loading) {
      if (loading)
        loaded = true;
      return;
    }

    if (!made) {
      made = true;
      compileScripts();
      readPlasmaList();
    }

    if (loaded) {
      loaded = false;
      readFateOfSave();
      // 06/12 c (v1.0.1): a save loaded or a new game: the cooldowns cleared
      std::lock_guard<std::mutex> lock(g_hitLock);

      if (!g_knockUntil.empty() || g_cruelUntil)
        Logger::info(str::format("VR: Bullet time: a save loaded: ", g_knockUntil.size(), " knock-down cooldown(s) and Cruel Fate's cleared"));

      g_knockUntil.clear();
      g_cruelUntil = 0;
    }

    if (fatePerSave())
      writeFateOfSave();

    if (now >= nextRefresh) {
      nextRefresh = now + 1000;
      refreshPerks();
      renamePerks(g_cfg.perks && g_cfg.renamePerks && g_mode.load() == 1);
    }

    runEffects();

    // 06/12 b: active only for a run begun in the add-on mode (vr_bullet_time.cpp)
    if (!active)
      return;

    if (!g_run.on)
      begin();

    float ap = vrBulletTimePlayerAp();

    if (ap <= 0.0f) {
      askStop("AP empty");
      return;
    }

    tick(now);
    summary(now, ap);
  }


  // 06/12 d: for the Pulso mode (vr_bullet_time_wrist.cpp)
  bool vrBulletTimeSetGameTime(float value) {
    return setGameTimeMultiplier(std::clamp(value, 0.001f, 1.0f));
  }


  float vrBulletTimeWeaponBaseAp(uintptr_t weapon) {
    return weaponCost(weapon);
  }

}
