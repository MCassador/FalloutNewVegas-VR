#include <cstdint>
#include <algorithm>
#include <cstring>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include <windows.h>

#include <cmath>

#include "vr_decals.h"
#include "vr_game_ini.h"   // 10/12 (iniparity1012)
#include <cstdlib>
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_wounds.h"
#include "vr_melee_swing.h"
#include "vr_npc_touch.h"
#include "vr_pvp_hits.h"
#include "vr_pvp_feedback.h"
#include "vr_self_hit.h"
#include "vr_stats.h"   // 05/12 (perf-0512 round 2)

namespace dxvk {

  namespace {

    // A game setting (FalloutNV.exe 1.4.0.525): its value at +4, its name ("name:section") at +8
    constexpr uintptr_t SettingValue = 0x04;
    constexpr uintptr_t SettingName  = 0x08;

    enum class Kind { Bool, Int, Float };

    struct Wanted {
      uintptr_t   setting;
      const char* name;
      Kind        kind;
      float       value;
    };

    const Wanted Settings[] = {
      { 0x011C5834, "bDecals:Decals",                   Kind::Bool,  1.0f },
      { 0x011C58BC, "bSkinnedDecals:Decals",            Kind::Bool,  1.0f },
      { 0x011C76F8, "bDecalsOnSkinnedGeometry:Display", Kind::Bool,  1.0f },
      // The walls' and the ground's: blood sprayed from a body hit, bullet holes
      { 0x011C5890, "iMaxDecalsPerFrame:Display",       Kind::Int,   10.0f },
      { 0x011C57FC, "uMaxDecals:Decals",                Kind::Int,   100.0f },
      // 31/10 (LIME's list: the short freeze of bullets hitting the walls): no occlusion query per decal
      { 0x011C58A8, "bDecalOcclusionQuery:Decals",      Kind::Bool,  0.0f },
      // The bodies': made at any part hit up to 57 m away (it was 4 m less the part's bound); 31/10 (user: too few
      // holes, places without any): 20 on each, 200 in all (the log had the count at 37-41 of 40, new ones refused)
      { 0x011C5858, "iMaxSkinDecalsPerFrame:Display",   Kind::Int,   20.0f },
      { 0x011C589C, "uMaxSkinDecalPerActor:Decals",     Kind::Int,   20.0f },
      { 0x011C58E4, "uMaxSkinDecals:Decals",            Kind::Int,   200.0f },
      { 0x011C7588, "fSkinnedDecalLOD0:Display",        Kind::Float, 4000.0f },
      { 0x011C72FC, "fSkinnedDecalLOD1:Display",        Kind::Float, 4500.0f },
      { 0x011C7344, "fSkinnedDecalLOD2:Display",        Kind::Float, 5000.0f },
      { 0x011C77A8, "fDecalLOD0:Display",               Kind::Float, 3000.0f },
      { 0x011C72CC, "fDecalLOD1:Display",               Kind::Float, 3500.0f },
      { 0x011C7428, "fDecalLOD2:Display",               Kind::Float, 4000.0f },
      // How long each stays (s)
      { 0x011C5874, "fDecalLifetime:Display",           Kind::Float, 120.0f },
    };

