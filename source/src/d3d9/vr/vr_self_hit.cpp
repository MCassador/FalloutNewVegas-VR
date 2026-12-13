#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_self_hit.h"
#include "vr_stats.h"   // 05/12 (perf-0512 round 2)
#include "vr_body.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_math.h"
#include "vr_melee_swing.h"
#include "vr_net.h"
#include "vr_weapon_aim.h"
#include "vr_wounds.h"
#include "vr_body_map.h"
#include "vr_climb.h"

namespace dxvk {

  bool vrClimbEnsureLoop();   // vr_climb.cpp
  bool vrPlayerDeadNow();     // vr_stereo_renderer.cpp
  bool vrOptionsModwvrBlood();      // vr_options_menu.cpp
  uint32_t vrOptionsBloodDrops();   // vr_options_menu.cpp
  bool vrFirstPersonDrawShift(VrVector3& shift);   // vr_weapon_hand.cpp
  bool vrAkimboLeftShotNow();                      // vr_weapon_hand.cpp (23/11)
  bool vrBlockProbesOn();                          // vr_stereo_renderer.cpp (05/12, perf-0512: d3d9.vrBlockProbes)

  namespace {

    // The game's (as MODWVR 1.1.7 uses them): Actor::HitMe and its call in Actor::CombatHit; Projectile::CombatHit (__thiscall:
    // the target, the power; ret 8); fCombatPlayerLimbDamageMult (its value at +4); TESObjectWEAP's is-melee test; BGSBodyPart's
    // damage multiplier (read by 0x639B20); HitData's base health damage (+0x18, put back by MODWVR when the game made it a hit on
    // the weapon) and its damage multiplier (+0x5C, raised by 0x9B7840)
    constexpr uintptr_t HitMe               = 0x0089A760;
    constexpr uintptr_t HitMeCallSite       = 0x0089A738;
    constexpr uintptr_t ProjectileCombatHit = 0x009C30D0;
    constexpr uintptr_t PlayerLimbMult      = 0x011CFA40;
    constexpr uintptr_t WeaponIsMelee       = 0x006450C0;
    constexpr uintptr_t BodyPartDamageMult  = 0x5C;
    constexpr uintptr_t HitDataProjectile   = 0x08;
    constexpr uintptr_t HitDataBaseDamage   = 0x18;
    constexpr uintptr_t HitDataBonusMult    = 0x5C;
    constexpr uintptr_t FormFlags           = 0x08;
    constexpr uint32_t  FormDeleted         = 0x20;
    constexpr uintptr_t RefRenderState      = 0x64;
    constexpr uintptr_t RenderStateRoot     = 0x14;
    constexpr uintptr_t RefParentCell       = 0x40;
    // The blood sprayed from a wound of ours, as vr_decals' (BSTempEffectParticle::Create on the bone)
    constexpr uintptr_t TempEffectCreate    = 0x006890B0;
    constexpr char      SpurtModel[]        = "Effects\\ImpactMeleeBloodSpray01.NIF";

    // 22/11 (user: the hole and its blood on the hand SEEN, as MODWVR's): MODWVR hangs a copy of its wound model on the bone of the
    // player's drawn body (its placeWound 0x103d4c30 in mesh mode, the one for the player, refID 0x14) where a ray along the shot
    // meets the skin as posed (0x103a5f30: from 40 units back, 80 on; refused past 12 units from the hit, then the skin's nearest
    // point, 0x103c7df0), sized clamp(sqrt(damage / 18), 0.75, 2.4) x fWoundScale 1.8 (0.7 x 1.8 for pellets), with an exit hole
    // 1.25 times bigger where the line leaves (2.5 to 60 units on), and bleeds (0x102D6180: full 10 s, 0.15 at 13 s, none at 30 s;
    // drops where the wound does not face up, z < 0.35). Ours the same, with OUR model (scripts\gerar_ferida_nif.py: the game's own
    // flesh-hit decal, our hole, our run and drip; none of MODWVR's files), on the bones of what is DRAWN: the body, and the
    // first-person arms and hands (ours are the hands seen; MODWVR's are its body's)
    // 23/11 (the user: MODWVR's own wound models): the wounds are its meshes\nvvr\wound\*.nif (see WoundKind); this is OUR blood
    // running down from them and dripping (scripts\gerar_escorrido_nif.py, on MODWVR's spray atlas)
    constexpr char      WoundModelPath[]    = "Meshes\\fnvvr\\Ferida\\Escorrido.nif";
    constexpr float     WoundRayBack        = 40.0f;
    constexpr float     WoundRayReach       = 80.0f;
    constexpr float     WoundNearest        = 12.0f;
    constexpr float     WoundScaleSetting   = 1.8f;
    constexpr float     WoundExitFrom       = 2.5f;
    constexpr float     WoundExitTo         = 60.0f;
    // An arm's exit looked for from this near (units: a hand is ~2 units thick, MODWVR's 2.5 would pass it) and no further
    constexpr float     WoundArmExitFrom    = 0.5f;
    constexpr float     WoundArmExitTo      = 12.0f;
    // A hit's wound made within this (ms), as MODWVR's queue; the model just out of the skin (units); at most this many on us
    constexpr uint64_t  WoundWithin         = 3000;
    constexpr float     WoundLift           = 0.15f;
    constexpr uint32_t  MostWoundsOnUs      = 40;
    // A bone drawn under this world scale is shrunk away (vr_body's 0.001): nothing of it is seen
    constexpr float     HiddenScale         = 0.05f;
    // The skinned meshes (as vr_bullet_time's): NiGeometry's data; the data's vertex count, vertices and normals; the skin data's
    // bones' data (0x4C each: skin to bone (rotation, +0x24 translation, +0x30 scale), +0x44 the weights (u16 vertex, float
    // weight), +0x48 their count)
    constexpr uintptr_t GeometryDataPtr     = 0xB8;
    constexpr uintptr_t DataVertexCount     = 0x08;
    constexpr uintptr_t DataVertices        = 0x20;
    constexpr uintptr_t DataNormals         = 0x24;
    constexpr uintptr_t SkinDataBones       = 0x40;
    constexpr uintptr_t BoneDataSize        = 0x4C;
    constexpr uintptr_t BoneDataWeights     = 0x44;
    constexpr uintptr_t BoneDataWeightCount = 0x48;
    // A weapon's damage and its projectiles a shot (TESObjectWEAP; MODWVR's readShot)
    constexpr uintptr_t WeaponDamage        = 0xA0;
    constexpr uintptr_t WeaponProjectiles   = 0x11E;

    // How far a shot of ours is cast (m); a hand within this of the muzzle (m) never hit; a blade's swing at least this fast
    // (m/s) and the weapon this long in the hand (ms) for a blow of ours on us; one blow at most this often (ms); a hit not
    // dealt within this (ms) dropped
    constexpr float     ShotReach           = 3.0f;
    constexpr float     HandNearMuzzle      = 0.06f;
    constexpr float     SelfSwingSpeed      = 4.5f;
    // 22/11: a stab (the blade pushed along its own way) counts from this speed (m/s), its way within ~45 degrees of the blade
    constexpr float     SelfStabSpeed       = 2.5f;
    constexpr float     SelfStabAlong       = 0.7f;
    constexpr uint64_t  BladeSettle         = 800;
    constexpr uint64_t  BlowEvery           = 800;
    constexpr uint64_t  DealWithin          = 1000;
    // The head is taken when it is met within this (m) after the nearest other part (MODWVR's 0.25 U, 0x103ddc47)
    constexpr float     HeadFirst           = 0.25f;

    using HitMeFn          = void (__fastcall*)(uintptr_t actor, void* unused, uint8_t* hitData, uint32_t meleeEffect);
    using ProjectileHitFn  = void (__fastcall*)(uint8_t* projectile, void* unused, uintptr_t target, uint32_t power);
    using CombatHitFn      = void (__fastcall*)(void* attacker, void* unused, void* target, uint32_t power, void* projectile,
      uint32_t meleeEffect);
    using GetActorBaseFn   = uintptr_t (__fastcall*)(uintptr_t actor, void* unused);
    using GetPartDataFn    = uintptr_t (__fastcall*)(uintptr_t base, void* unused);
    using GetBodyPartFn    = uintptr_t (__fastcall*)(uintptr_t data, void* unused, int32_t part);
    using CalcLimbFn       = float (__cdecl*)(uintptr_t avOwner, uintptr_t bodyPart, float damage);
    using LimbMultFn       = float (__fastcall*)(uintptr_t weapon, void* unused);
    using IsMeleeFn        = uint32_t (__fastcall*)(uintptr_t weapon, void* unused);
    using SetBonusMultFn   = void (__fastcall*)(uint8_t* hitData, void* unused, float mult);
    using LookupFormFn     = uintptr_t (__cdecl*)(uint32_t id);
    using GetAvFn          = float (__fastcall*)(uintptr_t owner, void* unused, uint32_t av);
    using TempEffectFn     = void* (__cdecl*)(uintptr_t cell, float lifetime, const char* model, float rx, float ry, float rz,
      float px, float py, float pz, float scale, uint32_t flags, uintptr_t parent);

    constexpr const char* PartNames[] = { "torso", "head", "head", "left upper arm", "left forearm / hand", "right upper arm",
      "right forearm / hand", "left thigh", "left shin", "left foot", "right thigh", "right shin", "right foot" };

    const char* partName(int32_t part) {
      return part >= 0 && part < 13 ? PartNames[part] : "body";
    }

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
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    // Our health now (the actor value owner's Health), for the log
    float healthOf(uintptr_t actor) {
      uintptr_t values = actor + VrGame::ActorValueOwnerBase;
      return reinterpret_cast<GetAvFn>(rd<uintptr_t>(rd<uintptr_t>(values, 0), VrGame::AvOwnerFloatSlot))(values, nullptr, VrGame::AvHealth);
    }

    bool logged(uint32_t& n, uint32_t first = 30) {
      n++;
      return n <= first || n % 50 == 0;
    }

    VrVector3 unitOr(const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-5f ? v * (1.0f / l) : fallback;
    }

    bool    g_selfHit = true;
    bool    g_gore    = true;
    bool    g_hitMeHooked = false;
    HitMeFn g_hitMeNext = reinterpret_cast<HitMeFn>(HitMe);
    DWORD   g_mainThread = 0;
    bool      g_seenHas[2] = { };
    bool      g_palmHas[2] = { };
    VrVector3 g_palmWrist[2] = { }, g_palmGrip[2] = { };
    VrVector3 g_seenHand[2] = { };
    uint32_t  g_seenLogs = 0;
    uint32_t g_missLogs = 0;

    // The drawn body as capsules (VrPlayerBody::jointWorld's joints)
    enum Joint : uint32_t {
      JHead, JNeck, JSpine, JSpine1, JLUpper, JRUpper, JLFore, JRFore, JLHand, JRHand,
      JLThigh, JRThigh, JLCalf, JRCalf, JLFoot, JRFoot, JointCount
    };

    struct Capsule {
      VrVector3 a, b;
      float     radius = 0.0f;
      int32_t   part   = -1;
      int32_t   joint  = -1;   // the drawn bone its gore goes on
      int32_t   hand   = -1;   // 0 the left forearm and hand, 1 the right
    };

    // 22/11: a node of a drawn model as posed for the eyes (the first person's moved into the world by its draw shift)
    struct BoneSnap {
      uintptr_t      node = 0;
      VrGameRotation rot;
      VrVector3      pos = { 0.0f, 0.0f, 0.0f };
      float          scale = 1.0f;
      bool           fp = false;
    };

    struct Body {
      bool           valid = false;
      ULONGLONG      at = 0;
      float          unit = VrGameUnitsPerMetre;
      Capsule        caps[16];
      uint32_t       count = 0;
      VrGameRotation rot[JointCount];
      VrVector3      pos[JointCount];
      uintptr_t      node[JointCount] = { };
      bool           has[JointCount] = { };
      bool           leftOnWeapon = false;
      bool           bothOnMelee = false;
      // 22/11: each joint's world scale (a shrunk one is not seen); the nodes of the body and of the first-person model; the
      // first person's upper arm, forearm and hand (left, then right) among them; each arm taken from the first person
      float          scale[JointCount] = { };
      std::vector<BoneSnap> bones;
      uintptr_t      root3p = 0, rootFp = 0;
      int32_t        fpArm[6] = { -1, -1, -1, -1, -1, -1 };
      bool           armFp[2] = { };
    };

    std::mutex g_bodyLock;
    Body       g_body;
    bool       g_bodyWasValid = false;
    uint32_t   g_bodyLogs = 0;

    struct Pending {
      bool        shot = false;
      uint8_t*    projectile = nullptr;
      uint32_t    refId = 0;
      int32_t     part = -1;
      VrVector3   at, way;
      float       metres = 0.0f;      // a shot: from the muzzle
      bool        power = false;
      std::string what;
      uintptr_t   goreNode = 0;
      VrVector3   goreLocal, goreInto;
      float       goreBack = 0.0f;    // 22/11: units back along the way still outside us (the muzzle, the blade before)
      ULONGLONG   made = 0;
    };

    std::mutex           g_queueLock;
    std::vector<Pending> g_queue;

    // The hit being dealt now (main thread, from its call through Actor::HitMe and its marks)
    struct Armed {
      bool    active = false;
      bool    consumed = false;
      Pending p;
      int32_t part = -1;
      float   health = 0.0f;
      float   limb = 0.0f;
      float   mult = 1.0f;
      bool    headKill = false;
    };

    Armed g_armed;

    uint32_t g_shotsCast = 0, g_shotsMet = 0, g_noteLogs = 0, g_dealLogs = 0, g_refuseLogs = 0, g_meleeLogs = 0, g_goreLogs = 0;
    uint64_t g_lastBlow = 0;

