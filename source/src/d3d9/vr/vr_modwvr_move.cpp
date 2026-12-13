#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include <windows.h>

#include "../../util/config/config.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_climb.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_modwvr_move.h"

namespace dxvk {

  // 09/12 (andar0912): MODWVR 1.2's walking, view and body on foot (C:\src\fnv-re\modwvr12-andar-cabeca-corpo.md), reimplemented
  // from its decompiled C (C:\src\modwvr-decomp\MODWVR\fn\<address>_*.c); every constant read from the DLL's data and named here
  // with the function it is in. Nothing of the game's is written but what MODWVR writes: the Move argument (0x00895110), the
  // stride's delta (0x00494390), the movement step's displacement (controller vtable slot 50) and the player's place after it

  namespace {

    using Clock = std::chrono::steady_clock;

    // ---- the keys (read once)
    std::atomic<bool> g_init     = { false };
    bool              g_spine    = true;
    bool              g_analog   = true;
    bool              g_stabilise = true;
    bool              g_sprint   = true;
    bool              g_leash    = true;
    bool              g_pivot    = true;
    bool              g_sneak    = true;
    std::atomic<bool> g_onFoot   = { false };

    // MODWVR's config +0x28 (units per metre; 70 when unset: 0x10c54a40)
    constexpr float U = 69.99f;

    // ---- the game (FalloutNV.exe 1.4.0.525; each checked before use)
    constexpr uintptr_t PickAnimations       = 0x00895110;   // Actor::PickAnimations (QAEXMM: thiscall, two floats, ret 8)
    constexpr uint8_t   PickAnimationsStart[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x8C, 0x01, 0x00, 0x00 };
    constexpr uintptr_t PickAnimationsSites[] = { 0x0094006C, 0x009400B0, 0x009426AE, 0x0094753A };   // MODWVR's 4 return addresses - 5
    constexpr uintptr_t AnimGetDelta         = 0x00494390;   // Animation::GetDelta (thiscall: float* delta, actor, a3, a4; ret 0x10)
    constexpr uint8_t   AnimGetDeltaStart[]  = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x74, 0x56, 0x57 };
    constexpr uintptr_t AnimGetDeltaSites[]  = { 0x009E9F16, 0x009E9F2F };   // MODWVR's return addresses 0x9e9f1b / 0x9e9f34
    constexpr uintptr_t ActorMoveSpeed       = 0x008A0B10;   // thiscall (actor), float in ST0 (MODWVR 0x10282df0)
    constexpr uint8_t   ActorMoveSpeedStart[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xF8 };
    constexpr uintptr_t ActorCharController  = 0x009306D0;
    constexpr uint8_t   ActorCharControllerStart[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC, 0x83, 0x78 };
    constexpr uintptr_t ControllerGetPosition = 0x00812B00;  // bhkCharacterController::GetPosition (thiscall, float* out; game units)
    constexpr uint8_t   ControllerGetPositionStart[] = { 0x53, 0x8B, 0xDC, 0x51, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0xEC };
    constexpr uintptr_t RefSetLocation       = 0x00575830;   // TESObjectREFR::SetLocationOnReference (thiscall, float* place)
    constexpr uint8_t   RefSetLocationStart[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x44, 0x89, 0x4D, 0xBC };
    constexpr uintptr_t MoveTableSlot        = 0x010C49C4 + 50 * 4;   // the controller's movement step (vr_climb.cpp's slot)
    constexpr uintptr_t MoveGame             = 0x00C73170;
    constexpr uintptr_t FrameDt              = 0x011F63A0;
    constexpr uintptr_t SettingRunMult       = 0x011D0898;   // fMoveRunMult (value at +4; MODWVR's fallback 4.0)
    constexpr uintptr_t SettingWalkRatio     = 0x011E0B78;   // a setting MODWVR reads at +4 (fallback 1.8; its name not found)
    constexpr uintptr_t PlayerMoverVtable    = 0x0109297C;
    constexpr uintptr_t ActorMover           = 0x190;
    constexpr uintptr_t MoverWanted          = 0x88;          // the mover's wanted velocity x/y (units/s)
    constexpr uintptr_t MoverMoveFlagsByte   = 0x94;
    constexpr uintptr_t ProcessKnockState    = 0x2EC;
    constexpr uintptr_t ControllerState      = 0x3F0;
    constexpr uintptr_t ControllerFlags      = 0x414;
    constexpr uintptr_t Camera1stNode        = 0x011E07D0;
    constexpr uintptr_t NodeName = 0x08, NodeParent = 0x18, NodeLocalTrans = 0x58, NodeLocalScale = 0x64, NodeWorldRot = 0x68,
                        NodeWorldTrans = 0x8C, NodeWorldScale = 0x98;
    constexpr uint32_t  AvAgility = 10, AvActionPoints = 12;
    constexpr uintptr_t AvCurrent = 0x0C, AvMax = 0x20;   // the AV owner's table (MODWVR 0x10435140 / 0x10435120)
    constexpr uintptr_t ActorDamageActionPoints = 0x33C;  // the actor's table (PlayerCharacter: 0x0093AB80)

    using PickFn      = void (__fastcall*)(uintptr_t actor, void* unused, float arg, float arg2);
    using DeltaFn     = uint8_t (__fastcall*)(uintptr_t anim, void* unused, float* delta, uintptr_t actor, uint32_t a3, uint32_t a4);
    using SpeedFn     = float (__fastcall*)(uintptr_t actor, void* unused);
    using CtrlFn      = uintptr_t (__fastcall*)(uintptr_t actor, void* unused);
    using GetPosFn    = void (__fastcall*)(uintptr_t controller, void* unused, float* out);
    using SetPosFn    = void (__fastcall*)(uintptr_t ref, void* unused, const float* place);
    using FlagsFn     = uint32_t (__fastcall*)(uintptr_t mover, void* unused);
    using AvFn        = float (__fastcall*)(uintptr_t owner, void* unused, uint32_t av);
    using DamageApFn  = void (__fastcall*)(uintptr_t actor, void* unused, float points);
    using MoveStepFn  = int (__fastcall*)(uintptr_t controller, void* unused, float* request);

    bool g_pickHooked = false, g_strideHooked = false, g_stepHooked = false, g_ctrlOk = false, g_posOk = false, g_speedOk = false;
    std::atomic<uintptr_t> g_stepNext = { 0 };
    std::atomic<uintptr_t> g_ctrlCache = { 0 };   // the player's controller, read on foot each frame (MODWVR keeps it too: 0x11cfdf08)

    uint64_t ms() {
      return GetTickCount64();
    }