    // 31/10: a projectile's hit on an actor (Projectile, __thiscall with the actor and the power, ret 8) and its call
    // in the projectile's impacts; the game's hit marks (Actor, __thiscall with its ActorHitData); the count of the
    // bodies' decals made so far (the dispatcher's, see vr_decals.h)
    constexpr uintptr_t ProjectileHit       = 0x009C30D0;
    constexpr uintptr_t ProjectileHitSite   = 0x009C1CDD;
    constexpr uintptr_t HitImpact           = 0x0088E1E0;
    // Its call in Actor::CombatHit (every hit on an actor: bullets, blows)
    constexpr uintptr_t HitImpactSite       = 0x0089C9C9;
    constexpr uintptr_t SkinDecalCount      = 0x011C57F0;
    // Projectile: its impacts (tList of ImpactData: the reference +0, the place +4, the part hit +0x24), its weapon,
    // its shooter; ActorHitData: shooter, target, projectile, the part hit, the weapon, the impact's place
    constexpr uintptr_t ProjectileImpacts   = 0x88;
    constexpr uintptr_t ProjectileWeapon    = 0xF8;
    constexpr uintptr_t ProjectileShooter   = 0xFC;
    constexpr uintptr_t ImpactRef           = 0x00;
    constexpr uintptr_t ImpactAt            = 0x04;
    constexpr uintptr_t ImpactPart          = 0x24;
    constexpr uintptr_t HitDataShooter      = 0x00;
    constexpr uintptr_t HitDataTarget       = 0x04;
    constexpr uintptr_t HitDataProjectile   = 0x08;
    bool g_bloodDrips = false;
    constexpr uintptr_t HitDataPart         = 0x10;
    constexpr uintptr_t HitDataHealthDamage = 0x14;
    constexpr uintptr_t HitDataWeapon       = 0x30;
    constexpr uintptr_t HitDataImpactAt     = 0x38;
    constexpr uintptr_t HitDataImpactWay    = 0x44;
    constexpr uintptr_t ActorIsDeadSlot     = 0x22C;

    // 31/10: BSTempEffectParticle::Create (__cdecl: the cell, its lifetime, its model, its turn and its place as three
    // floats each, its scale, its flags, the node it is put on), as the game's hit marks call it for their spray
    using TempEffectFn = void* (__cdecl*)(uintptr_t cell, float lifetime, const char* model, float rx, float ry, float rz,
      float px, float py, float pz, float scale, uint32_t flags, uintptr_t parent);
    constexpr uintptr_t TempEffectCreate    = 0x006890B0;
    constexpr uint32_t  TempEffectOnNode    = 7;
    constexpr uintptr_t RefParentCell       = 0x40;
    constexpr uintptr_t RefGet3DSlot        = 0x1D0;
    // The leak: the game's dripping blood, this long (s) and this big, at most this many at once, one on a body this
    // often at most (s); its bone the nearest one within this (game units)
    // 31/10 (user: the blood running down them a little better): 24 at once, 30 s, bigger, the game's three dripping
    // effects in turn, one on a body each 0.3 s
    const char* const   LeakModels[]        = { "Effects\\Ambient\\FXDrippingBlood01.NIF",
                                                "Effects\\Ambient\\FXDrippingBlood02.NIF",
                                                "Effects\\Ambient\\FXDrippingBlood03.NIF" };
    constexpr float     LeakFor             = 30.0f;
    constexpr float     LeakScale           = 0.8f;
    constexpr uint32_t  LeaksAtOnce         = 24;
    constexpr float     LeakAgainOn         = 0.3f;
    constexpr float     LeakBoneWithin      = 40.0f;
    // 31/10 (user: blood to spurt from the holes): a bullet's hit sprays the game's melee blood spray (bigger than the
    // bullet's own) from the hole, this long (s) and big
    constexpr char      SpurtModel[]        = "Effects\\ImpactMeleeBloodSpray01.NIF";
    constexpr float     SpurtFor            = 1.5f;
    constexpr float     SpurtScale          = 1.2f;
    // 05/11: d3d9.vrBloodSpurt. Off for a moment as the suspect of the blob blinking on the dead: it was not this (vr_hdr_scrub)
    bool                g_spurt             = true;
    bool                g_skinMarks         = true;
    // 31/10 (user: the bullet holes anywhere on the body, on every NPC, as the knife's cuts): a hole in the body as the
    // blade's (vr_wounds), this half wide (m)
    constexpr float     HoleRadius          = 0.008f;

    struct Leak {
      uintptr_t  actor = 0;
      ULONGLONG  since = 0;
    };

