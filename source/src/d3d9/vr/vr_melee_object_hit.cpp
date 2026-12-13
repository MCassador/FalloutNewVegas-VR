#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_melee_object_hit.h"

// 26/11: port of upstream v0.11's VrMeleeObjectHit (c59e0974d, 19f32a314), see the header. Left out: upstream's VrBareHand (hiding
// the drawn weapon from a bare fist): our fists strike only unarmed (no weapon, or one worn on the fist), where the game's weapon is
// already the fist's. Checked in the running game's decrypted image (fnv-re\FalloutNV.mem): ObjectHit's 16 first bytes, and its calls
// 0x008AE7E2 -> 0x008AFF80 (Actor::GetEyeVector) and 0x008AEBCD -> 0x008A5340 (the weapon's position); nothing of ours or NVCoop's
// hooks them.

namespace dxvk {

  namespace {

    constexpr uintptr_t ActorObjectHit          = 0x008AE660;
    constexpr uint8_t   ActorObjectHitPrologue[] = { 0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04 };
    constexpr uintptr_t ActorGetEyeVector       = 0x008AFF80;
    constexpr uintptr_t ObjectHitEyeCallSite    = 0x008AE7E2;
    constexpr uintptr_t ActorGetWeaponPosition  = 0x008A5340;
    constexpr uintptr_t ObjectHitWeaponCallSite = 0x008AEBCD;
    constexpr uintptr_t ProcessWeaponLastPosSlot = 0x460;

    using ObjectHitFn       = bool (__fastcall*)(uint8_t* actor, void* unused, uint32_t power);
    using EyeVectorFn       = void (__fastcall*)(uint8_t* actor, void* unused, VrVector3* position, VrVector3* direction, uint32_t thirdPerson);
    using WeaponPositionFn  = VrVector3* (__fastcall*)(uint8_t* actor, void* unused, VrVector3* out, uint32_t unknown);
    using WeaponLastPosFn   = const VrVector3* (__fastcall*)(uint8_t* process, void* unused);
    using Get3DFn           = uint8_t* (__fastcall*)(uint8_t* ref, void* unused);
    using GetPartFn         = uint8_t* (__fastcall*)(uint8_t* object, void* unused);
    using IsActorFn         = bool (__fastcall*)(uint8_t* ref, void* unused);
    using PickConstructFn   = void* (__fastcall*)(void* pick, void* unused);
    using PickSetFilterFn   = void (__fastcall*)(void* pick, void* unused, uint32_t filter);
    using PickSetPointFn    = void (__fastcall*)(void* pick, void* unused, const VrVector3* point);
    using PickObjectFn      = bool (__fastcall*)(uint8_t* world, void* unused, void* pick);
    using PickGetBodyFn     = uint8_t* (__fastcall*)(void* pick, void* unused);
    using GetFilterFn       = uint32_t* (__fastcall*)(uint8_t* actor, void* unused, uint32_t* filter);
    using ObjectForBodyFn   = uint8_t* (__cdecl*)(uint8_t* body);
    using FindReferenceFn   = uint8_t* (__cdecl*)(uint8_t* object);

    constexpr float    CastBack       = 8.0f;    // game units before the point met
    constexpr float    MotionLength   = 10.0f;   // the game only takes its direction
    constexpr float    RehitTime      = 1.0f / 3.0f;
    constexpr uint32_t StrikerCount   = 2;
    constexpr uint32_t MaxLoggedHits  = 100;

    struct Strike {
      VrSegment   from;
      VrSegment   to;
      bool        power    = false;
      bool        pending  = false;
      const void* lastBody = nullptr;
      float       lastAge  = 0.0f;
    };

    bool      g_enabled   = true;
    bool      g_installed = false;
    bool      g_running   = false;
    VrVector3 g_eye       = { };
    VrVector3 g_direction = { };
    uint32_t  g_logs      = 0;
    Strike    g_strikes[StrikerCount];
    std::chrono::steady_clock::time_point g_last;

    template<typename T>
    T readField(const uint8_t* base, uintptr_t offset) {
      T value;
      std::memcpy(&value, base + offset, sizeof(value));
      return value;
    }

