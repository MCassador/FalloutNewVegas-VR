#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

#include "vr_stats.h"   // 06/12 round 12 (perf-0512)
#include "vr_melee_object_hit.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_math.h"
#include "vr_melee_swing.h"
#include "vr_options_menu.h"
#include "vr_wounds.h"
#include "vr_bleeding.h"
#include "vr_npc_touch.h"
#include "vr_weapon_drawn.h"
#include "vr_nvse.h"
#include "vr_net.h"
#include "vr_weapon_hand.h"
#include "vr_self_hit.h"
#include "vr_punch_feel.h"   // 07/12 (spidy0712): lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0

namespace dxvk {

  namespace {

    // Actor::MeleeAttack, see VrGame::MeleeAttack
    using MeleeAttackFn = void (__fastcall*)(uintptr_t actor, void* unused, uint32_t power, uint32_t inCombat);

    // Actor::CombatHit, see VrGame::CombatHit
    using CombatHitFn = void (__fastcall*)(void* attacker, void* unused,
      void* target, uint32_t power, void* projectile, uint32_t meleeEffect);

    // TESObjectREFR::Get3D and IsActor, __thiscall without arguments
    using Get3DFn   = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    using IsActorFn = uint32_t (__fastcall*)(uintptr_t reference, void* unused);

    // Actor::IsDead(bool), __thiscall, returns a bool
    using IsDeadFn  = uint32_t (__fastcall*)(uintptr_t actor, void* unused, uint32_t unknown);

    // ActorValueOwner::GetBaseActorFloatValue and GetActorFloatValue
    using GetAvFloatFn = float (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);

    // Hit limb, see findings/melee.md §10 and VrGame::SetTargetedLimb
    using SetTargetedLimbFn   = void (__fastcall*)(uintptr_t hitData, void* unused, void* projectile);
    using GetActorBaseFn      = uintptr_t (__fastcall*)(uintptr_t actor, void* unused);
    using GetBodyPartDataFn   = uintptr_t (__fastcall*)(uintptr_t actorBase, void* unused);
    using GetDamageLocationFn = int32_t (__fastcall*)(uintptr_t actor, void* unused, uintptr_t node);
    using GetDamageNodeFn     = uintptr_t (__fastcall*)(uintptr_t process, void* unused, int32_t limb);
    using GetBodyPartFn       = uintptr_t (__fastcall*)(uintptr_t bodyPartData, void* unused, int32_t limb);
    using GetPartTypeFn       = int32_t (__fastcall*)(uintptr_t bodyPart, void* unused);
    using CalcLimbDamageFn    = float (__cdecl*)(uintptr_t actorValues, uintptr_t bodyPart, float damage);
    using GetLimbDamageMultFn = float (__fastcall*)(uintptr_t weapon, void* unused);
    using SetBonusMultFn      = void (__fastcall*)(uintptr_t hitData, void* unused, float mult);

    // Positions the blade passes through between two frames (01/11: increased to 8 to prevent tunneling on fast punches)
    constexpr uint32_t SweepSteps = 8;

    // Radius of the capsule around each bone (01/11: adjusted to 12 cm for natural face/jaw/torso volume without ghost hits)
    constexpr float BoneRadius = 0.12f * VrGameUnitsPerMetre;

    // Bones further apart are not a limb, and an actor further than this
    // from the blade cannot be reached, in game units
    constexpr float MaxBoneLength = 1.5f * VrGameUnitsPerMetre;
    constexpr float MaxActorDistance = 4.0f * VrGameUnitsPerMetre;

    // The skeleton's deepest bones (fingers) are about twenty levels down
    constexpr uint32_t MaxSkeletonDepth = 32;

    // 19/11 (user: "ajustar a PRECISAO das armas brancas"; log logs-1811/melee-precisao.log: of 115 blade hits 23 were 'head at Neck1', 24 on FINGER
    // bones, 17 on a clavicle: every bone was a 12 cm capsule, so a blade 12 cm off a finger or the neck already hit, the bone reached first in the sweep
    // won, and swings in the air beside him hit). d3d9.vrMeleeBoneFit: each person's bone its own thickness (the flesh about it, m); creatures as before
    bool g_boneFit = true;
    uint32_t g_precisionLogs = 0;

    float boneRadiusOf(const char* name) {
      if (!g_boneFit || !name)
        return BoneRadius;

      std::string n = name;
      auto has = [&] (const char* part) { return n.find(part) != std::string::npos; };
      float m;

      if (n == "Bip01" || has("NonAccum"))
        m = 0.0f;                     // the root (at the feet) is no limb
      else if (has("Finger") || has("Toe"))
        m = 0.02f;
      else if (has("Hand"))
        m = 0.045f;
      else if (has("Forearm") || has("ForeTwist"))
        m = 0.05f;
      else if (has("UpperArm") || has("UpArmTwist"))
        m = 0.06f;
      else if (has("Clavicle"))
        m = 0.06f;
      else if (has("Head"))
        m = 0.10f;
      else if (has("Neck"))
        m = 0.07f;
      else if (has("Spine") || has("Pelvis"))
        m = 0.14f;
      else if (has("Thigh"))
        m = 0.08f;
      else if (has("Calf"))
        m = 0.06f;
      else if (has("Foot"))
        m = 0.05f;
      else
        return BoneRadius;            // a creature's or another skeleton's

      return m * VrGameUnitsPerMetre;
    }

    // More entries than this means the list was not read correctly
    constexpr uint32_t MaxProcessActors = 4096;

    // Bones are named like this in the skeletons of characters and of most
    // creatures. Other nodes of an actor's model (armour, attached weapons)
    // are placed at the actor's origin and would join it to every bone.
    constexpr char BonePrefix[] = "Bip01";

    // A damage node further than this from the contact is not the limb hit
    constexpr float MaxDamageNodeDistance = 1.5f * VrGameUnitsPerMetre;

    constexpr uint32_t MaxLoggedHits = 200;

    // Hits the game decided for a running automatic weapon that are dealt
    // in one frame at most, the rest are dropped
    constexpr uint32_t MaxMotorHitsPerFrame = 4;

    // BGSBodyPart::LIMB_ENUM, torso to brain
    constexpr const char* LimbNames[] = {
      "torso", "head 1", "head 2", "left arm 1", "left arm 2", "right arm 1", "right arm 2",
      "left leg 1", "left leg 2", "left leg 3", "right leg 1", "right leg 2", "right leg 3", "brain" };

    static_assert(sizeof(LimbNames) / sizeof(LimbNames[0]) == size_t(VrGame::LimbWeapon),
      "One name per body part before the weapon");

    VrMeleeSwing* g_meleeSwing = nullptr;

    // 19/11 (user: "chegar perto do NPC e matar com a faca no MODWVR parece mais imersivo"): the game's knockback of a melee hit (Actor::HitMe,
    // 0x0089A760: an impulse on his character controller straight away from the attacker, 0x00C6D4D0 called at 0x0089C9BD) shoved him off
    // the knife at each blow, so one walked after him. MODWVR (skips it for the player's melee blows (its
    // hook on 0x00C6D4D0 from 0x0089C9C2's call, 0x1023f360: skipped when the hit data's projectile, +8, is none, 0x1023fcb0; no exception
    // for power attacks or the dead; it even takes the NPCs' melee blows); here while ANY melee blow of ours is dealt (hitActors: blade, stab,
    // claw, fist and both fists, knuckles / Power Fist, blunt, a gun's butt, the automatic weapons' hits): he stays where the blow found him.
    // Our own reactions (the fists' and blunt weapons' stagger and knock-down levels, the kick of the bone) stay. Shots, the NPCs' blows on
    // each other and on us keep the game's. d3d9.vrMeleeNoKnockback
    constexpr uintptr_t KnockbackCallSite = 0x0089C9BD;
    constexpr uintptr_t KnockbackImpulse  = 0x00C6D4D0;
    using KnockbackFn = void (__fastcall*)(void* controller, void* unused, const float* impulse, float scale);
    bool     g_noKnockback      = true;
    bool     g_knockbackHooked  = false;
    // 19/11: the kind of our blow being dealt (-1 none), its name and how many of each were logged
    enum BlowKind { BlowBlade, BlowStab, BlowClaw, BlowFist, BlowBlunt, BlowGunButt, BlowAutomatic, BlowKinds };
    constexpr const char* BlowNames[BlowKinds] = { "blade", "stab", "claw", "fist", "blunt", "gun butt", "automatic melee" };
    int32_t  g_playerBlow       = -1;
    // 07/12 (combo0712, d3d9.vrPunchFinisherKnockdown): the combo's finisher being dealt: the game's shove let through for it alone
    // (the user keeps d3d9.vrMeleeNoKnockback = True; the finisher's reaction is the strongest we have)
    bool     g_finisherShove    = false;
    uint32_t g_finisherShoves   = 0;
    // 07/12 (combo0712, d3d9.vrPunchCombo): the combo's damage multiplier for the hit being dealt (setTargetedLimb), 1 = none
    float    g_comboDamage      = 1.0f;

    // 19/11 (user: kill furtivo por tras): d3d9.vrSneakKill: a blade's blow (or stab) the game itself made a sneak attack (HitData flag
    // 0x400: we sneak and he has not seen us) at his neck or head, from behind him (we are within 80 degrees of his back), kills him at once
    bool     g_sneakKill        = true;
    uint32_t g_sneakKillLogs    = 0;
    uint32_t g_knockbackSkipped = 0;
    uint32_t g_knockbackLogs[BlowKinds] = { };

    // 22/11 (MODWVR 1.1.7's self-hit): a hit of ours on ourselves being dealt: no shove at all (no way away from the attacker)
    bool     g_selfBlow = false;
    uint32_t g_selfBlowSkips = 0;
    // 22/11: since when the blade has been in the hand (ms; 0 none), for the self-hit's settle time
    uint64_t g_selfBladeSince = 0;

    void __fastcall knockbackHook(void* controller, void* unused, const float* impulse, float scale) {
      VrHitCostLap knockLap(VrHitCost::Knockback);   // 06/12 round 21 (perf-0512): ours only ('VR: Melee cost')
      if (g_selfBlow) {
        if (g_selfBlowSkips++ < 10)
          Logger::info("VR: Self-hit: the game's shove of our own hit on us skipped");
        return;
      }

      // 07/12 (combo0712): the finisher's shove kept, even with d3d9.vrMeleeNoKnockback
      if (g_finisherShove && g_playerBlow >= 0 && g_playerBlow < BlowKinds) {
        if (g_finisherShoves++ < 30 && impulse)
          Logger::info(str::format("VR: PunchCombo FINISHER: the game's shove of ", vrLength(*reinterpret_cast<const VrVector3*>(impulse)), " (x", scale,
            ") KEPT for our ", BlowNames[g_playerBlow], " finisher (d3d9.vrPunchFinisherKnockdown; vrMeleeNoKnockback ignored for this blow only)"));
      }
      else if (g_noKnockback && g_playerBlow >= 0 && g_playerBlow < BlowKinds) {
        g_knockbackSkipped++;

        if (g_knockbackLogs[g_playerBlow]++ < 15 && impulse)
          Logger::info(str::format("VR: Melee knockback: the game's shove of ", vrLength(*reinterpret_cast<const VrVector3*>(impulse)),
            " (x", scale, ") skipped for our ", BlowNames[g_playerBlow], " blow: he stays where it found him (", g_knockbackSkipped, " so far)"));
        return;
      }

      knockLap.stop(VrHitCost::Knockback);
      reinterpret_cast<KnockbackFn>(KnockbackImpulse)(controller, unused, impulse, scale);
    }

    // 17/11 (user: "defesa"): when (ms) the gun last was held across the front, and the head then; the parries not yet buzzed
    uint64_t         g_gunGuardAt = 0;
    VrGameCameraPose g_guardHead;
    std::atomic<uint32_t> g_parries { 0 };
    uint32_t         g_parryLogs = 0;

    // 05/12 (corpo a corpo): d3d9.vrMeleeFightDiag. MODWVR changes none of the NPCs' AI (its touch, hold and bend call no AI function; a blow is the
    // game's hit and the game's reaction): measured here what the fight does, before anything is changed in it
    bool g_fightDiag = true;
    // The last one our blow landed on (alive) and when (GetTickCount64); his melee hits on us since the last summary (Actor::MeleeAttack's
    // CombatHit, the game's thread), those within 600 ms of ours landing on him, those the gun parried
    std::atomic<uintptr_t> g_lastBlowOn { 0 };
    std::atomic<uint64_t>  g_lastBlowAt { 0 };
    std::atomic<uint32_t>  g_hisHits { 0 };
    std::atomic<uint32_t>  g_hisThrough { 0 };
    std::atomic<uint32_t>  g_hisParried { 0 };
    std::atomic<uint32_t>  g_hisThroughLogs { 0 };
    constexpr uint64_t     ThroughMs = 600;
    // Ours (the main loop): blows landed, of them blocked (and the share blocked summed), the reactions given (light, medium, full, down), the hits
    // only the striker's size made
    uint32_t g_ourBlows = 0;
    uint32_t g_ourBlocked = 0;
    float    g_blockedSum = 0.0f;
    uint32_t g_reactionCount[4] = { };
    uint32_t g_strikerMade = 0;
    uint64_t g_fightSince = 0;
    uint32_t g_fightLines = 0;
    uint32_t g_costLines = 0;

    void fightSummary() {
      if (!g_fightDiag)
        return;

      uint64_t now = GetTickCount64();

      if (!g_fightSince)
        g_fightSince = now;

      if (now - g_fightSince < 10000)
        return;

      uint32_t his = g_hisHits.exchange(0), through = g_hisThrough.exchange(0), parried = g_hisParried.exchange(0);

      if ((g_ourBlows || his) && g_fightLines < 120) {
        g_fightLines++;
        Logger::info(str::format("VR: Melee AI over ", double(now - g_fightSince) / 1000.0, " s: our blows landed ", g_ourBlows, " (he blocked ", g_ourBlocked,
          g_ourBlocked ? str::format(", ", int(g_blockedSum / float(g_ourBlocked) * 100.0f + 0.5f), "% of their damage on average") : std::string(),
          "; reactions light ", g_reactionCount[0], ", medium ", g_reactionCount[1], ", full ", g_reactionCount[2], ", down ", g_reactionCount[3],
          "; ", g_strikerMade, " made by the striker's size); his melee hits on us ", his, " (", through, " within ", ThroughMs,
          " ms after one of ours landed on him, ", parried, " parried by the gun) (d3d9.vrMeleeFightDiag)"));
      }

      g_ourBlows = g_ourBlocked = g_strikerMade = 0;
      g_blockedSum = 0.0f;

      for (uint32_t& r : g_reactionCount)
        r = 0;

      g_fightSince = now;
    }