    Leak     g_leaks[LeaksAtOnce];
    uint32_t g_leakLogs = 0;
    uint32_t g_leakNext = 0;
    uint32_t g_holeLogs = 0;
    bool     g_hitsOn   = false;

    volatile LONG g_hitImpacts      = 0;
    bool          g_corpseHitsOn    = false;
    uint32_t      g_corpseLogs      = 0;

    bool     g_enabled = true;
    bool     g_logged  = false;
    uint32_t g_loops   = 0;
    // 15/11 (PvP: logs-1511 crash4: decals world 920 / temporary effects 954 alive at 120 s, draws 1059 -> 6576 a frame):
    // while a PvP match runs (d3d9.vrPvpPerf) fewer marks that live less
    bool     g_pvpLight = false;

    bool named(const Wanted& w) {
      if (!VrGameMemory::readable(w.setting, SettingName + sizeof(uintptr_t)))
        return false;

      auto name = *reinterpret_cast<const char* const*>(w.setting + SettingName);
      size_t length = std::strlen(w.name) + 1;
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), length) && !std::memcmp(name, w.name, length);
    }

    std::string valueOf(const Wanted& w) {
      uintptr_t at = w.setting + SettingValue;

      switch (w.kind) {
        case Kind::Bool:  return str::format(uint32_t(*reinterpret_cast<const uint8_t*>(at)));
        case Kind::Int:   return str::format(*reinterpret_cast<const int32_t*>(at));
        default:          return str::format(*reinterpret_cast<const float*>(at));
      }
    }

    // True when it had to be changed
    bool apply(const Wanted& w) {
      uintptr_t at = w.setting + SettingValue;

      switch (w.kind) {
        case Kind::Bool: {
          auto& v = *reinterpret_cast<uint8_t*>(at);
          if (v == uint8_t(w.value)) return false;
          v = uint8_t(w.value);
          return true;
        }
        case Kind::Int: {
          auto& v = *reinterpret_cast<int32_t*>(at);
          if (v == int32_t(w.value)) return false;
          v = int32_t(w.value);
          return true;
        }
        default: {
          auto& v = *reinterpret_cast<float*>(at);
          if (v == w.value) return false;
          v = w.value;
          return true;
        }
      }
    }

  }


  namespace {

    void bulletHole(uintptr_t actor, const uint8_t* hitData);

    bool actorDead(uintptr_t actor) {
      if (!actor || !VrGameMemory::readable(actor, 4))
        return false;

      uintptr_t table = *reinterpret_cast<const uintptr_t*>(actor);

      if (table < 0x00400000 || table >= 0x01300000)
        return false;

      uintptr_t isDead = *reinterpret_cast<const uintptr_t*>(table + ActorIsDeadSlot);

      if (isDead < 0x00401000 || isDead >= 0x01000000)
        return false;

      return (reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*, uint32_t)>(isDead)(actor, nullptr, 0) & 0xFF) != 0;
    }

    // The projectile's impact on this body (its first one when none names it)
    const uint8_t* impactOn(const uint8_t* projectile, uintptr_t target) {
      const uint8_t* first = nullptr;
      const uint8_t* node = projectile + ProjectileImpacts;

      for (uint32_t i = 0; node && i < 16; i++) {
        auto impact = *reinterpret_cast<const uint8_t* const*>(node);

        if (impact && VrGameMemory::readable(reinterpret_cast<uintptr_t>(impact), 0x28)) {
          if (!first)
            first = impact;

          if (*reinterpret_cast<const uintptr_t*>(impact + ImpactRef) == target)
            return impact;
        }

        node = *reinterpret_cast<const uint8_t* const*>(node + 4);

        if (node && !VrGameMemory::readable(reinterpret_cast<uintptr_t>(node), 8))
          break;
      }

      return first;
    }

    void __fastcall projectileHitHook(uint8_t* projectile, void* unused, uintptr_t target, uint32_t power) {
      bool dead = g_enabled && actorDead(target);
      LONG before = g_hitImpacts;
      uint32_t decalsBefore = *reinterpret_cast<const uint32_t*>(SkinDecalCount);

      reinterpret_cast<void (__fastcall*)(uint8_t*, void*, uintptr_t, uint32_t)>(ProjectileHit)(projectile, nullptr, target, power);

      if (!dead)
        return;

      bool gameMarked = g_hitImpacts != before;
      const uint8_t* impact = gameMarked ? nullptr : impactOn(projectile, target);

      if (impact) {
        alignas(16) uint8_t hitData[0x100] = { };
        // (the leak below, after the marks)
        *reinterpret_cast<uintptr_t*>(hitData + HitDataShooter)    = *reinterpret_cast<const uintptr_t*>(projectile + ProjectileShooter);
        *reinterpret_cast<uintptr_t*>(hitData + HitDataTarget)     = target;
        *reinterpret_cast<uintptr_t*>(hitData + HitDataProjectile) = reinterpret_cast<uintptr_t>(projectile);
        *reinterpret_cast<int32_t*>(hitData + HitDataPart)         = *reinterpret_cast<const int32_t*>(impact + ImpactPart);
        *reinterpret_cast<uintptr_t*>(hitData + HitDataWeapon)     = *reinterpret_cast<const uintptr_t*>(projectile + ProjectileWeapon);
        std::memcpy(hitData + HitDataImpactAt, impact + ImpactAt, 12);
        reinterpret_cast<void (__fastcall*)(uintptr_t, void*, uint8_t*)>(HitImpact)(target, nullptr, hitData);

        // 04/11: a shot on one dead can nail him too (no way known: from the player)
        {
          VrVector3 hitAt;
          std::memcpy(&hitAt, hitData + HitDataImpactAt, sizeof(hitAt));
          vrNpcTouchNoteHit(target, hitAt, *reinterpret_cast<const int32_t*>(hitData + HitDataPart), 0.0f,
            *reinterpret_cast<const uint8_t* const*>(hitData + HitDataWeapon), true, VrVector3 { });
        }

        bulletHole(target, hitData);
        vrDecalsWoundLeaks(target, hitData);
      }

      if (g_corpseLogs++ < 12)
        Logger::info(str::format("VR: A bullet hit a dead body: ", gameMarked ? "the game made its marks"
          : impact ? "its marks made by FNVVR" : "no impact found, no marks", " (the bodies' decals ", decalsBefore, " -> ",
          *reinterpret_cast<const uint32_t*>(SkinDecalCount), ")"));
    }

  }


  namespace {

    // 03/11: where on the nearest bone's axis the place is nearest (nearestBone)
    VrVector3 g_axisAt = { };

    // The bone nearest a place on a body (a person's or a creature's skeleton), within LeakBoneWithin
    uintptr_t nearestBone(uintptr_t actor, const VrVector3& at, float& nearest) {
      uintptr_t table = *reinterpret_cast<const uintptr_t*>(actor);
      uintptr_t get3D = table >= 0x00400000 && table < 0x01300000 ? *reinterpret_cast<const uintptr_t*>(table + RefGet3DSlot) : 0;
      uintptr_t root  = get3D >= 0x00401000 && get3D < 0x01000000
        ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(get3D)(actor, nullptr) : 0;
      uintptr_t bone = 0;
      nearest = LeakBoneWithin;

      // 03/11 (user: the hole must belong to the flesh shot; the log: holes put on a foot's toe bone 16 to 32 cm from
      // the shot in the calf): the nearest piece of the skeleton, from a bone to each bone under it, its upper bone
      // (the one that moves that flesh) taken, and the point on that piece's axis
      auto isBone = [] (uintptr_t object) {
        auto name = object ? *reinterpret_cast<const char* const*>(object + VrGame::ObjectName) : nullptr;
        return name && !std::strncmp(name, "Bip", 3) && !std::strstr(name, "Weapon") && !std::strstr(name, "NVG")
          && vrGameAsNode(object);
      };

      vrVisitGameObjects(root, 40, [&] (uintptr_t object, uint32_t) {
        if (!isBone(object))
          return;

        uintptr_t parent = *reinterpret_cast<const uintptr_t*>(object + VrGame::ObjectParent);
        VrVector3 p, q;
        std::memcpy(&p, reinterpret_cast<const void*>(object + VrGame::ObjectWorldTranslation), sizeof(p));

        if (!isBone(parent)) {
          float d = vrLength(p - at);

          if (d < nearest) {
            nearest = d;
            bone = object;
            g_axisAt = p;
          }

          return;
        }

        std::memcpy(&q, reinterpret_cast<const void*>(parent + VrGame::ObjectWorldTranslation), sizeof(q));
        VrVector3 ab = p - q;
        float len2 = vrDot(ab, ab);
        float t = len2 > 1e-6f ? std::clamp(vrDot(at - q, ab) / len2, 0.0f, 1.0f) : 0.0f;
        VrVector3 c = q + ab * t;
        float d = vrLength(at - c);

        if (d < nearest) {
          nearest = d;
          bone = parent;
          g_axisAt = c;
        }
      });

      return bone;
    }


    // 31/10 (user: the bullet holes anywhere on the body, on every NPC, as the knife's cuts; blood to spurt): a
    // bullet's hit on a body: a hole in it as the blade's, the blood sprayed from it
    void bulletHole(uintptr_t actor, const uint8_t* hitData) {
      if (!*reinterpret_cast<const uintptr_t*>(hitData + HitDataProjectile))
        return;

      uintptr_t player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

      if (!actor || actor == player || !VrGameMemory::readable(actor, RefParentCell + 4))
        return;

      VrVector3 at;
      std::memcpy(&at, hitData + HitDataImpactAt, sizeof(at));

      if (!std::isfinite(at.x) || (at.x == 0.0f && at.y == 0.0f && at.z == 0.0f))
        return;

      float nearest = 0.0f;
      uintptr_t bone = nearestBone(actor, at, nearest);

      if (!bone)
        return;

      // Into the body: from the hole to the bone's axis there (03/11: the nearest point of it, not the bone's end)
      VrVector3 into = g_axisAt - at;

      if (vrLength(into) < 1e-3f)
        into = VrVector3 { 0.0f, 0.0f, -1.0f };

      VrVector3 across = std::fabs(into.z) < 0.9f * vrLength(into) ? VrVector3 { 0.0f, 0.0f, 1.0f } : VrVector3 { 1.0f, 0.0f, 0.0f };
      uint32_t hits = vrWoundAdd(actor, bone, at, into, across, HoleRadius, 1.0f);

      // 03/11 (user: shot again and again in one place, the body torn apart piece by piece): a limb (the head, an arm,
      // a leg) holed in one place this many times is torn off there; the trunk's hole only widens
      constexpr uint32_t TearAfter = 4;

      if (hits >= TearAfter) {
        int32_t limb = vrNpcTouchCutLimbAt(actor, at);

        if (limb >= 1) {
          // 11/11 (the 22:00 log: "torn off there" 19 times for 6 limbs: the hits after the 4th on a limb already off): said
          // when it tears, the rest counted
          static uint32_t again = 0;

          if (vrNpcTouchSever(actor, limb == 2 ? 1 : limb, at))
            Logger::info(str::format("VR: A limb (", limb, ") shot ", hits, " times in one place: torn off there"));
          else if (again++ % 50 == 0)
            Logger::info(str::format("VR: A limb (", limb, ") shot ", hits, " times in one place: not torn (off already, held or nailed; ",
              again, " so far)"));
        }
      }

      if (uintptr_t cell = g_spurt ? *reinterpret_cast<const uintptr_t*>(actor + RefParentCell) : 0)
        reinterpret_cast<TempEffectFn>(TempEffectCreate)(cell, SpurtFor, SpurtModel, 0.0f, 0.0f, 0.0f,
          at.x, at.y, at.z, SpurtScale, TempEffectOnNode, bone);

      if (g_holeLogs++ < 16)
        Logger::info(str::format("VR: A bullet's hole in the body on '", *reinterpret_cast<const char* const*>(bone + VrGame::ObjectName),
          "' (", nearest / VrGameUnitsPerMetre * 100.0f, " cm from it)", g_spurt ? ", its blood sprayed" : ""));
    }


    void __fastcall hitImpactHook(uintptr_t actor, void* unused, uint8_t* hitData) {
      InterlockedIncrement(&g_hitImpacts);
      // 06/12 round 21 (perf-0512): each part's time inside our blow's CombatHit ('VR: Melee cost'; nothing timed otherwise)
      VrHitCostLap hitLap;

      // 31/10 (user: the knife's scratches exactly where he passes it): a melee hit's marks where the blade touched,
      // not where the game reckons them
      VrVector3 touched;

      if (g_enabled && hitData && vrMeleeDealingAt(touched)
       && VrGameMemory::readable(reinterpret_cast<uintptr_t>(hitData), HitDataImpactAt + 12)) {
        auto& at = *reinterpret_cast<VrVector3*>(hitData + HitDataImpactAt);
        static uint32_t logs = 0;

        if (logs++ < 12)
          Logger::info(str::format("VR: A melee hit's marks put where it touched: the game had them ",
            vrLength(at - touched) / VrGameUnitsPerMetre * 100.0f, " cm from it"));

        at = touched;
      }

      // 13/11 (co-op PvP): a hit on another player's character: its marks onto the body we draw, his game told
      if (g_enabled && hitData)
        vrPvpBeforeHitMarks(actor, hitData);
      // 16/11 (d3d9.vrPvpHitMarkers): our hit on a match enemy: the marker and its tick
      if (hitData)
        vrPvpFeedbackHit(actor, hitData);

      hitLap.to(VrHitCost::MarksBefore);
      // 23/11 (d3d9.vrNpcBodyMap): the NPC shot marked before the game lays its skinned blood decals on it (refused: MODWVR's map)
      if (hitData)
        vrSelfHitNoteNpcBody(*reinterpret_cast<const uintptr_t*>(hitData + HitDataTarget) ? *reinterpret_cast<const uintptr_t*>(hitData + HitDataTarget) : actor, hitData);

      hitLap.to(VrHitCost::NpcBodyNote);
      reinterpret_cast<void (__fastcall*)(uintptr_t, void*, uint8_t*)>(HitImpact)(actor, nullptr, hitData);
      hitLap.to(VrHitCost::GameHitImpact);
      // 05/12 (perf-0512 round 2, d3d9.vrStatsLog): who hit whom, a head, a kill ('VR: Stats shots', 'VR: Event kill / player_hit')
      vrStatsHit(actor, hitData);
      hitLap.to(VrHitCost::StatsHit);

      if (!g_enabled || !hitData || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(hitData), HitDataImpactAt + 12))
        return;

      uintptr_t target = *reinterpret_cast<const uintptr_t*>(hitData + HitDataTarget);

      // 04/11: the killing hit's way on him decides how he goes down
      {
        VrVector3 hitAt;
        std::memcpy(&hitAt, hitData + HitDataImpactAt, sizeof(hitAt));
        vrNpcTouchNoteHit(target ? target : actor, hitAt, *reinterpret_cast<const int32_t*>(hitData + HitDataPart),
          *reinterpret_cast<const float*>(hitData + HitDataHealthDamage),
          *reinterpret_cast<const uint8_t* const*>(hitData + HitDataWeapon),
          *reinterpret_cast<const uintptr_t*>(hitData + HitDataProjectile) != 0,
          *reinterpret_cast<const VrVector3*>(hitData + HitDataImpactWay));
      }

      hitLap.to(VrHitCost::NpcTouchNote);
      bulletHole(target ? target : actor, hitData);
      hitLap.to(VrHitCost::BulletHole);
      vrDecalsWoundLeaks(actor, hitData);
      hitLap.to(VrHitCost::WoundLeaks);
      // 22/11 (MODWVR 1.1.7, d3d9.vrSelfGore): a hit on us: its hole, cut or bruise and its blood on the body we draw
      vrSelfHitGoreOnHit(target ? target : actor, hitData);
      hitLap.to(VrHitCost::SelfGore);
    }

  }


  void vrDecalsNoteHitImpact() {
    InterlockedIncrement(&g_hitImpacts);
  }


  void vrDecalsSkinMarks(bool enabled) {
    g_skinMarks = enabled;

    if (!enabled)
      Logger::info("VR: Decals: no marks on the skin (d3d9.vrSkinDecals)");
  }


  void vrDecalsBloodSpurt(bool enabled) {
    g_spurt = enabled;
    Logger::info(enabled ? "VR: Decals: the holes spurt (d3d9.vrBloodSpurt)"
                         : "VR: Decals: the holes do not spurt (d3d9.vrBloodSpurt)");
  }


  void vrDecalsBloodDrips(bool enabled) {
    g_bloodDrips = enabled;
    Logger::info(enabled ? "VR: Decals: the holes drip blood, the game's dripping effects on the bones (d3d9.vrBloodDrips)"
                         : "VR: Decals: the holes do not drip: those effects are unlit, they shone inside the bodies in the dark (d3d9.vrBloodDrips)");
  }


  void vrDecalsWoundLeaks(uintptr_t actor, const uint8_t* hitData) {
    // 04/11 (user: killed, something inside them blinks, a strange glow): the game's FXDrippingBlood effects, particles
    // with no lighting (BSShaderNoLighting), left on the bones 30 s by each hole: off
    if (!g_bloodDrips)
      return;

    // The body hit, as the hit data names it
    if (hitData && *reinterpret_cast<const uintptr_t*>(hitData + HitDataTarget))
      actor = *reinterpret_cast<const uintptr_t*>(hitData + HitDataTarget);

    if (!g_enabled || !actor || !hitData || !VrGameMemory::readable(actor, RefParentCell + 4))
      return;

    ULONGLONG now = GetTickCount64();
    Leak* free = nullptr;

    for (Leak& leak : g_leaks) {
      bool over = now - leak.since > ULONGLONG(LeakFor * 1000.0f);

      if (!over && leak.actor == actor && now - leak.since < ULONGLONG(LeakAgainOn * 1000.0f))
        return;

      if (over && !free)
        free = &leak;
    }

    if (!free)
      return;

    uintptr_t cell = *reinterpret_cast<const uintptr_t*>(actor + RefParentCell);
    VrVector3 at;
    std::memcpy(&at, hitData + HitDataImpactAt, sizeof(at));

    if (!cell || !std::isfinite(at.x) || (at.x == 0.0f && at.y == 0.0f && at.z == 0.0f))
      return;

    // The bone nearest the hole
    float nearest = 0.0f;
    uintptr_t bone = nearestBone(actor, at, nearest);

    if (!bone)
      return;

    const char* model = LeakModels[g_leakNext++ % 3];
    reinterpret_cast<TempEffectFn>(TempEffectCreate)(cell, LeakFor, model, 0.0f, 0.0f, 0.0f,
      at.x, at.y, at.z, LeakScale, TempEffectOnNode, bone);
    free->actor = actor;
    free->since = now;

    if (g_leakLogs++ < 12)
      Logger::info(str::format("VR: A hole leaks blood for ", LeakFor, " s on '",
        *reinterpret_cast<const char* const*>(bone + VrGame::ObjectName), "' (", nearest / VrGameUnitsPerMetre * 100.0f,
        " cm from it)"));
  }


  void vrDecalsInstallCorpseHits() {
    if (g_corpseHitsOn)
      return;

    g_corpseHitsOn = VrGameMemory::redirectCall(ProjectileHitSite, ProjectileHit, reinterpret_cast<const void*>(&projectileHitHook));
    Logger::info(g_corpseHitsOn ? "VR: Bullets that hit dead bodies get their holes and blood"
                                : "VR: The projectile's hit on an actor was not found where expected, dead bodies get no holes");
  }


  void vrDecalsConfigure(bool enabled) {
    g_enabled = enabled;

    // 31/10: every hit on a body (its marks) and the bullets on dead ones, once
    if (enabled && !g_hitsOn) {
      g_hitsOn = true;

      if (VrGameMemory::redirectCall(HitImpactSite, HitImpact, reinterpret_cast<const void*>(&hitImpactHook))) {
        Logger::info("VR: Decals: a bullet's hit leaves a hole in the body as the blade's, its blood sprayed and leaking");
        vrDecalsInstallCorpseHits();
      } else {
        Logger::warn("VR: Decals: the game's hit marks were not where expected, bullets leave only the game's own");
      }
    }

    Logger::info(enabled ? "VR: Decals: the game's set by FNVVR (bullet holes on any part of a body up to 57 m, 20 on each, 200 in all; blood and holes on the walls; 120 s)"
                         : "VR: Decals: the game's INI files' (d3d9.vrDecals)");
  }


  void vrDecalsSetPvpLight(bool light) {
    if (light == g_pvpLight)
      return;

    g_pvpLight = light;
    g_loops = 0;   // applied on the next main loop
  }


  void vrDecalsOnMainLoop() {
    // Checked again now and then (a setting could be read again from the INI files)
    if (!g_enabled || (g_loops++ % 600) != 0)
      return;

    std::string changed;

    for (const auto& original : Settings) {
      Wanted w = original;

      // 10/12 (iniparity1012; user: the game's settings as MODWVR's): while d3d9.vrModwvrIniDecals (decal distances, lifetime, counts) or
      // d3d9.vrModwvrIniParity (bDecalOcclusionQuery) is on, MODWVR's value for the key instead of the large one above (not in a PvP match's light mode)
      if (const char* given = vrGameIniParityGiven(w.name))
        w.value = float(std::atof(given));

      if (g_pvpLight) {
        static const struct { const char* name; float value; } Light[] = {
          { "iMaxDecalsPerFrame:Display", 4.0f }, { "uMaxDecals:Decals", 40.0f },
          { "iMaxSkinDecalsPerFrame:Display", 6.0f }, { "uMaxSkinDecalPerActor:Decals", 6.0f },
          { "uMaxSkinDecals:Decals", 48.0f }, { "fDecalLifetime:Display", 15.0f } };
        for (const auto& light : Light)
          if (!std::strcmp(w.name, light.name))
            w.value = light.value;
      }

      // 05/11 (user: on the dead's torso a square blinks in many colours): to tell if it is the marks on the skin
      if (!g_skinMarks && (!std::strcmp(w.name, "bSkinnedDecals:Decals") || !std::strcmp(w.name, "bDecalsOnSkinnedGeometry:Display")))
        w.value = 0.0f;

      if (!named(w)) {
        if (!g_logged)
          Logger::warn(str::format("VR: Decals: '", w.name, "' is not where it was looked for, left as it is"));
        continue;
      }

      std::string before = valueOf(w);

      if (apply(w))
        changed += str::format(changed.empty() ? "" : ", ", w.name, " ", before, " -> ", valueOf(w));
    }

    if (!changed.empty())
      Logger::info(str::format("VR: Decals: ", changed));

    g_logged = true;
  }

}
