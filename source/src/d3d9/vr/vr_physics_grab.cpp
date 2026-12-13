#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_crash_log.h"
#include "vr_filthy_snacks.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_physics_grab.h"
#include "vr_magazine_drop.h"
#include "vr_melee.h"
#include "vr_melee_swing.h"
#include "vr_npc_touch.h"
#include "vr_net.h"
#include "vr_net_give.h"
#include "vr_game_nodes.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  namespace {

    // PlayerCharacter::HandlePhysicsGrab, __thiscall with the frame time
    using HandlePhysicsGrabFn = void (__fastcall*)(uint8_t* player, void* unused, float dt);

    // PlayerCharacter::ForceGrenadeHold, __thiscall
    using ForceGrenadeHoldFn  = void (__fastcall*)(uint8_t* player, void* unused);

    using PickConstructFn    = void* (__fastcall*)(void* pick, void* unused);
    using PickSetFilterFn    = void (__fastcall*)(void* pick, void* unused, uint32_t filter);
    using PickSetPointFn     = void (__fastcall*)(void* pick, void* unused, const VrVector3* point);
    using PickObjectFn       = bool (__fastcall*)(uint8_t* world, void* unused, void* pick);
    using PickGetBodyFn      = uint8_t* (__fastcall*)(void* pick, void* unused);
    using GetFilterFn        = uint32_t* (__fastcall*)(uint8_t* actor, void* unused, uint32_t* filter);
    using ObjectForBodyFn    = uint8_t* (__cdecl*)(uint8_t* body);
    using FindReferenceFn    = uint8_t* (__cdecl*)(uint8_t* object);
    using GetPartFn          = uint8_t* (__fastcall*)(uint8_t* object, void* unused);
    using IsActorFn          = bool (__fastcall*)(uint8_t* ref, void* unused);
    using IsDeadFn           = uint32_t (__fastcall*)(uint8_t* actor, void* unused, uint32_t unknown);
    using ActivateFn         = void (__fastcall*)(uint8_t* body, void* unused);
    using UpdateFilterFn     = void (__fastcall*)(uint8_t* world, void* unused, uint8_t* entity,
                                                  int32_t mode, int32_t collections);
    using SpringInfoFn       = void* (__fastcall*)(void* info, void* unused);
    using NiNewFn            = void* (__cdecl*)(size_t size);
    using SpringConstructFn  = void* (__fastcall*)(void* spring, void* unused, const void* info);
    using SpringAssignFn     = void* (__fastcall*)(void** pointer, void* unused, void* spring);
    using SpringAddFn        = bool (__fastcall*)(void* spring, void* unused, uint8_t* world);
    using SpringRemoveFn     = bool (__fastcall*)(void* spring, void* unused);
    using SpringSetTargetFn  = void (__fastcall*)(void* spring, void* unused, const VrVector3* target);
    using SetActionFlagFn    = bool (__cdecl*)(void* form, void* extraData, uint32_t flag);
    using AddChangeFn        = void (__fastcall*)(uint8_t* ref, void* unused, uint32_t change);
    using NotifyGuardsFn     = void (__fastcall*)(void* extraData, void* unused, uint8_t* ref, uint8_t* player);
    using RemoveExtraFn      = void (__fastcall*)(void* extraData, void* unused, uint8_t type);
    using FormByIdFn         = uint8_t* (__cdecl*)(uint32_t id);
    using RefActivateFn      = bool (__fastcall*)(uint8_t* ref, void* unused, uint8_t* actor, bool flag, void* object, int32_t count);
    using GetActivateRefFn   = uint8_t* (__cdecl*)();
    using Get3DFn            = uint8_t* (__fastcall*)(uint8_t* ref, void* unused);
    using FindCollisionFn    = uint8_t* (__cdecl*)(uint8_t* object);
    using SetVelocityFn      = void (__fastcall*)(uint8_t* body, void* unused, const float* velocity);
    using SpringCallbackFn   = void (__cdecl*)(uint8_t* action, const uint8_t* stepInfo, const void* impulse);

    static_assert(sizeof(VrVector3) == 12, "The game's NiPoint3 is three floats");

    VrPhysicsGrab* g_physicsGrab = nullptr;

    // How far around the grip's centre the hand touches what it holds
    // 31/10 (user: a body on the ground hard to take, by its joints too): as the NPC touch's grip (18 cm)
    constexpr float ProbeRadius = 0.18f * VrGameUnitsPerMetre;

    // The game's grab lets go when the held point is this far from where
    // it belongs (findings/grab.md §2)
    constexpr float MaxStretch = 96.0f;
    // 28/10: a corpse's part held this far from the hand's centre at most (m)
    constexpr float CorpseInPalm = 0.04f;
    // 29/10 (user: things out of the fingers): an object's point touched drawn into the palm, this far at most (m)
    constexpr float ObjectInPalm = 0.03f;
    // 29/10 (user: the hand stretched to what it holds): the drawn hand this far at most from its controller (m)
    constexpr float MaxHandOnObject = 0.04f;
    constexpr float MaxHandOnCorpse = 0.10f;
    // 31/10: a body handed over from a hand holding him (he died, a part of him cut off) taken only this near the hand
    // (game units)
    constexpr float CorpseOfferedReach = 0.45f * VrGameUnitsPerMetre;
    // 29/10 (user: walking, heavy and stretched): the hand's force this many times more at this speed (m/s) and over
    constexpr float WalkForce      = 3.0f;
    constexpr float WalkForceSpeed = 1.5f;
    // 28/10 (user: holding him dead, his body heavy): a corpse's part held as this much (kg) at least; a part impaled
    // has its centre this far back along the blade from its tip (m)
    // 28/10 (user: holding him dead he still falls to the ground and lets go; drag the dead where I want): 8 (25 could
    // not lift him by his chest, his whole ragdoll hanging from it, and he fell away past MaxStretch)
    // 28/10 (user: a little lighter, then, print: too light, stiff, no dead body's floppiness, limbs pulled out of
    // joint): 7 (was 8, then 5)
    constexpr float CorpseFeel   = 7.0f;
    // 28/10: a corpse's held body only (the rest of it left to the game's ragdoll, floppy): its speed taken this share
    // of the way to the hand's each update, its gap closed this share as fast as a part's
    constexpr float CorpseFollow  = 0.4f;
    constexpr float CorpseClosing = 0.2f;
    // A corpse let go only this far from the hand (game units, 3 m): held as long as the grip is
    constexpr float CorpseStretch = 3.0f * VrGameUnitsPerMetre;
    // 05/11 (user, a print: killed, held and pulled, the hand far from him, dragging him from afar): the part held weighed a
    // few kilos against his whole body on its joints: the joints won and it lagged behind the hand. Held, it weighs this much
    // (kg), and goes with the hand: his joints bring the rest, which hangs and drags as it is. His gap closed this share an
    // update, at most this fast (m/s)
    constexpr uintptr_t HeldBodyLinearDamping  = 0x194;
    constexpr uintptr_t HeldBodyAngularDamping = 0x198;
    constexpr float CorpseHeldKg      = 60.0f;
    constexpr float CorpseHeldClosing = 0.35f;
    constexpr float CorpseHeldFastest = 3.0f;
    // 28/10 (user: as the hand moves in, a centimetre, two, as in real life): the blade goes in as far as it is pushed
    constexpr float ImpaleSink   = 1.0f;
    // 28/10: pulled this far off the blade by the other hand (m) it comes off; a part's turn brought back over this (s),
    // at most this fast (radians a second)
    constexpr float ImpaleTear   = 0.25f;
    // 28/10: drawn this far off the tip (m), it comes off the blade
    constexpr float ImpaleOff    = 0.05f;
    constexpr float TurnBackTime = 0.05f;
    constexpr float TurnBackMost = 15.0f;
    // hkpMotion's angular velocity in the body (its motion at +0xE0: the transform +0x10, the inverse mass the .w of
    // +0xC0, then the linear and the angular velocities)
    constexpr uintptr_t BodyAngularVelocity = 0x1C0;
    constexpr uintptr_t BodyLinearVelocity  = 0x1B0;
    // 28/10: a part on the blade closes its gap to it at most this fast (m/s)
    constexpr float ImpaleFastest = 6.0f;
    constexpr float ImpaleMost   = 0.12f;
    // 28/10: a part cut off held by its centre this far below the hand and ahead of it (m)
    constexpr float CutPartBelow = 0.13f;
    constexpr float CutPartAhead = 0.03f;

    // 11/11 (co-op, the other game's parts cut off): farther than this (m) from where his game has it, put there at once;
    // lying, eased there at this rate (1/s) and at most this fast (m/s); moving (his hand, thrown), its gap closed in an
    // update, at most this fast (m/s, rad/s)
    constexpr float PieceJump          = 1.5f;
    constexpr float PieceSettleRate    = 5.0f;
    constexpr float PieceSettleFastest = 2.0f;
    constexpr float PieceFastest       = 15.0f;
    constexpr float PieceFastestSpin   = 30.0f;

    // A body let go of collides with the player again once its centre is
    // this far from the player, horizontally
    constexpr float ClearDistance = 0.6f * VrGameUnitsPerMetre;

    // Factor on a held body's velocities at each Havok step. The game's
    // grab takes 0.75, which a spring can only make up for up to a slow
    // walk (findings/grab.md §10); this still stops a body held by one
    // point from swinging within a fraction of a second.
    constexpr float ObjectDamping = 0.9f;

    // The spring's target is set from the hand of the frame drawn last,
    // placed for the player of the frame before, and the step after the
    // target is set moves the player again
    constexpr float StaleFrames = 2.0f;

    // How often the lead is logged while the player moves
    constexpr float LeadLogInterval = 5.0f;
    constexpr float LeadLogMinSpeed = 1.0f * VrGameUnitsPerMetre;

    // Fastest a hand turns a body of up to VrGrabLightMass, in radians per
    // second squared: a quick turn of the wrist
    constexpr float MaxTurnAcceleration = 300.0f;

    // Largest turn of the drawn palm towards the point a hand touched
    constexpr float MaxPalmTurn = 0.6f;

    constexpr uint32_t MaxLoggedGrabs  = 50;
    constexpr uint32_t MaxLoggedMisses = 20;
    constexpr uint32_t MaxLoggedLosses = 20;
    constexpr uint32_t MaxLoggedLeads  = 10;
    constexpr uint32_t MaxLoggedFits   = 20;
    constexpr uint32_t MaxLoggedStores = 20;
    // 13/11: MODWVR's palm placement and throw (VrGrabModwvrSettings)
    constexpr uint32_t MaxLoggedPalms  = 40;
    constexpr uint32_t MaxLoggedThrows = 30;

    template<typename T>
    T readField(const uint8_t* base, uintptr_t offset) {
      T value;
      std::memcpy(&value, base + offset, sizeof(value));
      return value;
    }

    template<typename T>
    void writeField(uint8_t* base, uintptr_t offset, const T& value) {
      std::memcpy(base + offset, &value, sizeof(value));
    }

    template<typename Fn>
    Fn virtualFunction(const void* object, uintptr_t slot) {
      auto vtable = *reinterpret_cast<const uintptr_t* const*>(object);
      return reinterpret_cast<Fn>(vtable[slot / sizeof(uintptr_t)]);
    }

    float settingFloat(uintptr_t setting) {
      return readField<float>(reinterpret_cast<const uint8_t*>(setting), VrGame::SettingValue);
    }

    float havokScale() {
      return *reinterpret_cast<const float*>(VrGame::HavokScale);
    }

    uint8_t* havokWorld(const uint8_t* object) {
      return readField<uint8_t*>(object, VrGame::HavokObjectWorld);
    }

    /**
     * \brief The Havok action of a bhkMouseSpringAction
     */
    uint8_t* springAction(void* spring) {
      return readField<uint8_t*>(static_cast<const uint8_t*>(spring), VrGame::RefObjectHavok);
    }

    /**
     * \brief The hkpWorld of a reference's cell, or \c nullptr
     */
    uint8_t* referenceWorld(uint8_t* ref, uint8_t** bhkWorld) {
      uint8_t* cell = reinterpret_cast<GetPartFn>(VrGame::RefGetParentCell)(ref, nullptr);
      uint8_t* world = cell ? reinterpret_cast<GetPartFn>(VrGame::CellGetWorld)(cell, nullptr) : nullptr;

      if (bhkWorld)
        *bhkWorld = world;

      return world ? readField<uint8_t*>(world, VrGame::RefObjectHavok) : nullptr;
    }

    /**
     * \brief A point of a body's frame in the world, both in Havok units
     */
    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 bodyPointToWorld(const uint8_t* body, const VrVector3& local) {
      VrVector3 column[3];

      for (uint32_t i = 0; i < 3; i++)
        column[i] = readField<VrVector3>(body, VrGame::BodyRotation + 0x10 * i);

      return readField<VrVector3>(body, VrGame::BodyPosition)
        + column[0] * local.x + column[1] * local.y + column[2] * local.z;
    }

    /**
     * \brief A point of the world in a body's frame, both in Havok units
     */
    VrVector3 bodyPointFromWorld(const uint8_t* body, const VrVector3& world) {
      VrVector3 offset = world - readField<VrVector3>(body, VrGame::BodyPosition);
      VrVector3 local;
      local.x = vrDot(readField<VrVector3>(body, VrGame::BodyRotation + 0x00), offset);
      local.y = vrDot(readField<VrVector3>(body, VrGame::BodyRotation + 0x10), offset);
      local.z = vrDot(readField<VrVector3>(body, VrGame::BodyRotation + 0x20), offset);
      return local;
    }

    void writeVector4(uint8_t* base, uintptr_t offset, const VrVector3& v) {
      const float values[4] = { v.x, v.y, v.z, 0.0f };
      std::memcpy(base + offset, values, sizeof(values));
    }

    void updateFilter(uint8_t* body, uint32_t filter) {
      writeField(body, VrGame::BodyFilter, filter);

      if (uint8_t* world = havokWorld(body))
        reinterpret_cast<UpdateFilterFn>(VrGame::WorldUpdateFilter)(world, nullptr, body, 0, 1);
    }

    void releaseSpring(void*& spring) {
      reinterpret_cast<SpringAssignFn>(VrGame::SpringAssign)(&spring, nullptr, nullptr);
    }

    VrGrabFrame bodyFrame(const uint8_t* body) {
      return {
        readField<VrVector3>(body, VrGame::BodyRotation + 0x00),
        readField<VrVector3>(body, VrGame::BodyRotation + 0x10),
        readField<VrVector3>(body, VrGame::BodyRotation + 0x20) };
    }

    void setVelocity(uint8_t* body, uintptr_t setter, const VrVector3& velocity) {
      // 04/12: FNVVR's Havok touches kept for the crash log (a crash in Havok's heap, 04/12 00:44:59); once a second at most
      vrCrashHavokTouch(setter == VrGame::BodySetLinearVelocity ? "physics grab: a held body's linear velocity set (hkpRigidBody)"
                                                                 : "physics grab: a held body's angular velocity set (hkpRigidBody)", 0);
      alignas(16) const float value[4] = { velocity.x, velocity.y, velocity.z, 0.0f };
      reinterpret_cast<SetVelocityFn>(setter)(body, nullptr, value);
    }

    /**
     * \brief Where a hand turns the body of its spring
     *
     * Written on the main thread, read by the turn callback on the thread
     * that steps Havok.
     */
    struct Turn {
      uint8_t*    action = nullptr;
      VrGrabFrame target;
      /// Point held, in the body's frame, Havok units
      VrVector3   local;
      VrGrabSpringConstants spring;
      float       maxAcceleration = 0.0f;
    };

    std::mutex                       g_turnLock;
    std::array<Turn, VrHandCount>    g_turns;

    /**
     * \brief Turns a held body towards its hand, after each step of its
     *    spring (hkpMouseSpringAction's applied callback)
     */
    void __cdecl turnHeldBody(uint8_t* action, const uint8_t* stepInfo, const void*) {
      std::lock_guard<std::mutex> lock(g_turnLock);

      for (const Turn& turn : g_turns) {
        if (turn.action != action)
          continue;

        uint8_t* body = readField<uint8_t*>(action, VrGame::SpringActionBody);
        float dt = readField<float>(stepInfo, VrGame::StepInfoDeltaTime);

        if (!body)
          return;

        VrVector3 angular = readField<VrVector3>(body, VrGame::BodyAngularVelocity);
        VrVector3 change  = vrGrabTurnStep(turn.spring, angular,
          vrGrabRotationBetween(bodyFrame(body), turn.target), dt, turn.maxAcceleration);

        // About the point held, which the spring keeps in the hand, rather
        // than the centre of mass
        VrVector3 arm = readField<VrVector3>(body, VrGame::BodyCentreOfMass) - bodyPointToWorld(body, turn.local);
        VrVector3 linear = readField<VrVector3>(body, VrGame::BodyLinearVelocity) + cross(change, arm);

        setVelocity(body, VrGame::BodySetAngularVelocity, angular + change);
        setVelocity(body, VrGame::BodySetLinearVelocity, linear);
        return;
      }
    }

    const SpringCallbackFn g_turnCallbacks[] = { &turnHeldBody };

    std::string hexId(uint32_t id) {
      char text[16];
      std::snprintf(text, sizeof(text), "%08X", id);
      return text;
    }

    const char* handName(VrHand hand) {
      return hand == VrHand::Left ? "left" : "right";
    }

  }


  VrPhysicsGrab::~VrPhysicsGrab() {
    // The patched call stays in place and falls through to the game's
    // function. The springs are left to the game, which is shutting down.
    g_physicsGrab = nullptr;
  }


  std::unique_ptr<VrPhysicsGrab> VrPhysicsGrab::install() {
    if (g_physicsGrab)
      return nullptr;

    bool found = VrGameMemory::matches(VrGame::PickDataConstruct,
        VrGame::PickDataConstructPrologue, sizeof(VrGame::PickDataConstructPrologue))
      && VrGameMemory::matches(VrGame::FindReferenceFor3D,
        VrGame::FindReferenceFor3DPrologue, sizeof(VrGame::FindReferenceFor3DPrologue))
      && VrGameMemory::matches(VrGame::GetActivateRef,
        VrGame::GetActivateRefPrologue, sizeof(VrGame::GetActivateRefPrologue))
      && VrGameMemory::matches(VrGame::FindFirstCollisionObject,
        VrGame::FindFirstCollisionObjectPrologue, sizeof(VrGame::FindFirstCollisionObjectPrologue))
      && VrGameMemory::matches(VrGame::WorldUpdateFilter,
        VrGame::WorldUpdateFilterPrologue, sizeof(VrGame::WorldUpdateFilterPrologue))
      && VrGameMemory::matches(VrGame::SpringInfoConstruct,
        VrGame::SpringInfoConstructPrologue, sizeof(VrGame::SpringInfoConstructPrologue))
      && VrGameMemory::matches(VrGame::NiNew, VrGame::NiNewPrologue, sizeof(VrGame::NiNewPrologue))
      && VrGameMemory::matches(VrGame::SpringConstruct,
        VrGame::SpringConstructPrologue, sizeof(VrGame::SpringConstructPrologue))
      && VrGameMemory::matches(VrGame::SpringSetTarget,
        VrGame::SpringSetTargetPrologue, sizeof(VrGame::SpringSetTargetPrologue))
      && VrGameMemory::matches(VrGame::SpringCallbackLoop,
        VrGame::SpringCallbackLoopBytes, sizeof(VrGame::SpringCallbackLoopBytes))
      && VrGameMemory::matches(VrGame::BodySetLinearVelocity,
        VrGame::BodySetVelocityPrologue, sizeof(VrGame::BodySetVelocityPrologue))
      && VrGameMemory::matches(VrGame::BodySetAngularVelocity,
        VrGame::BodySetVelocityPrologue, sizeof(VrGame::BodySetVelocityPrologue))
      && VrGameMemory::readable(VrGame::HavokScale, sizeof(float))
      && VrGameMemory::callsTo(VrGame::PhysicsGrabCallSite, VrGame::HandlePhysicsGrab);

    if (!found)
      return nullptr;

    if (!VrGameMemory::redirectCall(VrGame::PhysicsGrabCallSite, VrGame::HandlePhysicsGrab,
        reinterpret_cast<const void*>(&VrPhysicsGrab::physicsGrabHook)))
      return nullptr;

    std::unique_ptr<VrPhysicsGrab> grab(new VrPhysicsGrab());
    g_physicsGrab = grab.get();

    grab->m_canStore = VrGameMemory::matches(VrGame::RefActivate,
      VrGame::RefActivatePrologue, sizeof(VrGame::RefActivatePrologue));

    // The spheres are only made where they can be stopped while the
    // player is not in control
    grab->m_handBodies = VrHandBodies::create();

    if (grab->m_handBodies && !VrGameMemory::redirectCall(VrGame::NotInControlCallSite,
        VrGame::ForceGrenadeHold, reinterpret_cast<const void*>(&VrPhysicsGrab::notInControlHook)))
      grab->m_handBodies.reset();

    Logger::info("VR: Each free hand holds what it touches or pulls what it points at with its grip");
    Logger::info(grab->m_canStore
      ? "VR: Items let go of at the chest go into the inventory"
      : "VR: The game's activation was not found, items let go of at the chest fall");

    if (!grab->m_handBodies)
      Logger::info("VR: The game's rigid bodies were not found, the hands do not push objects");

    return grab;
  }


  void VrPhysicsGrab::setHand(
          VrHand                hand,
    const VrGameCameraPose*     pose,
          bool                  grip,
          bool                  free,
          bool                  aimed,
          bool                  chest) {
    HandInput& input = m_input[uint32_t(hand)];
    input.tracked = pose != nullptr;
    input.grip    = grip;
    input.free    = free;
    input.aimed   = aimed;
    input.chest   = chest;

    if (pose)
      input.pose = *pose;

    // 13/11: MODWVR's hand velocity for the throw: v = (palm - before)/dt, w = axis*angle/dt,
    // each filtered s += (x - s)*min(1, dt/0.04); dt outside 4..50 ms counts as 14 ms
    HandMotion& motion = m_motion[uint32_t(hand)];
    auto now = std::chrono::steady_clock::now();

    if (!pose) {
      motion.hasWas = false;
      motion.velocity = VrVector3();
      motion.spin = VrVector3();
    } else {
      float dt = motion.hasWas ? std::chrono::duration<float>(now - motion.at).count() : 0.0f;

      if (motion.hasWas && dt > 0.0f) {
        if (dt <= 0.004f || dt > 0.05f)
          dt = 0.014f;

        VrVector3 velocity = (pose->position - motion.was.position) * (1.0f / dt);
        VrVector3 spin = vrGrabRotationBetween(vrGrabHandFrame(motion.was), vrGrabHandFrame(*pose)) * (1.0f / dt);
        float share = std::min(1.0f, dt / 0.04f);
        motion.velocity = motion.velocity + (velocity - motion.velocity) * share;
        motion.spin     = motion.spin + (spin - motion.spin) * share;
      }

      motion.was = *pose;
      motion.hasWas = true;
      motion.at = now;
    }
  }


  VrPhysicsGrabEvents VrPhysicsGrab::takeEvents() {
    VrPhysicsGrabEvents events = m_events;
    m_events = VrPhysicsGrabEvents();
    return events;
  }


  void __fastcall VrPhysicsGrab::physicsGrabHook(
          uint8_t*              player,
          void*                 unused,
          float                 dt) {
    reinterpret_cast<HandlePhysicsGrabFn>(VrGame::HandlePhysicsGrab)(player, nullptr, dt);

    if (g_physicsGrab)
      g_physicsGrab->update(player, dt);
  }


  void __fastcall VrPhysicsGrab::notInControlHook(
          uint8_t*              player,
          void*                 unused) {
    reinterpret_cast<ForceGrenadeHoldFn>(VrGame::ForceGrenadeHold)(player, nullptr);

    if (g_physicsGrab && g_physicsGrab->m_handBodies)
      g_physicsGrab->m_handBodies->stop();
  }


  void VrPhysicsGrab::update(uint8_t* player, float dt) {
    // The scale is set when the game starts Havok
    if (!(havokScale() > 0.0f))
      return;

    updateLead(player, dt);

    for (uint32_t i = 0; i < VrHandCount; i++)
      updateHand(player, VrHand(i), dt);

    restoreFilters(player);
    updateHandBodies(player, dt);
    updateRemote(player);
    updatePieces();
  }


  void VrPhysicsGrab::updateHandBodies(uint8_t* player, float dt) {
    if (!m_handBodies)
      return;

    // The hands are those of the frame drawn last, the step moves the
    // player again
    VrVector3 lead = vrGrabLead(m_playerStep, StaleFrames);

    for (uint32_t i = 0; i < VrHandCount; i++) {
      const HandInput& input = m_input[i];
      VrVector3 position = input.pose.position + lead;
      bool free = input.free && !input.grip && !m_hands[i].grab.holding();

      m_handBodies->update(player, VrHand(i), input.tracked ? &position : nullptr, free, dt);
    }
  }


  void VrPhysicsGrab::updateLead(uint8_t* player, float dt) {
    VrVector3 position = readField<VrVector3>(player, VrGame::RefLocation);
    VrVector3 step = m_hasPlayerPosition ? position - m_playerPosition : VrVector3();
    m_playerStep = step;
    m_stepTime   = dt;

    m_playerPosition    = position;
    m_hasPlayerPosition = true;
    m_playerStep        = step;
    m_lead = vrGrabLead(step, StaleFrames + vrGrabSpringLagSteps(m_spring));

    if (!m_hands[0].grab.holding() && !m_hands[1].grab.holding())
      return;

    m_leadLogTime += dt;

    if (m_loggedLeads < MaxLoggedLeads && m_leadLogTime >= LeadLogInterval
     && dt > 0.0f && vrLength(step) > LeadLogMinSpeed * dt) {
      Logger::info(str::format("VR: The player moves at ", vrLength(step) / (dt * VrGameUnitsPerMetre),
        " m/s, held objects are aimed ", int32_t(vrLength(m_lead) * 100.0f / VrGameUnitsPerMetre),
        " cm ahead of the hands"));
      m_leadLogTime = 0.0f;
      m_loggedLeads++;
    }
  }


  void VrPhysicsGrab::updateHand(uint8_t* player, VrHand hand, float dt) {
    Held& held = m_hands[uint32_t(hand)];
    const HandInput& input = m_input[uint32_t(hand)];
    m_corrections[uint32_t(hand)].valid = false;

    // 28/10 (user: the part cut off stuck on the knife): the right hand's spring holds it at the blade's tip
    if (hand == VrHand::Right) {
      if (m_impaled) {
        // 28/10 (user: pushed on, the knife goes further in, and stays): the point the tip reached held on the
        // blade, deeper as the knife is pushed on along itself
        float alongLength = vrLength(m_bladeAlong);
        VrVector3 along = alongLength > 1e-3f ? m_bladeAlong * (1.0f / alongLength) : VrVector3 { };
        // 28/10 (user: walking it comes off the knife): the hand's own push, not the player's steps
        VrVector3 tipStep = m_bladeTip.position - m_impaleTipWas;
        float pushed = vrDot(tipStep - m_playerStep, along);
        m_impaleTipWas = m_bladeTip.position;

        // Held by the other hand too it is supported: the knife goes in as far as it is pushed
        // 02/11 (user: held by the left hand, stabbed with the right, he goes up; the log: "on the blade alone" with
        // the left hand on another bone of the same corpse): the other hand on any part of him supports him too
        bool supported = handsOn(held.body) > 1;

        if (!supported && held.refId) {
          const Held& other = m_hands[uint32_t(VrHand::Left)];

          supported = other.grab.holding() && other.refId == held.refId;

          if (supported && !m_impaleOtherBoneLogged) {
            m_impaleOtherBoneLogged = true;
            Logger::info("VR: Impaled: the left hand holds him by another bone, he is supported (not lifted by the blade)");
          }
        }
        // 28/10 (the log: held by the other hand it went 27 cm along a blade that kept 12): as deep as the blade
        float deepest = std::clamp(alongLength - 0.02f * VrGameUnitsPerMetre, 0.02f * VrGameUnitsPerMetre, 0.35f * VrGameUnitsPerMetre);

        if (pushed > 0.0f)
          m_impaleDepth = std::min(m_impaleDepth + pushed * (supported ? 1.0f : ImpaleSink), deepest);

        VrVector3 point  = held.spring ? bodyPointToWorld(held.body, held.local) * (1.0f / havokScale()) : m_bladeTip.position;

        // 28/10 (user: pushed further onto the knife he goes in, sliding on the blade): held by the other hand too,
        // its depth is where it is along the blade (the blade holds it across only); drawn off the tip it comes off
        bool slidOff = false;

        float onBlade = vrDot(m_bladeTip.position - point, along);

        if (supported || m_impaleSupportedWas) {
          // Held by the other hand (or just let go by it, the user: it flew): as deep as it is
          slidOff = supported && onBlade < -ImpaleOff * VrGameUnitsPerMetre;
          m_impaleDepth = std::clamp(onBlade, 0.0f, deepest);
        } else {
          // 28/10 (simulated: walking, each frame's lag ratcheted it to the hilt): on the blade alone, only the
          // hand's push sends it deeper
          m_impaleDepth = std::clamp(m_impaleDepth, 0.0f, deepest);
        }

        m_impaleSupportedWas = supported;

        // 03/11 (the log: the left hand let go, the whole body went on "on the blade alone" for seconds, carried up
        // on the knife): a whole body slides off the blade 0.3 s after no hand holds it too
        // 03/11 (user: lift them on the claws with the right hand): not off a claw's nails
        m_impaleAloneFor = m_impaleWhole && !supported && !vrMeleeWeaponIsClaw() ? m_impaleAloneFor + m_stepTime : 0.0f;
        bool slidAlone = m_impaleAloneFor > 0.3f;

        if ((m_impaleLogIn -= m_stepTime) <= 0.0f && m_impaleLogs < 200) {
          m_impaleLogIn = 0.5f;
          m_impaleLogs++;
          Logger::info(str::format("VR: Impaled: ", int(m_impaleDepth * 100.0f / VrGameUnitsPerMetre), " cm in (on the blade ",
            int(onBlade * 100.0f / VrGameUnitsPerMetre), " cm), ", supported ? "held by the other hand too" : "on the blade alone"));
        }

        // 28/10 (simulated: led as the hands' with the player's speed given too, the walk counted twice, 11 cm off)
        VrVector3 target = m_bladeTip.position - along * m_impaleDepth;

        if (!held.grab.holding())
          m_impaled = false;
        else if (m_unimpale || !m_hasBlade || !stillHeld(held) || vrLength(point - target) > MaxStretch || slidOff || slidAlone
              || (supported && vrLength(point - target) > ImpaleTear * VrGameUnitsPerMetre)) {
          const char* why = slidAlone ? "the whole body slides off, no hand holds it" : m_unimpale ? "flicked" : !m_hasBlade ? "the knife put away" : !stillHeld(held) ? "it left the world"
            : slidOff ? "drawn off the tip" : vrLength(point - target) > MaxStretch ? "too far from the blade" : "pulled off by the other hand";
          release(held);
          held.grab.drop();
          m_impaled = false;
          Logger::info(str::format("VR: The part on the blade is let go (", why, ")"));
        } else {
          reinterpret_cast<SpringSetTargetFn>(VrGame::SpringSetTarget)(held.spring, nullptr, &target);

          // 28/10 (user: it must stay stiff and fixed on the knife walking): driven onto the blade, with the player's
          // own speed, as a body fixed to it
          if (!supported && havokWorld(held.body)) {
            float scale = havokScale();
            // 28/10 (simulated): the tip's own velocity (the hand, the steps, the turns), its gap closed in an update
            float step = std::max(m_stepTime, 1.0f / 120.0f);
            VrVector3 carried = tipStep * (1.0f / step);
            VrVector3 closing = (target - point) * (1.0f / step);
            float most = ImpaleFastest * VrGameUnitsPerMetre;
            float closingSpeed = vrLength(closing);

            if (closingSpeed > most)
              closing = closing * (most / closingSpeed);

            VrVector3 velocity = (closing + carried) * scale;

            alignas(16) float value[4];
            std::memcpy(value, held.body + BodyLinearVelocity, sizeof(value));
            value[0] = velocity.x;
            value[1] = velocity.y;
            value[2] = velocity.z;
            std::memcpy(held.body + BodyLinearVelocity, value, sizeof(value));
          }

          if (held.turnKept && !supported)
            turnBack(held, m_bladeTip);
        }

        m_unimpale = false;
        m_impaleWanted = nullptr;
        return;
      }

      if (m_impaleWanted && m_hasBlade && !held.grab.holding()) {
        Candidate part;
        uint8_t* body = m_impaleWanted;
        m_impaleWanted = nullptr;

        if (holdable(body, 1000.0f, part)) {
          // 28/10 (user: only the tip in for a touch, further as it is pushed): the point the tip reached is held
          part.point = m_bladeTip.position;

          // 31/10 (user: lifted on the knife, the body moves about all bugged; the log: his spine's bodies held rigid
          // as a part cut off, drawn pinned to the blade, the rest of his ragdoll pulling at them): a whole body by
          // the bone run through alone, his ragdoll left to hang from it, not drawn pinned
          if (m_impaleWhole)
            held.followerCount = 0;
          else
            takeWholePart(part, held);

          if (attach(player, hand, part)) {
            held.grab.hold(m_bladeTip, part.point);
            keepTurn(held, m_bladeTip, true);

            // 28/10: its bones against the blade, to be drawn there (not a whole body's: his physics shows him)
            m_impaleNodeCount = 0;

            if (!m_impaleWhole) {
              captureImpaleNode(held.body);

              for (uint32_t f = 0; f < held.followerCount; f++)
                captureImpaleNode(held.followers[f]);
            }
            m_impaleDepth  = 0.0f;
            m_impaleTipWas = m_bladeTip.position;
            m_impaleSupportedWas = false;
            m_impaled = true;
            Logger::info(str::format(m_impaleWhole ? "VR: A dead body is impaled on the blade by one bone, the rest hanging ("
              : "VR: A part cut off is impaled on the blade (", part.mass, " kg)"));
            return;
          }
        }
      }

      m_impaleWanted = nullptr;
      m_unimpale = false;
    }

    // The object was unloaded, taken or moved out of the world
    if (held.grab.holding() && !stillHeld(held)) {
      if (m_loggedLosses < MaxLoggedLosses) {
        Logger::info(str::format("VR: The ", handName(hand), " hand lost ", hexId(held.refId), ", which left the world"));
        m_loggedLosses++;
      }

      release(held);
      held.grab.drop();
      m_events.released[uint32_t(hand)] = true;
    }

    VrGrabHandInput grabInput;
    grabInput.hand = input.tracked ? &input.pose : nullptr;
    grabInput.grip = input.grip;
    grabInput.free = input.free;
    grabInput.dt   = dt;

    // 14/11 (Filthy Casual TTR port, vr_filthy_snacks: the empty bottle left in the hand): that reference only, once its body is there;
    // nothing else is grabbed while it waits
    if (uint32_t wanted = m_takeRef[uint32_t(hand)]; wanted && !held.grab.holding()) {
      if (input.tracked && input.free) {
        if (void* body = vrFilthySnacksBody(wanted)) {
          m_placed[uint32_t(hand)] = static_cast<uint8_t*>(body);

          if (grab(player, hand, input.pose)) {
            m_events.grabbed[uint32_t(hand)] = true;
            Logger::info(str::format("VR: Bottles: the ", handName(hand), " hand took ", hexId(wanted), " (the physics grab)"));
          }

          m_placed[uint32_t(hand)] = nullptr;
        }
      }

      if (!held.grab.holding())
        grabInput.grip = false;
    }

    switch (held.grab.update(grabInput)) {
      case VrGrabRequest::Grab:
        if (grab(player, hand, input.pose))
          m_events.grabbed[uint32_t(hand)] = true;
        break;

      case VrGrabRequest::Release:
        // The grip opened at the chest
        if (input.chest && input.tracked && input.free && !input.grip && storable(held, hand)) {
          store(player, hand, held);
          break;
        }

        // 13/11 (user, co-op: give an item hand to hand): an item let go of within 25 cm of the other player's hand (or
        // close to his body) is picked up and offered to him on the main loop (vr_net_give.cpp): let go of, not thrown
        // (no initializer: the switch's next case jumps past it)
        bool handedOver;
        handedOver = input.tracked && !input.grip && storable(held, hand)
                  && vrNetGiveHandoff(uint32_t(hand), held.ref, held.refId);

        // 13/11: MODWVR's throw (0x10193080): a body let go by its only hand takes the hand's
        // filtered velocity and spin; not a corpse, a part cut off, a pulled one or a magazine as the reload holds it
        if (!handedOver && vrGrabModwvrSettings().throwHandVelocity && held.spring && !held.corpse && !held.cutPart && !held.posed
         && !held.grab.pulling() && handsOn(held.body) == 1 && havokWorld(held.body) && m_motion[uint32_t(hand)].hasWas) {
          const HandMotion& motion = m_motion[uint32_t(hand)];
          // Havok's speed limit is far above a hand's; a tracking glitch is not thrown across the map
          constexpr float MostThrow = 15.0f;   // m/s, MODWVR fHoldMaxSpeed
          constexpr float MostSpin  = 25.0f;   // rad/s, MODWVR fHoldMaxSpin
          VrVector3 velocity = motion.velocity;
          VrVector3 spin = motion.spin;
          float speed = vrLength(velocity);
          float turn = vrLength(spin);

          if (speed > MostThrow * VrGameUnitsPerMetre)
            velocity = velocity * (MostThrow * VrGameUnitsPerMetre / speed);
          if (turn > MostSpin)
            spin = spin * (MostSpin / turn);

          setVelocity(held.body, VrGame::BodySetLinearVelocity, velocity * havokScale());
          setVelocity(held.body, VrGame::BodySetAngularVelocity, spin);

          if (m_loggedThrows < MaxLoggedThrows) {
            m_loggedThrows++;
            Logger::info(str::format("VR: Grab (MODWVR throw): the ", handName(hand), " hand lets go of ", hexId(held.refId),
              " at ", vrLength(velocity) / VrGameUnitsPerMetre, " m/s, spinning ", vrLength(spin), " rad/s"));
          }
        }

        release(held);
        held.grab.drop();
        m_events.released[uint32_t(hand)] = true;
        break;

      case VrGrabRequest::None:
        if (!held.grab.holding())
          break;

        if (held.turnKept && (hand == VrHand::Left || handsOn(held.body) < 2))
          turnBack(held, input.pose);

        // 28/10 (user: dragged as the head on the knife follows walking): driven after the hand
        // (not the part on the blade: the blade holds it, the spring alone takes it to the other hand as before)
        if (held.corpse && !(m_impaled && m_hands[uint32_t(VrHand::Right)].body == held.body))
          driveHeld(hand, held, input.pose);

        if (moveTarget(held, input.pose)) {
          updateTurn(hand, held, input.pose);
          updateCorrection(player, hand, held, input.pose);
        } else {
          if (m_loggedLosses < MaxLoggedLosses) {
            Logger::info(str::format("VR: The ", handName(hand), " hand let go of ", hexId(held.refId),
              ", held too far from the hand"));
            m_loggedLosses++;
          }

          release(held);
          held.grab.drop();
          m_events.released[uint32_t(hand)] = true;
        }
        break;
    }
  }


  bool VrPhysicsGrab::grab(uint8_t* player, VrHand hand, const VrGameCameraPose& pose) {
    Candidate best;
    bool found = false;
    // 02/11: his whole body handed over as he died held (not a part cut off)
    bool deathHold = false;

    // 14/11 (Filthy Casual TTR port): the reference asked for by takeRef, held where it is (it was placed in the hand), or nothing
    if (uint8_t* placed = m_placed[uint32_t(hand)]) {
      found = holdable(placed, settingFloat(VrGame::GrabMaxWeightSetting), best);

      if (!found)
        return false;

      best.point    = readField<VrVector3>(placed, VrGame::BodyCentreOfMass) * (1.0f / havokScale());
      best.distance = vrLength(best.point - pose.position);
    }

    // 28/10: a part cut off, offered to the hand that held it: taken by its centre, brought into the palm
    if (uint8_t* offered = found ? nullptr : m_offered[uint32_t(hand)]) {
      found = holdable(offered, settingFloat(VrGame::GrabMaxWeightSetting), best);

      if (found) {
        best.point    = readField<VrVector3>(offered, VrGame::BodyCentreOfMass) * (1.0f / havokScale());
        best.distance = vrLength(best.point - pose.position);
        best.offered  = true;

        // 28/10 (user: holding him when he dies, go on holding him): not a part cut off but his body where the hand
        // held him: held at the palm, as a corpse's part
        if (!best.cutPart) {
          VrVector3 toPalm = pose.position - best.point;
          float apart = vrLength(toPalm);
          // 02/11 (user: held by the left hand and killed by the knife he must die limp and stay in the hand, not fly
          // up nor be let go; the log: taken 35 cm from the hand's centre, the point drawn into the palm, in the air
          // off him): held by the very skin point the hand held him by, where it is now (VrGrabHand::hold keeps it
          // where it is against the hand: nothing pulled, he hangs from it); else his side towards the palm
          VrVector3 skin;
          constexpr float BodySurface = 0.12f;
          float most = BodySurface * VrGameUnitsPerMetre;

          if (vrNpcTouchKeptPoint(uint32_t(hand), skin) && vrLength(skin - best.point) < 0.6f * VrGameUnitsPerMetre)
            best.point = skin;
          else
            best.point = apart > most ? best.point + toPalm * (most / apart) : pose.position;

          best.distance = vrLength(best.point - pose.position);
          best.offered  = false;
          deathHold     = true;
          Logger::info(str::format("VR: The ", handName(hand), " hand goes on holding the body by his skin, ",
            best.distance / VrGameUnitsPerMetre * 100.0f, " cm from the hand, brought to the palm, limp"));

          // 31/10 (user: held, killed, he flew up; the log: his head 229 cm from the hand right after a cut, pulled to
          // it at up to 7.6 g): only near the hand; else asked again a moment later, once his body has settled
          if (apart > CorpseOfferedReach && !deathHold) {
            static uint32_t farLogs = 0;

            if (farLogs++ < 20)
              Logger::info(str::format("VR: The ", handName(hand), " hand's corpse is ", apart / VrGameUnitsPerMetre * 100.0f,
                " cm off, not pulled to it"));

            found = false;
          }
        }
      }
    }

    found = found || probe(player, hand, pose.position, best)
      || (m_input[uint32_t(hand)].aimed && aimTarget(hand, pose.position, best));

    if (!found) {
      if (m_loggedMisses < MaxLoggedMisses) {
        Logger::info(str::format("VR: The ", handName(hand), " hand touches nothing it can hold",
          m_input[uint32_t(hand)].aimed ? " and points at nothing it can pull" : ""));
        m_loggedMisses++;
      }

      // 14/11 (online, "I cannot grab the NPC my friend killed"): beside a body the other game draws, how far its physics is
      vrNetGrabMissed(uint32_t(hand), pose.position);
      return false;
    }

    Held& held = m_hands[uint32_t(hand)];

    // 28/10 (the log: "impaled (2 kg)", the head hung out of its neck's body): a part cut off by its heaviest body
    takeWholePart(best, held);

    // 28/10 (user: holding him dead, his body should be heavy): a corpse's part as the body's weight, its spring weaker;
    // (the log: a head cut off held as 25 kg floated behind the hand) a part cut off at its own
    if (best.corpse && !best.cutPart)
      best.mass = std::max(best.mass, CorpseFeel);

    if (!attach(player, hand, best))
      return false;

    // 28/10 (user: holding a cut head, the hand must hold it right): a corpse's part (a cut head with it) is held
    // with its point touched in the palm, not where the probe met it a hand's width out
    VrVector3 heldAt = best.point;

    // 13/11 (user: "copy MODWVR's object physics, ours takes the game's items with the hand crooked"): a world object
    // as MODWVR 1.1.4 holds it: it stays where it is, the hand is not turned, the drawn hand
    // slides along its palm's normal onto the surface (palmOnSurface); not a corpse, a part cut off or a pulled object
    held.palmShift = VrVector3();
    held.palmHow   = nullptr;
    bool modwvrPalm = vrGrabModwvrSettings().palm && !best.offered && !best.pulled && !best.corpse && !best.cutPart
      && !deathHold && m_hasRig[uint32_t(hand)];

    // 28/10 (user, print: the hand through the head held): a part cut off hangs from the fist by its centre this far
    // below it and a little ahead (as a head held by its hair), its top against the hand
    if (best.offered)
      heldAt = vrPointFromHand(pose, { CutPartAhead * VrGameUnitsPerMetre, -CutPartBelow * VrGameUnitsPerMetre, 0.0f });
    else if (modwvrPalm)
      palmOnSurface(player, hand, held, best, pose, heldAt);
    // 28/10 (user: the arm cut off held floats; the log: held 30 cm from the hand's centre): a part cut off too, its
    // point touched drawn into the palm; not the part on the blade (the blade holds it)
    // 29/10: an object too, its point touched drawn into the palm
    else if (!best.pulled && !deathHold && !(best.cutPart && m_impaled && m_hands[uint32_t(VrHand::Right)].body == best.body)) {
      // 28/10 (the log: the left hand taking the head on the blade pulled it off the tip): not the part on the blade
      VrVector3 off = heldAt - pose.position;
      float length = vrLength(off);
      float most = (best.corpse ? CorpseInPalm : ObjectInPalm) * VrGameUnitsPerMetre;

      if (length > most)
        heldAt = pose.position + off * (most / length);
    }

    // 02/11 (the log: his skin point 44 and 113 cm from the hand by the time his ragdoll was taken, he hung there in
    // the air): the skin point brought into the palm at DeathPull, then held there, limp
    // 02/11 (user: he still jumps up): slower
    constexpr float DeathPull = 0.8f;   // m/s
    bool deathPull = deathHold && best.distance > 0.05f * VrGameUnitsPerMetre;

    // 02/11 (the log: his kept point found 2 m off after a cut, asked again and again): that far it is not where the
    // hand held him: given up at once
    if (deathHold && best.distance > 0.6f * VrGameUnitsPerMetre) {
      Logger::info(str::format("VR: The ", handName(hand), " hand's corpse is ", best.distance / VrGameUnitsPerMetre,
        " m away, not where it held him: let go"));
      vrNpcTouchForgetKept(uint32_t(hand));
      return false;
    }

    held.deathHold = deathHold;

    // 05/11 (user: a body trembles in the hand): the parts hanging from the hand lose their swing sooner (the original's
    // 0.1 and 0.05 hardly take any), still limp; 06/11 (user: less shaking in the hand): twice 0.3 and 1.5
    if (best.corpse && !best.cutPart && !held.dampingKept) {
      for (uint32_t i = 0; i < held.ragdollCount; i++) {
        uint8_t* b = held.ragdoll[i];
        held.dampingWas[i][0] = readField<float>(b, HeldBodyLinearDamping);
        held.dampingWas[i][1] = readField<float>(b, HeldBodyAngularDamping);
        writeField(b, HeldBodyLinearDamping, std::max(held.dampingWas[i][0], 0.6f));
        writeField(b, HeldBodyAngularDamping, std::max(held.dampingWas[i][1], 3.0f));
      }

      held.dampingKept = true;
    }

    // 05/11: one part of him at a time: two heavy parts, one in each hand, would pull him apart
    if (best.corpse && !best.cutPart) {
      const Held& other = m_hands[uint32_t(hand) ^ 1u];
      float inverse = readField<float>(held.body, VrGame::BodyInverseMass);

      if (inverse > 0.0f && !(other.grab.holding() && other.refId == held.refId)) {
        held.massKept = true;
        held.inverseMassWas = inverse;
        writeField(held.body, VrGame::BodyInverseMass, std::min(inverse, 1.0f / CorpseHeldKg));
        Logger::info(str::format("VR: The ", handName(hand), " hand's part of him weighed ", 1.0f / inverse, " kg, held as ", CorpseHeldKg, " kg: his body follows it"));
      }
    }

    if (deathPull) {
      held.grab.pull(pose, best.point, DeathPull * VrGameUnitsPerMetre);
      held.grab.setPullEnd(VrVector3());
    } else if (best.pulled)
      held.grab.pull(pose, best.point, vrGrabPullSpeed(best.mass));
    else
      held.grab.hold(pose, heldAt);

    // 30/10 (user: a fallen magazine pulled to the left hand comes all wrong in it): held as the weapon's reload
    // animation holds its magazine: its 3D root at the grip's axes, the body's centre of mass where that puts it
    held.posed = false;
    VrGameRotation gripRotation, rootRotation;
    VrVector3 gripCentre, rootPosition;

    if (best.pulled && hand == VrHand::Left
     && vrMagazineDropHoldPose(held.refId, held.ref, gripRotation, gripCentre, rootRotation, rootPosition)) {
      VrGrabFrame b = bodyFrame(held.body);
      VrGameRotation body;

      for (uint32_t i = 0; i < 3; i++) {
        body.m[i][0] = (&b.x.x)[i];
        body.m[i][1] = (&b.y.x)[i];
        body.m[i][2] = (&b.z.x)[i];
      }

      // The body's axes in the root's, then in the controller's (forward, up, right)
      VrGameRotation inController = gripRotation * (vrTranspose(rootRotation) * body);
      held.posedFrame.x = { inController.m[0][0], inController.m[1][0], inController.m[2][0] };
      held.posedFrame.y = { inController.m[0][1], inController.m[1][1], inController.m[2][1] };
      held.posedFrame.z = { inController.m[0][2], inController.m[1][2], inController.m[2][2] };
      held.posed = true;

      // The centre of mass (the point pulled) from the root, turned as the grip turns the root
      VrVector3 fromRoot = vrTranspose(rootRotation) * (best.point - rootPosition);
      held.grab.setPullEnd(gripCentre + gripRotation * fromRoot);
    } else {
      held.grab.setPullEnd(VrVector3());
    }

    // 28/10 (user: the head turns in the hand): a part cut off keeps its turn against the hand
    keepTurn(held, pose, best.cutPart);

    // The palm turns towards the surface touched; a pulled object comes
    // to the hand's centre
    held.palm   = VrVector3();
    held.fitted = false;

    // 13/11: not with MODWVR's palm on the surface (his hand is never turned onto the object)
    if (!best.pulled && !modwvrPalm && m_hasRig[uint32_t(hand)]) {
      VrVector3 palm = vrPalmDirection(m_rigs[uint32_t(hand)], hand, pose);
      VrVector3 turn = vrPalmTurn(palm, pose.position, best.point, MaxPalmTurn);
      held.palm = { vrDot(turn, pose.forward), vrDot(turn, pose.up), vrDot(turn, pose.right) };
    }

    // 05/11 (the game's own: the record's pick-up sound, else by what it is): an item taken by a hand, the first hand only;
    // a body has none
    if (!best.corpse && !best.cutPart && held.ref && handsOn(held.body) == 1) {
      uint8_t* base = readField<uint8_t*>(held.ref, VrGame::RefBaseForm);
      uint8_t type = base && VrGameMemory::readable(reinterpret_cast<uintptr_t>(base) + VrGame::FormType, 1) ? readField<uint8_t>(base, VrGame::FormType) : 0;
      static const bool known = VrGameMemory::matches(VrGame::PlayPickUpSound, VrGame::PlayPickUpSoundPrologue, sizeof(VrGame::PlayPickUpSoundPrologue));

      if (known && std::find(std::begin(VrGame::InventoryFormTypes), std::end(VrGame::InventoryFormTypes), type) != std::end(VrGame::InventoryFormTypes)) {
        using PickUpSoundFn = void (__fastcall*)(uint8_t* actor, void* unused, const uint8_t* item, uint32_t pickUp, uint32_t use);
        reinterpret_cast<PickUpSoundFn>(VrGame::PlayPickUpSound)(player, nullptr, base, 1u, 0u);
      }
    }

    if (m_loggedGrabs < MaxLoggedGrabs) {
      uint32_t hands = handsOn(held.body);
      float acceleration = vrGrabMaxAcceleration(best.mass, hands, m_fullAcceleration, m_gravity);

      Logger::info(str::format("VR: The ", handName(hand), best.pulled ? " hand pulls " : " hand holds ",
        hexId(held.refId), " (", best.mass, " kg), ", int32_t(best.distance * 100.0f / VrGameUnitsPerMetre),
        " cm from the hand's centre", best.corpse ? ", a limb of a corpse" : "",
        hands > 1 ? ", with the other hand" : "",
        ", up to ", m_gravity > 0.0f ? acceleration / m_gravity : acceleration, m_gravity > 0.0f ? " g" : "",
        held.grouped || best.corpse ? "" : ", still colliding with the player",
        best.corpse ? "" : ", turned with the hand"));
      m_loggedGrabs++;
    }

    return true;
  }


  bool VrPhysicsGrab::palmOnSurface(
          uint8_t*              player,
          VrHand                hand,
          Held&                 held,
    const Candidate&            best,
    const VrGameCameraPose&     pose,
          VrVector3&            heldAt) {
    // 13/11: MODWVR 1.1.4's palm placement ( his object grab 0x101AAC10,
    // 0x101AD2BE..0x101AD807): from the palm along its own normal the object's surface is found (ahead: the palm moves on
    // to it; behind: the palm is sunk in it and moves back out), the palm is left fPalmGap off it, the hand's slide is at
    // most 10 cm (0.1*U) and the hand is never turned. His rays meet the drawn mesh; ours meet the body's Havok shape.
    const VrGrabModwvrSettings& tt = vrGrabModwvrSettings();
    const VrFingerRig& rig = m_rigs[uint32_t(hand)];
    const float u = VrGameUnitsPerMetre;
    // The palm's skin from the middle of its metacarpals, the back of the hand behind it, and how far the rays look
    constexpr float PalmFlesh = 0.01f;
    constexpr float HandDepth = 0.04f;
    constexpr float RayReach  = 0.25f;

    VrVector3 n      = vrPalmDirection(rig, hand, pose);
    VrVector3 centre = vrPalmCentre(rig, hand, pose);
    float front = (PalmFlesh + tt.palmGap) * u;
    float reach = RayReach * u;
    float d = 0.0f;
    bool found = false;
    const char* how = "no palm";
    uint8_t* world = nullptr;

    if (vrLength(n) > 0.5f && referenceWorld(player, &world) && world) {
      uint32_t playerFilter = 0;
      reinterpret_cast<GetFilterFn>(VrGame::GetCollisionFilter)(player, nullptr, &playerFilter);
      uint32_t group     = playerFilter >> VrGame::FilterGroupShift;
      uint32_t rayFilter = (group << VrGame::FilterGroupShift) | VrGame::LayerItemPick;

      // The distance along a ray to the held body, if it is the first thing met
      auto rayHeld = [&] (const VrVector3& from, const VrVector3& to, float& distance) {
        alignas(16) uint8_t pick[VrGame::PickDataSize];
        VrVector3 length = to - from;

        reinterpret_cast<PickConstructFn>(VrGame::PickDataConstruct)(pick, nullptr);
        reinterpret_cast<PickSetFilterFn>(VrGame::PickDataSetFilter)(pick, nullptr, rayFilter);
        reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetFrom)(pick, nullptr, &from);
        reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetLength)(pick, nullptr, &length);

        if (!virtualFunction<PickObjectFn>(world, VrGame::WorldPickObjectSlot)(world, nullptr, pick))
          return false;

        if (reinterpret_cast<PickGetBodyFn>(VrGame::PickDataGetRigidBody)(pick, nullptr) != held.body)
          return false;

        distance = vrLength(length) * readField<float>(pick, VrGame::PickDataHitFraction);
        return true;
      };

      // Held, the body has the player's group, which the rays skip
      showGroupedBodies(true);
      float t = 0.0f;

      if (rayHeld(centre - n * reach, centre + n * reach, t)) {
        d = t - reach;

        if (d >= -HandDepth * u) {
          found = true;
          how = d > front ? "in front of the palm" : "against the palm or the palm in it";
        } else if (rayHeld(centre + n * reach, centre - n * reach, t) && reach - t > 0.0f) {
          found = true;
          how = "the palm deep in it";
        } else {
          how = "behind the hand";
        }
      } else {
        how = "not along the palm's normal";
      }

      showGroupedBodies(false);
    }

    VrVector3 shift = { };
    VrVector3 rest  = { };

    if (found) {
      // The object stays where it is; what the hand cannot slide (past 10 cm) the object comes
      VrVector3 delta = n * (d - front);
      float length = std::abs(d - front);
      float most = tt.palmShiftMost * u;
      shift = length > most ? delta * (most / length) : delta;
      rest  = delta - shift;
      heldAt = best.point - rest;
    } else if (vrLength(n) > 0.5f && vrDot(best.point - centre, n) > 0.0f) {
      // Touched off the palm's normal, but before the palm: the point touched comes before the palm
      heldAt = centre + n * front;
      rest = best.point - heldAt;
    } else {
      // Behind the hand or no palm: as before, the point touched drawn into the hand (ObjectInPalm)
      VrVector3 off = best.point - pose.position;
      float length = vrLength(off);
      float most = ObjectInPalm * u;
      heldAt = length > most ? pose.position + off * (most / length) : best.point;
      rest = best.point - heldAt;
    }

    held.palmShift = { vrDot(shift, pose.forward), vrDot(shift, pose.up), vrDot(shift, pose.right) };
    held.palmHow   = how;

    if (m_loggedPalms < MaxLoggedPalms) {
      m_loggedPalms++;
      // What it is: its 3D node's name, its base form, how big (its bound's radius)
      uint8_t* object = reinterpret_cast<ObjectForBodyFn>(VrGame::CollisionObjectForBody)(held.body);
      uint8_t* scene  = object ? readField<uint8_t*>(object, VrGame::CollisionSceneObject) : nullptr;
      const char* name = scene ? readField<const char*>(scene, VrGame::ObjectName) : nullptr;
      std::string label = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) ? std::string(name).substr(0, 48) : std::string("?");
      uint8_t* base = held.ref ? readField<uint8_t*>(held.ref, VrGame::RefBaseForm) : nullptr;
      uint32_t baseId = base && VrGameMemory::readable(reinterpret_cast<uintptr_t>(base) + VrGame::FormId, 4) ? readField<uint32_t>(base, VrGame::FormId) : 0;
      uintptr_t bound = scene ? readField<uintptr_t>(scene, VrGame::ObjectWorldBound) : 0;
      float radius = bound && VrGameMemory::readable(bound, 16) ? readField<float>(reinterpret_cast<uint8_t*>(bound), 0x0C) : 0.0f;
      VrVector3 nh = { vrDot(n, pose.forward), vrDot(n, pose.up), vrDot(n, pose.right) };

      Logger::info(str::format("VR: Grab (MODWVR palm): the ", handName(hand), " hand takes '", label, "' ", hexId(held.refId),
        " (base ", hexId(baseId), ", ", best.mass, " kg, ", int32_t(radius * 200.0f / u), " cm across): grip axis = the palm's normal (",
        nh.x, " ", nh.y, " ", nh.z, " fwd/up/right), the surface ", found ? int32_t(d * 100.0f / u) : 0, " cm from the palm's centre (",
        how, "), the hand slides ", int32_t(vrLength(shift) * 100.0f / u), " cm, the object comes ", int32_t(vrLength(rest) * 100.0f / u),
        " cm, gap ", tt.palmGap * 100.0f, " cm"));
    }

    return found;
  }


  bool VrPhysicsGrab::probe(uint8_t* player, VrHand hand, const VrVector3& centre, Candidate& best) {
    uint8_t* world = nullptr;

    if (!referenceWorld(player, &world) || !world)
      return false;

    uint32_t playerFilter = 0;
    reinterpret_cast<GetFilterFn>(VrGame::GetCollisionFilter)(player, nullptr, &playerFilter);

    // The game's grab ray: the item pick layer and the player's group
    uint32_t group     = playerFilter >> VrGame::FilterGroupShift;
    uint32_t rayFilter = (group << VrGame::FilterGroupShift) | VrGame::LayerItemPick;
    float maxMass = settingFloat(VrGame::GrabMaxWeightSetting);
    bool found = false;

    // What the hands hold has the player's group, which the rays skip:
    // the other hand's object, and one let go of a moment ago, can be
    // held again
    showGroupedBodies(true);

    for (const VrGrabRay& ray : vrGrabProbeRays(centre, ProbeRadius)) {
      alignas(16) uint8_t pick[VrGame::PickDataSize];
      VrVector3 length = ray.to - ray.from;

      reinterpret_cast<PickConstructFn>(VrGame::PickDataConstruct)(pick, nullptr);
      reinterpret_cast<PickSetFilterFn>(VrGame::PickDataSetFilter)(pick, nullptr, rayFilter);
      reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetFrom)(pick, nullptr, &ray.from);
      reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetLength)(pick, nullptr, &length);

      if (!virtualFunction<PickObjectFn>(world, VrGame::WorldPickObjectSlot)(world, nullptr, pick))
        continue;

      uint8_t* body = reinterpret_cast<PickGetBodyFn>(VrGame::PickDataGetRigidBody)(pick, nullptr);

      if (!body)
        continue;

      Candidate candidate;
      candidate.point    = ray.from + length * readField<float>(pick, VrGame::PickDataHitFraction);
      candidate.distance = vrLength(candidate.point - centre);

      if (found && candidate.distance >= best.distance)
        continue;

      if (!holdable(body, maxMass, candidate))
        continue;

      best  = candidate;
      found = true;
    }

    showGroupedBodies(false);
    return found;
  }


  bool VrPhysicsGrab::aimTarget(VrHand hand, const VrVector3& centre, Candidate& candidate) {
    uint8_t* ref = reinterpret_cast<GetActivateRefFn>(VrGame::GetActivateRef)();

    if (!ref)
      return false;

    // The body the game's grab key would take
    uint8_t* scene     = virtualFunction<Get3DFn>(ref, VrGame::RefGet3DSlot)(ref, nullptr);
    uint8_t* collision = scene ? reinterpret_cast<FindCollisionFn>(VrGame::FindFirstCollisionObject)(scene) : nullptr;
    uint8_t* bhkBody   = collision ? reinterpret_cast<GetPartFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : nullptr;
    uint8_t* body      = bhkBody ? readField<uint8_t*>(bhkBody, VrGame::RefObjectHavok) : nullptr;

    if (!body || body == m_hands[uint32_t(hand) ^ 1u].body)
      return false;

    // A body is dragged by the limb a hand holds, not pulled into it
    if (!holdable(body, settingFloat(VrGame::GrabMaxWeightSetting), candidate) || candidate.ref != ref
     || candidate.corpse)
      return false;

    candidate.point    = readField<VrVector3>(body, VrGame::BodyCentreOfMass) * (1.0f / havokScale());
    candidate.distance = vrLength(candidate.point - centre);
    candidate.pulled   = true;
    return true;
  }


  bool VrPhysicsGrab::holdable(uint8_t* body, float maxMass, Candidate& candidate) const {
    if (!havokWorld(body))
      return false;

    uint8_t motion = readField<uint8_t>(body, VrGame::BodyMotionType);

    if (motion == VrGame::MotionKeyframed || motion == VrGame::MotionFixed)
      return false;

    float inverseMass = readField<float>(body, VrGame::BodyInverseMass);

    if (!(inverseMass > 0.0f) || 1.0f / inverseMass > maxMass)
      return false;

    uint8_t* object = reinterpret_cast<ObjectForBodyFn>(VrGame::CollisionObjectForBody)(body);
    uint8_t* scene  = object ? readField<uint8_t*>(object, VrGame::CollisionSceneObject) : nullptr;
    uint8_t* ref    = scene ? reinterpret_cast<FindReferenceFn>(VrGame::FindReferenceFor3D)(scene) : nullptr;

    if (!ref)
      return false;

    // The living are refused, as by the game's grab. A dead actor is held
    // by the limb touched; its ragdoll's constraints bring the rest.
    bool actor = virtualFunction<IsActorFn>(ref, VrGame::RefIsActorSlot)(ref, nullptr);

    if (actor && !(virtualFunction<IsDeadFn>(ref, VrGame::ActorIsDeadSlot)(ref, nullptr, 0) & 0xFF))
      return false;

    uint8_t* base = reinterpret_cast<GetPartFn>(VrGame::RefGetBaseForm)(ref, nullptr);

    if (base && (base == *reinterpret_cast<uint8_t* const*>(VrGame::AshPileForm1)
              || base == *reinterpret_cast<uint8_t* const*>(VrGame::AshPileForm2)))
      return false;

    candidate.body   = body;
    candidate.ref    = ref;
    candidate.mass   = 1.0f / inverseMass;
    candidate.corpse = actor;
    candidate.cutPart = false;
    candidate.piece   = nullptr;

    // 28/10: below a "DismemberedLimb" node, a part cut off
    for (uint8_t* node = scene; node && !candidate.cutPart; node = readField<uint8_t*>(node, VrGame::ObjectParent)) {
      const char* name = readField<const char*>(node, VrGame::ObjectName);
      candidate.cutPart = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 16)
        && std::strncmp(name, "DismemberedLimb", 15) == 0;

      // 11/11: the piece's own node, for the other game
      if (candidate.cutPart)
        candidate.piece = node;
    }

    return true;
  }


  bool VrPhysicsGrab::attach(uint8_t* player, VrHand hand, const Candidate& candidate) {
    Held& held        = m_hands[uint32_t(hand)];
    const Held& other = m_hands[uint32_t(hand) ^ 1u];

    uint8_t* body = candidate.body;
    uint8_t* ref  = candidate.ref;
    bool shared   = other.grab.holding() && other.body == body;

    // The game adds its spring to the world of the reference's cell
    uint8_t* world = nullptr;
    uint8_t* hkWorld = referenceWorld(ref, &world);

    if (!hkWorld || hkWorld != havokWorld(body))
      return false;

    readSpring(hkWorld);

    float scale = havokScale();
    VrVector3 point = candidate.point * scale;

    alignas(16) uint8_t info[VrGame::SpringInfoSize];
    reinterpret_cast<SpringInfoFn>(VrGame::SpringInfoConstruct)(info, nullptr);

    held.local = bodyPointFromWorld(body, point);

    writeField(info, VrGame::SpringInfoBody, body);
    writeVector4(info, VrGame::SpringInfoLocalPoint, held.local);
    writeVector4(info, VrGame::SpringInfoTarget, point);
    writeField(info, VrGame::SpringInfoDamping,       m_spring.damping);
    writeField(info, VrGame::SpringInfoElasticity,    m_spring.elasticity);
    writeField(info, VrGame::SpringInfoMaxForce,
      vrGrabMaxAcceleration(candidate.mass, shared ? 2 : 1, m_fullAcceleration, m_gravity));
    writeField(info, VrGame::SpringInfoObjectDamping, m_spring.objectDamping);

    void* memory = reinterpret_cast<NiNewFn>(VrGame::NiNew)(VrGame::SpringSize);

    if (!memory)
      return false;

    void* spring = reinterpret_cast<SpringConstructFn>(VrGame::SpringConstruct)(memory, nullptr, info);
    reinterpret_cast<SpringAssignFn>(VrGame::SpringAssign)(&held.spring, nullptr, spring);

    virtualFunction<SpringAddFn>(held.spring, VrGame::SpringAddSlot)(held.spring, nullptr, world);

    uint8_t* action = springAction(held.spring);

    if (!action || havokWorld(action) != hkWorld) {
      releaseSpring(held.spring);
      return false;
    }

    held.body  = body;
    held.ref   = ref;
    held.refId = readField<uint32_t>(ref, VrGame::FormId);
    held.mass  = candidate.mass;
    held.corpse = candidate.corpse;
    held.cutPart = candidate.cutPart;
    held.hasHandWas = false;
    held.ragdollCount = 0;
    m_heldNodeCount[uint32_t(hand)] = 0;

    // 28/10: a corpse's other bodies, drawn after the one held
    if (candidate.corpse && !candidate.cutPart && held.ref) {
      void* bodies[24] = { };
      uint32_t count = vrNpcTouchRagdollBodies(held.ref, bodies, 24);

      for (uint32_t i = 0; i < count; i++)
        if (bodies[i] != held.body)
          held.ragdoll[held.ragdollCount++] = static_cast<uint8_t*>(bodies[i]);
    }

    held.turning = false;

    if (!held.corpse)
      addTurn(held);

    // 09/11: the other player's game holds it too (a part cut off is not the same body there)
    if (!held.cutPart)
      vrNetNoteGrab(uint32_t(hand), reinterpret_cast<uintptr_t>(ref), body, held.local);

    // 11/11 (user, co-op: "he and I can take the fallen head in the hand and it shows right"): a part cut off goes to the
    // other game as our hand holds it (its bones in the hand's frame, drawn on our hand there), ours to send until it lies
    if (held.cutPart && candidate.piece)
      vrNetNotePieceGrab(uint32_t(hand), reinterpret_cast<uintptr_t>(ref), reinterpret_cast<uintptr_t>(candidate.piece));

    // The other hand took the body already, the game saw it taken
    if (shared) {
      held.filter        = other.filter;
      held.groupedFilter = other.groupedFilter;
      held.grouped       = other.grouped;
      return true;
    }

    // Held, the body neither pushes nor hurts the player
    uint32_t playerFilter = 0;
    reinterpret_cast<GetFilterFn>(VrGame::GetCollisionFilter)(player, nullptr, &playerFilter);
    uint32_t group = playerFilter >> VrGame::FilterGroupShift;

    held.filter = readField<uint32_t>(body, VrGame::BodyFilter);

    // A body let go of a moment ago still has the player's group
    for (auto r = m_released.begin(); r != m_released.end(); r++) {
      if (r->body == body) {
        held.filter = r->filter;
        releaseSpring(r->spring);
        m_released.erase(r);
        break;
      }
    }

    held.groupedFilter = (held.filter & VrGame::FilterKeptBits) | (group << VrGame::FilterGroupShift);
    held.grouped       = group != 0 && !candidate.corpse;

    if (held.grouped)
      updateFilter(body, held.groupedFilter);
    else if (group == 0 && !m_loggedNoGroup) {
      Logger::warn("VR: The player has no collision group, held objects collide with the player");
      m_loggedNoGroup = true;
    }

    // As the game's grab does
    void* extraData = ref + VrGame::RefExtraData;
    reinterpret_cast<SetActionFlagFn>(VrGame::SetActionFlag)(nullptr, extraData, VrGame::ActionOnGrab);
    virtualFunction<AddChangeFn>(ref, VrGame::RefAddChangeSlot)(ref, nullptr, VrGame::ChangeMoved);
    reinterpret_cast<NotifyGuardsFn>(VrGame::NotifyGuards)(extraData, nullptr, ref, player);
    reinterpret_cast<RemoveExtraFn>(VrGame::RemoveExtra)(extraData, nullptr, VrGame::ExtraGuarded);
    return true;
  }


  void VrPhysicsGrab::readSpring(uint8_t* hkWorld) {
    m_spring.damping       = settingFloat(VrGame::SpringDampingSetting);
    m_spring.elasticity    = settingFloat(VrGame::SpringElasticitySetting);
    m_spring.objectDamping = ObjectDamping;
    m_fullAcceleration     = settingFloat(VrGame::SpringMaxForceSetting);
    m_gravity              = vrLength(readField<VrVector3>(hkWorld, VrGame::WorldGravity));

    if (!m_loggedSpring) {
      Logger::info(str::format("VR: Hand springs: damping ", m_spring.damping,
        ", elasticity ", m_spring.elasticity,
        ", maximum force ", m_fullAcceleration,
        ", object damping ", m_spring.objectDamping,
        " (the game's ", settingFloat(VrGame::SpringObjectDampingSetting), ")",
        ", gravity ", m_gravity,
        ", Havok scale ", havokScale(),
        ", aimed ", StaleFrames + vrGrabSpringLagSteps(m_spring), " frames of the player's move ahead"));
      m_loggedSpring = true;
    }
  }


  void VrPhysicsGrab::showGroupedBodies(bool own) {
    // Only read by the rays cast before the next step, which sees the
    // filters as they were
    for (const Held& held : m_hands) {
      if (held.grab.holding() && held.grouped)
        writeField(held.body, VrGame::BodyFilter, own ? held.filter : held.groupedFilter);
    }

    for (const Released& released : m_released)
      writeField(released.body, VrGame::BodyFilter, own ? released.filter : released.groupedFilter);
  }


  uint32_t VrPhysicsGrab::handsOn(const uint8_t* body) const {
    uint32_t hands = 0;

    for (const Held& held : m_hands)
      hands += held.grab.holding() && held.body == body ? 1 : 0;

    return hands;
  }


  bool VrPhysicsGrab::stillHeld(const Held& held) const {
    uint8_t* action = springAction(held.spring);
    uint8_t* world  = action ? havokWorld(action) : nullptr;

    if (!world || world != havokWorld(held.body))
      return false;

    return reinterpret_cast<FormByIdFn>(VrGame::FormById)(held.refId) == held.ref;
  }


  namespace {
    // A body's angular velocity to turn its axes to these over TurnBackTime (the rotation vector between them)
    void turnBodyTo(uint8_t* body, const VrVector3 want[3]) {
      VrVector3 spin = { };
      float trace = 0.0f;

      for (uint32_t j = 0; j < 3; j++) {
        VrVector3 now = readField<VrVector3>(body, VrGame::BodyRotation + 0x10 * j);
        spin  = spin + cross(now, want[j]);
        trace = trace + vrDot(now, want[j]);
      }

      // |sum of now x want| = 2 sin(angle), the trace 1 + 2 cos(angle)
      float sine = vrLength(spin) * 0.5f;
      float cosine = std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f);
      float angle = std::atan2(sine, cosine);
      VrVector3 axis = sine > 1e-5f ? spin * (0.5f / sine) : VrVector3 { };
      VrVector3 velocity = axis * std::min(angle / TurnBackTime, TurnBackMost);

      alignas(16) float value[4];
      std::memcpy(value, body + BodyAngularVelocity, sizeof(value));
      value[0] = velocity.x;
      value[1] = velocity.y;
      value[2] = velocity.z;
      std::memcpy(body + BodyAngularVelocity, value, sizeof(value));
    }
  }


  namespace {
    uint8_t* bodyNode(uint8_t* body) {
      uint8_t* object = reinterpret_cast<ObjectForBodyFn>(VrGame::CollisionObjectForBody)(body);
      return object ? readField<uint8_t*>(object, VrGame::CollisionSceneObject) : nullptr;
    }

    // 11/11: the moving bodies under a part cut off (its bones'), at most 7
    void pieceBodiesBelow(uint8_t* node, uint32_t depth, uint8_t** bodies, uint32_t& count) {
      if (!node || depth > 20 || count >= 7 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(node), VrGame::ObjectCollision + sizeof(uintptr_t)))
        return;

      uint8_t* collision = readField<uint8_t*>(node, VrGame::ObjectCollision);
      uint8_t* bhk  = collision ? reinterpret_cast<GetPartFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : nullptr;
      uint8_t* body = bhk ? readField<uint8_t*>(bhk, VrGame::RefObjectHavok) : nullptr;

      if (body && havokWorld(body) && readField<uint8_t>(body, VrGame::BodyMotionType) != VrGame::MotionKeyframed
       && readField<uint8_t>(body, VrGame::BodyMotionType) != VrGame::MotionFixed)
        bodies[count++] = body;

      uintptr_t asNode = vrGameAsNode(reinterpret_cast<uintptr_t>(node));

      if (!asNode)
        return;

      auto children = readField<uint8_t* const*>(reinterpret_cast<uint8_t*>(asNode), VrGame::NodeChildren);
      uint16_t many = readField<uint16_t>(reinterpret_cast<uint8_t*>(asNode), VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < many; i++)
        pieceBodiesBelow(children[i], depth + 1, bodies, count);
    }

    // The world transforms below a node worked out again from it, but the bones placed themselves
    void refreshBelow(uint8_t* node, const uint8_t* const* placed, uint32_t placedCount, uint32_t depth) {
      uintptr_t asNode = depth < 20 ? vrGameAsNode(reinterpret_cast<uintptr_t>(node)) : 0;

      if (!asNode)
        return;

      auto children = readField<uint8_t* const*>(reinterpret_cast<uint8_t*>(asNode), VrGame::NodeChildren);
      uint16_t count = readField<uint16_t>(reinterpret_cast<uint8_t*>(asNode), VrGame::NodeChildCount);
      VrGameRotation r = readField<VrGameRotation>(node, VrGame::ObjectWorldRotation);
      VrVector3 p = readField<VrVector3>(node, VrGame::ObjectWorldTranslation);
      float s = readField<float>(node, VrGame::ObjectWorldScale);

      for (uint16_t i = 0; children && i < count; i++) {
        uint8_t* child = children[i];
        bool own = false;

        for (uint32_t k = 0; k < placedCount; k++)
          own |= placed[k] == child;

        if (!child || own)
          continue;

        writeField(child, VrGame::ObjectWorldRotation, r * readField<VrGameRotation>(child, VrGame::ObjectLocalRotation));
        writeField(child, VrGame::ObjectWorldTranslation, p + (r * readField<VrVector3>(child, VrGame::ObjectLocalTranslation)) * s);
        writeField(child, VrGame::ObjectWorldScale, s * readField<float>(child, VrGame::ObjectLocalScale));
        refreshBelow(child, placed, placedCount, depth + 1);
      }
    }
  }


  void VrPhysicsGrab::captureImpaleNode(uint8_t* body) {
    uint8_t* node = body ? bodyNode(body) : nullptr;

    if (!node || m_impaleNodeCount >= m_impaleNodes.size())
      return;

    const VrGameCameraPose& tip = m_bladeTip;
    VrGameRotation r = readField<VrGameRotation>(node, VrGame::ObjectWorldRotation);
    VrVector3 p = readField<VrVector3>(node, VrGame::ObjectWorldTranslation) - tip.position;
    ImpaleNode& n = m_impaleNodes[m_impaleNodeCount++];
    n.node = node;

    for (uint32_t c = 0; c < 3; c++) {
      VrVector3 axis = { r.m[0][c], r.m[1][c], r.m[2][c] };
      n.axes[c] = VrVector3 { vrDot(tip.right, axis), vrDot(tip.forward, axis), vrDot(tip.up, axis) };
    }

    n.at = VrVector3 { vrDot(tip.right, p), vrDot(tip.forward, p), vrDot(tip.up, p) };
  }


  void VrPhysicsGrab::captureHeldNode(VrHand hand, uint8_t* body, const VrGameCameraPose& pose) {
    uint8_t* node = body ? bodyNode(body) : nullptr;
    uint32_t& count = m_heldNodeCount[uint32_t(hand)];

    if (!node || count >= m_heldNodes[uint32_t(hand)].size())
      return;

    VrGameRotation r = readField<VrGameRotation>(node, VrGame::ObjectWorldRotation);
    VrVector3 p = readField<VrVector3>(node, VrGame::ObjectWorldTranslation) - pose.position;
    ImpaleNode& n = m_heldNodes[uint32_t(hand)][count++];
    n.node = node;

    for (uint32_t c = 0; c < 3; c++) {
      VrVector3 axis = { r.m[0][c], r.m[1][c], r.m[2][c] };
      n.axes[c] = VrVector3 { vrDot(pose.right, axis), vrDot(pose.forward, axis), vrDot(pose.up, axis) };
    }

    n.at = VrVector3 { vrDot(pose.right, p), vrDot(pose.forward, p), vrDot(pose.up, p) };
  }


  void VrPhysicsGrab::driveHeld(VrHand hand, Held& held, const VrGameCameraPose& pose) {
    if (!havokWorld(held.body))
      return;

    float scale = havokScale();
    float step  = std::max(m_stepTime, 1.0f / 120.0f);
    VrVector3 target = held.grab.target(pose);
    VrVector3 point  = bodyPointToWorld(held.body, held.local) * (1.0f / scale);

    // The hand's own speed (its moves, the steps, the turns), its gap closed in an update (a corpse half as fast)
    VrVector3 carried = held.hasHandWas ? (pose.position - held.handWas) * (1.0f / step) : VrVector3 { };
    held.handWas    = pose.position;
    held.hasHandWas = true;

    VrVector3 closing = (target - point) * ((held.cutPart ? 1.0f : held.massKept ? CorpseHeldClosing : CorpseClosing) / step);
    float most = (held.massKept ? CorpseHeldFastest : ImpaleFastest) * VrGameUnitsPerMetre;
    float closingSpeed = vrLength(closing);

    if (closingSpeed > most)
      closing = closing * (most / closingSpeed);

    VrVector3 velocity = (closing + carried) * scale;

    auto setVelocity = [] (uint8_t* body, const VrVector3& v, float share) {
      alignas(16) float value[4];
      std::memcpy(value, body + BodyLinearVelocity, sizeof(value));
      value[0] += (v.x - value[0]) * share;
      value[1] += (v.y - value[1]) * share;
      value[2] += (v.z - value[2]) * share;
      std::memcpy(body + BodyLinearVelocity, value, sizeof(value));
    };

    // Held by both hands, the other hand's drive does it
    if (handsOn(held.body) > 1 && hand == VrHand::Right)
      return;

    // A part cut off as the part on the blade, its other bodies with it; a corpse's held body only, part of the way
    // (the rest of him floppy, his joints not pulled apart)
    setVelocity(held.body, velocity, held.cutPart || held.massKept ? 1.0f : CorpseFollow);

    // 05/11: how far behind the hand he is (the print's complaint), a line a second at most
    if (held.corpse && !held.cutPart) {
      static auto logged = std::chrono::steady_clock::now();
      static uint32_t logs = 0;
      auto now = std::chrono::steady_clock::now();

      if (logs < 200 && now - logged > std::chrono::seconds(1)) {
        logged = now;
        logs++;
        Logger::info(str::format("VR: Corpse held by the ", handName(hand), " hand: ", int(vrLength(target - point) * 100.0f / VrGameUnitsPerMetre),
          " cm behind it, the hand moving ", vrLength(carried) / VrGameUnitsPerMetre, " m/s", held.massKept ? "" : ", not made heavy"));
      }
    }

    for (uint32_t f = 0; held.cutPart && f < held.followerCount; f++)
      if (havokWorld(held.followers[f]))
        setVelocity(held.followers[f], velocity, 1.0f);

    // A part cut off, once in the palm, drawn there
    if (held.cutPart && !m_heldNodeCount[uint32_t(hand)] && vrLength(target - point) < 0.03f * VrGameUnitsPerMetre) {
      captureHeldNode(hand, held.body, pose);

      for (uint32_t f = 0; f < held.followerCount; f++)
        captureHeldNode(hand, held.followers[f], pose);

      Logger::info(str::format("VR: The ", handName(hand), " hand's part cut off is in its palm, drawn there as it moves"));
    }
  }


  void VrPhysicsGrab::poseHeld() {
    for (uint32_t h = 0; h < VrHandCount; h++) {
      const Held& held = m_hands[h];
      uint32_t count = m_heldNodeCount[h];

      if (!count || !held.grab.holding() || !held.cutPart || !m_input[h].tracked || handsOn(held.body) > 1
       || (h == uint32_t(VrHand::Right) && m_impaled))
        continue;

      const VrGameCameraPose& pose = m_input[h].pose;
      uint8_t* placed[7] = { };
      bool valid = true;

      for (uint32_t i = 0; i < count && valid; i++) {
        const ImpaleNode& n = m_heldNodes[h][i];

        if (!VrGameMemory::readable(reinterpret_cast<uintptr_t>(n.node), 0xA0)) {
          valid = false;
          break;
        }

        VrGameRotation r;

        for (uint32_t c = 0; c < 3; c++) {
          VrVector3 axis = pose.right * n.axes[c].x + pose.forward * n.axes[c].y + pose.up * n.axes[c].z;
          r.m[0][c] = axis.x;
          r.m[1][c] = axis.y;
          r.m[2][c] = axis.z;
        }

        writeField(n.node, VrGame::ObjectWorldRotation, r);
        writeField(n.node, VrGame::ObjectWorldTranslation,
          pose.position + pose.right * n.at.x + pose.forward * n.at.y + pose.up * n.at.z);
        placed[i] = n.node;
      }

      for (uint32_t i = 0; valid && i < count; i++)
        refreshBelow(m_heldNodes[h][i].node, placed, count, 0);
    }

    // 11/11 (co-op): the other game's parts cut off drawn where his game has them; the ones in our hands read as drawn now
    // for the other game
    posePieces();
    vrNetCapturePieces();
  }


  void VrPhysicsGrab::poseImpaled() {
    const Held& held = m_hands[uint32_t(VrHand::Right)];

    if (!m_impaled || !m_hasBlade || !held.body || handsOn(held.body) > 1 || !m_impaleNodeCount)
      return;

    const VrGameCameraPose& tip = m_bladeTip;
    float alongLength = vrLength(m_bladeAlong);
    VrVector3 back = alongLength > 1e-3f ? m_bladeAlong * (-m_impaleDepth / alongLength) : VrVector3 { };
    uint8_t* placed[7] = { };

    for (uint32_t i = 0; i < m_impaleNodeCount; i++) {
      const ImpaleNode& n = m_impaleNodes[i];

      if (!VrGameMemory::readable(reinterpret_cast<uintptr_t>(n.node), 0xA0))
        return;

      VrGameRotation r;

      for (uint32_t c = 0; c < 3; c++) {
        VrVector3 axis = tip.right * n.axes[c].x + tip.forward * n.axes[c].y + tip.up * n.axes[c].z;
        r.m[0][c] = axis.x;
        r.m[1][c] = axis.y;
        r.m[2][c] = axis.z;
      }

      writeField(n.node, VrGame::ObjectWorldRotation, r);
      writeField(n.node, VrGame::ObjectWorldTranslation,
        tip.position + tip.right * n.at.x + tip.forward * n.at.y + tip.up * n.at.z + back);
      placed[i] = n.node;
    }

    for (uint32_t i = 0; i < m_impaleNodeCount; i++)
      refreshBelow(m_impaleNodes[i].node, placed, m_impaleNodeCount, 0);
  }


  void VrPhysicsGrab::keepTurn(Held& held, const VrGameCameraPose& pose, bool keep) {
    held.turnKept = keep && held.body;

    if (!held.turnKept)
      return;

    const VrVector3 hand[3] = { pose.right, pose.forward, pose.up };
    VrVector3 main[3];

    // Each of the body's axes in the hand's
    for (uint32_t j = 0; j < 3; j++) {
      main[j] = readField<VrVector3>(held.body, VrGame::BodyRotation + 0x10 * j);
      held.turnIn[j] = VrVector3 { vrDot(hand[0], main[j]), vrDot(hand[1], main[j]), vrDot(hand[2], main[j]) };
    }

    // The part's other bodies' axes in the body's
    for (uint32_t f = 0; f < held.followerCount; f++) {
      for (uint32_t j = 0; j < 3; j++) {
        VrVector3 axis = readField<VrVector3>(held.followers[f], VrGame::BodyRotation + 0x10 * j);
        held.followerIn[f][j] = VrVector3 { vrDot(main[0], axis), vrDot(main[1], axis), vrDot(main[2], axis) };
      }
    }
  }


  void VrPhysicsGrab::takeWholePart(Candidate& candidate, Held& held) {
    held.followerCount = 0;

    if (!candidate.cutPart)
      return;

    void* heaviest = nullptr;
    void* others[6] = { };
    uint32_t otherCount = 0;

    if (!vrNpcTouchCutPartBodies(candidate.body, heaviest, others, otherCount) || !heaviest) {
      // 11/11 (user, co-op: "take the fallen head in the hand"): a part cut off a while ago, or by the other player's cut
      // done here (not the NPC touch's last cut): its own bodies under its piece's node, held by the heaviest as that one
      uint8_t* bodies[7] = { };
      uint32_t found = 0;
      pieceBodiesBelow(candidate.piece, 0, bodies, found);
      bool touched = false;

      for (uint32_t i = 0; i < found; i++)
        touched = touched || bodies[i] == candidate.body;

      if (!touched || !found)
        return;

      uint32_t best = 0;

      for (uint32_t i = 1; i < found; i++) {
        if (readField<float>(bodies[i], VrGame::BodyInverseMass) < readField<float>(bodies[best], VrGame::BodyInverseMass))
          best = i;
      }

      heaviest = bodies[best];
      otherCount = 0;

      for (uint32_t i = 0; i < found && otherCount < 6; i++) {
        if (i != best)
          others[otherCount++] = bodies[i];
      }

      if (m_loggedPieceBodies < 20) {
        m_loggedPieceBodies++;
        const char* name = readField<const char*>(candidate.piece, VrGame::ObjectName);
        Logger::info(str::format("VR: A part cut off ('", name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4) ? name : "?",
          "', not the last cut here) held whole: by its heaviest body, ", otherCount, " more following its turn"));
      }
    }

    candidate.body = static_cast<uint8_t*>(heaviest);
    float inverseMass = readField<float>(candidate.body, VrGame::BodyInverseMass);

    if (inverseMass > 0.0f)
      candidate.mass = 1.0f / inverseMass;

    for (uint32_t i = 0; i < otherCount; i++)
      if (havokWorld(static_cast<uint8_t*>(others[i])))
        held.followers[held.followerCount++] = static_cast<uint8_t*>(others[i]);
  }


  void VrPhysicsGrab::turnBack(Held& held, const VrGameCameraPose& pose) {
    if (!held.body || !havokWorld(held.body))
      return;

    VrVector3 want[3];

    for (uint32_t j = 0; j < 3; j++)
      want[j] = pose.right * held.turnIn[j].x + pose.forward * held.turnIn[j].y + pose.up * held.turnIn[j].z;

    turnBodyTo(held.body, want);

    // 28/10: the part's other bodies as stiff with it
    for (uint32_t f = 0; f < held.followerCount; f++) {
      if (!havokWorld(held.followers[f]))
        continue;

      VrVector3 followerWant[3];

      for (uint32_t j = 0; j < 3; j++)
        followerWant[j] = want[0] * held.followerIn[f][j].x + want[1] * held.followerIn[f][j].y + want[2] * held.followerIn[f][j].z;

      turnBodyTo(held.followers[f], followerWant);
    }
  }


  bool VrPhysicsGrab::moveTarget(Held& held, const VrGameCameraPose& pose) {
    VrVector3 target = held.grab.target(pose) + m_lead;
    VrVector3 point  = bodyPointToWorld(held.body, held.local) * (1.0f / havokScale());

    if (vrLength(point - target) > (held.corpse ? CorpseStretch : MaxStretch))
      return false;

    // A second hand on the body, or one let go, changes its strength; 29/10: walking, more of it
    float speed = m_stepTime > 1e-4f ? vrLength(m_playerStep) / (m_stepTime * VrGameUnitsPerMetre) : 0.0f;
    float walking = 1.0f + (WalkForce - 1.0f) * std::min(speed / WalkForceSpeed, 1.0f);
    // 02/11 (user: killed while held, the body must stay in the hand, physical, where it is held; the log: taken back
    // 68 cm off, it stayed on the ground): a body that died held is held up with its whole ragdoll hanging from the
    // part held (Hard Bullet holds a body up by one hand), not at the part's own weight
    constexpr float DeathHoldG = 20.0f;
    float force = vrGrabMaxAcceleration(held.mass, handsOn(held.body), m_fullAcceleration, m_gravity) * walking;

    if (held.deathHold)
      force = std::max(force, DeathHoldG * m_gravity);

    writeField(springAction(held.spring), VrGame::SpringActionMaxForce, force);

    reinterpret_cast<SpringSetTargetFn>(VrGame::SpringSetTarget)(held.spring, nullptr, &target);
    return true;
  }


  void VrPhysicsGrab::addTurn(Held& held) {
    uint8_t* action = springAction(held.spring);

    for (uint32_t i = 0; i < held.callbacks.size(); i++)
      held.callbacks[i] = readField<uint32_t>(action, VrGame::SpringActionCallbacks + 4 * i);

    // Not the action's to free; Havok steps after the player's update
    writeField(action, VrGame::SpringActionCallbacks, reinterpret_cast<uintptr_t>(g_turnCallbacks));
    writeField(action, VrGame::SpringActionCallbacks + 0x8, VrGame::HavokArrayForeignStorage | 1u);
    writeField(action, VrGame::SpringActionCallbacks + 0x4, 1u);
  }


  void VrPhysicsGrab::updateTurn(VrHand hand, Held& held, const VrGameCameraPose& pose) {
    bool turning = !held.corpse && handsOn(held.body) == 1;

    if (!turning) {
      stopTurn(hand, held);
      return;
    }

    VrGrabFrame handFrame = vrGrabHandFrame(pose);

    // Grabbed, or the other hand let go: the rotation the body has now (a fallen magazine: its grip's)
    if (!held.turning)
      held.frame = held.posed ? held.posedFrame : vrGrabFrameToLocal(handFrame, bodyFrame(held.body));

    held.turning = true;

    float strength = m_fullAcceleration > 0.0f
      ? vrGrabMaxAcceleration(held.mass, 1, m_fullAcceleration, m_gravity) / m_fullAcceleration
      : 1.0f;

    std::lock_guard<std::mutex> lock(g_turnLock);
    Turn& turn = g_turns[uint32_t(hand)];
    turn.action = springAction(held.spring);
    turn.target = vrGrabFrameFromLocal(handFrame, held.frame);
    turn.local  = held.local;
    turn.spring = m_spring;
    turn.maxAcceleration = MaxTurnAcceleration * strength;
  }


  void VrPhysicsGrab::updateCorrection(uint8_t* player, VrHand hand, Held& held, const VrGameCameraPose& pose) {
    // A pulled object is on its way to the hand
    if (held.grab.pulling())
      return;

    VrVector3 point = bodyPointToWorld(held.body, held.local) * (1.0f / havokScale());

    VrGrabFrame onBody;

    if (held.turning)
      onBody = vrGrabFrameFromLocal(bodyFrame(held.body), vrGrabFrameInverse(held.frame));

    Correction& correction = m_corrections[uint32_t(hand)];
    correction.value = vrGrabHandCorrection(pose, held.grab.offset(), point, held.turning ? &onBody : nullptr);

    // 29/10 (user: the hand stretched to what it holds): it stays near its controller, what it holds comes to it
    float most = (held.corpse ? MaxHandOnCorpse : MaxHandOnObject) * VrGameUnitsPerMetre;
    float moved = vrLength(correction.value.translation);

    if (moved > most)
      correction.value.translation = correction.value.translation * (most / moved);

    // 13/11: MODWVR's palm on the surface: the drawn hand slid along its palm's normal,
    // in the hand's frame as turned by the correction
    if (vrLength(held.palmShift) > 1e-4f) {
      VrVector3 slide = pose.forward * held.palmShift.x + pose.up * held.palmShift.y + pose.right * held.palmShift.z;
      float angle = vrLength(correction.value.rotation);

      if (angle > 1e-6f)
        slide = vrRotate(vrQuaternionFromAxisAngle(correction.value.rotation * (1.0f / angle), angle), slide);

      correction.value.translation = correction.value.translation + slide;
    }

    correction.value.palm  = held.palm;
    correction.value.pivot = held.grab.offset();
    correction.valid = true;

    // Once, where the hand keeps the object (30/10: a fallen magazine, as the reload closes them on it)
    if (!held.fitted && held.posed && vrMagazineDropCurls(held.refId, held.fingers))
      held.fitted = true;

    if (!held.fitted && m_hasRig[uint32_t(hand)])
      fitFingers(player, hand, held, vrGrabCorrectHand(pose, correction.value));
  }


  void VrPhysicsGrab::fitFingers(uint8_t* player, VrHand hand, Held& held, const VrGameCameraPose& drawn) {
    uint8_t* world = nullptr;

    if (!referenceWorld(player, &world) || !world)
      return;

    uint32_t playerFilter = 0;
    reinterpret_cast<GetFilterFn>(VrGame::GetCollisionFilter)(player, nullptr, &playerFilter);

    // As the probe: the held body has the player's group
    uint32_t group     = playerFilter >> VrGame::FilterGroupShift;
    uint32_t rayFilter = (group << VrGame::FilterGroupShift) | VrGame::LayerItemPick;
    uint32_t rays = 0;

    auto ray = [world, rayFilter, &rays] (const VrVector3& from, const VrVector3& to) {
      alignas(16) uint8_t pick[VrGame::PickDataSize];
      VrVector3 length = to - from;
      rays += 1;

      reinterpret_cast<PickConstructFn>(VrGame::PickDataConstruct)(pick, nullptr);
      reinterpret_cast<PickSetFilterFn>(VrGame::PickDataSetFilter)(pick, nullptr, rayFilter);
      reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetFrom)(pick, nullptr, &from);
      reinterpret_cast<PickSetPointFn>(VrGame::PickDataSetLength)(pick, nullptr, &length);

      return virtualFunction<PickObjectFn>(world, VrGame::WorldPickObjectSlot)(world, nullptr, pick);
    };

    // 13/11: MODWVR's finger capsules on an object (bWrapFingers: fFingerRadius + fSkinClearance)
    const VrGrabModwvrSettings& tt = vrGrabModwvrSettings();
    float pad = tt.wrapFingers && !held.corpse && !held.cutPart ? (tt.fingerRadius + tt.skinClearance) * VrGameUnitsPerMetre : 0.0f;

    showGroupedBodies(true);
    held.fingers = vrFitFingers(m_rigs[uint32_t(hand)], hand, drawn, ray, pad);
    showGroupedBodies(false);
    held.fitted = true;

    if (m_loggedFits < MaxLoggedFits) {
      const VrFingerCurls& c = held.fingers;
      Logger::info(str::format("VR: The ", handName(hand), " hand's fingers close on ", hexId(held.refId),
        " to ", c[0], " ", c[1], " ", c[2], " ", c[3], " ", c[4], " (thumb to little finger) with ", rays,
        " rays, the palm turned ", int32_t(vrLength(held.palm) * 57.29578f), " degrees towards it",
        pad > 0.0f ? str::format(", fingers as capsules of ", pad * 100.0f / VrGameUnitsPerMetre, " cm") : std::string(),
        held.palmHow ? str::format(", palm (MODWVR): ", held.palmHow, ", slid ",
          int32_t(vrLength(held.palmShift) * 100.0f / VrGameUnitsPerMetre), " cm") : std::string()));
      m_loggedFits++;
    }
  }


  bool VrPhysicsGrab::storable(const Held& held, VrHand hand) const {
    if (!m_canStore || held.corpse || !held.ref)
      return false;

    // Not while the other hand still holds it
    const Held& other = m_hands[uint32_t(hand) ^ 1u];

    if (other.grab.holding() && other.body == held.body)
      return false;

    if (reinterpret_cast<FormByIdFn>(VrGame::FormById)(held.refId) != held.ref)
      return false;

    uint8_t* base = readField<uint8_t*>(held.ref, VrGame::RefBaseForm);

    if (!base)
      return false;

    uint8_t type = readField<uint8_t>(base, VrGame::FormType);

    for (uint8_t item : VrGame::InventoryFormTypes) {
      if (type == item)
        return true;
    }

    return false;
  }


  void VrPhysicsGrab::store(uint8_t* player, VrHand hand, Held& held) {
    uint8_t* ref   = held.ref;
    uint32_t refId = held.refId;

    // Let go first: picking the item up takes its reference out of the world
    release(held);
    held.grab.drop();

    bool taken = reinterpret_cast<RefActivateFn>(VrGame::RefActivate)(ref, nullptr, player, false, nullptr, 1);

    if (taken)
      m_events.stored[uint32_t(hand)] = true;
    else
      m_events.released[uint32_t(hand)] = true;

    if (m_loggedStores < MaxLoggedStores) {
      Logger::info(str::format("VR: The ", handName(hand), " hand let go of ", hexId(refId), " at the chest, ",
        taken ? "the game picked it up" : "the game's activation refused it, it falls"));
      m_loggedStores++;
    }
  }


  void VrPhysicsGrab::setFingerRig(VrHand hand, const VrFingerRig* rig) {
    m_hasRig[uint32_t(hand)] = rig != nullptr;

    if (rig)
      m_rigs[uint32_t(hand)] = *rig;
  }


  void VrPhysicsGrab::stopTurn(VrHand hand, Held& held) {
    held.turning = false;

    std::lock_guard<std::mutex> lock(g_turnLock);
    g_turns[uint32_t(hand)].action = nullptr;
  }


  void VrPhysicsGrab::release(Held& held) {
    if (!held.spring)
      return;

    VrHand hand = &held == &m_hands[0] ? VrHand(0) : VrHand(1);
    held.palmShift = VrVector3();
    held.palmHow   = nullptr;
    stopTurn(hand, held);
    vrNetNoteRelease(uint32_t(hand));

    if (uint8_t* action = springAction(held.spring); action && !held.corpse) {
      for (uint32_t i = 0; i < held.callbacks.size(); i++)
        writeField(action, VrGame::SpringActionCallbacks + 4 * i, held.callbacks[i]);
    }

    Held& other = &held == &m_hands[0] ? m_hands[1] : m_hands[0];
    bool shared = other.grab.holding() && other.body == held.body;

    uint8_t* action = springAction(held.spring);

    if (held.dampingKept) {
      for (uint32_t i = 0; i < held.ragdollCount; i++) {
        uint8_t* b = held.ragdoll[i];

        if (VrGameMemory::readable(reinterpret_cast<uintptr_t>(b) + HeldBodyAngularDamping, 4) && havokWorld(b)) {
          writeField(b, HeldBodyLinearDamping, held.dampingWas[i][0]);
          writeField(b, HeldBodyAngularDamping, held.dampingWas[i][1]);
        }
      }

      held.dampingKept = false;
    }

    // 05/11: its own weight back, the other hand's care if it holds the same part
    if (held.massKept) {
      if (shared) {
        other.massKept = true;
        other.inverseMassWas = held.inverseMassWas;
      } else if (action && havokWorld(action) && havokWorld(held.body)) {
        writeField(held.body, VrGame::BodyInverseMass, held.inverseMassWas);
      }

      held.massKept = false;
    }

    if (action && havokWorld(action)) {
      virtualFunction<SpringRemoveFn>(held.spring, VrGame::SpringRemoveSlot)(held.spring, nullptr);

      // So that it does not sleep where it was let go
      if (havokWorld(held.body))
        reinterpret_cast<ActivateFn>(VrGame::EntityActivate)(held.body, nullptr);
    }

    // Still held by the other hand, whose spring keeps the body alive
    if (shared) {
      releaseSpring(held.spring);
      held.body    = nullptr;
      held.ref     = nullptr;
      held.refId   = 0;
      held.mass    = 0.0f;
      held.corpse  = false;
    held.corpse  = false;
      held.grouped = false;
      return;
    }

    if (reinterpret_cast<FormByIdFn>(VrGame::FormById)(held.refId) == held.ref) {
      reinterpret_cast<SetActionFlagFn>(VrGame::SetActionFlag)(nullptr,
        held.ref + VrGame::RefExtraData, VrGame::ActionOnRelease);
    }

    // The spring keeps the body alive until its own filter is back
    if (held.grouped) {
      Released released;
      released.spring = held.spring;
      released.body   = held.body;
      released.filter = held.filter;
      released.groupedFilter = held.groupedFilter;
      m_released.push_back(released);
      held.spring = nullptr;
    } else {
      releaseSpring(held.spring);
    }

    held.body    = nullptr;
    held.ref     = nullptr;
    held.refId   = 0;
    held.mass    = 0.0f;
    held.corpse  = false;
    held.grouped = false;
  }


  uint8_t* VrPhysicsGrab::remoteReference(uint32_t ref, uint32_t base, const VrVector3& at) const {
    // 11/11 (passo 3): New Vegas Co-op's own NPC map first (a guest's copy of the host's NPC has its own id)
    if (uintptr_t mapped = vrNetBridgeActor(ref, base))
      return reinterpret_cast<uint8_t*>(mapped);

    // The game's and the mods' references have the same id on both PCs
    if ((ref >> 24) != 0xFF) {
      uint8_t* form = reinterpret_cast<FormByIdFn>(VrGame::FormById)(ref);

      // 11/11 (the review A3: the id is the other player's; a weapon's, a base NPC's, a cell's or a quest's form went on
      // to the reference's 3D slot of its vtable, another function): a reference only, its vtable in the game's executable
      if (form && vrNetFormIsReference(form) && readField<uint32_t>(form, VrGame::FormId) == ref)
        return form;

      if (form && !vrNetFormIsReference(form)) {
        static uint32_t said = 0;

        if (said++ < 10)
          Logger::warn(str::format("VR: Grab: the other player holds ", std::hex, ref, std::dec, ", here not a reference: the nearest of its kind looked for"));
      }
    }

    // One made while playing has its own id on each: the nearest actor of the same kind where it was
    if (!base || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
      return nullptr;

    auto actors = *reinterpret_cast<uint8_t* const* const*>(VrGame::ProcessActors);
    auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
    uint8_t* best = nullptr;
    float bestFar = 5.0f * VrGameUnitsPerMetre;

    for (uint32_t i = 0; actors && end <= 4096 && i < end; i++) {
      uint8_t* actor = actors[i];

      if (!actor || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actor), VrGame::RefLocation + sizeof(VrVector3)))
        continue;

      uint8_t* kind = readField<uint8_t*>(actor, VrGame::RefBaseForm);

      if (!kind || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(kind), VrGame::FormId + 4) || readField<uint32_t>(kind, VrGame::FormId) != base)
        continue;

      float distance = vrLength(readField<VrVector3>(actor, VrGame::RefLocation) - at);

      if (distance < bestFar) {
        bestFar = distance;
        best = actor;
      }
    }

    return best;
  }


  void VrPhysicsGrab::releaseRemote(Remote& remote) {
    if (remote.spring) {
      uint8_t* action = springAction(remote.spring);

      if (action && havokWorld(action)) {
        virtualFunction<SpringRemoveFn>(remote.spring, VrGame::SpringRemoveSlot)(remote.spring, nullptr);

        if (remote.body && havokWorld(remote.body))
          reinterpret_cast<ActivateFn>(VrGame::EntityActivate)(remote.body, nullptr);
      }

      releaseSpring(remote.spring);
      Logger::info(str::format("VR: Grab: the other player let go of ", hexId(remote.ref), ": our spring on it let go"));
    }

    remote = Remote();
  }


  void VrPhysicsGrab::updateRemote(uint8_t* player) {
    (void)player;
    VrNetRemoteGrab grabs[40];
    uint32_t count = vrNetRemoteGrabs(grabs, 40);
    auto now = std::chrono::steady_clock::now();
    // 10/11 (the crash at 22:03: Havok's world operations, each spring added or taken away one of them, run one inside
    // another until the stack ran out, after 32 springs came at once): one new spring a frame at most
    uint32_t madeThisFrame = 0;

    // What is no longer held there, or has left Havok's world here, let go of; 10/11 (the review: a peer gone, the
    // option off, let go of up to 40 at once, the crash's Havok queue): two a frame at most
    uint32_t letGoThisFrame = 0;

    for (Remote& remote : m_remote) {
      if (!remote.key || letGoThisFrame >= 2)
        continue;

      bool still = false;

      for (uint32_t i = 0; i < count; i++)
        still = still || (grabs[i].key == remote.key && grabs[i].ref == remote.ref && grabs[i].index == remote.index);

      bool lost = remote.spring && (!remote.body || !havokWorld(remote.body) || !springAction(remote.spring) || !havokWorld(springAction(remote.spring)));

      if (!still || lost) {
        if (remote.spring)
          letGoThisFrame++;

        releaseRemote(remote);
      }
    }

    for (uint32_t i = 0; i < count; i++) {
      const VrNetRemoteGrab& grab = grabs[i];
      Remote* slot = nullptr;

      for (Remote& remote : m_remote) {
        if (remote.key == grab.key && remote.ref == grab.ref && remote.index == grab.index)
          slot = &remote;
      }

      if (slot && slot->failed) {
        if (now < slot->retry)
          continue;

        slot->failed = false;
      }

      if (!slot || !slot->spring) {
        if (madeThisFrame >= 1)
          continue;

        if (!slot) {
          for (Remote& remote : m_remote) {
            if (!slot && !remote.key)
              slot = &remote;
          }
        }

        if (!slot)
          continue;

        slot->key   = grab.key;
        slot->ref   = grab.ref;
        slot->index = grab.index;

        auto fail = [&] (const char* why) {
          slot->failed = true;
          slot->retry  = now + std::chrono::seconds(1);
          static uint32_t logs = 0;

          if (logs++ < 20)
            Logger::info(str::format("VR: Grab: the other player holds ", hexId(grab.ref), ", not held here: ", why));
        };

        uint8_t* ref = remoteReference(grab.ref, grab.base, grab.at);

        if (!ref) {
          fail("not found here");
          continue;
        }

        uint8_t* body = nullptr;

        if (grab.index >= 0) {
          void* bodies[24] = { };
          uint32_t bodyCount = vrNpcTouchRagdollBodies(ref, bodies, 24);

          if (uint32_t(grab.index) < bodyCount)
            body = static_cast<uint8_t*>(bodies[grab.index]);
        } else {
          uint8_t* scene     = virtualFunction<Get3DFn>(ref, VrGame::RefGet3DSlot)(ref, nullptr);
          uint8_t* collision = scene ? reinterpret_cast<FindCollisionFn>(VrGame::FindFirstCollisionObject)(scene) : nullptr;
          uint8_t* bhkBody   = collision ? reinterpret_cast<GetPartFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : nullptr;
          body = bhkBody ? readField<uint8_t*>(bhkBody, VrGame::RefObjectHavok) : nullptr;
        }

        if (!body || !havokWorld(body)) {
          fail(grab.index >= 0 ? "its ragdoll's body is not here (alive here still?)" : "no body");
          continue;
        }

        uint8_t motion = readField<uint8_t>(body, VrGame::BodyMotionType);

        if (motion == VrGame::MotionKeyframed || motion == VrGame::MotionFixed) {
          fail("its body is fixed or moved by the game here (alive here still?)");
          continue;
        }

        // Our own hand's: ours goes first
        if (m_hands[0].body == body || m_hands[1].body == body) {
          fail("our hand holds it too");
          continue;
        }

        uint8_t* world = nullptr;
        uint8_t* hkWorld = referenceWorld(ref, &world);

        if (!hkWorld || hkWorld != havokWorld(body)) {
          fail("not in the same Havok world");
          continue;
        }

        readSpring(hkWorld);
        float scale = havokScale();
        float inverseMass = readField<float>(body, VrGame::BodyInverseMass);
        float mass = inverseMass > 1e-4f ? 1.0f / inverseMass : 10.0f;
        // A corpse's part brings his whole body: as a body that died held, held up with it hanging
        constexpr float DeathHoldG = 20.0f;
        slot->force = vrGrabMaxAcceleration(mass, 1, m_fullAcceleration, m_gravity);

        if (grab.index >= 0)
          slot->force = std::max(slot->force, DeathHoldG * m_gravity);

        alignas(16) uint8_t info[VrGame::SpringInfoSize];
        reinterpret_cast<SpringInfoFn>(VrGame::SpringInfoConstruct)(info, nullptr);
        writeField(info, VrGame::SpringInfoBody, body);
        writeVector4(info, VrGame::SpringInfoLocalPoint, grab.local);
        writeVector4(info, VrGame::SpringInfoTarget, grab.target * scale);
        writeField(info, VrGame::SpringInfoDamping,       m_spring.damping);
        writeField(info, VrGame::SpringInfoElasticity,    m_spring.elasticity);
        writeField(info, VrGame::SpringInfoMaxForce,      slot->force);
        writeField(info, VrGame::SpringInfoObjectDamping, m_spring.objectDamping);

        void* memory = reinterpret_cast<NiNewFn>(VrGame::NiNew)(VrGame::SpringSize);

        if (!memory) {
          fail("no memory for a spring");
          continue;
        }

        void* spring = reinterpret_cast<SpringConstructFn>(VrGame::SpringConstruct)(memory, nullptr, info);
        reinterpret_cast<SpringAssignFn>(VrGame::SpringAssign)(&slot->spring, nullptr, spring);
        virtualFunction<SpringAddFn>(slot->spring, VrGame::SpringAddSlot)(slot->spring, nullptr, world);
        uint8_t* action = springAction(slot->spring);

        if (!action || havokWorld(action) != hkWorld) {
          releaseSpring(slot->spring);
          fail("the spring did not go into its world");
          continue;
        }

        slot->body = body;
        madeThisFrame++;
        reinterpret_cast<ActivateFn>(VrGame::EntityActivate)(body, nullptr);
        Logger::info(str::format("VR: Grab: the other player holds ", hexId(grab.ref),
          grab.index >= 0 ? str::format(" by its ragdoll's body ", grab.index) : std::string(""), ": held here too, to his hand (", mass, " kg)"));
      }

      writeField(springAction(slot->spring), VrGame::SpringActionMaxForce, slot->force);
      VrVector3 target = grab.target;
      reinterpret_cast<SpringSetTargetFn>(VrGame::SpringSetTarget)(slot->spring, nullptr, &target);
    }
  }


  void VrPhysicsGrab::restoreFilters(uint8_t* player) {
    VrVector3 playerPosition = readField<VrVector3>(player, VrGame::RefLocation);
    float toGame = 1.0f / havokScale();

    for (size_t i = 0; i < m_released.size(); ) {
      Released& released = m_released[i];

      if (havokWorld(released.body)) {
        VrVector3 centre = readField<VrVector3>(released.body, VrGame::BodyPosition) * toGame;

        if (!vrGrabClearOfPlayer(centre, playerPosition, ClearDistance)) {
          i++;
          continue;
        }

        updateFilter(released.body, released.filter);
      }

      releaseSpring(released.spring);
      m_released.erase(m_released.begin() + i);
    }
  }


  void VrPhysicsGrab::updatePieces() {
    // 11/11 (user, co-op: "a piece cut off lands in a different place for each one"): the other game's parts cut off,
    // their bodies here driven to where his game has them (in his hand, thrown, lying), as the hands drive a part they hold
    VrNetPieceTarget targets[8];
    uint32_t count = vrNetPieceTargets(targets, 8);

    if (!count)
      return;

    float scale = havokScale();
    float step  = std::max(m_stepTime, 1.0f / 120.0f);
    uint32_t driven = 0, moved = 0, lying = 0;

    for (uint32_t t = 0; t < count; t++) {
      const VrNetPieceTarget& target = targets[t];

      for (uint32_t i = 0; i < target.count; i++) {
        uint8_t* body = reinterpret_cast<uint8_t*>(target.bodies[i]);

        if (!body || !VrGameMemory::readable(target.bodies[i], BodyAngularVelocity + 0x10) || !havokWorld(body))
          continue;

        uint8_t motion = readField<uint8_t>(body, VrGame::BodyMotionType);

        if (motion == VrGame::MotionKeyframed || motion == VrGame::MotionFixed)
          continue;

        // Our hand's own first
        bool ours = false;

        for (const Held& held : m_hands) {
          if (!held.grab.holding())
            continue;

          ours = ours || held.body == body;

          for (uint32_t f = 0; f < held.followerCount; f++)
            ours = ours || held.followers[f] == body;
        }

        if (ours)
          continue;

        VrGameRotation wanted = target.turns[i] * target.bodyTurn[i];
        VrVector3 to  = target.places[i] + target.turns[i] * target.bodyAt[i];
        VrVector3 now = readField<VrVector3>(body, VrGame::BodyPosition) * (1.0f / scale);
        VrVector3 gap = to - now;
        float apart = vrLength(gap);
        VrGrabFrame frame = {
          { wanted.m[0][0], wanted.m[1][0], wanted.m[2][0] },
          { wanted.m[0][1], wanted.m[1][1], wanted.m[2][1] },
          { wanted.m[0][2], wanted.m[1][2], wanted.m[2][2] } };
        VrVector3 turn = vrGrabRotationBetween(bodyFrame(body), frame);
        float angle = vrLength(turn);

        if (!std::isfinite(apart) || !std::isfinite(angle))
          continue;

        // Lying where his game has it: left to sleep there
        if (target.settled && apart < 0.03f * VrGameUnitsPerMetre && angle < 0.15f) {
          lying++;
          continue;
        }

        // Far off (each game threw it its own way): put there at once, its turn brought by its speed
        uint8_t* bhk = reinterpret_cast<uint8_t*>(target.bhks[i]);
        uintptr_t vtable = bhk && VrGameMemory::readable(target.bhks[i], 4) ? readField<uintptr_t>(bhk, 0) : 0;
        uintptr_t setter = vtable && VrGameMemory::readable(vtable + VrGame::RigidBodySetPositionSlot, 4)
          ? readField<uintptr_t>(reinterpret_cast<const uint8_t*>(vtable), VrGame::RigidBodySetPositionSlot) : 0;

        if (apart > PieceJump * VrGameUnitsPerMetre && setter >= 0x00400000 && setter < 0x01000000) {
          using SetPositionFn = void (__fastcall*)(void* object, void* unused, const float* position);
          alignas(16) const float value[4] = { to.x * scale, to.y * scale, to.z * scale, 0.0f };
          reinterpret_cast<SetPositionFn>(setter)(bhk, nullptr, value);
          moved++;

          if (m_loggedPieceJumps < 40) {
            m_loggedPieceJumps++;
            Logger::info(str::format("VR: Net: piece: a body of part ", target.part, " of ", hexId(target.ref), " put at once where the other game has it, ",
              apart / VrGameUnitsPerMetre, " m off", target.inHand ? " (in his hand)" : target.settled ? " (lying)" : " (moving)"));
          }

          gap = VrVector3 { };
        }

        // Moving (his hand, thrown): its gap closed in an update; lying: eased there
        VrVector3 linear  = target.settled ? gap * PieceSettleRate : gap * (1.0f / step);
        VrVector3 angular = target.settled ? turn * PieceSettleRate : turn * (1.0f / step);
        float fastest = (target.settled ? PieceSettleFastest : PieceFastest) * VrGameUnitsPerMetre;
        float speed = vrLength(linear);
        float spin  = vrLength(angular);

        if (speed > fastest)
          linear = linear * (fastest / speed);

        if (spin > PieceFastestSpin)
          angular = angular * (PieceFastestSpin / spin);

        setVelocity(body, VrGame::BodySetLinearVelocity, linear * scale);
        setVelocity(body, VrGame::BodySetAngularVelocity, angular);
        driven++;
      }
    }

    vrNetNotePieceDrive(driven, moved, lying);
  }


  void VrPhysicsGrab::posePieces() {
    // 11/11: the other game's parts cut off drawn exactly where his game has them this frame (in his hand, moving), as
    // the parts our hands hold are drawn in them; their bodies follow at the next update
    VrNetPieceTarget targets[8];
    uint32_t count = vrNetPieceTargets(targets, 8);

    for (uint32_t t = 0; t < count; t++) {
      const VrNetPieceTarget& target = targets[t];

      if (!target.drawn)
        continue;

      uint8_t* placed[VrNetPieceBones] = { };
      uint32_t placedCount = 0;

      for (uint32_t i = 0; i < target.count; i++) {
        uint8_t* node = reinterpret_cast<uint8_t*>(target.nodes[i]);

        if (!node || !VrGameMemory::readable(target.nodes[i], 0xA0))
          continue;

        writeField(node, VrGame::ObjectWorldRotation, target.turns[i]);
        writeField(node, VrGame::ObjectWorldTranslation, target.places[i]);
        placed[placedCount++] = node;
      }

      for (uint32_t i = 0; i < placedCount; i++)
        refreshBelow(placed[i], placed, placedCount, 0);
    }
  }

}