    // Actor::CombatHit as Actor::MeleeAttack calls it for an NPC's swing that reaches its Hit key (target the player): refused while the gun guards, the attacker
    // staggered, a clang (the pipe's impact sound) at him; every other call goes on to the game's
    void __fastcall combatHitHook(void* attacker, void* unused, void* target, uint32_t power, void* projectile, uint32_t meleeEffect) {
      auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

      // 05/12 (d3d9.vrMeleeFightDiag): an NPC's melee hit on us the game makes (his swing reached its hit key with us in reach); right after
      // ours landed on him, our blow did not stop his attack
      if (g_fightDiag && target && target == player && attacker && attacker != player && !projectile) {
        g_hisHits++;
        uint64_t now = GetTickCount64();
        uint64_t at  = g_lastBlowAt.load();

        if (reinterpret_cast<uintptr_t>(attacker) == g_lastBlowOn.load() && at && now - at < ThroughMs) {
          g_hisThrough++;

          if (g_hisThroughLogs++ < 40)
            Logger::info(str::format("VR: Melee AI: his blow (", std::hex, *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(attacker) + VrGame::FormId), std::dec,
              ") reached us ", now - at, " ms after ours landed on him: our blow did not stop his attack", power ? " (his power attack)" : ""));
        }
      }

      if (target && target == player && attacker && attacker != player && !projectile && vrOptionsGunParry() && GetTickCount64() - g_gunGuardAt < 250) {
        VrVector3 at = *reinterpret_cast<const VrVector3*>(static_cast<const uint8_t*>(attacker) + VrGame::RefLocation);
        VrVector3 toHim = at - g_guardHead.position;
        float apart = vrLength(toHim);
        float ahead = apart > 1e-3f ? vrDot(toHim, g_guardHead.forward) / apart : 0.0f;

        // In front of us, within 4 m: the swing the gun is across
        if (std::isfinite(apart) && apart < 4.0f * VrGameUnitsPerMetre && ahead > 0.2f) {
          VrVector3 way = toHim * (1.0f / std::max(apart, 1e-3f));
          vrNpcTouchStagger(reinterpret_cast<uintptr_t>(attacker), way, 0.2f, at + VrVector3 { 0.0f, 0.0f, 1.0f * VrGameUnitsPerMetre });
          vrMeleeHitSound(reinterpret_cast<uintptr_t>(attacker), true);
          g_parries++;
          vrStatsAdd(VrStatK::Parries);   // 06/12 round 12 (perf-0512)

          if (g_fightDiag)
            g_hisParried++;

          if (g_parryLogs++ < 40)
            Logger::info(str::format("VR: Gun parry: a melee blow of ", std::hex, *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(attacker) + VrGame::FormId), std::dec, " at ",
              apart / VrGameUnitsPerMetre, " m parried by the gun held across (no damage, he staggers, a clang)"));

          return;
        }
      }