    float distanceToSegment(const VrVector3& p, const VrVector3& a, const VrVector3& b) {
      VrVector3 ab = b - a;
      float len2 = vrDot(ab, ab);
      float t = len2 > 1e-8f ? std::clamp(vrDot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
      return vrLength(p - (a + ab * t));
    }

    // Where a segment comes into a capsule, as a fraction of it (-1 none). One that starts inside never comes in (MODWVR's
    // 0x103d91d0 takes the entry root only): a muzzle or a blade already in the flesh is no hit by that capsule
    float entry(const VrVector3& p0, const VrVector3& p1, const Capsule& c) {
      VrVector3 d = p1 - p0;
      float len = vrLength(d);

      if (!(len > 1e-4f) || distanceToSegment(p0, c.a, c.b) <= c.radius)
        return -1.0f;

      VrVector3 dir = d * (1.0f / len);
      VrVector3 ba = c.b - c.a, oa = p0 - c.a;
      float r = c.radius;
      float baba = vrDot(ba, ba), bard = vrDot(ba, dir), baoa = vrDot(ba, oa), rdoa = vrDot(dir, oa), oaoa = vrDot(oa, oa);
      float t = -1.0f;
      float k2 = baba - bard * bard;

      if (baba > 1e-6f && k2 > 1e-6f) {
        float k1 = baba * rdoa - baoa * bard;
        float k0 = baba * oaoa - baoa * baoa - r * r * baba;
        float h = k1 * k1 - k2 * k0;

        if (h >= 0.0f) {
          float tb = (-k1 - std::sqrt(h)) / k2;
          float y = baoa + tb * bard;

          if (y > 0.0f && y < baba && tb >= 0.0f)
            t = tb;
        }
      }

      // Its round ends
      if (t < 0.0f) {
        const VrVector3 ends[2] = { c.a, c.b };

        for (const VrVector3& end : ends) {
          VrVector3 oc = p0 - end;
          float b = vrDot(dir, oc), cc = vrDot(oc, oc) - r * r, h = b * b - cc;

          if (h > 0.0f) {
            float te = -b - std::sqrt(h);

            if (te >= 0.0f && (t < 0.0f || te < t))
              t = te;
          }
        }
      }

      return t >= 0.0f && t <= len ? t / len : -1.0f;
    }

    struct Met {
      int32_t cap = -1;
      float   t = 2.0f;
    };

    // The first capsule a segment comes into, the hands in handsOff left out (bit 0 left, bit 1 right); the head taken when it is
    // met within HeadFirst after the nearest other part (MODWVR's 0x103ddc47)
    Met cast(const Body& b, const VrVector3& p0, const VrVector3& p1, uint32_t handsOff) {
      Met best, head;
      float len = vrLength(p1 - p0);

      for (uint32_t i = 0; i < b.count; i++) {
        const Capsule& c = b.caps[i];

        if (c.hand >= 0 && ((handsOff >> c.hand) & 1))
          continue;

        float t = entry(p0, p1, c);

        if (t < 0.0f)
          continue;

        Met& slot = c.part == 1 ? head : best;

        if (t < slot.t) {
          slot.cap = int32_t(i);
          slot.t   = t;
        }
      }

      if (head.cap >= 0 && (best.cap < 0 || (head.t - best.t) * len < HeadFirst * b.unit))
        return head;

      return best;
    }

    bool pvpMatch() {
      VrMatchSnapshot snapshot;
      return vrNetMatchSnapshot(snapshot) && snapshot.phase == VrMatchPhase::Active;
    }

    Body takeBody() {
      std::lock_guard<std::mutex> lock(g_bodyLock);
      return g_body;
    }

    // The gore's bone and the place and way in its axes, as posed for the eyes (put back on its bone as the game poses it when
    // the hit is dealt: the same flesh)
    void goreOf(const Body& b, const Capsule& c, const VrVector3& at, const VrVector3& way, Pending& p) {
      if (c.joint < 0 || !b.has[c.joint] || !b.node[c.joint])
        return;

      VrGameRotation back = vrTranspose(b.rot[c.joint]);
      p.goreNode  = b.node[c.joint];
      p.goreLocal = back * (at - b.pos[c.joint]);
      p.goreInto  = back * way;
    }

    void queue(Pending&& p) {
      std::lock_guard<std::mutex> lock(g_queueLock);

      if (g_queue.size() < 8)
        g_queue.push_back(std::move(p));
    }

    void patchHit(uintptr_t actor, uint8_t* hitData) {
      uintptr_t player = playerRef();
      uintptr_t hit = reinterpret_cast<uintptr_t>(hitData);
      const Pending& p = g_armed.p;

      if (!player || actor != player || rd<uintptr_t>(hit, VrGame::HitTarget) != player)
        return;

      uintptr_t projectile = rd<uintptr_t>(hit, HitDataProjectile);

      if (p.shot ? projectile != reinterpret_cast<uintptr_t>(p.projectile)
                 : (projectile != 0 || rd<uintptr_t>(hit, VrGame::HitAggressor) != player))
        return;

      g_armed.consumed = true;
      int32_t part = p.part;

      // A hit the game put on the weapon has no health damage: given back (MODWVR's +0x14 = +0x18)
      if (rd<int32_t>(hit, VrGame::HitDamageLimb) == VrGame::LimbWeapon)
        wr<float>(hit, VrGame::HitHealthDamage, rd<float>(hit, HitDataBaseDamage));

      wr<int32_t>(hit, VrGame::HitDamageLimb, part);
      wr<VrVector3>(hit, VrGame::HitLocation, p.at);
      wr<VrVector3>(hit, VrGame::HitDirection, p.way);

      uintptr_t base  = reinterpret_cast<GetActorBaseFn>(VrGame::ActorGetBase)(player, nullptr);
      uintptr_t parts = base ? reinterpret_cast<GetPartDataFn>(rd<uintptr_t>(rd<uintptr_t>(base, 0), VrGame::ActorBaseBodyPartDataSlot))(base, nullptr) : 0;
      auto getPart = reinterpret_cast<GetBodyPartFn>(VrGame::BodyPartDataGetPart);
      uintptr_t bodyPart = parts ? getPart(parts, nullptr, part) : 0;

      // A skeleton without that part: the limb's first piece (MODWVR's 4->3, 6->5, 8/9->7, 11/12->10)
      if (!bodyPart && parts) {
        int32_t alt = part == 4 ? 3 : part == 6 ? 5 : (part == 8 || part == 9) ? 7 : (part == 11 || part == 12) ? 10 : -1;

        if (alt >= 0 && (bodyPart = getPart(parts, nullptr, alt))) {
          part = alt;
          wr<int32_t>(hit, VrGame::HitDamageLimb, part);
        }
      }

      float health = rd<float>(hit, VrGame::HitHealthDamage);

      if (bodyPart) {
        float limb = reinterpret_cast<CalcLimbFn>(VrGame::CalcTargetedLimbDamage)(player + VrGame::ActorValueOwnerBase, bodyPart, health);
        float playerMult = VrGameMemory::readable(PlayerLimbMult + 4, 4) ? rd<float>(PlayerLimbMult, 4) : 1.0f;

        if (std::isfinite(playerMult) && playerMult > 0.0f)
          limb *= playerMult;

        uintptr_t weapon = rd<uintptr_t>(hit, VrGame::HitWeapon);

        if (weapon)
          limb *= reinterpret_cast<LimbMultFn>(VrGame::WeaponGetLimbDamageMult)(weapon, nullptr);

        wr<float>(hit, VrGame::HitLimbDamage, limb);

        // A gun's hit takes the part's multiplier (the head's), a blow none
        float mult = 1.0f;

        if (weapon && !(reinterpret_cast<IsMeleeFn>(WeaponIsMelee)(weapon, nullptr) & 0xFF))
          mult = rd<float>(bodyPart, BodyPartDamageMult);

        float before = rd<float>(hit, HitDataBonusMult);
        reinterpret_cast<SetBonusMultFn>(VrGame::HitDataSetBonusMult)(hitData, nullptr, std::isfinite(mult) ? mult : 1.0f);
        float after = rd<float>(hit, HitDataBonusMult);
        float was = before > 0.0f ? before : 1.0f;

        if (std::isfinite(after) && after > was)
          health *= after / was;

        g_armed.limb = limb;
        g_armed.mult = after;
      }

      // MODWVR's rule: a projectile of ours in our own head (part 1) kills at once
      if (p.shot && part == 1) {
        health = 100000.0f;
        g_armed.headKill = true;
      }

      wr<float>(hit, VrGame::HitHealthDamage, health);
      g_armed.part   = part;
      g_armed.health = health;
    }

    void __fastcall hitMeHook(uintptr_t actor, void* unused, uint8_t* hitData, uint32_t meleeEffect) {
      if (g_armed.active && !g_armed.consumed && hitData)
        patchHit(actor, hitData);

      g_hitMeNext(actor, nullptr, hitData, meleeEffect);
    }

    // Deals it now (the game's thread): the hit made by the game on us, its data given the part met by hitMeHook
    void dealNow(const Pending& p, uintptr_t player) {
      g_armed = Armed();
      g_armed.active = true;
      g_armed.p = p;

      if (p.shot)
        reinterpret_cast<ProjectileHitFn>(ProjectileCombatHit)(p.projectile, nullptr, player, 0);
      else
        reinterpret_cast<CombatHitFn>(VrGame::CombatHit)(reinterpret_cast<void*>(player), nullptr, reinterpret_cast<void*>(player),
          p.power ? 1 : 0, nullptr, 0);

      vrMeleeSelfBlow(false);

      if (!g_armed.consumed) {
        if (logged(g_refuseLogs))
          Logger::info(p.shot
            ? str::format("VR: Self-hit: our own shot met our ", partName(p.part), " (", p.metres, " m from the muzzle) but the game made no hit of it (it refused the hit)")
            : str::format("VR: Self-hit: our own '", p.what, "' struck our ", partName(p.part), " but the game made no hit of it (it refused the blow)"));
      } else if (logged(g_dealLogs)) {
        Logger::info(str::format("VR: Self-hit: our own ", p.what, " into our ", partName(g_armed.part),
          p.shot ? str::format(" (", p.metres, " m from the muzzle)") : std::string(),
          ": health damage ", g_armed.health, ", limb damage ", g_armed.limb, " (multiplier ", g_armed.mult, ")",
          g_armed.headKill ? ", OUR OWN HEAD: killed at once (MODWVR's rule)" : "", "; our health now ", healthOf(player)));
      }

      g_armed = Armed();
    }

    // Checks before it is dealt; the knockback skipped (the attacker is the target: no way away from him; vr_melee_swing's hook)
    bool ready(const Pending& p, uintptr_t player) {
      if (!player || rd<uint32_t>(player, VrGame::ActorLifeState) != 0) {
        if (logged(g_refuseLogs))
          Logger::info(str::format("VR: Self-hit: our own ", p.what, " into our ", partName(p.part), " not dealt: we are dead or dying"));
        return false;
      }

      if (!g_hitMeHooked) {
        if (logged(g_refuseLogs, 3))
          Logger::warn("VR: Self-hit: not dealt: the game's Actor::HitMe call (0x89A738) could not be hooked, the part met could not be given");
        return false;
      }

      if (!vrMeleeSelfBlow(true)) {
        vrMeleeSelfBlow(false);

        if (logged(g_refuseLogs, 3))
          Logger::warn("VR: Self-hit: not dealt: the game's knockback (0x89C9BD) is not hooked, a hit on ourselves would shove us with no way");
        return false;
      }

      return true;
    }

    void deal(const Pending& p) {
      uintptr_t player = playerRef();
      ULONGLONG now = GetTickCount64();

      if (now - p.made > DealWithin) {
        if (logged(g_refuseLogs))
          Logger::info(str::format("VR: Self-hit: our own ", p.what, " into our ", partName(p.part), " not dealt: ", now - p.made,
            " ms late (a menu or a load in between)"));
        return;
      }

      // The bullet found alive again by its id (it may have hit something and gone meanwhile)
      if (p.shot) {
        uintptr_t live = p.refId ? reinterpret_cast<LookupFormFn>(VrGame::FormById)(p.refId) : 0;

        if (live != reinterpret_cast<uintptr_t>(p.projectile) || !VrGameMemory::readableNow(live, 0x40)
         || (rd<uint32_t>(live, FormFlags) & FormDeleted)) {
          if (logged(g_refuseLogs))
            Logger::info(str::format("VR: Self-hit: our own shot met our ", partName(p.part), " but the bullet (", std::hex, p.refId, std::dec,
              ") was gone before it could be dealt: no damage"));
          return;
        }
      }

      if (ready(p, player))
        dealNow(p, player);
    }

    void drain() {
      std::vector<Pending> jobs;
      {
        std::lock_guard<std::mutex> lock(g_queueLock);
        jobs.swap(g_queue);
      }

      for (const Pending& p : jobs)
        deal(p);
    }

    // The nearest bone of the player's drawn model to a place (as vr_decals' nearestBone: the nearest piece of the skeleton,
    // its upper bone), within 40 units
    uintptr_t nearestBone(uintptr_t root, const VrVector3& at, VrVector3& axisAt) {
      uintptr_t bone = 0;
      float nearest = 40.0f;

      auto isBone = [] (uintptr_t object) {
        auto name = object ? rd<const char*>(object, VrGame::ObjectName) : nullptr;
        return name && !std::strncmp(name, "Bip", 3) && !std::strstr(name, "Weapon") && !std::strstr(name, "NVG") && vrGameAsNode(object);
      };

      vrVisitGameObjects(root, 40, [&] (uintptr_t object, uint32_t) {
        if (!isBone(object))
          return;

        uintptr_t parent = rd<uintptr_t>(object, VrGame::ObjectParent);
        VrVector3 p = rd<VrVector3>(object, VrGame::ObjectWorldTranslation);

        if (!isBone(parent)) {
          float d = vrLength(p - at);

          if (d < nearest) {
            nearest = d;
            bone = object;
            axisAt = p;
          }

          return;
        }

        VrVector3 q = rd<VrVector3>(parent, VrGame::ObjectWorldTranslation);
        VrVector3 ab = p - q;
        float len2 = vrDot(ab, ab);
        float t = len2 > 1e-6f ? std::clamp(vrDot(at - q, ab) / len2, 0.0f, 1.0f) : 0.0f;
        VrVector3 c = q + ab * t;
        float d = vrLength(at - c);

        if (d < nearest) {
          nearest = d;
          bone = parent;
          axisAt = c;
        }
      });

      return bone;
    }

    // ---------------------------------------------------------------- 22/11: MODWVR's wounds on what is drawn

    // 23/11: the player's place (the world) when the bodies are taken, and how many first-person nodes were drawn / in the world
    VrVector3 g_snapPlayerAt = { 0.0f, 0.0f, 0.0f };
    uint32_t  g_snapInWorld = 0, g_snapDrawn = 0;

    constexpr const char* FpArmNames[6] = { "Bip01 L UpperArm", "Bip01 L Forearm", "Bip01 L Hand",
                                            "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 R Hand" };
    constexpr uint32_t    MostBones     = 768;

    using LoadModelFn  = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders,
      uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn      = void* (__thiscall*)(void* object, void* process);
    using CloneInitFn  = void  (__thiscall*)(void* process, float scale);
    using CloneFreeFn  = void  (__thiscall*)(void* process);
    using AttachFn     = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn     = void  (__thiscall*)(void* node, void* child);
    using DeleteFn     = void  (__thiscall*)(void* object);
    using UpdateFn     = void  (__fastcall*)(uintptr_t object, void* unused, void* updateData);
    using AsGeometryFn = uintptr_t (__fastcall*)(uintptr_t object, void* unused);

    template<typename Fn>
    Fn vmethod(uintptr_t object, uintptr_t offset) {
      return reinterpret_cast<Fn>(rd<uintptr_t>(rd<uintptr_t>(object, 0), offset));
    }

    VrVector3 crossOf(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrGameRotation columns(const VrVector3& x, const VrVector3& y, const VrVector3& z) {
      VrGameRotation r;
      r.m[0][0] = x.x; r.m[1][0] = x.y; r.m[2][0] = x.z;
      r.m[0][1] = y.x; r.m[1][1] = y.y; r.m[2][1] = y.z;
      r.m[0][2] = z.x; r.m[1][2] = z.y; r.m[2][2] = z.z;
      return r;
    }

    bool finiteVec(const VrVector3& v) {
      return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    // Every node of a drawn model as posed now (each frame: a few hundred reads); the first person's arms noted
    void snapTree(Body& b, uintptr_t root, bool fp, const VrVector3& shift) {
      vrVisitGameObjects(root, 40, [&] (uintptr_t object, uint32_t) {
        if (b.bones.size() >= MostBones || !vrGameAsNode(object))
          return;

        BoneSnap s;
        s.node  = object;
        s.rot   = rd<VrGameRotation>(object, VrGame::ObjectWorldRotation);
        s.pos   = rd<VrVector3>(object, VrGame::ObjectWorldTranslation);

        // 23/11 (the log: the hand "916.684 m off" the palm drawn): a first-person node is moved by the draw shift only when it is
        // drawn at the origin; one nearer the player than the origin is already in the world
        if (fp) {
          bool inWorld = vrLength(s.pos - g_snapPlayerAt) < vrLength(s.pos);
          s.pos = inWorld ? s.pos : s.pos + shift;
          (inWorld ? g_snapInWorld : g_snapDrawn)++;
        }
        s.scale = rd<float>(object, VrGame::ObjectWorldScale);
        s.fp    = fp;

        if (!finiteVec(s.pos) || !std::isfinite(s.scale))
          return;

        if (fp) {
          const char* name = rd<const char*>(object, VrGame::ObjectName);

          for (uint32_t k = 0; name && k < 6; k++) {
            if (!std::strcmp(name, FpArmNames[k]))
              b.fpArm[k] = int32_t(b.bones.size());
          }
        }

        b.bones.push_back(s);
      });
    }

    // The body's model and the first-person model (drawn with its root at the origin: moved back by the weapon hand's draw shift)
    void snapBones(Body& b) {
      uintptr_t player = playerRef();

      if (!player || !VrGameMemory::readable(player + VrGame::PlayerFirstPersonRoot, 4) || !VrGameMemory::readable(player + RefRenderState, 4))
        return;

      g_snapPlayerAt = rd<VrVector3>(player, VrGame::RefLocation);
      g_snapInWorld = g_snapDrawn = 0;

      uintptr_t state = rd<uintptr_t>(player, RefRenderState);
      b.root3p = state && VrGameMemory::readable(state + RenderStateRoot, 4) ? rd<uintptr_t>(state, RenderStateRoot) : 0;
      VrVector3 shift = { 0.0f, 0.0f, 0.0f };
      uintptr_t first = rd<uintptr_t>(player, VrGame::PlayerFirstPersonRoot);
      b.rootFp = first && vrFirstPersonDrawShift(shift) && finiteVec(shift) ? first : 0;
      b.bones.reserve(512);

      if (b.root3p)
        snapTree(b, b.root3p, false, VrVector3 { 0.0f, 0.0f, 0.0f });

      if (b.rootFp)
        snapTree(b, b.rootFp, true, shift);

      // 23/11: how the first person's nodes were taken, and its left hand against the palm drawn (the renderer's wrist)
      static uint32_t s_spaceLogs = 0;
      static uint32_t s_wasWorld = 0xFFFFFFFFu;

      if (b.rootFp && g_snapInWorld != s_wasWorld && s_spaceLogs < 12) {
        s_spaceLogs++;
        s_wasWorld = g_snapInWorld;
        float handOff = -1.0f;

        if (b.fpArm[2] >= 0 && g_palmHas[0])
          handOff = vrLength(b.bones[b.fpArm[2]].pos - g_palmWrist[0]) / VrGameUnitsPerMetre;

        Logger::info(str::format("VR: Self-hit: the first-person model's nodes: ", g_snapDrawn, " drawn at the origin (moved by the draw shift), ",
          g_snapInWorld, " already in the world (taken as they are); its left hand ", handOff, " m from the palm's wrist drawn"));
      }
    }

    // 23/11 (the census: 'Skinned Decal Node' among the first-person parts, 22 'Decal' meshes on the left arm and hand): the
    // game's own skinned decals on our models kept culled while our gore is on (MODWVR: 0x004A2070 refuses them when its gore is on)
    void hideGameDecals(uintptr_t root, bool isFirstPerson) {
      if (!root || !vrGameAsNode(root))
        return;

      uintptr_t children = rd<uintptr_t>(root, VrGame::NodeChildren);
      uint32_t  count    = rd<uint16_t>(root, VrGame::NodeChildCount);

      for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 64u); i++) {
        uintptr_t child = rd<uintptr_t>(children, 4 * i);
        const char* name = child ? rd<const char*>(child, VrGame::ObjectName) : nullptr;

        if (!name || std::strcmp(name, "Skinned Decal Node"))
          continue;

        uint32_t flags = rd<uint32_t>(child, VrGame::ObjectFlags);

        if (!(flags & VrGame::ObjectFlagAppCulled)) {
          wr<uint32_t>(child, VrGame::ObjectFlags, flags | VrGame::ObjectFlagAppCulled);
          static uint32_t s_logs = 0;

          if (s_logs++ < 10)
            Logger::info(str::format("VR: Self gore: the game's own skinned decals on our ", isFirstPerson ? "first-person arms and hands" : "body", " hidden (", vrGameAsNode(child) ? rd<uint16_t>(child, VrGame::NodeChildCount) : 0u,
              " decals; MODWVR's gore turns them off, d3d9.vrSelfGore)"));
        }
      }
    }

    int32_t snapOf(const Body& b, uintptr_t node) {
      for (uint32_t i = 0; node && i < b.bones.size(); i++) {
        if (b.bones[i].node == node)
          return int32_t(i);
      }

      return -1;
    }

    // A vertex of the skin as drawn now, its heaviest bone (in Body::bones)
    struct SkinPoint {
      VrVector3 at, normal;
      int32_t   bone = -1;
      bool      hasNormal = false;
    };

    // The skinned meshes drawn under a root (none culled), each vertex where its bones put it (as the game skins it: the bone's
    // world after its skin to bone; vr_bullet_time's), from the bones kept: what the eyes saw. A vertex whose heaviest bone is
    // shrunk away (the body's arms and head) is not seen
    void poseTree(const Body& b, uintptr_t root, std::vector<SkinPoint>& out, uint32_t& meshes) {
      if (!root)
        return;

      vrVisitGameObjects(root, 40, [&] (uintptr_t object, uint32_t) {
        if (out.size() >= 250000 || object == root)
          return;

        uintptr_t vt = rd<uintptr_t>(object, 0);

        if (!vt || !VrGameMemory::readable(vt + VrGame::ObjectGetAsGeometrySlot, 4))
          return;

        uintptr_t geometry = reinterpret_cast<AsGeometryFn>(rd<uintptr_t>(vt, VrGame::ObjectGetAsGeometrySlot))(object, nullptr);

        if (!geometry || !VrGameMemory::readable(geometry, VrGame::GeometrySkinInstance + 4))
          return;

        uintptr_t at = geometry;

        for (uint32_t depth = 0; at && at != root && depth < 64; depth++, at = rd<uintptr_t>(at, VrGame::ObjectParent)) {
          if (rd<uint32_t>(at, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
            return;
        }

        uintptr_t data = rd<uintptr_t>(geometry, GeometryDataPtr);
        uintptr_t inst = rd<uintptr_t>(geometry, VrGame::GeometrySkinInstance);

        if (!data || !inst || !VrGameMemory::readable(data, DataNormals + 4) || !VrGameMemory::readable(inst, VrGame::SkinInstanceBones + 4))
          return;

        uint32_t  count    = rd<uint16_t>(data, DataVertexCount);
        uintptr_t vertices = rd<uintptr_t>(data, DataVertices);
        uintptr_t normals  = rd<uintptr_t>(data, DataNormals);
        uintptr_t skinData = rd<uintptr_t>(inst, VrGame::SkinInstanceData);
        uintptr_t bones    = rd<uintptr_t>(inst, VrGame::SkinInstanceBones);

        if (!count || !vertices || !skinData || !bones || !VrGameMemory::readable(vertices, count * 12u)
         || !VrGameMemory::readable(skinData, VrGame::SkinDataBoneCount + 4))
          return;

        if (normals && !VrGameMemory::readable(normals, count * 12u))
          normals = 0;

        uint32_t  boneCount = rd<uint32_t>(skinData, VrGame::SkinDataBoneCount);
        uintptr_t boneData  = rd<uintptr_t>(skinData, SkinDataBones);

        if (!boneCount || boneCount > 255 || !boneData || !VrGameMemory::readable(boneData, boneCount * BoneDataSize)
         || !VrGameMemory::readable(bones, boneCount * 4))
          return;

        std::vector<VrVector3> place(count, VrVector3 { 0.0f, 0.0f, 0.0f }), facing(count, VrVector3 { 0.0f, 0.0f, 0.0f });
        std::vector<float>     total(count, 0.0f), heaviest(count, 0.0f);
        std::vector<int32_t>   strongest(count, -1);

        for (uint32_t k = 0; k < boneCount; k++) {
          int32_t   snap    = snapOf(b, rd<uintptr_t>(bones, 4 * k));
          uintptr_t bd      = boneData + k * BoneDataSize;
          uintptr_t weights = rd<uintptr_t>(bd, BoneDataWeights);
          uint32_t  n       = rd<uint16_t>(bd, BoneDataWeightCount);

          if (snap < 0 || !weights || !n || !VrGameMemory::readable(weights, n * 8u))
            continue;

          const BoneSnap& s = b.bones[snap];
          VrGameRotation skinRot = rd<VrGameRotation>(bd, 0);
          VrVector3      skinPos = rd<VrVector3>(bd, 0x24);
          float          skinScale = rd<float>(bd, 0x30);
          VrGameRotation turn = s.rot * skinRot;

          for (uint32_t q = 0; q < n; q++) {
            uint32_t v = rd<uint16_t>(weights, 8 * q);
            float    w = rd<float>(weights, 8 * q + 4);

            if (v >= count || !(w > 0.0f))
              continue;

            VrVector3 local = skinRot * rd<VrVector3>(vertices, 12 * v) * skinScale + skinPos;
            place[v] = place[v] + (s.rot * local * s.scale + s.pos) * w;

            if (normals)
              facing[v] = facing[v] + (turn * rd<VrVector3>(normals, 12 * v)) * w;

            total[v] += w;

            if (w > heaviest[v]) {
              heaviest[v]  = w;
              strongest[v] = snap;
            }
          }
        }

        meshes++;

        for (uint32_t v = 0; v < count; v++) {
          if (total[v] < 0.5f || strongest[v] < 0 || !(b.bones[strongest[v]].scale >= HiddenScale))
            continue;

          SkinPoint p;
          p.at   = place[v] * (1.0f / total[v]);
          p.bone = strongest[v];
          float l = vrLength(facing[v]);
          p.hasNormal = l > 1e-4f;
          p.normal = p.hasNormal ? facing[v] * (1.0f / l) : VrVector3 { 0.0f, 0.0f, 0.0f };

          if (finiteVec(p.at))
            out.push_back(p);
        }
      });
    }

    struct Surface {
      bool      ok = false;
      VrVector3 at = { 0.0f, 0.0f, 0.0f }, normal = { 0.0f, 0.0f, 1.0f };
      int32_t   bone = -1;
      float     off = 0.0f;       // units from the line (or from the hit's place: nearest)
      bool      nearest = false;
    };

    // Where a line meets the skin (MODWVR's skin ray): the first vertex along it within a little of it, facing against it (coming
    // in) or along it (leaving); fp: -1 any model, 0 the body's, 1 the first person's
    Surface skinRay(const Body& b, const std::vector<SkinPoint>& skin, const VrVector3& from, const VrVector3& way, float t0, float t1,
        bool leaving, int32_t fp) {
      static const float Within[] = { 0.7f, 1.4f, 2.5f };
      Surface best;

      for (float within : Within) {
        float bestT = t1;

        for (const SkinPoint& p : skin) {
          if (fp >= 0 && b.bones[p.bone].fp != (fp == 1))
            continue;

          VrVector3 d = p.at - from;
          float t = vrDot(d, way);

          if (t < t0 || t > bestT)
            continue;

          float off = vrLength(d - way * t);

          if (off > within || (p.hasNormal && (leaving ? vrDot(p.normal, way) < -0.25f : vrDot(p.normal, way) > 0.25f)))
            continue;

          bestT = t;
          best.ok = true;
          best.at = from + way * t;
          best.normal = p.hasNormal ? p.normal : way * (leaving ? 1.0f : -1.0f);
          best.bone = p.bone;
          best.off = off;
        }

        if (best.ok)
          return best;
      }

      return best;
    }

    // The skin's nearest point to a place, within so far (MODWVR's 0x103c7df0)
    Surface skinNearest(const std::vector<SkinPoint>& skin, const VrVector3& at, float within, const VrVector3& way) {
      Surface best;
      float bestD = within;

      for (const SkinPoint& p : skin) {
        float d = vrLength(p.at - at);

        if (d <= bestD) {
          bestD = d;
          best.ok = true;
          best.at = p.at;
          best.normal = p.hasNormal ? p.normal : way * -1.0f;
          best.bone = p.bone;
          best.off = d;
          best.nearest = true;
        }
      }

      return best;
    }

    // 23/11 (the user: MODWVR's own wound models): the kinds as its loader 0x103e6760 names them (0x10db6e20), the variants of each
    // (0x108e8a6c: 6, 6, 1, 4, 4, 4, 4, 4), the mouth's radius of each (its first 16 vertices, measured in its NIFs: what its
    // addOrMerge 0x103ee8e0 merges within, x 1.1)
    enum WoundKind : int32_t { KindEntry = 0, KindExit = 1, KindSlash = 2, KindLaser = 3, KindPlasma = 4, KindAlien = 5,
      KindElectric = 6, KindFire = 7, KindCount = 8 };
    constexpr const char* KindNames[KindCount]    = { "entry", "exit", "slash", "laser", "plasma", "alien", "electric", "fire" };
    constexpr uint32_t    KindVariants[KindCount] = { 6, 6, 1, 4, 4, 4, 4, 4 };
    constexpr float       KindMouth[KindCount]    = { 0.234f, 0.398f, 3.502f, 0.299f, 0.380f, 0.391f, 0.231f, 0.345f };
    // Its splatter's disc (units at scale 1) and how far its droplets reach of it (measured on its entry texture)
    constexpr float       KindDisc                = 2.56f;
    constexpr float       KindSplatterReach       = 0.6f;
    // MODWVR's classify 0x103b0590 reads: the projectile's base form (+0x20), the BeamProjectile's vtable (0x0108C3C4), the
    // weapon's resistance (+0x16C: 0x34 fire, 0x3B frost, 0x3C energy, 0x3A electric, 0x3D EMP), its critical effect (+0x1CC:
    // 0xBDA30 laser, 0x92C48 plasma, 0x5C6C3 alien) and its skill (+0x15C: 0x22 energy weapons); 0x3D7AC makes no wound
    constexpr uintptr_t   ProjectileBaseForm      = 0x20;
    constexpr uintptr_t   BeamProjectileVtable    = 0x0108C3C4;
    constexpr uintptr_t   WeaponResist            = 0x16C;
    constexpr uintptr_t   WeaponCritEffect        = 0x1CC;
    constexpr uintptr_t   WeaponSkill             = 0x15C;

    struct WoundJob {
      bool      ours = false, shot = false;
      int32_t   kind = KindEntry;  // MODWVR's kind of the shot's wound (-1 none); a blade's: its cut
      int32_t   part = -1;         // 23/11: the body part hit (BGSBodyPartData's), for another's hit mapped onto our drawn body
      uintptr_t node = 0;          // ours: the bone of the capsule met, the place and the way in its axes as it was drawn
      VrVector3 local = { 0.0f, 0.0f, 0.0f }, into = { 0.0f, 1.0f, 0.0f };
      float     back = WoundRayBack;
      VrVector3 at = { 0.0f, 0.0f, 0.0f }, way = { 0.0f, 1.0f, 0.0f };   // in the world (another's: the game's)
      float     damage = 1.0f;
      uint32_t  pellets = 1;
      ULONGLONG made = 0;
    };

    std::mutex            g_woundLock;
    std::vector<WoundJob> g_woundJobs;
    uintptr_t             g_woundModel = 0;      // MODWVR's entry0 (the wounds can be made)
    uintptr_t             g_kindModels[KindCount][6] = { };
    bool                  g_woundModelTried = false;
    uint32_t              g_variantSeed = 0, g_lastVariant[KindCount + 1] = { };
    uint32_t              g_woundLogs = 0, g_dripLogs = 0, g_woundMissLogs = 0;

    void letGo(uintptr_t object) {
      if (object && !InterlockedDecrement(reinterpret_cast<volatile LONG*>(object + 4)))
        vmethod<DeleteFn>(object, 4)(reinterpret_cast<void*>(object));
    }

    uint32_t nextRandom() {
      if (!g_variantSeed)
        g_variantSeed = uint32_t(GetTickCount64()) | 1u;

      g_variantSeed ^= g_variantSeed << 13;
      g_variantSeed ^= g_variantSeed >> 17;
      g_variantSeed ^= g_variantSeed << 5;
      return g_variantSeed;
    }

    // MODWVR's variant (0x103d4b90): xorshift32 (13, 17, 5) seeded by the clock, never the one before of the same kind (0x10db6e70)
    uint32_t pickVariant(uint32_t slot, uint32_t n) {
      uint32_t r = nextRandom();
      uint32_t v = r % n;
      uint32_t& last = g_lastVariant[std::min<uint32_t>(slot, KindCount)];

      if (n > 1 && v + 1 == last)
        v = (v + 1 + (r >> 8) % (n - 1)) % n;

      last = v + 1;
      return v;
    }

    uintptr_t loadModel(void* loader, const char* path) {
      uintptr_t model = loader ? reinterpret_cast<uintptr_t>(reinterpret_cast<LoadModelFn>(VrGame::ModelLoaderLoadFile)(loader, path, 0, 1, 0, 0, 0)) : 0;

      if (model && vrFindGameObject(model, "WoundHole", 4))
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(model + 4));
      else if (model && vrFindGameObject(model, "WoundRun", 4) && vrFindGameObject(model, "WoundDrip", 4))
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(model + 4));
      else
        model = 0;

      return model;
    }

    // MODWVR's wound models read ahead, once, on the game's thread (its 0x103d8450 at "game loaded"), and our running blood
    bool woundModelReady() {
      if (g_woundModel || g_woundModelTried)
        return g_woundModel != 0;

      g_woundModelTried = true;
      bool code = VrGameMemory::matches(VrGame::ModelLoaderLoadFile, VrGame::ModelLoaderLoadFilePrologue, sizeof(VrGame::ModelLoaderLoadFilePrologue))
        && VrGameMemory::matches(VrGame::ObjectClone, VrGame::ObjectClonePrologue, sizeof(VrGame::ObjectClonePrologue))
        && VrGameMemory::matches(VrGame::CloningProcessConstruct, VrGame::CloningProcessConstructPrologue, sizeof(VrGame::CloningProcessConstructPrologue))
        && VrGameMemory::matches(VrGame::CloningProcessDestruct, VrGame::CloningProcessDestructPrologue, sizeof(VrGame::CloningProcessDestructPrologue));
      void* loader = code && VrGameMemory::readable(VrGame::ModelLoaderSingleton, sizeof(void*))
        ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
      uint32_t read = 0, wanted = 0;
      std::string missing;

      for (int32_t kind = 0; loader && kind < KindCount; kind++) {
        if (kind == KindSlash)
          continue;   // its slash0 is only the base MODWVR bends its cut's own shape from: not used

        for (uint32_t v = 0; v < KindVariants[kind]; v++) {
          std::string path = str::format("Meshes\\nvvr\\wound\\", KindNames[kind], v, ".nif");
          wanted++;
          g_kindModels[kind][v] = loadModel(loader, path.c_str());

          if (g_kindModels[kind][v])
            read++;
          else if (missing.size() < 200)
            missing += std::string(missing.empty() ? "" : ", ") + path;
        }
      }

      g_woundModel = g_kindModels[KindEntry][0] && g_kindModels[KindExit][0] ? g_kindModels[KindEntry][0] : 0;

      if (g_woundModel)
        Logger::info(str::format("VR: Self gore: MODWVR's wound models read (", read, " of ", wanted, " in Data\\meshes\\nvvr\\wound)",
          missing.empty() ? std::string() : " - not read: " + missing, "; pressed on and pinned to the skin, re-bent 5 times a second, "
          "their runs in the models' spare vertices (MODWVR's)"));
      else
        Logger::warn(str::format("VR: Self gore: MODWVR's wound models ", !code ? "could not be read (the game's model loader is not where expected)"
          : "are NOT installed (Data\\meshes\\nvvr\\wound and Data\\textures\\nvvr\\wound: entry0.nif and exit0.nif at least)",
          ": our wounds as before (holes drawn only with d3d9.vrWounds, none on the hands)"));

      return g_woundModel != 0;
    }

    // MODWVR's kind of a shot's wound (its classify 0x103b0590), -1 for none
    int32_t classifyShot(uintptr_t weapon, uintptr_t projectile) {
      if (projectile && VrGameMemory::readable(projectile + ProjectileBaseForm, 4)) {
        uintptr_t base = rd<uintptr_t>(projectile, ProjectileBaseForm);

        if (base && VrGameMemory::readable(base + VrGame::FormId, 4) && rd<uint32_t>(base, VrGame::FormId) == 0x3D7AC)
          return -1;
      }

      if (!weapon || !VrGameMemory::readable(weapon + WeaponCritEffect, 4))
        return KindEntry;

      bool      beam   = projectile && VrGameMemory::readable(projectile, 4) && rd<uintptr_t>(projectile, 0) == BeamProjectileVtable;
      uintptr_t crit   = rd<uintptr_t>(weapon, WeaponCritEffect);
      uint32_t  critId = crit && VrGameMemory::readable(crit + VrGame::FormId, 4) ? rd<uint32_t>(crit, VrGame::FormId) : 0;
      int32_t   resist = rd<int32_t>(weapon, WeaponResist);
      int32_t   skill  = rd<int32_t>(weapon, WeaponSkill);

      if (resist == 0x34)
        return KindFire;

      if (resist == 0x3B)
        return KindEntry;

      bool energy = beam || resist == 0x3C || resist == 0x3A || resist == 0x3D || critId == 0xBDA30 || critId == 0x92C48
        || critId == 0x5C6C3 || (skill == 0x22 && resist >= 0);

      if (rd<uint16_t>(weapon, WeaponDamage) == 0)
        return (energy || skill == 0x22) ? -1 : KindEntry;

      if (!energy)
        return KindEntry;

      if (critId == 0xBDA30)
        return KindLaser;

      if (critId == 0x92C48)
        return KindPlasma;

      if (resist == 0x3A)
        return KindElectric;

      if (resist == 0x3D)
        return beam ? KindElectric : -1;

      if (critId == 0x5C6C3)
        return KindAlien;

      return beam ? KindLaser : KindPlasma;
    }

    // 23/11: our drawn joint for a body part (BGSBodyPartData: 0 torso, 7-9 left thigh / calf / foot, 10-12 right); the head and
    // the arms none (the head not drawn, the arms seen are the first person's)
    int32_t jointOfPart(int32_t part) {
      switch (part) {
        case 0:  return JSpine1;
        case 3:  return JLUpper;    // 23/11 ("part 5, no drawn joint"): the arms, as drawn (the first person's when the body's
        case 4:  return JLFore;     // are shrunk away)
        case 5:  return JRUpper;
        case 6:  return JRFore;
        case 7:  return JLThigh;
        case 8:  return JLCalf;
        case 9:  return JLFoot;
        case 10: return JRThigh;
        case 11: return JRCalf;
        case 12: return JRFoot;
        default: return -1;
      }
    }

    // 23/11 (the user's print of 6e78534fa0ff: the wounds flat neon, not lit): a model hung on an actor's bone at run time is lit
    // once the world's shadow scene node has it. The game's own arrow stuck in an actor (ArrowProjectile::ProcessCollisionActor
    // 0x8CD390) takes it out of ShadowSceneNodes[0] (RemoveObject 0xB5B1C0), attaches it to the bone, then adds it (AddObject
    // 0xB5EEB0), as the game does for a reference's 3D when its cell takes it (AddObject, then UpdateProperties). Ours did only
    // the attach.
    void sceneLights(uintptr_t object, bool add) {
      static int8_t s_ok = -1;

      if (s_ok < 0) {
        s_ok = VrGameMemory::matches(VrGame::ShadowSceneNodeAddObject, VrGame::ShadowSceneNodeAddObjectPrologue, sizeof(VrGame::ShadowSceneNodeAddObjectPrologue))
          && VrGameMemory::matches(VrGame::ShadowSceneNodeRemoveObject, VrGame::ShadowSceneNodeRemoveObjectPrologue, sizeof(VrGame::ShadowSceneNodeRemoveObjectPrologue))
          && VrGameMemory::readable(VrGame::ShadowSceneNodes, sizeof(uintptr_t)) ? 1 : 0;
        Logger::info(s_ok ? "VR: Self gore: the wounds are lit as the game's arrows stuck in an actor: added to the world's shadow scene node (0xB5EEB0)"
                          : "VR: Self gore: the world's shadow scene node's AddObject / RemoveObject are not where expected: the wounds are NOT lit");
      }

      void* scene = s_ok ? reinterpret_cast<void* const*>(VrGame::ShadowSceneNodes)[0] : nullptr;

      if (!scene || !object)
        return;

      using SceneObjectFn = void (__thiscall*)(void* shadowSceneNode, void* object);
      reinterpret_cast<SceneObjectFn>(add ? VrGame::ShadowSceneNodeAddObject : VrGame::ShadowSceneNodeRemoveObject)(scene, reinterpret_cast<void*>(object));
    }

    // A hit's wound for the frame's step (any thread): ours from the place our capsule met, given back on its bone as drawn then;
    // another's from the game's place and way
    bool queueWound(uintptr_t hit, bool shot, uintptr_t weapon) {
      WoundJob j;
      j.shot = shot;
      j.made = GetTickCount64();
      j.kind = shot ? classifyShot(weapon, rd<uintptr_t>(hit, HitDataProjectile)) : KindSlash;

      if (j.kind < 0)
        return true;   // MODWVR's: no wound for it

      if (g_armed.active && g_armed.consumed) {
        j.ours  = true;
        j.node  = g_armed.p.goreNode;
        j.local = g_armed.p.goreLocal;
        j.into  = g_armed.p.goreInto;
        j.back  = std::clamp(g_armed.p.goreBack, 0.5f, WoundRayBack);
        j.at    = g_armed.p.at;
        j.way   = unitOr(g_armed.p.way, VrVector3 { 0.0f, 1.0f, 0.0f });
        j.part  = g_armed.part >= 0 ? g_armed.part : g_armed.p.part;
      } else {
        j.at  = rd<VrVector3>(hit, VrGame::HitLocation);
        j.way = unitOr(rd<VrVector3>(hit, VrGame::HitDirection), VrVector3 { 0.0f, 0.0f, -1.0f });

        if (!finiteVec(j.at) || (j.at.x == 0.0f && j.at.y == 0.0f && j.at.z == 0.0f))
          return false;

        // 23/11 (the log of 6e78534fa0ff: six hits by others, "no skin of ours drawn within 12 units"; our body is drawn moved
        // under the head, "moved 0.254501 m under the head"): the place kept on the bone of the part hit, as posed now (the hit's),
        // given back on that bone as drawn; the torso and the legs (the arms seen are the first person's, drawn elsewhere)
        j.part = rd<int32_t>(hit, VrGame::HitDamageLimb);
        int32_t joint = jointOfPart(j.part);

        bool armJoint = joint == JLUpper || joint == JLFore || joint == JRUpper || joint == JRFore;

        if (joint >= 0) {
          Body b = takeBody();
          // (a first-person arm is drawn at the origin, not in the world: its place stays the game's)
          bool firstPerson = armJoint && b.armFp[joint == JRUpper || joint == JRFore ? 1 : 0];
          uintptr_t node = b.valid && !firstPerson ? b.node[joint] : 0;

          if (node && VrGameMemory::readable(node + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize)) {
            VrGameRotation back = vrTranspose(rd<VrGameRotation>(node, VrGame::ObjectWorldRotation));
            j.node  = node;
            j.local = back * (j.at - rd<VrVector3>(node, VrGame::ObjectWorldTranslation));
            j.into  = back * j.way;
          }
        }
      }

      if (weapon && VrGameMemory::readable(weapon + WeaponProjectiles, 1)) {
        j.damage  = std::max(1.0f, float(rd<uint16_t>(weapon, WeaponDamage)));
        j.pellets = std::max<uint32_t>(1u, rd<uint8_t>(weapon, WeaponProjectiles));
      }

      std::lock_guard<std::mutex> lock(g_woundLock);

      if (g_woundJobs.size() < 16)
        g_woundJobs.push_back(j);

      return true;
    }

    uintptr_t cloneOf(uintptr_t model) {
      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<CloneInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(reinterpret_cast<void*>(model), process);
      reinterpret_cast<CloneFreeFn>(VrGame::CloningProcessDestruct)(process);

      if (copy)
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(reinterpret_cast<uintptr_t>(copy) + 4));

      return reinterpret_cast<uintptr_t>(copy);
    }

    // ---------------------------------------------------------------- 23/11: MODWVR's gore on our own body, ported faithfully
    //
    // C:\src\fnv-re\modwvr-gore-port.md (MODWVR 1.1.7's addresses). Each wound is a copy of MODWVR's own model with geometry data of
    // its own (ownData 0x105105F0), pressed onto the skin vertex by vertex (pressOn 0x104ECF00), its rim (the plate and the stain
    // ring) bound vertex by vertex to the skin's triangles along geodesic walks (pinToSkin 0x104FDED0), re-bent with the skin at most
    // 5 times a second (bend 0x104E4870, write 0x104E6CC0, MarkAsChanged 0xA67090 (3)), and its blood runs sliding down the skin
    // drawn in its spare vertices (0x104F7E00, 0x10534B30). The one adaptation: our hands seen are the first-person model's, so a
    // wound there is made and bent on the first-person arm as DRAWN, right after our VR arm placement (vrSelfHitFirstPersonDrawn,
    // from VrWeaponHand::updateHook); a wound on the body as the body is drawn (tendGore, after VrPlayerBody::update).

    constexpr uintptr_t MarkAsChanged         = 0x00A67090;   // NiGeometryData::MarkAsChanged (__thiscall: flags)
    constexpr uint8_t   MarkAsChangedPrologue[] = { 0x56, 0x8B, 0xF1, 0x8B, 0x4E, 0x30, 0x85, 0xC9, 0x74, 0x0E };
    constexpr uintptr_t NiMalloc              = 0x00AA1070;   // NiAlloc (cdecl size), as MODWVR's triangle copy
    constexpr uintptr_t TriShapeDataConstruct = 0x00A7B630;   // NiTriShapeData::NiTriShapeData (__thiscall, 9 arguments)
    constexpr uintptr_t TriShapeDataBytes     = 0x58;
    constexpr uintptr_t DataFlagsOffset       = 0x0C;         // NiGeometryData's m_usDataFlags (low 6 bits: UV sets)
    constexpr uintptr_t DataBoundCenter       = 0x10;
    constexpr uintptr_t DataBoundRadius       = 0x1C;
    constexpr uintptr_t DataTexture           = 0x2C;
    constexpr uintptr_t DataTriangles         = 0x40;         // NiTriBasedGeomData: triangle count (u16)
    constexpr uintptr_t DataTriListLength     = 0x44;         // NiTriShapeData: list length (u32), list (+0x48)
    constexpr uintptr_t DataTriList           = 0x48;
    constexpr uintptr_t StripsCount           = 0x44;         // NiTriStripsData: strips (u16), lengths (+0x48), list (+0x4C)
    constexpr uintptr_t StripsLengths         = 0x48;
    constexpr uintptr_t StripsList            = 0x4C;
    // The model's layout (0x104FE0EB): the last 0xD80 vertices spare (the runs), the 64 of the stain ring before them, the 34 of
    // the plate before those; a model with more than 3554 vertices only
    constexpr uint32_t  SpareCount            = 0xD80;
    constexpr uint32_t  RingCount             = 0x40;
    constexpr uint32_t  PlateCount            = 0x22;
    constexpr uint32_t  LeastModelVertices    = 0xDE2;
    constexpr float     BloodUpdateHz         = 5.0f;         // iBloodUpdateHz
    constexpr float     BendEps               = 0.002f;
    constexpr uint32_t  BendGiveUp            = 90;
    constexpr uint32_t  MostRuns              = 24;
    constexpr uint32_t  TrailMost             = 36;
    constexpr uint32_t  SlotVertices          = 72;
    constexpr uint32_t  CoreOffset            = 1728;

    struct SkinMesh {
      uintptr_t geom = 0, data = 0, inst = 0;
      uint32_t  count = 0;
      std::string name;
      std::vector<VrVector3> bind, bindN;                  // the data's vertices (skin bind space)
      std::vector<uint16_t>  tri;                          // 3 per triangle
      std::vector<int32_t>   adj;                          // 3 per triangle: the one across the edge opposite corner k
      std::vector<uint32_t>  weld;                         // per vertex: welded by place (MODWVR welds a piece's edges)
      std::vector<std::vector<std::pair<uint16_t, float>>> weights;   // per vertex: (bone, weight)
      std::vector<uintptr_t>      bones;
      std::vector<VrGameRotation> skinRot;
      std::vector<VrVector3>      skinPos;
      std::vector<float>          skinScale;
      std::vector<VrVector3> P, N;                         // posed now (the frame's space)
      std::vector<uint8_t>   shown;
      std::vector<int32_t>   heavy;                        // per vertex: its heaviest bone
    };
    using MeshPtr = std::shared_ptr<SkinMesh>;

    struct TriRef { uint32_t mesh, tri; };

    struct Soup {
      std::vector<MeshPtr> meshes;
      std::vector<TriRef>  closeBy;                           // MODWVR's collected skin (0x104E9F80): the triangles round the hit
    };

    struct Hit {
      bool      ok = false;
      VrVector3 at = { 0.0f, 0.0f, 0.0f }, normal = { 0.0f, 0.0f, 1.0f };
      float     t = 0.0f, off = 0.0f;
      TriRef    tri = { 0, 0 };
      uintptr_t bone = 0;
      bool      projected = false;
    };

    struct Influence { uintptr_t bone = 0; VrGameRotation rot; VrVector3 pos = { 0.0f, 0.0f, 0.0f }; float scale = 1.0f, w = 0.0f; };

    struct Binding {
      MeshPtr                mesh;
      uint16_t               vtx = 0;
      std::vector<Influence> infl;
      VrVector3              P = { 0.0f, 0.0f, 0.0f }, N = { 0.0f, 0.0f, 1.0f };   // the skin now (the frame's space)
    };

    struct Pin { uint16_t tri = 0; float w[3] = { }; float h = 0.0f; };

    struct TrailPt { uint16_t tri = 0; float b[3] = { }; float width = 0.0f, age = 0.0f; };

    struct Run {
      float start = 0.0f, life = 0.0f, speed = 0.0f, width = 0.0f, width0 = 0.0f, seed = 0.0f, freq = 0.0f;
      float age = 0.0f, acc = 0.0f, wfac = 1.0f;
      bool  started = false, alive = false;
      uint16_t tri = 0;
      float b[3] = { };
      std::vector<TrailPt> trail;
      uint32_t steps = 0;
      const char* stop = nullptr;
      bool  stopSaid = false;
      uint32_t painted = 0;           // 23/11: its points painted into the body map (0x10515800, run+0xE8)
    };

    // 23/11: a wound's stream (MODWVR's 0x10428600 state: its id, parcel clock, wobble phases, its body prediction)
    struct StreamState {
      uint32_t id = 0, count = 0;
      float    acc = 0.0f, age = 0.0f, ph[4] = { }, end = -1.0f;
      bool     init = false;
      uint64_t endFrame = 0;
    };