    float seconds() {
      static const Clock::time_point start = Clock::now();
      return std::chrono::duration<float>(Clock::now() - start).count();
    }

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      return *reinterpret_cast<const T*>(base + offset);
    }

    uintptr_t player() {
      return *reinterpret_cast<const uintptr_t*>(VrGame::Player);
    }

    bool finite(float v) {
      return std::isfinite(v);
    }

    float setting(uintptr_t address, float fallback) {
      float v = rd<float>(address, 4);
      return finite(v) && v > 0.0f ? v : fallback;
    }

    // MODWVR 0x102957d0 / 0x102956d0: the mover's movement flags (its table +0x20) when it is the game's code
    bool moveFlags(uintptr_t actor, uint32_t& flags) {
      uintptr_t mover = rd<uintptr_t>(actor, ActorMover);

      if (!mover || !VrGameMemory::readable(mover, 4))
        return false;

      uintptr_t table = rd<uintptr_t>(mover, 0);

      if (!table || !VrGameMemory::readable(table + 0x20, 4))
        return false;

      uintptr_t fn = rd<uintptr_t>(table, 0x20);

      if (fn < 0x00401000 || fn >= 0x01000000)
        return false;

      flags = reinterpret_cast<FlagsFn>(fn)(mover, nullptr);
      return true;
    }

    uintptr_t controllerOf(uintptr_t actor) {
      return g_ctrlOk && actor ? reinterpret_cast<CtrlFn>(ActorCharController)(actor, nullptr) : 0;
    }

    // MODWVR 0x10295670: 2 = the controller in state 5 or swimming (0x800), 1 = state 1 or 2 (jumping, in the air), 0 = else
    int airMode(uintptr_t actor) {
      uintptr_t c = controllerOf(actor);
      uint32_t flags = 0;
      bool hasFlags = moveFlags(actor, flags);
      int32_t state = c && VrGameMemory::readable(c + ControllerState, 4) ? rd<int32_t>(c, ControllerState) : -1;

      if ((c && state == 5) || (hasFlags && (flags & 0x800)))
        return 2;

      if (!c)
        return 0;

      return state == 1 || state == 2 ? 1 : 0;
    }

    float av(uintptr_t actor, uintptr_t slot, uint32_t index) {
      uintptr_t owner = actor + VrGame::ActorValueOwnerBase;
      uintptr_t table = rd<uintptr_t>(owner, 0);
      return reinterpret_cast<AvFn>(rd<uintptr_t>(table, slot))(owner, nullptr, index);
    }

    bool damageAp(uintptr_t actor, float points) {
      uintptr_t table = rd<uintptr_t>(actor, 0);

      if (!table || !VrGameMemory::readable(table + ActorDamageActionPoints, 4))
        return false;

      reinterpret_cast<DamageApFn>(rd<uintptr_t>(table, ActorDamageActionPoints))(actor, nullptr, points);
      return true;
    }

    // ---- counters (the 5 s window)
    struct Counters {
      uint32_t stickFrames = 0, walkFrames = 0, runFrames = 0, pickRun = 0, pickRunOverride = 0, pickWalk = 0, pickSprint = 0;
      uint32_t strides = 0, knockStrides = 0;
      uint32_t sprintStarts = 0, sprintStops = 0, sprintRefused = 0;
      float    sprintSeconds = 0.0f, apDrained = 0.0f;
      uint32_t leashFrames = 0, leashWalking = 0, stepsTaken = 0, stepsDropped = 0, stepsBlocked = 0, stepsTiny = 0, placeFixes = 0;
      float    pendingAdded = 0.0f, pendingCapped = 0.0f, pendingMoved = 0.0f, pendingMost = 0.0f;
      uint32_t cameraFrames = 0, restFrames = 0, frozenFrames = 0, refusedFrames = 0, smootherResets = 0;
      float    restMostCm = 0.0f, baseShiftMostCm = 0.0f, followMostCm = 0.0f;
      uint32_t pivots = 0;
      float    pivotDegrees = 0.0f;
      uint32_t sneakTaps = 0, sneakWants = 0, sneakGiveUps = 0, capFrames = 0;
    };

    std::mutex g_countLock;
    Counters   g_count;
    std::string g_lastSprintWhy = "-";

    // ================================================================ item 2: analog speed (0x10435880, 0x10435280, 0x102822f0)
    std::atomic<float>    g_analogS       = { 0.0f };   // 0x11d007c0
    std::atomic<int>      g_analogMode    = { 0 };      // 0x11d007c4: 0 none, 1 walk, 2 run
    std::atomic<uint64_t> g_analogStamp   = { 0 };      // 0x11d007c8
    std::atomic<bool>     g_runOverride   = { false };  // 0x11d007bd
    bool                  g_walkLatch     = true;       // 0x11333498
    std::atomic<float>    g_lastMoveArg   = { 0.0f };   // 0x113334a8
    std::atomic<uint64_t> g_lastMoveStamp = { 0 };      // 0x11d00840
    PickFn                g_pickNext      = nullptr;
    DeltaFn               g_deltaNext     = nullptr;

    // ================================================================ item 4: sprint (0x10436610, 0x10435e00, 0x10436170)
    std::atomic<bool>     g_sprinting     = { false };  // 0x11d007be
    std::atomic<bool>     g_sprintArmed   = { false };  // 0x11d007bf
    std::atomic<uint64_t> g_filterStamp   = { 0 };      // 0x11d00800
    std::atomic<float>    g_sprintRate    = { 0.0f };   // 0x1133349c (1 / duration)
    float                 g_lastAp        = -1.0f;      // 0x113334a0
    LARGE_INTEGER         g_sprintQpc     = { };        // 0x11d00808
    uint64_t              g_swimStamp     = 0;          // 0x11935fb8

    // MODWVR 0x10436170: the seconds a full bar lasts from Agility: 10 s at 1 to 15 s at 5 (1.25 s a point), then 1 s a point to 20 s at 10
    float sprintDuration(float agility) {
      if (!finite(agility) || agility < 0.0f)
        return 15.0f;

      float a = std::clamp(agility, 1.0f, 10.0f);
      return a > 5.0f ? (a - 5.0f) * 5.0f / 5.0f + 15.0f : (a - 1.0f) * 5.0f * 0.25f + 10.0f;
    }

    // MODWVR 0x102955b0: swimming or in state 5 now or within 500 ms
    bool swimRecently(uintptr_t actor) {
      uint64_t now = ms();

      if (airMode(actor) == 2)
        g_swimStamp = now;

      return g_swimStamp && now - g_swimStamp < 500;
    }

    // MODWVR 0x10435e00, each Move of the player: the AP drained while sprinting; false when not sprinting (or skipped)
    bool sprintTick(uintptr_t actor) {
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      static LARGE_INTEGER freq = { };

      if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);

      if (g_sprinting.load()) {
        if (ms() - g_filterStamp.load() > 200)
          vrModwvrSprintStop("the gameplay input stopped");
      }

      uint32_t flags = 0;
      bool sneaking = moveFlags(actor, flags) && (flags & 0x400);

      if (g_sprinting.load() && !sneaking && !swimRecently(actor)) {
        float dt = 0.0f;

        if (g_sprintQpc.QuadPart)
          dt = std::min(float(double(now.QuadPart - g_sprintQpc.QuadPart) / double(freq.QuadPart)), 0.1f);

        g_sprintQpc = now;
        float ap = av(actor, AvCurrent, AvActionPoints);

        // no regeneration while sprinting: what came back since the last step taken off again
        if (g_lastAp >= 0.0f && ap > g_lastAp + 0.01f) {
          damageAp(actor, ap - g_lastAp);
          ap = av(actor, AvCurrent, AvActionPoints);
        }

        float most = std::max(av(actor, AvMax, AvActionPoints), 0.0f);
        float drain = most * g_sprintRate.load() * dt;

        if (drain > 0.0f && damageAp(actor, drain)) {
          float after = av(actor, AvCurrent, AvActionPoints);
          std::lock_guard<std::mutex> lock(g_countLock);
          g_count.apDrained += std::max(ap - after, 0.0f);
          ap = after;
        }

        {
          std::lock_guard<std::mutex> lock(g_countLock);
          g_count.sprintSeconds += dt;
        }

        g_lastAp = ap;

        if (ap >= 0.5f)
          return true;

        vrModwvrSprintStop("no AP left");
      }

      g_lastAp = -1.0f;
      g_sprintQpc.QuadPart = 0;
      return false;
    }

    // MODWVR 0x10435280 on Actor::PickAnimations' four calls: the speed argument from the stick's analog part, x1.35 sprinting
    void __fastcall pickHook(uintptr_t actor, void* unused, float arg, float arg2) {
      if (actor && actor == player()) {
        int mode = g_analogMode.load();

        if (g_analog && mode != 0 && ms() - g_analogStamp.load() < 200 && finite(arg)) {
          float s = g_analogS.load();
          uint32_t flags = 0;
          bool running = moveFlags(actor, flags) && (flags & 0x200);
          std::lock_guard<std::mutex> lock(g_countLock);

          if (running) {
            g_count.pickRun++;
            arg = s;

            if (mode == 2)
              g_runOverride = false;
          } else if (mode == 2) {
            g_runOverride = true;
            g_count.pickRunOverride++;
            arg = s * arg;
          } else {
            g_count.pickWalk++;
            arg = setting(SettingRunMult, 4.0f) * s;
          }
        }

        if (finite(arg)) {
          if (g_sprint && sprintTick(actor)) {
            arg *= 1.35f;   // 0x10c5e3c0
            std::lock_guard<std::mutex> lock(g_countLock);
            g_count.pickSprint++;
          }

          g_lastMoveArg   = arg;
          g_lastMoveStamp = ms();
        }
      }

      g_pickNext(actor, nullptr, arg, arg2);
    }

    // MODWVR 0x10282df0: the stride from the mover's wanted direction and the actor's speed this frame
    bool stride(uintptr_t actor, float f, float* out) {
      uintptr_t mover = rd<uintptr_t>(actor, ActorMover);

      if (!mover || rd<uintptr_t>(mover, 0) != PlayerMoverVtable || !g_speedOk)
        return false;

      float vx = rd<float>(mover, MoverWanted), vy = rd<float>(mover, MoverWanted + 4);
      float len = std::sqrt(vx * vx + vy * vy);
      float speed = reinterpret_cast<SpeedFn>(ActorMoveSpeed)(actor, nullptr);
      float dt = rd<float>(FrameDt, 0);

      if (f <= 0.0f || f >= 10.0f)
        f = 1.0f;

      if (!(len > 1e-4f) || !(speed >= 0.0f && speed <= 5000.0f) || !(dt >= 0.0f && dt <= 0.5f))
        return false;

      float d = dt * speed * f;
      out[0] = vx / len * d;
      out[1] = vy / len * d;
      out[2] = 0.0f;
      return true;
    }

    // MODWVR 0x102822f0 on Animation::GetDelta's two calls for the player's movement (0x9E9F16 / 0x9E9F2F)
    uint8_t __fastcall deltaHook(uintptr_t anim, void* unused, float* delta, uintptr_t actor, uint32_t a3, uint32_t a4) {
      uint8_t result = g_deltaNext(anim, nullptr, delta, actor, a3, a4);

      if (!delta || !actor || actor != player() || rd<uint32_t>(VrGame::VatsCameraState, 0) != 0)
        return result;

      uintptr_t process = rd<uintptr_t>(actor, VrGame::ActorProcess);
      bool knock = process && uint16_t(rd<uint16_t>(process, ProcessKnockState) - 2) < 3;

      if (!knock) {
        uintptr_t mover = rd<uintptr_t>(actor, ActorMover);
        bool moving = !mover || rd<uintptr_t>(mover, 0) != PlayerMoverVtable || (rd<uint8_t>(mover, MoverMoveFlagsByte) & 0xF) != 0;

        if (!g_analog || !moving)
          return result;
      }

      float rate = rd<float>(anim, 0x114);

      if (knock) {
        if (stride(actor, rate, delta)) {
          std::lock_guard<std::mutex> lock(g_countLock);
          g_count.knockStrides++;
        }

        return result;
      }

      if (!(delta[0] * delta[0] + delta[1] * delta[1] > 0.0f))
        return result;

      float f = g_lastMoveArg.load();

      if (ms() - g_lastMoveStamp.load() > 200 || !finite(f) || f < 0.0f || f >= 20.0f)
        return result;

      float out[3] = { 0.0f, 0.0f, 0.0f };

      if (stride(actor, f * rate, out) && out[0] * out[0] + out[1] * out[1] > 0.0f) {
        delta[0] = out[0];
        delta[1] = out[1];
        std::lock_guard<std::mutex> lock(g_countLock);
        g_count.strides++;
      }

      return result;
    }

    // ================================================================ item 5: the pending walk and the movement step (0x1041a740, 0x10419570)
    std::mutex g_pendingLock;
    float      g_pendingX = 0.0f, g_pendingY = 0.0f;   // 0x11cfdf18 / 0x11cfdf1c (units)
    float      g_pendingAt = 0.0f;                     // 0x11cfdf20 (s)

    int __fastcall stepHook(uintptr_t controller, void* unused, float* request) {
      auto next = reinterpret_cast<MoveStepFn>(g_stepNext.load(std::memory_order_relaxed));
      uintptr_t self = player();

      if (!request || !controller || !self || !g_leash || controller != g_ctrlCache.load(std::memory_order_relaxed) || vrClimbStepAsked())
        return next(controller, unused, request);

      float dt = request[0];
      int32_t state = rd<int32_t>(controller, ControllerState);
      uint32_t cflags = rd<uint32_t>(controller, ControllerFlags);
      float takeX = 0.0f, takeY = 0.0f;
      {
        std::lock_guard<std::mutex> lock(g_pendingLock);

        if (g_pendingX != 0.0f || g_pendingY != 0.0f) {
          if (seconds() - g_pendingAt > 0.1f) {   // 0x10aa2b18: too old, dropped
            std::lock_guard<std::mutex> c(g_countLock);
            g_count.stepsDropped++;
            g_pendingX = g_pendingY = 0.0f;
          } else if (!(dt > 1e-4f) || state == 4 || (cflags & 0x80000)) {
            std::lock_guard<std::mutex> c(g_countLock);
            g_count.stepsBlocked++;
          } else {
            takeX = g_pendingX;
            takeY = g_pendingY;
            float len = std::sqrt(takeX * takeX + takeY * takeY);

            if (len > 7.0f) {   // 0x10c4eea0
              takeX *= 7.0f / len;
              takeY *= 7.0f / len;
            }
          }
        }
      }

      if (takeX == 0.0f && takeY == 0.0f)
        return next(controller, unused, request);

      // The world's x/y to the step's own (the player's heading, +0x2C): MODWVR's x' = X sin - Y cos, y' = X cos + Y sin
      float h = rd<float>(self, VrGame::RefHeading);
      float s = std::sin(h), c = std::cos(h);
      float lx = takeX * s - takeY * c;
      float ly = takeX * c + takeY * s;
      float stickX = request[4], stickY = request[5];

      if (std::abs(lx + stickX) <= 0.06f && std::abs(ly + stickY) <= 0.06f) {   // 0x10c74a50
        std::lock_guard<std::mutex> lock(g_countLock);
        g_count.stepsTiny++;
        return next(controller, unused, request);
      }

      float before[4] = { }, after[4] = { };
      bool hasBefore = false;

      if (g_posOk) {
        reinterpret_cast<GetPosFn>(ControllerGetPosition)(controller, nullptr, before);
        hasBefore = finite(before[0]) && finite(before[1]) && finite(before[2]);
      }

      VrVector3 playerBefore = rd<VrVector3>(self, VrGame::RefLocation);
      request[4] = stickX + lx;
      request[5] = stickY + ly;
      int result = next(controller, unused, request);
      request[4] = stickX;
      request[5] = stickY;
      bool fixed = false;

      // The controller moved more than the player's place did: the place brought along (the game's SetPos)
      if (hasBefore) {
        reinterpret_cast<GetPosFn>(ControllerGetPosition)(controller, nullptr, after);

        if (finite(after[0]) && finite(after[1]) && finite(after[2])) {
          VrVector3 playerAfter = rd<VrVector3>(self, VrGame::RefLocation);
          float gx = (after[0] - before[0]) - (playerAfter.x - playerBefore.x);
          float gy = (after[1] - before[1]) - (playerAfter.y - playerBefore.y);

          if (std::sqrt(gx * gx + gy * gy) > 0.05f) {   // 0x10aa2990
            float place[3] = { playerAfter.x + gx, playerAfter.y + gy, playerAfter.z };
            reinterpret_cast<SetPosFn>(RefSetLocation)(self, nullptr, place);
            fixed = true;
          }
        }
      }

      {
        std::lock_guard<std::mutex> lock(g_pendingLock);
        g_pendingX -= takeX;
        g_pendingY -= takeY;
      }

      std::lock_guard<std::mutex> lock(g_countLock);
      g_count.stepsTaken++;
      g_count.pendingMoved += std::sqrt(takeX * takeX + takeY * takeY);

      if (fixed)
        g_count.placeFixes++;

      return result;
    }

    // ================================================================ item 5: the leash (0x108946b0)
    struct Leash {
      bool      hasLast = false;
      VrVector3 last;
      float     speed   = 0.0f;    // S+0xd34
      bool      walking = false;   // S+0xd3c
      float     radius  = 0.15f;   // S+0xd38
    } g_leashState;

    // ================================================================ item 3: the view's base (0x104af3b0, 0x104bd4a0, 0x104a9530, 0x10436750)
    struct Freeze {
      bool      has = false, moving = false;   // 0x11d0b8e3, 0x11d0b900
      VrVector3 offset;                        // 0x11d0b8f4
    } g_freeze;

    struct Stabiliser {
      bool      has = false;                   // 0x11d0b76b
      VrVector3 offset;                        // 0x11d0b7b8
    } g_stab;

    struct Smoother {
      bool      on = false;                    // 0x11d007f4
      float     sx = 0, sy = 0, sz = 0;        // 0x11d00858 / 5c / 60
      float     px = 0, py = 0;                // 0x11d00864 / 68 (the last raw x/y)
      float     vx = 0, vy = 0, vz3 = 0;       // 0x11d00870 / 74 / 78
      float     zS = 0, zPrev = 0;             // 0x11d0087c, 0x11d00880
      float     vz = 0, airT = 0;              // 0x11d00884, 0x11d00888
      int       lastMode = 0;                  // 0x11d0088c
      float     ring[12][3] = { }, ringDt[12] = { };
      int       ringCount = 0, ringNext = 0;   // 0x11d00950 / 54
      float     zRing[64] = { }, zRingDt[64] = { };
      int       zCount = 0, zNext = 0;         // 0x11d00b58 / 5c
    } g_smooth;

    float  g_restH = 0.0f;   // 0x11d0b8e4
    bool   g_restHas = false;
    int    g_restChain = -1;  // -1 unknown, 0 not the expected parents, 1 yes
    // 0x10074890: 1-unit bins of 20..300 units (0x12d bins)
    uint32_t g_histCount[0x12D] = { };
    double   g_histSum[0x12D]   = { };
    std::atomic<float> g_gameEyeUnits = { 0.0f };   // 0x113daa48

    void resetSmoother(float x, float y, float z, int mode) {
      Smoother& m = g_smooth;
      m.on = true;
      m.sx = x; m.sy = y; m.sz = 0.0f;
      m.px = x; m.py = y;
      m.vx = m.vy = m.vz3 = 0.0f;
      m.zS = z; m.zPrev = z;
      m.vz = 0.0f; m.airT = 0.0f;
      m.lastMode = mode;
      m.ringCount = m.ringNext = 0;
      m.zCount = m.zNext = 0;
    }

    // MODWVR 0x10436750: x/y (in/out), z (in/out), roomWalk (this frame's added walk, units), mode, stick idle
    void smooth(float& x, float& y, float& z, const VrVector3& roomWalk, int mode, bool stickIdle, float dt) {
      Smoother& m = g_smooth;

      if (!m.on) {
        resetSmoother(x, y, z, mode);
        return;
      }

      float dx = (x - m.px) - roomWalk.x;
      float dy = (y - m.py) - roomWalk.y;
      float dist = std::sqrt(dx * dx + dy * dy);

      if (!(dt > 0.0f) || dt > 0.25f || dist > 2.0f * U || std::abs(z - m.zPrev) > 1.5f * U) {
        std::lock_guard<std::mutex> lock(g_countLock);
        g_count.smootherResets++;
        resetSmoother(x, y, z, mode);
        return;
      }

      m.ring[m.ringNext][0] = dx;
      m.ring[m.ringNext][1] = dy;
      m.ring[m.ringNext][2] = 0.0f;
      m.ringDt[m.ringNext] = dt;
      m.ringNext = (m.ringNext + 1) % 12;
      m.ringCount = std::min(m.ringCount + 1, 12);

      float sumT = 0.0f, sx = 0.0f, sy = 0.0f;

      for (int i = 0, k = m.ringNext + 11; i < m.ringCount; i++, k--) {
        int j = k % 12;
        sumT += m.ringDt[j];
        sx += m.ring[j][0];
        sy += m.ring[j][1];

        if (sumT >= 0.03f)   // 0x10aa2980
          break;
      }

      sumT = std::max(sumT, 1e-4f);
      float ex = sx / sumT, ey = sy / sumT;
      float est = std::sqrt(ex * ex + ey * ey);
      float cur = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz3 * m.vz3);
      float tau = est < cur ? 0.035f : 0.05f;   // 0x10aa2984 slowing, 0x10aa2990 speeding up
      float a = 1.0f - std::exp(-dt / tau);
      float nvx = (ex - m.vx) * a + m.vx;
      float nvy = (ey - m.vy) * a + m.vy;
      float nvz = (0.0f - m.vz3) * a + m.vz3;

      // the stick idle and the base hardly moving: the velocity let go fast (0.02 s; 0x10aa2978)
      if (stickIdle && dist < U * 0.01f) {
        float k = std::exp(-dt / 0.02f);
        nvx *= k; nvy *= k; nvz *= k;
      }

      m.vx = nvx; m.vy = nvy; m.vz3 = nvz;

      float Px = nvx * dt + roomWalk.x + m.sx;
      float Py = nvy * dt + roomWalk.y + m.sy;
      float Pz = nvz * dt + 0.0f + m.sz;
      float speed = std::sqrt(nvx * nvx + nvy * nvy + nvz * nvz);

      if (speed > 0.001f) {   // 0x10aa2950
        float lead = (Px - x) * (nvx / speed) + (Py - y) * (nvy / speed) + Pz * (nvz / speed);
        float most = speed / 60.0f + U * 0.005f;   // 0x10aa6be8, 0x10aa2960

        if (lead > most) {
          Px -= (lead - most) * (nvx / speed);
          Py -= (lead - most) * (nvy / speed);
          Pz -= (lead - most) * (nvz / speed);
        }
      }

      float f = 1.0f - std::exp(-dt / 0.12f);   // 0x10aa29c0
      m.sx = (x - Px) * f + Px;
      m.sy = (y - Py) * f + Py;
      m.sz = (0.0f - Pz) * f + Pz;
      float ox = m.sx - x, oy = m.sy - y;
      float off = std::sqrt(ox * ox + oy * oy);
      float clamp = U * 0.4f;   // 0x10aa2a20

      if (off > clamp) {
        m.sx = x + ox * (clamp / off);
        m.sy = y + oy * (clamp / off);
        m.sz = 0.0f;
      }

      {
        std::lock_guard<std::mutex> lock(g_countLock);
        g_count.followMostCm = std::max(g_count.followMostCm, std::min(off, clamp) / U * 100.0f);
      }

      m.px = x;
      m.py = y;

      // the height: 64 frames of its changes, the last 0.15 s of them (0x10aa29cc)
      float dz = z - m.zPrev;
      float carried = m.zS - m.zPrev;
      m.zRing[m.zNext] = dz;
      m.zRingDt[m.zNext] = dt;
      m.zNext = (m.zNext + 1) & 63;
      m.zCount = std::min(m.zCount + 1, 64);
      float zSum = 0.0f, zT = 0.0f;

      for (int i = 0, k = m.zNext + 63; i < m.zCount; i++, k--) {
        int j = k & 63;
        zT += m.zRingDt[j];
        zSum += m.zRing[j];

        if (zT >= 0.15f)
          break;
      }

      m.zPrev = z;
      float zNew;
      bool air;

      if (mode == 1) {
        m.airT += dt;
        air = dz > 0.0f;   // rising in the air
      } else {
        m.airT = 0.0f;
        air = false;
      }

      if (!air && mode != 2 && m.airT <= 0.12f) {
        float base = m.lastMode == 1 && mode == 0 ? 0.0f : m.vz;
        m.vz = (1.0f - std::exp(-dt / 0.05f)) * (zSum / std::max(zT, 1e-4f) - base) + base;
        float pred = m.vz * dt + m.zS;

        if (std::abs(m.vz) > 0.001f) {
          float sign = m.vz > 0.0f ? 1.0f : -1.0f;
          float lead = (pred - z) * sign;
          float most = std::abs(m.vz) / 60.0f + U * 0.003f;   // 0x10aa2958

          if (lead > most)
            pred -= (lead - most) * sign;
        }

        zNew = (1.0f - std::exp(-dt / 0.1f)) * (z - pred) + pred;   // 0x10aa29bc
        zNew = std::clamp(zNew, z - U * 0.35f, z + U * 0.35f);      // 0x10aa2a14
      } else {
        m.vz = 0.0f;
        m.zCount = m.zNext = 0;
        zNew = std::exp(-dt / 0.05f) * carried + z;
      }

      m.lastMode = mode;
      m.zS = zNew;
      x = m.sx;
      y = m.sy;
      z = zNew;
    }

    // MODWVR 0x104af3b0, read only: Camera1st's height were Bip01 Looking and Bip01 NonAccum at rest (identity turns, NonAccum
    // (0, 0, h), Looking (0, 0, its z), Camera1st (0, -3.741, 0)); h follows NonAccum's z clamped to [-40, 0], its highest
    // while not running, its lowest while running. The difference to Camera1st's height now, or false
    bool restDelta(uintptr_t self, bool running, float& delta) {
      if (!VrGameMemory::readable(Camera1stNode, 4))
        return false;

      uintptr_t cam = rd<uintptr_t>(Camera1stNode, 0);
      auto named = [] (uintptr_t node, const char* want) {
        if (!node || !VrGameMemory::readable(node + NodeName, 4))
          return false;

        const char* name = rd<const char*>(node, NodeName);
        return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 16) && std::strcmp(name, want) == 0;
      };

      if (!cam || !named(cam, "Camera1st") || rd<uint8_t>(self, VrGame::PlayerCurrentThirdPerson))
        return false;

      uintptr_t looking = rd<uintptr_t>(cam, NodeParent);
      uintptr_t nonAccum = looking ? rd<uintptr_t>(looking, NodeParent) : 0;
      uintptr_t bip = nonAccum ? rd<uintptr_t>(nonAccum, NodeParent) : 0;
      int chain = named(looking, "Bip01 Looking") && named(nonAccum, "Bip01 NonAccum") && named(bip, "Bip01") ? 1 : 0;

      if (chain != g_restChain) {
        g_restChain = chain;
        Logger::info(chain ? "VR: MODWVR walk: Camera1st under Bip01 Looking / NonAccum / Bip01: its height held at rest (read only)"
                           : "VR: MODWVR walk: Camera1st's parents are not Bip01 Looking / NonAccum / Bip01: its height not held at rest");
      }

      if (!chain)
        return false;

      float naZ = rd<float>(nonAccum, NodeLocalTrans + 8);
      float hNow = std::max(std::min(naZ, 0.0f), -40.0f);   // 0x10c78924

      if (!g_restHas || (!running && g_restH < hNow) || (running && hNow < g_restH))
        g_restH = hNow;

      g_restHas = true;

      auto scale = [] (float s) { return s <= 1e-4f ? 1.0f : s; };
      float sB  = rd<float>(bip, NodeWorldScale);
      float sNA = scale(rd<float>(nonAccum, NodeLocalScale));
      float sL  = scale(rd<float>(looking, NodeLocalScale));
      const float* r = reinterpret_cast<const float*>(bip + NodeWorldRot);   // row-major: world z = r[6] x + r[7] y + r[8] z
      float lookZ = rd<float>(looking, NodeLocalTrans + 8);
      float z = rd<float>(bip, NodeWorldTrans + 8)
              + sB * r[8] * g_restH
              + sB * sNA * r[8] * lookZ
              + sB * sNA * sL * (r[7] * -3.741f);
      float now = rd<float>(cam, NodeWorldTrans + 8);

      if (!finite(z) || !finite(now))
        return false;

      delta = z - now;
      return true;
    }

    // ================================================================ item 7: the sneak (0x10089930 / 0x10089ae0)
    struct Sneak {
      float start = -1.0f;      // 0x113da970
      float height = 0.0f;      // 0x113da988
      bool  first = true;       // !0x113da8be
      bool  want = false, prev = false;   // 0x113da8bc / bd
      float lastTap = -100.0f;  // 0x11251090
      bool  checking = false;   // 0x113da8bf
      float checkAt = 0.0f;     // 0x113da978
      int   refusals = 0;       // 0x113da998
      bool  gaveUp = false;     // 0x113da96d
      bool  capOn = false;      // 0x113da96c
      float capTarget = 0.0f;   // 0x113da980
      float cap = 0.0f;         // 0x113da984
      float pressFor = 0.0f;    // our control held this long (MODWVR's tap: control 8 for 0.12 s)
    } g_sn;

    // ---- the stats window
    float g_statsT = 0.0f;
    uint32_t g_frames = 0, g_onFootFrames = 0;

  }


  void vrModwvrMoveInit() {
    if (g_init.exchange(true))
      return;

    const Config& config = Config::getUserConfig(true);
    g_spine     = config.getOption<bool>("d3d9.vrBodySpineStraight", true);
    g_analog    = config.getOption<bool>("d3d9.vrMoveAnalogSpeed", true);
    g_stabilise = config.getOption<bool>("d3d9.vrCameraStabilise", true);
    g_sprint    = config.getOption<bool>("d3d9.vrSprintModwvr", true);
    g_leash     = config.getOption<bool>("d3d9.vrRoomscaleLeash", true);
    g_pivot     = config.getOption<bool>("d3d9.vrTurnPivotHead", true);
    g_sneak     = config.getOption<bool>("d3d9.vrPhysicalSneakModwvr", true);

    g_ctrlOk  = VrGameMemory::matches(ActorCharController, ActorCharControllerStart, sizeof(ActorCharControllerStart));
    g_posOk   = VrGameMemory::matches(ControllerGetPosition, ControllerGetPositionStart, sizeof(ControllerGetPositionStart))
             && VrGameMemory::matches(RefSetLocation, RefSetLocationStart, sizeof(RefSetLocationStart));
    g_speedOk = VrGameMemory::matches(ActorMoveSpeed, ActorMoveSpeedStart, sizeof(ActorMoveSpeedStart));

    // Actor::PickAnimations' four calls (the analog speed and the sprint's x1.35)
    uint32_t pickSites = 0;

    if ((g_analog || g_sprint) && VrGameMemory::matches(PickAnimations, PickAnimationsStart, sizeof(PickAnimationsStart))) {
      g_pickNext = reinterpret_cast<PickFn>(PickAnimations);

      for (uintptr_t site : PickAnimationsSites) {
        if (VrGameMemory::redirectCall(site, PickAnimations, reinterpret_cast<const void*>(&pickHook)))
          pickSites++;
      }

      g_pickHooked = pickSites > 0;
    }

    // Animation::GetDelta's two calls (the even stride)
    uint32_t deltaSites = 0;

    if (g_analog && g_speedOk && VrGameMemory::matches(AnimGetDelta, AnimGetDeltaStart, sizeof(AnimGetDeltaStart))) {
      g_deltaNext = reinterpret_cast<DeltaFn>(AnimGetDelta);

      for (uintptr_t site : AnimGetDeltaSites) {
        if (VrGameMemory::redirectCall(site, AnimGetDelta, reinterpret_cast<const void*>(&deltaHook)))
          deltaSites++;
      }

      g_strideHooked = deltaSites > 0;
    }

    // The controller's movement step (chained after climbing's, which takes the step itself while a climb asks it)
    if (g_leash && g_ctrlOk && VrGameMemory::readable(MoveTableSlot, sizeof(uintptr_t))) {
      uintptr_t before = 0;
      g_stepNext.store(*reinterpret_cast<const uintptr_t*>(MoveTableSlot));

      if (VrGameMemory::redirectVirtualChained(MoveTableSlot, MoveGame, reinterpret_cast<const void*>(&stepHook), &before)) {
        g_stepNext.store(before);
        g_stepHooked = true;
      }
    }

    Logger::info(str::format("VR: MODWVR walk (andar0912): d3d9.vrBodySpineStraight ", g_spine ? "True" : "False",
      " (the chest not turned toward the head standing, MODWVR's straight spine)"));
    Logger::info(str::format("VR: MODWVR walk (andar0912): d3d9.vrMoveAnalogSpeed ", g_analog ? "True" : "False",
      g_analog ? str::format(" (the left stick's speed: dead zone 0.1, full at 0.95, walk under ", setting(SettingWalkRatio, 1.8f) / setting(SettingRunMult, 4.0f),
        " +- 0.03 (stick 0.78 / 0.999); Actor::PickAnimations calls hooked ", pickSites, "/4; even stride on GetDelta ", deltaSites, "/2",
        g_speedOk ? "" : " (0x008A0B10 not the expected one: no stride)", ")") : std::string(" (the stick as before)")));
    Logger::info(str::format("VR: MODWVR walk (andar0912): d3d9.vrCameraStabilise ", g_stabilise ? "True" : "False",
      g_stabilise ? " (the eyes' base: the player's x/y plus the pending walk, Camera1st's height at rest (no head bob), changes under 5 cm frozen,"
                    " over 0.9 m across / outside -0.5..2.5 m / 0.5 m jumps refused; smoothed: velocity over 0.03 s, followed over 0.12 s, within 0.4 m;"
                    " height followed over 0.1 s within 0.35 m)" : " (the game camera's place as before)"));
    Logger::info(str::format("VR: MODWVR walk (andar0912): d3d9.vrSprintModwvr ", g_sprint ? "True" : "False",
      g_sprint ? str::format(" (the left stick's short click pushed: x1.35 speed, AP drained over 10-20 s by Agility, no AP regeneration; stops with no AP,"
                             " the stick under 65 % or a second click; our +4 m/s push off; Move calls hooked ", pickSites, "/4)")
               : std::string(" (our sprint as before)")));
    Logger::info(str::format("VR: MODWVR walk (andar0912): d3d9.vrRoomscaleLeash ", g_leash ? "True" : "False",
      g_leash ? str::format(" (the character within 0.15 m of the head, 0.05 m walking (over 0.35 m/s, under 0.20 back), at 0.5 m/s; the rest walked up to 35 units"
                            " pending, 7 units a movement step with the game's collision; step hooked ", g_stepHooked ? "yes" : "NO",
                            ", controller place ", g_posOk ? "read" : "NOT read (no place fix)", ")")
              : std::string(" (walking in the room moves only the view, as before)")));
    Logger::info(str::format("VR: MODWVR walk (andar0912): d3d9.vrTurnPivotHead ", g_pivot ? "True" : "False",
      g_pivot ? " (the stick's turns about the head, not the room's centre; the turn's angles and speed unchanged)" : " (turns about the room's centre)"));
    Logger::info(str::format("VR: MODWVR walk (andar0912): d3d9.vrPhysicalSneakModwvr ", g_sneak ? "True" : "False",
      g_sneak ? " (on foot, standing play: the game sneaks under 0.75 of the head's standing height, stands over 0.85 (after 3 s; 2 refusals give up);"
                " a button sneak lowers the view to 0.75 of it at 1.5 m/s; our 0.35 m crouch replaced)" : " (our sneak as before)"));
  }


  bool vrModwvrSpineStraight()   { vrModwvrMoveInit(); return g_spine; }
  bool vrModwvrAnalogSpeed()     { vrModwvrMoveInit(); return g_analog; }
  bool vrModwvrCameraStabilise() { vrModwvrMoveInit(); return g_stabilise; }
  bool vrModwvrSprintOn()        { vrModwvrMoveInit(); return g_sprint; }
  bool vrModwvrLeashOn()         { vrModwvrMoveInit(); return g_leash; }
  bool vrModwvrTurnPivotHead()   { vrModwvrMoveInit(); return g_pivot; }
  bool vrModwvrPhysicalSneak()   { vrModwvrMoveInit(); return g_sneak; }


  void vrModwvrMoveSetOnFoot(bool onFoot) {
    if (g_init.load())
      g_ctrlCache = onFoot ? controllerOf(player()) : 0;

    if (g_onFoot.exchange(onFoot) != onFoot && !onFoot) {
      g_analogMode = 0;
      g_leashState.hasLast = false;
    }
  }


  bool vrModwvrMoveOnFoot() {
    return g_onFoot.load();
  }


  void vrModwvrMoveFilterStick(float& x, float& y) {
    if (!g_init.load())
      return;

    float m = std::sqrt(x * x + y * y);
    uint64_t now = ms();

    // the sprint's stop checks (0x10435880's first half): the stick under 65 % once it was over it, the input stopped
    if (g_sprint && g_sprinting.load()) {
      uint64_t last = g_filterStamp.load();

      if (last && now - last <= 200) {
        if (m < 0.65f) {
          if (g_sprintArmed.load())
            vrModwvrSprintStop("the stick came back under 65%");
        } else {
          g_sprintArmed = true;
        }
      } else {
        vrModwvrSprintStop("the gameplay input stopped");
      }
    }

    g_filterStamp = now;

    if (!g_analog || !g_onFoot.load() || !g_pickHooked) {
      g_analogMode = 0;
      return;
    }

    const float dz = 0.1f;   // MODWVR's config +0x78, clamped to [0, 0.5] (0x10aa2a30)

    if (m <= dz) {
      g_analogMode = 0;
      g_analogS    = 0.0f;
      g_walkLatch  = true;
      x = y = 0.0f;
      return;
    }

    float s = std::clamp((m - dz) / (0.95f - dz), 0.0f, 1.0f);   // 0x10aa2aac, 0x10aa2adc
    float ratio = setting(SettingWalkRatio, 1.8f) / setting(SettingRunMult, 4.0f);
    uint32_t flags = 0;
    uintptr_t self = player();
    bool sneaking = self && moveFlags(self, flags) && (flags & 0x400);
    float out;

    if (!sneaking && !g_runOverride.load()) {
      if (!g_walkLatch) {
        out = 0.999f;   // 0x10aa2ad0

        if (s < ratio - 0.03f) {
          g_walkLatch = true;
          out = 0.78f;   // 0x10c6fc4c
        }
      } else if (s <= ratio + 0.03f) {
        out = 0.78f;
      } else {
        g_walkLatch = false;
        out = 0.999f;
      }
    } else {
      g_walkLatch = false;
      out = 0.999f;
    }

    x = x / m * out;
    y = y / m * out;
    g_analogS    = s;
    g_analogMode = g_walkLatch ? 1 : 2;
    g_analogStamp = now;

    std::lock_guard<std::mutex> lock(g_countLock);
    g_count.stickFrames++;
    (g_walkLatch ? g_count.walkFrames : g_count.runFrames)++;
  }


  bool vrModwvrSprintToggle() {
    if (!g_sprint)
      return false;

    if (g_sprinting.load()) {
      vrModwvrSprintStop("the left stick clicked again");
      return false;
    }

    uintptr_t self = player();

    if (!self || !(av(self, AvCurrent, AvActionPoints) >= 1.0f)) {
      std::lock_guard<std::mutex> lock(g_countLock);
      g_count.sprintRefused++;
      return false;
    }

    float agility = av(self, AvCurrent, AvAgility);
    float duration = sprintDuration(agility);
    g_sprintRate  = 1.0f / duration;
    g_sprintArmed = false;
    g_filterStamp = ms();
    g_sprinting   = true;
    Logger::info(str::format("VR: MODWVR sprint: started (Agility ", agility, ": a full AP bar lasts ", duration, " s; x1.35)"));
    std::lock_guard<std::mutex> lock(g_countLock);
    g_count.sprintStarts++;
    return true;
  }


  void vrModwvrSprintStop(const char* why) {
    if (!g_sprinting.exchange(false))
      return;

    Logger::info(str::format("VR: MODWVR sprint: stopped (", why, ")"));
    std::lock_guard<std::mutex> lock(g_countLock);
    g_count.sprintStops++;
    g_lastSprintWhy = why;
  }


  bool vrModwvrSprinting() {
    return g_sprinting.load();
  }


  bool vrModwvrLeash(const VrVector3& head, VrVector3& anchor, float dt, VrVector3& taken) {
    if (!g_leash)
      return false;

    Leash& l = g_leashState;
    float hx = head.x - anchor.x, hz = head.z - anchor.z;
    float d = std::sqrt(hx * hx + hz * hz);

    // the head's speed in the room (dt within (1e-4, 0.25)), smoothed by 4 dt (0x10aa2bf0); walking over 0.35 m/s, back under 0.20
    if (l.hasLast && dt > 1e-4f && dt < 0.25f) {
      float mx = head.x - l.last.x, mz = head.z - l.last.z;
      float a = std::clamp(dt * 4.0f, 0.0f, 1.0f);
      l.speed += (std::sqrt(mx * mx + mz * mz) / dt - l.speed) * a;
      l.walking = l.speed > (l.walking ? 0.20f : 0.35f);
      float want = l.walking ? 0.05f : 0.15f;
      l.radius = l.radius >= want ? std::max(l.radius - dt * 0.5f, want) : std::min(l.radius + dt * 0.5f, want);
    } else if (!l.hasLast) {
      l.speed = 0.0f;
      l.walking = false;
      l.radius = 0.15f;
    }

    l.last = head;
    l.hasLast = true;
    {
      std::lock_guard<std::mutex> lock(g_countLock);
      g_count.leashFrames++;

      if (l.walking)
        g_count.leashWalking++;
    }

    if (d <= l.radius)
      return false;

    float k = (d - l.radius) / d;
    taken = { hx * k, 0.0f, hz * k };
    anchor.x += taken.x;
    anchor.z += taken.z;
    return true;
  }


  void vrModwvrPendingAdd(float x, float y) {
    if (!finite(x) || !finite(y))
      return;

    std::lock_guard<std::mutex> lock(g_pendingLock);
    g_pendingX += x;
    g_pendingY += y;
    g_pendingAt = seconds();
    float len = std::sqrt(g_pendingX * g_pendingX + g_pendingY * g_pendingY);
    float capped = 0.0f;

    if (len > 35.0f) {   // 0x10aa2c5c
      capped = len - 35.0f;
      g_pendingX *= 35.0f / len;
      g_pendingY *= 35.0f / len;
    }

    std::lock_guard<std::mutex> c(g_countLock);
    g_count.pendingAdded += std::sqrt(x * x + y * y);
    g_count.pendingCapped += capped;
    g_count.pendingMost = std::max(g_count.pendingMost, std::min(len, 35.0f));
  }


  void vrModwvrPendingClear(const char* why) {
    std::lock_guard<std::mutex> lock(g_pendingLock);

    if (g_pendingX != 0.0f || g_pendingY != 0.0f)
      Logger::info(str::format("VR: MODWVR walk: the pending room walk (", std::sqrt(g_pendingX * g_pendingX + g_pendingY * g_pendingY), " units) dropped: ", why));

    g_pendingX = g_pendingY = 0.0f;
    g_leashState.hasLast = false;
  }


  VrVector3 vrModwvrPending() {
    std::lock_guard<std::mutex> lock(g_pendingLock);

    // as the step drops it: older than 0.1 s is no longer walked
    if (seconds() - g_pendingAt > 0.1f)
      return { };

    return { g_pendingX, g_pendingY, 0.0f };
  }


  bool vrModwvrCameraBase(VrVector3& position, float dt, bool stickIdle, const VrVector3& roomWalk) {
    uintptr_t self = player();

    if (!g_stabilise || !self || !finite(position.x) || !finite(position.y) || !finite(position.z)) {
      vrModwvrCameraReset();
      return false;
    }

    VrVector3 at = rd<VrVector3>(self, VrGame::RefLocation);

    if (!finite(at.x) || !finite(at.y) || !finite(at.z)) {
      vrModwvrCameraReset();
      return false;
    }

    uint32_t flags = 0;
    bool running = moveFlags(self, flags) && (flags & 0x200);
    float camZ = position.z;
    float rest = 0.0f;

    if (restDelta(self, running, rest)) {
      camZ += rest;
      std::lock_guard<std::mutex> lock(g_countLock);
      g_count.restFrames++;
      g_count.restMostCm = std::max(g_count.restMostCm, std::abs(rest) / U * 100.0f);
    }

    // 0x104bd4a0: the offset over the player (x/y 0: the base's x/y is the player's) frozen within 5 cm, eased 35 % a frame past it
    VrVector3 o = { 0.0f, 0.0f, camZ - at.z };
    float band = 0.05f * U;
    bool frozen = false;

    if (!g_freeze.has) {
      g_freeze.has = true;
      g_freeze.moving = false;
      g_freeze.offset = o;
    } else {
      VrVector3 d = o - g_freeze.offset;

      if (!g_freeze.moving && vrLength(d) <= band) {
        frozen = true;
      } else {
        g_freeze.moving = true;
        g_freeze.offset = g_freeze.offset + d * 0.35f;

        if (vrLength(o - g_freeze.offset) <= band * 0.2f) {
          g_freeze.moving = false;
          g_freeze.offset = o;
        }
      }

      o = g_freeze.offset;
    }

    // 0x104a9530: over 0.9 m across, under -0.5 m / over 2.5 m, or 0.5 m from the last good one: the last good one kept
    bool refused = std::sqrt(o.x * o.x + o.y * o.y) > 0.9f * U || o.z < -0.5f * U || o.z > 2.5f * U
                || (g_stab.has && vrLength(o - g_stab.offset) > 0.5f * U);

    if (refused && g_stab.has)
      o = g_stab.offset;
    else if (!refused) {
      g_stab.has = true;
      g_stab.offset = o;
    }

    float zIn = at.z + o.z;

    // 0x10074890: the eyes' height over the feet most often seen standing (20..300 units, 1-unit bins)
    if (!running && o.z > 20.0f && o.z < 300.0f) {
      int bin = std::clamp(int(o.z + 0.5f), 0, 0x12C);
      g_histCount[bin]++;
      g_histSum[bin] += o.z;
      int best = bin;

      for (int i = 0; i < 0x12D; i++) {
        if (g_histCount[i] > g_histCount[best])
          best = i;
      }

      g_gameEyeUnits = float(g_histSum[best] / double(std::max(g_histCount[best], 1u)));
    }

    // 0x104baed0 -> 0x10436750: the player's x/y plus the walk still pending; the mode from the controller
    VrVector3 pending = vrModwvrPending();
    float x = at.x + pending.x, y = at.y + pending.y, z = zIn;
    smooth(x, y, z, roomWalk, airMode(self), stickIdle, dt);
    VrVector3 out = { x, y, z };
    float shift = vrLength(VrVector3 { out.x - position.x, out.y - position.y, 0.0f });
    position = out;

    std::lock_guard<std::mutex> lock(g_countLock);
    g_count.cameraFrames++;

    if (frozen)
      g_count.frozenFrames++;

    if (refused)
      g_count.refusedFrames++;

    g_count.baseShiftMostCm = std::max(g_count.baseShiftMostCm, shift / U * 100.0f);
    return true;
  }


  void vrModwvrCameraReset() {
    g_smooth.on = false;
    g_freeze.has = false;
    g_stab.has = false;
    g_restHas = false;
  }


  float vrModwvrGameEye() {
    return g_gameEyeUnits.load() / U;
  }


  bool vrModwvrSneakUpdate(float eye, bool tracked, float calibrated, bool allowed, bool sneaking, float dt, float& capDrop) {
    Sneak& s = g_sn;
    float t = seconds();
    const float enter = std::clamp(0.75f, 0.2f, 0.98f);           // config +0x270, 0x10aa29e0 / 0x10aa2ac0
    const float exit  = std::clamp(0.85f, enter + 0.01f, 1.2f);   // config +0x274, 0x10aa2968 / 0x10aa2b08
    bool tap = false;

    if (s.start < 0.0f)
      s.start = t + 3.0f;   // 0x10aa2bc0

    // 0x10089930: the standing height: the game's eyes (calibrated) or the head's, then the highest seen
    if (tracked) {
      if (s.height <= 0.0f) {
        float gameEye = vrModwvrGameEye();
        s.height = calibrated > 0.3f && gameEye > 0.05f ? gameEye : eye;
      }

      s.height = std::max(s.height, eye);
    }

    float height = s.height;

    if (g_sneak && allowed && tracked && height > 0.5f && t > s.start) {
      float r = eye / std::max(height, 0.3f);   // 0x10aa2a08
      bool air = false;
      uintptr_t self = player();

      if (self)
        air = swimRecently(self);

      if (s.first) {
        s.first = false;
        s.want = r < (enter + exit) * 0.5f;
        s.prev = s.want;

        if (s.want && !sneaking && t - s.lastTap > 0.4f && !s.gaveUp && !air)   // 0x10aa2b68
          tap = true;
      } else {
        if (!s.want) {
          if (r < enter)
            s.want = true;
        } else if (r > exit) {
          s.want = false;
        }

        if (s.want == s.prev) {
          if (s.want && !sneaking && t - s.lastTap > 0.4f && !s.gaveUp && !air)
            tap = true;
        } else {
          s.gaveUp = false;
          s.refusals = 0;

          if (sneaking != s.want && !air)
            tap = true;

          std::lock_guard<std::mutex> lock(g_countLock);
          g_count.sneakWants++;
        }
      }

      s.prev = s.want;

      if (s.checking && t >= s.checkAt) {
        s.checking = false;

        if (sneaking == s.want)
          s.refusals = 0;
        else if (s.want && ++s.refusals > 1) {
          s.gaveUp = true;
          Logger::info("VR: MODWVR sneak: the game refused the sneak twice: given up until the head rises again");
          std::lock_guard<std::mutex> lock(g_countLock);
          g_count.sneakGiveUps++;
        }
      }
    }

    // 0x10064250: the tap (0.12 s of the sneak control), checked 0.8 s after (0x10aa2b98)
    if (tap) {
      s.lastTap = t;
      s.pressFor = 0.12f;

      if (!s.checking) {
        s.checkAt = t + 0.8f;
        s.checking = true;
      }

      std::lock_guard<std::mutex> lock(g_countLock);
      g_count.sneakTaps++;
    }

    bool press = s.pressFor > 0.0f;
    s.pressFor = std::max(s.pressFor - dt, 0.0f);

    // a sneak by the button (not wanted by the height): the view lowered to 0.75 of the height at 1.5 m/s (0x10aa2b24), back up after
    bool capNow = g_sneak && tracked && height > 0.5f && !s.want && t - s.lastTap > 0.4f && sneaking;

    if (capNow != s.capOn) {
      s.capOn = capNow;

      if (capNow) {
        s.capTarget = enter * height;

        if (s.cap <= 0.0f)
          s.cap = eye;
      }
    }

    if (!s.capOn) {
      if (s.cap > 0.0f) {
        s.cap += dt * 1.5f;

        if (s.cap >= eye)
          s.cap = 0.0f;
      }
    } else {
      s.cap = std::max(s.cap - dt * 1.5f, s.capTarget);
    }

    capDrop = s.cap > 0.0f && tracked ? std::max(eye - s.cap, 0.0f) : 0.0f;

    if (capDrop > 0.0f) {
      std::lock_guard<std::mutex> lock(g_countLock);
      g_count.capFrames++;
    }

    return press;
  }


  void vrModwvrCountPivot(float radians) {
    std::lock_guard<std::mutex> lock(g_countLock);
    g_count.pivots++;
    g_count.pivotDegrees += std::abs(radians) * 57.29578f;
  }


  void vrModwvrCountCamera(float) { }


  std::string vrModwvrMoveStatsText() {
    Counters c;
    std::string why;
    {
      std::lock_guard<std::mutex> lock(g_countLock);
      c = g_count;
      why = g_lastSprintWhy;
      g_count = Counters();
    }

    VrVector3 pending = vrModwvrPending();
    auto n = [] (float v, int digits = 1) { return str::format(std::round(v * std::pow(10.0f, float(digits))) / std::pow(10.0f, float(digits))); };
    return str::format(" mw_onfoot_frames=", g_onFootFrames, "/", g_frames,
      " mw_stick_frames=", c.stickFrames, " mw_walk_frames=", c.walkFrames, " mw_run_frames=", c.runFrames,
      " mw_pick_run=", c.pickRun, " mw_pick_run_override=", c.pickRunOverride, " mw_pick_walk=", c.pickWalk, " mw_pick_sprint=", c.pickSprint,
      " mw_strides=", c.strides, " mw_knock_strides=", c.knockStrides,
      " mw_sprint=", g_sprinting.load() ? 1 : 0, " mw_sprint_starts=", c.sprintStarts, " mw_sprint_stops=", c.sprintStops, " mw_sprint_refused=", c.sprintRefused,
      " mw_sprint_s=", n(c.sprintSeconds), " mw_ap_drained=", n(c.apDrained), " mw_sprint_last_stop=\"", why, "\"",
      " mw_leash_frames=", c.leashFrames, " mw_leash_walking=", c.leashWalking, " mw_leash_radius_m=", n(g_leashState.radius, 2),
      " mw_pending_added=", n(c.pendingAdded), " mw_pending_capped=", n(c.pendingCapped), " mw_pending_most=", n(c.pendingMost),
      " mw_pending_now=", n(vrLength(pending)), " mw_steps_taken=", c.stepsTaken, " mw_steps_dropped=", c.stepsDropped,
      " mw_steps_blocked=", c.stepsBlocked, " mw_steps_tiny=", c.stepsTiny, " mw_walked=", n(c.pendingMoved), " mw_place_fixes=", c.placeFixes,
      " mw_cam_frames=", c.cameraFrames, " mw_rest_frames=", c.restFrames, " mw_rest_most_cm=", n(c.restMostCm),
      " mw_frozen_frames=", c.frozenFrames, " mw_refused_frames=", c.refusedFrames, " mw_smoother_resets=", c.smootherResets,
      " mw_follow_most_cm=", n(c.followMostCm), " mw_base_shift_most_cm=", n(c.baseShiftMostCm), " mw_game_eye_m=", n(vrModwvrGameEye(), 3),
      " mw_pivots=", c.pivots, " mw_pivot_deg=", n(c.pivotDegrees),
      " mw_sneak_height_m=", n(g_sn.height, 3), " mw_sneak_want=", g_sn.want ? 1 : 0, " mw_sneak_wants=", c.sneakWants, " mw_sneak_taps=", c.sneakTaps,
      " mw_sneak_giveups=", c.sneakGiveUps, " mw_sneak_cap_frames=", c.capFrames);
  }


  void vrModwvrMoveStatsTick(float dt) {
    if (!g_init.load())
      return;

    g_frames++;

    if (g_onFoot.load())
      g_onFootFrames++;

    g_statsT += std::clamp(dt, 0.0f, 1.0f);

    if (g_statsT < 5.0f)
      return;

    Logger::info(str::format("VR: Stats move: win=", g_statsT, vrModwvrMoveStatsText()));
    g_statsT = 0.0f;
    g_frames = g_onFootFrames = 0;
  }

}