    template<typename Fn>
    Fn virtualFunction(const void* object, uintptr_t slot) {
      auto vtable = *reinterpret_cast<const uintptr_t* const*>(object);
      return reinterpret_cast<Fn>(vtable[slot / sizeof(uintptr_t)]);
    }

    std::string hexId(uint32_t id) {
      char text[16];
      std::snprintf(text, sizeof(text), "%08X", id);
      return text;
    }

    VrVector3 vectorToNode(const uint8_t* node, const VrVector3& v) {
      float m[9];
      std::memcpy(m, node + VrGame::ObjectWorldRotation, sizeof(m));
      float scale = readField<float>(node, VrGame::ObjectWorldScale);
      float inverse = scale > 0.0f ? 1.0f / scale : 1.0f;

      return VrVector3 {
        (m[0] * v.x + m[3] * v.y + m[6] * v.z) * inverse,
        (m[1] * v.x + m[4] * v.y + m[7] * v.z) * inverse,
        (m[2] * v.x + m[5] * v.y + m[8] * v.z) * inverse };
    }

    void __fastcall eyeVectorHook(uint8_t* actor, void* unused, VrVector3* position, VrVector3* direction, uint32_t thirdPerson) {
      if (g_running) {
        *position  = g_eye;
        *direction = g_direction;
        return;
      }

      reinterpret_cast<EyeVectorFn>(ActorGetEyeVector)(actor, nullptr, position, direction, thirdPerson);
    }

    VrVector3* __fastcall weaponPositionHook(uint8_t* actor, void* unused, VrVector3* out, uint32_t unknown) {
      // ObjectHit pushes along the weapon's motion, from its last position to this one, both in the frame of the actor's root
      if (g_running) {
        uint8_t* process = readField<uint8_t*>(actor, VrGame::ActorProcess);
        uint8_t* root    = virtualFunction<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
        const VrVector3* last = process && root
          ? virtualFunction<WeaponLastPosFn>(process, ProcessWeaponLastPosSlot)(process, nullptr) : nullptr;

        if (last) {
          VrVector3 local = vectorToNode(root, g_direction * MotionLength);
          *out = { last->x + local.x, last->y + local.y, last->z + local.z };
          return out;
        }
      }

      return reinterpret_cast<WeaponPositionFn>(ActorGetWeaponPosition)(actor, nullptr, out, unknown);
    }

    bool cast(uint8_t* player, Strike& strike) {
      uint8_t* cell  = reinterpret_cast<GetPartFn>(VrGame::RefGetParentCell)(player, nullptr);
      uint8_t* world = cell ? reinterpret_cast<GetPartFn>(VrGame::CellGetWorld)(cell, nullptr) : nullptr;

      if (!world)
        return false;

      uint32_t playerFilter = 0;
      reinterpret_cast<GetFilterFn>(VrGame::GetCollisionFilter)(player, nullptr, &playerFilter);

      // The grab's rays: the item pick layer, in the player's group (the player and what the hands hold skipped)
      uint32_t group     = playerFilter >> VrGame::FilterGroupShift;
      uint32_t rayFilter = (group << VrGame::FilterGroupShift) | VrGame::LayerItemPick;

      VrVector3 fromMiddle = (strike.from.a + strike.from.b) * 0.5f;
      VrVector3 toMiddle   = (strike.to.a + strike.to.b) * 0.5f;

      const VrSegment rays[] = {
        { strike.from.b, strike.to.b },
        { fromMiddle, toMiddle },
        { strike.to.a, strike.to.b } };

      for (const VrSegment& ray : rays) {
        alignas(16) uint8_t pick[VrGame::PickDataSize];
        VrVector3 length = ray.b - ray.a;

        if (vrLength(length) <= 0.0f)
          continue;

        reinterpret_cast<PickConstructFn>(VrGame::PickDataConstruct)(pick, nullptr);
        reinterpret_cast<PickSetFilterFn>(VrGame::PickDataSetFilter)(pick, nullptr, rayFilter);
        reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetFrom)(pick, nullptr, &ray.a);
        reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetLength)(pick, nullptr, &length);

        if (!virtualFunction<PickObjectFn>(world, VrGame::WorldPickObjectSlot)(world, nullptr, pick))
          continue;

        uint8_t* body = reinterpret_cast<PickGetBodyFn>(VrGame::PickDataGetRigidBody)(pick, nullptr);