    struct Wound {
      uintptr_t clone = 0, shape = 0, data = 0, node = 0;
      bool      fp = false, bound = false;
      int32_t   kind = KindEntry;
      float     scale = 1.0f, outerR = 0.0f;
      VrVector3 local = { 0.0f, 0.0f, 0.0f };            // the hit on its bone (MODWVR's merge)
      uint32_t  count = 0, plate = 0, ring = 0, spare = 0;
      std::vector<Binding> binds;
      std::unordered_map<uint64_t, uint16_t> bindOf;
      std::vector<uint16_t> tris;                          // 3 bindings per triangle slot
      std::vector<TriRef>   slotTri;                       // each slot's skin triangle (in meshes)
      std::vector<MeshPtr>  meshes;
      std::unordered_map<uint64_t, uint16_t> slotOf;
      std::vector<Pin>      pins;
      std::vector<VrVector3> lastL;
      std::vector<Run>      runs;
      float     clock = 0.0f;
      ULONGLONG tick = 0, bentAt = 0, born = 0;
      uint32_t  fails = 0, drawn = 0;
      VrVector3 craterMin = { 0.0f, 0.0f, 0.0f }, craterMax = { 0.0f, 0.0f, 0.0f };
      bool      craterBox = false;
      std::string bone, model;
      // 23/11: MODWVR's painted mode: never in the scene, the model's snapshot (vertices, triangles, UVs) painted into the body map
      bool      painted = false;
      uint32_t  variant = 0;
      std::vector<VrVector3> snapV;
      std::vector<uint16_t>  snapTris;
      std::vector<float>     snapUv;
      // 23/11: its bleeding (MODWVR's bleed record 0x11A05C00 / state 0x11A05BD0): the skin's way on its bone, the streams
      VrVector3 localN = { 0.0f, 0.0f, 1.0f }, jetDir = { 0.0f, 0.0f, 1.0f }, bleedAt = { 0.0f, 0.0f, 0.0f }, bleedVel = { 0.0f, 0.0f, 0.0f };
      bool      bleeds = false, arteryDecided = false, artery = false;
      float     phase = 0.0f, dripAcc = 0.0f;
      StreamState gush, jet;
      ULONGLONG bleedTick = 0;
    };

    std::recursive_mutex  g_goreLock;
    std::vector<Wound>    g_ours;
    std::vector<WoundJob> g_fpJobs;
    std::unordered_map<uintptr_t, MeshPtr> g_meshCache;
    VrVector3 g_fpShift = { 0.0f, 0.0f, 0.0f };   // 23/11: the first person's draw shift (its frame = the world minus it)
    bool g_meshMode = false;
    bool g_npcBodyMap = true;                 // 23/11: d3d9.vrNpcBodyMap
    constexpr bool NpcRefuseDecals = false;   // 23/11: the game's skinned blood decals on NPCs kept (the user's choice)
    std::vector<struct Wound>* g_paintInto = nullptr;   // 23/11: d3d9.vrSelfGoreMesh: MODWVR's mesh mode (its fallback when the body map is off)
    uint32_t g_placeLogs = 0, g_bendLogs = 0, g_runLogs = 0, g_proofLogs = 0;

    VrVector3 columnOf(const VrGameRotation& r, uint32_t c) {
      return { r.m[0][c], r.m[1][c], r.m[2][c] };
    }

    float rand01() {
      return float(nextRandom() >> 8) * (1.0f / 16777216.0f);
    }

    void markChanged(uintptr_t data, uint32_t flags) {
      static int8_t s_mark = -1;

      if (s_mark < 0)
        s_mark = VrGameMemory::matches(MarkAsChanged, MarkAsChangedPrologue, sizeof(MarkAsChangedPrologue)) ? 1 : 0;

      if (s_mark && data)
        reinterpret_cast<void (__thiscall*)(void*, uint32_t)>(MarkAsChanged)(reinterpret_cast<void*>(data), flags);
    }

    uintptr_t geometryOf(uintptr_t object) {
      uintptr_t vt = object ? rd<uintptr_t>(object, 0) : 0;

      if (!vt || !VrGameMemory::readable(vt + VrGame::ObjectGetAsGeometrySlot, 4))
        return 0;

      return reinterpret_cast<AsGeometryFn>(rd<uintptr_t>(vt, VrGame::ObjectGetAsGeometrySlot))(object, nullptr);
    }

    // A skinned mesh's topology, its weights and its skin to bone transforms (read once per geometry, MODWVR's 0x104fd140 cache);
    // its triangles from a NiTriShapeData or a NiTriStripsData (MODWVR reads both, 0x1051C2D0)
    MeshPtr readMesh(uintptr_t geometry) {
      if (!geometry || !VrGameMemory::readable(geometry, VrGame::GeometrySkinInstance + 4))
        return nullptr;

      uintptr_t data = rd<uintptr_t>(geometry, GeometryDataPtr);
      uintptr_t inst = rd<uintptr_t>(geometry, VrGame::GeometrySkinInstance);
      auto found = g_meshCache.find(geometry);

      if (found != g_meshCache.end() && found->second->data == data && found->second->inst == inst)
        return found->second;

      if (!data || !inst || !VrGameMemory::readable(data, DataTriList + 8) || !VrGameMemory::readable(inst, VrGame::SkinInstanceBones + 4))
        return nullptr;

      uint32_t  count    = rd<uint16_t>(data, DataVertexCount);
      uintptr_t vertices = rd<uintptr_t>(data, DataVertices);
      uintptr_t normals  = rd<uintptr_t>(data, DataNormals);
      uintptr_t skinData = rd<uintptr_t>(inst, VrGame::SkinInstanceData);
      uintptr_t bones    = rd<uintptr_t>(inst, VrGame::SkinInstanceBones);

      if (!count || !vertices || !skinData || !bones || !VrGameMemory::readable(vertices, count * 12u)
       || !VrGameMemory::readable(skinData, VrGame::SkinDataBoneCount + 4))
        return nullptr;

      uint32_t  boneCount = rd<uint32_t>(skinData, VrGame::SkinDataBoneCount);
      uintptr_t boneData  = rd<uintptr_t>(skinData, SkinDataBones);

      if (!boneCount || boneCount > 255 || !boneData || !VrGameMemory::readable(boneData, boneCount * BoneDataSize)
       || !VrGameMemory::readable(bones, boneCount * 4))
        return nullptr;

      auto m = std::make_shared<SkinMesh>();
      m->geom = geometry;
      m->data = data;
      m->inst = inst;
      m->count = count;
      const char* name = rd<const char*>(geometry, VrGame::ObjectName);
      m->name = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) ? name : "?";
      m->bind.resize(count);
      std::memcpy(m->bind.data(), reinterpret_cast<const void*>(vertices), count * 12u);
      m->bindN.assign(count, VrVector3 { 0.0f, 0.0f, 1.0f });

      if (normals && VrGameMemory::readable(normals, count * 12u))
        std::memcpy(m->bindN.data(), reinterpret_cast<const void*>(normals), count * 12u);

      // Its triangles
      uint32_t  triangles = rd<uint16_t>(data, DataTriangles);
      uintptr_t list      = rd<uintptr_t>(data, DataTriList);

      if (triangles && rd<uint32_t>(data, DataTriListLength) == triangles * 3u && list && VrGameMemory::readable(list, triangles * 6u)) {
        m->tri.resize(triangles * 3u);
        std::memcpy(m->tri.data(), reinterpret_cast<const void*>(list), triangles * 6u);
      } else if (triangles) {
        uint32_t  strips  = rd<uint16_t>(data, StripsCount);
        uintptr_t lengths = rd<uintptr_t>(data, StripsLengths);
        uintptr_t points  = rd<uintptr_t>(data, StripsList);
        uint32_t  total   = 0;

        if (strips && lengths && points && VrGameMemory::readable(lengths, strips * 2u)) {
          for (uint32_t s = 0; s < strips; s++)
            total += rd<uint16_t>(lengths, 2 * s);
        }

        if (total && total >= 2 * strips && total - 2 * strips == triangles && VrGameMemory::readable(points, total * 2u)) {
          uint32_t at = 0;

          for (uint32_t s = 0; s < strips; s++) {
            uint32_t len = rd<uint16_t>(lengths, 2 * s);

            for (uint32_t k = 2; k < len; k++) {
              uint16_t a = rd<uint16_t>(points, 2 * (at + k - 2)), b = rd<uint16_t>(points, 2 * (at + k - 1)), c = rd<uint16_t>(points, 2 * (at + k));

              if (a == b || b == c || a == c)
                continue;

              if (k & 1) std::swap(a, b);
              m->tri.insert(m->tri.end(), { a, b, c });
            }

            at += len;
          }
        }
      }

      for (uint16_t& v : m->tri) {
        if (v >= count)
          v = 0;
      }

      // Its weights and skin to bone transforms
      m->weights.resize(count);
      m->bones.resize(boneCount);
      m->skinRot.resize(boneCount);
      m->skinPos.resize(boneCount);
      m->skinScale.resize(boneCount);

      for (uint32_t k = 0; k < boneCount; k++) {
        uintptr_t bd      = boneData + k * BoneDataSize;
        uintptr_t weights = rd<uintptr_t>(bd, BoneDataWeights);
        uint32_t  n       = rd<uint16_t>(bd, BoneDataWeightCount);
        m->bones[k]     = rd<uintptr_t>(bones, 4 * k);
        m->skinRot[k]   = rd<VrGameRotation>(bd, 0);
        m->skinPos[k]   = rd<VrVector3>(bd, 0x24);
        m->skinScale[k] = rd<float>(bd, 0x30);

        if (!weights || !n || !VrGameMemory::readable(weights, n * 8u))
          continue;

        for (uint32_t q = 0; q < n; q++) {
          uint32_t v = rd<uint16_t>(weights, 8 * q);
          float    w = rd<float>(weights, 8 * q + 4);

          if (v < count && w > 0.0f)
            m->weights[v].push_back({ uint16_t(k), w });
        }
      }

      // Welded by place (bind space, 0.001 units), the triangles across each edge
      std::unordered_map<uint64_t, uint32_t> places;
      m->weld.resize(count);

      for (uint32_t v = 0; v < count; v++) {
        const VrVector3& p = m->bind[v];
        uint64_t key = (uint64_t(uint32_t(int32_t(std::lround(p.x * 1000.0f)) & 0x1FFFFF)) << 42)
                     ^ (uint64_t(uint32_t(int32_t(std::lround(p.y * 1000.0f)) & 0x1FFFFF)) << 21)
                     ^  uint64_t(uint32_t(int32_t(std::lround(p.z * 1000.0f)) & 0x1FFFFF));
        auto it = places.emplace(key, v).first;
        m->weld[v] = it->second;
      }

      size_t triCount = m->tri.size() / 3;
      m->adj.assign(triCount * 3, -1);
      std::unordered_map<uint64_t, uint32_t> edges;

      for (size_t t = 0; t < triCount; t++) {
        for (uint32_t k = 0; k < 3; k++) {
          uint32_t a = m->weld[m->tri[t * 3 + (k + 1) % 3]], b = m->weld[m->tri[t * 3 + (k + 2) % 3]];
          uint64_t key = (uint64_t(std::min(a, b)) << 32) | std::max(a, b);
          auto it = edges.find(key);

          if (it == edges.end()) {
            edges.emplace(key, uint32_t(t * 3 + k));
          } else if (m->adj[it->second] < 0) {
            m->adj[it->second] = int32_t(t);
            m->adj[t * 3 + k]  = int32_t(it->second / 3);
          }
        }
      }

      if (g_meshCache.size() > 64)
        g_meshCache.clear();

      g_meshCache[geometry] = m;
      return m;
    }

    // The mesh as its bones pose it now (bone world x skin to bone x weights, as the game skins it and MODWVR's 0x104E4870), in the
    // frame's space; a vertex whose heaviest bone is shrunk away (the body's arms under the first-person ones) not shown
    bool poseMesh(SkinMesh& m) {
      size_t bones = m.bones.size();
      std::vector<VrGameRotation> rot(bones);
      std::vector<VrVector3>      pos(bones, VrVector3 { 0.0f, 0.0f, 0.0f });
      std::vector<float>          scale(bones, 0.0f);
      std::vector<uint8_t>        ok(bones, 0);

      for (size_t k = 0; k < bones; k++) {
        uintptr_t bone = m.bones[k];

        if (!bone || !VrGameMemory::readable(bone + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize))
          continue;

        rot[k]   = rd<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
        pos[k]   = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation);
        scale[k] = rd<float>(bone, VrGame::ObjectWorldScale);
        ok[k]    = finiteVec(pos[k]) && std::isfinite(scale[k]) ? 1 : 0;
      }

      m.P.assign(m.count, VrVector3 { 0.0f, 0.0f, 0.0f });
      m.N.assign(m.count, VrVector3 { 0.0f, 0.0f, 1.0f });
      m.shown.assign(m.count, 0);
      m.heavy.assign(m.count, -1);
      uint32_t shown = 0;

      for (uint32_t v = 0; v < m.count; v++) {
        VrVector3 p = { 0.0f, 0.0f, 0.0f }, n = { 0.0f, 0.0f, 0.0f };
        float total = 0.0f, heaviest = 0.0f;

        for (const auto& [k, w] : m.weights[v]) {
          if (!ok[k])
            continue;

          VrVector3 local = m.skinRot[k] * m.bind[v] * m.skinScale[k] + m.skinPos[k];
          p = p + (rot[k] * local * scale[k] + pos[k]) * w;
          n = n + (rot[k] * (m.skinRot[k] * m.bindN[v])) * w;
          total += w;

          if (w > heaviest) {
            heaviest = w;
            m.heavy[v] = k;
          }
        }

        if (total <= 0.5f)
          continue;

        m.P[v] = p * (1.0f / total);
        m.N[v] = unitOr(n, VrVector3 { 0.0f, 1.0f, 0.0f });
        m.shown[v] = finiteVec(m.P[v]) && m.heavy[v] >= 0 && scale[m.heavy[v]] >= HiddenScale ? 1 : 0;
        shown += m.shown[v];
      }