      reinterpret_cast<CombatHitFn>(VrGame::CombatHit)(attacker, unused, target, power, projectile, meleeEffect);
    }

    // 28/10: a blow at a held NPC cuts the part off with the blade's tip this fast at least (m/s)
    // 28/10 (user: passing the knife across the neck takes the head off): from this tip speed (m/s)
    constexpr float CutSpeed = 2.5f;
    // 31/10 (user: the knives hurt just by touching; the log: hits at 2.0-2.5 m/s): a blade or a claw hits from this
    // speed of its tip on (m/s); fists and blunt weapons from the swing's own threshold
    constexpr float EdgedHitSpeed = 3.5f;
    // 02/11: a gun's muzzle strikes from this speed on (m/s)
    // 02/11 (user: just touching it strikes; the log: touches 3.4-3.5 m/s, real blows 12-24 m/s at the muzzle, 90 cm out)
    constexpr float BashHitSpeed = 8.0f;
    // 02/11: a fist (bare, gloved) punches from this speed of its front on (m/s)
    constexpr float FistHitSpeed = 3.8f;

    // 02/11 (user: the NPCs fall too easily from punches): his balance, as Blade & Sorcery's: each blow takes some
    // (light 0, medium 1, full 2, the hardest 3), it comes back at BalanceBack a second; down only once it is gone
    constexpr float BalanceDown = 5.0f;
    constexpr float BalanceBack = 1.2f;

    struct Balance {
      uintptr_t actor = 0;
      float     lost  = 0.0f;
      float     time  = 0.0f;
    };

    Balance  g_balance[16];
    float    g_balanceClock = 0.0f;

    float& balanceLost(uintptr_t actor) {
      Balance* oldest = &g_balance[0];

      for (Balance& b : g_balance) {
        if (b.actor == actor) {
          b.lost = std::max(0.0f, b.lost - (g_balanceClock - b.time) * BalanceBack);
          b.time = g_balanceClock;
          return b.lost;
        }

        if (b.time < oldest->time)
          oldest = &b;
      }

      *oldest = Balance { actor, 0.0f, g_balanceClock };
      return oldest->lost;
    }

    template<typename T>
    T readField(uintptr_t base, uintptr_t offset) {
      return *reinterpret_cast<const T*>(base + offset);
    }

    template<typename T>
    void writeField(uintptr_t base, uintptr_t offset, const T& value) {
      *reinterpret_cast<T*>(base + offset) = value;
    }

    VrVector3 readVector(uintptr_t base, uintptr_t offset) {
      VrVector3 v;
      std::memcpy(&v, reinterpret_cast<const void*>(base + offset), sizeof(v));
      return v;
    }

    void writeVector(uintptr_t base, uintptr_t offset, const VrVector3& v) {
      std::memcpy(reinterpret_cast<void*>(base + offset), &v, sizeof(v));
    }

    template<typename Fn>
    Fn virtualFunction(uintptr_t object, uintptr_t slot) {
      return reinterpret_cast<Fn>(readField<uintptr_t>(readField<uintptr_t>(object, 0), slot));
    }

    const char* nodeName(uintptr_t object) {
      auto name = readField<const char*>(object, VrGame::ObjectName);
      return name ? name : "(unnamed)";
    }

    /**
     * \brief Checks the functions the hit limb uses by their calls in SetTargetedLimb
     */
    bool findLimbFunctions() {
      struct Call {
        uintptr_t site;
        uintptr_t target;
      };

      const Call calls[] = {
        { VrGame::ActorGetBaseCallSite,             VrGame::ActorGetBase },
        { VrGame::ActorGetDamageLocationCallSite,   VrGame::ActorGetDamageLocation },
        { VrGame::BodyPartDataGetPartCallSite,      VrGame::BodyPartDataGetPart },
        { VrGame::BodyPartGetTypeCallSite,          VrGame::BodyPartGetType },
        { VrGame::CalcTargetedLimbDamageCallSite,   VrGame::CalcTargetedLimbDamage },
        { VrGame::WeaponGetLimbDamageMultCallSite,  VrGame::WeaponGetLimbDamageMult },
        { VrGame::HitDataSetBonusMultCallSite,      VrGame::HitDataSetBonusMult },
      };

      for (const Call& call : calls) {
        if (!VrGameMemory::callsTo(call.site, call.target))
          return false;
      }

      return true;
    }

    bool isBone(uintptr_t object) {
      auto name = readField<const char*>(object, VrGame::ObjectName);
      return name && !std::strncmp(name, BonePrefix, sizeof(BonePrefix) - 1);
    }

    /**
     * \brief Calls a function for each bone and its parent bone
     */
    template<typename Fn>
    bool forEachBone(uintptr_t node, uint32_t depth, const Fn& fn) {
      auto children = readField<const uintptr_t*>(node, VrGame::NodeChildren);
      auto count    = readField<uint16_t>(node, VrGame::NodeChildCount);
      bool parentIsBone = isBone(node);

      for (uint32_t i = 0; children && i < count; i++) {
        uintptr_t child = children[i] ? vrGameAsNode(children[i]) : 0;

        if (!child)
          continue;

        if (parentIsBone && isBone(child) && fn(node, child))
          return true;

        if (depth && forEachBone(child, depth - 1, fn))
          return true;
      }

      return false;
    }

  }


  VrMeleeSwing::~VrMeleeSwing() {
    g_meleeSwing = nullptr;
  }


  namespace {

    // 28/10: FalloutNV.esm's impact data sets, blunt and edged
    constexpr uint32_t BluntImpactSets[] = { 0x05FD3E, 0x05FD3F, 0x0668AB, 0x05FD1D, 0x019085 };
    constexpr uint32_t EdgedImpactSets[] = { 0x060A0F, 0x056D0E, 0x176A11 };
    // 31/10 (user: the claw to stick in as the knife): the claws' (the gauntlets with claws or blades, She's Embrace,
    // the Deathclaw's): FeralGhoulImpactDataSet, DeathClawGauntletImpactData, DeathClawSmGauntletImpactData,
    // ClawDataSet, GeckoClawAttack
    constexpr uint32_t ClawImpactSets[]  = { 0x07532A, 0x0553E0, 0x164258, 0x07E684, 0x145A47 };

    using WeaponWeightFn = float (__fastcall*)(const uint8_t* weapon, void* unused, bool modded);

    // (30/10: none classified yet, not even bare fists)
    const uint8_t* g_classified = reinterpret_cast<const uint8_t*>(uintptr_t(1));
    bool           g_blunt      = false;
    float          g_weight     = 0.0f;
    // 30/10: bare fists or a hand-to-hand weapon (knuckles, a claw)
    bool           g_handToHand = false;
    // 31/10: a claw (a hand-to-hand weapon with claws or blades)
    bool           g_claw       = false;
    // 03/11: the weapon's impact data set's form id (FalloutNV.esm's), 0 if not one of the game's
    uint32_t       g_impactSet  = 0;

    // 19/11 (dual melee, MODWVR 1.1.6): the LEFT hand's melee weapon classified apart: while its blow is dealt (vrMeleeLeftScope) the globals above are
    // its own, then the right's again; its damage is the game's hit (made with the right's weapon) times its base damage over the right's
    struct MeleeClass {
      const uint8_t* classified = reinterpret_cast<const uint8_t*>(uintptr_t(1));
      bool     blunt = false;
      float    weight = 0.0f;
      bool     handToHand = false;
      bool     claw = false;
      uint32_t impactSet = 0;
    };
    MeleeClass     g_otherClass;
    const uint8_t* g_leftForm   = nullptr;
    int32_t        g_leftType   = -1;
    bool           g_leftScope  = false;
    float          g_leftDamage = 1.0f;

    void swapClass() {
      std::swap(g_classified, g_otherClass.classified);
      std::swap(g_blunt, g_otherClass.blunt);
      std::swap(g_weight, g_otherClass.weight);
      std::swap(g_handToHand, g_otherClass.handToHand);
      std::swap(g_claw, g_otherClass.claw);
      std::swap(g_impactSet, g_otherClass.impactSet);
    }

    // 03/11 (user: each melee weapon's sound as in the game): the flesh ("organic") impact's sound of each impact
    // data set, FalloutNV.esm's (read from its IPDS/IPCT records)
    struct HitSound { uint32_t set, sound; };
    constexpr HitSound HitSounds[] = {
      { 0x019085, 0x033305 },   // PhysicalLargeImpactDataSet: FXMeleeHandFlesh
      { 0x056D0E, 0x056D08 },   // SwordImpactDataSet: FXMeleeSwordFlesh
      { 0x05FD1D, 0x05FD15 },   // SledgehammerImpactDataSet: FXMeleeSledgeFlesh
      { 0x05FD3E, 0x05FD3C },   // BaseballBatImpactSet: FXMeleeBaseballBatFlesh
      { 0x05FD3F, 0x05FD3D },   // PipeImpactSet: FXMeleePipeFlesh
      { 0x060A0F, 0x060A0D },   // KnifeImpactDataSet: FXMeleeKnifeFlesh
      { 0x176A11, 0x060A0D },   // (edged): FXMeleeKnifeFlesh
      { 0x0668AB, 0x0668AA },   // PoolCueImpactDataSet: FXMeleePoolCueFlesh
      { 0x07532A, 0x075329 },   // FeralGhoulImpactDataSet: FXMeleeHandFleshTear
      { 0x0553E0, 0x15EB54 },   // DeathClawGauntletImpactData: NPCDeathClawClawAtk
      { 0x164258, 0x16425A },   // DeathClawSmGauntletImpactData: NPCDeathClawSmClawAtk
      { 0x07E684, 0x07E67F },   // ClawDataSet: FXMeleeClawFlesh
      { 0x145A47, 0x145A3F },   // GeckoClawAttack: NPCGeckoClawAttack
      { 0x0789BE, 0x0789BD },   // PowerFistImpactDataSet: FXMeleePowerFistFlesh
      { 0x07DB64, 0x033305 },   // NPCHandtoHandDataSet: FXMeleeHandFlesh
      { 0x09BA4D, 0x0209DE },   // EnergyImpactBlueDataSet: FXLaserImpactConc
      { 0x164BE7, 0x1695DE },   // DisplacerGloveImpactDataSet: WPNDisplacerGlove3D
      { 0x169072, 0x120190 },   // BallisticFistImpactDataSet: WPNShotgunCaravanFire3D
      { 0x16941B, 0x1695DF },   // ZapGloveImpactDataSet: WPNZapGlove3D
    };
    // Not one of the game's sets: a claw's tear, a fist's, a blunt weapon's pipe, an edged one's knife
    constexpr uint32_t SoundTear = 0x075329, SoundHand = 0x033305, SoundPipe = 0x05FD3D, SoundKnife = 0x060A0D;

    // The weapon's impact data set, a pointer to a form among its fields (its offset not known)
    int32_t impactKind(const uint8_t* weapon) {
      for (uint32_t offset = 0x20; offset < 0x400; offset += 4) {
        uintptr_t p = readField<uintptr_t>(uintptr_t(weapon), offset);

        if (p < 0x10000 || p >= 0x7FFF0000 || (p & 3) || !VrGameMemory::readableNow(p, 0x10))
          continue;

        // 22/11 (crash on a float 3.0 taken for a pointer): a form starts with its class's table, in the executable
        uintptr_t table = readField<uintptr_t>(p, 0);

        if (table < 0x00400000 || table >= 0x01300000)
          continue;

        uint32_t id = readField<uint32_t>(p, VrGame::FormId);

        if (id >> 24)
          continue;

        g_impactSet = id;

        for (uint32_t set : BluntImpactSets)
          if (id == set)
            return 1;

        for (uint32_t set : EdgedImpactSets)
          if (id == set)
            return 0;

        for (uint32_t set : ClawImpactSets)
          if (id == set)
            return 2;
      }

      return -1;
    }

    void classify() {
      int32_t type = -1;
      const uint8_t* weapon = g_leftScope ? g_leftForm : VrWeaponDrawn::equippedWeapon(type);

      if (g_leftScope)
        type = g_leftType;

      if (weapon == g_classified)
        return;

      g_classified = weapon;
      g_blunt  = false;
      g_weight = 0.0f;
      g_handToHand = !weapon || type == 0;
      g_claw   = false;
      g_impactSet = 0;

      // 30/10: bare fists (no weapon at all) strike, they cut nothing
      if (!weapon) {
        g_blunt = true;
        return;
      }

      int32_t kind = impactKind(weapon);
      // Unknown (a mod's, unarmed): the fists' hand-to-hand blunt, the others edged as before
      g_blunt  = kind == 1 || (kind < 0 && type == 0);

      // 30/10 (user: "the claw to tear the NPCs"): a hand-to-hand weapon named for a claw tears as a blade
      if (type == 0) {
        auto name = readField<const char*>(uintptr_t(weapon), 0x34);
        std::string lower = name ? name : "";

        for (char& c : lower)
          c = char(std::tolower(static_cast<unsigned char>(c)));

        if (kind == 2 || lower.find("claw") != std::string::npos || lower.find("garra") != std::string::npos
         || lower.find("talon") != std::string::npos) {
          g_blunt = false;
          g_claw  = true;
        }

        // 03/11 (user: the claws and the others with points to go in as the knife, the nails only): any hand-to-hand
        // weapon that is not blunt (bladed gauntlets, spikes) has points ahead of the fingers as a claw
        if (!g_blunt)
          g_claw = true;
      }
      g_weight = reinterpret_cast<WeaponWeightFn>(VrGame::WeaponGetWeight)(weapon, nullptr, false);
      Logger::info(str::format("VR: The melee weapon (form ", std::hex, readField<uint32_t>(uintptr_t(weapon), VrGame::FormId),
        std::dec, ", weight ", g_weight, ") ", g_claw ? "is a claw: it scratches and sticks in" : g_blunt ? "is blunt: it strikes, it does not cut" : "is edged",
        kind < 0 ? " (its impact data set not one of the game's)" : ""));
    }

    // 05/12 (corpo a corpo, MODWVR x FNVVR; C:\src\fnv-re\corpo-a-corpo-modwvr-vs-fnvvr.md): d3d9.vrMeleeStrikerSize. MODWVR meets the body with its
    // hand's spheres (1.2 to 2.8 game units each, 0x108D7388 in its 78e7 build) and its weapon's, past fHitDepth 0.5 u on the NPC's own Havok bodies;
    // ours swept a line with no thickness against each bone's flesh (vrMeleeBoneFit), so a fist whose knuckles met his chest could pass with its
    // middle line outside it (log 052325: right swings 9 HIT, 16 MISSED; 7 of the misses 2 to 13 cm outside 'Bip01 Spine2' at 5 to 12.6 m/s).
    // The striker's own half size is added to the bone's: a fist 3.5 cm, a blunt weapon or a gun's butt 2 cm; a blade or a claw none (19/11 kept)
    // 06/12 (corpo a corpo, round 2; log 060021: in two sessions not one blow on 'Bip01 Head', the head's hits all on the neck's 7 cm capsule;
    // thrusts the NPC touch put into the head answered 'the blade's thrust hit 0 actors'): only bones with a 'Bip01' child are capsules and the
    // head has none, so the skull above the head bone was no target. d3d9.vrMeleeHeadShape: the skull as the NPC touch has it (Parts 'head':
    // the head bone up 1.6 times the neck's length, 9 cm about it)
    bool g_headShape = true;
    constexpr float HeadBeyond = 1.6f;
    constexpr float HeadRadius = 0.09f;
    uint32_t g_headLogs = 0;
    // 06/12 (round 2; log 060021: 23 of 48 thrusts the touch put in him 'hit 0 actors': the blade in his wound, no damage; Blade & Sorcery's
    // dagger pierce deals 5 to 15 at the entry): d3d9.vrMeleeStabFollowsTouch
    bool g_stabFollowsTouch = true;
    uint32_t g_stabFollowLogs = 0;
    // 06/12 (round 2, d3d9.vrMeleeFightDiag): his health read again some frames after our hit (the game takes a living one's damage in his own
    // update: read at once, 'his health fell 0' while he died of it), and our previous hit on each
    struct HealthCheck {
      uintptr_t actor = 0;
      float     before = 0.0f;
      float     dealt = 0.0f;
      uint64_t  at = 0;
      uint32_t  frames = 0;
    };
    HealthCheck g_healthCheck;
    uint32_t    g_healthLogs = 0;

    // 06/12 (round 2; log 060021 MARKs 12, 15, 17, 18: the claw 'Embrace of the Mantis King!' left 'in the wound' 29 to 42 cm from his head bone
    // as the right grip closed to take him, the weapon out of the hand for 3 s, its gauntlet a loose object): d3d9.vrMeleeWornStaysOnHand
    bool g_wornStaysOnHand = true;
    // 06/12 (d3d9.vrStabOneHit): the last swing hit (not a stab) of the right blade: whom, when (GetTickCount64)
    bool      g_stabOneHit = true;
    uintptr_t g_swingHitOn = 0;
    uint64_t  g_swingHitAt = 0;
    uint32_t  g_oneHitLogs = 0;
    uint32_t g_wornLogs = 0;

    bool g_strikerSize = true;
    constexpr float FistStriker  = 0.035f;
    constexpr float BluntStriker = 0.020f;
    uint32_t g_strikerLogs = 0;

    // 06/12 (combate, painel 'corpo-a-corpo-modwvr'; ONLY a measurement, d3d9.vrMeleeFightDiag): after the striker's size (84ca1e0f1441) the
    // logs 060259-061341 still have misses 0.5 to 13 cm outside our bone capsules at 4 to 16 m/s (32 of 70 fist / blunt misses, the claw's
    // nails 3.4 to 8.8 cm). Whether such a swing met his real body (our capsules too thin there) or passed by is not proven: the NPC touch's
    // ellipsoids fitted to the people's skin (vrNpcTouchSurfaceDistance, grown by the hand's 1 cm) are read along the striker's line each
    // frame of a swing with no hit; the MISSED line says how near that skin came ('below 0' = the line went into his drawn body)
    float g_skinMin[2] = { 1e9f, 1e9f };
    constexpr float TouchShapeGrow = 0.01f;   // vr_npc_touch.cpp HandOnSkin (gatherShapes)

    float strikerRadius(bool bash) {
      if (!g_strikerSize)
        return 0.0f;

      if (bash)
        return BluntStriker * VrGameUnitsPerMetre;

      classify();

      if (g_claw)
        return 0.0f;

      if (g_handToHand)
        return FistStriker * VrGameUnitsPerMetre;

      return g_blunt ? BluntStriker * VrGameUnitsPerMetre : 0.0f;
    }


  }


  bool vrMeleeWeaponIsBlunt() {
    classify();
    return g_blunt;
  }


  void vrMeleeLeftScope(const uint8_t* form, int32_t type) {
    if (g_leftScope || !form)
      return;

    // Its damage over the right's (the game's hit is made with the equipped weapon's): WEAP +0xA0, TESAttackDamageForm's damage
    int32_t rightType = -1;
    const uint8_t* right = VrWeaponDrawn::equippedWeapon(rightType);
    float own   = float(readField<uint16_t>(uintptr_t(form), 0xA0));
    float other = right && rightType != 0 ? float(readField<uint16_t>(uintptr_t(right), 0xA0)) : 0.0f;

    // 19/11 (the wheel's weapon in the left with bare fists in the right): the game's hit is then a fist's (about 4): its damage over that
    if (other <= 0.0f)
      other = 4.0f;
    g_leftDamage = own > 0.0f && other > 0.0f ? std::clamp(own / other, 0.2f, 5.0f) : 1.0f;
    g_leftForm  = form;
    g_leftType  = type;
    swapClass();
    g_leftScope = true;
  }


  void vrMeleeLeftScopeEnd() {
    if (!g_leftScope)
      return;

    g_leftScope = false;
    swapClass();
  }


  namespace {
    // 26/11 (d3d9.vrUnarmedRightGrab): the right hand holds an object with the physics grab: its fist neither punches nor guards
    bool g_rightHoldsObject = false;
    bool g_unarmedRightGrab = true;
    bool g_unarmedTrigger   = true;
  }


  void vrMeleeSetRightHoldsObject(bool holds) {
    g_rightHoldsObject = holds;
  }


  void vrUnarmedRightGrabConfigure(bool on) {
    g_unarmedRightGrab = on;
    Logger::info(on ? "VR: Unarmed right hand grabs (d3d9.vrUnarmedRightGrab): with no weapon or one worn on the fist drawn, the right grip takes objects as the left does (an NPC still goes to the NPC touch first); a fist holding an object does not punch"
                    : "VR: Unarmed right hand grabs off (d3d9.vrUnarmedRightGrab False): the right hand takes objects only with the weapon holstered");
  }


  bool vrUnarmedRightGrab() {
    return g_unarmedRightGrab;
  }


  void vrUnarmedTriggerConfigure(bool on) {
    g_unarmedTrigger = on;
  }


  bool vrUnarmedTrigger() {
    return g_unarmedTrigger;
  }


  void vrMeleeSetNoKnockback(bool enabled) {
    g_noKnockback = enabled;
  }


  void vrMeleeSetBoneFit(bool enabled) {
    g_boneFit = enabled;
    Logger::info(enabled ? "VR: Melee precision: each person's bone its own thickness (fingers 2 cm, hand 4.5, forearm 5, upper arm / clavicle 6, neck 7, head 10, spine 14, thigh 8, calf 6), the root none (d3d9.vrMeleeBoneFit); a hit / miss line per swing"
                         : "VR: Melee precision: every bone a 12 cm capsule as before (d3d9.vrMeleeBoneFit = False); a hit / miss line per swing");
  }


  void vrMeleeSetStrikerSize(bool enabled) {
    g_strikerSize = enabled;
    Logger::info(enabled ? "VR: Melee striker: the fist's own size (3.5 cm about its line) and a blunt weapon's or a gun butt's (2 cm) count in the hit, as MODWVR's hand and weapon spheres; blades and claws as before (d3d9.vrMeleeStrikerSize)"
                         : "VR: Melee striker: off, the fist and the weapons a line with no thickness as before (d3d9.vrMeleeStrikerSize False)");
  }


  void vrMeleeSetHeadShape(bool enabled) {
    g_headShape = enabled;
    Logger::info(enabled ? "VR: Melee head: the skull is a hit shape of its own (the head bone up 1.6 neck lengths, 9 cm about it, as the NPC touch's head) (d3d9.vrMeleeHeadShape)"
                         : "VR: Melee head: off, the head reached only through the neck's capsule as before (d3d9.vrMeleeHeadShape False)");
  }


  void vrMeleeSetStabFollowsTouch(bool enabled) {
    g_stabFollowsTouch = enabled;
    Logger::info(enabled ? "VR: Melee stab: a thrust the NPC touch put into him is dealt in that wound when no capsule met it (d3d9.vrMeleeStabFollowsTouch)"
                         : "VR: Melee stab: off, a thrust is dealt only where a capsule meets it, as before (d3d9.vrMeleeStabFollowsTouch False)");
  }


  void vrMeleeSetWornStaysOnHand(bool enabled) {
    g_wornStaysOnHand = enabled;
    Logger::info(enabled ? "VR: Melee worn: a weapon worn on the hand (fists, claws, gauntlets) is never left in the wound by the grip; its nails let go of him instead (d3d9.vrMeleeWornStaysOnHand)"
                         : "VR: Melee worn: off, a claw in him is left in the wound by the grip as a knife (d3d9.vrMeleeWornStaysOnHand False)");
  }


  bool vrMeleeKeepWornOnHand(int32_t weaponType, const char* why) {
    if (!g_wornStaysOnHand || weaponType != 0)
      return false;

    if (g_wornLogs++ < 30)
      Logger::info(str::format("VR: Melee worn: ", why ? why : "the grip", " with the claw's nails in him: the weapon worn on the hand stays on it, the nails let go of him (d3d9.vrMeleeWornStaysOnHand)"));

    return true;
  }


  void vrMeleeSetStabOneHit(bool enabled) {
    g_stabOneHit = enabled;
    Logger::info(enabled ? "VR: Melee stab: one blow, one hit: the stab's hit skipped when the same blade's swing hit him within 200 ms (d3d9.vrStabOneHit)"
                         : "VR: Melee stab: the swing and its stab both hit, as before (d3d9.vrStabOneHit False)");
  }


  void vrMeleeSetFightDiag(bool enabled) {
    g_fightDiag = enabled;
    Logger::info(enabled ? "VR: Melee AI: the fight measured (d3d9.vrMeleeFightDiag): the left fist's hit / miss line, how much of a blow he blocked, his blows on us within 0.6 s of ours on him, a 10 s summary, a blow costing over 4 ms"
                         : "VR: Melee AI: the fight's measurement lines off (d3d9.vrMeleeFightDiag False)");
  }


  void vrMeleeSetSneakKill(bool enabled) {
    g_sneakKill = enabled;
    Logger::info(enabled ? "VR: Sneak kill: a blade's sneak attack at the neck or head from behind kills at once (d3d9.vrSneakKill)"
                         : "VR: Sneak kill: off, the game's sneak attack only (d3d9.vrSneakKill = False)");
  }


  bool vrMeleeDealingAt(VrVector3& at) {
    if (!g_meleeSwing || !g_meleeSwing->dealing())
      return false;

    at = g_meleeSwing->contactPoint();
    return true;
  }


  void vrMeleeHitSound(uintptr_t actor, bool bash) {
    static void* script = nullptr;
    static bool tried = false;
    static uintptr_t lastActor = 0;
    static auto lastAt = std::chrono::steady_clock::time_point();

    if (!actor)
      return;

    classify();

    auto now = std::chrono::steady_clock::now();

    if (actor == lastActor && now - lastAt < std::chrono::milliseconds(150))
      return;

    lastActor = actor;
    lastAt    = now;

    if (!tried) {
      tried  = true;
      script = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iI\nref rSound\n"
        "Begin Function { rWho, fA, fB, fC }\nset iI to fA\nset rSound to BuildRef 0 iI\nif rSound\n"
        "rWho.PlaySound3D rSound\nendif\nEnd\n");
      Logger::info(script ? "VR: Melee sounds: the weapon's impact data set's flesh sound, played where it strikes or goes in"
                          : "VR: Melee sounds: the script did not compile, no sound");
    }

    if (!script)
      return;

    uint32_t sound = bash ? SoundPipe : g_claw ? SoundTear : g_handToHand ? SoundHand : g_blunt ? SoundPipe : SoundKnife;

    for (const HitSound& s : HitSounds)
      if (!bash && s.set == g_impactSet)
        sound = s.sound;

    static uint32_t logs = 0;

    if (logs++ < 20)
      Logger::info(str::format("VR: Melee sound ", std::hex, sound, " (impact data set ", g_impactSet, std::dec,
        bash ? ", a gun's butt" : "", ")"));

    vrNvseRunRefNumbers(script, reinterpret_cast<void*>(actor), float(sound), 0.0f, 0.0f);
  }


  namespace {
    // 07/12 (combo0712): the sound vrMeleeHitSound plays for this blow (the punch's strong sound is another one over it)
    uint32_t meleeHitSoundId(bool bash) {
      classify();
      uint32_t sound = bash ? SoundPipe : g_claw ? SoundTear : g_handToHand ? SoundHand : g_blunt ? SoundPipe : SoundKnife;

      for (const HitSound& s : HitSounds)
        if (!bash && s.set == g_impactSet)
          sound = s.sound;

      return sound;
    }
  }


  bool vrMeleeWeaponIsClaw() {
    classify();
    return g_claw;
  }


  bool vrMeleeBothFists() {
    classify();
    return g_handToHand && !g_claw;
  }


  VrMeleeHit VrMeleeSwing::updateLeftMelee(const VrGameCameraPose* hand, const VrBlade* blade, const uint8_t* form, int32_t type,
    const VrGameCameraPose& body, float dt) {
    VrMeleeHit result;
    auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

    if (!hand || !blade || !form || !player || vrNpcTouchJustHeld(0) || vrNpcTouchEditsHold()) {
      m_hasLeftBlade = false;
      m_leftSwing.reset();
      return result;
    }

    std::swap(m_swing, m_leftSwing);
    std::swap(m_blade, m_leftBlade);
    std::swap(m_hasBlade, m_hasLeftBlade);
    vrMeleeLeftScope(form, type);
    m_trackSide = 0;

    VrSegment previous = {
      vrPointFromHand(body, m_blade.a),
      vrPointFromHand(body, m_blade.b) };
    bool hadBlade = m_hasBlade;

    VrSegment current = vrBladeInWorld(*hand, *blade);
    m_blade    = { vrPointToHand(body, current.a), vrPointToHand(body, current.b) };
    m_hasBlade = true;
    m_swing.update(m_blade.b, dt);

    trackSwing(0, current, hadBlade, vrMeleeWeaponIsBlunt() ? 0.0f : EdgedHitSpeed);

    // As the right hand's: an edged one (a claw too) from 3.5 m/s at its tip, a blunt one from the swing's own speed; the targets once a swing
    if (hadBlade && m_swing.swinging() && m_swing.speed() >= (vrMeleeWeaponIsBlunt() ? 0.0f : EdgedHitSpeed)) {
      result.count = hitActors(player, previous, current, false, false);

      // 26/11 (d3d9.vrMeleeHitsObjects)
      if (!result.count)
        vrMeleeObjectStrike(1, previous, current, false);

      if (result.count && m_loggedLeftMelee++ < 60)
        Logger::info(str::format("VR: Dual melee: the left hand's ", g_blunt ? "blunt " : g_claw ? "claw " : "", "blow at ", m_swing.speed(), " m/s hit ", result.count,
          result.count > 1 ? " actors" : " actor", " (its damage x", g_leftDamage, " of the right's weapon)"));
    }

    vrMeleeLeftScopeEnd();
    m_trackSide = 1;
    std::swap(m_swing, m_leftSwing);
    std::swap(m_blade, m_leftBlade);
    std::swap(m_hasBlade, m_hasLeftBlade);
    return result;
  }


  uint32_t VrMeleeSwing::stabLeft(const VrSegment& from, const VrSegment& to, const uint8_t* form, int32_t type) {
    auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

    if (!player || !form)
      return 0;

    vrMeleeLeftScope(form, type);
    m_stabbing = true;
    uint32_t hit = hitActors(player, from, to, true, false);
    m_stabbing = false;
    vrMeleeLeftScopeEnd();

    if (m_loggedLeftMelee++ < 60)
      Logger::info(str::format("VR: Dual melee: the left hand's thrust hit ", hit, hit == 1 ? " actor" : " actors"));

    return hit;
  }


  VrMeleeHit VrMeleeSwing::updateLeftFist(
    const VrGameCameraPose*     hand,
    const VrBlade*              blade,
    const VrGameCameraPose&     body,
          float                 dt) {
    VrMeleeHit result;
    auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

    if (!hand || !blade || !player || !vrMeleeBothFists() || vrNpcTouchJustHeld(0) || vrNpcTouchEditsHold()) {
      m_hasLeftBlade = false;
      m_leftSwing.reset();
      return result;
    }

    // The right fist's state put aside: the hits read the swing's speed and its targets
    std::swap(m_swing, m_leftSwing);
    std::swap(m_blade, m_leftBlade);
    std::swap(m_hasBlade, m_hasLeftBlade);

    VrSegment previous = {
      vrPointFromHand(body, m_blade.a),
      vrPointFromHand(body, m_blade.b) };
    bool hadBlade = m_hasBlade;

    VrSegment current = vrBladeInWorld(*hand, *blade);
    m_blade    = { vrPointToHand(body, current.a), vrPointToHand(body, current.b) };
    m_hasBlade = true;
    m_swing.update(m_blade.b, dt);

    // 05/12 (d3d9.vrMeleeFightDiag): the left fist's own hit / miss line (its hits were counted in the right swing's track before)
    if (g_fightDiag) {
      m_trackSide = 0;
      trackSwing(0, current, hadBlade, FistHitSpeed);
    }

    if (hadBlade && m_swing.swinging() && m_swing.speed() >= FistHitSpeed) {
      result.count = hitActors(player, previous, current, false, false);

      // 26/11 (d3d9.vrMeleeHitsObjects)
      if (!result.count)
        vrMeleeObjectStrike(1, previous, current, false);

      if (result.count && m_loggedLeftHits < MaxLoggedHits) {
        Logger::info(str::format("VR: The left fist's punch at ", m_swing.speed(), " m/s hit ", result.count,
          result.count > 1 ? " actors" : " actor"));
        m_loggedLeftHits++;
      }
    }

    m_trackSide = 1;
    std::swap(m_swing, m_leftSwing);
    std::swap(m_blade, m_leftBlade);
    std::swap(m_hasBlade, m_hasLeftBlade);
    return result;
  }


  std::unique_ptr<VrMeleeSwing> VrMeleeSwing::install(const VrSwingConfig& config) {
    if (g_meleeSwing)
      return nullptr;

    bool found = VrGameMemory::matches(VrGame::CombatHit, VrGame::CombatHitPrologue, sizeof(VrGame::CombatHitPrologue))
      && VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
      && VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t));

    if (!found)
      return nullptr;

    // Without the limb hook, the game picks the limb along the view
    bool limbFound = findLimbFunctions()
      && VrGameMemory::redirectCall(VrGame::SetTargetedLimbCallSite, VrGame::SetTargetedLimb,
           reinterpret_cast<const void*>(&VrMeleeSwing::setTargetedLimbHook));

    Logger::info(str::format("VR: Melee weapons hit when swung faster than ", config.hitSpeed,
      " m/s, power attacks when charged"));

    if (!limbFound)
      Logger::warn("VR: The limb of melee hits could not be patched, the game picks it along the view");

    // Without it, automatic melee weapons are swung like the others and
    // the attack control is held back
    bool motorFound = VrGameMemory::redirectCall(VrGame::MeleeAttackCallSite, VrGame::MeleeAttack,
      reinterpret_cast<const void*>(&VrMeleeSwing::meleeAttackHook));

    if (motorFound)
      Logger::info("VR: Automatic melee weapons run while the trigger is held and hit what the blade touches");
    else
      Logger::warn("VR: The game's melee hits could not be patched, automatic melee weapons are only swung");

    // 17/11 (user: "defesa"): the NPCs' melee blows on the player pass through the gun's guard: every call of Actor::CombatHit inside Actor::MeleeAttack
    // (0x899200 up to CombatHit), found by scanning for the call
    {
      uint32_t hooked = 0;
      constexpr uintptr_t From = 0x00899200;

      if (VrGameMemory::readable(From, VrGame::CombatHit - From)) {
        for (uintptr_t site = From; site < VrGame::CombatHit; site++) {
          if (*reinterpret_cast<const uint8_t*>(site) == 0xE8 && VrGameMemory::callsTo(site, VrGame::CombatHit)
           && VrGameMemory::redirectCall(site, VrGame::CombatHit, reinterpret_cast<const void*>(&combatHitHook))) {
            hooked++;
            Logger::info(str::format("VR: Gun parry: the melee hit call at 0x", std::hex, site, std::dec, " passes through the gun's guard"));
          }
        }
      }

      if (!hooked)
        Logger::warn("VR: Gun parry: no melee hit call found in Actor::MeleeAttack: the gun held across a swing parries nothing");
    }

    // 19/11: the game's knockback of all our melee blows skipped (MODWVR's), see knockbackHook
    if (!g_knockbackHooked) {
      g_knockbackHooked = VrGameMemory::redirectCall(KnockbackCallSite, KnockbackImpulse, reinterpret_cast<const void*>(&knockbackHook));
      Logger::info(g_knockbackHooked
        ? str::format("VR: Melee knockback: the game's shove at 0x", std::hex, KnockbackCallSite, std::dec,
            g_noKnockback ? " skipped for all our melee blows: blade, stab, claw, fist, blunt, gun butt, automatic (d3d9.vrMeleeNoKnockback)" : " kept (d3d9.vrMeleeNoKnockback = False)")
        : str::format("VR: Melee knockback: the call at 0x", std::hex, KnockbackCallSite, std::dec, " does not verify: our melee blows still shove them back"));
    }

    std::unique_ptr<VrMeleeSwing> swing(new VrMeleeSwing(config, motorFound));
    g_meleeSwing = swing.get();
    return swing;
  }


  namespace {
    // 06/12 (d3d9.vrMeleeFightDiag): his health 4 frames after our hit, if he is still in the game's process list
    void healthCheckTick() {
      HealthCheck& h = g_healthCheck;

      if (!h.actor || ++h.frames < 4)
        return;

      uintptr_t actor = h.actor;
      h.actor = 0;
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      bool listed = false;

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end && !listed; i++)
        listed = actors[i] == actor;

      if (!listed || g_healthLogs >= 120)
        return;

      g_healthLogs++;
      uintptr_t values = actor + VrGame::ActorValueOwnerBase;
      float health = virtualFunction<GetAvFloatFn>(values, VrGame::AvOwnerFloatSlot)(values, nullptr, VrGame::AvHealth);
      bool teammate = VrGameMemory::readable(actor + 0x18D, 1) && readField<uint8_t>(actor, 0x18D) != 0;
      Logger::info(str::format("VR: Melee AI: his health ", GetTickCount64() - h.at, " ms after our hit (", std::hex,
        readField<uint32_t>(actor, VrGame::FormId), std::dec, "): fell ", h.before - health, " of the ", h.dealt, " dealt (", h.before, " -> ", health, ")",
        teammate ? "; he is the player's teammate (Actor +0x18D)" : "", h.before - health <= 0.0f && h.dealt > 0.0f ? ": NOTHING taken" : ""));
    }
  }


  VrMeleeHit VrMeleeSwing::update(
    const VrGameCameraPose*     hand,
    const VrBlade*              blade,
          bool                  automatic,
          bool                  power,
    const VrGameCameraPose&     head,
    const VrGameCameraPose&     body,
          float                 dt,
          bool                  bash) {
    VrMeleeHit result;
    g_balanceClock += std::max(dt, 0.0f);
    fightSummary();
    healthCheckTick();

    auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

    if (bash != m_bash) {
      m_bash = bash;
      m_swing.reset();
      m_guard.reset();
      m_gunGuard.reset();
      m_hasBlade = false;
    }

    if (!hand || !blade || !player) {
      m_hasBlade  = false;
      m_automatic = false;
      m_motorHits = 0;
      m_swing.reset();
      m_guard.reset();
      return result;
    }

    // Where the blade was on the previous frame, moved and turned with the
    // body since
    VrSegment previous = {
      vrPointFromHand(body, m_blade.a),
      vrPointFromHand(body, m_blade.b) };
    bool hadBlade = m_hasBlade;

    // 22/11 (self-hit): the blade just came to the hand
    if (!hadBlade || !g_selfBladeSince)
      g_selfBladeSince = GetTickCount64();

    VrSegment current = vrBladeInWorld(*hand, *blade);

    m_blade    = { vrPointToHand(body, current.a), vrPointToHand(body, current.b) };
    m_hasBlade = true;
    m_automatic = automatic && m_motorFound;
    m_trackSide = 1;

    bool wasGuarding = m_guard.guarding();

    // 31/10 (user, the log: holding him with the right hand, its grip punched him and raised the guard; the hold
    // editor's other hand too): the fist neither strikes nor guards while its hand holds someone or the hold editor is
    // on, nothing strikes while the hold editor moves a hand's place
    bool holding = (g_handToHand && (vrNpcTouchJustHeld(1) || vrNpcTouchHoldEditOn() || g_rightHoldsObject)) || vrNpcTouchEditsHold();

    m_swing.update(m_blade.b, dt);
    // 19/11 (precision): the swing's hit / miss line (a blade from 3.5 m/s, a fist from 3.8, a gun's butt from 8, a blunt one from the swing's own)
    if (!m_automatic)
      trackSwing(1, current, hadBlade && !holding, m_bash ? BashHitSpeed : vrMeleeWeaponIsBlunt() ? (g_handToHand && !g_claw ? FistHitSpeed : 0.0f) : EdgedHitSpeed);
    m_guard.update(!m_bash && vrIsGuardPose(head, current) && !holding, m_swing.swinging(), dt);

    // 17/11 (user: "defesa"): the gun across the front, held (not swung): the game's block control stays untouched (it would aim the gun)
    m_gunGuard.update(m_bash && vrOptionsGunParry() && vrIsGuardPose(head, current) && !holding, m_swing.swinging(), dt);

    if (m_gunGuard.guarding()) {
      g_gunGuardAt = GetTickCount64();
      g_guardHead  = head;
    }

    if (m_guard.guarding() && !wasGuarding && m_loggedGuards < MaxLoggedHits) {
      Logger::info("VR: The melee weapon is held as a guard, the game's block control is held");
      m_loggedGuards++;
    }

    // Hits the game decided since the last frame, dropped if the weapon in
    // the hand is no longer automatic
    uint32_t motorHits = std::min(m_motorHits.exchange(0), MaxMotorHitsPerFrame);

    for (uint32_t i = 0; i < motorHits && m_automatic; i++)
      result.count += hitWithMotor(player, current);

    if (!hadBlade || !m_swing.swinging() || holding)
      return result;

    if (!m_bash && !vrMeleeWeaponIsBlunt() && m_swing.speed() < EdgedHitSpeed) {
      // 22/11 (MODWVR 1.1.7 self-hit; user: pushing the knife into us did nothing): a slower stab into our own body
      if (!m_automatic && !(g_handToHand && !g_claw) && !g_leftScope && !m_swing.hasHit(player)
       && vrSelfHitMelee(previous, current, false, m_swing.speed(), g_selfBladeSince, BlowNames[BlowStab])) {
        m_swing.addHit(player);
        result.count++;
      }

      return result;
    }

    // 02/11 (user: just touching him with the hands hurts him; the log: touches 2.6-2.9 m/s, punches 4.2 m/s and up)
    if (!m_bash && g_handToHand && !g_claw && m_swing.speed() < FistHitSpeed)
      return result;

    // 02/11: a gun moved about while aiming does not strike; a real swing of it does
    if (m_bash && m_swing.speed() < BashHitSpeed)
      return result;

    // 17/11 (user: "coronhada", campaign and PvP): the menu's switch; 0.8 s between blows; the butt or the side leads, not the muzzle (a gun pushed forward as one
    // aims, or the arm's reach to the left hand's reload, is no blow)
    if (m_bash) {
      if (!vrOptionsGunBash() || g_balanceClock < m_bashReadyAt)
        return result;

      VrVector3 way  = (current.a + current.b) * 0.5f - (previous.a + previous.b) * 0.5f;
      VrVector3 axis = current.b - current.a;
      float wayLength = vrLength(way), axisLength = vrLength(axis);

      if (wayLength > 1e-4f && axisLength > 1e-4f && vrDot(way, axis) / (wayLength * axisLength) > 0.8f) {
        if (m_loggedBashRefusals++ < 6)
          Logger::info("VR: Gun bash: not a blow, the muzzle leads (the gun pushed along its barrel); the butt or the side must lead");

        return result;
      }
    }

    uint32_t swingHits = hitActors(player, previous, current, false, power);

    // 26/11 (d3d9.vrMeleeHitsObjects, upstream v0.11): no actor touched: the world's objects (on the main loop, the game's object hit)
    if (!swingHits && !m_bash)
      vrMeleeObjectStrike(0, previous, current, power);

    if (m_bash && swingHits)
      m_bashReadyAt = g_balanceClock + 0.8f;

    result.count += swingHits;
    result.power  = swingHits && power;

    if (m_bash && swingHits)
      vrStatsAdd(VrStatK::GunBash);   // 06/12 round 12 (perf-0512)

    if (swingHits && m_loggedHits < MaxLoggedHits) {
      Logger::info(str::format(m_bash ? "VR: Gun bash at " : "VR: Melee swing at ", m_swing.speed(), " m/s hit ", swingHits,
        swingHits > 1 ? " actors" : " actor", power ? " with a power attack" : ""));
      m_loggedHits++;
    }

    return result;
  }


  bool vrMeleeSelfBlow(bool on) {
    g_selfBlow = on;
    return g_knockbackHooked;
  }


  int32_t vrMeleeImpactKindOf(const uint8_t* weapon) {
    if (!weapon || !VrGameMemory::readable(uintptr_t(weapon), 0x400))
      return -1;

    uint32_t kept = g_impactSet;
    int32_t kind = impactKind(weapon);
    g_impactSet = kept;
    return kind;
  }


  bool vrMeleeGunGuarding() {
    return vrOptionsGunParry() && g_gunGuardAt && GetTickCount64() - g_gunGuardAt < 250;
  }


  bool vrMeleeParryTaken() {
    return g_parries.exchange(0) != 0;
  }


  namespace {
    // 05/11: a running automatic weapon hits at the game's pace, however slowly it moves: not softened as a slow swing
    bool  g_motorHit = false;
    // 10/11 (user: the punch and the melee weapons "all back as in 1.0"): what came after 1.0 left out: the damage's share
    // and the slow swing softer, a creature's part cut by the game's, a blunt killing blow bursting the part
    constexpr bool AfterV10 = false;
  }


  uint32_t VrMeleeSwing::hitWithMotor(uint8_t* player, const VrSegment& blade) {
    // The blade where it is now, however slowly it moves
    g_motorHit = true;
    uint32_t count = hitActors(player, blade, blade, true, false);
    g_motorHit = false;

    if (count && m_loggedMotorHits < MaxLoggedHits) {
      Logger::info(str::format("VR: The running automatic melee weapon hit ", count,
        count > 1 ? " actors" : " actor"));
      m_loggedMotorHits++;
    }

    return count;
  }


  uint32_t VrMeleeSwing::stab(const VrSegment& from, const VrSegment& to) {
    auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);
    // As the automatic weapon's hits: not once per swing; 28/10: a thrust cuts nothing off
    // 06/12 (d3d9.vrStabOneHit): the swing that drove it in already hit him: the blade goes in, no second hit
    {
      uintptr_t inActor = 0, inBone = 0;

      if (g_stabOneHit && !g_leftScope && vrNpcTouchBladeIn(inActor, inBone) && inActor && inActor == g_swingHitOn
       && GetTickCount64() - g_swingHitAt < 200) {
        if (g_oneHitLogs++ < 40)
          Logger::info(str::format("VR: Melee stab: the thrust's hit skipped: the same blade's swing hit him ", GetTickCount64() - g_swingHitAt,
            " ms ago (one blow, one hit; d3d9.vrStabOneHit)"));

        return 1;
      }
    }

    m_stabbing = true;
    uint32_t hit = player ? hitActors(player, from, to, true, false) : 0;

    // 06/12 (d3d9.vrMeleeStabFollowsTouch): no capsule met it, but the NPC touch has the blade in his wound: dealt there
    uintptr_t inActor = 0, inBone = 0;

    if (!hit && player && g_stabFollowsTouch && vrNpcTouchBladeIn(inActor, inBone) && inActor && inBone
     && inActor != reinterpret_cast<uintptr_t>(player)) {
      VrVector3 way = to.b - from.b;

      if (vrLength(way) < 1e-3f)
        way = to.b - to.a;

      m_forcedActor = inActor;
      m_forcedBone  = inBone;
      m_forcedAt    = to.b;
      m_forcedWay   = way * (1.0f / std::max(vrLength(way), 1e-4f));
      hit = hitActors(player, from, to, true, false);
      m_forcedActor = 0;
      m_forcedBone  = 0;

      if (g_stabFollowLogs++ < 60)
        Logger::info(str::format("VR: Melee stab: the thrust in his wound at '", nodeName(inBone), "' met no capsule: ",
          hit ? "dealt there (the NPC touch's place)" : "not dealt either", " (d3d9.vrMeleeStabFollowsTouch)"));
    }

    m_stabbing = false;
    return hit;
  }


  namespace {
    // 07/12 (spidy0712): the strongest hit's force (0..1, vr_punch_feel.cpp) since vrMeleeTakeHitStrength, for the haptic by force
    float g_hitStrength = 0.0f;
  }


  float vrMeleeTakeHitStrength() {
    float f = g_hitStrength;
    g_hitStrength = 0.0f;
    return f;
  }


  uint32_t VrMeleeSwing::hitActors(uint8_t* player, const VrSegment& from, const VrSegment& to, bool motor, bool power) {
    auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

    if (!actors || end > MaxProcessActors)
      return 0;

    auto combatHit = reinterpret_cast<CombatHitFn>(VrGame::CombatHit);
    uint32_t count = 0;
    // 28/10: a blunt weapon strikes (it cuts nothing, its momentum moves them)
    bool blunt = vrMeleeWeaponIsBlunt() || m_bash;
    // 07/12 (spidy0712; lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0): the blow's force from the speed we already
    // measure (relative to the body), 2.2 -> 0, 7.5 m/s -> 1; only the hit stop and the haptic use it (our hit speeds stay as they are)
    float strength = vrPunchStrength(m_swing.speed());
    // A punch (a fist or a hand-to-hand weapon, not a claw), swung (not a thrust, not the running motor, not the NPC touch's wound)
    bool punch = g_handToHand && !g_claw && !m_bash && !m_stabbing && !motor && !m_forcedActor;

    for (uint32_t i = 0; i < end; i++) {
      uintptr_t actor = actors[i];

      // The running weapon hits at the game's pace, a swing once per target
      if (!actor || actor == reinterpret_cast<uintptr_t>(player)
       || (!motor && m_swing.hasHit(reinterpret_cast<void*>(actor))))
        continue;

      auto vtable = readField<uintptr_t>(actor, 0);

      if (!(reinterpret_cast<IsActorFn>(readField<uintptr_t>(vtable, VrGame::RefIsActorSlot))(actor, nullptr) & 0xFF))
        continue;

      Contact contact;

      if (!findContact(actor, from, to, contact))
        continue;

      // 07/12 (spidy0712, d3d9.vrPunchInward; lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0): a punch on his
      // trunk or head counts only going into him (towards his middle or his head); a graze or the fist pulled back is no punch.
      // Not counted as his hit this swing: the same fist may still land on him going in
      if (punch && vrPunchInwardOn()) {
        uintptr_t root = reinterpret_cast<Get3DFn>(readField<uintptr_t>(vtable, VrGame::RefGet3DSlot))(actor, nullptr);
        uintptr_t node = root ? vrGameAsNode(root) : 0;

        if (!vrPunchInwardAccepts(actor, node, contact.bone, nodeName(contact.bone), contact.skull, contact.hit.location,
              contact.hit.direction, m_swing.speed()))
          continue;
      }

      m_swing.addHit(reinterpret_cast<void*>(actor));

      // The game asks for the limb while it computes the hit, see setTargetedLimb
      m_contact = contact;
      m_dealt   = Dealt();

      // 05/12 (d3d9.vrMeleeFightDiag): his health before, the blow's cost from here
      auto blowStart = std::chrono::steady_clock::now();

      if (g_fightDiag) {
        uintptr_t values = actor + VrGame::ActorValueOwnerBase;
        m_dealt.healthBefore = virtualFunction<GetAvFloatFn>(values, VrGame::AvOwnerFloatSlot)(values, nullptr, VrGame::AvHealth);
      }

      // 28/10 (user: hold him and cut his head or an arm off): held by the other hand, or charged, a blow at the head,
      // an arm or a leg cuts it off instead (before the hit, which could kill him first; head 2 as head 1)
      // 28/10 (user: a knife barely touching killed him): a real blow, the tip at CutSpeed at least
      // 28/10 (user: cut more parts off): a corpse too, part by part
      // 09/11 (user: holding him, the blows do nothing; the log: "limb 1 not cut, the hand holds him by it"): one a hand
      // holds is not cut (02/11), so his blow is the game's hit, not a cut swallowed
      // 10/11 (user: "holding him in my hand, I want it to cut the head"): one held cut too; nothing cut, the game's hit
      if (!blunt && !m_stabbing && (power || (vrNpcTouchCanCut(actor) && m_swing.speed() >= CutSpeed))) {
        // 28/10 (user: the neck takes the head off, the crook of the arm the forearm): the point struck on his
        // skeleton; the game's own part where his skeleton is not a person's
        int32_t part = vrNpcTouchCutLimbAt(actor, contact.hit.location);
        int32_t game = part < 0 ? contactPart(actor) : part;
        part = part < 0 && game >= 1 && game <= 12 && !vrNpcTouchIsPerson(actor) ? game : part;

        if (part >= 1 && part <= 12 && vrNpcTouchSever(actor, part == 2 ? 1 : part, contact.hit.location)) {
          vrMeleeHitSound(actor);
          count++;
          continue;
        }
      }
      // 28/10 (user: a stab at the neck killed him before the head came off): if this blow kills him, the part
      // struck comes off
      if (!blunt && !m_stabbing && !vrNpcTouchIsDead(actor)) {
        int32_t struck = vrNpcTouchCutLimbAt(actor, contact.hit.location);

        // 05/11: a creature's by the game's own part (its body part data says what it can lose, see severOnly)
        if (AfterV10 && struck < 0 && !vrNpcTouchIsPerson(actor)) {
          int32_t game = contactPart(actor);
          struck = game >= 1 && game <= 12 ? game : struck;
        }

        if (struck >= 1)
          vrNpcTouchCutIfKilled(actor, struck == 2 ? 1 : struck, contact.hit.location);
      }

      // 30/10 (Blade & Sorcery: a slash across the neck is deadly, x32): an edge drawn across his neck at 3 m/s or
      // more kills him (it is not cut off: that takes a charged blow or him held)
      if (!blunt && !m_stabbing && m_swing.speed() >= 3.0f && !vrNpcTouchIsDead(actor)
       && vrNpcTouchNeckAt(actor, contact.hit.location)) {
        Logger::info(str::format("VR: A slash across the neck at ", m_swing.speed(), " m/s: deadly"));
        vrNpcTouchKillNow(actor);
      }

      bool aliveBefore = !vrNpcTouchIsDead(actor);
      // 07/12 (spidy0712): a blow of impact (a punch, a blunt weapon's swing, a gun's butt); not a blade, a claw, a thrust or the running
      // automatic weapon
      bool impactBlow = !m_stabbing && !motor && !m_forcedActor && (m_bash || (g_handToHand && !g_claw) || (blunt && !g_handToHand));
      const char* impactKind = m_bash ? "gun butt" : g_handToHand ? "punch" : "blunt weapon";
      // 07/12 (combo0712, d3d9.vrPunchCombo; lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0): blows of impact on
      // the same one alive within 3.5 s add up (+10 % a blow up to x1.5 of the game's damage); every 5th is the finisher (x2.5, a
      // longer stop, both hands buzz, he is knocked down). Counted before the game's hit: its damage taken in setTargetedLimb
      VrPunchComboHit combo = impactBlow && aliveBefore ? vrPunchComboHit(actor, strength, impactKind) : VrPunchComboHit();
      bool finisherKnock = combo.finisher && vrPunchFinisherKnockdownOn();

      m_dealing = true;
      // 19/11: none of our blows gets the game's shove (knockbackHook); its kind for the log
      g_playerBlow = m_bash ? BlowGunButt : m_stabbing ? BlowStab : g_claw ? BlowClaw : g_handToHand ? BlowFist
        : (motor && m_automatic) ? BlowAutomatic : blunt ? BlowBlunt : BlowBlade;
      g_comboDamage   = combo.n ? combo.mult : 1.0f;   // 07/12 (combo0712)
      g_finisherShove = finisherKnock;
      // A power attack only when charged, see findings/melee.md §12
      vrStatsHitCostBegin();   // 06/12 round 21 (perf-0512): our hooks inside the game's hit timed for the 'Melee cost' line
      auto gameHitStart = std::chrono::steady_clock::now();
      combatHit(player, nullptr, reinterpret_cast<void*>(actor), power ? 1 : 0, nullptr, 0);
      auto gameHitEnd = std::chrono::steady_clock::now();
      double hitParts[uint32_t(VrHitCost::Count)] = { };
      vrStatsHitCostEnd(hitParts);
      g_playerBlow = -1;
      g_comboDamage   = 1.0f;
      g_finisherShove = false;
      m_dealing = false;

      // 07/12 (combo0712): the combo's line, with the damage the game took (after our share)
      if (combo.n)
        vrPunchComboNote(actor, combo, m_dealt.seen ? m_dealt.healthDamage : -1.0f, vrNpcTouchIsDead(actor));

      // 07/12 (spidy0712, d3d9.vrHitStop; lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0): a blow of impact on one
      // alive: the world stops a moment (vr_punch_feel.cpp, on the game's main loop); 07/12 (combo0712): the finisher's longer stop
      if (aliveBefore && impactBlow)
        vrHitStopRequest(strength, impactKind, combo.finisher);

      // 07/12 (combo0712, d3d9.vrPunchImpactSound / d3d9.vrPunchImpactFx): the strong impact sound and the game's impact effect where it
      // landed (the game's own sounds and models), bigger the harder; the finisher at the most
      if (impactBlow)
        vrPunchImpactEffects(actor, contact.bone, contact.hit.location, combo.finisher ? 1.0f : strength, combo.finisher, g_handToHand && !m_bash,
          meleeHitSoundId(m_bash));

      // 06/12 (d3d9.vrStabOneHit): a right blade's swing hit (not a stab, not the running motor): for the stab that may follow
      if (!m_stabbing && !motor && !g_leftScope && !m_bash) {
        g_swingHitOn = actor;
        g_swingHitAt = GetTickCount64();
      }

      // 05/12 (d3d9.vrMeleeFightDiag): our blow landed on one alive: for his next blow on us, and the summary
      if (g_fightDiag && aliveBefore) {
        uint64_t nowMs = GetTickCount64();
        uint64_t prevMs = g_lastBlowAt.load();
        m_dealt.sincePrevMs = g_lastBlowOn.load() == actor && prevMs ? int64_t(nowMs - prevMs) : -1;

        // 06/12: his health read again a few frames later (see g_healthCheck)
        if (m_dealt.healthBefore >= 0.0f)
          g_healthCheck = { actor, m_dealt.healthBefore, m_dealt.seen ? m_dealt.healthDamage : 0.0f, nowMs, 0 };

        g_lastBlowOn = actor;
        g_lastBlowAt = nowMs;
        g_ourBlows++;

        if (m_dealt.seen && m_dealt.blocked > 0.0f) {
          g_ourBlocked++;
          g_blockedSum += std::min(m_dealt.blocked, 1.0f);
        }
      }

      // 06/12 (d3d9.vrMeleeHeadShape): a hit on the skull's own shape (none reached it before)
      if (contact.skull && g_headLogs++ < 40)
        Logger::info(str::format("VR: Melee head: the ", m_stabbing ? "thrust" : "swing", " met his skull's shape (", std::hex, readField<uint32_t>(actor, VrGame::FormId), std::dec,
          ") at ", m_swing.speed(), " m/s; the game's limb: ", m_dealt.limbSet && m_dealt.limb ? m_dealt.limb : "?", " (d3d9.vrMeleeHeadShape)"));

      // 05/12 (d3d9.vrMeleeStrikerSize): a hit only the striker's own size made (its line passed outside the flesh)
      if (contact.lineGap > 0.0f) {
        g_strikerMade++;

        if (g_strikerLogs++ < 40)
          Logger::info(str::format("VR: Melee striker: the ", m_bash ? "gun butt's 2" : g_handToHand ? "fist's 3.5" : "blunt weapon's 2", " cm made this hit: its line passed ",
            contact.lineGap / VrGameUnitsPerMetre * 100.0f, " cm outside the '", nodeName(contact.bone), "' flesh (", contact.radius / VrGameUnitsPerMetre * 100.0f,
            " cm) at ", m_swing.speed(), " m/s"));
      }
      // 10/11 (the audit): a guest's blow's damage to the host's game too
      vrNetNoteMeleeHit(actor);

      // 06/11 (user: a sledgehammer's blow bursts the part struck): a blow that kills, from a weapon whose On Hit in its record
      // says "explode only" (the game's 0x008A16B0, 2): that part bursts, if the skeleton's data lets it. Others as ever
      if (AfterV10 && aliveBefore && blunt && !m_bash && !m_stabbing && vrNpcTouchIsDead(actor)) {
        int32_t type = -1;
        const uint8_t* weapon = VrWeaponDrawn::equippedWeapon(type);
        // The record's On Hit (WEAP +0x128, read by the game's 0x008A16B0): 2 explode only; a heavy one (a rolling pin has it too)
        int32_t onHit = weapon ? readField<int32_t>(uintptr_t(weapon), 0x128) : 0;
        static uint32_t logs = 0;

        if (logs++ < 20)
          Logger::info(str::format("VR: A killing blow with a blunt weapon, its On Hit ", onHit, onHit == 2 && g_weight >= 8.0f ? ": the part struck bursts" : ""));

        if (onHit == 2 && g_weight >= 8.0f) {
          int32_t struck = vrNpcTouchCutLimbAt(actor, contact.hit.location);

          if (struck < 0) {
            int32_t game = contactPart(actor);
            struck = game >= 1 && game <= 12 ? game : struck;
          }

          if (struck >= 1)
            vrNpcTouchBlowUp(actor, struck == 2 ? 1 : struck, contact.hit.location);
        }
      }

      // 03/11 (user: the knife's, the bat's, the claw's sound missing): the weapon's flesh sound as the game's
      vrMeleeHitSound(actor, m_bash);

      // 03/11 (user: the Bear Trap Fist snaps on the punch that hits): its jaws, if the weapon has them
      if (g_handToHand && !m_bash)
        vrWeaponHandSnapTrap();

      // 30/10 (user: the NPCs to move as in Blade & Sorcery when the fist or the claw hits): its punch's push level by
      // the hand's speed (Damager_Punch: past 4, 6, 12, 24 m/s), the head and the legs one step harder, and the
      // reaction its HumanMedium brain gives in combat: a light, medium or full stagger (the part thrown back, a
      // step back) or down
      // 30/10 (user: bats, hammers and clubs threw the NPCs far; "on the head a little shake, hard and he goes aside"):
      // blunt weapons by Blade & Sorcery's blunt push levels (past 4, 7.5, 9, 12, 24 m/s), the swing's speed times
      // the weapon's heft (at most 1.5), the same reactions; down only at the top levels, a small push
      // 03/11 (user: the claw throws the NPCs; it must only stick in): a claw pushes, staggers and fells no one
      if ((g_handToHand || blunt) && !g_claw && !vrNpcTouchIsDead(actor)) {
        enum Reaction { Light, Medium, Full, Down };
        static constexpr Reaction Table[5][2] = {
          { Light, Light }, { Light, Medium }, { Light, Full }, { Medium, Down }, { Down, Down } };
        static constexpr const char* Names[] = { "light", "medium", "full", "down" };

        bool fist  = g_handToHand;
        float heft = fist ? 1.0f : std::clamp(std::sqrt(std::max(g_weight, 1.0f) / 3.0f), 0.7f, 1.5f);
        // 02/11: a gun's muzzle moves twice as fast as the middle of it, which strikes
        float speed = m_swing.speed() * heft * (power ? 1.3f : 1.0f) * (m_bash ? 0.5f : 1.0f);
        // 01/11: realistic VR swing/punch speed thresholds (m/s) so solid punches trigger visible flinch, turning and stagger
        uint32_t level = fist
          ? (speed > 6.0f ? 4 : speed > 4.8f ? 3 : speed > 3.6f ? 2 : speed > 2.6f ? 1 : 0)
          : (speed > 10.0f ? 4 : speed > 7.5f ? 3 : speed > 5.0f ? 2 : speed > 3.5f ? 1 : 0);
        int32_t limb = contactPart(actor);
        bool harsh = limb == 1 || limb == 2 || (limb >= 7 && limb <= 12);
        Reaction reaction = Table[level][harsh ? 1 : 0];

        // 02/11: down only once his balance is gone (two or three hard blows close together); before, a full stagger
        {
          float& lost = balanceLost(actor);
          lost += float(reaction == Light ? 0 : reaction == Medium ? 1 : reaction == Full ? 2 : 3) + (power ? 1.0f : 0.0f);

          if (reaction == Down && lost < BalanceDown)
            reaction = Full;
          else if (lost >= BalanceDown && level >= 2) {
            reaction = Down;
            lost = 0.0f;
          }

          // 07/12 (combo0712, d3d9.vrPunchFinisherKnockdown): the combo's finisher always knocks him down, harder (PushActorAway 4, not 2)
          if (finisherKnock) {
            reaction = Down;
            lost = 0.0f;
          }
        }

        vrNpcTouchKick(actor, contact.hit.location, contact.hit.direction,
          (reaction == Light ? 0.35f : reaction == Medium ? 0.60f : 0.90f) * (fist ? 1.0f : 1.15f));
        vrNpcTouchBlow(actor, contact.hit.location, contact.hit.direction, speed,
          fist ? 0.6f : std::clamp(g_weight * 0.45f, 0.5f, 10.0f));

        if (reaction == Down)
          vrNpcTouchKnockDown(actor, finisherKnock ? 0.5f : 0.0f);
        else if (reaction != Light)
          vrNpcTouchStagger(actor, contact.hit.direction, (reaction == Medium ? 0.12f : 0.25f) * (fist ? 1.0f : heft), contact.hit.location);

        // 30/10 (Blade & Sorcery: a blow while he gets up puts him down again)
        // 02/11: only a blow that would put him down keeps him down
        if (reaction == Down)
          vrNpcTouchHitWhileDown(actor);

        // 03/11 (user: bruises from the punches): a blunt blow bruises the skin where it lands (darker the harder,
        // and blow after blow there); only a weapon's blow that fells him splits it and bleeds
        if (contact.bone) {
          // 04/11 (user: hitting a face shows no bruise; the blow's point is on the bone, inside him: its mouth hidden): on
          // the skin facing the blow, on the part's own bone, wider and darker
          static constexpr float Dark[] = { 0.6f, 0.75f, 0.9f, 1.0f };
          VrVector3 way = contact.hit.direction;
          VrVector3 skin = contact.hit.location;
          uintptr_t bruiseBone = contact.bone;

          if (vrLength(way) < 1e-3f)
            way = contact.hit.location - readVector(contact.bone, VrGame::ObjectWorldTranslation);

          vrNpcTouchSkinFacing(actor, contact.hit.location, way, skin, bruiseBone);

          vrBruiseAdd(actor, bruiseBone, skin, way, fist ? 0.05f : 0.06f, Dark[reaction]);
          // 10/11 (co-op): on his copy too
          vrNetNoteWound(2, actor, bruiseBone, skin, way, way, fist ? 0.05f : 0.06f, Dark[reaction]);

          if (!fist && !m_bash && reaction == Down) {
            vrBleedAdd(actor, contact.bone, contact.hit.location);
            vrNetNoteWound(3, actor, contact.bone, contact.hit.location, VrVector3 { }, VrVector3 { }, 0.0f, 0.0f);
          }
        }



        if (g_fightDiag)
          g_reactionCount[uint32_t(reaction)]++;

        if (m_reactionLogs++ < 60 || finisherKnock)
          Logger::info(str::format("VR: A ", fist ? (blunt ? "punch" : "claw") : "blunt blow", " at ", speed,
            " m/s (level ", level, harsh ? ", head or legs" : "", "): ", Names[reaction], finisherKnock ? " (the combo's FINISHER: knocked down, force 4)" : ""));
      }
      // 07/12 (combo0712, d3d9.vrPunchFinisherKnockdown): the finisher killed him: his ragdoll thrown harder along the blow
      else if (finisherKnock && vrNpcTouchIsDead(actor)) {
        vrNpcTouchKick(actor, contact.hit.location, contact.hit.direction, 0.9f);
        vrNpcTouchBlow(actor, contact.hit.location, contact.hit.direction, std::max(m_swing.speed(), 6.0f) * 1.5f,
          g_handToHand ? 4.0f : std::clamp(g_weight * 0.45f, 4.0f, 10.0f));
        Logger::info(str::format("VR: PunchCombo FINISHER killed him: his body thrown along the blow at ", std::max(m_swing.speed(), 6.0f) * 1.5f, " m/s"));
      }
      // 28/10: the part hit kicked along the blow; a dead one's ragdoll given its momentum
      else if (blunt) {
        float speed = m_swing.speed();
        float heft  = std::clamp(std::sqrt(std::max(g_weight, 1.0f) / 3.0f), 0.7f, 2.2f);
        vrNpcTouchKick(actor, contact.hit.location, contact.hit.direction, 0.5f);
        vrNpcTouchBlow(actor, contact.hit.location, contact.hit.direction, speed * heft * (power ? 1.3f : 1.0f),
          std::clamp(g_weight * 0.45f, 0.5f, 10.0f));
      } else if (!g_claw) {
        vrNpcTouchKick(actor, contact.hit.location, contact.hit.direction, power ? 0.5f : 0.3f);
      }

      // 28/10: the cut it leaves (the way in: from the bone's axis out to the skin there); none from a blunt one
      // 30/10 (user: where the knife strikes, it bleeds)
      // 03/11: a claw's tear too (its reactions above no longer run)
      if (contact.bone && !blunt && (!g_handToHand || g_claw)) {
        vrBleedAdd(actor, contact.bone, contact.hit.location);
        vrNetNoteWound(3, actor, contact.bone, contact.hit.location, VrVector3 { }, VrVector3 { }, 0.0f, 0.0f);
      }

      if (contact.bone && !blunt) {
        VrVector3 out = contact.hit.location - readVector(contact.bone, VrGame::ObjectWorldTranslation);
        vrWoundAdd(actor, contact.bone, contact.hit.location, out * -1.0f, contact.hit.direction,
          power ? 0.014f : 0.010f, power ? 3.5f : 2.5f);
        vrNetNoteWound(1, actor, contact.bone, contact.hit.location, out * -1.0f, contact.hit.direction,
          power ? 0.014f : 0.010f, power ? 3.5f : 2.5f);
      }

      // 19/11: the kill from behind, sneaking (see g_sneakKill)
      if (g_sneakKill && aliveBefore && !blunt && !m_bash && (!g_handToHand || g_claw) && !vrNpcTouchIsDead(actor)
       && m_dealt.seen && (m_dealt.flags & VrGame::HitFlagSneakAttack)) {
        bool head = m_dealt.part == 1 || m_dealt.part == 2 || m_dealt.part == 13;
        bool neck = vrNpcTouchNeckAt(actor, contact.hit.location);
        VrVector3 him = readVector(actor, VrGame::RefLocation);
        VrVector3 me  = readVector(reinterpret_cast<uintptr_t>(player), VrGame::RefLocation);
        float heading = readField<float>(actor, VrGame::RefHeading);
        VrVector3 toMe = { me.x - him.x, me.y - him.y, 0.0f };
        float apart = vrLength(toMe);
        float front = apart > 1e-3f ? (toMe.x * std::sin(heading) + toMe.y * std::cos(heading)) / apart : 0.0f;
        bool behind = front < -0.17f;

        if (g_sneakKillLogs < 40) {
          g_sneakKillLogs++;
          Logger::info(str::format("VR: Sneak kill: a sneak attack (", BlowNames[m_bash ? BlowGunButt : m_stabbing ? BlowStab : g_claw ? BlowClaw : BlowBlade],
            ") at his ", neck ? "neck" : head ? "head" : (m_dealt.limb ? m_dealt.limb : "body"), ", we are ", int(std::acos(std::clamp(-front, -1.0f, 1.0f)) * 57.3f),
            " degrees off his back", (neck || head) && behind ? ": he dies at once" : ": not the throat from behind, the game's hit only"));
        }

        if ((neck || head) && behind)
          vrNpcTouchKillNow(actor);
      }

      logDealt(actor);

      // 05/12 (d3d9.vrMeleeFightDiag): a blow costing the frame over 4 ms, the game's hit apart from ours (reactions, sounds, wounds)
      if (g_fightDiag && g_costLines < 60) {
        auto blowEnd = std::chrono::steady_clock::now();
        double all  = std::chrono::duration<double, std::milli>(blowEnd - blowStart).count();
        double game = std::chrono::duration<double, std::milli>(gameHitEnd - gameHitStart).count();

        if (all > 4.0) {
          g_costLines++;
          Logger::info(str::format("VR: Melee cost: a blow on ", std::hex, readField<uint32_t>(actor, VrGame::FormId), std::dec, " took ", all,
            " ms (the game's hit ", game, " ms, ours before and after it ", all - game, " ms: before ",
            std::chrono::duration<double, std::milli>(gameHitStart - blowStart).count(), ", after ",
            std::chrono::duration<double, std::milli>(blowEnd - gameHitEnd).count(), ")", vrStatsHitCostText(hitParts, game)));   // 06/12 round 21
        }
      }

      if (m_trackSide >= 0 && m_trackSide < 2)
        m_track[m_trackSide].bone = nodeName(contact.bone);

      count++;
    }

    // 22/11 (MODWVR 1.1.7, d3d9.vrSelfHit): our own body struck by our blade (a swing or a thrust of the right hand's blade or
    // blunt weapon; never a fist, a gun's butt, a running automatic weapon or the left hand's), once a swing
    if ((!motor || m_stabbing) && !m_bash && !(g_handToHand && !g_claw) && !g_leftScope && !m_swing.hasHit(player)
     && vrSelfHitMelee(from, to, power, m_swing.speed(), g_selfBladeSince, BlowNames[m_stabbing ? BlowStab : g_claw ? BlowClaw
          : vrMeleeWeaponIsBlunt() ? BlowBlunt : BlowBlade])) {
      m_swing.addHit(player);
      count++;
    }

    if (m_trackSide >= 0 && m_trackSide < 2)
      m_track[m_trackSide].hits += count;

    // 07/12 (spidy0712): the force for the haptic by force (vrMeleeTakeHitStrength)
    if (count)
      g_hitStrength = std::max(g_hitStrength, strength);

    return count;
  }


  void VrMeleeSwing::trackSwing(uint32_t side, const VrSegment& current, bool hadBlade, float threshold) {
    SwingTrack& t = m_track[side];
    bool swinging = hadBlade && m_swing.swinging();

    if (swinging) {
      if (!t.on) {
        t = SwingTrack();
        g_skinMin[side & 1] = 1e9f;
      }

      t.on   = true;
      t.peak = std::max(t.peak, m_swing.speed());
      t.frames++;

      // 06/12 (combate, d3d9.vrMeleeFightDiag): the people's fitted skin along the striker's line (see g_skinMin)
      if (!t.hits && g_fightDiag) {
        for (uint32_t k = 0; k <= 4; k++) {
          VrVector3 p = current.a + (current.b - current.a) * (float(k) / 4.0f);
          float d = vrNpcTouchSurfaceDistance(p);

          if (d < 1e29f)
            g_skinMin[side & 1] = std::min(g_skinMin[side & 1], d + TouchShapeGrow * VrGameUnitsPerMetre);
        }
      }

      // The nearest bone outside its capsule this frame (only while no hit: a hit's line says where)
      if (!t.hits) {
        m_nearGap = 1e9f;
        m_nearBone = nullptr;
        auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
        auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
        auto player = *reinterpret_cast<const uintptr_t*>(VrGame::Player);

        for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
          uintptr_t actor = actors[i];

          if (!actor || actor == player)
            continue;

          auto vtable = readField<uintptr_t>(actor, 0);

          if (!(reinterpret_cast<IsActorFn>(readField<uintptr_t>(vtable, VrGame::RefIsActorSlot))(actor, nullptr) & 0xFF))
            continue;

          Contact c;
          // A sweep from where it is to where it is: it touches if it is inside a capsule now
          if (findContact(actor, current, current, c)) {
            if (m_swing.speed() < threshold && !t.slowTouch) {
              t.slowTouch = true;
              t.slowBone  = nodeName(c.bone);
              t.slowSpeed = m_swing.speed();
            }
          }
        }

        if (m_nearGap < t.gap) {
          t.gap    = m_nearGap;
          t.radius = m_nearRadius;
          t.nearName = m_nearBone;
          t.striker  = m_nearStriker;
        }
      }

      return;
    }

    if (!t.on)
      return;

    t.on = false;

    // A short twitch is no swing
    if (t.frames < 3)
      return;

    // 06/12 round 12 (perf-0512): every swing counted ('VR: Stats weapons', 'VR: Event melee_hit / melee_miss'), the lines below as before
    {
      const char* hand = side ? "right" : "left";
      auto token = [] (const char* s) { std::string v = s ? s : "?"; for (char& c : v) if (c == ' ') c = '_'; return v; };
      vrStatsAdd(VrStatK::MeleeSwings);

      if (t.hits) {
        vrStatsAdd(VrStatK::MeleeHits);
        vrStatsEvent("melee_hit", str::format("hand=", hand, " bone=", token(t.bone), " speed=", t.peak, " hits=", t.hits));
      } else if (t.slowTouch) {
        vrStatsMeleeMiss(0.0);
        vrStatsEvent("melee_miss", str::format("hand=", hand, " reason=too_slow speed=", t.peak, " bone=", token(t.slowBone)));
      } else if (t.gap < 0.6f * VrGameUnitsPerMetre) {
        vrStatsMeleeMiss(t.gap / VrGameUnitsPerMetre * 100.0f);
        vrStatsEvent("melee_miss", str::format("hand=", hand, " nearest_cm=", t.gap / VrGameUnitsPerMetre * 100.0f, " bone=", token(t.nearName)));
      } else {
        vrStatsMeleeMiss(-1.0);
      }
    }

    if (g_precisionLogs >= 400)
      return;

    g_precisionLogs++;
    const char* hand = side ? "right" : "left";

    if (t.hits)
      Logger::info(str::format("VR: Melee precision: ", hand, " swing, peak ", t.peak, " m/s over ", t.frames, " frames: HIT (", t.hits, ", '", t.bone ? t.bone : "?", "')"));
    else if (t.slowTouch)
      Logger::info(str::format("VR: Melee precision: ", hand, " swing, peak ", t.peak, " m/s: MISSED, the blade was in '", t.slowBone, "' at ", t.slowSpeed,
        " m/s, under the ", threshold, " m/s a hit needs"));
    else if (t.gap < 0.6f * VrGameUnitsPerMetre)
      Logger::info(str::format("VR: Melee precision: ", hand, " swing, peak ", t.peak, " m/s: MISSED, nearest '", t.nearName ? t.nearName : "?", "' ", t.gap / VrGameUnitsPerMetre * 100.0f,
        " cm outside its capsule (", t.radius / VrGameUnitsPerMetre * 100.0f, " cm", t.striker > 0.0f ? str::format(", the striker's ", t.striker / VrGameUnitsPerMetre * 100.0f, " cm counted") : std::string(), ")",
        // 06/12 (combate): the fitted skin (see g_skinMin); the striker's own size not taken off
        !g_fightDiag ? std::string() : g_skinMin[side & 1] < 1e8f
          ? str::format("; his fitted skin (the NPC touch's) came ", g_skinMin[side & 1] / VrGameUnitsPerMetre * 100.0f, " cm from the striker's line",
              g_skinMin[side & 1] <= t.striker ? " = it MET his drawn body" : "")
          : std::string("; his fitted skin not measured (nobody in the NPC touch's reach)")));
  }


  bool VrMeleeSwing::findContact(uintptr_t actor, const VrSegment& from, const VrSegment& to, Contact& contact) const {
    VrVector3 location = readVector(actor, VrGame::RefLocation);
    VrVector3 middle   = (to.a + to.b) * 0.5f;

    if (vrLength(middle - location) > MaxActorDistance)
      return false;

    auto vtable = readField<uintptr_t>(actor, 0);
    uintptr_t root = reinterpret_cast<Get3DFn>(readField<uintptr_t>(vtable, VrGame::RefGet3DSlot))(actor, nullptr);
    uintptr_t node = root ? vrGameAsNode(root) : 0;

    if (!node)
      return false;

    bool found = false;
    // 05/12 (d3d9.vrMeleeStrikerSize): the fist's or the blunt weapon's own half size, and the bone hit (its segment)
    float striker = strikerRadius(m_bash);
    VrSegment hitBone = { };

    // 06/12 (d3d9.vrMeleeStabFollowsTouch): the NPC touch's wound: only that actor, at its bone, the blade's tip
    if (m_forcedActor) {
      if (actor != m_forcedActor || !m_forcedBone)
        return false;

      contact.actor         = actor;
      contact.bone          = m_forcedBone;
      contact.time          = 0.0f;
      contact.distance      = 0.0f;
      contact.hit.location  = m_forcedAt;
      contact.hit.direction = m_forcedWay;
      contact.radius        = boneRadiusOf(nodeName(m_forcedBone));
      contact.lineGap       = -1.0f;
      contact.skull         = false;
      contact.fromTouch     = true;
      return true;
    }

    // 06/12 (d3d9.vrMeleeHeadShape): his neck's and head's bones, for the skull
    uintptr_t neckNode = 0, headNode = 0;

    // The bone the blade reaches first in the sweep, the nearest one if
    // several are reached at once
    forEachBone(node, MaxSkeletonDepth, [&] (uintptr_t parent, uintptr_t child) {
      VrSegment bone = {
        readVector(parent, VrGame::ObjectWorldTranslation),
        readVector(child,  VrGame::ObjectWorldTranslation) };

      if (vrLength(bone.b - bone.a) > MaxBoneLength)
        return false;

      const char* name = nodeName(parent);

      if (g_headShape && !headNode && name && !std::strcmp(name, "Bip01 Neck1")) {
        const char* childName = nodeName(child);

        if (childName && !std::strcmp(childName, "Bip01 Head")) {
          neckNode = parent;
          headNode = child;
        }
      }

      float radius = boneRadiusOf(name);

      if (radius <= 0.0f)
        return false;

      VrSweepContact sweep = vrSweptSegmentContact(from, to, bone, SweepSteps, radius + striker);

      if (!sweep.touches) {
        // 19/11: how far outside its capsule the blade passed (for the swing's hit / miss line)
        float gap = vrSegmentClosest(to, bone).distance - radius - striker;

        if (gap < m_nearGap) {
          m_nearGap  = gap;
          m_nearBone = name;
          m_nearRadius = radius;
          m_nearStriker = striker;
        }

        return false;
      }

      if (found && (sweep.time > contact.time
                || (sweep.time == contact.time && sweep.distance >= contact.distance)))
        return false;

      // The capsule from a bone to its child is the bone's limb
      contact.actor    = actor;
      contact.bone     = parent;
      contact.time     = sweep.time;
      contact.distance = sweep.distance;
      // 05/12: the point on the flesh (the bone's radius), not out at the striker's
      contact.hit      = vrComputeBladeHit(sweep, radius);
      contact.radius   = radius;
      contact.lineGap  = -1.0f;
      contact.skull    = false;
      hitBone = bone;
      found = true;
      return false;
    });

    // 06/12 (d3d9.vrMeleeHeadShape): the skull, from the head bone away from the neck
    if (g_headShape && headNode && neckNode) {
      const float u = VrGameUnitsPerMetre;
      VrVector3 head = readVector(headNode, VrGame::ObjectWorldTranslation);
      VrVector3 neck = readVector(neckNode, VrGame::ObjectWorldTranslation);
      float neckLength = vrLength(head - neck);

      if (neckLength > 0.02f * u && neckLength < 0.3f * u) {
        VrSegment skull = { head, head + (head - neck) * HeadBeyond };
        float radius = HeadRadius * u;
        VrSweepContact sweep = vrSweptSegmentContact(from, to, skull, SweepSteps, radius + striker);

        if (!sweep.touches) {
          float gap = vrSegmentClosest(to, skull).distance - radius - striker;

          if (gap < m_nearGap) {
            m_nearGap  = gap;
            m_nearBone = "Bip01 Head (skull)";
            m_nearRadius = radius;
            m_nearStriker = striker;
          }
        } else if (!found || sweep.time < contact.time || (sweep.time == contact.time && sweep.distance < contact.distance)) {
          contact.actor    = actor;
          contact.bone     = headNode;
          contact.time     = sweep.time;
          contact.distance = sweep.distance;
          contact.hit      = vrComputeBladeHit(sweep, radius);
          contact.radius   = radius;
          contact.lineGap  = -1.0f;
          contact.skull    = true;
          hitBone = skull;
          found = true;
        }
      }
    }

    // 05/12 (d3d9.vrMeleeStrikerSize): whether the line alone would have missed that bone's flesh (the log's 'Melee striker:' line)
    if (found && striker > 0.0f && !vrSweptSegmentContact(from, to, hitBone, SweepSteps, contact.radius).touches)
      contact.lineGap = std::max(contact.distance - contact.radius, 0.001f);

    return found;
  }


  void __fastcall VrMeleeSwing::meleeAttackHook(uintptr_t actor, void* unused, uint32_t power, uint32_t inCombat) {
    auto player = *reinterpret_cast<const uintptr_t*>(VrGame::Player);

    // The player's hit with an automatic weapon in the hand lands where the
    // blade is on the next frame, not on the actor in front of the head
    if (g_meleeSwing && actor == player && g_meleeSwing->m_automatic) {
      g_meleeSwing->m_motorHits++;
      return;
    }

    reinterpret_cast<MeleeAttackFn>(VrGame::MeleeAttack)(actor, nullptr, power, inCombat);
  }


  void __fastcall VrMeleeSwing::setTargetedLimbHook(uintptr_t hitData, void* unused, void* projectile) {
    VrHitCostLap limbLap(VrHitCost::Limb);   // 06/12 round 21 (perf-0512): ours only ('VR: Melee cost')

    if (g_meleeSwing && g_meleeSwing->setTargetedLimb(hitData, projectile))
      return;

    limbLap.stop(VrHitCost::Limb);

    reinterpret_cast<SetTargetedLimbFn>(VrGame::SetTargetedLimb)(hitData, nullptr, projectile);
  }


  namespace {
    float g_meleeDamage = 0.6f;
  }


  void vrMeleeSetDamage(uint32_t percent) {
    g_meleeDamage = std::clamp(float(percent), 10.0f, 200.0f) / 100.0f;
  }


  bool VrMeleeSwing::setTargetedLimb(uintptr_t hitData, void* projectile) {
    auto player = *reinterpret_cast<const uintptr_t*>(VrGame::Player);

    // Only the hit dealt by hitActors, not the game's own hits
    if (!m_dealing || projectile
     || readField<uintptr_t>(hitData, VrGame::HitAggressor) != player
     || readField<uintptr_t>(hitData, VrGame::HitTarget) != m_contact.actor
     || readField<uintptr_t>(hitData, VrGame::HitVatsCommand))
      return false;

    // Damage after the power bonus, critical and armour, which the game
    // computes before the limb, see findings/melee.md §10.1
    // 05/11 (user: killing too fast): the game's damage is for one blow each attack animation, and an arm gives many more.
    // The menu's share of it (Armas), and a slow swing hits softer (half at 2.5 m/s, all from 5 m/s); a thrust as it is
    if (AfterV10) {
      constexpr uintptr_t HitFatigueDamage = 0x1C;
      float swing = m_stabbing || g_motorHit ? 1.0f : std::clamp(m_swing.speed() / 5.0f, 0.5f, 1.0f);
      writeField<float>(hitData, VrGame::HitHealthDamage, readField<float>(hitData, VrGame::HitHealthDamage) * g_meleeDamage * swing);
      writeField<float>(hitData, HitFatigueDamage, readField<float>(hitData, HitFatigueDamage) * g_meleeDamage * swing);
    }

    // 19/11 (dual melee): the left hand's weapon's own damage (its base over the equipped one's)
    if (g_leftScope && g_leftDamage != 1.0f)
      writeField<float>(hitData, VrGame::HitHealthDamage, readField<float>(hitData, VrGame::HitHealthDamage) * g_leftDamage);

    // 07/12 (combo0712, d3d9.vrPunchCombo; lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0): the combo's share
    // (+10 % a blow up to x1.5, the finisher x2.5) on the game's own damage, as the left hand's above. Not the speed's (off since 10/11)
    if (g_comboDamage != 1.0f && std::isfinite(g_comboDamage))
      writeField<float>(hitData, VrGame::HitHealthDamage, readField<float>(hitData, VrGame::HitHealthDamage) * g_comboDamage);

    m_dealt.seen         = true;
    m_dealt.healthDamage = readField<float>(hitData, VrGame::HitHealthDamage);
    m_dealt.flags        = readField<uint32_t>(hitData, VrGame::HitFlags);
    // 05/12 (d3d9.vrMeleeFightDiag): HitData +0x24 fPercentBlocked (fnv-decomp src/fallout/ai/combat/hitdata.cpp, XBOX_RETAIL_PDB): his block's share
    {
      constexpr uintptr_t HitPercentBlocked = 0x24;
      float blocked = readField<float>(hitData, HitPercentBlocked);
      m_dealt.blocked = std::isfinite(blocked) ? blocked : 0.0f;
    }

    uintptr_t actor = m_contact.actor;
    uintptr_t actorBase = reinterpret_cast<GetActorBaseFn>(VrGame::ActorGetBase)(actor, nullptr);

    if (!actorBase)
      return false;

    uintptr_t bodyParts = virtualFunction<GetBodyPartDataFn>(actorBase,
      VrGame::ActorBaseBodyPartDataSlot)(actorBase, nullptr);

    if (!bodyParts)
      return false;

    int32_t limb = limbOfContact(bodyParts);

    if (limb < 0)
      return false;

    auto getBodyPart = reinterpret_cast<GetBodyPartFn>(VrGame::BodyPartDataGetPart);
    uintptr_t bodyPart = getBodyPart(bodyParts, nullptr, limb);

    if (!bodyPart)
      return false;

    // What the game's routine does once it has picked a body part, see
    // findings/melee.md §10.1. The target is never the player, so the
    // player's limb damage multiplier does not apply.
    int32_t partType = reinterpret_cast<GetPartTypeFn>(VrGame::BodyPartGetType)(bodyPart, nullptr);

    writeField<int32_t>(hitData, VrGame::HitDamageLimb, partType);
    writeVector(hitData, VrGame::HitLocation, m_contact.hit.location);
    writeVector(hitData, VrGame::HitDirection, m_contact.hit.direction);

    float limbDamage = reinterpret_cast<CalcLimbDamageFn>(VrGame::CalcTargetedLimbDamage)(
      actor + VrGame::ActorValueOwnerBase, bodyPart, readField<float>(hitData, VrGame::HitHealthDamage));

    uintptr_t weapon = readField<uintptr_t>(hitData, VrGame::HitWeapon);

    if (weapon)
      limbDamage *= reinterpret_cast<GetLimbDamageMultFn>(VrGame::WeaponGetLimbDamageMult)(weapon, nullptr);

    writeField<float>(hitData, VrGame::HitLimbDamage, limbDamage);

    // The game ignores the body part's damage multiplier for melee weapons
    reinterpret_cast<SetBonusMultFn>(VrGame::HitDataSetBonusMult)(hitData, nullptr, 1.0f);

    m_dealt.limbSet    = true;
    m_dealt.part       = partType;
    m_dealt.limb       = partType >= 0 && partType < VrGame::LimbWeapon ? LimbNames[partType] : "another part";
    m_dealt.limbDamage = limbDamage;
    return true;
  }


  void VrMeleeSwing::logDealt(uintptr_t actor) {
    if (m_loggedDamage >= MaxLoggedHits)
      return;

    auto vtable = readField<uintptr_t>(actor, 0);
    bool dead = reinterpret_cast<IsDeadFn>(readField<uintptr_t>(vtable, VrGame::ActorIsDeadSlot))(actor, nullptr, 0) & 0xFF;

    uintptr_t values = actor + VrGame::ActorValueOwnerBase;
    float health     = virtualFunction<GetAvFloatFn>(values, VrGame::AvOwnerFloatSlot)(values, nullptr, VrGame::AvHealth);
    float baseHealth = virtualFunction<GetAvFloatFn>(values, VrGame::AvOwnerBaseFloatSlot)(values, nullptr, VrGame::AvHealth);

    std::string limb = m_dealt.limbSet
      ? str::format("the ", m_dealt.limb, " at bone ", nodeName(m_contact.bone), ", limb damage ", m_dealt.limbDamage)
      : std::string("a limb the game picked along the view");

    std::string damage = m_dealt.seen
      ? str::format(", health damage ", m_dealt.healthDamage,
          (m_dealt.flags & VrGame::HitFlagCritical) ? ", critical" : "",
          (m_dealt.flags & VrGame::HitFlagSneakAttack) ? ", sneak attack" : "")
      : std::string();

    // 05/12 (d3d9.vrMeleeFightDiag): his block, and what his health really lost
    if (g_fightDiag && m_dealt.seen && m_dealt.blocked > 0.0f)
      damage += str::format(", he blocked ", int(m_dealt.blocked * 100.0f + 0.5f), "% (HitData +0x24)");

    // 06/12: 'his health fell' read here was 0 for the living (the game takes it in his update): read later, 'Melee AI: his health ...'
    if (g_fightDiag && m_dealt.sincePrevMs >= 0)
      damage += str::format(", ", m_dealt.sincePrevMs, " ms after our previous hit on him");

    if (g_fightDiag && m_contact.skull)
      damage += ", on his skull's shape";

    if (g_fightDiag && m_contact.fromTouch)
      damage += ", where the NPC touch has the blade";

    Logger::info(str::format("VR: The blade hit ", limb, damage,
      ", health ", health, " of ", baseHealth, " left",
      dead ? ", the target is dead" : ""));
    m_loggedDamage++;
  }


  int32_t VrMeleeSwing::contactPart(uintptr_t actor) const {
    uintptr_t actorBase = reinterpret_cast<GetActorBaseFn>(VrGame::ActorGetBase)(actor, nullptr);

    if (!actorBase)
      return -1;

    uintptr_t bodyParts = virtualFunction<GetBodyPartDataFn>(actorBase,
      VrGame::ActorBaseBodyPartDataSlot)(actorBase, nullptr);
    int32_t limb = bodyParts ? limbOfContact(bodyParts) : -1;

    if (limb < 0)
      return -1;

    uintptr_t bodyPart = reinterpret_cast<GetBodyPartFn>(VrGame::BodyPartDataGetPart)(bodyParts, nullptr, limb);
    return bodyPart ? reinterpret_cast<GetPartTypeFn>(VrGame::BodyPartGetType)(bodyPart, nullptr) : -1;
  }


  int32_t VrMeleeSwing::limbOfContact(uintptr_t bodyParts) const {
    uintptr_t actor = m_contact.actor;
    auto getBodyPart = reinterpret_cast<GetBodyPartFn>(VrGame::BodyPartDataGetPart);

    // The game's own mapping walks up from the bone to a body part's node
    int32_t limb = reinterpret_cast<GetDamageLocationFn>(VrGame::ActorGetDamageLocation)(
      actor, nullptr, m_contact.bone);

    if (limb >= 0 && limb < VrGame::LimbWeapon && getBodyPart(bodyParts, nullptr, limb))
      return limb;

    // Bones above no body part's node, such as the pelvis and the lower
    // spine under the torso's node: the nearest body part's node instead
    uintptr_t process = readField<uintptr_t>(actor, VrGame::ActorProcess);

    if (!process)
      return -1;

    auto getDamageNode = virtualFunction<GetDamageNodeFn>(process, VrGame::ProcessDamageNodeSlot);

    int32_t nearest = -1;
    float nearestDistance = MaxDamageNodeDistance;

    for (int32_t i = 0; i < VrGame::LimbWeapon; i++) {
      uintptr_t node = getDamageNode(process, nullptr, i);

      if (!node || !getBodyPart(bodyParts, nullptr, i))
        continue;

      float distance = vrLength(readVector(node, VrGame::ObjectWorldTranslation) - m_contact.hit.location);

      if (distance < nearestDistance) {
        nearest = i;
        nearestDistance = distance;
      }
    }

    return nearest;
  }

}
