#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_net.h"
#include "vr_climb.h"
#include "vr_bullet_time.h"
#include "vr_decals.h"
#include "vr_magazine_drop.h"
#include "vr_filthy_snacks.h"
#include "vr_creature_ride.h"
#include "vr_power_armor.h"
#include "vr_drivables.h"
#include "vr_knife_stuck.h"
#include "vr_weapon_hand.h"
#include "vr_weapon_drawn.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_perf_probe.h"
#include "vr_self_hit.h"
#include "vr_melee_object_hit.h"
#include "vr_npc_voice.h"
#include "vr_punch_feel.h"   // 07/12 (spidy0712)
#include "vr_melee_ai.h"      // 07/12 (npcfrente0712)

namespace dxvk {

  namespace {

    // TES's pick (thiscall: TES, the ray, 1), as FNVVRMC: the 3D object hit, the ray's data with its fraction
    using PickFn = void* (__fastcall*)(void* tes, void* unused, void* ray, int32_t one);
    constexpr uintptr_t Tes                = 0x011DEA10;
    constexpr uintptr_t TesPick            = 0x00458440;
    constexpr uint8_t   TesPickPrologue[]  = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x89, 0x4D, 0xF8 };
    constexpr float     HavokUnit          = 6.9991f;   // game units in a Havok unit

    // The ray: its ends (Havok units), the filter (the layer, low bits, and the player's collision group, so it
    // skips him), the fraction of the way it hit at
    struct alignas(16) Ray {
      float    from[4];
      float    to[4];
      uint8_t  b20, pad21[3];
      uint32_t filter;
      uint32_t unk28[2];
      float    normal[4];   // 02/12: the surface's normal where it hit (Havok's ray output, +0x30)
      float    fraction;
      uint32_t unk44[15];
      void*    body;
      uint32_t unk84[3];
      float    v90[4];
      uint32_t unkA0[3];
      uint8_t  bAC, padAD[3];
    };
    static_assert(sizeof(Ray) == 0xB0);
    constexpr uint32_t RayLayer = 6;   // what a bullet would hit
    // 02/12: what the player's own body bumps into (the character controller's layer): some rails and ledges only
    // block it
    constexpr uint32_t CharacterLayer = 30;

    // The player's process (+0x68): its level (+0x28, 0 or 1 high), its character controller (+0x138). The
    // controller: its proxy (+0x08, whose velocity is at +0x10, Havok units/s), its velocity (+0x4F0), where it began
    // falling (+0x544), for how long (+0x548), its gravity (+0x54C), its physics (+0x594, whose body +0x08 has the
    // collision filter at +0x2C)
    constexpr uintptr_t RefProcess          = 0x68;
    constexpr uintptr_t ProcessLevel        = 0x28;
    constexpr uintptr_t ProcessController   = 0x138;
    constexpr uintptr_t ControllerProxy     = 0x08;
    constexpr uintptr_t ProxyVelocity       = 0x10;
    constexpr uintptr_t ControllerVelocity  = 0x4F0;
    constexpr uintptr_t ControllerFallStart = 0x544;
    constexpr uintptr_t ControllerFallTime  = 0x548;
    constexpr uintptr_t ControllerGravity   = 0x54C;
    constexpr uintptr_t ControllerPhysics   = 0x594;

    // What was hit: up its parents to a BSFadeNode, its reference (+0xCC); an actor's IsActor (vtable +0x100); a
    // loose object's rigid body (bhkCollisionObject +0x10, bhkRigidBody +0x08, added to the world +0x28, its motion
    // +0xE8: 2, 3 or 6 move freely)
    constexpr uintptr_t FadeNodeVtable       = 0x010A8F90;
    constexpr uintptr_t FadeNodeRef          = 0xCC;
    constexpr uintptr_t ActorIsActor         = 0x008D0360;
    constexpr uintptr_t IsActorSlot          = 0x100;
    constexpr uintptr_t CollisionVtable      = 0x0103046C;
    constexpr uintptr_t RigidBodyVtable      = 0x010301B4;
    constexpr uintptr_t RigidBodyTVtable     = 0x010C879C;
    constexpr uintptr_t RefRenderState       = 0x64;
    constexpr uintptr_t RenderStateRoot      = 0x14;

    // Each feeler this long around the hand, and past it from the eye (units)
    constexpr float Feeler = 5.0f;

    template<typename T>
    T read(uintptr_t at, uintptr_t offset) {
      return at && VrGameMemory::readable(at + offset, sizeof(T)) ? *reinterpret_cast<const T*>(at + offset) : T();
    }

    uintptr_t player() {
      return read<uintptr_t>(VrGame::Player, 0);
    }

    uintptr_t controller(uintptr_t object) {
      uintptr_t process = read<uintptr_t>(object, RefProcess);
      return process && read<uint8_t>(process, ProcessLevel) <= 1 ? read<uintptr_t>(process, ProcessController) : 0;
    }

    bool g_checked = false;
    bool g_canPick = false;

    // The last pick's ray (its normal and its body, read just after)
    Ray g_ray;

    void* pick(const VrVector3& from, const VrVector3& to, float& fraction, uint32_t layer = RayLayer) {
      if (!g_checked) {
        g_checked = true;
        g_canPick = VrGameMemory::matches(TesPick, TesPickPrologue, sizeof(TesPickPrologue));
        Logger::info(g_canPick ? "VR: Climbing: the game's ray (TES's pick) is used for what the hands touch"
                               : "VR: Climbing: the game's ray (TES's pick) is not where it was found, climbing is off");
      }

      void* tes = read<void*>(Tes, 0);
      uintptr_t object = player();
      fraction = 1.0f;

      if (!g_canPick || !tes || !object)
        return nullptr;

      Ray& ray = g_ray;
      std::memset(&ray, 0, sizeof(ray));
      ray.from[0] = from.x / HavokUnit;  ray.from[1] = from.y / HavokUnit;  ray.from[2] = from.z / HavokUnit;
      ray.to[0]   = to.x / HavokUnit;    ray.to[1]   = to.y / HavokUnit;    ray.to[2]   = to.z / HavokUnit;
      ray.fraction = 1.0f;
      ray.unk44[0] = 0xFFFFFFFF;
      ray.unk44[3] = 0xFFFFFFFF;

      uintptr_t physics = read<uintptr_t>(controller(object), ControllerPhysics);
      uint32_t  group   = read<uint32_t>(read<uintptr_t>(physics, 0x08), 0x2C);
      ray.filter = (group & 0xFFFF0000u) | layer;

      void* hit = reinterpret_cast<PickFn>(TesPick)(tes, nullptr, &ray, 1);
      fraction = ray.fraction;
      return hit;
    }

    uintptr_t hitReference(uintptr_t object) {
      for (uint32_t i = 0; object && i < 64; i++) {
        if (read<uintptr_t>(object, 0) == FadeNodeVtable) {
          if (uintptr_t ref = read<uintptr_t>(object, FadeNodeRef))
            return ref;
        }

        object = read<uintptr_t>(object, VrGame::ObjectParent);
      }

      return 0;
    }

    bool movesFreely(uintptr_t node, uint32_t depth) {
      uintptr_t collision = read<uintptr_t>(node, VrGame::ObjectCollision);

      if (collision && read<uintptr_t>(collision, 0) == CollisionVtable) {
        uintptr_t wrapper = read<uintptr_t>(collision, 0x10);
        uintptr_t vtable  = read<uintptr_t>(wrapper, 0);

        if (vtable == RigidBodyVtable || vtable == RigidBodyTVtable) {
          uintptr_t body = read<uintptr_t>(wrapper, 0x08);
          uint8_t motion = read<uint8_t>(body, 0xE8);

          if (body && read<uint8_t>(body, 0x28) == 1 && (motion == 2 || motion == 3 || motion == 6))
            return true;
        }
      }

      uintptr_t asNode = depth < 4 ? vrGameAsNode(node) : 0;
      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint32_t i = 0; children && i < count; i++) {
        uintptr_t child = read<uintptr_t>(reinterpret_cast<uintptr_t>(children + i), 0);

        if (child && movesFreely(child, depth + 1))
          return true;
      }