      return shown > 0;
    }

    // The skinned meshes drawn under a root (none culled), posed now
    std::vector<MeshPtr> skinOf(uintptr_t root) {
      std::vector<MeshPtr> out;

      if (!root)
        return out;

      vrVisitGameObjects(root, 40, [&] (uintptr_t object, uint32_t) {
        if (object == root || out.size() >= 64)
          return;

        uintptr_t geometry = geometryOf(object);

        if (!geometry || !VrGameMemory::readable(geometry, VrGame::GeometrySkinInstance + 4) || !rd<uintptr_t>(geometry, VrGame::GeometrySkinInstance))
          return;

        for (uintptr_t at = geometry; at && at != root; at = rd<uintptr_t>(at, VrGame::ObjectParent)) {
          if (rd<uint32_t>(at, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
            return;
        }

        MeshPtr m = readMesh(geometry);

        if (m && !m->tri.empty() && poseMesh(*m))
          out.push_back(m);
      });

      return out;
    }

    bool rayTriangle(const VrVector3& o, const VrVector3& d, const VrVector3& a, const VrVector3& b, const VrVector3& c, float& t) {
      VrVector3 e1 = b - a, e2 = c - a, p = crossOf(d, e2);
      float det = vrDot(e1, p);

      if (std::fabs(det) < 1e-12f)
        return false;

      float inv = 1.0f / det;
      VrVector3 s = o - a;
      float u = vrDot(s, p) * inv;

      if (u < 0.0f || u > 1.0f)
        return false;

      VrVector3 q = crossOf(s, e1);
      float v = vrDot(d, q) * inv;

      if (v < 0.0f || u + v > 1.0f)
        return false;

      t = vrDot(e2, q) * inv;
      return std::isfinite(t);
    }

    bool shownTri(const SkinMesh& m, uint32_t t) {
      return m.shown[m.tri[t * 3]] && m.shown[m.tri[t * 3 + 1]] && m.shown[m.tri[t * 3 + 2]];
    }

    VrVector3 corner(const SkinMesh& m, uint32_t t, uint32_t k) {
      return m.P[m.tri[t * 3 + k]];
    }

    // MODWVR's rayTri 0x105270F0 over the skin collected round the hit: of the triangles met at 0..len, the one whose t is nearest
    // 'prefer' (not the first); its normal turned back to the ray's start
    bool rayNear(const Soup& s, const VrVector3& o, const VrVector3& d, float len, float prefer, float& t, VrVector3& normal, TriRef& tri) {
      float best = 1e30f;
      bool hit = false;

      for (const TriRef& r : s.closeBy) {
        const SkinMesh& m = *s.meshes[r.mesh];
        VrVector3 a = corner(m, r.tri, 0), b = corner(m, r.tri, 1), c = corner(m, r.tri, 2);
        float tt = 0.0f;

        if (!rayTriangle(o, d, a, b, c, tt) || tt < 0.0f || tt > len || std::fabs(tt - prefer) >= best)
          continue;

        best = std::fabs(tt - prefer);
        t = tt;
        VrVector3 n = crossOf(b - a, c - a);
        normal = vrDot(n, n) > 1e-16f ? unitOr(n, VrVector3 { 0.0f, 1.0f, 0.0f }) : VrVector3 { 0.0f, 1.0f, 0.0f };

        if (vrDot(normal, d) > 0.0f)
          normal = normal * -1.0f;

        tri = r;
        hit = true;
      }

      return hit;
    }

    // Plane-projected barycentrics, unclamped (0x104e30b0)
    bool baryOf(const VrVector3& a, const VrVector3& b, const VrVector3& c, const VrVector3& p, float w[3]) {
      VrVector3 v0 = b - a, v1 = c - a, v2 = p - a;
      float d00 = vrDot(v0, v0), d01 = vrDot(v0, v1), d11 = vrDot(v1, v1), d20 = vrDot(v2, v0), d21 = vrDot(v2, v1);
      float den = d00 * d11 - d01 * d01;

      if (std::fabs(den) < 1e-12f)
        return false;

      w[1] = (d11 * d20 - d01 * d21) / den;
      w[2] = (d00 * d21 - d01 * d20) / den;
      w[0] = 1.0f - w[1] - w[2];
      return true;
    }

    // The bone a skin point goes on: the heaviest of the corner nearest the point; up past any culled 'Bip01' (MODWVR's 0x104E2280)
    uintptr_t boneOfHit(const Soup& s, const TriRef& r, const VrVector3& at) {
      const SkinMesh& m = *s.meshes[r.mesh];
      uint32_t best = 0;
      float bestD = 1e30f;

      for (uint32_t k = 0; k < 3; k++) {
        float d = vrLength(corner(m, r.tri, k) - at);

        if (d < bestD) {
          bestD = d;
          best = k;
        }
      }

      int32_t heavy = m.heavy[m.tri[r.tri * 3 + best]];
      uintptr_t bone = heavy >= 0 ? m.bones[heavy] : 0;

      for (uintptr_t at2 = bone, depth = 0; at2 && depth < 32; at2 = rd<uintptr_t>(at2, VrGame::ObjectParent), depth++) {
        const char* name = rd<const char*>(at2, VrGame::ObjectName);

        if (!name || std::strncmp(name, "Bip01", 5))
          break;

        if (rd<uint32_t>(at2, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
          bone = rd<uintptr_t>(at2, VrGame::ObjectParent);
      }

      return bone && vrGameAsNode(bone) ? bone : 0;
    }

    // MODWVR's skin ray 0x104EACE0 on the whole skin: the first triangle met between t0 and t1 that faces against the line (mode 0,
    // coming in) or along it (mode 1, leaving), by the skin's own normals
    Hit skinRay(const Soup& s, const VrVector3& from, const VrVector3& way, float t0, float t1, bool leaving) {
      Hit best;
      float bestT = t1;

      for (uint32_t mi = 0; mi < s.meshes.size(); mi++) {
        const SkinMesh& m = *s.meshes[mi];

        for (uint32_t t = 0; t < m.tri.size() / 3; t++) {
          if (!shownTri(m, t))
            continue;

          VrVector3 a = corner(m, t, 0), b = corner(m, t, 1), c = corner(m, t, 2);
          float tt = 0.0f;

          if (!rayTriangle(from, way, a, b, c, tt) || tt < t0 || tt > bestT)
            continue;

          VrVector3 at = from + way * tt;
          float w[3];
          VrVector3 n = baryOf(a, b, c, at, w)
            ? unitOr(m.N[m.tri[t * 3]] * w[0] + m.N[m.tri[t * 3 + 1]] * w[1] + m.N[m.tri[t * 3 + 2]] * w[2], way * -1.0f)
            : way * -1.0f;

          if (leaving ? vrDot(n, way) <= 0.0f : vrDot(n, way) >= 0.0f)
            continue;

          bestT = tt;
          best.ok = true;
          best.at = at;
          best.normal = n;
          best.t = tt;
          best.tri = { mi, t };
        }
      }

      if (best.ok)
        best.bone = boneOfHit(s, best.tri, best.at);

      best.ok = best.ok && best.bone;
      return best;
    }

    VrVector3 closestOnTriangle(const VrVector3& p, const VrVector3& a, const VrVector3& b, const VrVector3& c) {
      VrVector3 ab = b - a, ac = c - a, ap = p - a;
      float d1 = vrDot(ab, ap), d2 = vrDot(ac, ap);
      if (d1 <= 0.0f && d2 <= 0.0f) return a;
      VrVector3 bp = p - b;
      float d3 = vrDot(ab, bp), d4 = vrDot(ac, bp);
      if (d3 >= 0.0f && d4 <= d3) return b;
      float vc = d1 * d4 - d3 * d2;
      if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) return a + ab * (d1 / (d1 - d3));
      VrVector3 cp = p - c;
      float d5 = vrDot(ab, cp), d6 = vrDot(ac, cp);
      if (d6 >= 0.0f && d5 <= d6) return c;
      float vb = d5 * d2 - d1 * d6;
      if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) return a + ac * (d2 / (d2 - d6));
      float va = d3 * d6 - d5 * d4;
      if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
      float den = 1.0f / (va + vb + vc);
      return a + ab * (vb * den) + ac * (vc * den);
    }

    // The skin's nearest point (MODWVR's projectToSkin 0x1050CD50), optionally only on the triangles a test keeps
    template<typename Keep>
    Hit skinNearest(const Soup& s, const VrVector3& at, const VrVector3& way, float within, Keep keep) {
      Hit best;
      float bestD = within;

      for (uint32_t mi = 0; mi < s.meshes.size(); mi++) {
        const SkinMesh& m = *s.meshes[mi];

        for (uint32_t t = 0; t < m.tri.size() / 3; t++) {
          if (!shownTri(m, t) || !keep(m, t))
            continue;

          VrVector3 a = corner(m, t, 0), b = corner(m, t, 1), c = corner(m, t, 2);
          VrVector3 q = closestOnTriangle(at, a, b, c);
          float d = vrLength(q - at);

          if (d > bestD)
            continue;

          float w[3];
          VrVector3 n = baryOf(a, b, c, q, w)
            ? unitOr(m.N[m.tri[t * 3]] * w[0] + m.N[m.tri[t * 3 + 1]] * w[1] + m.N[m.tri[t * 3 + 2]] * w[2], way * -1.0f)
            : way * -1.0f;
          bestD = d;
          best.ok = true;
          best.at = q;
          best.normal = n;
          best.off = d;
          best.tri = { mi, t };
          best.projected = true;
        }
      }

      if (best.ok)
        best.bone = boneOfHit(s, best.tri, best.at);

      best.ok = best.ok && best.bone;
      return best;
    }

    // MODWVR's collectSkin 0x104E9F80: the triangles with a corner within r (+3 units) of the hit
    void collectNear(Soup& s, const VrVector3& at, float r) {
      s.closeBy.clear();
      float r2 = (r + 3.0f) * (r + 3.0f);

      for (uint32_t mi = 0; mi < s.meshes.size(); mi++) {
        const SkinMesh& m = *s.meshes[mi];

        for (uint32_t t = 0; t < m.tri.size() / 3; t++) {
          if (!shownTri(m, t))
            continue;

          for (uint32_t k = 0; k < 3; k++) {
            VrVector3 d = corner(m, t, k) - at;

            if (vrDot(d, d) <= r2) {
              s.closeBy.push_back({ mi, t });
              break;
            }
          }
        }
      }
    }

    // ---- bindings (Binding48, 0x104E77C0) and their evaluation (0x104E4870 / 0x1051D190)

    bool evalBinding(Binding& b) {
      VrVector3 p = { 0.0f, 0.0f, 0.0f }, n = { 0.0f, 0.0f, 0.0f };
      float total = 0.0f;
      const VrVector3& v  = b.mesh->bind[b.vtx];
      const VrVector3& vn = b.mesh->bindN[b.vtx];

      for (const Influence& f : b.infl) {
        if (!VrGameMemory::readable(f.bone + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize))
          return false;

        VrGameRotation r = rd<VrGameRotation>(f.bone, VrGame::ObjectWorldRotation);
        VrVector3      t = rd<VrVector3>(f.bone, VrGame::ObjectWorldTranslation);
        float          s = rd<float>(f.bone, VrGame::ObjectWorldScale);
        p = p + (r * (f.rot * v * f.scale + f.pos) * s + t) * f.w;
        n = n + (r * (f.rot * vn)) * f.w;
        total += f.w;
      }

      if (total <= 0.5f || vrDot(n, n) < 1e-12f)
        return false;

      b.P = p * (1.0f / total);
      b.N = unitOr(n, VrVector3 { 0.0f, 1.0f, 0.0f });
      return finiteVec(b.P) && finiteVec(b.N);
    }

    int32_t bindingOf(Wound& w, const MeshPtr& mesh, uint16_t vtx) {
      uint64_t key = (uint64_t(mesh->geom) << 16) | vtx;
      auto it = w.bindOf.find(key);

      if (it != w.bindOf.end())
        return it->second;

      if (w.binds.size() >= 0xFFFF || vtx >= mesh->count || mesh->weights[vtx].empty())
        return -1;

      Binding b;
      b.mesh = mesh;
      b.vtx = vtx;

      for (const auto& [k, weight] : mesh->weights[vtx]) {
        Influence f;
        f.bone  = mesh->bones[k];
        f.rot   = mesh->skinRot[k];
        f.pos   = mesh->skinPos[k];
        f.scale = mesh->skinScale[k];
        f.w     = weight;

        if (f.bone)
          b.infl.push_back(f);
      }

      if (b.infl.empty() || !evalBinding(b))
        return -1;

      w.binds.push_back(b);
      w.bindOf.emplace(key, uint16_t(w.binds.size() - 1));
      return int32_t(w.binds.size() - 1);
    }

    // A triangle slot (its 3 bindings in w.tris), -1 when a corner does not bind
    int32_t slotOf(Wound& w, const Soup* s, uint32_t meshIndex, const MeshPtr& mesh, uint32_t tri) {
      uint64_t key = (uint64_t(mesh->geom) << 32) | tri;
      auto it = w.slotOf.find(key);

      if (it != w.slotOf.end())
        return it->second;

      int32_t c[3];

      for (uint32_t k = 0; k < 3; k++) {
        if ((c[k] = bindingOf(w, mesh, mesh->tri[tri * 3 + k])) < 0)
          return -1;
      }

      uint32_t mi = 0;

      for (; mi < w.meshes.size() && w.meshes[mi] != mesh; mi++) { }

      if (mi == w.meshes.size())
        w.meshes.push_back(mesh);

      (void)s; (void)meshIndex;
      w.tris.insert(w.tris.end(), { uint16_t(c[0]), uint16_t(c[1]), uint16_t(c[2]) });
      w.slotTri.push_back({ mi, tri });
      uint16_t slot = uint16_t(w.slotTri.size() - 1);
      w.slotOf.emplace(key, slot);
      return slot;
    }

    void slotPoint(const Wound& w, uint16_t slot, const float b[3], VrVector3& p, VrVector3& n) {
      const Binding& a = w.binds[w.tris[slot * 3]];
      const Binding& c = w.binds[w.tris[slot * 3 + 1]];
      const Binding& d = w.binds[w.tris[slot * 3 + 2]];
      p = a.P * b[0] + c.P * b[1] + d.P * b[2];
      n = unitOr(a.N * b[0] + c.N * b[1] + d.N * b[2], VrVector3 { 0.0f, 1.0f, 0.0f });
    }

    // ---- own geometry data (ownData 0x105105F0): NiNew + NiTriShapeData with copies of the vertices, normals, UVs and triangles

    template<typename T>
    T* niCopy(uintptr_t source, size_t bytes) {
      void* memory = bytes ? reinterpret_cast<void* (__cdecl*)(size_t)>(NiMalloc)(bytes) : nullptr;

      if (memory && source)
        std::memcpy(memory, reinterpret_cast<const void*>(source), bytes);

      return static_cast<T*>(memory);
    }

    uintptr_t ownData(uintptr_t shape) {
      uintptr_t data = shape ? rd<uintptr_t>(shape, GeometryDataPtr) : 0;

      if (!data || !VrGameMemory::readable(data, DataTriList + 4))
        return 0;

      uint32_t  count     = rd<uint16_t>(data, DataVertexCount);
      uint32_t  flags     = rd<uint16_t>(data, DataFlagsOffset);
      uint32_t  uvSets    = flags & 0x3F;
      uint32_t  triangles = rd<uint16_t>(data, DataTriangles);
      uintptr_t vertices  = rd<uintptr_t>(data, DataVertices);
      uintptr_t normals   = rd<uintptr_t>(data, DataNormals);
      uintptr_t uvs       = rd<uintptr_t>(data, DataTexture);
      uintptr_t list      = rd<uintptr_t>(data, DataTriList);
      uint32_t  normalSets = (flags & 0xF000) ? 3u : 1u;

      if (!count || !vertices || !triangles || rd<uint32_t>(data, DataTriListLength) != triangles * 3u || !list
       || !VrGameMemory::readable(vertices, count * 12u) || !VrGameMemory::readable(list, triangles * 6u)
       || (normals && !VrGameMemory::readable(normals, count * 12u * normalSets)) || (uvs && !VrGameMemory::readable(uvs, count * 8u * std::max(1u, uvSets))))
        return 0;

      auto* v  = niCopy<VrVector3>(vertices, count * 12u);
      auto* n  = normals ? niCopy<VrVector3>(normals, count * 12u * normalSets) : nullptr;
      auto* uv = uvs && uvSets ? niCopy<float>(uvs, count * 8u * uvSets) : nullptr;
      auto* t  = niCopy<uint16_t>(list, triangles * 6u);
      void* fresh = reinterpret_cast<void* (__cdecl*)(size_t)>(VrGame::NiNew)(TriShapeDataBytes);

      if (!v || !t || !fresh)
        return 0;

      using ConstructFn = void* (__thiscall*)(void* self, uint32_t vertices, void* points, void* normals, void* colors, void* uvs,
        uint32_t uvSets, uint32_t nbt, uint32_t triangles, void* list);
      reinterpret_cast<ConstructFn>(TriShapeDataConstruct)(fresh, count, v, n, nullptr, uv, uvSets, flags & 0xF000, triangles, t);
      uintptr_t made = reinterpret_cast<uintptr_t>(fresh);
      wr<uint16_t>(made, DataFlagsOffset, uint16_t(flags));
      InterlockedIncrement(reinterpret_cast<volatile LONG*>(made + 4));
      wr<uintptr_t>(shape, GeometryDataPtr, made);
      letGo(data);
      return made;
    }

    // ---- placing (placeWound 0x10519BA0, mesh mode)

    struct Place {
      uintptr_t root = 0;
      bool      fp = false;
      VrVector3 shift = { 0.0f, 0.0f, 0.0f };   // the first person's draw shift (its frame = the world minus it)
      Soup      soup;
    };

    // pressOn 0x104ECF00: each vertex before the spare ones laid on the skin by a ray from p + scale (x b + y t) + 6n along -n
    uint32_t pressOn(const Soup& s, Wound& w, const VrVector3& p, const VrGameRotation& M, float scale, uint32_t& missed) {
      missed = 0;
      auto* V  = reinterpret_cast<VrVector3*>(rd<uintptr_t>(w.data, DataVertices));
      auto* Nr = reinterpret_cast<VrVector3*>(rd<uintptr_t>(w.data, DataNormals));
      VrVector3 b = columnOf(M, 0), t = columnOf(M, 1), n = columnOf(M, 2);
      float t0 = 0.0f;
      VrVector3 nn;
      TriRef tri;
      float centerDepth = rayNear(s, p + n * 6.0f, n * -1.0f, 16.0f, 6.0f, t0, nn, tri) ? 6.0f - t0 : 0.0f;
      VrGameRotation Mt = vrTranspose(M);
      uint32_t hit = 0;

      for (uint32_t i = 0; i < w.spare; i++) {
        VrVector3 v = V[i];
        float z0 = v.z, th = 0.0f;
        bool e = rayNear(s, p + (b * v.x + t * v.y) * scale + n * 6.0f, n * -1.0f, 16.0f, 6.0f, th, nn, tri);
        hit += e ? 1 : 0;

        if (i >= w.plate && i < w.ring) {
          V[i].z = e ? (6.0f - th + (z0 > 0.0f ? 0.4f : -0.4f)) / scale : centerDepth / scale;
        } else if (e) {
          float sd = (6.0f - th) / scale;

          if (i < w.ring) {
            V[i].z = sd + z0;
          } else {
            V[i].z = sd + 0.05f / scale;

            if (Nr)
              Nr[i] = unitOr(Mt * nn, VrVector3 { 0.0f, 1.0f, 0.0f });
          }
        } else {
          missed++;

          if (i < w.ring + 16) {
            V[i].z = centerDepth / scale + z0;
          } else {
            V[i] = V[i - 16];

            if (Nr)
              Nr[i] = Nr[i - 16];
          }
        }
      }

      return hit;
    }

    // pinToSkin 0x104FDED0: the rim (plate + ring) bound to the skin's triangles along geodesic walks from the hit
    // 05/12 round 5 (perf-0512; 052153's PAINTED lines: the pin 11-31 ms of 12-32, growing with the skin triangles collected, 778 -> 11.1 ms,
    // 2455 -> 31.1 ms): every ray of the pin goes along -n, so the collected triangles are filed by their box across n (a grid); a ray tests
    // only the triangles filed where it is, in the collected order, with rayNear's own test and choice: the same triangle as the full walk
    // (d3d9.vrGorePinGrid; False = the full walk)
    bool     g_gorePinGrid     = true;
    uint32_t g_gorePinGridLogs = 0;

    struct PinGrid {
      bool      ok = false;
      VrVector3 b = { 1.0f, 0.0f, 0.0f }, t = { 0.0f, 1.0f, 0.0f };
      float     u0 = 0.0f, v0 = 0.0f, cell = 1.0f;
      uint32_t  G = 0;
      std::vector<std::vector<uint32_t>> cells;
      uint64_t  tested = 0, rays = 0;
    };

    void buildPinGrid(const Soup& s, const VrVector3& b, const VrVector3& t, const VrVector3& n, PinGrid& g) {
      g = PinGrid();
      const size_t N = s.closeBy.size();

      if (!g_gorePinGrid || N < 64)
        return;

      if (std::fabs(vrDot(n, b)) > 1e-3f || std::fabs(vrDot(n, t)) > 1e-3f || std::fabs(vrDot(b, t)) > 1e-3f
       || std::fabs(vrDot(b, b) - 1.0f) > 2e-3f || std::fabs(vrDot(t, t) - 1.0f) > 2e-3f || std::fabs(vrDot(n, n) - 1.0f) > 2e-3f)
        return;

      // the box's margin: the rays' drift across n (16 units x 1e-3) and the floats' rounding at the coordinates' size
      constexpr float Margin = 0.05f;
      std::vector<float> box(N * 4);
      float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f };

      for (size_t i = 0; i < N; i++) {
        const TriRef& r = s.closeBy[i];
        const SkinMesh& m = *s.meshes[r.mesh];
        float bx[4] = { 1e30f, 1e30f, -1e30f, -1e30f };

        for (uint32_t k = 0; k < 3; k++) {
          VrVector3 c = corner(m, r.tri, k);
          float u = vrDot(c, b), v = vrDot(c, t);
          bx[0] = std::min(bx[0], u);
          bx[1] = std::min(bx[1], v);
          bx[2] = std::max(bx[2], u);
          bx[3] = std::max(bx[3], v);
        }

        float pad = Margin + 4e-7f * std::max(std::max(std::fabs(bx[0]), std::fabs(bx[2])), std::max(std::fabs(bx[1]), std::fabs(bx[3])));
        bx[0] -= pad; bx[1] -= pad; bx[2] += pad; bx[3] += pad;

        if (!std::isfinite(bx[0]) || !std::isfinite(bx[1]) || !std::isfinite(bx[2]) || !std::isfinite(bx[3]))
          return;

        std::memcpy(&box[i * 4], bx, sizeof(bx));
        lo[0] = std::min(lo[0], bx[0]);
        lo[1] = std::min(lo[1], bx[1]);
        hi[0] = std::max(hi[0], bx[2]);
        hi[1] = std::max(hi[1], bx[3]);
      }

      float span = std::max(hi[0] - lo[0], hi[1] - lo[1]);

      if (!(span > 0.0f) || !std::isfinite(span))
        return;

      const uint32_t G = std::clamp(uint32_t(std::sqrt(double(N))), 4u, 64u);
      g.G = G;
      g.cell = span / float(G);
      g.u0 = lo[0];
      g.v0 = lo[1];
      g.b = b;
      g.t = t;
      g.cells.resize(size_t(G) * G);

      auto cellOf = [&g, G] (float x, float from) {
        float f = (x - from) / g.cell;
        return f <= 0.0f ? 0u : std::min(uint32_t(f), G - 1);
      };

      for (size_t i = 0; i < N; i++) {
        uint32_t x0 = cellOf(box[i * 4 + 0], g.u0), y0 = cellOf(box[i * 4 + 1], g.v0);
        uint32_t x1 = cellOf(box[i * 4 + 2], g.u0), y1 = cellOf(box[i * 4 + 3], g.v0);

        for (uint32_t y = y0; y <= y1; y++) {
          for (uint32_t x = x0; x <= x1; x++)
            g.cells[size_t(y) * G + x].push_back(uint32_t(i));
        }
      }

      g.ok = true;
    }

    // rayNear (the same test and the same choice, the collected order kept) over the triangles filed where a ray along -n is
    bool rayNearGrid(const Soup& s, PinGrid& g, const VrVector3& o, const VrVector3& d, float len, float prefer, float& t, VrVector3& normal, TriRef& tri) {
      if (!g.ok)
        return rayNear(s, o, d, len, prefer, t, normal, tri);

      g.rays++;
      float fx = (vrDot(o, g.b) - g.u0) / g.cell, fy = (vrDot(o, g.t) - g.v0) / g.cell;

      // outside every triangle's box (with its margin): no triangle can be met
      if (!(fx >= 0.0f) || !(fy >= 0.0f) || fx > float(g.G) || fy > float(g.G))
        return false;

      const auto& list = g.cells[size_t(std::min(uint32_t(fy), g.G - 1)) * g.G + std::min(uint32_t(fx), g.G - 1)];
      float best = 1e30f;
      bool hit = false;

      for (uint32_t i : list) {
        const TriRef& r = s.closeBy[i];
        const SkinMesh& m = *s.meshes[r.mesh];
        VrVector3 a = corner(m, r.tri, 0), b = corner(m, r.tri, 1), c = corner(m, r.tri, 2);
        float tt = 0.0f;
        g.tested++;

        if (!rayTriangle(o, d, a, b, c, tt) || tt < 0.0f || tt > len || std::fabs(tt - prefer) >= best)
          continue;

        best = std::fabs(tt - prefer);
        t = tt;
        VrVector3 n = crossOf(b - a, c - a);
        normal = vrDot(n, n) > 1e-16f ? unitOr(n, VrVector3 { 0.0f, 1.0f, 0.0f }) : VrVector3 { 0.0f, 1.0f, 0.0f };

        if (vrDot(normal, d) > 0.0f)
          normal = normal * -1.0f;

        tri = r;
        hit = true;
      }

      return hit;
    }

    bool pinToSkin(const Soup& s, Wound& w, const VrVector3& p, const VrGameRotation& M, float scale, const std::vector<VrVector3>& snap,
        uint32_t& atEdge) {
      atEdge = 0;
      VrVector3 b = columnOf(M, 0), t = columnOf(M, 1), n = columnOf(M, 2);
      float t0 = 0.0f;
      VrVector3 nn;
      TriRef tri0;
      PinGrid grid;   // 05/12 round 5 (perf-0512, d3d9.vrGorePinGrid): all the rays below go along -n
      buildPinGrid(s, b, t, n, grid);

      if (!rayNearGrid(s, grid, p + n * 6.0f, n * -1.0f, 16.0f, 6.0f, t0, nn, tri0))
        return false;

      uint32_t first = w.plate, end = w.spare, N = end - first;
      float maxR = 0.0f;

      for (uint32_t k = first; k < first + 98 && k < end; k++)
        maxR = std::max(maxR, std::sqrt(snap[k].x * snap[k].x + snap[k].y * snap[k].y) * scale);

      float step = std::max(maxR / 48.0f, 0.05f);
      struct Sample { float arc, along, t; TriRef tri; };
      std::unordered_map<int32_t, uint32_t> angleOf;
      std::vector<float> angles;
      std::vector<int32_t> angIdx(N, -1);

      for (uint32_t i = 0; i < N; i++) {
        const VrVector3& v = snap[first + i];

        if (std::sqrt(v.x * v.x + v.y * v.y) * scale <= 1e-4f)
          continue;

        float a = std::atan2(v.y, v.x);
        int32_t key = int32_t(std::lround(a * 4096.0f));
        auto it = angleOf.find(key);

        if (it == angleOf.end()) {
          it = angleOf.emplace(key, uint32_t(angles.size())).first;
          angles.push_back(a);
        }

        angIdx[i] = int32_t(it->second);
      }

      // job1 0x104FFB90 / march 0x1051DAE0: re-projected along the FIXED n; stops at a jump or a fold (the skin's edge)
      std::vector<std::vector<Sample>> paths(angles.size());
      float maxDist = maxR + step;

      for (size_t j = 0; j < angles.size(); j++) {
        VrVector3 dir = b * std::cos(angles[j]) + t * std::sin(angles[j]);
        auto& out = paths[j];
        out.push_back({ 0.0f, 0.0f, t0, tri0 });
        VrVector3 prev = p + n * (6.0f - t0);
        float arc = 0.0f, lastT = t0;

        for (uint32_t i = 1; i < 600 && arc < maxDist; i++) {
          float along = float(i) * step, tt = 0.0f;
          TriRef r;

          if (!rayNearGrid(s, grid, p + dir * along + n * 6.0f, n * -1.0f, 16.0f, lastT, tt, nn, r) || std::fabs(tt - lastT) > 6.0f * step + 0.3f)
            break;

          VrVector3 q = p + dir * along + n * (6.0f - tt);
          arc += vrLength(q - prev);
          prev = q;
          lastT = tt;
          out.push_back({ arc, along, tt, r });
        }
      }

      // job2 0x104FFCE0 and the binding 0x104FE7D1: each rim vertex's triangle, place and height
      w.pins.clear();

      for (uint32_t i = 0; i < N; i++) {
        uint32_t k = first + i;
        const VrVector3& v = snap[k];
        float r = std::sqrt(v.x * v.x + v.y * v.y) * scale;
        bool approx = false;
        VrVector3 P = p + n * (6.0f - t0);
        TriRef tri = tri0;

        if (r > 1e-4f && angIdx[i] >= 0) {
          float a = angles[angIdx[i]];
          VrVector3 dir = b * std::cos(a) + t * std::sin(a);
          const auto& S = paths[angIdx[i]];
          size_t m = 1;

          for (; m < S.size() && r > S[m].arc; m++) { }

          if (m >= S.size()) {
            approx = true;
            tri = S.back().tri;
            P = p + dir * S.back().along + n * (6.0f - S.back().t);
          } else {
            float f = S[m].arc > S[m - 1].arc ? (r - S[m - 1].arc) / (S[m].arc - S[m - 1].arc) : 0.0f;
            float along = S[m - 1].along + (S[m].along - S[m - 1].along) * f;
            float tv = S[m - 1].t + (S[m].t - S[m - 1].t) * f, tt = 0.0f;
            TriRef r2;

            if (rayNearGrid(s, grid, p + dir * along + n * 6.0f, n * -1.0f, 16.0f, tv, tt, nn, r2) && std::fabs(tt - tv) < 6.0f * step + 0.3f) {
              tri = r2;
              P = p + dir * along + n * (6.0f - tt);
            } else {
              approx = true;
              tri = S[m].tri;
              P = p + dir * S[m].along + n * (6.0f - S[m].t);
            }
          }
        }

        atEdge += approx ? 1 : 0;
        float h = k >= w.ring ? 0.05f : (v.z > 0.0f ? 0.4f : -0.4f);

        if (k < w.ring && approx)
          h = 0.0f;

        const SkinMesh& m = *s.meshes[tri.mesh];
        Pin pin;

        if (!baryOf(corner(m, tri.tri, 0), corner(m, tri.tri, 1), corner(m, tri.tri, 2), P, pin.w))
          return false;

        int32_t slot = slotOf(w, &s, tri.mesh, s.meshes[tri.mesh], tri.tri);

        if (slot < 0)
          return false;

        pin.tri = uint16_t(slot);
        pin.h = h;
        w.pins.push_back(pin);
      }

      if (grid.ok && g_gorePinGridLogs < 4) {
        g_gorePinGridLogs++;
        Logger::info(str::format("VR: Self gore: the pin's grid (d3d9.vrGorePinGrid): ", grid.G, "x", grid.G, " cells over ", s.closeBy.size(),
          " skin triangles; ", grid.rays, " rays tested ", grid.tested, " triangles (", grid.rays ? double(grid.tested) / double(grid.rays) : 0.0,
          " a ray; the full walk ", s.closeBy.size(), ")"));
      }

      // the first three bindings must evaluate (0x104FEEEF)
      for (size_t j = 0; j < w.binds.size() && j < 3; j++) {
        if (!evalBinding(w.binds[j]))
          return false;
      }

      return true;
    }

    // The runs made with the wound (0x104FF14F): none for fire; else 3 + 17.99 r^1.3, the first 4..6 staggered
    void makeRuns(Wound& w) {
      w.runs.clear();

      if (w.kind == KindFire)
        return;

      uint32_t count = 3 + uint32_t(17.99f * std::pow(rand01(), 1.3f));
      uint32_t staggered = 4 + uint32_t(2.99f * rand01());
      float t0 = 0.03f + 0.1f * rand01(), at = t0;
      float sz = std::clamp(w.scale / 2.4f, 0.8f, 1.6f);

      for (uint32_t i = 0; i < count && i < MostRuns; i++) {
        Run r;
        r.start = at;

        if (i < staggered)
          at += 0.05f + 0.1f * rand01();
        else
          r.start = t0 + 0.3f + 2.2f * rand01();

        r.life   = 3.0f + 13.0f * rand01();
        r.speed  = 1.6f + 2.4f * rand01();
        r.width  = r.width0 = (0.28f + 0.17f * rand01()) * 1.5f * sz;
        r.seed   = 6.28f * rand01();
        r.freq   = 0.8f + 2.0f * rand01();
        r.wfac   = 1.0f;
        w.runs.push_back(r);
      }
    }

    // ---- the runs sliding down the skin (0x10527690 birth, 0x104F7E00 step, 0x10520140 trail)

    bool roomFor(const Wound& w, Run& r, uint32_t n) {
      while (r.trail.size() + n + 4 >= TrailMost) {
        int32_t best = -1;
        float bestD = 0.08f;

        for (size_t i = 1; i + 1 < r.trail.size(); i++) {
          if (r.trail[i].width <= 0.0f || r.trail[i - 1].width <= 0.0f || r.trail[i + 1].width <= 0.0f)
            continue;

          VrVector3 a, b, c, unused;
          slotPoint(w, r.trail[i - 1].tri, r.trail[i - 1].b, a, unused);
          slotPoint(w, r.trail[i].tri, r.trail[i].b, b, unused);
          slotPoint(w, r.trail[i + 1].tri, r.trail[i + 1].b, c, unused);
          VrVector3 chord = c - a;
          float len = vrLength(chord);

          if (len > 4.0f)
            continue;

          float d = len > 1e-6f ? vrLength(crossOf(b - a, chord)) / len : vrLength(b - a);

          if (d < bestD) {
            bestD = d;
            best = int32_t(i);
          }
        }

        if (best < 0)
          break;

        r.trail.erase(r.trail.begin() + best);
      }

      return r.trail.size() + n < TrailMost;
    }

    void stopRun(Run& r, const char* why) {
      r.alive = false;
      r.stop = why;
    }

    void emitPoint(const Wound& w, Run& r) {
      r.wfac = 0.6f * r.wfac + 0.4f * (0.7f + 0.6f * rand01());

      if (!roomFor(w, r, 2)) {
        stopRun(r, "its trail full");
        return;
      }

      TrailPt pt;
      pt.tri = r.tri;
      std::memcpy(pt.b, r.b, sizeof(pt.b));
      pt.width = r.wfac;
      pt.age = r.age;
      r.trail.push_back(pt);
    }

    void birthRun(Wound& w, Run& r) {
      // the second ring of the stain (16 rim entries from (ring - plate) + 16): its lowest vertex as drawn, +-7 round it
      uint32_t base = (w.ring - w.plate) + 16;

      if (base + 16 > w.pins.size()) {
        r.start = 1e30f;
        return;
      }

      uint32_t low = 0;
      float lowZ = 1e30f;

      for (uint32_t v = 0; v < 16; v++) {
        const Pin& pin = w.pins[base + v];
        VrVector3 p, n;
        slotPoint(w, pin.tri, pin.w, p, n);
        p = p + n * pin.h;

        if (p.z < lowZ) {
          lowZ = p.z;
          low = v;
        }
      }

      uint32_t v = (low + uint32_t(int32_t(14.24f * rand01()) - 7 + 16)) & 15;
      const Pin& pin = w.pins[base + v];
      r.tri = pin.tri;
      float sum = 0.0f;

      for (uint32_t k = 0; k < 3; k++)
        sum += (r.b[k] = std::max(0.0f, pin.w[k]));

      for (uint32_t k = 0; k < 3; k++)
        r.b[k] = sum > 1e-6f ? r.b[k] / sum : 1.0f / 3.0f;

      r.started = r.alive = true;
      emitPoint(w, r);
    }

    void corners(const Wound& w, uint16_t slot, VrVector3 p[3], VrVector3 n[3]) {
      for (uint32_t k = 0; k < 3; k++) {
        p[k] = w.binds[w.tris[slot * 3 + k]].P;
        n[k] = w.binds[w.tris[slot * 3 + k]].N;
      }
    }

    void stepRun(Wound& w, Run& r, float dt) {
      if (!r.alive)
        return;

      if ((r.age += dt) >= r.life) {
        stopRun(r, "its time was up");
        return;
      }

      float dist = r.speed * std::pow(std::max(0.0f, 1.0f - r.age / r.life), 0.7f) * dt;
      const float seg = 0.55f;

      for (uint32_t n = 0; dist > 1e-4f && r.alive && n < 96; n++) {
        VrVector3 p[3], vn[3];
        corners(w, r.tri, p, vn);
        VrVector3 c = crossOf(p[1] - p[0], p[2] - p[0]);

        if (vrDot(c, c) < 1e-12f) {
          stopRun(r, "a flat triangle");
          break;
        }

        VrVector3 nF = unitOr(c, VrVector3 { 0.0f, 0.0f, 1.0f });

        if (vrDot(nF, vn[0] * r.b[0] + vn[1] * r.b[1] + vn[2] * r.b[2]) < 0.0f)
          nF = nF * -1.0f;

        VrVector3 down = { 0.0f, 0.0f, -1.0f };
        VrVector3 gt = down - nF * vrDot(nF, down);
        float g = vrLength(gt);

        if (g < 0.08f) {
          stopRun(r, nF.z < -0.3f ? "fell to the ground" : "level");
          break;
        }

        float slow = g < 0.3f ? g / 0.3f : 1.0f;
        float a = 0.06f * std::sin(2.7f * r.freq * r.age + 1.9f * r.seed) + 0.1f * std::sin(r.freq * r.age + r.seed);
        VrVector3 d0 = gt * (1.0f / g);
        VrVector3 d = unitOr(d0 * std::cos(a) + crossOf(nF, d0) * std::sin(a), d0);
        float h = std::min(std::max(0.01f, (seg - r.acc) / slow), dist);
        float move = h * slow;
        VrVector3 P = p[0] * r.b[0] + p[1] * r.b[1] + p[2] * r.b[2];
        float nb[3];

        if (!baryOf(p[0], p[1], p[2], P + d * move, nb)) {
          stopRun(r, "a flat triangle");
          break;
        }

        if (nb[0] >= 0.0f && nb[1] >= 0.0f && nb[2] >= 0.0f) {
          std::memcpy(r.b, nb, sizeof(nb));
          r.acc += move;
          dist -= h;

          if (r.acc >= seg) {
            emitPoint(w, r);
            r.acc = 0.0f;
            r.steps++;
          }

          continue;
        }

        // the exit edge: the smallest crossing along the move
        float te = 1.0f;
        int32_t out = -1;

        for (uint32_t k = 0; k < 3; k++) {
          if (nb[k] < 0.0f && r.b[k] - nb[k] > 1e-9f) {
            float tk = r.b[k] / (r.b[k] - nb[k]);

            if (tk < te) {
              te = tk;
              out = int32_t(k);
            }
          }
        }

        if (out < 0) {
          stopRun(r, "no edge crossed");
          break;
        }

        float eb[3], sum = 0.0f;

        for (uint32_t k = 0; k < 3; k++)
          sum += (eb[k] = std::max(0.0f, r.b[k] + (nb[k] - r.b[k]) * te));

        eb[out] = 0.0f;
        sum = eb[(out + 1) % 3] + eb[(out + 2) % 3];

        for (uint32_t k = 0; k < 3; k++)
          eb[k] = sum > 1e-9f ? eb[k] / sum : (k == uint32_t(out) ? 0.0f : 0.5f);

        std::memcpy(r.b, eb, sizeof(eb));
        r.acc += move * te;
        dist -= h * te;

        // the neighbour across the welded edge
        const TriRef here = w.slotTri[r.tri];
        const MeshPtr mesh = w.meshes[here.mesh];
        int32_t next = mesh->adj[here.tri * 3 + out];

        if (next < 0) {
          emitPoint(w, r);
          stopRun(r, "fell to the ground");
          break;
        }

        uint32_t e1 = (out + 1) % 3, e2 = (out + 2) % 3;
        VrVector3 edge = p[e2] - p[e1];

        if (std::fabs(edge.z) < 1e-4f * g) {
          stopRun(r, "level (a crease)");
          break;
        }

        int32_t slot = slotOf(w, nullptr, 0, mesh, uint32_t(next));

        if (slot < 0) {
          stopRun(r, "a vertex not bound");
          break;
        }

        float bnext[3] = { 0.0f, 0.0f, 0.0f };
        uint32_t matched = 0;

        for (uint32_t k = 0; k < 3; k++) {
          uint32_t wk = mesh->weld[mesh->tri[uint32_t(next) * 3 + k]];

          if (wk == mesh->weld[mesh->tri[here.tri * 3 + e1]]) { bnext[k] = r.b[e1]; matched++; }
          else if (wk == mesh->weld[mesh->tri[here.tri * 3 + e2]]) { bnext[k] = r.b[e2]; matched++; }
        }

        if (matched < 2) {
          stopRun(r, "could not enter the next triangle");
          break;
        }

        r.tri = uint16_t(slot);
        std::memcpy(r.b, bnext, sizeof(bnext));
      }

      if (r.alive && r.acc >= seg) {
        emitPoint(w, r);
        r.acc = 0.0f;
      }
    }

    // ---- the runs drawn in the spare vertices (0x10534B30)

    void drawRuns(Wound& w, VrVector3* V, VrVector3* Nn, const VrGameRotation& Rt, const VrVector3& T, float s, VrVector3& mn, VrVector3& mx) {
      if (w.count <= LeastModelVertices)
        return;

      float inv = 1.0f / s;
      uint32_t mask = 0;
      auto grow = [&] (const VrVector3& v) {
        mn = { std::min(mn.x, v.x), std::min(mn.y, v.y), std::min(mn.z, v.z) };
        mx = { std::max(mx.x, v.x), std::max(mx.y, v.y), std::max(mx.z, v.z) };
      };

      for (uint32_t j = 0; j < MostRuns; j++) {
        uint32_t base = w.spare + j * SlotVertices, bit = 1u << j;
        Run* r = j < w.runs.size() && w.runs[j].started ? &w.runs[j] : nullptr;
        VrVector3 P[TrailMost + 2], N[TrailMost + 2];
        float wf[TrailMost + 2], ag[TrailMost + 2], width[TrailMost + 2];
        uint32_t k = 0;
        bool valid = r != nullptr;

        if (r) {
          for (const TrailPt& pt : r->trail) {
            if (k + 2 >= TrailMost)
              break;

            slotPoint(w, pt.tri, pt.b, P[k], N[k]);
            wf[k] = pt.width;
            ag[k] = pt.age;
            k++;
          }

          slotPoint(w, r->tri, r->b, P[k], N[k]);   // the head
          wf[k] = r->wfac;
          ag[k] = r->age;
          k++;

          for (uint32_t i = 0; i < k && valid; i++)
            valid = finiteVec(P[i]) && vrLength(P[i] - T) < 300.0f;

          for (uint32_t i = 1; i < k; i++) {
            if (vrLength(P[i] - P[i - 1]) > 3.0f && wf[i] > 0.0f && wf[i - 1] > 0.0f) { k = i; break; }
          }

          for (uint32_t i = 1; i < k; i++) {   // the player's: any jump over 2 units
            if (vrLength(P[i] - P[i - 1]) > 2.0f) { k = i; break; }
          }

          for (uint32_t i = 0; i < k; i++) {
            float tt = k > 1 ? float(i) / float(k - 1) : 0.0f;
            width[i] = (0.75f + 0.25f * std::exp(-(r->age - ag[i]) / 3.0f)) * wf[i] * r->width * (1.0f - 0.5f * tt)
                     * (1.0f + 0.4f * (1.0f - tt) * (1.0f - tt));
          }

          // the head cap (kind 0)
          if (k >= 2 && k < TrailMost) {
            VrVector3 d = unitOr(P[k - 1] - P[k - 2], VrVector3 { 0.0f, 0.0f, -1.0f });
            P[k] = P[k - 1] + d * (0.3f * width[k - 1]);
            N[k] = N[k - 1];
            width[k] = 0.55f * width[k - 1];
            k++;
          }
        }

        if (!valid) {
          if (w.drawn & bit) {
            for (uint32_t q = 0; q < SlotVertices; q++)
              V[base + q] = V[base + CoreOffset + q] = VrVector3 { 0.0f, 0.0f, 0.0f };
          }

          continue;
        }

        mask |= bit;
        VrVector3 last1 = { 0.0f, 0.0f, 0.0f }, last2 = { 0.0f, 0.0f, 0.0f };

        for (uint32_t i = 0; i < TrailMost; i++) {
          uint32_t a = base + 2 * i;

          if (i >= k) {
            V[a] = V[a + 1] = last1;
            V[a + CoreOffset] = V[a + CoreOffset + 1] = last2;
            continue;
          }

          VrVector3 d = P[std::min(i + 1, k - 1)] - P[i > 0 ? i - 1 : 0];

          if (vrDot(d, d) < 1e-8f)
            d = { N[i].x * N[i].z, N[i].y * N[i].z, N[i].z * N[i].z - 1.0f };

          VrVector3 S = crossOf(N[i], d);
          S = vrDot(S, S) > 1e-10f ? unitOr(S, S) : unitOr(crossOf(N[i], VrVector3 { 1.0f, 0.0f, 0.0f }), VrVector3 { 0.0f, 1.0f, 0.0f });
          float wi = std::min(width[i], 1.4f);
          VrVector3 C = P[i] + N[i] * 0.06f;
          VrVector3 Lc = Rt * (C - T) * inv, Ls = Rt * S * inv;
          V[a]     = Lc + Ls * (0.5f * wi);
          V[a + 1] = Lc - Ls * (0.5f * wi);
          last1 = Lc;
          V[a + CoreOffset]     = Lc + Ls * (0.15f * wi);
          V[a + CoreOffset + 1] = Lc - Ls * (0.15f * wi);
          last2 = Lc;

          if (Nn) {
            VrVector3 nl = unitOr(Rt * N[i], VrVector3 { 0.0f, 1.0f, 0.0f });
            Nn[a] = Nn[a + 1] = Nn[a + CoreOffset] = Nn[a + CoreOffset + 1] = nl;
          }

          grow(V[a]); grow(V[a + 1]); grow(V[a + CoreOffset]); grow(V[a + CoreOffset + 1]);
        }
      }

      w.drawn = mask;
    }

    // ---- bend 0x104E4870 + runs 0x104E3960 + write 0x104E6CC0: -1 bad state, 1 the skin not usable now, 0 nothing moved, 2 written
    int32_t bend(Wound& w, bool force) {
      uintptr_t bone = w.clone ? rd<uintptr_t>(w.clone, VrGame::ObjectParent) : 0;

      if (!bone || bone != w.node || !w.data || w.pins.empty() || !VrGameMemory::readable(bone + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize))
        return -1;

      auto* V  = reinterpret_cast<VrVector3*>(rd<uintptr_t>(w.data, DataVertices));
      auto* Nn = reinterpret_cast<VrVector3*>(rd<uintptr_t>(w.data, DataNormals));

      if (!V || rd<uint16_t>(w.data, DataVertexCount) != w.count || w.plate + w.pins.size() != w.spare)
        return -1;

      VrGameRotation boneR = rd<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
      VrVector3      boneT = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation);
      float          boneS = rd<float>(bone, VrGame::ObjectWorldScale);
      VrGameRotation R  = boneR * rd<VrGameRotation>(w.clone, VrGame::ObjectLocalRotation);
      VrVector3      T  = boneR * rd<VrVector3>(w.clone, VrGame::ObjectLocalTranslation) * boneS + boneT;
      float          s  = boneS * rd<float>(w.clone, VrGame::ObjectLocalScale);
      s = s > 1e-5f ? s : 1.0f;
      VrGameRotation Rt = vrTranspose(R);
      float inv = 1.0f / s;

      if (!finiteVec(T))
        return 1;

      for (Binding& b : w.binds) {
        if (!VrGameMemory::readable(b.mesh->geom, VrGame::GeometrySkinInstance + 4)
         || rd<uintptr_t>(b.mesh->geom, GeometryDataPtr) != b.mesh->data || rd<uintptr_t>(b.mesh->geom, VrGame::GeometrySkinInstance) != b.mesh->inst
         || !evalBinding(b) || vrLength(b.P - T) >= 300.0f)
          return 1;
      }

      w.fails = 0;
      std::vector<VrVector3> L(w.binds.size());

      for (size_t i = 0; i < w.binds.size(); i++)
        L[i] = Rt * (w.binds[i].P - T) * inv;

      ULONGLONG now = GetTickCount64();
      float dt = std::min(0.25f, float(now - w.tick) / 1000.0f);
      w.tick = now;
      w.clock += dt;
      bool runsLive = false;

      for (const Run& r : w.runs)
        runsLive = runsLive || (r.started ? r.alive : r.start < 1e29f);

      if (!force && !runsLive && w.lastL.size() == L.size()) {
        float thr = (BendEps * inv) * (BendEps * inv);
        bool still = true;

        for (size_t i = 0; i < L.size() && still; i++) {
          VrVector3 d = L[i] - w.lastL[i];
          still = vrDot(d, d) < thr;
        }

        if (still)
          return 0;
      }

      // the runs (born at their time on the wound's clock, stepped)
      for (Run& r : w.runs) {
        if (!r.started && w.clock >= r.start)
          birthRun(w, r);

        if (r.started)
          stepRun(w, r, dt);

        if (r.started && !r.alive && r.stop && !r.stopSaid) {
          r.stopSaid = true;

          if (logged(g_runLogs, 20))
            Logger::info(str::format("VR: Self gore: a run of the wound on our '", w.bone, "' stopped: ", r.stop, " (", r.trail.size(),
              " trail points, ", r.age, " s)"));
        }
      }

      // the rim: pos = Rt (sum b P - T) / s + (h / s) normalize(sum b Nl); positions of the plate and the ring, normals of the ring
      VrVector3 mn = {  1e30f,  1e30f,  1e30f }, mx = { -1e30f, -1e30f, -1e30f };
      auto grow = [&] (const VrVector3& v) {
        mn = { std::min(mn.x, v.x), std::min(mn.y, v.y), std::min(mn.z, v.z) };
        mx = { std::max(mx.x, v.x), std::max(mx.y, v.y), std::max(mx.z, v.z) };
      };

      for (size_t j = 0; j < w.pins.size(); j++) {
        const Pin& pin = w.pins[j];
        VrVector3 P = { 0.0f, 0.0f, 0.0f }, Nw = { 0.0f, 0.0f, 0.0f };

        for (uint32_t k = 0; k < 3; k++) {
          const Binding& b = w.binds[w.tris[pin.tri * 3 + k]];
          P  = P + b.P * pin.w[k];
          Nw = Nw + b.N * pin.w[k];
        }

        VrVector3 nl = unitOr(Rt * Nw, VrVector3 { 0.0f, 1.0f, 0.0f });
        VrVector3 pos = Rt * (P - T) * inv + nl * (pin.h * inv);

        if (!finiteVec(pos))
          return 0;

        uint32_t v = w.plate + uint32_t(j);
        V[v] = pos;
        grow(pos);

        if (v >= w.ring && Nn)
          Nn[v] = nl;
      }

      drawRuns(w, V, Nn, Rt, T, s, mn, mx);

      if (!w.craterBox) {
        w.craterMin = {  1e30f,  1e30f,  1e30f };
        w.craterMax = { -1e30f, -1e30f, -1e30f };

        for (uint32_t v = 0; v < w.plate; v++) {
          w.craterMin = { std::min(w.craterMin.x, V[v].x), std::min(w.craterMin.y, V[v].y), std::min(w.craterMin.z, V[v].z) };
          w.craterMax = { std::max(w.craterMax.x, V[v].x), std::max(w.craterMax.y, V[v].y), std::max(w.craterMax.z, V[v].z) };
        }

        w.craterBox = true;
      }

      grow(w.craterMin);
      grow(w.craterMax);
      wr<VrVector3>(w.data, DataBoundCenter, (mn + mx) * 0.5f);
      wr<float>(w.data, DataBoundRadius, vrLength(mx - mn) * 0.5f);
      w.lastL = std::move(L);
      markChanged(w.data, 3);
      return 2;
    }

    // 0x104E3850: 90 updates in a row with the skin not usable: the runs' vertices put away, the wound no longer bent
    void bendFailed(Wound& w) {
      if (++w.fails <= BendGiveUp)
        return;

      // 23/11 (crash 22:58, d3d9.dll+0x1F8439 in tendOurs -> bendFailed, eax 0 reading 0x20): a PAINTED wound has no model data
      auto* V = w.data ? reinterpret_cast<VrVector3*>(rd<uintptr_t>(w.data, DataVertices)) : nullptr;

      if (V && w.count > LeastModelVertices) {
        for (uint32_t v = w.spare; v < w.count; v++)
          V[v] = VrVector3 { 0.0f, 0.0f, 0.0f };

        markChanged(w.data, 1);
      }

      w.bound = false;

      if (logged(g_bendLogs))
        Logger::warn(str::format("VR: Self gore: bending a stain on our own body failed - it stays as it is (the wound on our '", w.bone, "')"));
    }

    void dropOurs(Wound& w) {
      uintptr_t parent = w.clone ? rd<uintptr_t>(w.clone, VrGame::ObjectParent) : 0;

      if (w.clone && !w.fp)
        sceneLights(w.clone, false);

      if (parent && VrGameMemory::readable(parent, 8))
        vmethod<DetachFn>(parent, VrGame::NodeDetachChildSlot)(reinterpret_cast<void*>(parent), reinterpret_cast<void*>(w.clone));

      letGo(w.clone);
      w.clone = 0;
    }

    // ---- MODWVR's PAINTED mode (its default, bBodyMap = 1, bBloodMap = 1; C:\src\fnv-re\modwvr-gore-port.md section 10): the wound
    // never in the scene; its rim pinned to the skin as in the mesh mode, then painted into the body map (paintStamp 0x10514750: the
    // plate's triangles claim the surface, the ring's are the coloured stamp, the crater's the hole), its runs flowing on the skin
    // and painted as they go (0x10515800); vr_body_map.cpp keeps and draws the map

    // A pinned point in the rest (bind) space of its skin piece, and that piece
    bool restOf(const Wound& w, uint16_t slot, const float b[3], float h, VrVector3& rest, VrVector3& normal, int32_t& piece) {
      const Binding& a = w.binds[w.tris[slot * 3]];
      const Binding& c = w.binds[w.tris[slot * 3 + 1]];
      const Binding& d = w.binds[w.tris[slot * 3 + 2]];

      if (a.mesh != c.mesh || a.mesh != d.mesh)
        return false;

      const SkinMesh& m = *a.mesh;
      normal = unitOr(m.bindN[a.vtx] * b[0] + m.bindN[c.vtx] * b[1] + m.bindN[d.vtx] * b[2], VrVector3 { 0.0f, 1.0f, 0.0f });
      rest = m.bind[a.vtx] * b[0] + m.bind[c.vtx] * b[1] + m.bind[d.vtx] * b[2] + normal * h;
      piece = vrBodyMapPiece(m.geom, w.fp);
      return piece >= 0 && finiteVec(rest);
    }

    // 1058c000: the face normal (rest space) turned the way of its corners' normals
    bool restFace(const VrVector3 p[3], const VrVector3 n[3], VrVector3& face) {
      VrVector3 f = crossOf(p[1] - p[0], p[2] - p[0]);

      if (vrDot(f, f) < 1e-12f)
        return false;

      face = unitOr(f, VrVector3 { 0.0f, 0.0f, 1.0f });

      if (vrDot(face, n[0] + n[1] + n[2]) < 0.0f)
        face = face * -1.0f;

      return true;
    }

    bool invert3(const VrGameRotation& a, VrGameRotation& out) {
      const auto& m = a.m;
      float det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);

      if (std::fabs(det) < 1e-12f)
        return false;

      float k = 1.0f / det;
      out.m[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * k;
      out.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * k;
      out.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * k;
      out.m[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) * k;
      out.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * k;
      out.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * k;
      out.m[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * k;
      out.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * k;
      out.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * k;
      return true;
    }

    // paintStamp 0x10514750
    void paintStamp(const Soup& s, Wound& w, const VrVector3& p, const VrGameRotation& M, uint32_t counts[3]) {
      counts[0] = counts[1] = counts[2] = 0;
      size_t triCount = w.snapTris.size() / 3;

      // (23/11, the test of 0563ee3c1800: '0 of its stamp' every time: this asked 0xDC0 + 160 of the 3664 / 3824 triangles)
      if (triCount <= 0xDC0 + 64 || w.pins.size() != size_t(w.spare - w.plate))
        return;

      size_t start = triCount - 0xDC0;
      constexpr float Threshold = 112.0f / 255.0f;   // f0 0.4392157
      uint32_t uvSets = w.snapUv.size() >= size_t(w.count) * 2 ? 1u : 0u;
      int32_t stampCode = vrBodyMapStampId(w.kind, int32_t(w.variant));

      auto corner = [&] (uint16_t idx, VrBodyMapVertex& v, VrVector3& n, int32_t& piece) {
        if (idx < w.plate || idx >= w.spare)
          return false;

        const Pin& pin = w.pins[idx - w.plate];

        if (!restOf(w, pin.tri, pin.w, pin.h, v.rest, n, piece))
          return false;

        // 23/11 (the test of c3ce3698d0fd: whole rings painted solid): the ring's UV as every MODWVR bullet and energy model bakes it
        // (u = 0.75 + 0.1046 x, v = 0.5 - 0.2101 y: all 32 NIFs, exact); the loaded data's only for the cut / blunt models
        if (w.kind != KindSlash && idx < w.snapV.size()) {
          v.u = 0.75f + 0.1046f * w.snapV[idx].x;
          v.v = 0.5f - 0.2101f * w.snapV[idx].y;
        } else {
          v.u = uvSets ? w.snapUv[size_t(idx) * 2] : 0.0f;
          v.v = uvSets ? w.snapUv[size_t(idx) * 2 + 1] : 0.0f;
        }
        return true;
      };

      auto paintRange = [&] (size_t from, size_t to, int32_t mode, int32_t code, float f0, uint32_t& counted, bool upOnly) {
        for (size_t t = from; t < to && t < triCount; t++) {
          VrBodyMapVertex v[3];
          VrVector3 n[3], P[3], face;
          int32_t piece[3];
          bool ok = true;

          for (uint32_t k = 0; k < 3 && ok; k++) {
            uint16_t idx = w.snapTris[t * 3 + k];
            ok = (!upOnly || (idx < w.snapV.size() && w.snapV[idx].z > 0.0f)) && corner(idx, v[k], n[k], piece[k]);
            P[k] = v[k].rest;
          }

          if (!ok || piece[0] != piece[1] || piece[0] != piece[2] || !restFace(P, n, face))
            continue;

          vrBodyMapPaint(piece[0], v, face, mode, code, f0, 1.0f, 0);
          counted++;
        }
      };

      // A: the plate's upper triangles claim the surface (flat height, code 0x30); B: the ring's, the coloured stamp
      paintRange(start, start + 64, 1, 0x30, 0.0f, counts[0], true);
      paintRange(start + 64, start + 160, 0, stampCode, Threshold, counts[1], false);

      // C: the hole (its frame from the skin under the hit, the crater's vertices laid flat on it: depth below, angle round it)
      VrVector3 n = columnOf(M, 2);
      float t0 = 0.0f;
      VrVector3 nn;
      TriRef tri0;

      if (!rayNear(s, p + n * 6.0f, n * -1.0f, 16.0f, 6.0f, t0, nn, tri0))
        return;

      const SkinMesh& m = *s.meshes[tri0.mesh];
      VrVector3 W[3], Rs[3], Rn[3];

      for (uint32_t k = 0; k < 3; k++) {
        uint16_t v = m.tri[tri0.tri * 3 + k];
        W[k]  = m.P[v];
        Rs[k] = m.bind[v];
        Rn[k] = m.bindN[v];
      }

      float b[3];
      VrVector3 H = p + n * (6.0f - t0), restN;
      VrGameRotation E = columns(W[1] - W[0], W[2] - W[0], unitOr(crossOf(W[1] - W[0], W[2] - W[0]), n));
      VrGameRotation F = columns(Rs[1] - Rs[0], Rs[2] - Rs[0], unitOr(crossOf(Rs[1] - Rs[0], Rs[2] - Rs[0]), VrVector3 { 0.0f, 0.0f, 1.0f }));
      VrGameRotation Ei;
      int32_t piece = vrBodyMapPiece(m.geom, w.fp);

      if (piece < 0 || !baryOf(W[0], W[1], W[2], H, b) || !invert3(E, Ei) || !restFace(Rs, Rn, restN))
        return;

      VrGameRotation A = F * Ei;
      VrVector3 O = Rs[0] * b[0] + Rs[1] * b[1] + Rs[2] * b[2];
      VrVector3 U = unitOr(A * columnOf(M, 0), VrVector3 { 1.0f, 0.0f, 0.0f });
      VrVector3 V = unitOr(A * columnOf(M, 1), VrVector3 { 0.0f, 1.0f, 0.0f });
      int32_t burn = (w.kind >= KindLaser && w.kind <= KindFire) ? std::min(w.kind - 2, 5) : 0;

      for (size_t t = 64; t < start; t++) {
        VrBodyMapVertex v[3];
        bool ok = true;

        for (uint32_t k = 0; k < 3 && ok; k++) {
          uint16_t idx = w.snapTris[t * 3 + k];

          if (!(ok = idx < w.snapV.size()))
            break;

          const VrVector3& q = w.snapV[idx];
          float depth = std::max(0.0f, -q.z * w.scale);
          float around = std::atan2(q.y, q.x) / 6.2831853f + 0.5f;
          v[k].rest = O + U * (q.x * w.scale) + V * (q.y * w.scale);
          v[k].c0 = std::clamp(depth / 2.5f, 0.0f, 1.0f);
          v[k].c1 = std::clamp(around, 0.0f, 1.0f);
          v[k].c2 = w.kind == KindExit ? 1.0f : 0.0f;
        }

        if (!ok)
          continue;

        vrBodyMapPaint(piece, v, restN, 2, 0x30, 0.0f, 1.0f, uint32_t(burn << 4));
        counts[2]++;
      }
    }

    // 0x10515800: each run's segments painted once (the last again) as entry / exit ribbons along the strip v 0.8926..0.9961
    void paintRuns(Wound& w) {
      int32_t code = vrBodyMapStampId(w.kind == KindExit ? 1 : 0, w.kind == KindSlash ? 0 : int32_t(w.variant));
      constexpr float Threshold = 112.0f / 255.0f;

      for (uint32_t j = 0; j < w.runs.size() && j < MostRuns; j++) {
        Run& r = w.runs[j];

        if (!r.started)
          continue;

        struct Pt { VrVector3 P, N; int32_t piece = -1; float width = 0.0f; bool ok = false; };
        std::vector<Pt> pts;
        std::vector<const TrailPt*> src;

        for (const TrailPt& pt : r.trail) {
          if (src.size() + 1 >= TrailMost)
            break;

          src.push_back(&pt);
        }

        TrailPt head;
        head.tri = r.tri;
        std::memcpy(head.b, r.b, sizeof(head.b));
        head.width = r.wfac;
        head.age = r.age;
        src.push_back(&head);
        size_t n = src.size();

        for (size_t i = 0; i < n; i++) {
          Pt p;
          float tt = n > 1 ? float(i) / float(n - 1) : 0.0f;
          p.ok = restOf(w, src[i]->tri, src[i]->b, 0.0f, p.P, p.N, p.piece);
          p.width = std::min(1.4f, (0.75f + 0.25f * std::exp(-(r.age - src[i]->age) / 3.0f)) * src[i]->width * r.width * (1.0f - 0.5f * tt)
            * (1.0f + 0.4f * (1.0f - tt) * (1.0f - tt)));
          pts.push_back(p);
        }

        float base = float(j & 7) * 0.08f + 0.03f;
        auto u = [&] (size_t k) { return ((float(k) * 0.3f / 35.0f + base) * 510.0f + 1.0f) / 1024.0f; };
        auto side = [&] (size_t k, size_t i) {
          VrVector3 T = pts[std::min(k + 1, n - 1)].P - pts[k > 0 ? k - 1 : 0].P;

          if (vrDot(T, T) < 1e-8f)
            T = pts[i + 1].P - pts[i].P;

          VrVector3 S = crossOf(pts[k].N, T);
          return vrDot(S, S) > 1e-12f ? unitOr(S, S) : (std::fabs(pts[k].N.y) < 0.9f ? VrVector3 { 0.0f, 1.0f, 0.0f } : VrVector3 { 1.0f, 0.0f, 0.0f });
        };

        for (size_t i = r.painted > 0 ? r.painted - 1 : 0; i + 1 < n; i++) {
          const Pt& a = pts[i];
          const Pt& c = pts[i + 1];

          if (!a.ok || !c.ok || a.piece != c.piece || a.width <= 0.0f || c.width <= 0.0f || vrLength(c.P - a.P) > 3.0f)
            continue;

          VrVector3 Sa = side(i, i), Sc = side(i + 1, i);
          VrVector3 Ap = a.P + Sa * (a.width * 0.5f), Am = a.P - Sa * (a.width * 0.5f);
          VrVector3 Bp = c.P + Sc * (c.width * 0.5f), Bm = c.P - Sc * (c.width * 0.5f);
          VrVector3 nrm = unitOr(a.N + c.N, a.N);
          float ua = u(i), uc = u(i + 1);
          VrBodyMapVertex t1[3], t2[3];
          t1[0].rest = Ap; t1[0].u = ua; t1[0].v = 0.892578f;
          t1[1].rest = Bp; t1[1].u = uc; t1[1].v = 0.892578f;
          t1[2].rest = Am; t1[2].u = ua; t1[2].v = 0.996094f;
          t2[0].rest = Am; t2[0].u = ua; t2[0].v = 0.996094f;
          t2[1].rest = Bp; t2[1].u = uc; t2[1].v = 0.892578f;
          t2[2].rest = Bm; t2[2].u = uc; t2[2].v = 0.996094f;

          for (VrBodyMapVertex* t : { t1, t2 }) {
            VrVector3 P[3] = { t[0].rest, t[1].rest, t[2].rest }, N[3] = { nrm, nrm, nrm }, face;

            if (restFace(P, N, face))
              vrBodyMapPaint(a.piece, t, face, 0, code, Threshold, 1.0f, 0);
          }
        }

        r.painted = uint32_t(n);
      }
    }

    // A painted wound's anchor: the first skin piece it is bound to, while that geometry is the same and attached
    uintptr_t paintedAnchor(const Wound& w) {
      if (w.binds.empty())
        return 0;

      const SkinMesh& m = *w.binds[0].mesh;

      if (!VrGameMemory::readable(m.geom, VrGame::GeometrySkinInstance + 4) || rd<uintptr_t>(m.geom, GeometryDataPtr) != m.data
       || rd<uintptr_t>(m.geom, VrGame::GeometrySkinInstance) != m.inst)
        return 0;

      return rd<uintptr_t>(m.geom, VrGame::ObjectParent);
    }

    // The painted wound's update (the runs' flow 0x104E3960 on the skin evaluated as in the bend, then 0x10515800)
    int32_t bendPainted(Wound& w) {
      for (Binding& b : w.binds) {
        if (!VrGameMemory::readable(b.mesh->geom, VrGame::GeometrySkinInstance + 4)
         || rd<uintptr_t>(b.mesh->geom, GeometryDataPtr) != b.mesh->data || rd<uintptr_t>(b.mesh->geom, VrGame::GeometrySkinInstance) != b.mesh->inst
         || !evalBinding(b))
          return 1;
      }

      w.fails = 0;
      ULONGLONG now = GetTickCount64();
      float dt = std::min(0.25f, float(now - w.tick) / 1000.0f);
      w.tick = now;
      w.clock += dt;

      for (Run& r : w.runs) {
        if (!r.started && w.clock >= r.start)
          birthRun(w, r);

        if (r.started)
          stepRun(w, r, dt);

        if (r.started && !r.alive && r.stop && !r.stopSaid) {
          r.stopSaid = true;

          if (logged(g_runLogs, 20))
            Logger::info(str::format("VR: Self gore: a run of the painted wound on our '", w.bone, "' stopped: ", r.stop, " (", r.trail.size(),
              " trail points, ", r.age, " s)"));
        }
      }

      paintRuns(w);
      return 2;
    }

    // placeWound 0x10519BA0 when the body map is on: the model's snapshot only (0x11A0EF28), its rim pinned, painted, its runs
    bool placePainted(Place& c, const Hit& R, const VrGameRotation& M, int32_t kind, uint32_t variant, uintptr_t model, float scale,
        const char* what) {
      uintptr_t shape = model ? vrFindGameObject(model, "WoundHole", 4) : 0;
      uintptr_t data  = shape ? rd<uintptr_t>(shape, GeometryDataPtr) : 0;
      uint32_t  count = data && VrGameMemory::readable(data, DataTriList + 4) ? rd<uint16_t>(data, DataVertexCount) : 0;
      uint32_t  triangles = count ? rd<uint16_t>(data, DataTriangles) : 0;
      uintptr_t verts = count ? rd<uintptr_t>(data, DataVertices) : 0;
      uintptr_t list  = triangles && rd<uint32_t>(data, DataTriListLength) == triangles * 3u ? rd<uintptr_t>(data, DataTriList) : 0;
      uintptr_t uvs   = count ? rd<uintptr_t>(data, DataTexture) : 0;

      if (!verts || !list || count <= LeastModelVertices || !VrGameMemory::readable(verts, count * 12u) || !VrGameMemory::readable(list, triangles * 6u)) {
        if (logged(g_woundMissLogs))
          Logger::warn(str::format("VR: Self gore: the ", KindNames[kind], " model could not be read for the body map"));
        return false;
      }

      uintptr_t bone = R.bone;
      VrGameRotation boneR = rd<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
      VrVector3      boneT = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation);
      Wound w;
      w.painted = true;
      w.node    = bone;
      w.fp      = c.fp;
      w.kind    = kind;
      w.variant = variant;
      w.scale   = scale;
      w.outerR  = scale * KindMouth[kind];
      w.local   = vrTranspose(boneR) * (R.at - boneT);
      w.localN  = vrTranspose(boneR) * unitOr(R.normal, VrVector3 { 0.0f, 0.0f, 1.0f });
      w.born    = w.tick = w.bentAt = GetTickCount64();
      w.count   = count;
      w.spare   = count - SpareCount;
      w.ring    = w.spare - RingCount;
      w.plate   = w.ring - PlateCount;
      const char* boneName = rd<const char*>(bone, VrGame::ObjectName);
      w.bone    = boneName ? boneName : "?";
      w.model   = str::format(KindNames[kind], variant, ".nif");
      w.snapV.resize(count);
      std::memcpy(w.snapV.data(), reinterpret_cast<const void*>(verts), count * 12u);
      w.snapTris.resize(triangles * 3u);
      std::memcpy(w.snapTris.data(), reinterpret_cast<const void*>(list), triangles * 6u);

      if (uvs && VrGameMemory::readable(uvs, count * 8u)) {
        w.snapUv.resize(size_t(count) * 2);
        std::memcpy(w.snapUv.data(), reinterpret_cast<const void*>(uvs), count * 8u);
      }

      // 05/12 night (perf-0512): the paint's steps timed (its PAINTED line)
      const auto lapFrom = std::chrono::steady_clock::now();
      collectNear(c.soup, R.at, scale * 2.6f);
      const auto lapNear = std::chrono::steady_clock::now();
      uint32_t atEdge = 0;

      if (!pinToSkin(c.soup, w, R.at, M, scale, w.snapV, atEdge)) {
        if (logged(g_woundMissLogs))
          Logger::warn(str::format("VR: Self gore: [wound] the stain could not be pinned to the skin (the skin under it did not bind) - not painted (",
            c.soup.closeBy.size(), " skin triangles round it)"));
        return false;
      }

      // 23/11: what the loaded model's data held as UVs (the proof for the filled rings)
      {
        static uint32_t s_uvLogs = 0;

        if (s_uvLogs < 4 && w.ring + 56 < w.snapV.size()) {
          s_uvLogs++;
          uint32_t k = w.ring + 56;
          Logger::info(str::format("VR: Self gore: the ", w.model, " model's own UVs as loaded: ", w.snapUv.empty() ? std::string("NONE (its data keeps no UVs)")
            : str::format("ring vertex ", k, " (", w.snapUv[size_t(k) * 2], ", ", w.snapUv[size_t(k) * 2 + 1], ")"), "; the NIF's (", 0.75f + 0.1046f * w.snapV[k].x, ", ",
            0.5f - 0.2101f * w.snapV[k].y, "): the ring painted with the NIF's"));
        }
      }

      const auto lapPin = std::chrono::steady_clock::now();
      uint32_t counts[3];
      paintStamp(c.soup, w, R.at, M, counts);
      const auto lapStamp = std::chrono::steady_clock::now();
      makeRuns(w);
      w.bound = true;
      const auto lapRuns = std::chrono::steady_clock::now();
      auto lapMs = [] (std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
        return int(std::chrono::duration<double, std::milli>(b - a).count() * 100.0 + 0.5) / 100.0;
      };
      const double paintMs = lapMs(lapFrom, lapRuns);

      if ((paintMs > 10.0 && vrBlockProbesOn()) || logged(g_placeLogs, 40))
        Logger::info(str::format("VR: Self gore: ", what, " (", w.model, ") PAINTED on our '", w.bone, "' (", c.fp ? "the first-person arm as drawn" : "the body drawn",
          "; MODWVR's body map): its rim pinned (", w.pins.size(), " vertices, ", atEdge, " at the skin's edge, ", w.binds.size(), " skin vertices bound), ",
          counts[0], " triangles claim the skin, ", counts[1], " of its stamp ", vrBodyMapStampId(kind, int32_t(variant)), ", ", counts[2], " of its hole; ",
          w.runs.size(), " runs; scale ", scale, "; ", vrBodyMapPieces(), " pieces carry blood; painted in ", paintMs, " ms (the near triangles ",
          lapMs(lapFrom, lapNear), " of ", c.soup.closeBy.size(), ", pinned ", lapMs(lapNear, lapPin), ", the stamp ", lapMs(lapPin, lapStamp),
          ", the runs ", lapMs(lapStamp, lapRuns), "; ", c.soup.meshes.size(), " meshes)"));

      // 23/11: an NPC's (d3d9.vrNpcBodyMap) kept in its own list
      if (g_paintInto) {
        g_paintInto->push_back(std::move(w));
        return true;
      }

      g_ours.push_back(std::move(w));

      while (g_ours.size() > MostWoundsOnUs) {
        dropOurs(g_ours.front());
        g_ours.erase(g_ours.begin());
      }

      return true;
    }

    void bleedWound(Wound& w, const VrVector3& shift, ULONGLONG now);   // 23/11: below, with the spray

    // The wounds of one side (the first person's, or the body's) bent at most 5 times a second; dropped when their bone is gone
    void tendOurs(bool fp, uintptr_t root) {
      ULONGLONG now = GetTickCount64();

      for (size_t i = 0; i < g_ours.size();) {
        Wound& w = g_ours[i];

        if (w.fp != fp) {
          i++;
          continue;
        }

        uintptr_t parent = w.painted ? paintedAnchor(w) : w.clone ? rd<uintptr_t>(w.clone, VrGame::ObjectParent) : 0;
        bool under = false;

        for (uintptr_t at = parent, depth = 0; at && depth < 64; at = rd<uintptr_t>(at, VrGame::ObjectParent), depth++) {
          if (at == root) {
            under = true;
            break;
          }
        }

        if (!parent || !root || !under) {
          dropOurs(w);
          g_ours.erase(g_ours.begin() + i);
          continue;
        }

        i++;

        // 23/11: its bleeding (each frame, in the world)
        bleedWound(w, w.fp ? g_fpShift : VrVector3 { 0.0f, 0.0f, 0.0f }, now);

        if (!w.bound || double(now - w.bentAt) < 1000.0 / BloodUpdateHz)
          continue;

        w.bentAt = now;
        int32_t result = w.painted ? bendPainted(w) : bend(w, false);

        if (result == 1)
          bendFailed(w);
      }
    }

    // MODWVR's addOrMerge (0x10534730): a hole where one of ours already is (not a cut, within 1.1 its mouth) is a new one with the
    // torn model (exit, or the energy kind) and a size of min(4.68, max(the old's x 1.15, its own)); the old one stays
    void mergeKind(const VrVector3& at, bool fp, int32_t& kind, float& scale) {
      const Wound* best = nullptr;

      for (const Wound& w : g_ours) {
        if (w.fp != fp || w.kind == KindSlash || (!w.painted && (!w.clone || rd<uintptr_t>(w.clone, VrGame::ObjectParent) != w.node))
         || !VrGameMemory::readable(w.node + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize))
          continue;

        VrVector3 where = rd<VrVector3>(w.node, VrGame::ObjectWorldTranslation) + rd<VrGameRotation>(w.node, VrGame::ObjectWorldRotation) * w.local;

        if (vrLength(where - at) <= 1.1f * w.outerR && (!best || w.scale > best->scale))
          best = &w;
      }

      if (!best)
        return;

      scale = std::min(WoundScaleSetting * 2.6f, std::max(best->scale * 1.15f, scale));
      kind  = (kind >= KindLaser && kind <= KindFire) ? kind : KindExit;
    }

    // placeWound 0x10519BA0 in its mesh mode: the copy on the bone of the skin met, own data, pressed on, its rim pinned, its runs
    bool placeWound(Place& c, const Hit& R, const VrVector3& way, int32_t kind, bool cut, float scale, const char* what) {
      uintptr_t bone = R.bone;

      if (!bone || !VrGameMemory::readable(bone + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize))
        return false;

      VrGameRotation boneR = rd<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
      VrVector3      boneT = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation);
      float          bs    = rd<float>(bone, VrGame::ObjectWorldScale);

      if (!(bs >= HiddenScale))
        return false;

      // the frame: z the skin's normal, y up the skin turned by a random angle (a cut's along the blade)
      VrVector3 n  = unitOr(R.normal, way * -1.0f);
      VrVector3 up = VrVector3 { 0.0f, 0.0f, 1.0f } - n * n.z;

      if (vrDot(up, up) < 0.04f)
        up = (way - n * vrDot(way, n)) * -1.0f;

      up = unitOr(up, std::fabs(n.x) < 0.9f ? crossOf(n, VrVector3 { 1.0f, 0.0f, 0.0f }) : crossOf(n, VrVector3 { 0.0f, 1.0f, 0.0f }));
      VrGameRotation M;

      if (cut) {
        VrVector3 along = unitOr(way - n * vrDot(way, n), up);
        VrVector3 t = unitOr(crossOf(n, along), up);
        M = columns(unitOr(crossOf(t, n), crossOf(up, n)), t, n);
      } else {
        float theta = float(nextRandom() % 36000u) / 36000.0f * 6.2831853f;
        VrVector3 t = unitOr(up * std::cos(theta) + crossOf(n, up) * std::sin(theta), up);
        M = columns(unitOr(crossOf(t, n), crossOf(up, n)), t, n);
      }

      uint32_t variant = pickVariant(uint32_t(kind), KindVariants[kind]);
      uintptr_t model = g_kindModels[kind][variant] ? g_kindModels[kind][variant] : g_kindModels[kind == KindExit ? KindExit : KindEntry][0];

      // 23/11: MODWVR's default, the body map (its mesh mode only with d3d9.vrSelfGoreMesh)
      if (!g_meshMode)
        return placePainted(c, R, M, kind, variant, model, scale, what);
      uintptr_t clone = model ? cloneOf(model) : 0;
      uintptr_t shape = clone ? vrFindGameObject(clone, "WoundHole", 4) : 0;
      uintptr_t modelShape = model ? vrFindGameObject(model, "WoundHole", 4) : 0;
      uintptr_t modelData  = modelShape ? rd<uintptr_t>(modelShape, GeometryDataPtr) : 0;
      uintptr_t data = shape ? ownData(shape) : 0;

      if (!data || !modelData) {
        if (clone)
          letGo(clone);

        if (logged(g_woundMissLogs))
          Logger::warn(str::format("VR: Self gore: the ", KindNames[kind], " model could not be copied (its own geometry data)"));
        return false;
      }

      Wound w;
      w.clone = clone;
      w.shape = shape;
      w.data  = data;
      w.node  = bone;
      w.fp    = c.fp;
      w.kind  = kind;
      w.scale = scale;
      w.outerR = scale * KindMouth[kind];
      w.local = vrTranspose(boneR) * (R.at - boneT);
      w.localN = vrTranspose(boneR) * unitOr(R.normal, VrVector3 { 0.0f, 0.0f, 1.0f });
      w.born  = w.tick = GetTickCount64();
      w.count = rd<uint16_t>(data, DataVertexCount);
      const char* boneName = rd<const char*>(bone, VrGame::ObjectName);
      w.bone  = boneName ? boneName : "?";
      w.model = str::format(KindNames[kind], variant, ".nif");

      if (w.count > LeastModelVertices) {
        w.spare = w.count - SpareCount;
        w.ring  = w.spare - RingCount;
        w.plate = w.ring - PlateCount;
      } else {
        w.spare = w.ring = w.plate = w.count;
      }

      // the model's untouched vertices (MODWVR's snapshot cache 0x11A0EF28)
      std::vector<VrVector3> snap(w.count);
      std::memcpy(snap.data(), reinterpret_cast<const void*>(rd<uintptr_t>(data, DataVertices)), w.count * 12u);

      // on the bone (local = bone R^T M, at the skin's point, scale / bone scale), not culled, flag 0x200000
      wr<VrGameRotation>(clone, VrGame::ObjectLocalRotation, vrTranspose(boneR) * M);
      wr<VrVector3>(clone, VrGame::ObjectLocalTranslation, vrTranspose(boneR) * (R.at - boneT) * (1.0f / bs));
      wr<float>(clone, VrGame::ObjectLocalScale, scale / bs);
      wr<uint32_t>(clone, VrGame::ObjectFlags, (rd<uint32_t>(clone, VrGame::ObjectFlags) & ~VrGame::ObjectFlagAppCulled) | 0x200000u);

      collectNear(c.soup, R.at, scale * 2.6f);
      uint32_t missed = 0;
      uint32_t pressed = pressOn(c.soup, w, R.at, M, scale, missed);
      uintptr_t verts = rd<uintptr_t>(data, DataVertices);
      reinterpret_cast<void (__thiscall*)(void*, uint32_t, const void*)>(0x00A7EE30)(reinterpret_cast<void*>(data + DataBoundCenter), w.count,
        reinterpret_cast<const void*>(verts));

      // attached as the game's arrow (out of the shadow scene node, attached, updated, into it: lit), the body's; the first person's
      // is not in the world's scene
      if (!c.fp)
        sceneLights(clone, false);

      vmethod<AttachFn>(bone, VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(bone), reinterpret_cast<void*>(clone), 1);

      if (rd<uintptr_t>(clone, VrGame::ObjectParent) != bone) {
        letGo(clone);
        return false;
      }

      uint8_t update[24] = { };
      reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(clone, nullptr, update);

      if (!c.fp)
        sceneLights(clone, true);

      uint32_t atEdge = 0;
      bool pinned = w.spare > w.plate && pinToSkin(c.soup, w, R.at, M, scale, snap, atEdge);

      if (pinned) {
        makeRuns(w);
        w.bound = bend(w, true) == 2;
      } else if (logged(g_woundMissLogs)) {
        Logger::warn(str::format("VR: Self gore: [wound] the stain could not be pinned to the skin (the skin under it did not bind) - it stays as pressed on (",
          c.soup.closeBy.size(), " skin triangles round it)"));
      }

      if (logged(g_placeLogs, 40))
        Logger::info(str::format("VR: Self gore: ", what, " (", w.model, ") on our '", w.bone, "' (", c.fp ? "the first-person arm as drawn" : "the body drawn",
          "): pressed on ", pressed, " of ", w.spare, " vertices (", missed, " past the skin's edge folded in), its rim ", pinned
          ? str::format("pinned (", w.pins.size(), " vertices, ", atEdge, " held at the skin's edge, ", w.binds.size(), " skin vertices bound, ",
              w.runs.size(), " runs)") : std::string("NOT pinned"), ", scale ", scale, ", ", c.soup.closeBy.size(), " skin triangles round it",
          R.projected ? ", the skin's nearest point" : ", the skin met by the line"));

      g_ours.push_back(std::move(w));

      while (g_ours.size() > MostWoundsOnUs) {
        dropOurs(g_ours.front());
        g_ours.erase(g_ours.begin());
      }

      return true;
    }

    // ---- 23/11: MODWVR's blood spray (C:\src\fnv-re\modwvr-gore-port.md section 11): the hit's puff (0x10424A40), each wound's
    // stream (gush, arterial jet, 72 parcels a second: 0x1040A0B0 / 0x10428600) and its drips (0x104125A0), the drops' flight
    // (0x104141E0: gravity 686.602 u/s2, Schiller-Naumann drag), the stream's parcels landing on our body predicted at emission
    // (0x1040D620), the landings' stains (0x104181E0 / 0x10423E90 / 0x10419970) as its stain models' quads; drawn by vr_body_map

    constexpr float    SprayUnits  = 69.99f;
    constexpr float    SprayGee    = 686.602f;
    constexpr float    SprayScale  = 1.0f;         // fSprayScale
    constexpr uint32_t MostDrops   = 10000;

    struct Drop {
      VrVector3 pos = { 0.0f, 0.0f, 0.0f }, vel = { 0.0f, 0.0f, 0.0f }, perp = { 1.0f, 0.0f, 0.0f };
      float     diam = 1.0f, vol = 0.0f, delay = 0.0f, age = 0.0f, drawScale = 4.0f;
      uint8_t   kind = 0;          // 0 a puff's, 1 a drip, 2 a stream's parcel
      bool      alive = true, primary = true, used = false;
      uint32_t  stream = 0, seq = 0;
      float     segLen = 0.0f, jetDiam = 0.0f, breakAge = 0.0f, lat = 0.0f, end = -1.0f;
    };

    // The surfaces round the blood (MODWVR's scene of the triangles round a hit, 0x10408CA0, 20 u grid): ours the floor under
    // it, by the game's ray straight down on a 9 x 9 grid 14 units apart (no walls)
    struct FloorScene {
      bool ok = false;
      VrVector3 centre = { 0.0f, 0.0f, 0.0f };
      float z[9][9] = { };
      bool  has[9][9] = { };
      float minZ = 1e30f;
    };

    // 24/11: the gore step's cost (the 'body' part of the frame): the game's rays this frame, the stains waiting for rays
    uint32_t g_raysThisFrame = 0;
    double   g_costFlyMs = 0.0, g_costDrawMs = 0.0;   // 24/11: the flight and the drawing list, summed over the cost line's 5 s
    struct PendingStain { VrVector3 pos, normal, vel; float diam; };
    std::vector<PendingStain> g_pendingStains;

    std::vector<Drop> g_drops;
    FloorScene        g_floor;
    uint32_t          g_streamIds = 0, g_sprayLogs = 0, g_stainLogs = 0;
    uint64_t          g_sprayFrame = 0;
    ULONGLONG         g_sprayTick = 0;
    std::vector<MeshPtr> g_bodySoup;
    uint64_t          g_bodySoupFrame = 0;
    uint32_t          g_bodyTests = 0;
    bool              g_predictOnBody = true;   // 23/11: our streams against our body; an NPC's not predicted

    float gauss() {
      float u1 = std::max(1e-7f, rand01()), u2 = rand01();
      return std::sqrt(-2.0f * std::log(u1)) * std::cos(6.2831853f * u2);
    }

    void basisOf(const VrVector3& d, VrVector3& e1, VrVector3& e2) {
      e1 = unitOr(crossOf(d, std::fabs(d.z) < 0.9f ? VrVector3 { 0.0f, 0.0f, 1.0f } : VrVector3 { 1.0f, 0.0f, 0.0f }), VrVector3 { 1.0f, 0.0f, 0.0f });
      e2 = unitOr(crossOf(d, e1), VrVector3 { 0.0f, 1.0f, 0.0f });
    }

    // 0x1040EDA0 (the cone; its sampling INFERIDO): a half angle of a (or b with probability pWide), at most max degrees
    VrVector3 cone(const VrVector3& d, float a, float pWide, float b, float most) {
      float half = (rand01() < pWide ? b : a) * 0.0174533f;
      float ang = std::min(most * 0.0174533f, half * std::sqrt(rand01())), az = 6.2831853f * rand01();
      VrVector3 e1, e2;
      basisOf(d, e1, e2);
      return unitOr(d * std::cos(ang) + (e1 * std::cos(az) + e2 * std::sin(az)) * std::sin(ang), d);
    }

    bool floorBuild(const VrVector3& at, float reuse) {
      if (g_floor.ok && std::hypot(at.x - g_floor.centre.x, at.y - g_floor.centre.y) <= reuse && std::fabs(at.z - g_floor.centre.z) < 120.0f)
        return true;

      g_floor = FloorScene();
      g_floor.centre = at;
      uint32_t found = 0;

      for (int i = 0; i < 9; i++) {
        for (int j = 0; j < 9; j++) {
          VrVector3 from = { at.x + (i - 4) * 14.0f, at.y + (j - 4) * 14.0f, at.z + 70.0f }, to = from - VrVector3 { 0.0f, 0.0f, 350.0f };
          float fraction = 1.0f;

          g_raysThisFrame++;

          if (vrClimbWorldBetween(from, to, &fraction) && fraction < 1.0f) {
            g_floor.z[i][j] = from.z - 350.0f * fraction;
            g_floor.has[i][j] = true;
            found++;
          }
        }
      }

      g_floor.ok = found > 0;
      g_floor.minZ = 1e30f;

      for (int i = 0; i < 9; i++) {
        for (int j = 0; j < 9; j++) {
          if (g_floor.has[i][j])
            g_floor.minZ = std::min(g_floor.minZ, g_floor.z[i][j]);
        }
      }
      return g_floor.ok;
    }

    // The floor under a point and its normal (the grid cell's triangle), false off the grid
    bool floorAt(const VrVector3& p, float& z, VrVector3& normal) {
      if (!g_floor.ok)
        return false;

      float fx = (p.x - g_floor.centre.x) / 14.0f + 4.0f, fy = (p.y - g_floor.centre.y) / 14.0f + 4.0f;
      int i = int(std::floor(fx)), j = int(std::floor(fy));

      if (i < 0 || j < 0 || i >= 8 || j >= 8 || !g_floor.has[i][j] || !g_floor.has[i + 1][j] || !g_floor.has[i][j + 1] || !g_floor.has[i + 1][j + 1])
        return false;

      float u = fx - i, v = fy - j;
      VrVector3 a, b, c;
      auto P = [&] (int x, int y) { return VrVector3 { g_floor.centre.x + (x - 4) * 14.0f, g_floor.centre.y + (y - 4) * 14.0f, g_floor.z[x][y] }; };

      if (u + v <= 1.0f) { a = P(i, j); b = P(i + 1, j); c = P(i, j + 1); z = a.z + (b.z - a.z) * u + (c.z - a.z) * v; }
      else { a = P(i + 1, j + 1); b = P(i, j + 1); c = P(i + 1, j); z = a.z + (b.z - a.z) * (1.0f - u) + (c.z - a.z) * (1.0f - v); }

      normal = unitOr(crossOf(b - a, c - a), VrVector3 { 0.0f, 0.0f, 1.0f });

      if (normal.z < 0.0f)
        normal = normal * -1.0f;

      return true;
    }

    std::vector<Drop>* g_dropSink = nullptr;   // during the flight: new drops kept aside (g_drops is being walked)

    // 24/11: 'Gotas de sangue': the live drops' and the stains queue's caps
    size_t dropCap() {
      static const size_t Caps[4] = { MostDrops, 1500, 500, 0 };
      return Caps[std::min(vrOptionsBloodDrops(), 3u)];
    }

    size_t stainQueueCap() {
      static const size_t Caps[4] = { 4096, 1500, 500, 0 };
      return Caps[std::min(vrOptionsBloodDrops(), 3u)];
    }

    void pushDrop(const Drop& d) {
      if (!dropCap())
        return;

      std::vector<Drop>& to = g_dropSink ? *g_dropSink : g_drops;

      if (g_drops.size() + (g_dropSink ? g_dropSink->size() : 0) < MostDrops)
        to.push_back(d);
    }

    // Emit 0x10412CD0: n drops, log-normal diameters (mm), small ones faster, in a cone
    void emitDrops(const VrVector3& p, const VrVector3& d, int32_t n, float med, float sig, float dmin, float dmax, float vBase, float vMax,
        float a, float pWide, float b, float most, float delayMax) {
      for (int32_t i = 0; i < n && g_drops.size() < MostDrops; i++) {
        Drop g;
        g.diam = std::clamp(med * std::exp(sig * gauss()), dmin, dmax);
        float v = std::pow(0.4f / g.diam, 0.7f) * vBase * (0.7f + 0.6f * rand01());
        v = v < 0.3f ? 0.3f : std::min(v, vMax);
        g.vel = cone(d, a, pWide, b, most) * (v * SprayUnits);
        g.pos = p + VrVector3 { gauss(), gauss(), gauss() } * 0.25f;
        g.delay = rand01() * delayMax;
        g.vol = 0.5235988f * g.diam * g.diam * g.diam * 1e-3f;
        g.drawScale = 4.0f;
        pushDrop(g);
      }
    }

    // The hit's puff 0x10424A40 (exit: forward from 1 unit on; entry: backwards, slower and fewer)
    void sprayPuff(const VrVector3& pos, const VrVector3& dir, float force, bool exit) {
      if (!finiteVec(pos) || !finiteVec(dir))
        return;

      floorBuild(pos, 55.99f);
      float s = std::clamp(force / std::max(0.1f, WoundScaleSetting), 0.6f, 2.0f);
      VrVector3 nd = unitOr(dir, VrVector3 { 0.0f, 0.0f, -1.0f });

      if (exit) {
        VrVector3 p = pos + nd;
        emitDrops(p, nd, int32_t(s * 200.0f), 0.5f, 0.55f, 0.15f, 2.5f, 10.0f, 18.0f, 28.0f, 0.35f, 55.0f, 85.0f, 0.004f);
        emitDrops(p, nd, int32_t(s * 40.0f), 1.6f, 0.3f, 0.8f, 3.0f, 10.0f, 18.0f, 30.0f, 0.25f, 55.0f, 85.0f, 0.02f);
      } else {
        VrVector3 p = pos - nd, d = nd * -1.0f;
        emitDrops(p, d, int32_t(s * 60.0f), 0.4f, 0.55f, 0.15f, 1.5f, 5.0f, 10.0f, 32.0f, 0.35f, 60.0f, 85.0f, 0.006f);
        emitDrops(p, d, int32_t(s * 40.0f), 1.2f, 0.3f, 0.6f, 2.2f, 4.0f, 8.0f, 32.0f, 0.25f, 55.0f, 85.0f, 0.02f);
      }

      if (logged(g_sprayLogs, 20))
        Logger::info(str::format("VR: Blood spray: the hit's ", exit ? "exit" : "entry", " puff (MODWVR's 0x10424A40): force ", s, ", ", g_drops.size(),
          " drops in the air; the floor under it ", g_floor.ok ? "found" : "NOT found (no landings but the down ray)"));
    }

    // 0x1040D620: a parcel's ballistic path (no drag) at 0, .025, .08, .18, .35, .6, .85 s against our body; the time it meets it
    float bodyPathEnd(const VrVector3& p, const VrVector3& v) {
      static const float Ts[7] = { 0.0f, 0.025f, 0.08f, 0.18f, 0.35f, 0.6f, 0.85f };
      auto at = [&] (float t) { return p + v * t - VrVector3 { 0.0f, 0.0f, 0.5f * SprayGee * t * t }; };

      for (int k = 0; k + 1 < 7; k++) {
        VrVector3 a = at(Ts[k]), b = at(Ts[k + 1]), d = b - a;
        float len = vrLength(d);

        if (len < 1e-4f)
          continue;

        VrVector3 dir = d * (1.0f / len), lo = { std::min(a.x, b.x) - 1.0f, std::min(a.y, b.y) - 1.0f, std::min(a.z, b.z) - 1.0f };
        VrVector3 hi = { std::max(a.x, b.x) + 1.0f, std::max(a.y, b.y) + 1.0f, std::max(a.z, b.z) + 1.0f };
        float best = 1e30f;

        for (const MeshPtr& mp : g_bodySoup) {
          const SkinMesh& m = *mp;

          for (uint32_t t = 0; t < m.tri.size() / 3; t++) {
            if (!shownTri(m, t))
              continue;

            const VrVector3& c0 = m.P[m.tri[t * 3]];
            const VrVector3& c1 = m.P[m.tri[t * 3 + 1]];
            const VrVector3& c2 = m.P[m.tri[t * 3 + 2]];

            if (std::max({ c0.x, c1.x, c2.x }) < lo.x || std::min({ c0.x, c1.x, c2.x }) > hi.x || std::max({ c0.y, c1.y, c2.y }) < lo.y
             || std::min({ c0.y, c1.y, c2.y }) > hi.y || std::max({ c0.z, c1.z, c2.z }) < lo.z || std::min({ c0.z, c1.z, c2.z }) > hi.z)
              continue;

            float tt = 0.0f;

            if (rayTriangle(a, dir, c0, c1, c2, tt) && tt >= 0.0f && tt <= len && tt < best && vrLength(a + dir * tt - p) > 3.0f)
              best = tt;
          }
        }

        if (best < 1e29f)
          return Ts[k] + (Ts[k + 1] - Ts[k]) * (best / len);
      }

      return -1.0f;
    }

    // Stream 0x10428600: 72 parcels a second, the jet's diameter from Q = A v, a slow wobble, one parcel a drop
    void sprayStream(StreamState& st, const VrVector3& P, const VrVector3& V, float Q, float dt, const VrVector3& woundVel) {
      if (!st.id)
        st.id = ++g_streamIds;

      st.acc += dt * 72.0f;
      int32_t parcels = int32_t(st.acc);
      st.acc -= float(parcels);
      float v = vrLength(V);

      if (v < 1e-4f || parcels <= 0)
        return;

      float diam = std::clamp(2.0f * std::sqrt(Q * 1e-6f / (3.1415927f * std::max(0.3f, v / SprayUnits))) * 1000.0f, 0.8f, 14.0f);
      float segLen = std::max(0.2f, v / 72.0f);

      if (!st.init) {
        for (float& ph : st.ph)
          ph = rand01() * 6.2831853f;

        st.init = true;
      }

      float T0 = st.age;
      st.age += dt;
      VrVector3 e1, e2, vh = V * (1.0f / v);
      basisOf(vh, e1, e2);
      bool predict = g_predictOnBody && (g_sprayFrame % 3) == 0 && g_bodyTests < 2;
      float cachedEnd = -1.0f;

      if (predict) {
        g_bodyTests++;
        cachedEnd = bodyPathEnd(P, V);
        st.end = cachedEnd;
        st.endFrame = g_sprayFrame;
      } else if (g_predictOnBody && g_sprayFrame - st.endFrame <= 6) {
        cachedEnd = st.end;
      }

      for (int32_t j = 0; j < parcels; j++) {
        float tj = std::max(0.0f, dt - (float(parcels - 1 - j) + st.acc) / 72.0f);
        float T = T0 + tj;
        float a1 = (std::sin(10.053f * T + st.ph[0]) + 0.45f * std::sin(20.735f * T + st.ph[1])) * 0.12217f;
        float a2 = (std::sin(7.540f * T + st.ph[2]) + 0.45f * std::sin(16.965f * T + st.ph[3])) * 0.12217f;
        VrVector3 d = unitOr(vh + e1 * a1 + e2 * a2, vh);
        d = unitOr(d + e1 * (gauss() * 0.04363f) + e2 * (gauss() * 0.04363f), d);
        Drop g;
        g.kind = 2;
        g.pos = P + woundVel * tj;
        g.vel = d * (v * (0.93f + 0.14f * rand01()));
        g.vol = Q / 72.0f;
        g.diam = diam;
        g.jetDiam = diam;
        g.segLen = segLen;
        g.stream = st.id;
        g.seq = ++st.count;
        g.drawScale = 1.0f;
        g.breakAge = 0.2f + 0.35f * rand01();
        VrVector3 q1, q2;
        basisOf(unitOr(g.vel, vh), q1, q2);
        float az = 6.2831853f * rand01();
        g.perp = q1 * std::cos(az) + q2 * std::sin(az);
        g.lat = vrLength(g.vel) * (0.05f + 0.06f * rand01());
        g.end = cachedEnd;
        pushDrop(g);
      }
    }

    // 0x10409910: the arterial chance by the bone
    float boneArtery(const std::string& bone) {
      auto has = [&] (const char* s) { return bone.find(s) != std::string::npos; };

      if (has("Neck")) return 0.6f;
      if (has("Head")) return 0.5f;
      if (has("Thigh") || has("Spine")) return 0.45f;
      if (has("Clavicle")) return 0.4f;
      if (has("UpperArm") || has("Pelvis")) return 0.35f;
      return 0.2f;
    }

    // 0x1040CE60: the slow flow by the wound's age: full to 10 s, 0.15 at 13 s, none at 30 s
    float bleedDecay(float age) {
      if (age < 10.0f) return 1.0f;
      if (age < 13.0f) return 1.0f - 0.85f * (age - 10.0f) / 3.0f;
      return age < 30.0f ? 0.15f * (30.0f - age) / 17.0f : 0.0f;
    }

    // 0x1040A0B0 for one wound: its place and way now (world), its gush (< 1.1 s), its arterial jet (< 10 s), its drips (< 30 s)
    void bleedWound(Wound& w, const VrVector3& shift, ULONGLONG now) {
      if (!w.bleeds || !VrGameMemory::readable(w.node + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize))
        return;

      float age = float(now - w.born) / 1000.0f;

      if (age > 30.0f)
        return;

      VrGameRotation r = rd<VrGameRotation>(w.node, VrGame::ObjectWorldRotation);
      VrVector3 P = rd<VrVector3>(w.node, VrGame::ObjectWorldTranslation) + r * w.local + shift;
      VrVector3 n = unitOr(r * w.localN, VrVector3 { 0.0f, 0.0f, 1.0f });

      if (!w.bleedTick) {
        w.bleedTick = now;
        w.bleedAt = P;
        return;
      }

      float dt = std::min(0.25f, float(now - w.bleedTick) / 1000.0f);

      if (dt <= 0.0f)
        return;

      w.bleedTick = now;
      VrVector3 wv = (P - w.bleedAt) * (1.0f / dt);
      w.bleedVel = vrLength(wv) < 1749.75f ? wv * 0.5f + w.bleedVel * 0.5f : w.bleedVel;
      VrVector3 from = w.bleedAt;
      w.bleedAt = P;
      float s = std::clamp(w.scale / std::max(0.1f, WoundScaleSetting), 0.6f, 2.0f);

      if (!w.arteryDecided) {
        w.arteryDecided = true;
        w.artery = boneArtery(w.bone) > rand01();
        w.jetDir = cone(VrVector3 { n.x, n.y, n.z + (-0.1f + 0.35f * rand01()) }, 14.0f, 0.0f, 14.0f, 30.0f);
        w.phase = rand01();
      }

      bool young = age < 1.1f || (w.artery && age < 10.0f);
      uint32_t steps = young ? std::max(1u, uint32_t(std::ceil(dt * 60.0f))) : 1u;
      float sub = dt / float(steps);
      floorBuild(P, 167.98f);

      for (uint32_t k = 0; k < steps; k++) {
        float ak = age - dt + sub * float(k + 1);
        VrVector3 Pk = from + (P - from) * (float(k + 1) / float(steps));

        if (ak < 1.1f) {
          float Q = 3.5f * s * std::exp(-ak / 0.45f);
          VrVector3 dir = unitOr(VrVector3 { n.x, n.y, n.z - 0.15f }, n);
          float spd = ((1.0f - ak / 1.1f) * 1.4f + 0.4f) * 0.5f;
          sprayStream(w.gush, Pk + n * 0.3f, dir * (spd * SprayUnits) + w.bleedVel, Q, sub, w.bleedVel);
        }

        if (w.artery && ak < 10.0f) {
          float I = ak < 5.0f ? 1.0f : (10.0f - ak) / 5.0f;
          w.phase += sub * 1.25f;
          float sn = std::max(0.0f, std::sin(6.2831853f * w.phase));
          float pulse = 0.25f + 1.6f * sn * sn;
          float spd = std::sqrt(I) * (1.3f + 1.9f * pulse / 1.85f) * 0.5f;
          float Q = 8.46154f * s * I * pulse;
          sprayStream(w.jet, Pk + n * 0.3f, w.jetDir * (spd * SprayUnits) + w.bleedVel, Q, sub, w.bleedVel);
        }
      }

      // the slow flow: drips where the wound does not face up (0x104125A0; the actor's shared rate 0x1040FDC0 left out)
      float q = s * 0.8f * bleedDecay(age);

      if (n.z < 0.35f && q > 0.0f) {
        float perSecond = std::min(14.0f, q / 0.05f);
        w.dripAcc += perSecond * dt;

        while (w.dripAcc >= 1.0f && g_drops.size() < MostDrops) {
          w.dripAcc -= 1.0f;
          Drop g;
          g.kind = 1;
          g.vol = q / perSecond;
          g.diam = std::cbrt(g.vol * 1000.0f / 0.5235988f);
          g.vel = n * ((0.02f + 0.13f * rand01()) * SprayUnits) + VrVector3 { gauss() * 0.03f * SprayUnits, gauss() * 0.03f * SprayUnits, 0.0f } + w.bleedVel;
          g.pos = P + n * 0.3f + VrVector3 { gauss(), gauss(), gauss() } * 0.15f;
          g.drawScale = 1.4f;
          pushDrop(g);
        }
      }
    }

    // The stain's shape 0x10423E90 and PlaceStain 0x10419970 (its stain model's quad, 0x104207E0)
    void placeStain(const VrVector3& pos, const VrVector3& normal, const VrVector3& vel, float diamMm) {
      static const float Angles[7] = { 84.0f, 66.0f, 52.0f, 41.0f, 31.0f, 22.0f, 13.0f };
      static const float Width[7][16] = {   // LARG 0x10AC8550
        { 3.752f, 2.89f, 2.066f, 2.709f, 2.202f, 3.669f, 1.953f, 2.312f, 2.221f, 1.902f, 1.331f, 1.323f, 1.329f, 1.322f, 1.323f, 1.322f },
        { 1.813f, 1.809f, 2.408f, 2.905f, 2.445f, 2.208f, 1.833f, 2.211f, 1.93f, 2.192f, 1.424f, 1.407f, 1.445f, 1.45f, 1.421f, 1.434f },
        { 3.128f, 2.581f, 2.92f, 2.586f, 2.632f, 3.0f, 2.877f, 2.976f, 2.672f, 2.886f, 1.94f, 2.27f, 1.859f, 2.084f, 1.936f, 2.412f },
        { 5.119f, 3.892f, 4.216f, 4.336f, 4.452f, 4.513f, 3.997f, 3.681f, 3.356f, 3.547f, 3.278f, 3.093f, 3.064f, 3.217f, 2.803f, 3.19f },
        { 4.811f, 5.347f, 4.379f, 4.294f, 4.207f, 5.673f, 5.862f, 4.755f, 5.273f, 4.118f, 5.136f, 3.626f, 3.276f, 4.167f, 5.148f, 3.407f },
        { 4.52f, 6.511f, 5.795f, 5.757f, 5.118f, 5.614f, 5.082f, 5.738f, 6.03f, 5.197f, 5.656f, 5.2f, 6.461f, 5.727f, 5.644f, 6.222f },
        { 8.038f, 7.433f, 6.94f, 10.32f, 6.858f, 6.694f, 8.032f, 8.171f, 6.479f, 8.152f, 6.413f, 9.65f, 7.158f, 7.69f, 7.12f, 7.103f },
      };
      VrVector3 v = vel * (1.0f / SprayUnits);
      float speed = vrLength(v);
      float vn = std::max(0.05f, -vrDot(normal, v));
      float d = diamMm * 0.001f;
      float We = 1060.0f * d * vn * vn / 0.055f, Re = 1060.0f * d * vn / 0.004f;
      bool splash = std::pow(Re, 0.25f) * std::sqrt(We) > 200.0f && diamMm > 2.0f;
      float a = speed > 1e-4f ? std::asin(std::clamp(vn / speed, 0.0f, 1.0f)) * 57.29578f : 90.0f;
      int32_t cls = 0;

      for (int32_t k = 1; k < 7; k++) {
        if (std::fabs(Angles[k] - a) < std::fabs(Angles[cls] - a))
          cls = k;
      }

      int32_t var = splash ? int32_t(rand01() * 9.999f) : 10 + int32_t(rand01() * 5.999f);
      float esc = std::clamp(SprayScale, 0.25f, 4.0f);
      float tam = std::clamp(4.5f * std::pow(diamMm, 0.55f) * esc, 2.5f * esc, 16.0f * esc);

      if (tam <= 0.0f || tam > 40.0f)
        return;

      float w = tam * 0.001f * SprayUnits * Width[cls][var] * 0.5f;
      VrVector3 vt = v - normal * vrDot(v, normal);
      float vtl = vrLength(vt);
      float stretch = std::min(6.0f, (1.0f + 0.7f * std::clamp(vtl - 0.5f, 0.0f, 1.0f))
        * std::clamp(std::sin(Angles[0] * 0.0174533f) / std::sin(std::max(2.0f, a) * 0.0174533f), 1.0f, 4.0f));
      VrVector3 along = vtl > 1e-4f ? vt * (1.0f / vtl) : unitOr(crossOf(normal, VrVector3 { 1.0f, 0.0f, 0.0f }), VrVector3 { 0.0f, 1.0f, 0.0f });
      VrVector3 across = unitOr(crossOf(normal, along), VrVector3 { 1.0f, 0.0f, 0.0f });
      // 23/11 (MODWVR's PlaceStain 0x10419970 with its stain models: the 4 corners on a surface (0x10428F50), shrunk once by 0.55, else
      // none): our floor grid's straight triangles can be air past an edge or a body (the user: blood floating off a dead NPC)
      {
        static uint64_t s_frame = ~0ull;
        static uint32_t s_rays = 0, s_refused = 0, s_shrunk = 0;

        if (s_frame != g_sprayFrame) {
          s_frame = g_sprayFrame;
          s_rays = 0;
        }

        bool ok = false;

        // 24/11 (slow frames): at most 24 corner rays a frame; a stain past them waits for the next frames (none lost)
        if (s_rays + 8 > 24) {
          if (g_pendingStains.size() < stainQueueCap())
            g_pendingStains.push_back({ pos, normal, vel, diamMm });

          return;
        }

        for (int k = 0; k < 2 && !ok; k++) {

          ok = true;
          float ex = std::max(0.5f, w * 0.7f), ey = std::max(0.5f, w * stretch * 0.7f);

          for (int c = 0; c < 4 && ok; c++) {
            VrVector3 at = pos + across * ((c & 1) ? ex : -ex) + along * ((c & 2) ? ey : -ey);
            float fraction = 1.0f;
            s_rays++;
            g_raysThisFrame++;
            ok = vrClimbWorldBetween(at + normal * 2.0f, at - normal * 2.0f, &fraction) && fraction < 1.0f;
          }

          if (!ok)
            w *= 0.55f;
          else if (k)
            s_shrunk++;
        }

        if (!ok) {
          if (s_refused++ < 8)
            Logger::info(str::format("VR: Blood spray: a stain NOT laid: its corners are not on a surface (MODWVR's corner rule; ", s_refused,
              " so far, ", s_shrunk, " laid smaller)"));
          return;
        }
      }

      VrBloodStain st;
      st.centre = pos + normal * 0.2f;
      st.ax = across * w;
      st.ay = along * (w * stretch);
      st.u0 = float(var) * 0.0625f + 0.000732f;
      st.v0 = float(cls) * 0.0625f + 0.000732f;
      vrBloodAddStain(st);

      if (logged(g_stainLogs, 12))
        Logger::info(str::format("VR: Blood spray: a stain laid (MODWVR's 0x10419970): drop ", diamMm, " mm at ", speed, " m/s, ", a,
          " degrees (class ", cls, ", variant ", var, splash ? ", a splash" : "", "), ", 2.0f * w / SprayUnits * 100.0f, " cm wide x", stretch));
    }

    // Land 0x104181E0 on the floor (pools left out: every landing lays its stain); a glancing primary drop slides on
    void landDrop(const Drop& g, const VrVector3& at, VrVector3 normal) {
      VrVector3 v = g.vel * (1.0f / SprayUnits);

      if (vrDot(v, normal) > 0.0f)
        normal = normal * -1.0f;

      bool wall = std::fabs(normal.z) < 0.6f;
      float speed = vrLength(v);

      if (wall && g.primary && g.vol > 0.0f && speed > 0.001f && 0.34f * speed > -vrDot(v, normal)) {
        Drop s = g;
        s.pos = at + normal * 0.3f;
        s.vel = g.vel - normal * vrDot(g.vel, normal);
        s.primary = false;
        s.age = 0.0f;
        pushDrop(s);
        return;
      }

      if (g.primary)
        placeStain(at, normal, g.vel, g.diam);
    }

    // 0x104141E0: every drop's flight this frame; the drops drawn
    void flyDrops() {
      ULONGLONG now = GetTickCount64();
      float frame = g_sprayTick ? std::min(0.05f, float(now - g_sprayTick) / 1000.0f) : 0.0f;
      g_sprayTick = now;
      g_sprayFrame++;

      // 24/11: 'Gotas de sangue': the oldest drops and waiting stains past the caps let go
      if (g_drops.size() > dropCap())
        g_drops.erase(g_drops.begin(), g_drops.begin() + (g_drops.size() - dropCap()));

      if (g_pendingStains.size() > stainQueueCap())
        g_pendingStains.erase(g_pendingStains.begin(), g_pendingStains.begin() + (g_pendingStains.size() - stainQueueCap()));

      auto tFly = std::chrono::steady_clock::now();

      // 24/11: the stains that waited for their rays (as many as this frame's budget takes; the rest wait again)
      if (!g_pendingStains.empty()) {
        std::vector<PendingStain> waiting;
        waiting.swap(g_pendingStains);

        for (const PendingStain& p : waiting)
          placeStain(p.pos, p.normal, p.vel, p.diam);
      }
      g_bodyTests = 0;

      if (g_drops.empty()) {
        static bool s_cleared = false;

        if (!s_cleared) {
          vrBloodSetDrops({});
          s_cleared = true;
        }

        return;
      }

      std::vector<Drop> born;
      g_dropSink = &born;

      for (Drop& g : g_drops) {
        if (!g.alive)
          continue;

        if (g.delay > 0.0f && (g.delay -= frame) > 0.0f)
          continue;

        float rest = frame;

        while (rest > 1e-6f && g.alive) {
          float sp = vrLength(g.vel);
          float h = std::min(rest, std::clamp(6.0f / std::max(1.0f, sp), 1.0f / 480.0f, 1.0f / 90.0f));
          rest -= h;
          float vm = sp / SprayUnits, dm = g.diam * 0.001f;
          float Re = 1.2f * vm * dm / 1.8e-5f;
          float cd = Re < 1000.0f ? 4.32e-4f / (1.2f * dm) * (1.0f + 0.15f * std::pow(Re, 0.687f)) : 0.44f * vm;
          float k = 0.9f * cd / (1060.0f * dm);
          VrVector3 v0 = g.vel;
          g.vel = g.vel * std::exp(-k * h);
          g.vel.z -= SprayGee * h;
          VrVector3 nw = g.pos + (v0 + g.vel) * (0.5f * h);
          float zf0 = 0.0f, zf1 = 0.0f;
          VrVector3 n0, n1;

          if (floorAt(g.pos, zf0, n0) && floorAt(nw, zf1, n1) && g.pos.z >= zf0 - 0.5f && nw.z < zf1) {
            float a0 = g.pos.z - zf0, a1 = nw.z - zf1;
            float t = a0 - a1 > 1e-6f ? std::clamp(a0 / (a0 - a1), 0.0f, 1.0f) : 0.0f;
            VrVector3 at = g.pos + (nw - g.pos) * t;
            at.z = zf0 + (zf1 - zf0) * t;
            landDrop(g, at, n1);
            g.alive = false;
            break;
          }

          // a parcel predicted onto our body: it ends there (MODWVR's LandOnBody 0x10419130: the player with the body map on, nothing)
          if (g.end >= 0.0f && g.age + h >= g.end) {
            g.alive = false;
            break;
          }

          // 24/11 (9772 drops alive): over a hole of our floor grid a drop fell on for its 6 s; 30 units under the grid's lowest it ends
          if (g_floor.ok && nw.z < g_floor.minZ - 30.0f) {
            g.alive = false;
            break;
          }

          g.pos = nw;
          g.age += h;

          if (g.age > 6.0f || (g_floor.ok && std::hypot(g.pos.x - g_floor.centre.x, g.pos.y - g_floor.centre.y) > 251.96f)) {
            g.alive = false;
            float fraction = 1.0f;
            VrVector3 down = g.pos - VrVector3 { 0.0f, 0.0f, 1000.0f };

            if (vrClimbWorldBetween(g.pos, down, &fraction) && fraction < 1.0f) {
              Drop d = g;
              d.vel = VrVector3 { 0.0f, 0.0f, -100.0f };
              landDrop(d, g.pos + (down - g.pos) * fraction, VrVector3 { 0.0f, 0.0f, 1.0f });
            }
          }
        }
      }

      g_dropSink = nullptr;
      g_drops.erase(std::remove_if(g_drops.begin(), g_drops.end(), [] (const Drop& d) { return !d.alive; }), g_drops.end());
      g_drops.insert(g_drops.end(), born.begin(), born.end());

      auto tDraw = std::chrono::steady_clock::now();
      g_costFlyMs += std::chrono::duration<double, std::milli>(tDraw - tFly).count();

      // drawn (0x10410FB0): the stream's parcels joined into a ribbon while unbroken, else each drop (a broken parcel 3 droplets)
      std::vector<VrBloodDrop> draw;
      std::vector<Drop*> parcels;

      for (Drop& g : g_drops) {
        g.used = false;

        if (g.kind == 2 && g.age > 0.0f && g.delay <= 0.0f)
          parcels.push_back(&g);
      }

      std::sort(parcels.begin(), parcels.end(), [] (const Drop* a, const Drop* b) { return a->stream != b->stream ? a->stream < b->stream : a->seq < b->seq; });
      float esc = std::clamp(SprayScale, 0.25f, 4.0f);

      for (size_t i = 0; i + 1 < parcels.size(); i++) {
        Drop& A = *parcels[i];
        Drop& B = *parcels[i + 1];
        float dist = vrLength(B.pos - A.pos);

        if (A.stream != B.stream || B.seq != A.seq + 1 || A.age > A.breakAge || B.age > B.breakAge || dist < 1e-4f || dist > 3.0f * A.segLen + 0.5f)
          continue;

        float wd = std::clamp(A.jetDiam * 2.4f * std::sqrt(A.segLen / std::max(0.5f * A.segLen, dist)), 1.8f, 26.0f) * esc * 0.001f * SprayUnits;
        draw.push_back({ (A.pos + B.pos) * 0.5f, (B.pos - A.pos) * (1.0f / dist), 0.5f * dist + 0.5f * wd, 0.5f * wd, 0 });
        A.used = B.used = true;
      }

      for (const Drop& g : g_drops) {
        if (g.used || g.delay > 0.0f || g.age <= 0.0f)
          continue;

        float sp = vrLength(g.vel);
        VrVector3 axis = sp > 1e-4f ? g.vel * (1.0f / sp) : VrVector3 { 0.0f, 0.0f, -1.0f };
        float L = std::clamp(1.0f + 0.025f * sp / SprayUnits, 1.0f, 1.6f);

        if (g.kind == 2 && g.end < 0.0f && g.lat > 0.0f && g.age > g.breakAge) {
          static const float Sizes[3] = { 0.75f, 0.55f, 0.42f };
          float r = (g.age - g.breakAge) * g.lat;
          VrVector3 other = crossOf(axis, g.perp);

          for (int i = 0; i < 3; i++) {
            float th = float(i) * 2.0944f;
            VrVector3 o = g.perp * std::cos(th) + other * std::sin(th);
            float sz = std::clamp(g.jetDiam * 1.6f * Sizes[i], 1.0f, 14.0f) * esc * 0.07f;
            draw.push_back({ g.pos + o * (r * (i == 0 ? 0.35f : 1.0f)), axis, 0.5f * sz * L, 0.5f * sz, 0 });
          }

          continue;
        }

        float wmm = std::clamp((g.kind == 2 ? g.jetDiam * 1.6f : g.diam) * g.drawScale, 1.0f, 14.0f);
        float W = wmm * esc * 0.07f;
        draw.push_back({ g.pos, axis, 0.5f * W * L, 0.5f * W, 0 });
      }

      vrBloodSetDrops(draw);
      g_costDrawMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tDraw).count();
    }

    // Each frame (tendGore): our body's skin for the streams' predictions, every 3 frames while blood flies; the flight
    void sprayFrame(const Body& b) {
      if (!g_drops.empty() && b.root3p && g_sprayFrame - g_bodySoupFrame >= 3) {
        g_bodySoup = skinOf(b.root3p);
        g_bodySoupFrame = g_sprayFrame;
      }

      flyDrops();
    }

    // ---- 23/11: MODWVR's bleeding on the NPCs (its placeShot 0x10502160 runs for every actor hit by a shot: the puff, the entry's
    // bleed source 0x104F31F0 with its gush, arterial jet and drips, the drops' stains); their skin found as ours (the game's pose)

    struct NpcJob {
      uintptr_t actor = 0;
      uint32_t  refId = 0;
      VrVector3 at = { 0.0f, 0.0f, 0.0f }, way = { 0.0f, 0.0f, -1.0f };
      float     damage = 1.0f;
      uint32_t  pellets = 1;
      int32_t   kind = KindEntry;
      ULONGLONG made = 0;
    };

    std::vector<NpcJob> g_npcJobs;
    std::vector<Wound>  g_npcBleeds;
    std::vector<std::pair<uint32_t, uintptr_t>> g_npcRoots;   // each bleed's actor and its 3D root when hit
    uint32_t g_npcLogs = 0;

    uintptr_t rootOfActor(uintptr_t actor) {
      uintptr_t state = actor && VrGameMemory::readable(actor + RefRenderState, 4) ? rd<uintptr_t>(actor, RefRenderState) : 0;
      return state && VrGameMemory::readable(state + RenderStateRoot, 4) ? rd<uintptr_t>(state, RenderStateRoot) : 0;
    }

    // MODWVR's readShot 0x1051E860 (any thread): a projectile's hit with a weapon; flame and no-wound kinds give no bleeding
    void npcHit(uintptr_t actor, uintptr_t hit) {
      uintptr_t projectile = rd<uintptr_t>(hit, HitDataProjectile);
      uintptr_t weapon     = rd<uintptr_t>(hit, VrGame::HitWeapon);

      if (!actor || !projectile || !weapon || !VrGameMemory::readable(actor + VrGame::FormId, 4) || !VrGameMemory::readable(weapon + WeaponProjectiles, 1))
        return;

      NpcJob j;
      j.kind = classifyShot(weapon, projectile);

      if (j.kind < 0 || j.kind == KindFire)
        return;

      j.actor = actor;
      j.refId = rd<uint32_t>(actor, VrGame::FormId);
      j.at    = rd<VrVector3>(hit, VrGame::HitLocation);
      j.way   = unitOr(rd<VrVector3>(hit, VrGame::HitDirection), VrVector3 { 0.0f, 0.0f, -1.0f });
      j.damage  = std::max(1.0f, float(rd<uint16_t>(weapon, WeaponDamage)));
      j.pellets = std::max<uint32_t>(1u, rd<uint8_t>(weapon, WeaponProjectiles));
      j.made  = GetTickCount64();

      if (!finiteVec(j.at) || (j.at.x == 0.0f && j.at.y == 0.0f && j.at.z == 0.0f))
        return;

      std::lock_guard<std::mutex> lock(g_woundLock);

      if (g_npcJobs.size() < 32)
        g_npcJobs.push_back(j);
    }

    // 23/11 (d3d9.vrNpcBodyMap): an NPC's painted wounds (MODWVR paints every body: placeWound 0x10519BA0 has no refID test), and the
    // 3D roots of the NPCs shot (their game skinned decals refused, as MODWVR's 0x004A2070 refuses them on every body)
    std::vector<Wound> g_npcWounds;
    std::vector<std::pair<uint32_t, uintptr_t>> g_npcWoundRoots;
    std::mutex g_npcMapLock;
    std::vector<uintptr_t> g_npcMapRoots;

    bool npcMapRoot(uintptr_t node) {
      std::lock_guard<std::mutex> lock(g_npcMapLock);
      return std::find(g_npcMapRoots.begin(), g_npcMapRoots.end(), node) != g_npcMapRoots.end();
    }

    // placeWound's frame (a random turn about the skin's normal) and its painted mode, into the NPC's own list
    bool paintNpc(Place& c, const Hit& R, const VrVector3& way, int32_t kind, float scale, uint32_t refId, uintptr_t root, const char* what) {
      VrVector3 n  = unitOr(R.normal, way * -1.0f);
      VrVector3 up = VrVector3 { 0.0f, 0.0f, 1.0f } - n * n.z;

      if (vrDot(up, up) < 0.04f)
        up = (way - n * vrDot(way, n)) * -1.0f;

      up = unitOr(up, std::fabs(n.x) < 0.9f ? crossOf(n, VrVector3 { 1.0f, 0.0f, 0.0f }) : crossOf(n, VrVector3 { 0.0f, 1.0f, 0.0f }));
      float theta = float(nextRandom() % 36000u) / 36000.0f * 6.2831853f;
      VrVector3 t = unitOr(up * std::cos(theta) + crossOf(n, up) * std::sin(theta), up);
      VrGameRotation M = columns(unitOr(crossOf(t, n), crossOf(up, n)), t, n);
      uint32_t variant = pickVariant(uint32_t(kind), KindVariants[kind]);
      uintptr_t model = g_kindModels[kind][variant] ? g_kindModels[kind][variant] : g_kindModels[kind == KindExit ? KindExit : KindEntry][0];
      size_t before = g_npcWounds.size();
      g_paintInto = &g_npcWounds;
      bool ok = model && placePainted(c, R, M, kind, variant, model, scale, what);
      g_paintInto = nullptr;

      if (ok && g_npcWounds.size() > before) {
        g_npcWoundRoots.push_back({ refId, root });

        while (g_npcWounds.size() > 96) {
          g_npcWounds.erase(g_npcWounds.begin());
          g_npcWoundRoots.erase(g_npcWoundRoots.begin());
        }
      }

      return ok;
    }

    bool g_npcGoreOnePerFrame = true;   // 05/12 (perf-0512 round 2)

    // 05/12 (perf-0512): an NPC job's parts: 0 its skin read, 1 the rays, 2 the entry painted, 3 the exit painted (and its ray)
    struct NpcJobCost {
      std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now(), first = last;
      double part[4] = { };

      void lap(uint32_t i) {
        auto now = std::chrono::steady_clock::now();
        part[i] = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
      }

      void log(size_t meshes) {
        static uint32_t n = 0;
        n++;
        double all = std::chrono::duration<double, std::milli>(last - first).count();
        vrStatsMs(VrStatMs::Gore, all);   // 05/12 (perf-0512 round 2)
        vrStatsCount(VrStat::GoreHits);

        if (!vrBlockProbesOn() || (n > 60 && n % 20 != 0))
          return;
        Logger::info(str::format("VR: Self gore cost: an NPC's hit ", int(all * 100.0 + 0.5) / 100.0, " ms: its skin read (", meshes, " meshes) ",
          int(part[0] * 100.0 + 0.5) / 100.0, ", the rays ", int(part[1] * 100.0 + 0.5) / 100.0, ", the entry painted ", int(part[2] * 100.0 + 0.5) / 100.0,
          ", the exit (ray and paint) ", int(part[3] * 100.0 + 0.5) / 100.0, " (hit #", n, "; d3d9.vrBlockProbes)"));
      }
    };

    // The frame's NPC hits (at most 2: placeShot's skin ray, its puffs, its bleed source) and their bleeding
    void tendNpcs() {
      std::vector<NpcJob> todo;
      ULONGLONG now = GetTickCount64();
      {
        std::lock_guard<std::mutex> lock(g_woundLock);
        // 05/12 (perf-0512 round 2, d3d9.vrNpcGoreOnePerFrame): one hit a frame (each ~5 ms: skin read 0.5, entry 2.6, exit 1.8 in
        // 052001's 'Self gore cost' lines); the next waits a frame, as the queue already allows (WoundWithin)
        size_t n = std::min<size_t>(g_npcGoreOnePerFrame ? 1 : 2, g_npcJobs.size());
        todo.assign(g_npcJobs.begin(), g_npcJobs.begin() + n);
        g_npcJobs.erase(g_npcJobs.begin(), g_npcJobs.begin() + n);
      }

      for (const NpcJob& j : todo) {
        if (now - j.made > WoundWithin || reinterpret_cast<LookupFormFn>(VrGame::FormById)(j.refId) != j.actor)
          continue;

        uintptr_t root = rootOfActor(j.actor);

        if (!root)
          continue;

        // 05/12 (perf-0512): this job's parts timed ('VR: Self gore cost')
        NpcJobCost cost;
        Soup s;
        s.meshes = skinOf(root);
        cost.lap(0);
        Hit R = skinRay(s, j.at - j.way * WoundRayBack, j.way, 0.0f, WoundRayReach, false);

        if (!R.ok || vrLength(R.at - j.at) > WoundNearest) {
          Hit P = skinNearest(s, j.at, j.way, WoundNearest, [] (const SkinMesh&, uint32_t) { return true; });

          if (P.ok)
            R = P;
        }

        if (!R.ok || vrLength(R.at - j.at) > WoundNearest)
          continue;

        float scale = (j.pellets > 1 ? 0.7f : std::clamp(std::sqrt(j.damage / 18.0f), 0.75f, 2.4f)) * WoundScaleSetting;
        sprayPuff(R.at, j.way, scale, false);
        int32_t kind = j.kind >= KindLaser && j.kind <= KindFire ? j.kind : KindEntry;
        Place c;
        c.root = root;
        c.soup = s;

        // 23/11 (d3d9.vrNpcBodyMap): its hole painted into the body map, and its exit's
        cost.lap(1);

        if (g_npcBodyMap && g_woundModel)
          if (paintNpc(c, R, j.way, kind, scale, j.refId, root, "an NPC's hole"))
            vrBodyMapDiagnoseNext();

        cost.lap(2);

        if (R.projected) {
          sprayPuff(R.at + j.way * 3.0f, j.way, scale * 1.25f, true);
        } else {
          Hit X = skinRay(s, R.at, j.way, WoundExitFrom, WoundExitTo, true);
          sprayPuff(X.ok ? X.at : R.at + j.way * 12.0f, j.way, scale * 1.25f, true);

          if (X.ok && g_npcBodyMap && g_woundModel)
            paintNpc(c, X, j.way, (kind >= KindLaser && kind <= KindElectric) ? kind : KindExit, scale * 1.25f, j.refId, root, "its exit");
        }

        cost.lap(3);
        cost.log(s.meshes.size());

        if (!VrGameMemory::readable(R.bone + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize))
          continue;

        VrGameRotation back = vrTranspose(rd<VrGameRotation>(R.bone, VrGame::ObjectWorldRotation));
        Wound w;
        w.node   = R.bone;
        w.local  = back * (R.at - rd<VrVector3>(R.bone, VrGame::ObjectWorldTranslation));
        w.localN = back * unitOr(R.normal, j.way * -1.0f);
        w.scale  = scale;
        w.kind   = j.kind;
        w.born   = now;
        w.bleeds = true;
        const char* name = rd<const char*>(R.bone, VrGame::ObjectName);
        w.bone   = name ? name : "?";

        if (g_npcBleeds.size() >= 32) {
          g_npcBleeds.erase(g_npcBleeds.begin());
          g_npcRoots.erase(g_npcRoots.begin());
        }

        g_npcBleeds.push_back(std::move(w));
        g_npcRoots.push_back({ j.refId, root });

        if (logged(g_npcLogs, 20))
          Logger::info(str::format("VR: Blood spray: an NPC (", std::hex, j.refId, std::dec, ") shot on '", g_npcBleeds.back().bone, "': MODWVR's puffs and its wound bleeding (scale ",
            scale, ", ", g_npcBleeds.size(), " NPC wounds bleeding)"));
      }

      for (size_t i = 0; i < g_npcBleeds.size();) {
        Wound& w = g_npcBleeds[i];
        uintptr_t actor = reinterpret_cast<LookupFormFn>(VrGame::FormById)(g_npcRoots[i].first);

        if (float(now - w.born) / 1000.0f > 30.0f || !actor || rootOfActor(actor) != g_npcRoots[i].second
         || !VrGameMemory::readable(w.node + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize)) {
          g_npcBleeds.erase(g_npcBleeds.begin() + i);
          g_npcRoots.erase(g_npcRoots.begin() + i);
          continue;
        }

        g_predictOnBody = false;
        bleedWound(w, VrVector3 { 0.0f, 0.0f, 0.0f }, now);
        g_predictOnBody = true;
        i++;
      }

      // their painted wounds: kept while the NPC's 3D is the same, their runs flowing and painted at most 5 times a second
      for (size_t i = 0; i < g_npcWounds.size();) {
        Wound& w = g_npcWounds[i];
        uintptr_t actor = reinterpret_cast<LookupFormFn>(VrGame::FormById)(g_npcWoundRoots[i].first);

        if (!actor || rootOfActor(actor) != g_npcWoundRoots[i].second || !paintedAnchor(w)) {
          g_npcWounds.erase(g_npcWounds.begin() + i);
          g_npcWoundRoots.erase(g_npcWoundRoots.begin() + i);
          continue;
        }

        if (w.bound && double(now - w.bentAt) >= 1000.0 / BloodUpdateHz) {
          w.bentAt = now;

          if (bendPainted(w) == 1 && ++w.fails > BendGiveUp)
            w.bound = false;
        }

        i++;
      }
    }

    // placeShot 0x10502160 (and a blade's cut) on one side's skin, in that side's frame
    void makeWound(Place& c, const WoundJob& j) {
      VrVector3 way = unitOr(j.way, VrVector3 { 0.0f, 0.0f, -1.0f });
      VrVector3 at  = j.at - c.shift;

      // the body's: the place met on its bone as that bone is drawn now
      if (!c.fp && j.node && VrGameMemory::readable(j.node + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize)) {
        VrGameRotation r = rd<VrGameRotation>(j.node, VrGame::ObjectWorldRotation);
        at  = rd<VrVector3>(j.node, VrGame::ObjectWorldTranslation) + r * j.local;
        way = unitOr(r * j.into, way);
      }

      const char* what = j.shot ? (j.ours ? "our own shot's hole" : "a shot's hole") : (j.ours ? "our own blade's cut" : "a blade's cut");
      float back = j.ours ? j.back : WoundRayBack;
      Hit R = skinRay(c.soup, at - way * back, way, 0.0f, back + WoundRayReach - WoundRayBack, false);

      if (!R.ok || vrLength(R.at - at) > WoundNearest) {
        Hit P = skinNearest(c.soup, at, way, WoundNearest, [] (const SkinMesh&, uint32_t) { return true; });

        if (P.ok)
          R = P;
      }

      if (R.ok && vrLength(R.at - at) > WoundNearest)
        R = Hit();

      // 23/11 (beyond MODWVR: its body is the game's own pose, ours is drawn moved): another's hit still nowhere: the part hit, on
      // our drawn skin, where the shot's line passes nearest
      if (!R.ok && !j.ours) {
        int32_t joint = jointOfPart(j.part);
        const char* side = (joint == JLUpper || joint == JLFore || joint == JLThigh || joint == JLCalf || joint == JLFoot) ? " L "
                         : (joint == JRUpper || joint == JRFore || joint == JRThigh || joint == JRCalf || joint == JRFoot) ? " R " : nullptr;
        const char* limb = (joint == JLUpper || joint == JRUpper || joint == JLFore || joint == JRFore) ? (c.fp ? "" : "Arm")
                         : (joint == JLThigh || joint == JRThigh || joint == JLCalf || joint == JRCalf) ? "Thigh|Calf"
                         : (joint == JLFoot || joint == JRFoot) ? "Foot" : "Spine";
        float best = 1e30f;

        for (uint32_t mi = 0; mi < c.soup.meshes.size(); mi++) {
          const SkinMesh& m = *c.soup.meshes[mi];

          for (uint32_t t = 0; t < m.tri.size() / 3; t++) {
            int32_t heavy = shownTri(m, t) ? m.heavy[m.tri[t * 3]] : -1;
            const char* name = heavy >= 0 ? rd<const char*>(m.bones[heavy], VrGame::ObjectName) : nullptr;

            if (!name || (side && !std::strstr(name, side)))
              continue;

            bool ok = !*limb;

            for (const char* part : { "Arm", "Thigh", "Calf", "Foot", "Spine" }) {
              if (std::strstr(limb, part) && std::strstr(name, part))
                ok = true;
            }

            if (!ok)
              continue;

            VrVector3 q = (corner(m, t, 0) + corner(m, t, 1) + corner(m, t, 2)) * (1.0f / 3.0f);
            VrVector3 d = q - at;
            float off = vrLength(d - way * vrDot(d, way));

            if (off < best && vrDot(m.N[m.tri[t * 3]], way) <= 0.25f) {
              best = off;
              R.ok = true;
              R.at = q;
              R.normal = m.N[m.tri[t * 3]];
              R.tri = { mi, t };
              R.projected = true;
            }
          }
        }

        if (R.ok)
          R.bone = boneOfHit(c.soup, R.tri, R.at);

        R.ok = R.ok && R.bone;
      }

      if (!R.ok) {
        if (logged(g_woundMissLogs))
          Logger::info(str::format("VR: Self gore: ", what, ": no skin of ours ", c.fp ? "(the first-person arms as drawn)" : "(the body drawn)",
            " within ", WoundNearest, " units of the hit (", c.soup.meshes.size(), " skinned meshes): no wound"));
        return;
      }

      bool fp = c.fp;
      float scale = j.shot ? (j.pellets > 1 ? 0.7f : std::clamp(std::sqrt(std::max(1.0f, j.damage) / 18.0f), 0.75f, 2.4f)) * WoundScaleSetting : 1.0f;
      int32_t kind = j.shot ? (j.kind >= KindLaser && j.kind <= KindFire ? j.kind : KindEntry) : KindExit;
      bool merged = false;

      if (j.shot) {
        int32_t was = kind;
        float wasScale = scale;
        mergeKind(R.at, fp, kind, scale);
        merged = kind != was || scale != wasScale;

        // 23/11 (the user: MODWVR's palm wound ~5-6 cm, never doubled): not grown on a hand or arm
        if (fp)
          scale = wasScale;
      }

      if (!placeWound(c, R, way, kind, !j.shot, scale, what))
        return;

      // 23/11: its bleeding source (MODWVR's placeShot: the entry's, not a fire's nor an exit's)
      g_ours.back().bleeds = j.shot && kind != KindFire;

      std::string exitSaid = j.shot && kind != KindFire && !R.projected ? std::string(", no exit found") : std::string();

      // its exit where the line leaves (2.5 to 60 units on), 1.25 times bigger, the exit model or the energy kind's; none from a
      // point the skin was projected to
      if (j.shot && kind != KindFire && !R.projected) {
        Hit X = skinRay(c.soup, R.at, way, WoundExitFrom, WoundExitTo, true);
        int32_t exitKind = (kind >= KindLaser && kind <= KindElectric) ? kind : KindExit;

        if (X.ok && placeWound(c, X, way, exitKind, false, scale * 1.25f, "its exit"))
          exitSaid = str::format(", its exit on '", g_ours.back().bone, "' ", vrLength(X.at - R.at) / VrGameUnitsPerMetre * 100.0f, " cm on");

        // the exit's puff (MODWVR: where the line leaves, else 12 units on)
        sprayPuff((X.ok ? X.at : R.at + way * 12.0f) + c.shift, way, scale * 1.25f, true);
      }

      // 23/11: MODWVR's puff (0x10424A40) instead of the game's melee spray: the entry's; a projected point's exit 3 units on
      if (j.shot && kind != KindFire) {
        sprayPuff(R.at + c.shift, way, scale, false);

        if (R.projected)
          sprayPuff(R.at + way * 3.0f + c.shift, way, scale * 1.25f, true);
      }

      if (logged(g_woundLogs))
        Logger::info(str::format("VR: Self gore: ", what, merged ? " (on a hole already there: MODWVR's merge)" : "", " at scale ", scale,
          j.shot ? str::format(" (damage ", j.damage, j.pellets > 1 ? ", pellets" : "", ")") : std::string(), ", the skin ",
          vrLength(R.at - at) / VrGameUnitsPerMetre * 100.0f, " cm from the hit", exitSaid, "; ", g_ours.size(), " wounds on us"));
    }

    // The hand bones of the first person as drawn against the drawn wrists (VrWeaponHand::firstPersonHand): the proof the wounds are
    // made and bent on the pose seen
    void proveFirstPersonPose(uintptr_t root, const VrVector3& shift, const bool has[2], const VrVector3 wrist[2], const char* why) {
      if (!logged(g_proofLogs, 12))
        return;

      std::string said;

      for (uint32_t side = 0; side < 2; side++) {
        uintptr_t hand = vrFindGameObject(root, side ? "Bip01 R Hand" : "Bip01 L Hand", 48);
        float cm = hand && has[side] ? vrLength(rd<VrVector3>(hand, VrGame::ObjectWorldTranslation) + shift - wrist[side]) / VrGameUnitsPerMetre * 100.0f : -1.0f;
        said += str::format(side ? ", 'Bip01 R Hand' " : "'Bip01 L Hand' ", cm, " cm");
      }

      Logger::info(str::format("VR: Self gore: ", why, ": the first-person hand bone used is ", said, " from the drawn wrist (firstPersonHand)"));
    }

    // The frame's step on the game's thread for the body: the models read, the body's wounds bent, the hits' wounds made (one a
    // frame, MODWVR's), the first person's handed to the arm's own step
    void tendGoreStep();

    // 24/11 (slow frames, 'body +80..186 ms'): the gore step timed; a cost line every 5 s
    void tendGore() {
      auto t0 = std::chrono::steady_clock::now();
      g_raysThisFrame = 0;
      tendGoreStep();
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      static double s_sum = 0.0, s_worst = 0.0;
      static uint32_t s_frames = 0, s_rays = 0, s_raysWorst = 0;
      static ULONGLONG s_since = GetTickCount64();
      s_sum += ms;
      s_worst = std::max(s_worst, ms);
      s_frames++;
      s_rays += g_raysThisFrame;
      s_raysWorst = std::max(s_raysWorst, g_raysThisFrame);
      ULONGLONG now = GetTickCount64();

      if (now - s_since >= 5000 && s_frames) {
        if (s_worst > 1.0 || s_rays)
          Logger::info(str::format("VR: Body map: cost (5 s): the gore step ", s_sum / s_frames, " ms a frame, worst ", s_worst, " ms (the drops' flight ",
            g_costFlyMs / s_frames, " ms, their drawing list ", g_costDrawMs / s_frames, " ms); the game's rays ",
            double(s_rays) / s_frames, " a frame, worst ", s_raysWorst, "; ", g_drops.size(), " drops in the air, ", g_pendingStains.size(), " stains waiting",
            "; MODWVR blood ", vrOptionsModwvrBlood() ? "on" : "OFF", ", drops level ", vrOptionsBloodDrops()));

        g_costFlyMs = g_costDrawMs = 0.0;

        s_sum = s_worst = 0.0;
        s_frames = s_rays = s_raysWorst = 0;
        s_since = now;
      }
    }

    void tendGoreStep() {
      if (!g_gore)
        return;

      std::lock_guard<std::recursive_mutex> gore(g_goreLock);

      // 23/11 (the user: cleared when we die, as on a load): dying, and coming back, every wound of ours, its runs, the mesh
      // mode's models and the body map let go
      // 24/11: 'Sangue estilo MODWVR' off: everything of ours let go once, then nothing (the game's decals back, self-hit stays)
      static bool s_wasOn = true;
      bool modwvrOn = vrOptionsModwvrBlood();
      bool turnedOff = s_wasOn && !modwvrOn;
      s_wasOn = modwvrOn;

      static int8_t s_wasDead = -1;
      int8_t dead = vrPlayerDeadNow() ? 1 : 0;

      // 23/11 (the user's MODWVR print: dead, the holes and their runs on the slumped body): kept while dead, still flowing;
      // cleared back alive, or when our 3D is a new one (a load)
      static uintptr_t s_root = 0;
      uintptr_t live3p = rootOfActor(playerRef());
      bool newBody = s_root && live3p && live3p != s_root;

      if (live3p)
        s_root = live3p;

      if ((s_wasDead == 1 && dead == 0) || newBody || turnedOff) {
        size_t wounds = g_ours.size();

        for (Wound& w : g_ours)
          dropOurs(w);

        g_ours.clear();
        g_fpJobs.clear();
        {
          std::lock_guard<std::mutex> lock(g_woundLock);
          g_woundJobs.clear();
        }
        vrBodyMapClear();
        g_drops.clear();
        g_pendingStains.clear();
        g_floor = FloorScene();
        vrBloodClear();
        g_npcBleeds.clear();
        g_npcRoots.clear();
        g_npcWounds.clear();
        g_npcWoundRoots.clear();
        {
          std::lock_guard<std::mutex> lock(g_npcMapLock);
          g_npcMapRoots.clear();
        }
        Logger::info(str::format("VR: Self gore: ", turnedOff ? "'Sangue estilo MODWVR' turned off" : newBody ? "our 3D is new (a load)" : "we are back alive",
          ": our ", wounds, " wounds, their runs, the body map, the drops and the stains cleared"));
      }

      s_wasDead = dead;

      if (!modwvrOn)
        return;
      bool jobs;
      {
        std::lock_guard<std::mutex> lock(g_woundLock);
        jobs = !g_woundJobs.empty();
      }

      bool npcJobs;
      {
        std::lock_guard<std::mutex> lock(g_woundLock);
        npcJobs = !g_npcJobs.empty();
      }

      if (!jobs && !npcJobs && g_ours.empty() && g_drops.empty() && g_npcBleeds.empty() && g_npcWounds.empty() && g_woundModelTried)
        return;

      Body b = takeBody();

      if (b.valid && !g_woundModelTried)
        woundModelReady();

      tendOurs(false, live3p);   // (23/11: the live 3D root: dead, the capture gives none)
      tendNpcs();
      sprayFrame(b);

      if (!jobs)
        return;

      std::vector<WoundJob> todo;
      ULONGLONG now = GetTickCount64();
      {
        std::lock_guard<std::mutex> lock(g_woundLock);

        if (!b.valid || !g_woundModel) {
          g_woundJobs.erase(std::remove_if(g_woundJobs.begin(), g_woundJobs.end(),
            [now] (const WoundJob& j) { return now - j.made > WoundWithin; }), g_woundJobs.end());
          return;
        }

        todo.assign(g_woundJobs.begin(), g_woundJobs.begin() + 1);
        g_woundJobs.erase(g_woundJobs.begin(), g_woundJobs.begin() + 1);
      }

      for (const WoundJob& j : todo) {
        if (now - j.made > WoundWithin)
          continue;

        // the first person's: ours on a first-person bone, another's on an arm drawn as the first person's
        int32_t joint = jointOfPart(j.part);
        bool armJoint = joint == JLUpper || joint == JLFore || joint == JRUpper || joint == JRFore;
        bool fp = false;

        for (uintptr_t at = j.ours ? j.node : 0, depth = 0; at && b.rootFp && depth < 64; at = rd<uintptr_t>(at, VrGame::ObjectParent), depth++)
          fp = fp || at == b.rootFp;

        if (!j.ours && armJoint)
          fp = b.armFp[joint == JRUpper || joint == JRFore ? 1 : 0];

        if (fp) {
          if (g_fpJobs.size() < 8)
            g_fpJobs.push_back(j);
          continue;
        }

        Place c;
        c.root = b.root3p;
        c.soup.meshes = skinOf(b.root3p);

        if (!c.soup.meshes.empty())
          makeWound(c, j);
      }
    }

    // ---- the game's own skinned decals on us refused: MODWVR hooks BGSDecalManager::AddProjectedDecalRecurse 0x004A2070 (0x104FD530,
    // its hook 0x104FCD90 returns false while its gore is on); ours only for a request whose object (+0x28) is under our body or our
    // first-person model (the NPCs' stay: vr_decals uses them)
    constexpr uintptr_t AddProjectedDecal         = 0x004A2070;
    constexpr uint8_t   AddProjectedDecalPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
    constexpr uintptr_t DecalRequestObject        = 0x28;
    using AddDecalFn = bool (__fastcall*)(void* self, void* unused, void* request);
    AddDecalFn g_addDecalNext = nullptr;
    uint32_t   g_decalsRefused = 0;

    bool __fastcall addDecalHook(void* self, void* unused, void* request) {
      VrHitCostLap decalLap(VrHitCost::DecalCheck);   // 06/12 round 21 (perf-0512): our walk inside a blow's hit ('VR: Melee cost')
      uintptr_t req = reinterpret_cast<uintptr_t>(request);

      if (g_gore && req && vrOptionsModwvrBlood() && VrGameMemory::readable(req + DecalRequestObject, 4)) {
        uintptr_t player = playerRef();
        uintptr_t state  = player && VrGameMemory::readable(player + RefRenderState, 4) ? rd<uintptr_t>(player, RefRenderState) : 0;
        uintptr_t root3p = state && VrGameMemory::readable(state + RenderStateRoot, 4) ? rd<uintptr_t>(state, RenderStateRoot) : 0;
        uintptr_t rootFp = player && VrGameMemory::readable(player + VrGame::PlayerFirstPersonRoot, 4) ? rd<uintptr_t>(player, VrGame::PlayerFirstPersonRoot) : 0;
        uintptr_t at     = rd<uintptr_t>(req, DecalRequestObject);

        for (uint32_t depth = 0; at && depth < 64 && VrGameMemory::readable(at + VrGame::ObjectParent, 4); depth++, at = rd<uintptr_t>(at, VrGame::ObjectParent)) {
          // 23/11: an NPC shot while its body map is on (d3d9.vrNpcBodyMap): its blood painted by us
          // (23/11, the user: the game's decals on NPCs looked better: kept; our map's hole and runs on top)
          if (NpcRefuseDecals && at != root3p && at != rootFp && g_npcBodyMap && npcMapRoot(at)) {
            static uint32_t s_npcRefused = 0;

            if (s_npcRefused++ < 5)
              Logger::info(str::format("VR: Blood spray: the game's skinned blood decal on a shot NPC refused (", s_npcRefused, " so far; MODWVR's 0x004A2070, d3d9.vrNpcBodyMap)"));

            return false;
          }

          if (at == root3p || at == rootFp) {
            if (g_decalsRefused++ < 5)
              Logger::info(str::format("VR: Self gore: the game's skinned blood decal on our ", at == rootFp ? "first-person arms" : "body",
                " refused (", g_decalsRefused, " so far; MODWVR's 0x004A2070 hook)"));
            return false;
          }
        }
      }

      decalLap.stop(VrHitCost::DecalCheck);
      return g_addDecalNext(self, unused, request);
    }

    void hookGameDecals() {
      static bool s_tried = false;

      if (s_tried)
        return;

      s_tried = true;

      if (!VrGameMemory::matchesExact(AddProjectedDecal, AddProjectedDecalPrologue, sizeof(AddProjectedDecalPrologue))) {
        Logger::warn("VR: Self gore: the game's body blood decal routine (0x004A2070) does not verify: its blood spots on us stay");
        return;
      }

      auto* trampoline = static_cast<uint8_t*>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
      DWORD protection = 0;

      if (!trampoline || !VirtualProtect(reinterpret_cast<void*>(AddProjectedDecal), sizeof(AddProjectedDecalPrologue), PAGE_EXECUTE_READWRITE, &protection)) {
        Logger::warn("VR: Self gore: hooking the game's body blood decals failed: its blood spots on us stay");
        return;
      }

      std::memcpy(trampoline, AddProjectedDecalPrologue, sizeof(AddProjectedDecalPrologue));
      trampoline[5] = 0xE9;
      int32_t back = int32_t(AddProjectedDecal + sizeof(AddProjectedDecalPrologue) - (reinterpret_cast<uintptr_t>(trampoline) + 10));
      std::memcpy(trampoline + 6, &back, 4);
      FlushInstructionCache(GetCurrentProcess(), trampoline, 16);
      g_addDecalNext = reinterpret_cast<AddDecalFn>(trampoline);

      uint8_t jump[5] = { 0xE9 };
      int32_t to = int32_t(reinterpret_cast<uintptr_t>(&addDecalHook) - (AddProjectedDecal + 5));
      std::memcpy(jump + 1, &to, 4);
      std::memcpy(reinterpret_cast<void*>(AddProjectedDecal), jump, sizeof(jump));
      VirtualProtect(reinterpret_cast<void*>(AddProjectedDecal), sizeof(AddProjectedDecalPrologue), protection, &protection);
      FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(AddProjectedDecal), sizeof(AddProjectedDecalPrologue));
      Logger::info("VR: Self gore: the game's skinned blood decals on our body and first-person arms are refused (0x004A2070 hooked, as MODWVR's)");
    }

    bool underRoot(uintptr_t node, uintptr_t root) {
      for (uint32_t depth = 0; node && root && depth < 64; depth++, node = rd<uintptr_t>(node, VrGame::ObjectParent)) {
        if (node == root)
          return true;
      }

      return false;
    }

  }


  void vrSelfHitConfigure(bool selfHit, bool gore) {
    g_selfHit = selfHit;
    g_gore    = gore;

    // 23/11: the game's own skinned decals on us refused while our gore is on (MODWVR's 0x004A2070)
    if (gore)
      hookGameDecals();

    if (selfHit && !g_hitMeHooked) {
      uintptr_t current = 0;

      if (VrGameMemory::callTarget(HitMeCallSite, &current) && current
       && VrGameMemory::redirectCall(HitMeCallSite, current, reinterpret_cast<const void*>(&hitMeHook))) {
        g_hitMeNext   = reinterpret_cast<HitMeFn>(current);
        g_hitMeHooked = true;
        Logger::info(current == HitMe
          ? std::string("VR: Self-hit: the game's Actor::HitMe call (0x89A738) hooked: our own hits on us get the part met")
          : str::format("VR: Self-hit: the Actor::HitMe call (0x89A738) went to 0x", std::hex, current, std::dec,
              " (another plugin's): ours first, then theirs"));
      } else {
        Logger::warn("VR: Self-hit: the game's Actor::HitMe call (0x89A738) is not where expected: our own shots and blades do not hurt us");
      }
    }

    Logger::info(str::format("VR: Self-hit: our own shots and blades ", selfHit ? "hurt us, a shot into our own head kills (d3d9.vrSelfHit)"
      : "pass through us (d3d9.vrSelfHit)", "; our body ", gore ? "takes the hits' gore as MODWVR's: holes and cuts of our wound model on the skin "
      "drawn (the body, and the first-person arms as drawn), pressed on and pinned to the skin vertex by vertex, re-bent 5 times a second, "
      "their runs sliding down the skin, the game's own skinned decals on us refused, the blood sprayed (d3d9.vrSelfGore)"
      : "takes no gore (d3d9.vrSelfGore)"));
  }


  void vrSelfHitPalms(const bool has[2], const VrVector3 wrist[2], const VrVector3 grip[2]) {
    for (uint32_t i = 0; i < 2; i++) {
      g_palmHas[i] = has[i];
      g_palmWrist[i] = wrist[i];
      g_palmGrip[i] = grip[i];
    }
  }


  void vrSelfHitHandsSeen(bool hasLeft, const VrVector3& left, bool hasRight, const VrVector3& right) {
    g_seenHas[0] = hasLeft;
    g_seenHas[1] = hasRight;
    g_seenHand[0] = left;
    g_seenHand[1] = right;
  }


  void vrSelfHitCaptureBody(const VrPlayerBody& body, bool usable, const VrGameCameraPose& eyes, bool leftOnWeapon,
      bool bothOnMelee) {
    g_mainThread = GetCurrentThreadId();

    // 22/11: the body is kept for our gore too (another's hits on us)
    if (!g_selfHit && !g_gore)
      return;

    Body b;

    if (usable) {
      float scale = 1.0f;

      for (uint32_t j = 0; j < JointCount; j++) {
        float s = 1.0f;
        b.has[j]  = body.jointWorld(j, b.rot[j], b.pos[j], s);
        b.node[j] = b.has[j] ? body.jointNode(j) : 0;
        b.scale[j] = b.has[j] && std::isfinite(s) ? s : 0.0f;

        if (j == JSpine1 && b.has[j] && std::isfinite(s))
          scale = s;
      }

      // 23/11: the game's skinned decals on us hidden (our gore draws the wounds)
      if (g_gore) {
        hideGameDecals(b.rootFp, true);
        hideGameDecals(b.root3p, false);
      }

      // 22/11 (user: shot in the hand he SEES, nothing): the arms and hands seen. With the first-person arms (d3d9.vrArms, the
      // default) the body's arms are shrunk away (vr_body.cpp: its upper arms at 0.001: their forearms and hands at the shoulders,
      // the hand capsules there); the arms seen are the first-person model's (+0x694, drawn at the origin, moved by the draw shift)
      snapBones(b);

      for (uint32_t side = 0; side < 2; side++) {
        const uint32_t joints[3] = { side ? JRUpper : JLUpper, side ? JRFore : JLFore, side ? JRHand : JLHand };
        bool hidden = false, found = true;

        for (uint32_t k = 0; k < 3; k++) {
          hidden = hidden || !b.has[joints[k]] || b.scale[joints[k]] < HiddenScale * scale;
          found  = found && b.fpArm[side * 3 + k] >= 0;
        }

        if (!hidden || !found)
          continue;

        for (uint32_t k = 0; k < 3; k++) {
          const BoneSnap& fp = b.bones[b.fpArm[side * 3 + k]];
          b.has[joints[k]]   = true;
          b.rot[joints[k]]   = fp.rot;
          b.pos[joints[k]]   = fp.pos;
          b.node[joints[k]]  = fp.node;
          b.scale[joints[k]] = fp.scale;
        }

        b.armFp[side] = true;
      }

      static int8_t s_armFpWas[2] = { -1, -1 };
      static uint32_t s_armLogs = 0;

      for (uint32_t side = 0; side < 2; side++) {
        if (s_armFpWas[side] != int8_t(b.armFp[side]) && s_armLogs++ < 20)
          Logger::info(str::format("VR: Self-hit: the ", side ? "right" : "left", " arm and hand are cast against ", b.armFp[side]
            ? "as the first-person arm seen (the body's own shrunk away)" : "as the body's own", " (", b.bones.size(), " nodes kept, the first person's ",
            b.rootFp ? "found" : "NOT found", ")"));

        s_armFpWas[side] = int8_t(b.armFp[side]);
      }

      VrGameRotation pelvisRot;
      VrVector3 pelvis;
      bool hasPelvis = body.anchorWorld(0, pelvisRot, pelvis);

      float u = VrGameUnitsPerMetre * std::clamp(scale, 0.5f, 2.0f);
      b.unit = u;

      auto add = [&b] (const VrVector3& a, const VrVector3& c, float radius, int32_t part, int32_t joint, int32_t hand) {
        if (b.count >= 16)
          return;

        Capsule& cap = b.caps[b.count++];
        cap.a = a;
        cap.b = c;
        cap.radius = radius;
        cap.part = part;
        cap.joint = joint;
        cap.hand = hand;
      };

      // The head from the headset: its middle 8 cm behind the eyes, 10.5 cm round (MODWVR's 0.105)
      VrVector3 headMid = eyes.position - eyes.forward * (0.08f * u);
      add(headMid - eyes.up * (0.05f * u), headMid + eyes.up * (0.04f * u), 0.105f * u, 1, JHead, -1);

      // The trunk, the pelvis to the neck
      if (b.has[JNeck] && (hasPelvis || b.has[JSpine]))
        add(hasPelvis ? pelvis : b.pos[JSpine], b.pos[JNeck], 0.15f * u, 0, b.has[JSpine1] ? JSpine1 : JSpine, -1);

      // The arms: the upper arms always, each forearm with its hand (8 cm past the wrist) left out when it holds the weapon
      for (uint32_t side = 0; side < 2; side++) {
        uint32_t upper = side ? JRUpper : JLUpper, fore = side ? JRFore : JLFore, hand = side ? JRHand : JLHand;

        // 22/11 (3rd test): the palm, the drawn wrist to the controller's grip, 6 cm round
        if (g_palmHas[side] && finiteVec(g_palmWrist[side]) && finiteVec(g_palmGrip[side])) {
          if (g_seenLogs < 6) {
            g_seenLogs++;
            Logger::info(str::format("VR: Self-hit: the ", side ? "right" : "left", " hand cast against as drawn: the wrist ",
              vrLength(g_palmWrist[side] - eyes.position) / u, " m from the eyes, the palm to the grip ",
              vrLength(g_palmGrip[side] - g_palmWrist[side]) / u, " m; the bones put it ",
              b.has[hand] ? vrLength(b.pos[hand] - g_palmWrist[side]) / u : -1.0f, " m off"));
          }

          b.pos[hand] = g_palmGrip[side];
          b.has[hand] = true;
          add(g_palmWrist[side], g_palmGrip[side], 0.06f * u, side ? 6 : 4, b.node[hand] ? int32_t(hand) : int32_t(fore), int32_t(side));

          if (b.has[upper] && b.has[fore])
            add(b.pos[upper], b.pos[fore], 0.055f * u, side ? 5 : 3, int32_t(upper), -1);

          continue;
        }

        // 22/11: the hand where it is drawn (the renderer's), a 7 cm ball; the bones' guess only logged against it
        if (g_seenHas[side] && finiteVec(g_seenHand[side])) {
          if (g_seenLogs < 6) {
            g_seenLogs++;
            Logger::info(str::format("VR: Self-hit: the ", side ? "right" : "left", " hand cast against where it is drawn, ",
              vrLength(g_seenHand[side] - eyes.position) / u, " m from the eyes; the bones put it ",
              b.has[hand] ? vrLength(b.pos[hand] - g_seenHand[side]) / u : -1.0f, " m off that"));
          }

          b.pos[hand] = g_seenHand[side];
          b.has[hand] = true;
          add(g_seenHand[side], g_seenHand[side], 0.07f * u, side ? 6 : 4, b.node[hand] ? int32_t(hand) : int32_t(fore), int32_t(side));

          if (b.has[upper] && b.has[fore])
            add(b.pos[upper], b.pos[fore], 0.055f * u, side ? 5 : 3, int32_t(upper), -1);

          continue;
        }

        if (b.has[upper] && b.has[fore])
          add(b.pos[upper], b.pos[fore], 0.055f * u, side ? 5 : 3, int32_t(upper), -1);

        if (b.has[fore] && b.has[hand])
          add(b.pos[fore], b.pos[hand] + unitOr(b.pos[hand] - b.pos[fore], eyes.forward) * (0.08f * u), 0.045f * u, side ? 6 : 4,
            int32_t(fore), int32_t(side));
      }

      // The legs and the feet (15 cm ahead along the body's way)
      VrVector3 ahead = unitOr(VrVector3 { eyes.forward.x, eyes.forward.y, 0.0f }, VrVector3 { 0.0f, 1.0f, 0.0f });

      for (uint32_t side = 0; side < 2; side++) {
        uint32_t thigh = side ? JRThigh : JLThigh, calf = side ? JRCalf : JLCalf, foot = side ? JRFoot : JLFoot;
        int32_t first = side ? 10 : 7;

        if (b.has[thigh] && b.has[calf])
          add(b.pos[thigh], b.pos[calf], 0.08f * u, first, int32_t(thigh), -1);

        if (b.has[calf] && b.has[foot])
          add(b.pos[calf], b.pos[foot], 0.06f * u, first + 1, int32_t(calf), -1);

        if (b.has[foot])
          add(b.pos[foot], b.pos[foot] + ahead * (0.15f * u), 0.05f * u, first + 2, int32_t(foot), -1);
      }

      b.leftOnWeapon = leftOnWeapon;
      b.bothOnMelee  = bothOnMelee;
      b.valid = b.count >= 4;
      b.at = GetTickCount64();
    }

    if (b.valid != g_bodyWasValid && g_bodyLogs++ < 20)
      Logger::info(b.valid ? str::format("VR: Self-hit: our drawn body is cast against (", b.count, " capsules, the head from the headset)")
                           : std::string("VR: Self-hit: our body is not drawn (third person, a seat, a vehicle, a menu): our shots and blades pass through it"));

    g_bodyWasValid = b.valid;

    std::lock_guard<std::mutex> lock(g_bodyLock);
    g_body = std::move(b);
  }


  void vrSelfHitOnFrame() {
    // 22/11: our wounds (MODWVR's on the player): made on the skin drawn, kept on their bones, bleeding
    tendGore();

    {
      std::lock_guard<std::mutex> lock(g_queueLock);

      if (g_queue.empty())
        return;
    }

    // The main loop deals them when its hook is there (the AI threads not running then)
    if (!vrClimbEnsureLoop())
      drain();
  }


  void vrSelfHitOnMainLoop() {
    drain();
  }


  void vrSelfHitNpcBodyMap(bool on) {
    g_npcBodyMap = on;
    Logger::info(on ? "VR: Blood spray: the NPCs we shoot get MODWVR's body map: their holes, exits and runs painted over the game's own skinned blood decals (kept) (d3d9.vrNpcBodyMap)"
                    : "VR: Blood spray: the NPCs keep the game's blood decals; only MODWVR's spray and bleeding on them (d3d9.vrNpcBodyMap False)");
  }


  void vrSelfHitNoteNpcBody(uintptr_t actor, const uint8_t* hitData) {
    if (!g_gore || !g_npcBodyMap || !vrOptionsModwvrBlood() || !hitData || !actor || actor == playerRef()
     || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(hitData) + HitDataProjectile, 4) || !rd<uintptr_t>(reinterpret_cast<uintptr_t>(hitData), HitDataProjectile))
      return;

    uintptr_t root = rootOfActor(actor);

    if (!root)
      return;

    std::lock_guard<std::mutex> lock(g_npcMapLock);

    if (std::find(g_npcMapRoots.begin(), g_npcMapRoots.end(), root) == g_npcMapRoots.end()) {
      g_npcMapRoots.push_back(root);

      if (g_npcMapRoots.size() > 64)
        g_npcMapRoots.erase(g_npcMapRoots.begin());
    }
  }


  void vrSelfHitGoreMesh(bool mesh) {
    g_meshMode = mesh;
    Logger::info(mesh ? "VR: Self gore: MODWVR's MESH mode (its fallback with the body map off): each wound a model pressed on and pinned to the skin (d3d9.vrSelfGoreMesh)"
                      : "VR: Self gore: MODWVR's default: the wounds and their runs PAINTED into the body map, drawn over the skin (d3d9.vrSelfGoreMesh False)");
  }


  void vrSelfHitFirstPersonDrawn(uintptr_t root, const VrVector3& shift, const bool hasHand[2], const VrVector3 hand[2]) {
    if (!g_gore || !root || !finiteVec(shift) || !vrOptionsModwvrBlood())
      return;

    uintptr_t player = playerRef();

    if (!player || !VrGameMemory::readable(player + VrGame::PlayerFirstPersonRoot, 4) || rd<uintptr_t>(player, VrGame::PlayerFirstPersonRoot) != root)
      return;

    std::lock_guard<std::recursive_mutex> gore(g_goreLock);

    // once a frame (the model is updated once an eye)
    static ULONGLONG s_last = 0;
    ULONGLONG now = GetTickCount64();

    if (now - s_last < 4)
      return;

    s_last = now;
    bool any = !g_fpJobs.empty();

    for (const Wound& w : g_ours)
      any = any || w.fp;

    if (!any)
      return;

    g_fpShift = shift;
    tendOurs(true, root);

    if (g_fpJobs.empty())
      return;

    WoundJob j = g_fpJobs.front();
    g_fpJobs.erase(g_fpJobs.begin());

    if (now - j.made > WoundWithin)
      return;

    Place c;
    c.root  = root;
    c.fp    = true;
    c.shift = shift;
    c.soup.meshes = skinOf(root);
    proveFirstPersonPose(root, shift, hasHand, hand, j.shot ? "a shot's wound on the first-person arm" : "a blade's wound on the first-person arm");

    if (!c.soup.meshes.empty())
      makeWound(c, j);
  }


  // 05/12 night (perf-0512, d3d9.vrSelfHitWarmup): MODWVR's wound models read on the main menu (the first body frame paid 64-110 ms)
  // 05/12 round 5 (perf-0512): d3d9.vrGorePinGrid (default True)
  void vrSetGorePinGrid(bool on) {
    g_gorePinGrid = on;
    Logger::info(on ? "VR: Self gore: the wound's rim pinned through a grid across the hit's normal (d3d9.vrGorePinGrid; the same triangles as the full walk, 052153: the pin 11-31 ms a paint)"
                    : "VR: Self gore: the wound's rim pinned by the full walk (d3d9.vrGorePinGrid False)");
  }


  void vrSelfHitWarmup() {
    if (!g_selfHit || !g_gore || g_woundModelTried)
      return;

    auto from = std::chrono::steady_clock::now();
    bool ok = woundModelReady();
    Logger::info(str::format("VR: Main menu warm-up: the wound models read in ", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(),
      " ms (", ok ? "ready" : "not there", "; d3d9.vrSelfHitWarmup)"));
  }


  void vrSelfHitNpcGoreOnePerFrame(bool on) {
    g_npcGoreOnePerFrame = on;
    Logger::info(on ? "VR: Self gore: at most one NPC hit painted a frame (d3d9.vrNpcGoreOnePerFrame True; 2 before)"
                    : "VR: Self gore: up to two NPC hits painted a frame, as before (d3d9.vrNpcGoreOnePerFrame False)");
  }


  void vrSelfHitNoteShot(uint8_t* projectile, bool thrown) {
    if (!g_selfHit || !projectile || thrown)
      return;

    uintptr_t shot = reinterpret_cast<uintptr_t>(projectile);

    if (!VrGameMemory::readable(shot, VrGame::RefLocation + sizeof(VrVector3)))
      return;

    Body b = takeBody();

    if (!b.valid || GetTickCount64() - b.at > 250)
      return;

    VrVector3 muzzle = rd<VrVector3>(shot, VrGame::RefLocation);
    float pitch   = rd<float>(shot, VrGame::RefPitch);
    float heading = rd<float>(shot, VrGame::RefHeading);
    VrVector3 way = { std::sin(heading) * std::cos(pitch), std::cos(heading) * std::cos(pitch), -std::sin(pitch) };

    if (!std::isfinite(muzzle.x) || !std::isfinite(way.x))
      return;

    // The gun's hand (the nearest to the muzzle) and a hand on the gun never hit (MODWVR's +0x298 and 0x1020ef80)
    uint32_t off = 0;
    float dl = b.has[JLHand] ? vrLength(b.pos[JLHand] - muzzle) : 1e9f;
    float dr = b.has[JRHand] ? vrLength(b.pos[JRHand] - muzzle) : 1e9f;
    // 22/11: a hand ahead of the muzzle (the shot goes toward it) is not the one holding the gun
    bool leftAhead  = b.has[JLHand] && vrDot(b.pos[JLHand] - muzzle, way) > 0.0f;
    bool rightAhead = b.has[JRHand] && vrDot(b.pos[JRHand] - muzzle, way) > 0.0f;
    float gl = leftAhead ? 1e9f : dl, gr = rightAhead ? 1e9f : dr;

    if (gl < 1e8f || gr < 1e8f)
      off |= gl < gr ? 1u : 2u;

    if (b.leftOnWeapon)
      off = 3;

    // 23/11 (d3d9.vrAkimboLeftHand): the akimbo LEFT gun's shot: the left hand is its gun's hand
    if (vrAkimboLeftShotNow())
      off |= 1;

    if (dl < HandNearMuzzle * b.unit)
      off |= 1;

    if (dr < HandNearMuzzle * b.unit)
      off |= 2;

    VrVector3 end = muzzle + way * (ShotReach * b.unit);
    Met met = cast(b, muzzle, end, off);
    g_shotsCast++;

    // 22/11: the muzzle already in the head (the gun against the face: the cast starting inside comes into nothing) is a shot into it
    if (met.cap < 0) {
      for (uint32_t i = 0; i < b.count; i++) {
        if (b.caps[i].part == 1 && distanceToSegment(muzzle, b.caps[i].a, b.caps[i].b) <= b.caps[i].radius) {
          met.cap = int32_t(i);
          met.t   = 0.0f;
          break;
        }
      }
    }

    // 22/11 (diagnostics): a miss that passes near the head or a hand, why it was no hit
    if (met.cap < 0 && g_missLogs < 20) {
      for (uint32_t i = 0; i < b.count; i++) {
        const Capsule& c = b.caps[i];

        if (c.part != 1 && c.hand < 0)
          continue;

        VrVector3 mid = (c.a + c.b) * 0.5f;
        float along = std::max(0.0f, vrDot(mid - muzzle, way));
        float miss = vrLength(muzzle + way * along - mid) / b.unit;

        if (miss < 0.30f) {
          g_missLogs++;
          Logger::info(str::format("VR: Self-hit: a shot passed ", miss, " m from our ", partName(c.part), " (its radius ", c.radius / b.unit,
            " m, ", vrLength(mid - muzzle) / b.unit, " m from the muzzle", c.hand >= 0 && ((off >> c.hand) & 1) ? ", that hand left out: "
            + std::string(b.leftOnWeapon ? "it holds the gun" : "it is the gun's hand or at the muzzle") : std::string(), "): no hit"));
        }
      }
    }

    if (met.cap < 0) {
      if (g_shotsCast % 500 == 0)
        Logger::info(str::format("VR: Self-hit: ", g_shotsCast, " of our shots cast against our body, ", g_shotsMet, " met it"));
      return;
    }

    if (pvpMatch()) {
      if (logged(g_noteLogs, 5))
        Logger::info("VR: Self-hit: our shot meets our body but a PvP match runs: not dealt");
      return;
    }

    g_shotsMet++;
    const Capsule& c = b.caps[met.cap];
    Pending p;
    p.shot       = true;
    p.projectile = projectile;
    p.refId      = rd<uint32_t>(shot, VrGame::FormId);
    p.part       = c.part;
    p.at         = muzzle + (end - muzzle) * met.t;
    p.way        = way;
    p.metres     = met.t * ShotReach;
    p.what       = "shot";
    p.made       = GetTickCount64();
    p.goreBack   = std::max(0.5f, met.t * ShotReach * b.unit - 0.5f);
    goreOf(b, c, p.at, way, p);

    // Dealt on the main loop once the bullet is found alive again by its id; one the game's form table does not know is dealt
    // now, here on the game's thread inside its own shot (the bullet alive for sure), or not at all
    bool known = p.refId && reinterpret_cast<LookupFormFn>(VrGame::FormById)(p.refId) == shot;
    bool here  = GetCurrentThreadId() == g_mainThread;

    if (logged(g_noteLogs))
      Logger::info(str::format("VR: Self-hit: our own shot meets our ", partName(c.part), " ", p.metres, " m from the muzzle",
        c.part == 1 ? " (THE HEAD)" : "", met.t <= 0.0f ? " (the muzzle in it)" : "", here ? ": dealt now (the game's thread, the bullet alive)"
        : known ? ": not the game's thread, dealt on the main loop"
        : ": its bullet is not in the game's form table and this is not the game's thread: not dealt"));

    // 22/11 (the log: queued, every bullet "was gone" by the main loop: a hitscan bullet lives within its frame): dealt at once on
    // the game's thread; queued only when this is not that thread
    if (here) {
      if (ready(p, playerRef()))
        dealNow(p, playerRef());
    } else if (known) {
      queue(std::move(p));
    }
  }


  bool vrSelfHitMelee(const VrSegment& from, const VrSegment& to, bool power, float speed, uint64_t bladeSince,
      const char* kind) {
    if (!g_selfHit)
      return false;

    uint64_t now = GetTickCount64();

    if (now - g_lastBlow < BlowEvery)
      return false;

    // 22/11: a fast swing, or a stab: the blade pushed along its own way (its tip ahead) at least SelfStabSpeed
    bool stab = false;

    if (speed < SelfSwingSpeed) {
      VrVector3 blade = to.b - to.a, moved = to.b - from.b;
      float bl = vrLength(blade), ml = vrLength(moved);
      stab = speed >= SelfStabSpeed && bl > 1e-4f && ml > 1e-4f && vrDot(blade, moved) / (bl * ml) >= SelfStabAlong;

      if (!stab)
        return false;
    }

    Body b = takeBody();

    if (!b.valid || now - b.at > 250)
      return false;

    // The hand holding the blade (the right; both for a two-handed one) never hit
    uint32_t off = b.bothOnMelee ? 3u : 2u;

    // Five points along the blade, each from where it was to where it is: the first that comes into our body
    Met best;
    VrVector3 bestFrom, bestTo;

    for (uint32_t k = 0; k < 5; k++) {
      float f = float(k) / 4.0f;
      VrVector3 p0 = from.a + (from.b - from.a) * f;
      VrVector3 p1 = to.a + (to.b - to.a) * f;
      Met m = cast(b, p0, p1, off);

      if (m.cap >= 0 && m.t < best.t) {
        best = m;
        bestFrom = p0;
        bestTo = p1;
      }
    }

    if (best.cap < 0)
      return false;

    const Capsule& c = b.caps[best.cap];

    // Just drawn (from a holster, passed from the other hand): no blow on us yet (MODWVR: none while the weapon is holstered)
    if (!bladeSince || now - bladeSince < BladeSettle) {
      if (logged(g_meleeLogs, 10))
        Logger::info(str::format("VR: Self-hit: the blade met our ", partName(c.part), " ", bladeSince ? now - bladeSince : 0,
          " ms after it came to the hand (", BladeSettle, " needed): no blow"));
      return false;
    }

    if (pvpMatch())
      return false;

    VrVector3 way = unitOr(bestTo - bestFrom, VrVector3 { 0.0f, 1.0f, 0.0f });
    Pending p;
    p.part  = c.part;
    p.at    = bestFrom + (bestTo - bestFrom) * best.t;
    p.way   = way;
    p.power = power;
    p.what  = kind ? kind : "blade";
    p.made  = now;
    p.goreBack = std::max(0.5f, best.t * vrLength(bestTo - bestFrom));
    goreOf(b, c, p.at, way, p);
    g_lastBlow = now;

    if (logged(g_meleeLogs))
      Logger::info(str::format("VR: Self-hit: our ", p.what, " at ", speed, " m/s meets our ", partName(c.part), power ? " (a power attack)" : "",
        stab ? " (a stab along the blade)" : "", ": dealt on the main loop"));

    queue(std::move(p));
    return true;
  }


  void vrSelfHitGoreOnHit(uintptr_t actor, const uint8_t* hitData) {
    if (!g_gore || !hitData || !vrOptionsModwvrBlood())
      return;

    uintptr_t player = playerRef();
    uintptr_t hit = reinterpret_cast<uintptr_t>(hitData);

    if (!player || !VrGameMemory::readable(hit, VrGame::HitDirection + sizeof(VrVector3)))
      return;

    uintptr_t target = rd<uintptr_t>(hit, VrGame::HitTarget);

    // 23/11: MODWVR's bleeding on an NPC shot (queued for the frame's step)
    if ((target ? target : actor) != player) {
      if (g_woundModel)
        npcHit(target ? target : actor, hit);

      return;
    }

    if (!VrGameMemory::readable(player + RefRenderState, 4))
      return;

    uintptr_t state = rd<uintptr_t>(player, RefRenderState);
    uintptr_t root  = state && VrGameMemory::readable(state + RenderStateRoot, 4) ? rd<uintptr_t>(state, RenderStateRoot) : 0;

    if (!root)
      return;

    // 22/11 (user: the hole and its blood on the hand seen, as MODWVR's): a shot's hole or a blade's cut is our wound model on the
    // skin drawn, made by the frame's step (its first frame reads the model); without the model, as before
    {
      bool      shotHit   = rd<uintptr_t>(hit, HitDataProjectile) != 0;
      uintptr_t weaponHit = rd<uintptr_t>(hit, VrGame::HitWeapon);
      int32_t   impactHit = weaponHit ? vrMeleeImpactKindOf(reinterpret_cast<const uint8_t*>(weaponHit)) : 1;

      if ((shotHit || impactHit != 1) && g_woundModel && queueWound(hit, shotHit, weaponHit))
        return;
    }

    // Our own hit: the bone and place it met on the drawn body, as the game poses that bone now; another's: where the game put it
    bool ours = g_armed.active && g_armed.consumed && g_armed.p.goreNode;

    // 22/11: a first-person bone (the arms seen) is drawn at the origin, not in the world: vr_wounds cannot draw on it
    if (ours) {
      uintptr_t player0 = playerRef();
      uintptr_t first = player0 && VrGameMemory::readable(player0 + VrGame::PlayerFirstPersonRoot, 4) ? rd<uintptr_t>(player0, VrGame::PlayerFirstPersonRoot) : 0;

      if (underRoot(g_armed.p.goreNode, first)) {
        if (logged(g_goreLogs))
          Logger::info("VR: Self gore: our own hit on the first-person arm seen: no wound without our wound model");
        return;
      }
    }
    uintptr_t bone = 0;
    VrVector3 at, into;

    if (ours) {
      bone = g_armed.p.goreNode;

      if (!VrGameMemory::readable(bone, VrGame::ObjectWorldTranslation + sizeof(VrVector3)))
        return;

      VrGameRotation r = rd<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
      at   = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation) + r * g_armed.p.goreLocal;
      into = r * g_armed.p.goreInto;
    } else {
      at = rd<VrVector3>(hit, VrGame::HitLocation);

      if (!std::isfinite(at.x) || (at.x == 0.0f && at.y == 0.0f && at.z == 0.0f))
        return;

      VrVector3 axisAt;
      bone = nearestBone(root, at, axisAt);
      into = unitOr(rd<VrVector3>(hit, VrGame::HitDirection), unitOr(axisAt - at, VrVector3 { 0.0f, 0.0f, -1.0f }));
    }

    const char* name = bone ? rd<const char*>(bone, VrGame::ObjectName) : nullptr;

    // Not on the head nor the neck (not drawn in the first person: a wound there would float before the eyes), nor the hands (the
    // body's shrunk into the layer's own)
    if (!name || std::strstr(name, "Head") || std::strstr(name, "Neck") || std::strstr(name, "Hand") || std::strstr(name, "Finger")
     || std::strstr(name, "Thumb") || std::strstr(name, "Camera"))
      return;

    bool shot = rd<uintptr_t>(hit, HitDataProjectile) != 0;
    uintptr_t weapon = rd<uintptr_t>(hit, VrGame::HitWeapon);
    int32_t impact = weapon ? vrMeleeImpactKindOf(reinterpret_cast<const uint8_t*>(weapon)) : 1;
    const char* kind = shot ? "a bullet's hole" : impact == 1 ? "a bruise" : "a cut";
    VrVector3 across = std::fabs(into.z) < 0.9f ? VrVector3 { 0.0f, 0.0f, 1.0f } : VrVector3 { 1.0f, 0.0f, 0.0f };
    bool bleeds = true;

    if (shot) {
      vrWoundAdd(player, bone, at, into, across, 0.008f, 1.0f);
    } else if (impact == 1) {
      vrBruiseAdd(player, bone, at, into, 0.05f, 0.45f);
      bleeds = false;
    } else {
      vrWoundAdd(player, bone, at, into, ours ? g_armed.p.way : rd<VrVector3>(hit, VrGame::HitDirection), 0.010f, 2.5f);
    }

    uintptr_t cell = rd<uintptr_t>(player, RefParentCell);

    if (bleeds && cell)
      reinterpret_cast<TempEffectFn>(TempEffectCreate)(cell, 1.5f, SpurtModel, 0.0f, 0.0f, 0.0f, at.x, at.y, at.z, 1.0f, 7, bone);

    if (logged(g_goreLogs))
      Logger::info(str::format("VR: Self gore: ", kind, " on our '", name, "'", bleeds && cell ? ", its blood sprayed" : "",
        ours ? " (our own hit)" : " (a hit on us)"));
  }

}