        if (!body)
          continue;

        // Actors (living or dead) are ours elsewhere
        uint8_t* object = reinterpret_cast<ObjectForBodyFn>(VrGame::CollisionObjectForBody)(body);
        uint8_t* scene  = object ? readField<uint8_t*>(object, VrGame::CollisionSceneObject) : nullptr;
        uint8_t* ref    = scene ? reinterpret_cast<FindReferenceFn>(VrGame::FindReferenceFor3D)(scene) : nullptr;

        if (ref && virtualFunction<IsActorFn>(ref, VrGame::RefIsActorSlot)(ref, nullptr))
          return false;

        if (body == strike.lastBody && strike.lastAge < RehitTime)
          return false;

        VrVector3 point  = ray.a + length * readField<float>(pick, VrGame::PickDataHitFraction);
        VrVector3 motion = strike.to.b - strike.from.b;

        if (vrLength(motion) <= 0.0f)
          motion = strike.to.b - strike.to.a;

        g_direction = motion * (1.0f / vrLength(motion));
        g_eye       = point - g_direction * CastBack;

        g_running = true;
        bool hit = reinterpret_cast<ObjectHitFn>(ActorObjectHit)(player, nullptr, strike.power ? 1 : 0);
        g_running = false;

        strike.lastBody = body;
        strike.lastAge  = 0.0f;

        if (g_logs < MaxLoggedHits) {
          g_logs++;
          Logger::info(str::format("VR: Melee hits objects: the swing met ", ref ? hexId(readField<uint32_t>(ref, VrGame::FormId)) : std::string("the world"),
            ", the game's object hit ", hit ? "struck it" : "missed it", strike.power ? " (power attack)" : ""));
        }

        return true;
      }

      return false;
    }

  }


  void vrMeleeObjectHitInstall(bool on) {
    g_enabled = on;

    if (!on) {
      Logger::info("VR: Melee hits objects off (d3d9.vrMeleeHitsObjects False)");
      return;
    }

    bool found = VrGameMemory::matches(ActorObjectHit, ActorObjectHitPrologue, sizeof(ActorObjectHitPrologue))
      && VrGameMemory::matches(VrGame::PickDataConstruct, VrGame::PickDataConstructPrologue, sizeof(VrGame::PickDataConstructPrologue))
      && VrGameMemory::callsTo(ObjectHitEyeCallSite, ActorGetEyeVector)
      && VrGameMemory::callsTo(ObjectHitWeaponCallSite, ActorGetWeaponPosition);

    g_installed = found
      && VrGameMemory::redirectCall(ObjectHitEyeCallSite, ActorGetEyeVector, reinterpret_cast<const void*>(&eyeVectorHook))
      && VrGameMemory::redirectCall(ObjectHitWeaponCallSite, ActorGetWeaponPosition, reinterpret_cast<const void*>(&weaponPositionHook));

    Logger::info(g_installed
      ? "VR: Melee hits objects (d3d9.vrMeleeHitsObjects): swung melee weapons and fists that touch no actor push bottles and clutter with the game's own object hit (sound, mark, OnHit)"
      : "VR: Melee hits objects: the game's object hit was not found (another executable or a plugin's hook), the swings pass through objects");
  }


  void vrMeleeObjectStrike(uint32_t striker, const VrSegment& from, const VrSegment& to, bool power) {
    if (!g_installed || striker >= StrikerCount)
      return;

    Strike& s = g_strikes[striker];
    s.from    = from;
    s.to      = to;
    s.power   = power;
    s.pending = true;
  }


  void vrMeleeObjectHitOnMainLoop() {
    if (!g_installed)
      return;

    auto now = std::chrono::steady_clock::now();
    float dt = g_last.time_since_epoch().count() ? std::min(std::chrono::duration<float>(now - g_last).count(), 1.0f) : 0.0f;
    g_last = now;

    uint8_t* player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);
    bool loading = *reinterpret_cast<const uintptr_t*>(VrGame::LoadingMenu) != 0;

    for (Strike& s : g_strikes) {
      s.lastAge += dt;

      if (s.pending && player && !loading)
        cast(player, s);

      s.pending = false;
    }
  }

}