      return false;
    }

    // Something to hold on to: not a person or a creature, not a loose object (terrain holds)
    bool holds(void* hit) {
      if (!hit)
        return false;

      uintptr_t ref = hitReference(reinterpret_cast<uintptr_t>(hit));

      if (!ref)
        return true;

      uintptr_t vtable = read<uintptr_t>(ref, 0);

      if (read<uintptr_t>(vtable, IsActorSlot) == ActorIsActor)
        return false;

      uintptr_t root = read<uintptr_t>(read<uintptr_t>(ref, RefRenderState), RenderStateRoot);
      return !(root && movesFreely(root, 0));
    }

    // Asked for from the frame, done in the main loop: hung still (climbing) until something else is asked for, or let
    // go once
    enum class Want { None, Hold, LetGo };

    struct Wanted {
      Want      kind = Want::None;
      bool      move = false;
      VrVector3 to;
      VrVector3 velocity;
      uint32_t  age  = 0;
    };

    // Hung or pulled, not asked for again by the frame for this many main loops (a menu, a loading screen: the frame
    // is not drawn in the world), the player is let go
    constexpr uint32_t WantedLoops = 4;

    Wanted   g_wanted;
    bool     g_hanging      = false;
    float    g_gravity      = 1.0f;
    void*    g_setPos       = nullptr;
    bool     g_setPosTried  = false;
    bool     g_loopAsked    = false;
    bool     g_loopOn       = false;
    uint32_t g_moveLogs     = 0;

    // The controller's and its proxy's velocities (units/s), sideways only or all of it
    void setVelocity(uintptr_t control, const VrVector3& velocity, bool upToo) {
      float v[3] = { velocity.x / HavokUnit, velocity.y / HavokUnit, velocity.z / HavokUnit };
      auto* own = reinterpret_cast<float*>(control + ControllerVelocity);
      uintptr_t proxy = read<uintptr_t>(control, ControllerProxy);
      auto* moved = proxy ? reinterpret_cast<float*>(proxy + ProxyVelocity) : nullptr;

      for (uint32_t i = 0; i < (upToo ? 3u : 2u); i++) {
        own[i] = v[i];

        if (moved)
          moved[i] = v[i];
      }
    }

    // No falling speed, no fall damage building up
    void noFall(uintptr_t object, uintptr_t control) {
      *reinterpret_cast<float*>(control + ControllerFallStart) = read<VrVector3>(object, VrGame::RefLocation).z;
      *reinterpret_cast<float*>(control + ControllerFallTime)  = 0.0f;
    }

    void hang(uintptr_t object, uintptr_t control, const VrVector3& velocity) {
      if (!g_hanging) {
        g_hanging = true;
        g_gravity = read<float>(control, ControllerGravity);

        if (!(g_gravity > 0.0f))
          g_gravity = 1.0f;
      }

      *reinterpret_cast<float*>(control + ControllerGravity) = 0.0f;
      noFall(object, control);
      setVelocity(control, velocity, true);
    }

    void release(uintptr_t object, uintptr_t control, const VrVector3& velocity) {
      if (g_hanging)
        *reinterpret_cast<float*>(control + ControllerGravity) = g_gravity;

      g_hanging = false;
      noFall(object, control);
      setVelocity(control, velocity, true);
    }

    void (*g_alsoOnLoop)() = nullptr;

    // 02/12: set while a climb is fed to the character's movement step (vrClimbFrame): no fall built up meanwhile
    std::atomic<bool> g_climbNoFall = { false };
    void spendOwedPoints(uintptr_t object);

    void mainLoop() {
      // 12/11: the inventory changes asked for from elsewhere run first, here (the AI threads are not running); anything run
      // from this loop is on it for vr_nvse's gate
      // 21/11: the step-by-step timing's marks (vr_perf_probe.cpp), the last one as the loop ends
      struct LoopScope {
        LoopScope()  { vrNvseMainLoopBegin(); }
        ~LoopScope() { vrNvseMainLoopEnd(); vrPerfMark(VrPerf::LoopEnd); }
      } loopScope;

      // 28/10: the stuck knife's scripts
      vrPerfMark(VrPerf::LoopKnife);
      vrKnifeStuckOnMainLoop();
      // 22/11 (MODWVR 1.1.7): our own shots and blades that met our body, dealt
      vrSelfHitOnMainLoop();
      // 26/11 (upstream v0.11 ports): the swings' world objects (the game's object hit, Havok idle here) and the held NPC's line
      vrMeleeObjectHitOnMainLoop();
      vrNpcVoiceOnMainLoop();
      // 30/10: magazines let go of, put on the ground
      vrPerfMark(VrPerf::LoopMagazines);
      vrMagazineDropOnMainLoop();
      // 14/11: Filthy Casual TTR's snacks (the use at the mouth), empty bottles and their breaking
      vrPerfMark(VrPerf::LoopSnacks);
      vrFilthySnacksOnMainLoop();
      // 14/11: Filthy Casual TTR's creature rides (FC's tickRide, restoreRideLease, tickRideHostility)
      vrPerfMark(VrPerf::LoopCreatureRide);
      vrCreatureRideOnMainLoop();
      // 18/11: the game's power armour left standing, got into and out of (vr_power_armor.cpp)
      vrPerfMark(VrPerf::LoopPowerArmor);
      vrPowerArmorOnMainLoop();
      // 02/12: New Vegas Drivables' DrvState read, the seat measured, the game kept in first person in its rides (vr_drivables.cpp)
      vrDrivablesOnMainLoop();
      // 29/10 (diagnostics): the outfit for the arms' log
      vrPerfMark(VrPerf::LoopWeaponDiag);
      vrWeaponHandDiagOnMainLoop();
      // 31/10: the game's decal settings (bullet holes on the bodies, blood on the walls)
      vrPerfMark(VrPerf::LoopDecals);
      vrDecalsOnMainLoop();
      // 01/11: the bullet time's action points
      vrPerfMark(VrPerf::LoopBulletTime);
      vrBulletTimeOnMainLoop();
      // 07/12 (spidy0712): the melee hit stop's game time (vr_punch_feel.cpp; logic adapted from SpidyVR, GPL-3.0), after the bullet
      // time's own work so a bullet time begun this pass is seen
      vrPunchFeelOnMainLoop();
      // 07/12 (npcfrente0712): the melee NPCs fighting the player measured (vr_melee_ai.cpp, d3d9.vrMeleeAiDiag)
      vrMeleeAiOnMainLoop();
      // 02/11: the melee weapon let go of by the grip
      vrPerfMark(VrPerf::LoopWeaponDrop);
      vrWeaponDropOnMainLoop();
      // 10/11: the other player's doings to NPCs (co-op)
      vrPerfMark(VrPerf::LoopNet);
      vrNetOnMainLoop();

      vrPerfMark(VrPerf::LoopAlso);

      if (g_alsoOnLoop)
        g_alsoOnLoop();

      vrPerfMark(VrPerf::LoopClimb);
      uintptr_t object = player();
      bool loading = read<uintptr_t>(VrGame::LoadingMenu, 0) != 0;
      uintptr_t control = object && !loading ? controller(object) : 0;
      Wanted wanted = g_wanted;
      g_wanted.move = false;
      g_wanted.age++;

      if (wanted.kind == Want::LetGo)
        g_wanted.kind = Want::None;

      if (wanted.kind == Want::Hold && wanted.age > WantedLoops) {
        wanted.kind     = Want::LetGo;
        wanted.move     = false;
        wanted.velocity = VrVector3 { };
        g_wanted.kind   = Want::None;
        Logger::info("VR: Climbing: no longer asked for by the frame (a menu?), the player is let go");
      }

      if (!control || !read<uintptr_t>(object, 0x40)) {
        // (a loading screen: his gravity back first)
        uintptr_t own = object ? controller(object) : 0;

        if (g_hanging && own)
          *reinterpret_cast<float*>(own + ControllerGravity) = g_gravity;

        g_wanted  = Wanted();
        g_hanging = false;
        return;
      }

      // 02/12: the climb in the movement step: the fall's start kept at the player (no fall damage from the hold), the
      // action points it cost taken off here (the game's main loop, as the bullet time's)
      if (g_climbNoFall.load())
        noFall(object, control);

      spendOwedPoints(object);

      if (wanted.move && g_setPos && !vrNvseRunNumbers(g_setPos, wanted.to.x, wanted.to.y, wanted.to.z) && g_moveLogs++ < 3)
        Logger::warn("VR: Climbing: SetPosEx failed");

      switch (wanted.kind) {
        case Want::Hold:
          hang(object, control, VrVector3 { });
          break;

        case Want::LetGo:
          release(object, control, wanted.velocity);
          break;

        case Want::None:
          break;
      }
    }

  }


  // ---------------------------------------------------------------------------------------------------------------
  // 02/12 (user: the climbing add-on's features in ours): hand over hand on fixed scenery, the roof mantle, the rail
  // pull-up and the action points they cost. Climbing behaviour after a GPL add-on, reimplemented: none of its code is
  // here, only the game's facts (FalloutNV.exe 1.4.0.525, as JIP LN and fnv_decomp give them) and the behaviour.
  // The player is no longer moved by SetPosEx: the climb's velocity is handed to the game's own movement step (the
  // character controller resolves it against the world, so it collides and is smooth); SetPosEx stays as the fallback
  // when that step cannot be hooked.
  // ---------------------------------------------------------------------------------------------------------------
  namespace {

    using Clock = std::chrono::steady_clock;

    float g_hangPoints   = 0.575f;   // AP/s hanging still (d3d9.vrClimbHangAP)
    float g_pullPoints   = 5.75f;    // AP/s pulling up, mantling (d3d9.vrClimbPullAP)
    bool  g_mantleOn     = true;     // d3d9.vrClimbMantle: the roof mantle and the rail pull-up
    bool  g_stepWanted   = true;     // d3d9.vrClimbVelocity: moved inside the movement step (False: SetPosEx as before)
    bool  g_stepHooked   = false;
    // 02/12 v2 (user, d531e1bc0858: "it doesn't climb ... I want to climb ANYTHING"): any solid surface but people and loose
    // objects (d3d9.vrClimbAnySurface), and a surface this far past the hand (seated, the arm does not reach) still holds
    bool  g_anySurface   = true;
    float g_reachBeyond  = 35.0f * 0.6999126f;   // units (d3d9.vrClimbReachCm)
    // The movement step never took a climb (the player's controller not through the hooked table?): SetPosEx from then on
    bool  g_stepFailed   = false;
    // 02/12 v4: the weapon holstered by a right grip on a climbable surface (d3d9.vrClimbAutoHolster)
    bool  g_autoHolster  = true;

    uint32_t g_climbLogs = 0;
    constexpr uint32_t ClimbLogsMost = 900;

    bool climbLog() {
      return g_climbLogs++ < ClimbLogsMost;
    }

    // --- the game's movement step -------------------------------------------------------------------------------
    // bhkCharacterController::Move (fnv_decomp @fnv 0x00c73170; vtable 0x010C49C4, slot 50): unless flying or in the
    // projectile mode it reads the Havok proxy's velocity, has the current character state (controller +0x3EC its
    // states, +0x3F0 which: 0 on the ground, 1 jumping, 2 in the air) update the velocity at +0x4F0 (the state's
    // Update, slot 8 of 0x010CB3F0 / 0x010CB398 / 0x010CB36C), hands that to the proxy and integrates it against the
    // world. The climb's velocity is written right after the state's Update: gravity, the ground and the jump have had
    // their say, the collision has not. A request all zero is taken as idle by Move (the state's velocity then never
    // integrated: AreVectorsEqual with the displacement): a token upward one keeps the step going (Move keeps only its
    // horizontal part when not swimming, so it asks for nothing)
    struct MoveRequest {
      float     dt;
      float     angle;
      float     unk08;
      float     speed;
      VrVector3 displacement;   // +0x10
    };

    using MoveFn  = int  (__fastcall*)(uintptr_t controller, void* unused, MoveRequest* request);
    using StateFn = void (__fastcall*)(uintptr_t state, void* unused, uintptr_t controller);

    constexpr uintptr_t MoveTableSlot       = 0x010C49C4 + 50 * 4;
    constexpr uintptr_t MoveGame            = 0x00C73170;
    constexpr uintptr_t StateTableSlots[3]  = { 0x010CB3F0 + 8 * 4, 0x010CB398 + 8 * 4, 0x010CB36C + 8 * 4 };
    constexpr uintptr_t StateGame[3]        = { 0x00CD4800, 0x00CD4280, 0x00CD3FB0 };
    constexpr uintptr_t ControllerStateNow  = 0x3F0;
    constexpr float     StepFreshSeconds    = 0.15f;

    std::atomic<uintptr_t> g_moveNext       = { 0 };
    std::atomic<uintptr_t> g_stateNext[3]   = { };

    // What the frame asks of the player's next steps (the frame and the step may be on different threads)
    struct StepAsk {
      uintptr_t         controller = 0;
      VrVector3         velocity;          // units/s
      Clock::time_point at;
      bool              lastOne    = false;  // a stop: this one step, then nothing
    };

    std::mutex             g_askLock;
    StepAsk                g_ask;
    std::atomic<uintptr_t> g_askController = { 0 };
    std::atomic<uint32_t>  g_stepsRun      = { 0 };
    std::atomic<uint32_t>  g_stepsTaken    = { 0 };

    struct StepNow {
      uintptr_t controller;
      VrVector3 velocity;
      bool      written;
    };

    thread_local StepNow* t_stepNow = nullptr;

    int __fastcall climbMoveHook(uintptr_t controller, void* unused, MoveRequest* request) {
      auto next = reinterpret_cast<MoveFn>(g_moveNext.load(std::memory_order_relaxed));

      if (!controller || controller != g_askController.load(std::memory_order_relaxed))
        return next(controller, unused, request);

      StepAsk ask;
      {
        std::lock_guard<std::mutex> lock(g_askLock);
        ask = g_ask;
      }

      float age = std::chrono::duration<float>(Clock::now() - ask.at).count();
      uint32_t stateNow = read<uint32_t>(controller, ControllerStateNow);

      if (ask.controller != controller || age > StepFreshSeconds || stateNow > 2 || !request
       || !(request->dt > 0.0f && request->dt <= 0.15f))
        return next(controller, unused, request);

      StepNow step = { controller, ask.velocity, false };
      StepNow* outer = t_stepNow;
      t_stepNow = &step;

      // v3: always (the add-on's way): the stick's own displacement is not what moves a climber, the state's velocity is
      VrVector3 asked = request->displacement;
      request->displacement = VrVector3 { 0.0f, 0.0f, 1.0f };

      int result = next(controller, unused, request);
      request->displacement = asked;
      t_stepNow = outer;
      g_stepsRun++;

      if (step.written) {
        g_stepsTaken++;

        if (ask.lastOne) {
          std::lock_guard<std::mutex> lock(g_askLock);

          if (g_ask.controller == controller && g_ask.lastOne) {
            g_ask.controller = 0;
            g_askController.store(0);
          }
        }
      }

      return result;
    }

    template<uint32_t N>
    void __fastcall climbStateHook(uintptr_t state, void* unused, uintptr_t controller) {
      reinterpret_cast<StateFn>(g_stateNext[N].load(std::memory_order_relaxed))(state, unused, controller);
      if (controller != g_askController.load(std::memory_order_relaxed))
        return;

      StepNow* step = t_stepNow;

      if (step && step->controller == controller) {
        auto* velocity = reinterpret_cast<float*>(controller + ControllerVelocity);
        velocity[0] = step->velocity.x / HavokUnit;
        velocity[1] = step->velocity.y / HavokUnit;
        velocity[2] = step->velocity.z / HavokUnit;
        velocity[3] = 0.0f;
        step->written = true;
      }
    }

    // The states first (harmless without a climb asked), the move last; what each slot held kept before it changes
    bool hookMovementStep() {
      const void* hooks[3] = { reinterpret_cast<const void*>(&climbStateHook<0>), reinterpret_cast<const void*>(&climbStateHook<1>),
                               reinterpret_cast<const void*>(&climbStateHook<2>) };

      // The game's functions where they were found (FalloutNV.exe 1.4.0.525; not the launcher, not another build)
      const uint8_t moveStart[]  = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x81, 0xEC, 0xA4, 0x00, 0x00, 0x00 };
      const uint8_t stateStart[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0 };

      if (!VrGameMemory::matches(MoveGame, moveStart, sizeof(moveStart)))
        return false;

      for (uintptr_t game : StateGame) {
        if (!VrGameMemory::matches(game, stateStart, sizeof(stateStart)))
          return false;
      }

      for (uint32_t i = 0; i < 3; i++) {
        if (!VrGameMemory::readable(StateTableSlots[i], sizeof(uintptr_t)))
          return false;

        uintptr_t before = 0;
        g_stateNext[i].store(*reinterpret_cast<const uintptr_t*>(StateTableSlots[i]));

        if (!VrGameMemory::redirectVirtualChained(StateTableSlots[i], StateGame[i], hooks[i], &before))
          return false;

        g_stateNext[i].store(before);
      }

      if (!VrGameMemory::readable(MoveTableSlot, sizeof(uintptr_t)))
        return false;

      uintptr_t before = 0;
      g_moveNext.store(*reinterpret_cast<const uintptr_t*>(MoveTableSlot));

      if (!VrGameMemory::redirectVirtualChained(MoveTableSlot, MoveGame, reinterpret_cast<const void*>(&climbMoveHook), &before))
        return false;

      g_moveNext.store(before);
      return true;
    }

    void askStep(uintptr_t controller, const VrVector3& velocity) {
      std::lock_guard<std::mutex> lock(g_askLock);
      g_ask.controller = controller;
      g_ask.velocity   = velocity;
      g_ask.at         = Clock::now();
      g_ask.lastOne    = false;
      g_askController.store(controller);
    }

    // A stop: one still step (no carried speed) or nothing more asked (the speed carried on, gravity back)
    void askStop(bool still) {
      std::lock_guard<std::mutex> lock(g_askLock);

      if (still && g_ask.controller) {
        g_ask.velocity = VrVector3 { };
        g_ask.at       = Clock::now();
        g_ask.lastOne  = true;
      } else {
        g_ask.controller = 0;
        g_askController.store(0);
      }
    }

    // --- action points ------------------------------------------------------------------------------------------
    using GetValueFn = float (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);

    // Owed by the frame, taken on the game's main loop (DamageAV from the frame crashed the bullet time on 01/11)
    std::atomic<float> g_pointsOwed = { 0.0f };

    float actionPoints(uintptr_t object) {
      uintptr_t owner = object + VrGame::ActorValueOwnerBase;
      uintptr_t table = read<uintptr_t>(owner, 0);
      uintptr_t get   = read<uintptr_t>(table, VrGame::AvOwnerFloatSlot);

      if (!object || !get)
        return 0.0f;

      float value = reinterpret_cast<GetValueFn>(get)(owner, nullptr, VrGame::AvActionPoints);
      return std::isfinite(value) ? value - g_pointsOwed.load() : 0.0f;
    }

    void owePoints(float points) {
      float owed = g_pointsOwed.load();

      while (points > 0.0f && !g_pointsOwed.compare_exchange_weak(owed, owed + points)) { }
    }

    void spendOwedPoints(uintptr_t object) {
      static void* script = nullptr;
      static bool  tried  = false;

      if (g_pointsOwed.load() < 0.25f || !object)
        return;

      if (!tried) {
        tried  = true;
        script = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "rWho.DamageAV ActionPoints fA\nEnd\n");

        if (!script)
          Logger::warn("VR: Climbing: the action points' script did not compile, climbing costs nothing");
      }

      float owed = g_pointsOwed.exchange(0.0f);

      if (script)
        vrNvseRunRefNumbers(script, reinterpret_cast<void*>(object), owed, 0.0f, 0.0f);
    }

    // --- what the rays tell -------------------------------------------------------------------------------------
    struct Hit {
      bool      found     = false;
      VrVector3 at;
      VrVector3 normal;
      uint32_t  layer     = 0;
      bool      fixedBody = false;
      bool      entity    = false;   // a rigid body (not a phantom)
      uint8_t   motion    = 0;       // its Havok motion: 1 2 3 6 dynamic (loose), 4 keyframed, 5 fixed
    };

    Hit cast(const VrVector3& from, const VrVector3& to, uint32_t layer) {
      Hit hit;
      float fraction = 1.0f;
      pick(from, to, fraction, layer);
      uintptr_t body = reinterpret_cast<uintptr_t>(g_ray.body);

      if (!(fraction >= 0.0f && fraction < 1.0f) || !body)
        return hit;

      hit.found  = true;
      hit.at     = from + (to - from) * fraction;
      hit.normal = VrVector3 { g_ray.normal[0], g_ray.normal[1], g_ray.normal[2] };
      // The collidable: its broad phase handle's type (+0x18, 1 an entity) and filter (+0x1C, the layer in the low 7
      // bits); its world object's motion (+0xD8 from here, 5 fixed)
      // (FalloutNV 0x00C66FD0 reads the pick's +0x80 the same way: the type at +0x18, 1 = an entity at +0x10's offset)
      hit.layer     = read<uint8_t>(body, 0x1C) & 0x7F;
      hit.entity    = read<uint8_t>(body, 0x18) == 1;
      hit.motion    = hit.entity ? read<uint8_t>(body, 0xD8) : 0;
      hit.fixedBody = hit.entity && hit.motion == 5;
      return hit;
    }

    // Holds a hand or a foot: the static layers always (static 1, transparent 3, trees 9, terrain 13, ground 17); the
    // ones that may move (animated static 2, clutter 4, props 10, the small transparent 26 and 28) only on a body
    // fixed in place. People (biped, character controller) and loose objects never
    // 02/12 v2 (d3d9.vrClimbAnySurface): every solid surface (terrain, statics, buildings, rocks, cars, furniture, fences,
    // keyframed doors and lifts), never people (biped 8, ragdolls 29, characters 30), water, triggers, zones and picks
    // (11 12 15 16 18 21-25, 31 up), bullets and spells (6 7), nor a loose body (dynamic: the grab's)
    bool anySolid(const Hit& hit) {
      switch (hit.layer) {
        case 5: case 6: case 7: case 8: case 11: case 12: case 15: case 16: case 18: case 21: case 22: case 23: case 24: case 25: case 29: case 30:
          return false;
        default:
          break;
      }

      if (hit.layer >= 31)
        return false;

      bool loose = hit.entity && (hit.motion == 1 || hit.motion == 2 || hit.motion == 3 || hit.motion == 6);
      return !loose;
    }

    const char* refusal(const Hit& hit) {
      if (!hit.found)
        return "nothing";

      switch (hit.layer) {
        case 8: case 29: case 30: return "a person";
        case 11: return "water";
        case 6: case 7: return "a bullet/spell";
        default: break;
      }

      if (hit.entity && (hit.motion == 1 || hit.motion == 2 || hit.motion == 3 || hit.motion == 6))
        return "a loose object";

      return g_anySurface ? "a zone/trigger layer" : "not fixed scenery";
    }

    bool scenery(const Hit& hit) {
      if (!hit.found)
        return false;

      if (g_anySurface)
        return anySolid(hit);

      switch (hit.layer) {
        case 1: case 3: case 9: case 13: case 17:
          return true;
        case 2: case 4: case 10: case 26: case 28:
          return hit.fixedBody;
        default:
          return false;
      }
    }

    bool standable(const Hit& hit) {
      return scenery(hit) && hit.normal.z >= 0.65f;
    }

    bool blocked(const VrVector3& from, const VrVector3& to) {
      return cast(from, to, CharacterLayer).found;
    }

    VrVector3 flat(const VrVector3& v) {
      return VrVector3 { v.x, v.y, 0.0f };
    }

    VrVector3 unitOr0(const VrVector3& v) {
      float length = vrLength(v);
      return length > 0.01f ? v * (1.0f / length) : VrVector3 { };
    }

    VrVector3 capped(const VrVector3& v, float most) {
      float length = vrLength(v);
      return length > most ? v * (most / length) : v;
    }

    bool finite(const VrVector3& v) {
      return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    const VrVector3 Up = { 0.0f, 0.0f, 1.0f };

    // The palm on scenery (units), v3 (user: "exactly like the add-on"): the add-on probes a PHYSICAL palm, one that stops
    // at the surface; ours goes through walls, so the palm is first stopped where the eye's ray through the hand meets
    // the world (a hand pushed into a wall rests on its face). Then, for each layer in turn (as a bullet sees the world,
    // then as the player's body does: a rail may block only him), short rays out of the palm (towards the wall, down,
    // the four sides, up: 4 behind it to 8 past it), then the narrow bars under the fingers (beside the palm, along,
    // across, slanted). A hit counts within PalmReach of the palm. Last, seated (d3d9.vrClimbReachCm): a surface on the
    // eye's ray up to that far past the hand
    constexpr float PalmReach = 10.0f;

    // 02/12 v2: what the last probe of a hand saw (the diagnostic line)
    struct ProbeSeen {
      bool        tried    = false;
      bool        held     = false;
      const char* refused  = "";
      uint32_t    layer    = 0;
      float       surface  = -1.0f;   // the eye's ray: the surface's distance past the hand (units; negative: the hand inside it; -1 none)
      bool        surfaceHit = false;
      const char* how      = "";
    };

    bool palmOn(const VrVector3& eye, const VrVector3& hand, const VrVector3& feet, Hit& found, uint32_t& refused, ProbeSeen& seen) {
      seen = ProbeSeen();
      seen.tried = true;

      // The eye's ray through the hand and on, as far as the seated reach (both layers; the nearer surface)
      VrVector3 palm = hand;
      Hit along;
      VrVector3 d = hand - eye;
      float length = vrLength(d);
      VrVector3 way = length > 1.0f ? d * (1.0f / length) : VrVector3 { };

      if (length > 1.0f) {
        const uint32_t eyeLayers[2] = { RayLayer, CharacterLayer };

        for (uint32_t layer : eyeLayers) {
          Hit hit = cast(eye, hand + way * std::max(g_reachBeyond, 1.0f), layer);

          if (hit.found && (!along.found || vrLength(hit.at - eye) < vrLength(along.at - eye)))
            along = hit;
        }

        if (along.found) {
          seen.surfaceHit = true;
          seen.surface = vrDot(along.at - hand, way);

          // The hand inside the surface: the physical palm rests on its face
          if (seen.surface < 0.0f)
            palm = along.at - way * 1.0f;
        }
      }

      VrVector3 ahead = unitOr0(flat(palm - feet));

      if (vrLength(ahead) < 0.5f)
        ahead = VrVector3 { 0.0f, 1.0f, 0.0f };

      VrVector3 side = { -ahead.y, ahead.x, 0.0f };

      auto tryRay = [&](const VrVector3& a, const VrVector3& b, uint32_t layer) {
        Hit hit = cast(a, b, layer);

        if (scenery(hit) && vrLength(hit.at - palm) <= PalmReach) {
          found = hit;
          seen.held = true;
          seen.layer = hit.layer;
          return true;
        }

        if (hit.found && !scenery(hit)) {
          refused = hit.layer;
          seen.refused = refusal(hit);
          seen.layer = hit.layer;
        }

        return false;
      };

      const uint32_t layers[2] = { RayLayer, CharacterLayer };
      const VrVector3 ways[7] = { ahead, Up * -1.0f, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, Up };
      const VrVector3 beside[5] = { { }, side * 5.0f, side * -5.0f, ahead * 5.0f, ahead * -5.0f };

      for (uint32_t layer : layers) {
        for (const VrVector3& w : ways) {
          if (tryRay(palm - w * 4.0f, palm + w * 8.0f, layer)) {
            seen.how = "palm";
            return true;
          }
        }

        for (const VrVector3& offset : beside) {
          VrVector3 c = palm + offset;

          if (tryRay(c + Up * 11.0f, c - Up * 10.0f, layer)
           || tryRay(c - ahead * 10.0f, c + ahead * 10.0f, layer)
           || tryRay(c + Up * 9.0f - ahead * 4.0f, c - Up * 10.0f + ahead * 6.0f, layer)) {
            seen.how = "bar under the fingers";
            return true;
          }
        }
      }

      // Seated: the surface on the eye's ray within the reach past the hand
      if (along.found && seen.surface >= 0.0f && seen.surface <= g_reachBeyond) {
        if (scenery(along)) {
          found = along;
          seen.held = true;
          seen.layer = along.layer;
          seen.how = "seated reach";
          return true;
        }

        refused = along.layer;
        seen.refused = refusal(along);
        seen.layer = along.layer;
      }

      if (!*seen.refused)
        seen.refused = "no surface within reach";

      return false;
    }

    // Where a hand held: the point and the way over the edge from there (away from the player, or into the face hit)
    struct Ledge {
      bool      valid = false;
      VrVector3 at;
      VrVector3 inward;
    };

    Ledge ledgeAt(const Hit& hit, const VrVector3& feet) {
      Ledge ledge;
      VrVector3 inward = unitOr0(flat(hit.at - feet));
      VrVector3 into   = flat(hit.normal) * -1.0f;

      if (vrLength(into) > 0.7f && vrDot(into, inward) > 0.3f)
        inward = unitOr0(into);

      ledge.valid  = scenery(hit) && vrLength(inward) > 0.5f;
      ledge.at     = hit.at;
      ledge.inward = inward;
      return ledge;
    }

    // --- the way over an edge -----------------------------------------------------------------------------------
    // Stages: off the wall (when it is in the way up), up to above the top, across, down onto it. A rail: up to just
    // over the bar, across to its middle, then let go there (the feet drop on it)
    struct Vault {
      enum class Stage { Off, Up, Across, Down, Done, Stuck };

      Stage     stage   = Stage::Done;
      VrVector3 off;
      VrVector3 landing;
      float     top     = 0.0f;
      float     cruise  = 0.0f;
      bool      rail    = false;
      float     nearest = 1e6f;
      float     stalled = 0.0f;

      bool running() const {
        return stage != Stage::Done && stage != Stage::Stuck;
      }

      VrVector3 goal() const {
        switch (stage) {
          case Stage::Off:    return off;
          case Stage::Up:     return VrVector3 { off.x, off.y, cruise };
          case Stage::Across: return VrVector3 { landing.x, landing.y, cruise };
          default:            return landing;
        }
      }

      static const char* name(Stage stage) {
        switch (stage) {
          case Stage::Off:    return "off the wall";
          case Stage::Up:     return "up over the edge";
          case Stage::Across: return "across the edge";
          case Stage::Down:   return "down onto the top";
          case Stage::Done:   return "done";
          default:            return "stuck";
        }
      }

      // The velocity towards the stage's goal (units/s), the stages moved on as each is reached; stuck when no
      // nearer for a while (the body blocked)
      VrVector3 velocity(const VrVector3& feet, float dt) {
        while (running()) {
          VrVector3 d = goal() - feet;
          float distance = vrLength(d);

          if (rail && stage == Stage::Across) {
            if (vrLength(flat(d)) <= 0.4f && std::abs(d.z) <= 3.0f) {
              stage = Stage::Done;
              break;
            }
          } else if (distance <= 3.0f) {
            stage   = Stage(uint32_t(stage) + 1);
            nearest = 1e6f;
            stalled = 0.0f;
            continue;
          }

          if (distance < nearest - 0.65f) {
            nearest = distance;
            stalled = 0.0f;
          } else if ((stalled += dt) > 0.55f) {
            stage = Stage::Stuck;
            break;
          }

          return rail ? capped(d * std::min(16.0f, 1.0f / std::max(dt, 1e-3f)), 155.0f) : capped(d * 12.0f, 125.0f);
        }

        return VrVector3 { };
      }
    };

    // A way for the whole body (feet, waist and head heights; the middle and both sides): back off the wall by 0, 14
    // or 28 units when needed, straight up to the cruise height, across at it, and the landing's column clear
    bool wayOver(const VrVector3& feet, const VrVector3& in, const VrVector3& across, const VrVector3& landing,
                 float highest, float top, bool rail, Vault& vault) {
      float cruise = std::max(top, highest) + (rail ? 6.0f : 10.0f);
      const float backs[3] = { 0.0f, 14.0f, 28.0f };
      const float widths[3] = { 0.0f, -10.0f, 10.0f };
      const float heights[3] = { 1.0f, 45.0f, 92.0f };

      for (float back : backs) {
        VrVector3 off = feet - in * back;
        bool clear = true;

        for (uint32_t w = 0; w < 3 && clear; w++) {
          VrVector3 aside = across * widths[w];
          VrVector3 a = off + aside;
          VrVector3 b = landing + aside;

          clear = !(back > 0.0f && blocked(feet + aside + Up * 45.0f, a + Up * 45.0f))
               && !blocked(a + Up * 5.0f, VrVector3 { a.x, a.y, cruise + 94.0f })
               && !blocked(VrVector3 { b.x, b.y, highest + 4.0f }, VrVector3 { b.x, b.y, cruise + 94.0f });

          for (uint32_t h = 0; h < 3 && clear; h++)
            clear = !blocked(VrVector3 { a.x, a.y, cruise + heights[h] }, VrVector3 { b.x, b.y, cruise + heights[h] });
        }

        if (clear) {
          vault         = Vault();
          vault.off     = off;
          vault.landing = landing;
          vault.top     = top;
          vault.cruise  = cruise;
          vault.rail    = rail;
          vault.stage   = back > 0.0f ? Vault::Stage::Off : Vault::Stage::Up;
          return true;
        }
      }

      return false;
    }

    // The way onto what the hand held, or why there is none (nullptr: found). All the rays as the player's body
    const char* planVault(const VrVector3& feet, const Ledge& ledge, Vault& vault) {
      float above = ledge.at.z - feet.z;

      if (!ledge.valid || !finite(feet) || vrLength(flat(ledge.at - feet)) > 86.0f || above > 145.0f || above < -10.0f)
        return "the hold out of reach";

      const VrVector3 in = ledge.inward;
      const VrVector3 across = { -in.y, in.x, 0.0f };

      // The top at the hold: straight down from above it, at it and a little further in
      Hit top;
      const float depths[6] = { 0.0f, 3.0f, -3.0f, 8.0f, 16.0f, 24.0f };

      for (float depth : depths) {
        VrVector3 p = ledge.at + in * depth;
        Hit hit = cast(p + Up * 35.0f, p - Up * 18.0f, CharacterLayer);

        if (standable(hit) && hit.at.z >= feet.z + 3.0f && hit.at.z <= feet.z + 148.0f) {
          top = hit;
          break;
        }
      }

      if (!top.found)
        return "no top to stand on at the hold";

      // The top's own surface about a point (its slope followed), never what lies below it (a ramp under a rail)
      auto topNear = [&](const VrVector3& offset) {
        VrVector3 p = top.at + offset;

        if (std::abs(top.normal.z) > 0.01f)
          p.z -= (top.normal.x * offset.x + top.normal.y * offset.y) / top.normal.z;

        return cast(p + Up * 6.0f, p - Up * 6.0f, CharacterLayer);
      };

      // Broad (a roof, a wall's top) when a patch reaches in from the hold, straight or on either diagonal
      bool broad = false;
      const VrVector3 reaches[3] = { in, unitOr0(in + across), unitOr0(in - across) };

      for (const VrVector3& way : reaches) {
        VrVector3 side = { -way.y * 12.0f, way.x * 12.0f, 0.0f };

        if (standable(topNear(way * 8.0f)) && standable(topNear(way * 17.0f)) && standable(topNear(way * 17.0f + side))
         && standable(topNear(way * 17.0f - side)) && standable(topNear(way * 30.0f))) {
          broad = true;
          break;
        }
      }

      if (!broad) {
        // A bar: how far the top goes each way (to a quarter unit), its narrowest crossing's middle is where to stand
        auto reach = [&](const VrVector3& way) {
          const float steps[5] = { 2.0f, 6.0f, 12.0f, 24.0f, 32.0f };
          float good = 0.0f;

          for (float step : steps) {
            if (standable(topNear(way * step))) {
              good = step;
              continue;
            }

            float bad = step;

            while (bad - good > 0.25f) {
              float mid = 0.5f * (good + bad);
              (standable(topNear(way * mid)) ? good : bad) = mid;
            }

            return good;
          }

          return 32.0f;
        };

        float narrowest = 25.0f;
        Hit middle;
        const VrVector3 axes[4] = { in, across, unitOr0(in + across), unitOr0(in - across) };

        for (const VrVector3& axis : axes) {
          float plus = reach(axis);

          if (plus >= narrowest)
            continue;

          float minus = reach(axis * -1.0f);

          if (plus + minus >= narrowest)
            continue;

          Hit there = topNear(axis * (0.5f * (plus - minus)));

          if (standable(there)) {
            narrowest = plus + minus;
            middle = there;
          }
        }

        if (middle.found)
          return wayOver(feet, in, across, middle.at, middle.at.z, top.at.z, true, vault) ? nullptr : "the way over the bar is blocked";
      }

      // A roof: a level patch in from the edge (its middle and four neighbours within 11 units of height)
      bool anyLanding = false;
      const float ins[3] = { 28.0f, 45.0f, 66.0f };
      const float sides[3] = { 0.0f, -12.0f, 12.0f };

      auto floorAt = [&](const VrVector3& p) {
        return cast(VrVector3 { p.x, p.y, top.at.z + 20.0f }, VrVector3 { p.x, p.y, std::max(feet.z - 46.0f, top.at.z - 155.0f) }, CharacterLayer);
      };

      for (float depth : ins) {
        for (float sideways : sides) {
          VrVector3 spot = top.at + in * depth + across * sideways;
          Hit floor = floorAt(spot);

          if (!standable(floor))
            continue;

          float highest = floor.at.z;
          bool level = true;
          const VrVector3 around[4] = { in * 12.0f, in * -12.0f, across * 12.0f, across * -12.0f };

          for (const VrVector3& o : around) {
            Hit nearby = floorAt(spot + o);

            if (!standable(nearby) || std::abs(nearby.at.z - floor.at.z) > 11.0f) {
              level = false;
              break;
            }

            highest = std::max(highest, nearby.at.z);
          }

          if (!level)
            continue;

          anyLanding = true;

          if (wayOver(feet, in, across, floor.at + Up * 2.0f, highest, top.at.z, false, vault))
            return nullptr;
        }
      }

      return anyLanding ? "the way onto the top is blocked" : "no level place to land on";
    }

    // --- the climber ----------------------------------------------------------------------------------------------
    struct HandHold {
      bool              held      = false;
      bool              mustOpen  = true;    // opened once before it may hold again (game entered, AP ran out, slipped)
      bool              gripWas   = false;
      VrVector3         anchor;               // the hand where it took hold (world)
      VrVector3         fromFeet;             // the hand from the feet, last frame
      VrVector3         error;                // anchor - hand, last frame
      float             heldHeight = 0.0f;    // the hand above the feet when it took hold
      Clock::time_point nextProbe  = { };
      Ledge             ledge;
      uint32_t          refused    = 0;
    };

    struct Climber {
      HandHold          hands[2];
      bool              climbing   = false;   // fed to the movement step (or SetPosEx)
      bool              pulledDown = false;   // a hand lowered a handspan since its hold (a mantle may follow)
      bool              vaulting   = false;
      Vault             vault;
      float             budget     = 0.0f;    // AP this climb may still spend (regeneration does not refill it)
      float             spent      = 0.0f;
      float             seconds    = 0.0f;
      float             pulling    = 0.0f;    // seconds left counted as pulling
      bool              pullLogged = false;
      float             startZ     = 0.0f;
      float             highest    = 0.0f;
      uint32_t          takenAtStart = 0;
      uint32_t          runAtStart   = 0;
      uint32_t          takenSeen    = 0;
      float             unanswered   = 0.0f;
      Ledge             recent;
      Clock::time_point recentAt   = { };
      Clock::time_point last       = { };
      bool              lastSet    = false;
      uintptr_t         cell       = 0;
      uintptr_t         controller = 0;
      VrVector3         feet;
      float             yaw        = 0.0f;
      VrVector3         fallbackVelocity;
      bool              exhaustLogged = false;
      // 02/12 v2: the diagnostic line (once a second while a grip is held)
      const char*       brokenWhy  = "";
      ProbeSeen         seen[2];
      const char*       handWhy[2] = { "", "" };
      Clock::time_point diagAt     = { };
      Clock::time_point pressAt[2] = { };
      float             gripFor[2] = { };   // v3: seconds the grip is held (tracked, not busy); a touch counts after 0.05 s
      bool              rawWas[2]  = { };
      uint32_t          diagLines  = 0;
    };

    Climber g_climber;

    bool stepMode() {
      return g_stepWanted && g_stepHooked && !g_stepFailed;
    }

    // 02/12 v2: why the renderer's gates closed (VrClimbFrameInput::gates / VrClimbHandInput::busy)
    std::string gateNames(uint32_t bits) {
      static const char* names[] = { "not in game", "no actions", "head not tracked", "no reference", "Titan", "aircraft",
                                     "Stimpak", "climbing unavailable (bridge)", "camera not live" };
      std::string out;

      for (uint32_t i = 0; i < 9; i++) {
        if (bits & (1u << i))
          out += (out.empty() ? "" : "+") + std::string(names[i]);
      }

      return out.empty() ? "open" : out;
    }

    std::string busyNames(uint32_t bits) {
      static const char* names[] = { "weapon drawn/both hands", "Pip-Boy", "holster", "reload", "throw", "holding an object",
                                     "NPC touch", "neck slot" };
      std::string out;

      for (uint32_t i = 0; i < 8; i++) {
        if (bits & (1u << i))
          out += (out.empty() ? "" : "+") + std::string(names[i]);
      }

      return out.empty() ? "free" : out;
    }

    void climbDiag(const VrClimbFrameInput& input, const VrVector3& feet, bool live) {
      Climber& c = g_climber;
      Clock::time_point now = Clock::now();
      bool any = false;

      // At each press of a grip (the action or the finger), then once a second for 5 s while it is held (a grip held for
      // a weapon all session does not fill the log); a budget of its own
      for (uint32_t i = 0; i < 2; i++) {
        bool down = input.hands[i].grip || input.hands[i].rawGrip;
        bool edge = down && !c.rawWas[i];
        c.rawWas[i] = down;

        if (edge) {
          c.pressAt[i] = now;
          c.diagAt = now;
        }

        any |= down && now - c.pressAt[i] <= std::chrono::seconds(5);
      }

      if (!any || now < c.diagAt || c.diagLines >= 600)
        return;

      c.diagLines++;
      c.diagAt = now + std::chrono::seconds(1);
      std::string line = str::format("VR: Climbing diag: live ", live ? 1 : 0, " (gates ", gateNames(input.gates),
        *c.brokenWhy ? std::string(", ") + c.brokenWhy : std::string(), "), moved by ", stepMode() ? "velocity" : "SetPosEx",
        ", weapon out ", input.weaponOut ? 1 : 0, " equipped type ", input.weaponType, " our holster flag ", input.ourHolstered ? 1 : 0);

      for (uint32_t i = 0; i < 2; i++) {
        const VrClimbHandInput& h = input.hands[i];
        const ProbeSeen& p = c.seen[i];
        VrVector3 fromEye = h.at - input.eye;
        VrVector3 fromFeet = h.at - feet;
        line += str::format("; ", i ? "right" : "left", ": tracked ", h.tracked ? 1 : 0, " grip ", h.grip ? 1 : 0, " raw ", h.rawGrip ? 1 : 0,
          " ", busyNames(h.busy), " mustOpen ", c.hands[i].mustOpen ? 1 : 0, " held ", c.hands[i].held ? 1 : 0,
          " hand ", int(vrLength(flat(fromEye)) / 0.6999126f), " cm out from the eye, ", int(fromEye.z / 0.6999126f), " cm from it up, ",
          int(fromFeet.z / 0.6999126f), " cm over the feet");

        if (*c.handWhy[i])
          line += str::format(" [", c.handWhy[i], "]");

        if (p.tried)
          line += str::format(", probe ", p.held ? "HELD" : "no", p.held ? "" : std::string(" (") + p.refused + ")", " layer ", p.layer,
            p.surfaceHit ? str::format(", surface along the eye's ray ", int(p.surface / 0.6999126f), " cm past the hand") : std::string(", no surface along the eye's ray"));
      }

      Logger::info(line);
    }

    bool pointsOn() {
      return g_hangPoints > 0.0f || g_pullPoints > 0.0f;
    }

    void endClimb(const char* why, bool still) {
      Climber& c = g_climber;

      if (c.climbing || c.vaulting) {
        if (climbLog()) {
          uint32_t taken = g_stepsTaken.load() - c.takenAtStart;
          uint32_t run   = g_stepsRun.load() - c.runAtStart;
          Logger::info(str::format("VR: Climbing: ended (", why, "): ", c.seconds, " s, ", c.spent, " AP spent, rose ",
            (c.highest - c.startZ) / VrGameUnitsPerMetre, " m",
            stepMode() ? str::format(", movement steps taken ", taken, " of ", run) : std::string(" (SetPosEx)")));
        }

        if (stepMode())
          askStop(still);
        else
          vrClimbLetGo(still ? VrVector3 { } : capped(c.fallbackVelocity, 500.0f));
      }

      c.climbing   = false;
      c.vaulting   = false;
      c.vault      = Vault();
      c.pulledDown = false;
      c.pulling    = 0.0f;
      c.pullLogged = false;
      c.unanswered = 0.0f;
      c.fallbackVelocity = VrVector3 { };
      g_climbNoFall.store(false);

      for (HandHold& hand : c.hands) {
        if (hand.held)
          hand.mustOpen = true;

        hand.held = false;
      }
    }

    void startClimb(const VrVector3& feet, float points) {
      Climber& c = g_climber;
      c.climbing     = true;
      c.budget       = points;
      c.spent        = 0.0f;
      c.seconds      = 0.0f;
      c.startZ       = feet.z;
      c.highest      = feet.z;
      c.pullLogged   = false;
      c.takenAtStart = g_stepsTaken.load();
      c.runAtStart   = g_stepsRun.load();
      c.takenSeen    = c.takenAtStart;
      c.unanswered   = 0.0f;
      g_climbNoFall.store(true);
    }

    // The AP for this many seconds at this rate, the climb's budget lowered (regeneration meanwhile does not count);
    // false when it ran out
    bool charge(float points, float rate, float seconds) {
      Climber& c = g_climber;

      if (!pointsOn() || seconds <= 0.0f)
        return true;

      float before = std::min(points, c.budget);
      c.budget = std::max(0.0f, before - rate * seconds);
      float owed = points - c.budget;

      if (owed > 0.0f) {
        owePoints(owed);
        c.spent += owed;
      }

      return c.budget > 0.0f;
    }

  }


  void vrClimbConfigure(float hangPoints, float pullPoints, bool mantle, bool velocity, bool anySurface, float reachCm, bool autoHolster) {
    g_autoHolster = autoHolster;
    g_anySurface = anySurface;
    g_reachBeyond = std::isfinite(reachCm) ? std::clamp(reachCm, 0.0f, 100.0f) * 0.6999126f : 35.0f * 0.6999126f;

    g_hangPoints = std::isfinite(hangPoints) ? std::clamp(hangPoints, 0.0f, 100.0f) : 0.575f;
    g_pullPoints = std::isfinite(pullPoints) ? std::clamp(pullPoints, 0.0f, 100.0f) : 5.75f;
    g_mantleOn   = mantle;
    g_stepWanted = velocity;

    if (velocity && !g_stepHooked)
      g_stepHooked = hookMovementStep();

    Logger::info(str::format("VR: Climbing: hang ", g_hangPoints, " AP/s (d3d9.vrClimbHangAP), pull/mantle ", g_pullPoints,
      " AP/s (d3d9.vrClimbPullAP); hand over hand ON, grip before contact ON, hands probe bullet + character layers, ",
      anySurface ? "ANY solid surface (not people, water, loose objects)" : "fixed scenery only", " (d3d9.vrClimbAnySurface), a surface up to ",
      g_reachBeyond / 0.6999126f, " cm past the hand holds (d3d9.vrClimbReachCm); right grip on a surface with the weapon drawn holsters it ",
      autoHolster ? "ON" : "OFF", " (d3d9.vrClimbAutoHolster); roof mantle and rail pull-up ",
      mantle && stepMode() ? "ON" : "OFF", " (d3d9.vrClimbMantle", mantle && !stepMode() ? ": needs the movement step" : "", "); moved ",
      stepMode() ? "by velocity inside the game's character movement step (Move 0x00C73170 + ground/jump/air states hooked)"
        : velocity ? "by SetPosEx: the movement step could NOT be hooked (another plugin over it?)"
                   : "by SetPosEx (d3d9.vrClimbVelocity = False)"));
  }


  bool vrClimbAutoHolster() {
    return g_autoHolster;
  }


  bool vrClimbSurfaceAt(const VrVector3& eye, const VrVector3& hand) {
    uintptr_t object = player();
    uintptr_t control = object ? controller(object) : 0;

    if (!object || !control || (stepMode() && read<uint32_t>(control, ControllerStateNow) > 2))
      return false;

    VrVector3 feet = read<VrVector3>(object, VrGame::RefLocation);
    Hit hit;
    uint32_t refused = 0;
    ProbeSeen seen;
    return palmOn(eye, hand, feet, hit, refused, seen);
  }


  void vrClimbUnblockHand(uint32_t hand) {
    if (hand < 2) {
      g_climber.hands[hand].mustOpen = false;
      g_climber.gripFor[hand] = 0.0f;
    }
  }


  VrClimbFrameResult vrClimbFrame(const VrClimbFrameInput& input) {
    Climber& c = g_climber;
    VrClimbFrameResult result;

    Clock::time_point now = Clock::now();
    float dt = c.lastSet ? std::chrono::duration<float>(now - c.last).count() : 0.0f;
    c.last    = now;
    c.lastSet = true;

    uintptr_t object = player();
    bool loading = read<uintptr_t>(VrGame::LoadingMenu, 0) != 0;
    bool menu    = read<uint8_t>(VrGame::MenuMode, 0) != 0;
    uintptr_t control = object && !loading ? controller(object) : 0;
    uintptr_t cell = read<uintptr_t>(object, 0x40);
    VrVector3 feet = read<VrVector3>(object, VrGame::RefLocation);
    float yaw = read<float>(object, 0x2C);

    bool jumped = finite(c.feet) && vrLength(feet - c.feet) > 45.0f;
    bool longFrame = !(dt > 0.0f && dt <= 0.15f);
    // v3 (the add-on's): a new cell, or a turn over 0.18 rad in one frame while climbing (a snap turn), break the climb too
    float turnedNow = std::remainder(yaw - c.yaw, 6.2831853f);
    bool snapTurn = (c.climbing || c.vaulting) && std::abs(turnedNow) > 0.18f;
    bool broken = !input.live || !object || !control || !read<uintptr_t>(control, ControllerProxy) || loading || menu || !cell
      || cell != c.cell || control != c.controller || !finite(feet) || longFrame || jumped || snapTurn;

    c.brokenWhy = !input.live ? "the frame not live (see gates)" : !object ? "no player" : loading ? "loading" : menu ? "menu mode"
      : !control || !read<uintptr_t>(control, ControllerProxy) ? "no character controller" : !cell ? "no cell" : longFrame ? "long frame"
      : jumped ? "the player jumped in place" : control != c.controller ? "a new controller" : cell != c.cell ? "a new cell" : snapTurn ? "a snap turn" : "";

    // The diagnostic line after this frame's probes (whichever return ends it)
    struct DiagAtEnd {
      const VrClimbFrameInput& input;
      VrVector3 feet;
      bool live;
      ~DiagAtEnd() { climbDiag(input, feet, live); }
    } diagAtEnd = { input, feet, !broken };

    c.cell       = cell;
    c.controller = control;
    c.feet       = feet;
    c.yaw        = yaw;

    if (broken) {
      if ((c.climbing || c.vaulting) && climbLog())
        Logger::info(str::format("VR: Climbing: dropped: ", !input.live ? "not in the world (menu, Pip-Boy, pause)" : loading ? "loading"
          : menu ? "a menu" : jumped ? "the player was moved (teleport)" : longFrame ? "a long frame (hitch over 0.15 s)" : snapTurn ? "a snap turn"
          : cell != c.cell ? "a new cell" : "the player's body changed"));

      endClimb("interrupted", false);

      for (HandHold& hand : c.hands) {
        hand.mustOpen = true;
        hand.gripWas  = false;
      }

      return result;
    }


    if (c.climbing || c.vaulting)
      c.highest = std::max(c.highest, feet.z);

    float points = pointsOn() ? actionPoints(object) : 100.0f;

    // The time the movement step took the climb (AP are charged for that); none for a while: the step is not running it
    float chargeable = dt;

    if ((c.climbing || c.vaulting) && stepMode()) {
      uint32_t taken = g_stepsTaken.load();
      c.unanswered += dt;
      chargeable = 0.0f;

      if (taken != c.takenSeen) {
        c.takenSeen  = taken;
        chargeable   = c.unanswered;
        c.unanswered = 0.0f;
      } else if (c.unanswered > 0.25f) {
        // v2: never taken at all this climb: the hooked step does not run the player; SetPosEx from now on
        bool never = taken == c.takenAtStart;
        endClimb("the game's movement step did not take the climb for 0.25 s", false);

        if (never) {
          g_stepFailed = true;
          Logger::warn("VR: Climbing: the movement step never took a climb: the player moved by SetPosEx from now on (no mantle)");
        }

        return result;
      }
    }

    if (c.climbing || c.vaulting)
      c.seconds += dt;

    // Over an edge: its stages until done, stuck, or a squeeze cancels it
    if (c.vaulting) {
      bool squeezed = input.hands[0].grip || input.hands[1].grip;

      if (squeezed || (!input.hands[0].tracked && !input.hands[1].tracked)) {
        if (climbLog())
          Logger::info(str::format("VR: Climbing: ", c.vault.rail ? "rail pull-up" : "roof mantle", " cancelled (", squeezed ? "a grip squeezed" : "hands not tracked", ")"));

        endClimb("mantle cancelled", true);

        for (HandHold& hand : c.hands)
          hand.mustOpen = true;

        return result;
      }

      if (!charge(points, g_pullPoints, chargeable)) {
        endClimb("out of AP during the mantle", true);
        return result;
      }

      Vault::Stage before = c.vault.stage;
      VrVector3 velocity = c.vault.velocity(feet, dt);

      if (!c.vault.running()) {
        bool done = c.vault.stage == Vault::Stage::Done;

        if (climbLog())
          Logger::info(str::format("VR: Climbing: ", done ? (c.vault.rail ? "rail top reached" : "roof mantle landed")
            : (c.vault.rail ? "rail pull-up stuck" : "roof mantle stuck"), " (last stage: ", Vault::name(before), ", feet z ", int(feet.z),
            ", landing z ", int(c.vault.landing.z), ")"));

        endClimb(done ? (c.vault.rail ? "rail top reached" : "roof mantle landed") : "mantle blocked by collision", true);
        return result;
      }

      askStep(control, velocity);
      result.vaulting = true;
      return result;
    }

    // The hands: hold, slip, open
    VrVector3 sum;
    uint32_t count = 0;
    bool pulling = false;
    bool opened[2] = { };
    bool exhausted = pointsOn() && points <= 0.0f;

    for (uint32_t i = 0; i < 2; i++) {
      HandHold& hand = c.hands[i];
      const VrClimbHandInput& in = input.hands[i];
      const char* side = i ? "right" : "left";
      hand.gripWas = in.grip;

      c.handWhy[i] = "";

      if (!in.grip) {
        c.gripFor[i] = 0.0f;

        if (hand.held && in.tracked && (in.busy & ~1u) == 0) {
          opened[i] = true;

          if (hand.heldHeight - (in.at.z - feet.z) >= 7.0f)
            c.pulledDown = true;
        } else if (hand.held && climbLog())
          Logger::info(str::format("VR: Climbing: the ", side, " hand lets go"));

        hand.held     = false;
        hand.mustOpen = false;
        continue;
      }

      // v3: a hand on the wall is let go only when it really takes something else (an object, a holster, a reload...),
      // never because the weapon is drawn or the hands came together
      bool busyNow = hand.held ? (in.busy & ~1u) != 0 : !in.free;
      c.gripFor[i] = in.grip && in.tracked && !busyNow ? c.gripFor[i] + dt : 0.0f;

      if (!in.tracked || busyNow || !finite(in.at)) {
        c.handWhy[i] = !in.tracked ? "not tracked" : busyNow ? "busy" : "no position";

        if (hand.held && climbLog())
          Logger::info(str::format("VR: Climbing: the ", side, " hand lost its hold (", !in.tracked ? "not tracked" : "busy with something else", ")"));

        hand.held     = false;
        hand.mustOpen = true;
        continue;
      }

      if (hand.mustOpen) {
        c.handWhy[i] = "open the hand first";
        continue;
      }

      if (exhausted) {
        c.handWhy[i] = "no AP";

        if (!c.exhaustLogged && climbLog())
          Logger::info("VR: Climbing: no AP left: the hands cannot hold (open them and wait for AP)");

        c.exhaustLogged = true;
        hand.mustOpen = true;
        hand.held     = false;
        continue;
      }

      if (!hand.held) {
        // Held before the touch too: the palm looked at every 32 ms as the grip stays closed, from 0.05 s on (v3, the
        // add-on's)
        if (c.gripFor[i] < 0.05f || now < hand.nextProbe)
          continue;

        if (stepMode() && read<uint32_t>(control, ControllerStateNow) > 2) {
          c.handWhy[i] = "the character not on the ground, jumping or in the air (swimming?)";
          continue;
        }

        hand.nextProbe = now + std::chrono::milliseconds(32);
        Hit hit;
        hand.refused = 0;

        if (!palmOn(input.eye, in.at, feet, hit, hand.refused, c.seen[i]))
          continue;

        if (vrClimbSitting()) {
          if (climbLog())
            Logger::info("VR: Climbing: sitting, the grip stands up instead");

          hand.mustOpen = true;
          continue;
        }

        hand.held       = true;
        hand.anchor     = in.at;
        hand.fromFeet   = in.at - feet;
        hand.error      = VrVector3 { };
        hand.heldHeight = in.at.z - feet.z;
        hand.ledge      = ledgeAt(hit, feet);
        result.latched[i] = true;
        c.exhaustLogged = false;

        if (climbLog())
          Logger::info(str::format("VR: Climbing: latch ", side, " hand (", c.seen[i].how, ", grip held ", int(c.gripFor[i] * 1000.0f), " ms) on layer ", hit.layer,
            hit.fixedBody ? " (fixed body)" : "", " at (", int(hit.at.x), ", ", int(hit.at.y), ", ", int(hit.at.z), "), ",
            int(hit.at.z - feet.z), " units above the feet, AP ", int(points)));
      }

      VrVector3 error = hand.anchor - in.at;
      VrVector3 fromFeet = in.at - feet;
      float moved = vrLength(fromFeet - hand.fromFeet);

      if (vrLength(error) > 55.0f || moved > 30.0f || vrLength(fromFeet) > 210.0f) {
        if (climbLog())
          Logger::info(str::format("VR: Climbing: the ", side, " hand slipped (", vrLength(error) > 55.0f ? "too far from its hold: the body blocked?"
            : moved > 30.0f ? "a jump in the hand's tracking" : "too far from the body", ")"));

        hand.held     = false;
        hand.mustOpen = true;
        continue;
      }

      pulling |= moved > std::max(0.1f, 7.0f * dt);
      hand.fromFeet = fromFeet;
      hand.error    = error;

      if (hand.heldHeight - fromFeet.z >= 7.0f)
        c.pulledDown = true;

      sum = sum + error;
      count++;
    }

    for (uint32_t i = 0; i < 2; i++) {
      result.holds[i] = c.hands[i].held;

      // The other hand still on: this one's hold kept a moment for a mantle when that one opens too
      if (opened[i] && count) {
        c.recent   = c.hands[i].ledge;
        c.recentAt = now;
      }
    }

    if (count) {
      if (!c.climbing) {
        startClimb(feet, points);

        if (climbLog())
          Logger::info(str::format("VR: Climbing: climb started (AP ", int(points), ", feet z ", int(feet.z), ")"));
      }

      c.pulling = pulling ? 0.14f : std::max(0.0f, c.pulling - dt);
      bool pullingNow = c.pulling > 0.0f;

      if (pullingNow && !c.pullLogged) {
        c.pullLogged = true;

        if (climbLog())
          Logger::info(str::format("VR: Climbing: pulling up (", count, count > 1 ? " hands" : " hand", ")"));
      }

      if (!charge(points, pullingNow ? g_pullPoints : g_hangPoints, chargeable)) {
        if (climbLog())
          Logger::info(str::format("VR: Climbing: out of AP: dropped (", c.spent, " AP spent)"));

        endClimb("out of AP", true);

        for (uint32_t i = 0; i < 2; i++)
          result.holds[i] = false;

        return result;
      }

      VrVector3 average = sum * (1.0f / float(count));

      if (stepMode()) {
        askStep(control, capped(average * 16.0f, 115.0f));
      } else {
        // As before 02/12: the body moved (at most 30 units a frame) so the hands stay where they took hold
        VrVector3 shift = capped(average, 30.0f);
        vrClimbHold(feet + shift, vrLength(shift) > 0.01f);

        if (dt > 1e-4f)
          c.fallbackVelocity = c.fallbackVelocity + (shift * (1.0f / dt) - c.fallbackVelocity) * 0.3f;
      }

      return result;
    }

    if (!c.climbing)
      return result;

    // The last hand opened: over the edge if it was pulled down onto it, else a drop
    bool anyOpened = opened[0] || opened[1];
    bool gripping  = input.hands[0].grip || input.hands[1].grip;

    if (anyOpened && !gripping && g_mantleOn && stepMode()) {
      if (!c.pulledDown) {
        endClimb("opened without pulling down: drop", true);
        return result;
      }

      Ledge candidates[3];
      uint32_t n = 0;

      for (uint32_t i = 0; i < 2; i++) {
        if (opened[i])
          candidates[n++] = c.hands[i].ledge;
      }

      if (now - c.recentAt <= std::chrono::milliseconds(450))
        candidates[n++] = c.recent;

      for (uint32_t k = 0; k < n; k++) {
        if (!candidates[k].valid)
          continue;

        Vault vault;
        const char* why = planVault(feet, candidates[k], vault);

        if (!why) {
          c.vault    = vault;
          c.vaulting = true;
          askStep(control, VrVector3 { });

          if (climbLog())
            Logger::info(str::format("VR: Climbing: ", vault.rail ? "rail top" : "roof mantle", " started: top z ", int(vault.top), ", feet z ",
              int(feet.z), ", landing (", int(vault.landing.x), ", ", int(vault.landing.y), ", ", int(vault.landing.z), "), first stage: ",
              Vault::name(vault.stage)));

          result.vaulting = true;
          return result;
        }

        if (climbLog())
          Logger::info(str::format("VR: Climbing: no mantle: ", why, " (hold ", int(candidates[k].at.z - feet.z), " units above the feet)"));
      }

      endClimb("let go, nothing to climb onto: drop", true);
      return result;
    }

    endClimb(anyOpened ? "the last hand let go" : "the last hand lost its hold", true);
    return result;
  }


  // 12/11: the main loop's hook set up (for the queue in vr_nvse.cpp), without anything else of the climbing's
  bool vrClimbEnsureLoop() {
    if (!g_loopAsked && vrNvseAvailable()) {
      g_loopAsked = true;
      g_loopOn    = vrNvseOnMainLoop(&mainLoop);
      Logger::info(g_loopOn ? "VR: Inventory: the game's main loop hook is set (inventory changes run there)"
                            : "VR: Inventory: FNVVR_Bridge.dll has no main loop (an older bridge?): inventory changes run where they are asked");
    }

    return g_loopOn;
  }


  bool vrClimbStepAsked() {
    return g_askController.load(std::memory_order_relaxed) != 0;
  }


  bool vrClimbAvailable() {
    if (!g_loopAsked && vrNvseAvailable()) {
      g_loopAsked = true;
      g_loopOn    = vrNvseOnMainLoop(&mainLoop);

      if (!g_setPosTried) {
        g_setPosTried = true;
        g_setPos = vrNvseCompile("float x\nfloat y\nfloat z\nBegin Function { x, y, z }\nplayer.SetPosEx x y z\nEnd\n");
      }

      Logger::info(g_loopOn && g_setPos ? "VR: Climbing: the player is moved from the game's main loop (JIP LN's SetPosEx)"
        : g_loopOn ? "VR: Climbing: JIP LN's SetPosEx did not compile, climbing is off"
                   : "VR: Climbing: FNVVR_Bridge.dll has no main loop (an older bridge?), climbing is off");
    }

    // 02/12: the main loop already set up elsewhere (vrClimbEnsureLoop / vrClimbOnMainLoopToo): SetPosEx still wanted as
    // the fallback
    if (g_loopAsked && !g_setPosTried && vrNvseAvailable()) {
      g_setPosTried = true;
      g_setPos = vrNvseCompile("float x\nfloat y\nfloat z\nBegin Function { x, y, z }\nplayer.SetPosEx x y z\nEnd\n");
      Logger::info(str::format("VR: Climbing: main loop ", g_loopOn ? "on" : "OFF", ", SetPosEx (fallback) ", g_setPos ? "compiled" : "did not compile",
        ", the movement step ", stepMode() ? "hooked (used)" : "not used"));
    }

    // 02/12: or moved inside the movement step (vrClimbConfigure), SetPosEx not needed then
    return g_loopOn && (g_setPos || stepMode());
  }


  uintptr_t vrClimbPickActor(const VrVector3& from, const VrVector3& to, float& fraction) {
    fraction = 1.0f;
    void* hit = pick(from, to, fraction);

    if (!hit || fraction >= 1.0f)
      return 0;

    uintptr_t ref = hitReference(reinterpret_cast<uintptr_t>(hit));

    if (!ref || ref == player())
      return 0;

    return (read<uintptr_t>(ref, 0) && reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*)>(
      read<uintptr_t>(read<uintptr_t>(ref, 0), IsActorSlot))(ref, nullptr) & 0xFF) ? ref : 0;
  }


  bool vrClimbWorldBetween(const VrVector3& from, const VrVector3& to, float* found) {
    float fraction = 1.0f;
    void* hit = pick(from, to, fraction);

    if (found)
      *found = fraction;

    if (!hit || fraction >= 1.0f)
      return false;

    uintptr_t ref = hitReference(reinterpret_cast<uintptr_t>(hit));
    bool actor = ref && read<uintptr_t>(ref, 0) && (reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*)>(
      read<uintptr_t>(read<uintptr_t>(ref, 0), IsActorSlot))(ref, nullptr) & 0xFF);
    return !actor;
  }


  // 07/12 (armasolta0712): o mesmo raio, com a normal da superfície (para a arma solta, vr_gun_loose.cpp); atores não contam
  bool vrClimbWorldHit(const VrVector3& from, const VrVector3& to, float& fraction, VrVector3& normal) {
    fraction = 1.0f;
    void* hit = pick(from, to, fraction);

    if (!hit || !(fraction >= 0.0f && fraction < 1.0f))
      return false;

    normal = VrVector3 { g_ray.normal[0], g_ray.normal[1], g_ray.normal[2] };
    uintptr_t ref = hitReference(reinterpret_cast<uintptr_t>(hit));
    uintptr_t table = ref ? read<uintptr_t>(ref, 0) : 0;
    uintptr_t isActor = table ? read<uintptr_t>(table, IsActorSlot) : 0;
    bool actor = isActor && (reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*)>(isActor)(ref, nullptr) & 0xFF);
    return !actor;
  }


  bool vrClimbOnMainLoopToo(void (*loop)()) {
    g_alsoOnLoop = loop;

    if (!g_loopAsked && vrNvseAvailable()) {
      g_loopAsked = true;
      g_loopOn    = vrNvseOnMainLoop(&mainLoop);
    }

    return g_loopOn;
  }


  bool vrClimbTouch(const VrVector3& eye, const VrVector3& hand) {
    float fraction = 1.0f;
    VrVector3 d = hand - eye;
    float length = vrLength(d);

    // From the eye to a little past the hand: the hand is at or inside a surface
    if (length > 1.0f) {
      void* hit = pick(eye, hand + d * (Feeler / length), fraction);

      if (hit && fraction < 1.0f && holds(hit))
        return true;
    }

    // Short feelers around the hand
    const VrVector3 ways[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };

    for (const VrVector3& way : ways) {
      void* hit = pick(hand, hand + way * Feeler, fraction);

      if (hit && fraction < 1.0f && holds(hit))
        return true;
    }

    return false;
  }


  bool vrClimbSitting() {
    static void* script = nullptr;
    static bool tried = false;

    if (!tried) {
      tried  = true;
      script = vrNvseCompile("ref rWho\nfloat fVal\nBegin Function { rWho }\nset fVal to rWho.GetSitting\nSetFunctionValue fVal\nEnd\n");
    }

    double value = 0.0;
    return script && vrNvseNumber(script, reinterpret_cast<void*>(player()), value) && value != 0.0;
  }


  bool vrClimbPlayerAt(VrVector3& position) {
    uintptr_t object = player();

    if (!object || !VrGameMemory::readable(object + VrGame::RefLocation, sizeof(VrVector3)))
      return false;

    position = read<VrVector3>(object, VrGame::RefLocation);
    return true;
  }


  void vrClimbHold(const VrVector3& position, bool moved) {
    g_wanted.age  = 0;
    g_wanted.kind = Want::Hold;
    g_wanted.move = moved;
    g_wanted.to   = position;
  }


  void vrClimbLetGo(const VrVector3& velocity) {
    g_wanted.kind     = Want::LetGo;
    g_wanted.move     = false;
    g_wanted.velocity = velocity;
  }



}
