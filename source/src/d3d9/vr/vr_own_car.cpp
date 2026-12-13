// 30/11 stage 1: FNVVR's own cars (see vr_own_car.h). Written from scratch: no script, formula or constant of the Halo Warthog mod
// (The Frontier's TFDC) is used. The steering wheel's grab follows Filthy Casual TTR's idea (MIT, LICENSE-FilthyCasualTTR.txt).
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_stats.h"   // 05/12 round 11 (perf-0512)
#include "vr_hitch_probe.h"   // 07/12 html0712
#include "vr_own_car.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_options_menu.h"
#include "vr_game_sound.h"
#include "vr_math.h"
#include "vr_module_path.h"
#include "vr_net.h"
#include "vr_nvse.h"
#include "vr_crash_log.h"
#include "vr_aircraft.h"
#include "vr_cabin_screens.h"
#include "vr_own_tank.h"   // 05/12: the personal tanks' turrets, guns and tracks

namespace dxvk {

  bool vrAircraftPiloting();
  bool vrTitanModeActive();
  bool vrTitanIsBtId(uint32_t id);
  bool vrClimbEnsureLoop();
  bool vrNvcoopInPvp();
  void vrWarthogEyeSmoothFrame(VrGameCameraPose& seat, float dt);

  namespace {

    constexpr float U   = VrGameUnitsPerMetre;
    constexpr float D2R = 0.0174532925f;
    constexpr const char* Plugin = "FNVVR - Veiculos.esp";

    // ---- settings (d3d9.vrOwnCar*) ----
    bool  g_on = true;
    bool  g_diag = true;
    float g_gravity = 9.81f;
    float g_speedScale = 1.0f;
    float g_grip = 1.0f;
    float g_eyeAbove = 0.70f;
    float g_wheelDegrees = 90.0f;
    bool  g_ramOn = true;
    float g_ramForce = 3.0f;
    float g_ramDamage = 1.5f;
    float g_ramThrow = 0.9f;
    bool  g_soundsOn = true;
    bool  g_hornOn = true;
    bool  g_tyreVisible = true;          // 04/12 later b: d3d9.vrOwnCarTyreVisible (a burst tyre drawn as its rim)
    bool  g_wreckFlight = true;          // 04/12 later b: d3d9.vrOwnCarWreckFlight (the wreck thrown, its hulk where it lands)
    int   g_wreckExplosion = 1;          // 04/12 later b: d3d9.vrOwnCarWreckExplosion (1 VertibirdExplosion, 0 LargeExplosion)
    constexpr float FlatWheelScale = 0.72f;
    bool  g_followersOn = true;
    float g_followerRange = 25.0f;
    float g_riderSitDown = 43.0f;

    // ---- small helpers ----
    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value = { };
      if (base && VrGameMemory::readable(base + offset, sizeof(T)))
        std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    template<typename T>
    void wr(uintptr_t base, uintptr_t offset, const T& value) {
      if (base && VrGameMemory::readable(base + offset, sizeof(T)))
        std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(T));
    }

    VrVector3 v3(float x, float y, float z) { VrVector3 v; v.x = x; v.y = y; v.z = z; return v; }

    // 06/12 (the crash agent's review of 0x9D80E5, prevention): a kept reference (or projectile) pointer is believed only when the game
    // still files THAT pointer under the stored form id (TESForm lookup by id gives it back), never by reading the id at the pointer (freed
    // memory not yet reused still reads the old id); unreadable / zero = not live
    bool refLive(uintptr_t ref, uint32_t form) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      if (!ref || !form)
        return false;

      if (!usable)
        return VrGameMemory::readable(ref + VrGame::FormId, 4) && *reinterpret_cast<const uint32_t*>(ref + VrGame::FormId) == form;

      return reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(form)) == ref;
    }
    VrVector3 cross(const VrVector3& a, const VrVector3& b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) { float l = vrLength(v); return l > 1e-6f ? v * (1.0f / l) : fallback; }
    float flat(const VrVector3& v) { return std::hypot(v.x, v.y); }
    float wrapPi(float a) { return std::remainder(a, 6.2831853f); }

    double clockNow() {
      static auto start = std::chrono::steady_clock::now();
      return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    bool isCode(uintptr_t address) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!address || !VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT)
        return false;

      return info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
    }

    using Get3DFn = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);

    uintptr_t ref3D(uintptr_t reference) {
      auto vtable = rd<uintptr_t>(reference, 0);

      if (!vtable || !VrGameMemory::readable(vtable + VrGame::RefGet3DSlot, sizeof(uintptr_t)))
        return 0;

      uintptr_t get3D = rd<uintptr_t>(vtable, VrGame::RefGet3DSlot);
      return isCode(get3D) ? reinterpret_cast<Get3DFn>(get3D)(reference, nullptr) : 0;
    }

    // The player's character controller (vr_climb.cpp: process +0x68, its level +0x28 high, the controller +0x138; its fall start +0x544,
    // its fall time +0x548)
    uintptr_t controllerOf(uintptr_t object) {
      uintptr_t process = rd<uintptr_t>(object, 0x68);
      return process && rd<uint8_t>(process, 0x28) <= 1 ? rd<uintptr_t>(process, 0x138) : 0;
    }

    void calmFall(uintptr_t object, float z) {
      uintptr_t control = controllerOf(object);

      if (control && VrGameMemory::readable(control + 0x544, 8)) {
        wr<float>(control, 0x544, z);
        wr<float>(control, 0x548, 0.0f);
      }
    }

    // ---- the console's SetPos / SetAngle (as vr_weapon_hand.cpp's titanSetPos: __cdecl reference, axis, value; read from the running
    // game's code), only with the reference's cell and the player's set and not in the 3 s after a load ----
    using SetAxisFn = void (__cdecl*)(void* reference, uint32_t axis, float value);
    constexpr uintptr_t SetPosAxis   = 0x005C0740;
    constexpr uintptr_t SetAngleAxis = 0x005C0B10;
    constexpr uint8_t   SetPosPrologue[]   = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28, 0x83, 0x7D, 0x08, 0x00 };
    constexpr uint8_t   SetAnglePrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x3C, 0x83, 0x7D, 0x08, 0x00 };
    constexpr uintptr_t RefCell = 0x40;
    int    g_nativeOk = -1;
    double g_loadedAt = -100.0;

    bool nativeReady() {
      if (g_nativeOk < 0) {
        g_nativeOk = VrGameMemory::matches(SetPosAxis, SetPosPrologue, sizeof(SetPosPrologue))
                  && VrGameMemory::matches(SetAngleAxis, SetAnglePrologue, sizeof(SetAnglePrologue)) ? 1 : 0;
        Logger::info(g_nativeOk ? "VR: Own car: the console's SetPos / SetAngle (0x005C0740 / 0x005C0B10) found: the car and the seated player are placed by them"
                                : "VR: Own car: SetPos / SetAngle NOT where they were found: our cars cannot move (d3d9.vrOwnCar off in effect)");
      }

      return g_nativeOk == 1;
    }

    bool movable(uintptr_t reference) {
      uintptr_t self = player();
      return reference && self && nativeReady() && clockNow() - g_loadedAt > 3.0 && rd<uintptr_t>(reference, RefCell) && rd<uintptr_t>(self, RefCell);
    }

    // 30/11 later (PROVEN, fnvvr_crash.log 21:32:16, the note "STILL RUNNING: SetPos the player"): the console's SetPos of the seated
    // player, called every frame from the renderer, ran into Havok's world operation queue loop (executeAllPending 0xCF7C10 ->
    // hkpPhantom::updateBroadPhase 0xD07EC0 -> queueOperation 0xC91160 -> again, a stack overflow). Our renderer runs inside Main_Swap
    // (the call at 0x0086EDE8 of Main::OnIdle 0x0086E650, the base of that crash's stack), which Main::OnIdle calls AFTER
    // AILinearTaskThreadManager::StartThreads and BEFORE WaitForThreads (decomp fallout\misc\main.cpp, Main_OnIdle): the AI threads (actor
    // movement, their character controllers in the Havok world) run meanwhile. The player's controller is a Havok phantom: moved then, its
    // broad phase update meets the world locked for phantoms. So nothing of ours moves a reference from here any more: SetPos / SetAngle
    // run only on the game's main loop (xNVSE's MainGameLoop, before Main::OnIdle: the AI threads stopped, as for the follower scripts,
    // the hits and the call), where the approved vehicles' scripts move the player too (the Titan's TitanFallout script, the Warthog's and
    // the XRE Vertibird's quest scripts, Filthy's SetPosEx from its plugin's main loop)
    bool setPosNow(uintptr_t reference, const VrVector3& at) {
      if (!vrNvseOnMainLoopNow()) {
        static uint32_t refused = 0;

        if (refused++ < 10)
          Logger::warn("VR: Own car: a SetPos asked OFF the game's main loop: refused (the Havok queue loop of 30/11)");
        return false;
      }

      if (!movable(reference) || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z))
        return false;

      // 30/11 later: noted for the crash log (an actor's SetPos moves its character controller, a Havok phantom)
      char note[160];
      std::snprintf(note, sizeof(note), "SetPos %s %08X (thread %lu) to %.1f %.1f %.1f", reference == player() ? "the player" : "our car's reference",
        rd<uint32_t>(reference, VrGame::FormId), static_cast<unsigned long>(GetCurrentThreadId()), at.x, at.y, at.z);
      vrCrashPhysicsBegin(note);
      auto fn = reinterpret_cast<SetAxisFn>(SetPosAxis);
      fn(reinterpret_cast<void*>(reference), 'X', at.x);
      fn(reinterpret_cast<void*>(reference), 'Y', at.y);
      fn(reinterpret_cast<void*>(reference), 'Z', at.z);
      vrCrashPhysicsEnd();
      return true;
    }

    bool setYawNow(uintptr_t reference, float radians) {
      if (!vrNvseOnMainLoopNow() || !movable(reference) || !std::isfinite(radians))
        return false;

      float degrees = std::fmod(radians / D2R, 360.0f);
      char note[120];
      std::snprintf(note, sizeof(note), "SetAngle Z of our car's reference %08X to %.1f", rd<uint32_t>(reference, VrGame::FormId), degrees);
      vrCrashPhysicsBegin(note);
      reinterpret_cast<SetAxisFn>(SetAngleAxis)(reinterpret_cast<void*>(reference), 'Z', degrees < 0.0f ? degrees + 360.0f : degrees);
      vrCrashPhysicsEnd();
      return true;
    }

    // a reference moved (and turned, and its fall calmed) on the game's main loop; nothing is done here. Without the main loop's hook
    // nothing is moved at all (never the old way)
    uint32_t seatCarNow();
    uint32_t g_movesAsked = 0, g_movesDone = 0, g_movesSkipped = 0;
    // 30/11 later (user: "ao morrer nasci dentro do carro e bugou tudo"): bumped by every clear (a load, the main menu, death): a move
    // queued for the main loop before it is dropped there (never the new game's player pulled to an old seat)
    uint32_t g_clearGen = 0;

    // 30/11 later (bug "o carro fica sumindo sozinho ao pilotar", PROVEN in logs-3011 FalloutNV_d3d9-fbf6.log: '3D unloaded WITH THE PLAYER
    // IN IT' at 12278 / 12463 / 14947, driving at 72-90 km/h; the reference's cell never changed in the log from the call to then (the line
    // 'reference placed; its cell' is written on each change) while the player's crossed cells e19c2 -> e19b9 -> e19af; after 'MoveTo player'
    // its cell became the player's): the console's SetPos only moves the position (TESObjectREFR::SetLocationOnReference 0x00575830 re-files
    // it in the world's persistent grid, never its cell), so the car stayed in its first cell and went with it when that cell was let go.
    // The game's own way for a reference that crossed a cell (Actor update, decomp fallout\ai\actor.cpp ~131287): if its exterior cell no
    // longer holds its position (TESObjectCELL::IsPointInCell 0x00550200), TESObjectREFR::MoveRefToNewSpace(ref, 0, the cell's world
    // (cell +0xC0)) 0x00573800, which adds it to the cell under its position and, both attached, only queues a Havok move (no unload).
    // Run here on the main loop after our SetPos, only near the player (the target cell loaded)
    using MoveRefToNewSpaceFn = void (__cdecl*)(uintptr_t reference, uintptr_t interior, uintptr_t world);
    using IsPointInCellFn     = bool (__fastcall*)(uintptr_t cell, void* unused, const VrVector3* point);
    constexpr uintptr_t MoveRefToNewSpace = 0x00573800;
    constexpr uintptr_t CellIsPointIn     = 0x00550200;
    constexpr uint8_t   MoveRefPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x44, 0xC7, 0x45, 0xF8, 0x00, 0x00, 0x00 };
    constexpr uint8_t   PointInPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x56, 0x89, 0x4D, 0xF4, 0x8B, 0x4D };
    int      g_refileOk = -1;
    uint32_t g_refiles = 0;
    uintptr_t carBody(uintptr_t root);   // 06/12: the root's Havok body, for the re-file's log (below)

    void refileCell(uintptr_t reference) {
      if (!vrNvseOnMainLoopNow())
        return;

      if (g_refileOk < 0) {
        g_refileOk = VrGameMemory::matches(MoveRefToNewSpace, MoveRefPrologue, sizeof(MoveRefPrologue))
                  && VrGameMemory::matches(CellIsPointIn, PointInPrologue, sizeof(PointInPrologue)) ? 1 : 0;
        Logger::info(g_refileOk ? "VR: Own car: MoveRefToNewSpace / IsPointInCell found: our car's reference follows it from cell to cell"
                                : "VR: Own car: MoveRefToNewSpace / IsPointInCell NOT where they were found: the car stays in its first cell");
      }

      uintptr_t self = player();
      uintptr_t cell = rd<uintptr_t>(reference, RefCell);

      if (g_refileOk != 1 || !self || !cell || (rd<uint8_t>(cell, 0x24) & 1))
        return;

      VrVector3 at = rd<VrVector3>(reference, VrGame::RefLocation);

      if (vrLength(at - rd<VrVector3>(self, VrGame::RefLocation)) > 150.0f * U
       || reinterpret_cast<IsPointInCellFn>(CellIsPointIn)(cell, nullptr, &at))
        return;

      uintptr_t world = rd<uintptr_t>(cell, 0xC0);

      if (!world)
        return;

      uint32_t was = rd<uint32_t>(cell, VrGame::FormId);
      char note[160];
      std::snprintf(note, sizeof(note), "MoveRefToNewSpace our car %08X from cell %08X at %.1f %.1f %.1f", rd<uint32_t>(reference, VrGame::FormId), was, at.x, at.y, at.z);
      // 06/12 (crash 0x00D5FDC8, Havok's free list broken EARLIER, this call the step asked about, fnv-re\crash-0612-95fdc8.md): which reference
      // (the car, its riding box or a placed effect: the base's id and type), its 3D and the root's Havok body and world before and after,
      // and Havok's free lists checked on both sides (vr_crash_log.cpp)
      uintptr_t base = rd<uintptr_t>(reference, VrGame::RefBaseForm);
      uintptr_t root0 = ref3D(reference), body0 = carBody(root0), hk0 = body0 ? rd<uintptr_t>(body0, VrGame::RefObjectHavok) : 0;
      uintptr_t world0 = hk0 ? rd<uintptr_t>(hk0, VrGame::HavokObjectWorld) : 0;
      vrHavokHeapWatch("before our MoveRefToNewSpace", note);
      vrCrashPhysicsBegin(note);
      reinterpret_cast<MoveRefToNewSpaceFn>(MoveRefToNewSpace)(reference, 0, world);
      vrCrashPhysicsEnd();
      vrHavokHeapWatch("after our MoveRefToNewSpace", note);
      uintptr_t now = rd<uintptr_t>(reference, RefCell);
      uintptr_t root1 = ref3D(reference), body1 = carBody(root1), hk1 = body1 ? rd<uintptr_t>(body1, VrGame::RefObjectHavok) : 0;
      uintptr_t world1 = hk1 ? rd<uintptr_t>(hk1, VrGame::HavokObjectWorld) : 0;

      if (g_refiles++ < 200)
        Logger::info(str::format("VR: Own car: our car's reference re-filed from cell 0x", std::hex, was, " to 0x", rd<uint32_t>(now, VrGame::FormId),
          " (its position left the old one; MoveRefToNewSpace as an actor crossing cells), the player's 0x", rd<uint32_t>(rd<uintptr_t>(self, RefCell), VrGame::FormId),
          std::dec, "; 3D ", ref3D(reference) ? "kept" : "GONE", " (#", g_refiles, "); the reference ", std::hex, rd<uint32_t>(reference, VrGame::FormId),
          " base ", base ? rd<uint32_t>(base, VrGame::FormId) : 0u, " type ", base ? uint32_t(rd<uint8_t>(base, VrGame::FormType)) : 0u,
          ", the old cell's flags 0x", uint32_t(rd<uint8_t>(cell, 0x24)), "; its 3D 0x", root0, " -> 0x", root1, ", the root's Havok body 0x", hk0, " (world 0x", world0,
          ") -> 0x", hk1, " (world 0x", world1, ")", std::dec));
    }

    bool moveOnMainLoop(uintptr_t reference, const VrVector3& at, bool turn, float yaw, bool calm, const char* why) {
      if (!reference || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z) || !vrClimbEnsureLoop())
        return false;

      uint32_t form = rd<uint32_t>(reference, VrGame::FormId), gen = g_clearGen;
      g_movesAsked++;
      vrNvseRunOnMainLoop([reference, form, at, turn, yaw, calm, why, gen] {
        if (gen != g_clearGen || !refLive(reference, form)) {
          g_movesSkipped++;
          return;
        }

        bool ok = setPosNow(reference, at);

        if (ok && turn)
          setYawNow(reference, yaw);

        if (ok && calm)
          calmFall(reference, at.z);

        // our car's reference into the cell under it (never the player: the game files him itself)
        if (ok && reference != player())
          refileCell(reference);

        (ok ? g_movesDone : g_movesSkipped)++;
        (void) why;
      }, why);
      return true;
    }

    // the seated player onto the car's floor under his seat: the newest spot of the frame, one job a frame at most
    bool      g_playerMoveQueued = false;
    VrVector3 g_playerMoveAt = { };
    uint32_t  g_playerMoveCar = 0;

    void playerToSeatFloor(const VrVector3& feet, uint32_t car) {
      g_playerMoveAt = feet;
      g_playerMoveCar = car;

      if (g_playerMoveQueued || !vrClimbEnsureLoop())
        return;

      g_playerMoveQueued = true;
      g_movesAsked++;
      uint32_t gen = g_clearGen;
      vrNvseRunOnMainLoop([gen] {
        g_playerMoveQueued = false;
        uintptr_t self = player();

        if (gen != g_clearGen || !self || seatCarNow() != g_playerMoveCar) {
          g_movesSkipped++;
          return;
        }

        VrVector3 now = rd<VrVector3>(self, VrGame::RefLocation);
        // as the approved climbing (vr_climb.cpp vrClimbAvailable: "the player is moved from the game's main loop (JIP LN's SetPosEx)"):
        // JIP's SetPosEx there; the console's SetPos (also on the main loop) only if it did not compile
        static void* setPosEx = nullptr;
        static bool  tried = false;

        if (!tried) {
          tried = true;
          setPosEx = vrNvseCompile("float x\nfloat y\nfloat z\nBegin Function { x, y, z }\nplayer.SetPosEx x y z\nEnd\n");
          Logger::info(setPosEx ? "VR: Own car: the seated player is kept on the car's floor from the game's main loop by JIP's SetPosEx (as the climbing)"
                                : "VR: Own car: JIP's SetPosEx did not compile: the seated player is kept by the console's SetPos, on the game's main loop");
        }

        bool ok = vrLength(now - g_playerMoveAt) <= 0.5f;

        if (!ok && setPosEx && nativeReady() && clockNow() - g_loadedAt > 3.0 && rd<uintptr_t>(self, RefCell)) {
          char note[160];
          std::snprintf(note, sizeof(note), "SetPosEx the player (main loop %d, thread %lu) to %.1f %.1f %.1f", vrNvseOnMainLoopNow() ? 1 : 0,
            static_cast<unsigned long>(GetCurrentThreadId()), g_playerMoveAt.x, g_playerMoveAt.y, g_playerMoveAt.z);
          vrCrashPhysicsBegin(note);
          ok = vrNvseRunNumbers(setPosEx, g_playerMoveAt.x, g_playerMoveAt.y, g_playerMoveAt.z);
          vrCrashPhysicsEnd();
        } else if (!ok) {
          ok = setPosNow(self, g_playerMoveAt);
        }

        if (ok)
          calmFall(self, g_playerMoveAt.z);

        (ok ? g_movesDone : g_movesSkipped)++;
      }, "the seated player kept on our car's floor");
    }

    // ---- the game's Havok ray (as vr_weapon_hand.cpp's titanRayCast: bhkPickData built by 0x004A3C20, its ends by 0x004A3DA0 /
    // 0x004A3EB0, the filter 0x004A3F70 (layer 0x23, the camera's pick), cast by the player's cell's bhkWorld 0x004543C0 through its
    // vtable +0xC8; the fraction at +0x40, the collidable at +0x80 (its layer at +0x1C & 0x7F); here also the hit's normal at +0x30
    // (hkpShapeRayCastOutput::m_normal, checked: used only when its length is 1) ----
    using PickInitFn   = void  (__fastcall*)(void* pick, void* unused);
    using PickPointFn  = void  (__fastcall*)(void* pick, void* unused, const VrVector3* point);
    using PickFilterFn = void  (__fastcall*)(void* pick, void* unused, uint32_t filter);
    using CellWorldFn  = void* (__fastcall*)(void* cell, void* unused);
    using WorldPickFn  = bool  (__fastcall*)(void* world, void* unused, void* pick);
    constexpr uintptr_t PickInit      = 0x004A3C20;
    constexpr uintptr_t PickFrom      = 0x004A3DA0;
    constexpr uintptr_t PickTo        = 0x004A3EB0;
    constexpr uintptr_t PickFilter    = 0x004A3F70;
    constexpr uintptr_t CellWorld     = 0x004543C0;
    constexpr uintptr_t WorldPickSlot = 0xC8;
    constexpr uint8_t PickInitPrologue[]   = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x4D, 0xFC };
    constexpr uint8_t PickPointPrologue[]  = { 0x53, 0x8B, 0xDC, 0x51, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04 };
    constexpr uint8_t PickFilterPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8D, 0x4D, 0x08 };
    constexpr uint8_t CellWorldPrologue[]  = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xFC };
    constexpr uint32_t RayLayer = 0x23;
    int      g_rayOk = -1;
    uint32_t g_raysThisFrame = 0, g_raysTotal = 0;
    uint32_t g_normalGood = 0, g_normalBad = 0;
    uint32_t g_unknownLayerLogs = 0;
    int      g_rayAttempt = 0;
    uint32_t g_phantomPasses = 0;

    struct Hit {
      bool      hit = false;
      float     fraction = 1.0f;
      VrVector3 point = { };     // units
      uint32_t  layer = 0;
      bool      normalOk = false;
      VrVector3 normal = { };
      uintptr_t collidable = 0;   // 30/11 later: the hkpCollidable met
    };

    bool rawRay(const VrVector3& from, const VrVector3& to, Hit& out) {
      out = Hit();

      if (g_rayOk < 0) {
        g_rayOk = VrGameMemory::matches(PickInit, PickInitPrologue, sizeof(PickInitPrologue))
               && VrGameMemory::matches(PickFrom, PickPointPrologue, sizeof(PickPointPrologue))
               && VrGameMemory::matches(PickTo, PickPointPrologue, sizeof(PickPointPrologue))
               && VrGameMemory::matches(PickFilter, PickFilterPrologue, sizeof(PickFilterPrologue))
               && VrGameMemory::matches(CellWorld, CellWorldPrologue, sizeof(CellWorldPrologue)) ? 1 : 0;
        Logger::info(g_rayOk ? "VR: Own car: the game's Havok ray found (the wheels' ground and the walls)"
                             : "VR: Own car: the game's Havok ray NOT where it was found: the cars fall through (no ground)");
      }

      uintptr_t self = player();

      if (g_rayOk != 1 || !self)
        return false;

      // 30/11 later (a stack overflow in Havok's world operation queue while driving): the ends finite and bounded (inside +-1e6 units,
      // at most 150 m long; ours are a few metres), else no ray at all
      auto sane = [] (const VrVector3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < 1.0e6f && std::fabs(v.y) < 1.0e6f && std::fabs(v.z) < 1.0e6f;
      };

      if (!sane(from) || !sane(to) || vrLength(to - from) > 150.0f * U) {
        static uint32_t refused = 0;

        if (refused++ < 10)
          Logger::warn(str::format("VR: Own car: a ray REFUSED (not finite / out of bounds / over 150 m): ", from.x, " ", from.y, " ", from.z, " -> ",
            to.x, " ", to.y, " ", to.z));
        return false;
      }

      void* cell = rd<void*>(self, RefCell);
      void* world = cell ? reinterpret_cast<CellWorldFn>(CellWorld)(cell, nullptr) : nullptr;

      if (!world)
        return false;

      // the crash log's note: this ray in flight (cheap: one slot)
      char note[200];
      std::snprintf(note, sizeof(note), "ray #%lu (filter 0x%X, attempt %d of the loop) %.1f %.1f %.1f -> %.1f %.1f %.1f, world %p",
        static_cast<unsigned long>(g_raysTotal + 1), RayLayer, g_rayAttempt, from.x, from.y, from.z, to.x, to.y, to.z, world);
      vrCrashPhysicsBegin(note);
      alignas(16) uint8_t pick[0x100] = { };
      reinterpret_cast<PickInitFn>(PickInit)(pick, nullptr);
      reinterpret_cast<PickPointFn>(PickFrom)(pick, nullptr, &from);
      reinterpret_cast<PickPointFn>(PickTo)(pick, nullptr, &to);
      reinterpret_cast<PickFilterFn>(PickFilter)(pick, nullptr, RayLayer);
      auto vtable = rd<uintptr_t>(reinterpret_cast<uintptr_t>(world), 0);
      reinterpret_cast<WorldPickFn>(rd<uintptr_t>(vtable, WorldPickSlot))(world, nullptr, pick);
      vrCrashPhysicsEnd();
      g_raysThisFrame++;
      g_raysTotal++;

      uintptr_t collidable = 0;
      std::memcpy(&collidable, pick + 0x80, sizeof(collidable));

      if (!collidable)
        return true;

      float fraction = 1.0f;
      std::memcpy(&fraction, pick + 0x40, sizeof(fraction));
      out.hit = true;
      out.collidable = collidable;
      out.fraction = std::clamp(fraction, 0.0f, 1.0f);
      out.point = from + (to - from) * out.fraction;
      out.layer = VrGameMemory::readable(collidable + 0x1C, 4) ? (rd<uint32_t>(collidable, 0x1C) & 0x7F) : 0;
      float n[3];
      std::memcpy(n, pick + 0x30, sizeof(n));
      float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      out.normalOk = std::isfinite(l) && l > 0.97f && l < 1.03f;
      out.normal = out.normalOk ? v3(n[0] / l, n[1] / l, n[2] / l) : v3(0.0f, 0.0f, 0.0f);
      (out.normalOk ? g_normalGood : g_normalBad)++;
      return true;
    }

    // statics, animated statics, glass, trees, props, terrain, traps, ground, invisible walls: solid; anything else (clutter, weapons,
    // projectiles, bipeds, debris, shell casings, small transparent, dead bipeds, character controllers, water, triggers...) passed through
    bool solidLayer(uint32_t layer) {
      return layer == 1 || layer == 2 || layer == 3 || layer == 9 || layer == 10 || layer == 13 || layer == 14 || layer == 17 || layer == 27;
    }

    bool ownCarCollidable(uintptr_t collidable);
    int hitKindOf(uintptr_t collidable);
    bool otherParkedBox(uintptr_t collidable);
    uint32_t g_wallPassCar = 0;   // 05/12 D: the car whose wall rays these are (0: not a wall pass)

    bool ray(const VrVector3& from, const VrVector3& to, Hit& out) {
      const float total = vrLength(to - from);
      out = Hit();

      if (total < 1e-3f)
        return false;

      const VrVector3 dir = (to - from) * (1.0f / total);
      VrVector3 start = from;

      for (int i = 0; i < 6; i++) {
        Hit h;
        g_rayAttempt = i;

        if (!rawRay(start, to, h) || !h.hit)
          return false;

        // 30/11 later: our own cars' boxes (their collision, ANIM_STATIC) are never ground or wall to our own rays
        bool ownBox = ownCarCollidable(h.collidable);

        // 05/12 D: in a car's wall pass another car's box (one parked, its collision on) is a wall
        if (ownBox && g_wallPassCar && otherParkedBox(h.collidable))
          ownBox = false;

        if (solidLayer(h.layer) && !ownBox) {
          out = h;
          out.fraction = std::clamp(vrLength(h.point - from) / total, 0.0f, 1.0f);
          return true;
        }

        // 30/11 later: the phantoms' layers (trigger 12, cloud trap 16, acoustic space 21, actor zone 22, projectile zone 23, gas trap 24)
        // counted apart (the driving line says how many); the cast itself only reads the world (bhkWorld::PickObject 0x00C696D0 ->
        // hkpWorld::castRay 0x00C91F70: no world operation queued, no phantom moved)
        bool phantom = h.layer == 12 || h.layer == 16 || h.layer == 21 || h.layer == 22 || h.layer == 23 || h.layer == 24;

        if (phantom)
          g_phantomPasses++;

        if (h.layer != 4 && h.layer != 5 && h.layer != 6 && h.layer != 8 && h.layer != 19 && h.layer != 20 && h.layer != 25 && h.layer != 26
         && h.layer != 28 && h.layer != 29 && h.layer != 30 && g_unknownLayerLogs < 12) {
          g_unknownLayerLogs++;
          Logger::info(str::format("VR: Own car: a ray passed through layer ", h.layer, phantom ? " (a phantom: not solid)" : " (not taken as solid)",
            " at attempt ", i, ", ", vrLength(h.point - from) / U, " m along"));
        }

        start = h.point + dir * (0.03f * U);

        if (vrLength(start - from) >= total)
          return false;
      }

      return false;
    }

    // ---- the models (rows; the values in metres of the model as exported, before its scale) ----
    struct SeatRow {
      const char* node;         // its node in the NIF (the cushion's hip point), or nullptr
      bool        mirror;       // the node's place mirrored across the car (a passenger beside the driver)
      float       x, y, z;      // used when the node is not there
      float       forward, up;  // the pelvis from that point (world metres, as d3d9.vrCarModelSeatForward / SeatUp)
      bool        driver;
      float       facing;       // degrees from the car's forward (0: forward)
      // 30/11 later: this seat's own floor (m, the model's) and seated legs (degrees); negative = the car row's
      float       floorM = -1.0f, thighDeg = -1.0f, shinDeg = -1.0f, reclineDeg = -1.0f;
      // 05/12 (the personal tanks): a seat on the turret (it turns with it: vr_own_tank's yaw)
      bool        turret = false;
      // 05/12 C: the hatch's rim under this seat (m, the turret's roof measured on the mesh): the eyes go 0.30 / 0.60 m over it, the
      // pelvis 0.70 under the eyes (inside the turret), the feet 0.45 under the pelvis
      float       hatchZ = 0.0f;
    };

    struct KindRow {
      const char* name;
      const char* menuName;
      const char* prefix;
      const char* formLow;      // the ACTIVATOR in our plugin
      float       scale;
      float       halfWidth, front, rear, height;
      float       radius[2];    // front, rear
      float       wheelX[2], wheelY[2];   // front, rear (when the nodes are not there)
      float       accel, topSpeed, reverseTop, brake;
      float       floorM, thighDeg, shinDeg, reclineDeg;
      SeatRow     seats[6];
      uint32_t    seatCount;
      const char* soundIdle;
      const char* soundRun;
      // 05/12 (the personal tanks; their models and plugin only on the user's PC): their own plugin (nullptr = ours), tracked (skid
      // steering, turning on the spot, no tyres, no airlift, not grown by d3d9.vrOwnCarSize), the neutral turn's rate (rad/s), their own
      // HP (0 = d3d9.vrOwnCarMaxHP), the share of a projectile's damage they take, the run-over's damage x, vr_own_tank's model (0 none)
      const char* plugin = nullptr;
      bool        tracked = false;
      float       turnRate = 0.0f;
      float       maxHp = 0.0f;
      float       hitShare = 1.0f;
      float       ramShare = 1.0f;
      uint32_t    tank = 0;
    };

    // 1 the Barbie car (barbie_exportar.py; two seats on the front bench: the driver's node and its mirror), 2 the buggy (buggy_exportar.py;
    // the driver's seat in the middle). 30/11 later (user: "sentar no banco de tras do bug corretamente igual sentar nas cadeiras"): the
    // buggy's second bucket seat, measured on its mesh (fnv-re\veiculos-proprio-notas.md, scratch buggy_seat_points.py: vertical rays down
    // x = 0 over trabalho-buggy\arrays.npz with buggy_exportar.py's own rule, which gives the driver's node back to 7 mm): the same shell
    // turned round and raised, behind the driver over the engine: lowest 0.925 m at y -0.875, its back rising toward the FRONT from y
    // -0.70 (0.95 -> 1.21 m over 0.15 m: 30 degrees, the driver's 28), its lip toward the rear at y -1.10 (1.04 m), the hip point
    // 0 -0.830 0.954 m, the feet on the perforated plates behind it (z 0.94 m, y -1.18 .. -1.50): it FACES BACKWARD. A new car = a row here (its NIF exported with <prefix>DriverSeat / Steering / WheelRim / WheelFL..RR, its
    // ACTIVATOR added by fnvvr-aviao\scripts\veiculos_esp.py); a rear seat = one more SeatRow
    constexpr const char* TankPlugin = "FNVVR - Tanques Pessoal.esp";
    KindRow g_kinds[5] = {
      { "none", "", "", "", 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, { 0.3f, 0.3f }, { 0.8f, 0.8f }, { 1.3f, -1.3f }, 5.0f, 28.0f, 7.0f, 9.0f,
        0.2f, 10.0f, 50.0f, 12.0f, { }, 0, nullptr, nullptr },
      { "Barbie car", "Carro da Barbie (FNVVR)", "Barbie", "800", 1.25f, 0.924f, 2.106f, 2.106f, 1.243f, { 0.336f, 0.336f }, { 0.764f, 0.764f },
        { 1.469f, -1.122f }, 5.0f, 30.0f, 7.0f, 9.0f, 0.205f, 10.0f, 50.0f, 12.0f,
        { { "BarbieDriverSeat", false, -0.384f, -0.145f, 0.498f, -0.10f, 0.10f, true, 0.0f },
          { "BarbieDriverSeat", true, 0.384f, -0.145f, 0.498f, -0.10f, 0.10f, false, 0.0f } }, 2,
        "OBJGenerator02LP", "CodexP51Run" },
      { "buggy", "Buggy (FNVVR)", "Buggy", "801", 1.15f, 1.077f, 1.996f, 1.996f, 1.432f, { 0.386f, 0.408f }, { 0.944f, 0.952f },
        { 1.246f, -1.018f }, 6.5f, 32.0f, 8.0f, 10.0f, 0.27f, 15.0f, 45.0f, 28.0f,
        { { "BuggyDriverSeat", false, 0.0f, -0.071f, 0.384f, -0.056f, 0.09f, true, 0.0f },
          // the pelvis 5.6 cm toward its back (+y, as the driver's -y) and 9 cm up; the thighs over the lip (~5 up), the shins out to
          // the plates ~10 cm under the cushion (70 from straight down), the back 30
          { nullptr, false, 0.0f, -0.830f, 0.954f, 0.056f, 0.09f, false, 180.0f, 0.94f, 5.0f, 70.0f, 30.0f } }, 2,
        "WPNChainSawIdleLP", "WPNChainSawLPM" },
      // 05/12 (user: "the TWO TANKS ... with the same logic as theirs"; personal use only): 3 the cannon tank, 4 the anti-air tank
      // (forefront-ref\scripts\tanque_escrever.py: the origin on the ground, <prefix>WheelFL..RR = the 4 suspension points, the seats
      // under the eyes by 0.70 m; the box = the collision STAT's, tanques_esp.py). The driver drives and lays the main gun; the cannon
      // tank's seat 1 is the roof machine gun's, on the turret. Speeds 11 / 10 m/s, HP 3500 / 3250 (their settings' numbers)
      { "cannon tank", "Tanque (pessoal)", "TanqueCanhao", "800", 1.0f, 2.01f, 3.71f, 4.18f, 2.51f, { 0.398f, 0.398f }, { 1.832f, 1.832f },
        { 2.699f, -3.366f }, 4.0f, 11.0f, 5.0f, 6.0f, 2.30f, 10.0f, 50.0f, 10.0f,
        { { "TanqueCanhaoDriverSeat", false, 0.0f, 0.0f, 2.776f, 0.0f, 0.0f, true, 0.0f, -1.0f, -1.0f, -1.0f, -1.0f, false, 2.52f },
          { "TanqueCanhaoGunnerSeat", false, -0.766f, -0.619f, 2.766f, 0.0f, 0.0f, false, 0.0f, -1.0f, -1.0f, -1.0f, -1.0f, true, 2.69f } }, 2,
        "OBJGenerator02LP", "OBJGenerator02LP", TankPlugin, true, 0.52f, 3500.0f, 0.15f, 3.0f, 1 },
      { "anti-air tank", "Tanque antiaereo (pessoal)", "TanqueAA", "801", 1.0f, 1.64f, 3.34f, 4.09f, 3.07f, { 0.432f, 0.432f }, { 1.832f, 1.832f },
        { 2.699f, -3.366f }, 4.0f, 10.0f, 5.0f, 6.0f, 2.30f, 10.0f, 50.0f, 10.0f,
        { { "TanqueAADriverSeat", false, 0.0f, 0.0f, 2.736f, 0.0f, 0.0f, true, 0.0f, -1.0f, -1.0f, -1.0f, -1.0f, false, 3.06f } }, 1,
        "OBJGenerator02LP", "OBJGenerator02LP", TankPlugin, true, 0.52f, 3250.0f, 0.15f, 3.0f, 2 },
    };
    constexpr uint32_t KindCount = 5;

    const char* pluginOf(uint32_t k) {
      return k < KindCount && g_kinds[k].plugin ? g_kinds[k].plugin : Plugin;
    }
    constexpr uint32_t ChainLinks = 18;   // 01/12 later: the delivery chain's links (the Halo Warthog mod's VDLink00..17)

    // ---- a car ----
    struct Car {
      uintptr_t ref = 0;
      uint32_t  form = 0;
      uintptr_t root = 0;
      uintptr_t wheel[4] = { 0, 0, 0, 0 }, steering = 0, rim = 0;
      float     steerRest[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
      VrVector3 wheelLocal[4] = { };       // metres in the car's frame, scaled (x right, y forward, z up)
      VrVector3 steerLocal = { }, rimLocal = { };
      VrVector3 seatLocal[6] = { };        // the pelvis's point, metres, scaled
      bool      nodesRead = false;
      // the physics (metres, seconds; the origin on the ground under the middle)
      bool      have = false;
      VrVector3 p = { }, v = { };
      float     yaw = 0.0f, yawRate = 0.0f;
      float     pitch = 0.0f, roll = 0.0f;           // drawn (smoothed)
      float     ground[4] = { 0, 0, 0, 0 };
      bool      groundHit[4] = { false, false, false, false };
      bool      contact[4] = { false, false, false, false };
      VrVector3 rayAt = { };                          // where the rays were cast from (the ground moved with the plane after)
      float     gradX = 0.0f, gradY = 0.0f;
      // 02/12 (user: the buggy loses power and stops on the steep broken road; logs-0112 0a77 10560-10800): the chassis' own tilt in the
      // physics, a world gradient (rise per metre east / north) its plane follows; the wheels' rest heights and their rays ride on it
      float     bodyGX = 0.0f, bodyGY = 0.0f;
      // 02/12: the logs of it: each wheel's ray (its reach under the wheel's rest, its ground under it or none), the fit (3 or 4 wheels,
      // the wheel left out of a twisted fit), the drive (its pull along the slope, the grip's most, the climb along the heading), the walls
      float     rayDown[4] = { 0, 0, 0, 0 }, rayGap[4] = { 0, 0, 0, 0 };
      int       fitWheels = 0, fitDropped = -1;
      float     fitTwist = 0.0f;
      float     driveAlong = 0.0f, driveMost = 0.0f, climb = 0.0f;
      bool      driveOn = false, driveGripCut = false;
      uint32_t  wallRamps = 0, wallWalls = 0;
      float     wallRampUp = 9.0f;
      uint32_t  wallRampLayer = 0;
      bool      lastWallWall = false;
      double    gripCutSaidAt = -100.0;
      bool      gripCutWas = false;
      float     steer = 0.0f, throttle = 0.0f, brake = 0.0f;
      bool      handbrake = false;
      float     settle = 0.0f;
      bool      asleep = true;
      float     airTime = 0.0f, airTop = 0.0f;
      float     spin[2] = { 0.0f, 0.0f };
      float     syncIn = 0.0f;
      bool      synced = true;
      bool      dirty = true;
      float     wheelAngle = 0.0f;                    // the steering wheel drawn (degrees, + anticlockwise)
      int32_t   soundIdle = -1, soundRun = -1;
      float     soundCheckIn = 0.0f;
      uint32_t  soundRestarts = 0;
      // place after a call
      float     placeLeft = 0.0f;
      VrVector3 placeAt = { };
      float     placeYaw = 0.0f;
      uint32_t  placeFixes = 0;
      float     placeWait = 0.0f;
      // 30/11 later: the stuck watch (throttle, no motion) and its recoveries; the last wall met
      float     stuckFor = 0.0f, stuckCool = 0.0f;
      uint32_t  recoveries = 0, recoveriesNear = 0;
      double    lastRecoveryAt = -100.0;
      uint32_t  lastWallLayer = 0;
      float     lastWallNormalZ = 9.0f;
      // 30/11 later: when vrOwnCarFrame last saw this root as the reference's own 3D (the activation pick hook trusts only that)
      double    rootSeenAt = -100.0;
      // 30/11 later: the Havok box (hkpRigidBody), its collision state, the check done
      uintptr_t hkBody = 0;
      bool      collisionOn = true, boxDiagDone = false;
      bool      boxAfterDelivery = false;   // 02/12: the box put on the car once a delivery has set it down
      uint32_t  decalNodesSaid = 0;
      float     decalCheckIn = 0.0f;
      // 01/12: the separate collision reference (a STAT of ours), its Havok body, a retry when its 3D was not there yet
      uintptr_t colRef = 0, colHk = 0;
      uint32_t  colForm = 0;
      float     colRetryIn = 0.0f;
      uint32_t  colRetries = 0;   // 02/12: the retries in a row since its box last had a body
      bool      colWaitPlayer = false;  // 05/12 E: its box kept off while the player stands in its shape
      int       turnBlock = 0;          // 05/12 D: a tank's turn on the spot stopped by a wall (+1 right, -1 left), how many times
      uint32_t  turnBlocks = 0;
      double    colMovedAt = -100.0;   // 05/12 D: the riding box last moved (setPositionAndRotation), how many times
      uint32_t  colMoves = 0;
      uintptr_t colHkSaid = 0;          // 05/12 D: the body last listed in 'FNVVR's Havok bodies'
      // 01/12: its life (JIP aux on the reference), the riding box
      bool      stateKnown = false, stateDirty = false, destroyed = false, boxRides = false;
      float     damage = 0.0f, fuelUsed = 0.0f, stateWriteIn = 0.0f, fuelSaidIn = 0.0f, colCheckIn = 0.0f;
      uint32_t  hitLogs = 0, colChecks = 0;
      bool      outOfFuelSaid = false;
      // 01/12 stage 2: the delivery by air (1 asked, 2 flying), its helicopter on the car's root
      int       delivery = 0;
      float     deliveryT = 0.0f;
      VrVector3 deliverySpot = { };
      bool      deliveryReleased = false;
      void*     heliParts[3] = { };        // 01/12 later: the airframe (or the Original's hull), the cockpit, the chain
      VrVector3 heliOrigin[3] = { };
      float     heliSize[3] = { };
      VrVector3 heliHook = { };            // units from the eyes, the aircraft's axes
      uintptr_t heliRotors[2] = { };
      uintptr_t chainLinks[ChainLinks] = { };
      uintptr_t chainMagnet = 0;
      float     rotorAngle = 0.0f;
      uintptr_t heliParent = 0;
      int32_t   heliSound = -1;
      float     diagIn = 0.0f;
      // logs
      float     logIn = 0.0f;
      float     costMs = 0.0f, costMost = 0.0f;
      uint32_t  costFrames = 0, wallHits = 0, rams = 0;
      float     speedMost = 0.0f;
      uint32_t  cellWas = 0;
      double    lostAt = -100.0;
      // 04/12 (impact sounds / haptics): each wheel's ground (its Havok collidable and layer, for the surface), its gap last frame (a kerb,
      // a hole), the ground's roughness felt (m/s of the wheels' steps, smoothed), the splash watch
      uintptr_t groundCol[4] = { 0, 0, 0, 0 };
      uint32_t  groundLayer[4] = { 0, 0, 0, 0 };
      float     gapWas[4] = { 0, 0, 0, 0 };
      bool      gapKnown[4] = { false, false, false, false };
      float     rough = 0.0f;
      bool      wet = false;
      float     wadeIn = 0.0f;
      // 04/12 later (tyres): each tyre's hits taken, burst or not, how far its corner sits lower on the rim (m), its rim's scrape timer
      uint32_t  tyreHits[4] = { 0, 0, 0, 0 };
      bool      flat[4] = { false, false, false, false };
      float     flatDrop[4] = { 0, 0, 0, 0 };
      float     rimIn[4] = { 0, 0, 0, 0 };
      uint32_t  rimCount = 0;
      // 04/12 later b (user: the flat tyre not seen; fire; tyre marks): each wheel node's own scale (a burst one drawn smaller: the rim),
      // the drawn hub's height logged after a burst; the fire's stage and countdown; the wreck's flight; the effects (see fxFrame); the
      // tyre marks laid (marksFrame)
      float     wheelScale[4] = { 1, 1, 1, 1 };
      float     hubLogIn[4] = { 0, 0, 0, 0 };
      float     hubZBefore[4] = { 0, 0, 0, 0 };
      int       fireStage = 0;
      float     fireLeft = 0.0f, fireTick = 0.0f;
      int32_t   fireSound = -1;
      float     wreckLeft = 0.0f;
      bool      wreckPending = false;
      float     wreckHeading = 0.0f;
      float     skidSmokeHold = 0.0f, dustHold = 0.0f;
      float     markTravel[4] = { 0, 0, 0, 0 };
    };

    Car g_cars[KindCount];

    // ---- the seat ----
    uint32_t  g_seatCar = 0;     // the kind, 0 none
    int       g_seatIndex = -1;
    double    g_seatAt = -100.0, g_seatLeftAt = -100.0;
    bool      g_third = false;
    VrVector3 g_fit[KindCount][6] = { };
    float     g_fitTime = 0.0f;
    bool      g_fitSaid = false;
    VrOwnCarInput g_in;
    bool      g_aWas = true, g_sneakWas = true, g_aOurs = false;
    bool      g_hornHeld = false;
    // 30/11 later: the player's weapon out (player.IsWeaponOut, read on the main loop 4 times a second while seated)
    bool      g_weaponOut = false, g_armedSaid = false, g_weaponAsked = false;
    float     g_weaponIn = 0.0f;
    void*     g_weaponScript = nullptr;
    // 30/11 later: d3d9.vrOwnCarSize (x the rows' scales; user: both cars too small)
    float     g_size = 1.15f;
    int32_t   g_hornId = -1;
    double    g_hornAt = -100.0;
    uint32_t  g_wantBoardCar = 0;
    int       g_wantBoardSeat = -1;
    bool      g_wantExit = false;
    // the wheel held
    bool      g_wheelHeld[2] = { false, false };
    int       g_wheelCount = 0;
    float     g_wheelLast = 0.0f, g_wheelTurn = 0.0f, g_wheelSaid = 0.0f;
    bool      g_pinOn[2] = { false, false };
    VrVector3 g_pinAt[2] = { };
    float     g_findIn = 0.0f;
    bool      g_spinning = false;

    uint32_t seatCarNow() {
      return g_seatCar;
    }

    bool seatIsDriver() {
      return g_seatCar && g_seatIndex >= 0 && uint32_t(g_seatIndex) < g_kinds[g_seatCar].seatCount && g_kinds[g_seatCar].seats[g_seatIndex].driver;
    }

    // ---- the car's frame ----
    struct Frame {
      VrVector3 o;       // units
      VrVector3 f, r, u; // forward (pitched), right (rolled), up
      VrVector3 fl, rl;  // level forward / right
    };

    Frame frameOf(const Car& c) {
      Frame fr;
      float sy = std::sin(c.yaw), cy = std::cos(c.yaw), cp = std::cos(c.pitch), sp = std::sin(c.pitch);
      fr.fl = v3(sy, cy, 0.0f);
      fr.rl = v3(cy, -sy, 0.0f);
      fr.f  = v3(sy * cp, cy * cp, sp);
      VrVector3 r0 = fr.rl;
      VrVector3 u0 = cross(r0, fr.f);
      fr.r = unit(r0 * std::cos(c.roll) + u0 * std::sin(c.roll), r0);
      fr.u = unit(cross(fr.r, fr.f), v3(0.0f, 0.0f, 1.0f));
      fr.o = c.p * U;
      return fr;
    }

    VrVector3 toWorld(const Frame& fr, const VrVector3& localMetres) {
      return fr.o + (fr.r * localMetres.x + fr.f * localMetres.y + fr.u * localMetres.z) * U;
    }

    // ---- scripts (compiled once each; our plugin's forms by GetFormFromMod) ----
    void*    g_spawn[KindCount] = { };
    void*    g_find[KindCount] = { };
    bool     g_scriptTried[KindCount] = { };
    // 05/12: per plugin (ours, the personal tanks')
    struct PluginSlot { const char* name; void* script = nullptr; bool tried = false; int index = -2; double askedAt = -100.0; };   // -2 not asked, -1 not loaded
    PluginSlot g_plugins[2] = { { Plugin }, { TankPlugin } };
    void*    g_moveToPlayer = nullptr;
    void*    g_ramScript = nullptr;
    bool     g_ramTried = false;

    float sizeOf(uint32_t k) {
      return k < KindCount && g_kinds[k].tank ? 1.0f : g_size;
    }

    void compileKind(uint32_t k) {
      if (g_scriptTried[k] || k == 0 || k >= KindCount)
        return;

      g_scriptTried[k] = true;
      const KindRow& row = g_kinds[k];
      std::string var = str::format("FNVVRCarro", k);
      g_spawn[k] = vrNvseCompile(str::format(
        "ref rWho\nref rB\nref rE\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
        "let rB := GetFormFromMod \"", pluginOf(k), "\" \"", row.formLow, "\"\n"
        "if eval IsFormValid rB == 0\nreturn\nendif\n"
        "let rE := player.AuxVarGetRef \"", var, "\"\n"
        "if eval IsFormValid rE == 0\n"
        "let rE := player.PlaceAtMe rB 1\nrE.SetPersistent 1\nplayer.AuxVarSetRef \"", var, "\" rE\n"
        "elseif fD >= 1000\n"
        "if rE.GetDisabled\nrE.Enable 0\nendif\nrE.MoveTo player\nlet fD := fD - 1000\n"
        "endif\n"
        "rE.SetScale ", row.scale / sizeOf(k), "\n"
        "rE.SetPos X fA\nrE.SetPos Y fB\nrE.SetPos Z fC\nrE.SetAngle X 0\nrE.SetAngle Y 0\nrE.SetAngle Z fD\n"
        "SetFunctionValue rE\nEnd\n").c_str());
      g_find[k] = vrNvseCompile(str::format(
        "ref rWho\nref rE\nBegin Function { rWho }\n"
        "let rE := player.AuxVarGetRef \"", var, "\"\n"
        "if eval IsFormValid rE\nSetFunctionValue rE\nendif\nEnd\n").c_str());
      Logger::info(str::format("VR: Own car: the ", row.name, "'s scripts ", g_spawn[k] && g_find[k] ? "compiled" : "did NOT compile",
        " (its ACTIVATOR ", pluginOf(k), " ", row.formLow, ", kept in the player's aux variable '", var, "')"));
    }

    int pluginIndex(const char* plugin = Plugin) {
      PluginSlot& slot = std::strcmp(plugin, TankPlugin) == 0 ? g_plugins[1] : g_plugins[0];
      double now = clockNow();

      if (slot.index >= 0 || now - slot.askedAt < 5.0)
        return slot.index;

      slot.askedAt = now;

      if (!slot.tried) {
        slot.tried = true;
        slot.script = vrNvseCompile(str::format("ref rWho\nint iM\nBegin Function { rWho }\nlet iM := GetModIndex \"", slot.name,
          "\"\nSetFunctionValue iM\nEnd\n").c_str());
      }

      double value = 255.0;
      uintptr_t self = player();

      if (!slot.script || !self || !vrNvseNumber(slot.script, reinterpret_cast<void*>(self), value))
        return slot.index;

      int was = slot.index;
      slot.index = value >= 0.0 && value < 255.0 ? int(value) : -1;

      if (slot.index != was)
        Logger::info(slot.index >= 0 ? str::format("VR: Own car: ", slot.name, " loaded (index ", slot.index, ")")
                                     : str::format("VR: Own car: ", slot.name, " NOT loaded: its cars cannot be called (MO2: enable its mod)"));

      return slot.index;
    }

    uintptr_t carBody(uintptr_t root);

    // ---- the nodes of a 3D (once per root) ----
    void readNodes(Car& c, uint32_t k) {
      const KindRow& row = g_kinds[k];
      const std::string p = row.prefix;
      const char* tyres[4] = { "WheelFL", "WheelFR", "WheelRL", "WheelRR" };
      uint32_t found = 0;

      for (int i = 0; i < 4; i++) {
        c.wheel[i] = vrFindGameObject(c.root, (p + tyres[i]).c_str(), 12);
        VrVector3 local = c.wheel[i] ? rd<VrVector3>(c.wheel[i], VrGame::ObjectLocalTranslation) * (1.0f / 70.0f)
          : v3((i % 2 ? 1.0f : -1.0f) * row.wheelX[i / 2], row.wheelY[i / 2], row.radius[i / 2]);
        found += c.wheel[i] ? 1 : 0;
        c.wheelLocal[i] = local * row.scale;
        // 04/12 later b: the wheel node's own scale (a burst tyre drawn smaller than it)
        c.wheelScale[i] = c.wheel[i] ? rd<float>(c.wheel[i], VrGame::ObjectLocalScale) : 1.0f;

        if (!(c.wheelScale[i] > 0.05f && c.wheelScale[i] < 20.0f))
          c.wheelScale[i] = 1.0f;
      }

      c.steering = vrFindGameObject(c.root, (p + "Steering").c_str(), 12);
      c.rim = vrFindGameObject(c.root, (p + "WheelRim").c_str(), 12);

      if (c.steering) {
        std::memcpy(c.steerRest, reinterpret_cast<const void*>(c.steering + VrGame::ObjectLocalRotation), sizeof(c.steerRest));
        c.steerLocal = rd<VrVector3>(c.steering, VrGame::ObjectLocalTranslation) * (row.scale / 70.0f);
      }

      if (c.rim)
        c.rimLocal = rd<VrVector3>(c.rim, VrGame::ObjectLocalTranslation) * (row.scale / 70.0f);

      std::string seats;

      for (uint32_t s = 0; s < row.seatCount; s++) {
        const SeatRow& seat = row.seats[s];
        uintptr_t node = seat.node ? vrFindGameObject(c.root, seat.node, 12) : 0;
        VrVector3 at = node ? rd<VrVector3>(node, VrGame::ObjectLocalTranslation) * (1.0f / 70.0f) : v3(seat.x, seat.y, seat.z);

        if (node && seat.mirror)
          at.x = -at.x;

        c.seatLocal[s] = at * row.scale + v3(0.0f, seat.forward, seat.up);
        seats += str::format(s ? "; " : "", seat.driver ? "driver" : "passenger", " ", c.seatLocal[s].x, " ", c.seatLocal[s].y, " ", c.seatLocal[s].z,
          node ? (seat.mirror ? " (its node mirrored)" : " (its node)") : " (the row's numbers)",
          std::fabs(seat.facing) > 1e-3f ? str::format(", facing ", seat.facing, " degrees") : std::string());
      }

      c.nodesRead = true;
      {
        uintptr_t body = carBody(c.root);
        c.hkBody = body ? rd<uintptr_t>(body, VrGame::RefObjectHavok) : 0;
        c.boxDiagDone = false;
        Logger::info(str::format("VR: Own car: the ", row.name, "'s own NIF ", c.hkBody ? "HAS a Havok body (an old NIF with a box: put back veiculos_colisao.py's)" : "has no Havok body (as it should: the collision is its separate reference)",
          c.hkBody ? str::format(": filter 0x", std::hex, rd<uint32_t>(c.hkBody, 0x10 + 0x1C), std::dec, " (layer ", rd<uint32_t>(c.hkBody, 0x10 + 0x1C) & 0x7F, ")") : std::string()));
      }
      uintptr_t parent = rd<uintptr_t>(c.root, VrGame::ObjectParent);
      VrVector3 parentAt = parent ? rd<VrVector3>(parent, VrGame::ObjectWorldTranslation) : v3(0, 0, 0);
      Logger::info(str::format("VR: Own car: the ", row.name, "'s 3D (root 0x", std::hex, c.root, std::dec, "): wheels ", found, " of 4 by node, ", p,
        "Steering ", c.steering ? "found" : "MISSING", ", ", p, "WheelRim ", c.rim ? "found" : "MISSING", "; seats (m, scaled, pelvis): ", seats,
        "; its parent node at ", parentAt.x, " ", parentAt.y, " ", parentAt.z, " (0 = our local is the world); the root's scale as the game made it ",
        rd<float>(c.root, VrGame::ObjectLocalScale), " (world ", rd<float>(c.root, VrGame::ObjectWorldScale), "), ours ", row.scale, " (written with the pose)"));
    }

    void initFromRef(Car& c) {
      VrVector3 at = rd<VrVector3>(c.ref, VrGame::RefLocation);
      c.p = at * (1.0f / U);
      c.v = v3(0, 0, 0);
      c.yaw = rd<float>(c.ref, VrGame::RefHeading);
      c.yawRate = 0.0f;
      c.pitch = c.roll = 0.0f;
      c.bodyGX = c.bodyGY = 0.0f;
      c.have = std::isfinite(c.p.x) && std::isfinite(c.p.y) && std::isfinite(c.p.z) && std::isfinite(c.yaw);
      c.settle = 2.0f;
      c.asleep = false;
      c.airTime = 0.0f;
      c.dirty = true;
      c.synced = true;

      // 04/12: no kerb from the jump to a new place
      for (int i = 0; i < 4; i++)
        c.gapKnown[i] = false;
    }

    // ---- sounds: the row's two loops (an idle, a run whose pitch follows the speed) at the car while the engine runs ----
    struct SoundHandle { int32_t id = -1; uint8_t assume = 0; uint32_t state = 0; };
    static_assert(sizeof(SoundHandle) == 12);
    using SoundSetPositionFn = uint32_t (__fastcall*)(void* handle, void* unused, float x, float y, float z);
    using SoundSetFloatFn    = uint32_t (__fastcall*)(void* handle, void* unused, float value);
    uint32_t g_soundLogs = 0;

    void soundSet(int32_t id, const VrVector3& at, float volume, float pitch) {
      if (id == -1)
        return;

      SoundHandle h;
      h.id = id;
      reinterpret_cast<SoundSetPositionFn>(VrGame::SoundHandleSetPosition)(&h, nullptr, at.x, at.y, at.z);
      reinterpret_cast<SoundSetFloatFn>(VrGame::SoundHandleSetVolume)(&h, nullptr, std::clamp(volume, 0.0f, 1.0f));
      reinterpret_cast<SoundSetFloatFn>(VrGame::SoundHandleSetFrequency)(&h, nullptr, std::clamp(pitch, 0.5f, 2.0f));
    }

    using SoundIsValidFn = bool (__fastcall*)(void* handle, void* unused);
    constexpr uintptr_t SoundHandleIsValid = 0x00AD8CE0;
    constexpr uint8_t   SoundIsValidPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC };
    int   g_soundCheckOk = -1;
    float g_soundDt = 0.0f;

    bool soundHandleCheck() {
      if (g_soundCheckOk < 0) {
        g_soundCheckOk = VrGameMemory::matches(SoundHandleIsValid, SoundIsValidPrologue, sizeof(SoundIsValidPrologue)) ? 1 : 0;
        Logger::info(g_soundCheckOk ? "VR: Own car: BSSoundHandle::IsValid found: the engine's loops are checked twice a second and played again when gone"
                                    : "VR: Own car: BSSoundHandle::IsValid NOT where it was found: the engine's loops are not checked");
      }

      return g_soundCheckOk == 1;
    }

    bool soundValid(int32_t id) {
      SoundHandle h;
      h.id = id;
      return reinterpret_cast<SoundIsValidFn>(SoundHandleIsValid)(&h, nullptr);
    }

    void soundsOff(Car& c) {
      vrStopGameSound(c.soundIdle);
      vrStopGameSound(c.soundRun);
      c.soundIdle = c.soundRun = -1;
    }

    void soundsFrame(Car& c, uint32_t k, bool running) {
      if (!g_soundsOn || !running) {
        if (c.soundIdle != -1 || c.soundRun != -1)
          soundsOff(c);
        return;
      }

      const KindRow& row = g_kinds[k];
      VrVector3 at = c.p * U + v3(0.0f, 0.0f, 0.6f * U);

      // 30/11 later (user: "as vezes o som para"; nothing of ours stops it while driving, and nothing logged it): twice a second the
      // loops' handles asked to the game (BSSoundHandle::IsValid 0x00AD8CE0, the audio manager's own record of the id); one that is
      // no longer valid (the game let it go) is played again, logged
      if ((c.soundIdle != -1 || c.soundRun != -1) && soundHandleCheck()) {
        c.soundCheckIn -= g_soundDt;

        if (c.soundCheckIn <= 0.0f) {
          c.soundCheckIn = 0.5f;
          bool idleOk = c.soundIdle == -1 || soundValid(c.soundIdle), runOk = c.soundRun == -1 || soundValid(c.soundRun);

          if (!idleOk || !runOk) {
            c.soundRestarts++;
            Logger::warn(str::format("VR: Own car: the ", row.name, "'s engine sound was GONE (idle id ", c.soundIdle, idleOk ? " valid" : " NOT valid", ", run id ",
              c.soundRun, runOk ? " valid" : " NOT valid", "; the game let it go): played again (", c.soundRestarts, " time(s)); the car at ",
              vrLength(c.p * U - rd<VrVector3>(player(), VrGame::RefLocation)) / U, " m from the player"));
            soundsOff(c);
          }
        }
      }

      if (c.soundIdle == -1 && c.soundRun == -1) {
        const uint8_t* idle = vrFindGameSound(row.soundIdle);
        const uint8_t* run = vrFindGameSound(row.soundRun);

        if (!run)
          run = idle;

        c.soundIdle = idle ? vrPlayGameSound(idle, VrGame::SoundFlag3D, at, 0.8f, 1.0f) : -1;
        c.soundRun  = run && run != idle ? vrPlayGameSound(run, VrGame::SoundFlag3D, at, 0.0f, 0.8f) : -1;

        if (g_soundLogs++ < 12)
          Logger::info(str::format("VR: Own car: the ", row.name, "'s engine: idle '", row.soundIdle, "' ", idle ? (vrGameSoundLoops(idle) ? "looping" : "NOT looping") : "NOT FOUND",
            " (id ", c.soundIdle, "), run '", row.soundRun, "' ", run ? (vrGameSoundLoops(run) ? "looping" : "NOT looping") : "NOT FOUND", " (id ", c.soundRun,
            "); the run's pitch 0.8 .. 1.7 with the speed"));
      }

      float share = std::clamp(flat(c.v) / std::max(5.0f, g_kinds[k].topSpeed * g_speedScale), 0.0f, 1.0f);
      float rev = std::clamp(share + 0.25f * c.throttle + (c.airTime > 0.2f ? 0.2f * c.throttle : 0.0f), 0.0f, 1.2f);

      if (c.soundRun != -1) {
        soundSet(c.soundIdle, at, 0.85f * (1.0f - std::min(1.0f, rev * 1.6f)) + 0.1f, 1.0f + 0.15f * c.throttle);
        soundSet(c.soundRun, at, 0.25f + 0.75f * std::min(1.0f, rev * 1.4f), 0.8f + 0.9f * std::min(1.0f, rev));
      } else {
        soundSet(c.soundIdle, at, 0.9f, 0.85f + 0.8f * std::min(1.0f, rev));
      }
    }

    // ---- the physics ----
    constexpr float Step       = 1.0f / 120.0f;
    constexpr float Travel     = 0.16f;    // m a wheel hangs below its rest
    constexpr float BumpStop   = 0.30f;    // m the body may sink under the highest wheel's ground
    constexpr float Omega      = 9.0f;     // rad/s the springs (about 1.4 Hz)
    constexpr float Zeta       = 0.55f;
    constexpr float BumperUp   = 0.5f;     // m the wall rays over the ground plane
    constexpr float ClimbMost  = 1.0f;     // m over the body's origin a wheel's ground may be (higher: not ground)
    constexpr float DonutRate  = 1.92f;    // rad/s (110 deg/s)
    // 04/12 later (tyres): a burst tyre's drag (m/s2), its pull (a share of the steering's lock, front / rear), the rim's share of the
    // tyre's radius (the corner drops by the rest)
    constexpr float FlatDrag      = 0.9f;
    constexpr float FlatPullFront = 0.07f;
    constexpr float FlatPullRear  = 0.03f;
    constexpr float RimShare      = 0.68f;

    struct Controls {
      float throttle = 0.0f, brake = 0.0f, steer = 0.0f;
      bool  handbrake = false;
      bool  driven = false;
    };
    Controls g_controls;

    struct Contacts { uint32_t n = 0; bool front = false, rear = false; float highest = -1e9f; };

    // 02/12: the chassis' tilt chases the wheels' ground plane over this (s); the driven wheels' grip along a slope (the steepest climb at
    // full throttle: atan 0.75 = 37 degrees, slower from ~25); the brakes' grip; a fit of 4 twisted more than this (m) rests on 3 wheels
    constexpr float BodyFollow = 0.06f;
    constexpr float DriveGrip  = 0.75f;
    constexpr float BrakeGrip  = 1.05f;
    constexpr float TwistMost  = 0.15f;

    // a plane z = z0 + a x + b y through n points (least squares; exact for 3)
    bool fitPlane(const float* x, const float* y, const float* z, int n, float& a, float& b, float& z0) {
      if (n < 3)
        return false;

      float sx = 0, sy = 0, sz = 0, sxx = 0, syy = 0, sxy = 0, sxz = 0, syz = 0;

      for (int i = 0; i < n; i++) {
        sx += x[i]; sy += y[i]; sz += z[i]; sxx += x[i] * x[i]; syy += y[i] * y[i]; sxy += x[i] * y[i]; sxz += x[i] * z[i]; syz += y[i] * z[i];
      }

      float mx = sx / n, my = sy / n, mz = sz / n;
      float cxx = sxx / n - mx * mx, cyy = syy / n - my * my, cxy = sxy / n - mx * my, cxz = sxz / n - mx * mz, cyz = syz / n - my * mz;
      float det = cxx * cyy - cxy * cxy;

      if (std::fabs(det) < 1e-6f)
        return false;

      a = std::clamp((cxz * cyy - cyz * cxy) / det, -2.0f, 2.0f);   // along the car's right
      b = std::clamp((cyz * cxx - cxz * cxy) / det, -2.0f, 2.0f);   // along its forward
      z0 = mz - a * mx - b * my;
      return true;
    }

    // 02/12 (user: "nao consegue subir subidas muito ingremes, perde a forca e para"; logs-0112 0a77-X2-sessao 10560-10800, PROVED): the
    // physics had no chassis tilt: the wheels' rays and springs hung straight under the LEVEL body (rest = the origin's height, 0.16 m
    // of droop, 0.30 m bump stop), so on a slope s over the 3.0 m wheelbase the axles' grounds differ by 3 s m and only one axle could
    // touch past ~10 %; uphill that was the front, and the drive needs the rear (front on rear off in the STUCK line). Past ~35 % the rear
    // rays (0.9 m under the level origin) missed the road altogether: 'rays hit 2', so no slope fit, 'slope 0 %', no gravity along it
    // and the car coasted to a stop at 0.31 m/s2 (rolling + air: 11.6 -> 9.4 -> 7.1 km/h every 2 s, throttle 1). Now the chassis has a
    // tilt (bodyGX/GY) that chases the wheels' plane; each wheel's rest and ray ride on that plane
    void groundRays(Car& c, float dt) {
      Frame fr = frameOf(c);
      float down = 0.9f + std::max(0.0f, -c.v.z) * 0.12f;

      for (int i = 0; i < 4; i++) {
        VrVector3 off = fr.rl * c.wheelLocal[i].x + fr.fl * c.wheelLocal[i].y;
        VrVector3 w = c.p + off;
        float rest = c.p.z + c.bodyGX * off.x + c.bodyGY * off.y;   // the wheel's rest on the chassis' plane
        VrVector3 from = v3(w.x, w.y, rest + 1.25f) * U;
        VrVector3 to   = v3(w.x, w.y, rest - down) * U;
        Hit h;
        bool hit = ray(from, to, h) && h.hit && (!h.normalOk || h.normal.z > 0.3f);
        float z = hit ? h.point.z / U : 0.0f;

        // something low over the wheel (a ceiling, a branch): once more from just over the wheel
        if (hit && z > rest + ClimbMost) {
          VrVector3 low = v3(w.x, w.y, rest + 0.6f) * U;
          hit = ray(low, to, h) && h.hit && (!h.normalOk || h.normal.z > 0.3f);
          z = hit ? h.point.z / U : 0.0f;
        }
        c.groundHit[i] = hit && z <= rest + ClimbMost;
        c.ground[i] = c.groundHit[i] ? z : c.p.z - 50.0f;
        // 04/12: what is under the wheel (the impacts' surface)
        c.groundCol[i] = c.groundHit[i] ? h.collidable : 0;
        c.groundLayer[i] = c.groundHit[i] ? h.layer : 0;

        // 04/12 later (tyres): a burst tyre rides on its rim: its ground taken that much lower (the springs, the chassis' plane and the
        // drawn tilt all follow; the tyre drawn sinks into the road by it)
        if (c.groundHit[i] && c.flat[i]) {
          z -= c.flatDrop[i];
          c.ground[i] = z;
        }

        c.rayDown[i] = down;
        c.rayGap[i] = c.groundHit[i] ? z - rest : -99.0f;
      }

      c.rayAt = c.p;
      // the ground's slope: a plane through the wheels' grounds (3 or 4 found), in the car's level frame
      float xs[4], ys[4], zs[4];
      int idx[4], n = 0;

      for (int i = 0; i < 4; i++) {
        if (!c.groundHit[i])
          continue;

        xs[n] = c.wheelLocal[i].x; ys[n] = c.wheelLocal[i].y; zs[n] = c.ground[i]; idx[n] = i;
        n++;
      }

      float a = 0.0f, b = 0.0f, z0 = 0.0f;
      bool fitted = fitPlane(xs, ys, zs, n, a, b, z0);
      c.fitWheels = fitted ? n : 0;
      c.fitDropped = -1;
      c.fitTwist = 0.0f;

      // 4 grounds twisted (a wheel over a gap between two slabs, a kerb under one): a rigid chassis rests on 3 of them; the 3 whose
      // plane leaves the 4th BELOW it (in the hole), the one nearest the chassis' tilt now (no rocking between the two diagonals)
      if (fitted && n == 4) {
        float bodyA = c.bodyGX * fr.rl.x + c.bodyGY * fr.rl.y, bodyB = c.bodyGX * fr.fl.x + c.bodyGY * fr.fl.y;
        float best = 1e9f;
        float ba = a, bb = b;

        for (int j = 0; j < 4; j++) {
          float x3[3], y3[3], z3[3];
          int m = 0;

          for (int i = 0; i < 4; i++)
            if (i != j) { x3[m] = xs[i]; y3[m] = ys[i]; z3[m] = zs[i]; m++; }

          float aj, bj, zj;

          if (!fitPlane(x3, y3, z3, 3, aj, bj, zj))
            continue;

          float dev = zs[j] - (zj + aj * xs[j] + bj * ys[j]);
          c.fitTwist = std::max(c.fitTwist, std::fabs(dev));

          if (dev < -TwistMost) {
            float d = (aj - bodyA) * (aj - bodyA) + (bj - bodyB) * (bj - bodyB);

            if (d < best) {
              best = d;
              ba = aj;
              bb = bj;
              c.fitDropped = idx[j];
            }
          }
        }

        if (c.fitDropped >= 0) {
          a = ba;
          b = bb;
          c.fitWheels = 3;
        }
      }

      if (fitted) {
        VrVector3 g = fr.rl * a + fr.fl * b;
        c.gradX = g.x;
        c.gradY = g.y;
        // the chassis follows the wheels' plane
        float k = 1.0f - std::exp(-dt / BodyFollow);
        c.bodyGX += (c.gradX - c.bodyGX) * k;
        c.bodyGY += (c.gradY - c.bodyGY) * k;
      } else {
        // fewer than 3 grounds (in the air, over an edge): the chassis keeps its tilt and the ground is taken on its plane
        c.gradX = c.bodyGX;
        c.gradY = c.bodyGY;
      }
    }

    // 02/12: the slope's state for the logs: the chassis' tilt, the fit, each wheel's ray, the drive, the bumper rays' classification
    std::string slopeDiag(const Car& c) {
      static const char* names[4] = { "FL", "FR", "RL", "RR" };
      VrVector3 fl = v3(std::sin(c.yaw), std::cos(c.yaw), 0.0f), rl = v3(fl.y, -fl.x, 0.0f);
      std::string wheels;

      for (int i = 0; i < 4; i++)
        wheels += str::format(i ? ", " : "", names[i], " ", c.groundHit[i] ? str::format(c.rayGap[i] >= 0.0f ? "+" : "", c.rayGap[i], " m") : std::string("MISS"),
          c.contact[i] ? " on" : " off", i == c.fitDropped ? " (left out)" : "");

      return str::format("the chassis' tilt pitch ", std::atan(c.bodyGX * fl.x + c.bodyGY * fl.y) / D2R, " roll ", std::atan(c.bodyGX * rl.x + c.bodyGY * rl.y) / D2R,
        " deg; the fit ", c.fitWheels, " wheels (twist ", c.fitTwist, " m); each wheel's ground against its rest (the ray from +1.25 to -", c.rayDown[0], " m): ", wheels,
        "; drive ", c.driveOn ? "ON" : "OFF", " ", c.driveAlong, " m/s2 along the road (the grip's most ", c.driveMost, c.driveGripCut ? ", AT THE MOST" : "",
        "), climb along the heading ", c.climb * 100.0f, " % (", std::atan(c.climb) / D2R, " deg); bumper rays: walls ", c.wallWalls, ", ramps ", c.wallRamps,
        c.wallRamps ? str::format(" (the last ramp layer ", c.wallRampLayer, " up ", c.wallRampUp, ")") : std::string());
    }

    // the walls: from the middle at bumper height, along the ground's plane, to the leading edge and a look ahead
    // 04/12: the nearest wall's point (units) and collidable kept (the impact's sound by its surface)
    struct WallResult { bool hit = false; float clearance = 1e9f; VrVector3 normal = { }; uint32_t layer = 0; bool byNormal = false;
                        VrVector3 point = { }; uintptr_t collidable = 0; };

    WallResult wallRays(Car& c, uint32_t k, float dt) {
      WallResult w;
      VrVector3 vh = v3(c.v.x, c.v.y, 0.0f);
      float speed = flat(vh);

      if (speed < 0.25f)
        return w;

      const KindRow& row = g_kinds[k];
      VrVector3 d = vh * (1.0f / speed);
      Frame fr = frameOf(c);
      float hw = row.halfWidth * row.scale, fy = row.front * row.scale, ry = row.rear * row.scale;
      VrVector3 corners[4] = { fr.rl * -hw + fr.fl * fy, fr.rl * hw + fr.fl * fy, fr.rl * hw + fr.fl * -ry, fr.rl * -hw + fr.fl * -ry };
      int best = 0, second = -1;
      float proj[4];

      for (int i = 0; i < 4; i++)
        proj[i] = vrDot(corners[i], d);

      for (int i = 1; i < 4; i++)
        if (proj[i] > proj[best]) best = i;

      for (int i = 0; i < 4; i++)
        if (i != best && (second < 0 || proj[i] > proj[second])) second = i;

      VrVector3 pts[3] = { corners[best], corners[second], (corners[best] + corners[second]) * 0.5f };
      float rise = c.gradX * d.x + c.gradY * d.y;   // the plane's rise along d (m/m)
      float look = speed * dt * 1.5f + 0.25f;
      // 05/12 D: a tank's wall rays at 0.9 m (its hull's height), a car's at the bumper
      const float bumper = row.tracked ? 0.9f : BumperUp;
      VrVector3 centre = c.p + fr.fl * ((fy - ry) * 0.5f) + v3(0.0f, 0.0f, bumper);
      VrVector3 hitPoint[3];
      bool got[3] = { false, false, false };

      for (int i = 0; i < 3; i++) {
        VrVector3 edge = c.p + pts[i] + v3(0.0f, 0.0f, bumper + rise * vrDot(pts[i], d));
        VrVector3 target = edge + d * look + v3(0.0f, 0.0f, rise * look);
        Hit h;
        // 05/12 D: another of our cars' boxes (parked) is a wall to this one (its own box never)
        g_wallPassCar = k;
        bool met = ray(centre * U, target * U, h) && h.hit;
        g_wallPassCar = 0;

        if (!met)
          continue;

        // a ramp (its face's normal mostly up) is the wheels' to climb, not a wall; without a readable normal the terrain is never a wall
        // 30/11 later (the Barbie car stuck in logs-3011 b28a 5080-6304: 50 'walls' of layer 13, the TERRAIN, its normal read, at 1-3 km/h
        // with full throttle on a 12-18 % slope, pushed back up to 98 cm each time): the ground (terrain 13, ground 17) is a wall only when
        // nearly upright (its normal under 0.25 up, past ~75 degrees); a bank under that is the wheels' to climb or slide off
        bool ground = h.layer == 13 || h.layer == 17;

        // 05/12 D (PROVEN, logs-0412 052017 lines 10382 / 10401: the anti-air tank "hit a wall (layer 13, its normal read, up -0.262864)"
        // and "(layer 13 ... up -0.947427)", -95 and -351 cm clear, pushed back that far on a 24 % slope): the terrain met from UNDER it (its
        // face's normal pointing down: the ray started below the ground, the hull's middle under a rise) is never a wall
        if (ground && h.normalOk && h.normal.z < -0.1f) {
          static uint32_t under = 0;

          if (under++ < 20 || under % 100 == 0)
            Logger::info(str::format("VR: Own car: the ", row.name, "'s wall ray met the terrain from UNDER it (layer ", h.layer, ", its normal up ", h.normal.z,
              "): not a wall (#", under, ")"));
          continue;
        }

        bool wall = h.normalOk ? h.normal.z < (ground ? 0.25f : 0.65f) : !ground;
        c.lastWallNormalZ = h.normalOk ? h.normal.z : 9.0f;
        c.lastWallLayer = h.layer;
        c.lastWallWall = wall;

        // 02/12: the classification counted for the logs (the STUCK line's 'last wall' was only the last surface met: logs-0112 0a77's
        // normal z 0.89 on layer 1 with wall hits 0 was a RAMP, never a wall: static layers are walls under 0.65 up, the ground under 0.25)
        if (wall)
          c.wallWalls++;
        else {
          c.wallRamps++;
          c.wallRampUp = c.lastWallNormalZ;
          c.wallRampLayer = h.layer;
        }

        if (!wall)
          continue;

        VrVector3 hp = h.point * (1.0f / U);
        float clear = vrDot(hp - edge, d);
        got[i] = true;
        hitPoint[i] = hp;

        if (clear < w.clearance) {
          w.clearance = clear;
          w.layer = h.layer;
          w.point = h.point;
          w.collidable = h.collidable;
          w.byNormal = h.normalOk;
          w.normal = h.normalOk ? unit(v3(h.normal.x, h.normal.y, 0.0f), d * -1.0f) : d * -1.0f;
        }

        w.hit = true;
      }

      // two corners hit and no readable normal: the wall's line through them
      if (w.hit && !w.byNormal && got[0] && got[1]) {
        VrVector3 t = hitPoint[1] - hitPoint[0];
        t.z = 0.0f;
        VrVector3 n = unit(v3(t.y, -t.x, 0.0f), d * -1.0f);

        if (vrDot(n, d) > 0.0f)
          n = n * -1.0f;

        w.normal = n;
      }

      if (vrDot(w.normal, d) > -0.05f)
        w.normal = d * -1.0f;

      return w;
    }

    // 05/12 D: a tank turning (on the spot above all: wallRays looks only along the way it moves): each corner's swing tested by a ray from
    // the hull's middle past that corner the way it swings; a wall there stops the turn that way (c.turnBlock, used in physicsSteps)
    void turnWallCheck(Car& c, uint32_t k, float dt, float steer) {
      const KindRow& row = g_kinds[k];
      c.turnBlock = 0;
      float rate = std::fabs(c.yawRate) > 0.03f ? c.yawRate : std::fabs(steer) > 0.1f ? steer * row.turnRate : 0.0f;

      // 06/12 (logs-0412 052153: 'turn to the left STOPPED by a wall at its corner 1 (layer 1, 0.55-0.60 m from the corner) at 16.6 km/h'
      // 17 times while driving): only a turn near the spot (under 2.5 m/s; moving, the wall rays along the way hold the walls), and only
      // a wall the corner swings INTO (met past the corner's own distance from the middle: a thing already inside the hull's outline, a
      // rock under it, a fence driven over, never stops the turn)
      if (!row.tracked || rate == 0.0f || flat(c.v) > 2.5f)
        return;

      Frame fr = frameOf(c);
      float hw = row.halfWidth * row.scale, fy = row.front * row.scale, ry = row.rear * row.scale;
      const VrVector3 corners[4] = { fr.rl * -hw + fr.fl * fy, fr.rl * hw + fr.fl * fy, fr.rl * hw + fr.fl * -ry, fr.rl * -hw + fr.fl * -ry };
      VrVector3 centre = c.p + fr.fl * ((fy - ry) * 0.5f) + v3(0.0f, 0.0f, 0.9f);
      float sign = rate > 0.0f ? 1.0f : -1.0f;
      float look = std::fabs(rate) * dt * std::max(hw, fy) * 1.5f + 0.2f;

      for (int i = 0; i < 4; i++) {
        // the heading grows clockwise (forward = sin, cos): a point r swings along (r.y, -r.x) x the rate
        VrVector3 r = corners[i];
        VrVector3 swing = unit(v3(r.y, -r.x, 0.0f) * sign, fr.fl);
        VrVector3 edge = c.p + r + v3(0.0f, 0.0f, 0.9f);
        Hit h;
        g_wallPassCar = k;
        bool met = ray(centre * U, (edge + swing * look) * U, h) && h.hit;
        g_wallPassCar = 0;

        if (!met)
          continue;

        bool ground = h.layer == 13 || h.layer == 17;

        if (h.normalOk && (ground ? (h.normal.z >= 0.25f || h.normal.z < -0.1f) : h.normal.z >= 0.65f))
          continue;
        if (!h.normalOk && ground)
          continue;

        float cornerReach = vrLength(edge - centre), hitReach = vrLength(h.point * (1.0f / U) - centre);

        if (hitReach < cornerReach - 0.05f) {
          static uint32_t insideSaid = 0;

          if (insideSaid++ < 10)
            Logger::info(str::format("VR: Own car: the ", row.name, "'s turn check met layer ", h.layer, " INSIDE its outline (", hitReach, " m from the middle, the corner ",
              cornerReach, " m; normal up ", h.normalOk ? h.normal.z : 9.0f, "): not a wall to its turn (#", insideSaid, ")"));
          continue;
        }

        c.turnBlock = int(sign);
        c.turnBlocks++;

        if (g_diag && (c.turnBlocks < 20 || c.turnBlocks % 100 == 0))
          Logger::info(str::format("VR: Own car: the ", row.name, "'s turn to the ", sign > 0.0f ? "right" : "left", " STOPPED by a wall at its corner ", i,
            " (layer ", h.layer, ", ", vrLength(h.point * (1.0f / U) - c.p - r - v3(0.0f, 0.0f, 0.9f)), " m past the corner, its normal up ", h.normalOk ? h.normal.z : 9.0f,
            ", ", (h.point.z / U) - c.p.z, " m over the tank's ground) at ", flat(c.v) * 3.6f, " km/h (#", c.turnBlocks, ")"));
        return;
      }
    }

    void physicsSteps(Car& c, uint32_t k, float dt, const Controls& in, Contacts& last) {
      const KindRow& row = g_kinds[k];
      const float g = g_gravity;
      const float wheelbase = std::max(1.0f, c.wheelLocal[0].y - c.wheelLocal[2].y);
      const float top = row.topSpeed * g_speedScale, accel = row.accel * g_speedScale;
      int steps = std::clamp(int(std::ceil(dt / Step - 1e-3f)), 1, 12);
      float h = dt / float(steps);

      for (int s = 0; s < steps; s++) {
        VrVector3 fl = v3(std::sin(c.yaw), std::cos(c.yaw), 0.0f), rl = v3(fl.y, -fl.x, 0.0f);
        VrVector3 moved = c.p - c.rayAt;
        float planeShift = c.gradX * moved.x + c.gradY * moved.y;
        float vg = c.gradX * c.v.x + c.gradY * c.v.y;   // the ground's vertical speed under the car
        Contacts ct;
        float az = -g;

        for (int i = 0; i < 4; i++) {
          c.contact[i] = false;

          if (!c.groundHit[i])
            continue;

          // 02/12: the spring against the wheel's rest on the chassis' tilted plane (it was the level origin's height)
          float rise = c.bodyGX * (rl.x * c.wheelLocal[i].x + fl.x * c.wheelLocal[i].y) + c.bodyGY * (rl.y * c.wheelLocal[i].x + fl.y * c.wheelLocal[i].y);
          float gi = c.ground[i] + planeShift;
          float x = gi - (c.p.z + rise);
          ct.highest = std::max(ct.highest, gi - rise);   // the origin's height that would put this wheel's rest on its ground

          if (x > -Travel) {
            float push = 0.25f * (g + Omega * Omega * x - 2.0f * Zeta * Omega * (c.v.z - vg));
            az += std::max(0.0f, push);
            c.contact[i] = true;
            ct.n++;
            (i < 2 ? ct.front : ct.rear) = true;
          }
        }

        c.v.z += az * h;
        float vf = vrDot(c.v, fl), vs = vrDot(c.v, rl);
        bool donut = false;

        if (ct.n > 0) {
          float share = float(ct.n) / 4.0f;
          float a = 0.0f;
          // 02/12: the drive along the slope. It needed the rear on the ground (front on rear off = no pull at all: the STUCK line of
          // logs-0112 0a77); now either axle pulls (the front alone 60 % of the grip, a 4x4's front on a crest). The pull is at most the
          // driven wheels' grip along the road (DriveGrip g cos), of which the level part is cos: against gravity's g sin cos (the slope
          // term below) it climbs to atan 0.75 = 37 degrees at full throttle, slower from ~25, and slides back on steeper (it was the
          // full pull level against g sin cos, which never passes 0.5 g: any slope under a wall's angle was climbable). The brakes the same
          float climb = c.gradX * fl.x + c.gradY * fl.y;   // rise per metre along the heading
          float cosF = 1.0f / std::sqrt(1.0f + climb * climb);
          float axles = ct.rear ? 1.0f : 0.6f;
          // 04/12 later (tyres): each burst tyre takes a tenth of the drive's and the brakes' grip
          int flats = int(c.flat[0]) + int(c.flat[1]) + int(c.flat[2]) + int(c.flat[3]);
          axles *= 1.0f - 0.1f * float(flats);
          float driveMost = DriveGrip * g_grip * g * cosF * axles;
          float brakeMost = BrakeGrip * g_grip * g * cosF * axles;
          bool drive = in.driven && (ct.rear || ct.front);
          float pull = 0.0f;
          bool cut = false;

          if (drive) {
            if (in.throttle > 0.0f && vf >= -0.5f) {
              float want = accel * in.throttle * std::clamp(1.0f - vf / top, 0.0f, 1.0f);
              cut = want > driveMost;
              pull = std::min(want, driveMost);
              a += pull * cosF;
            } else if (in.throttle > 0.0f)
              a += std::min(row.brake * in.throttle, brakeMost) * cosF;

            if (in.brake > 0.0f && vf > 0.5f)
              a -= std::min(row.brake * in.brake, brakeMost) * cosF;
            else if (in.brake > 0.0f && in.throttle <= 0.0f) {
              float want = accel * 0.6f * in.brake * std::clamp(1.0f - (-vf) / (row.reverseTop * g_speedScale), 0.0f, 1.0f);
              cut = want > driveMost;
              pull = -std::min(want, driveMost);
              a += pull * cosF;
            }
          }

          c.driveOn = drive;
          c.driveAlong = pull;
          c.driveMost = driveMost;
          c.driveGripCut = cut;
          c.climb = climb;

          donut = in.driven && in.handbrake && in.throttle > 0.5f && std::fabs(in.steer) > 0.6f && std::fabs(vf) < 7.0f;

          if (donut)
            a *= 0.35f;

          // what slows it without a pedal: rolling, the air, the handbrake's locked rear
          float slow = 0.3f + 0.0016f * vf * vf + (in.handbrake && !donut ? 4.0f : 0.0f);
          float nf = vf + a * h;

          if (a == 0.0f || (in.driven && in.brake > 0.0f && vf > 0.5f)) {
            float after = nf - (nf > 0.0f ? 1.0f : -1.0f) * slow * h;
            nf = (after > 0.0f) == (nf > 0.0f) ? after : 0.0f;

            if (in.driven && in.brake > 0.0f && vf > 0.5f && nf < 0.0f)
              nf = 0.0f;
          } else {
            nf -= (nf > 0.0f ? 1.0f : -1.0f) * std::min(std::fabs(nf), 0.0016f * vf * vf * h);
          }

          // 04/12 later (tyres): a rim drags (FlatDrag m/s2 for each burst tyre, whatever the pedals)
          if (flats > 0) {
            float drag = FlatDrag * float(flats) * h;
            nf = nf > 0.0f ? std::max(0.0f, nf - drag) : std::min(0.0f, nf + drag);
          }

          vf = nf;

          // the side slip taken out at most at the grip's acceleration (the rear with the handbrake: a drift)
          // 04/12 later (tyres): an axle on a rim holds 0.8 of its grip for each burst tyre on it
          float muFront = 1.0f * g_grip * (c.flat[0] ? 0.8f : 1.0f) * (c.flat[1] ? 0.8f : 1.0f);
          float muRear = (in.handbrake ? 0.35f : 0.95f) * g_grip * (c.flat[2] ? 0.8f : 1.0f) * (c.flat[3] ? 0.8f : 1.0f);
          float mu = 0.5f * ((ct.front ? muFront : 0.0f) + (ct.rear ? muRear : 0.0f)) * std::max(share, 0.5f);

          // 05/12: a tank's tracks hold it across (no slide)
          if (row.tracked)
            mu = 1.2f * g_grip * std::max(share, 0.5f);
          float dvs = -vs * (1.0f - std::exp(-h / 0.06f));
          float most = mu * g * h;
          vs += std::clamp(dvs, -most, most);

          // 05/12: a tank turns by its tracks (on the spot too): the yaw rate chased to the steer's share of its turn rate, less at speed
          if (row.tracked) {
            float want = in.driven ? std::clamp(in.steer, -1.0f, 1.0f) * row.turnRate * (1.0f - 0.35f * std::clamp(std::fabs(vf) / std::max(1.0f, top), 0.0f, 1.0f)) : 0.0f;
            c.yawRate += (want - c.yawRate) * (1.0f - std::exp(-h / 0.15f));

            // 05/12 D: a wall at a swinging corner (turnWallCheck): no turn that way
            if (c.turnBlock != 0 && c.yawRate * float(c.turnBlock) > 0.0f)
              c.yawRate = 0.0f;
          } else if (ct.front) {
          // the yaw rate chased to the bicycle model's, at most what the front's grip carries
            float steerMost = (0.56f - 0.40f * std::clamp((std::fabs(vf) - 4.0f) / 24.0f, 0.0f, 1.0f));
            // 04/12 later (tyres): a burst tyre pulls the car toward its side (a front one more), felt with the speed
            float pull = FlatPullFront * (float(c.flat[1]) - float(c.flat[0])) + FlatPullRear * (float(c.flat[3]) - float(c.flat[2]));
            float delta = std::clamp(in.steer + pull, -1.0f, 1.0f) * steerMost;
            float want = vf * std::tan(delta) / wheelbase;
            float limit = muFront * g * 1.15f / std::max(std::fabs(vf), 3.0f);

            if (in.handbrake) {
              want *= 1.4f;
              limit = std::max(limit, 2.2f);
            }

            want = std::clamp(want, -limit, limit);

            if (donut)
              want = (in.steer > 0.0f ? 1.0f : -1.0f) * DonutRate;

            c.yawRate += (want - c.yawRate) * (1.0f - std::exp(-h / (donut ? 0.15f : 0.09f)));
          } else {
            c.yawRate *= std::exp(-h * 1.5f);
          }

          // down the slope (rolling free along it; the grip holds most across)
          float gl = c.gradX * c.gradX + c.gradY * c.gradY;
          VrVector3 slope = v3(-g * c.gradX / (1.0f + gl), -g * c.gradY / (1.0f + gl), 0.0f);
          vf += vrDot(slope, fl) * h;
          vs += vrDot(slope, rl) * h * 0.3f;

          // held still: no pedal (or nobody driving), slow, a gentle slope
          bool pedals = in.driven && (in.throttle > 0.0f || in.brake > 0.0f);

          if (!pedals && std::hypot(vf, vs) < 0.5f && gl < 0.45f * 0.45f) {
            vf = 0.0f;
            vs = 0.0f;
          }

          float vz = c.v.z;
          c.v = fl * vf + rl * vs;
          c.v.z = vz;
        } else {
          c.yawRate *= std::exp(-h * 0.4f);
          c.driveOn = false;
          c.driveAlong = 0.0f;
          c.driveGripCut = false;
        }

        if (!std::isfinite(c.v.x) || !std::isfinite(c.v.y) || !std::isfinite(c.v.z) || vrLength(c.v) > 90.0f)
          c.v = v3(0, 0, 0);

        c.p = c.p + c.v * h;
        c.yaw = wrapPi(c.yaw + c.yawRate * h);

        // the bump stop: never deeper than this under the highest wheel's ground (a landing, a kerb)
        if (ct.highest > -1e8f && c.p.z < ct.highest - BumpStop) {
          c.p.z = ct.highest - BumpStop;

          if (c.v.z < vg)
            c.v.z = vg;
        }

        g_spinning = donut || (in.handbrake && std::fabs(c.yawRate) > 1.0f);
        last = ct;
      }
    }

    // ---- the drawn car ----
    void rotZ(float a, float m[9]) { float c = std::cos(a), s = std::sin(a); const float r[9] = { c, -s, 0, s, c, 0, 0, 0, 1 }; std::memcpy(m, r, sizeof(r)); }
    void rotX(float a, float m[9]) { float c = std::cos(a), s = std::sin(a); const float r[9] = { 1, 0, 0, 0, c, -s, 0, s, c }; std::memcpy(m, r, sizeof(r)); }
    void rotY(float a, float m[9]) { float c = std::cos(a), s = std::sin(a); const float r[9] = { c, 0, s, 0, 1, 0, -s, 0, c }; std::memcpy(m, r, sizeof(r)); }

    void mul(const float a[9], const float b[9], float out[9]) {
      float r[9];

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          r[3 * i + j] = a[3 * i] * b[j] + a[3 * i + 1] * b[3 + j] + a[3 * i + 2] * b[6 + j];

      std::memcpy(out, r, sizeof(r));
    }

    using ObjectUpdateFn = void (__fastcall*)(uintptr_t object, void* unused, void* updateData);

    void updateNode(uintptr_t node) {
      uint8_t data[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, data);
    }

    void readNodes(Car& c, uint32_t k);
    bool isRider(uintptr_t actor);

    // the nodes found on this root still its children (a 3D rebuilt at the same address: found again, never written blind)
    bool under(uintptr_t node, uintptr_t root) {
      for (int i = 0; node && i < 12; i++) {
        node = rd<uintptr_t>(node, VrGame::ObjectParent);

        if (node == root)
          return true;
      }

      return false;
    }

    bool nodesValid(const Car& c) {
      for (int i = 0; i < 4; i++)
        if (c.wheel[i] && !under(c.wheel[i], c.root))
          return false;

      return (!c.steering || under(c.steering, c.root)) && (!c.rim || under(c.rim, c.root));
    }

    void writePose(Car& c, uint32_t k) {
      if (!c.root)
        return;

      if (!nodesValid(c)) {
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s nodes no longer on its root: read again"));
        readNodes(c, k);
      }

      Frame fr = frameOf(c);
      // the columns: the car's right, forward, up in the world
      const float m[9] = { fr.r.x, fr.f.x, fr.u.x, fr.r.y, fr.f.y, fr.u.y, fr.r.z, fr.f.z, fr.u.z };
      wr(c.root, VrGame::ObjectLocalRotation, m);
      wr(c.root, VrGame::ObjectLocalTranslation, fr.o);
      // 30/11 later: the row's scale (d3d9.vrOwnCarSize included), whatever the reference's own
      wr<float>(c.root, VrGame::ObjectLocalScale, g_kinds[k].scale);

      // the steering wheel about its column, the front wheels steered, all rolled
      const KindRow& row = g_kinds[k];

      if (c.steering) {
        float a[9], out[9];
        rotY(-c.wheelAngle * D2R, a);
        mul(c.steerRest, a, out);
        wr(c.steering, VrGame::ObjectLocalRotation, out);
      }

      float spin[2][9];
      rotX(c.spin[0], spin[0]);
      rotX(c.spin[1], spin[1]);

      for (int i = 0; i < 4; i++) {
        if (!c.wheel[i])
          continue;

        if (i < 2) {
          float z[9], out[9];
          rotZ(-c.steer * 30.0f * D2R, z);
          mul(z, spin[0], out);
          wr(c.wheel[i], VrGame::ObjectLocalRotation, out);
        } else {
          wr(c.wheel[i], VrGame::ObjectLocalRotation, spin[1]);
        }

        // 04/12 later b (user: "atirando no pneu ele NAO fura": the corner dropped but the tyre stayed round): a burst tyre drawn as its
        // rim, the wheel node at FlatWheelScale of its own scale about its hub (the hub sits (1 - RimShare) x radius lower: the rim's
        // bottom on the road, a little into it); a node's scale is uniform in the game, so the whole wheel shrinks
        wr<float>(c.wheel[i], VrGame::ObjectLocalScale, c.flat[i] && g_tyreVisible ? c.wheelScale[i] * FlatWheelScale : c.wheelScale[i]);
      }

      (void) row;
      updateNode(c.root);
      c.dirty = false;
    }

    // ================================================================================================================================
    // 04/12 (user approved items 1 and 2 of fnv-re\carros-comparacao.md: "sons de batida, pouso, meio-fio e atropelo pelo material, so com
    // sons do proprio jogo; vibracao no controle nas batidas e um ronco leve do motor, sem tremer a camera"): our cars were silent when
    // they met anything. Each impact (a wall, a landing, a kerb or a hole under a wheel, a person run over, a splash) plays the car's own
    // body sound by its strength and, on stone / metal / wood / glass / flesh / water, that surface's sound too: ONLY FalloutNV.esm's SOUN
    // (PHYVehicleMetal*, PHYGenericConc*, PHYGenericMetalSheet*, CWood*, PHYBottle*, CSkin*, CWater*), found by editor id, else by form id.
    // Strength = the speed into it (m/s): a tap from 1.5, a hit from 6, a heavy one from 12; the volume 0.25 at 1.5 .. 1 at 18. Rate-
    // limited: one target (the surface met, the person, the wheel) at most every 0.3 s, any impact at most every 0.06 s, at most 2 impacts
    // sounding at once. The surface: the Havok material of the shape met (the collidable's shape -> its bhkShape +0x10 & 0x1F, the read
    // proven for our boxes by the bullet holes of 02/12) on statics and props, trees = wood, the terrain = dirt (only the car's body
    // sounds). The same impact is a pulse on the controllers (d3d9.vrOwnCarHaptics) while the player is in that car; the driver also feels
    // the engine (a light rumble with the speed, the throttle and the road's roughness, d3d9.vrOwnCarHapticsRumble). Counted per 5 s in a
    // 'VR: Own car: impacts' line; the first 80 impacts each in a 'VR: Own car: impact' line
    // ================================================================================================================================
    bool  g_impactSoundsOn = true, g_hapticsOn = true;
    float g_hapticsAmp = 1.0f, g_rumbleAmp = 1.0f;

    enum ImpactKind { ImpactWall = 0, ImpactLanding, ImpactKerb, ImpactRunOver, ImpactSplash, ImpactKinds };
    enum ImpactSurface { SurfDirt = 0, SurfStone, SurfMetal, SurfWood, SurfGlass, SurfFlesh, SurfWater, SurfOther, SurfCount };
    const char* const ImpactNames[ImpactKinds] = { "wall", "landing", "kerb", "run-over", "splash" };
    const char* const SurfaceNames[SurfCount] = { "dirt", "stone", "metal", "wood", "glass", "flesh", "water", "other" };
    constexpr float   TapFrom = 1.5f, HitFrom = 6.0f, HeavyFrom = 12.0f, FullFrom = 18.0f;
    constexpr uint8_t SoundFormType = 0x0D;

    struct GameSound { const char* edid; uint32_t id; const uint8_t* form; bool tried; };
    // the car's body, by tier (tap, hit, heavy), two each (one taken at random)
    GameSound g_bodySounds[3][2] = {
      { { "PHYVehicleMetalHollowL", 0x0269CB, nullptr, false }, { "PHYVehicleMetalBodyL", 0x0269C7, nullptr, false } },
      { { "PHYVehicleMetalSolidL", 0x0269CE, nullptr, false }, { "PHYVehicleMetalHollowH", 0x0269CC, nullptr, false } },
      { { "PHYVehicleMetalSolidH", 0x0269CD, nullptr, false }, { "PHYVehicleMetalBodyH", 0x0269C8, nullptr, false } },
    };
    // the surface met, by tier; dirt and other: none (the body alone)
    GameSound g_surfaceSounds[SurfCount][3] = {
      { { nullptr, 0, nullptr, true }, { nullptr, 0, nullptr, true }, { nullptr, 0, nullptr, true } },
      { { "PHYGenericConcSmall", 0x064E08, nullptr, false }, { "PHYGenericConcMediumL", 0x064E09, nullptr, false }, { "PHYGenericConcMediumH", 0x064E0A, nullptr, false } },
      { { "PHYGenericMetalSheetSmall", 0x07BEFD, nullptr, false }, { "PHYGenericMetalSheetMedium", 0x07C103, nullptr, false }, { "PHYGenericMetalSheetLarge", 0x07C105, nullptr, false } },
      { { "CWoodSmall", 0x0A795F, nullptr, false }, { "CWoodMedium", 0x0AB7B1, nullptr, false }, { "CWoodLarge", 0x0A7961, nullptr, false } },
      { { "PHYBottleL", 0x01F0C2, nullptr, false }, { "PHYBottleL", 0x01F0C2, nullptr, false }, { "PHYBottleH", 0x01F0C1, nullptr, false } },
      { { "CSkinSmall", 0x0250A9, nullptr, false }, { "CSkinMedium", 0x0250AA, nullptr, false }, { "CSkinLarge", 0x0250AB, nullptr, false } },
      { { "CWaterSmall", 0x03BD2F, nullptr, false }, { "CWaterMedium", 0x03BD2E, nullptr, false }, { "CWaterLarge", 0x03BD2D, nullptr, false } },
      { { nullptr, 0, nullptr, true }, { nullptr, 0, nullptr, true }, { nullptr, 0, nullptr, true } },
    };

    using SoundFormByIdFn = void* (__cdecl*)(uint32_t);

    const uint8_t* gameSound(GameSound& s) {
      if (s.tried)
        return s.form;

      s.tried = true;
      s.form = vrFindGameSound(s.edid);
      const char* how = "by its editor id";

      if (!s.form) {
        static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
        auto form = usable ? reinterpret_cast<const uint8_t*>(reinterpret_cast<SoundFormByIdFn>(VrGame::FormById)(s.id)) : nullptr;

        if (form && VrGameMemory::readable(reinterpret_cast<uintptr_t>(form) + 4, 1) && rd<uint8_t>(reinterpret_cast<uintptr_t>(form), 0x04) == SoundFormType) {
          s.form = form;
          how = "by its FalloutNV.esm form id";
        }
      }

      Logger::info(s.form ? str::format("VR: Own car: impact sound ", s.edid, " found ", how, " (file '", vrGameSoundFile(s.form), "')")
                          : str::format("VR: Own car: impact sound ", s.edid, " (FalloutNV.esm ", std::hex, s.id, std::dec, ") NOT FOUND: that impact plays without it"));
      return s.form;
    }

    // the counts of the 5 s line
    uint32_t g_impactCount[ImpactKinds] = { }, g_impactSurf[SurfCount] = { };
    uint32_t g_impactPlayed = 0, g_impactSkipCool = 0, g_impactSkipVoices = 0, g_impactLogs = 0;
    float    g_impactMost = 0.0f;
    uint32_t g_pulses = 0, g_rumbleFrames = 0;
    float    g_pulseMost = 0.0f, g_rumbleSum = 0.0f, g_rumbleMost = 0.0f;
    float    g_feelLogIn = 5.0f;
    // the rate limits
    struct ImpactCool { uintptr_t key = 0; double until = 0.0; };
    ImpactCool g_impactCool[16];
    double     g_impactLast = -100.0;
    struct ImpactVoice { int32_t id = -1; double at = -100.0; };
    ImpactVoice g_impactVoices[2];
    uint32_t   g_impactRandom = 0x9E3779B9u;
    // the pulse waiting for the controllers (the strongest of this frame's impacts)
    float    g_pulseAmp = 0.0f, g_pulseLeft = 0.0f;
    bool     g_pulseNew = false;
    // the splashes' water check (the player's immersion x 1000, written on the main loop)
    void*            g_waterScript = nullptr;
    bool             g_waterTried = false, g_waterAsked = false;
    float            g_waterIn = 0.0f;
    std::atomic<int> g_immersionMilli { 0 };

    float impactRandom() {
      g_impactRandom = g_impactRandom * 1664525u + 1013904223u;
      return float(g_impactRandom >> 8) / float(1u << 24);
    }

    // the surface of a shape met: \p material the raw read (0xFF none)
    int surfaceOf(uintptr_t collidable, uint32_t layer, uint32_t& material) {
      material = 0xFF;

      if (layer == 9)          // trees
        return SurfWood;

      if (layer == 13 || layer == 17)   // the terrain, the ground: its land's material is not read (dirt: the car's body alone)
        return SurfDirt;

      uintptr_t shape = collidable && VrGameMemory::readable(collidable, 4) ? rd<uintptr_t>(collidable, 0) : 0;
      uintptr_t bhk = shape && VrGameMemory::readable(shape + 8, 4) ? rd<uintptr_t>(shape, 8) : 0;

      if (bhk && VrGameMemory::readable(bhk + 0x10, 4))
        material = rd<uint32_t>(bhk, 0x10) & 0x1F;

      if (material == 0xFF)
        return SurfOther;

      // the game's Havok materials: 0 stone, 1 cloth, 2 dirt, 3 glass, 4 grass, 5 metal, 6 organic, 7 skin, 8 water, 9 wood, 10 heavy
      // stone, 11 heavy metal, 12 heavy wood, 13 chain, 14 snow, 15..29 their stairs (the same less 15), 30 elevator, 31 rubber
      uint32_t m = material >= 15 && material < 30 ? material - 15 : material;

      switch (m) {
        case 0: case 10:          return SurfStone;
        case 5: case 11: case 13: case 30: return SurfMetal;
        case 9: case 12:          return SurfWood;
        case 3:                   return SurfGlass;
        case 6: case 7: case 1:   return SurfFlesh;
        case 8:                   return SurfWater;
        case 2: case 4: case 14:  return SurfDirt;
        default:                  return SurfOther;
      }
    }

    bool impactVoiceFree(double now, int& slot) {
      for (int i = 0; i < 2; i++) {
        ImpactVoice& v = g_impactVoices[i];

        if (v.id == -1 || now - v.at > 1.5 || (now - v.at > 0.1 && soundHandleCheck() && !soundValid(v.id))) {
          slot = i;
          return true;
        }
      }

      return false;
    }

    // one impact: \p speed m/s into it, \p forced a surface (or -1: from the collidable / layer), \p key the target (its cooldown)
    void impactEvent(uint32_t k, int kind, float speed, uintptr_t collidable, uint32_t layer, int forced, const VrVector3& at, uintptr_t key) {
      if ((!g_impactSoundsOn && !g_hapticsOn) || !std::isfinite(speed) || speed < TapFrom)
        return;

      uint32_t material = 0xFF;
      int surface = forced >= 0 ? forced : surfaceOf(collidable, layer, material);
      int tier = speed < HitFrom ? 0 : speed < HeavyFrom ? 1 : 2;
      float share = std::clamp((speed - TapFrom) / (FullFrom - TapFrom), 0.0f, 1.0f);
      float volume = 0.25f + 0.75f * share;
      double now = clockNow();
      g_impactCount[kind]++;
      g_impactSurf[surface]++;
      g_impactMost = std::max(g_impactMost, speed);

      // the controllers' pulse (in this car only)
      float pulse = 0.0f;

      if (g_hapticsOn && g_seatCar == k) {
        pulse = std::clamp((0.2f + 0.8f * share) * (kind == ImpactKerb || kind == ImpactSplash ? 0.6f : 1.0f) * g_hapticsAmp, 0.0f, 1.0f);
        g_pulseAmp = g_pulseLeft > 0.0f ? std::max(g_pulseAmp, pulse) : pulse;
        g_pulseLeft = std::max(g_pulseLeft, 0.04f + 0.12f * share);
        g_pulseNew = true;
      }

      if (!g_impactSoundsOn)
        return;

      // the rate limits: any impact, this target, the voices
      if (now - g_impactLast < 0.06) {
        g_impactSkipCool++;
        return;
      }

      ImpactCool* freeCool = nullptr;

      for (ImpactCool& cl : g_impactCool) {
        if (cl.key == key && now < cl.until) {
          g_impactSkipCool++;
          return;
        }

        if (!freeCool && (!cl.key || now >= cl.until))
          freeCool = &cl;
      }

      int slot = -1;

      if (!impactVoiceFree(now, slot)) {
        g_impactSkipVoices++;
        return;
      }

      // the sounds: the car's body (not in a splash: the water's alone), the surface's
      const uint8_t* body = kind == ImpactSplash ? nullptr : gameSound(g_bodySounds[kind == ImpactRunOver || kind == ImpactKerb ? std::min(tier, 1) : tier][impactRandom() < 0.5f ? 0 : 1]);
      const uint8_t* surf = gameSound(g_surfaceSounds[surface][tier]);
      float bodyVolume = volume * (kind == ImpactRunOver ? 0.55f : kind == ImpactKerb ? 0.8f : 1.0f);
      float pitch = 0.92f + 0.16f * impactRandom();
      int32_t bodyId = body ? vrPlayGameSound(body, VrGame::SoundFlag3D, at, bodyVolume, pitch) : -1;
      int32_t surfId = surf ? vrPlayGameSound(surf, VrGame::SoundFlag3D, at, volume, 0.94f + 0.12f * impactRandom()) : -1;

      if (bodyId == -1 && surfId == -1)
        return;

      g_impactLast = now;
      g_impactVoices[slot] = { bodyId != -1 ? bodyId : surfId, now };
      g_impactPlayed++;

      if (freeCool)
        *freeCool = { key, now + 0.3 };

      if (g_impactLogs++ < 80)
        Logger::info(str::format("VR: Own car: impact #", g_impactLogs, ": ", ImpactNames[kind], " on ", SurfaceNames[surface], " (layer ", layer,
          material != 0xFF ? str::format(", Havok material ", material) : std::string(), ") of the ", g_kinds[k].name, " at ", speed, " m/s (",
          tier == 0 ? "tap" : tier == 1 ? "hit" : "HEAVY", "): body '", body ? vrGameSoundFile(body) : "-", "' id ", bodyId, ", surface '",
          surf ? vrGameSoundFile(surf) : "-", "' id ", surfId, ", volume ", volume, pulse > 0.0f ? str::format(", pulse ", pulse) : std::string()));
    }

    // a kerb or a hole under a wheel: its ground's step against the chassis' plane since the last frame (after groundRays); the road's
    // roughness for the rumble
    void kerbFrame(Car& c, uint32_t k, float dt) {
      float speed = flat(c.v);
      float steps = 0.0f;
      Frame fr = frameOf(c);

      for (int i = 0; i < 4; i++) {
        bool known = c.groundHit[i];

        if (known && c.gapKnown[i] && c.settle <= 0.0f && c.airTime <= 0.0f) {
          float d = c.rayGap[i] - c.gapWas[i];
          steps += std::fabs(d);

          if (speed > 2.0f && (d > 0.06f || d < -0.08f)) {
            float into = d > 0.0f ? speed * std::min(1.0f, d / 0.25f) : 0.6f * speed * std::min(1.0f, -d / 0.30f);
            VrVector3 at = toWorld(fr, v3(c.wheelLocal[i].x, c.wheelLocal[i].y, 0.0f));
            impactEvent(k, ImpactKerb, into, c.groundCol[i], c.groundLayer[i], -1, at, 0x100 + k * 4 + i);
          }
        }

        c.gapWas[i] = c.rayGap[i];
        c.gapKnown[i] = known;
      }

      float rough = std::min(steps / std::max(dt, 1e-3f), 3.0f);
      c.rough += (rough - c.rough) * (1.0f - std::exp(-dt / 0.15f));
    }

    // ---- actors hit (the Warthog's stage A1 code of ours, for this car: on the main loop, damage, PushActorAway from the player in it,
    // the ragdoll thrown when dynamic) ----
    struct Cool { uintptr_t actor = 0; double until = 0.0; };
    Cool     g_cool[16];
    uint32_t g_ramIds = 0, g_ramLogs = 0;
    using GetBodyFn  = uintptr_t (__fastcall*)(uintptr_t collision, void* unused);
    using ActivateFn = void (__fastcall*)(uintptr_t body, void* unused);
    struct Throw { uintptr_t actor = 0; uint32_t form = 0; VrVector3 v; float left = 0.0f; uint32_t id = 0; };
    Throw g_throws[8];
    std::atomic<int>  g_throwPending { 0 };
    std::atomic<bool> g_throwQueued { false };
    double g_throwTickAt = 0.0;

    constexpr const char* RamText =
      "ref rWho\nfloat wqF\nfloat wqD\nfloat wqC\nfloat wqE\n"
      "Begin Function { rWho, wqF, wqD, wqC, wqE }\n"
      "if rWho.GetDead\nSetFunctionValue 2\nreturn\nendif\n"
      "if rWho.GetIsRagdolled\nSetFunctionValue 3\nreturn\nendif\n"
      "if rWho.GetPlayerTeammate\nplayer.PushActorAway rWho wqF\nSetFunctionValue 5\nreturn\nendif\n"
      "if wqD > 0\nif rWho.GetAV Health <= wqD\nrWho.Kill player\nelse\nrWho.DamageAV Health wqD\nendif\nendif\n"   // 06/12: a lethal hit credited to the player
      "if rWho.GetDead\nSetFunctionValue 4\nreturn\nendif\n"
      "player.PushActorAway rWho wqF\n"
      "SetFunctionValue 1\nEnd\n";

    bool listed(uintptr_t actor) {
      if (!actor || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return false;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (!actors || end > 4096 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t)))
        return false;

      for (uint32_t i = 0; i < end; i++)
        if (actors[i] == actor)
          return true;

      return false;
    }

    uintptr_t movingBody(uintptr_t node) {
      uintptr_t collision = rd<uintptr_t>(node, VrGame::ObjectCollision);
      uintptr_t bhk = collision ? reinterpret_cast<GetBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
      uintptr_t body = bhk ? rd<uintptr_t>(bhk, VrGame::RefObjectHavok) : 0;
      uint8_t motion = body ? rd<uint8_t>(body, VrGame::BodyMotionType) : 0;
      return body && motion != VrGame::MotionKeyframed && motion != VrGame::MotionFixed ? body : 0;
    }

    void bodiesOf(uintptr_t node, uint32_t depth, uintptr_t* bodies, uint32_t& count) {
      if (!node || depth > 40 || count >= 32)
        return;

      if (uintptr_t body = movingBody(node))
        bodies[count++] = body;

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = rd<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t childCount = rd<uint16_t>(asNode, VrGame::NodeChildCount);

      if (!children || childCount > 512 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(children), childCount * sizeof(uintptr_t)))
        return;

      for (uint16_t i = 0; i < childCount; i++)
        bodiesOf(children[i], depth + 1, bodies, count);
    }

    uint32_t throwBodies(uintptr_t actor, const VrVector3& mps, bool apply) {
      if (!VrGameMemory::readable(VrGame::HavokScale, sizeof(float)))
        return 0;

      float k = U * *reinterpret_cast<const float*>(VrGame::HavokScale);
      uintptr_t bodies[32] = { };
      uint32_t count = 0;
      bodiesOf(ref3D(actor), 0, bodies, count);

      if (!apply)
        return count;

      for (uint32_t i = 0; i < count; i++) {
        if (!VrGameMemory::readable(bodies[i] + VrGame::BodyLinearVelocity, 16))
          continue;

        alignas(16) float value[4];
        std::memcpy(value, reinterpret_cast<void*>(bodies[i] + VrGame::BodyLinearVelocity), sizeof(value));
        value[0] = mps.x * k;
        value[1] = mps.y * k;
        value[2] = mps.z * k;
        std::memcpy(reinterpret_cast<void*>(bodies[i] + VrGame::BodyLinearVelocity), value, sizeof(value));
        reinterpret_cast<ActivateFn>(VrGame::EntityActivate)(bodies[i], nullptr);
      }

      return count;
    }

    void throwTick() {
      g_throwQueued = false;
      double now = clockNow();
      float dt = float(std::clamp(now - g_throwTickAt, 0.0, 0.1));
      g_throwTickAt = now;
      int pending = 0;

      for (Throw& t : g_throws) {
        if (!t.actor)
          continue;

        if (!listed(t.actor) || !refLive(t.actor, t.form)) {
          t = Throw();
          continue;
        }

        uint32_t n = throwBodies(t.actor, t.v, false);

        if (n >= 3) {
          throwBodies(t.actor, t.v, true);
          Logger::info(str::format("VR: Own car hit #", t.id, ": his ragdoll thrown (", n, " bodies) at ", vrLength(t.v), " m/s, ", 0.6f - t.left, " s after the push"));
          t = Throw();
          continue;
        }

        t.left -= dt;

        if (t.left <= 0.0f) {
          Logger::info(str::format("VR: Own car hit #", t.id, ": no dynamic ragdoll within 0.6 s (", n, " moving bodies): only the game's push"));
          t = Throw();
          continue;
        }

        pending++;
      }

      g_throwPending = pending;
    }

    // 06/12 (combate; painel 'explosao-sem-xp': kills by the tank's blast gave no XP). PROVEN in the game's code (FalloutNV.mem): Actor::Kill
    // (0x0089D900) gives the kill's XP only if ExperiencePoints::CheckDamageThreshold (0x00670700) passes: the damage the PLAYER did to him,
    // kept in his process (LowProcess +0xAC, read through the process vtable +0x730 = 0x009B88C0), over his base health, above
    // iXPDeathRewardHealthThreshold (40 % at run time). The game adds to it only in LowProcess::ModTrackedDamage (0x009134C0, __thiscall
    // (aggressor, amount), ret 8: the player or a teammate). Our blast / ram damage is the hit script's DamageAV (no aggressor): never
    // counted, so 'Kill player' found 0 % and gave nothing. d3d9.vrBlastCreditsPlayer: before the script our damage (up to his health) is
    // added there as the player's, as the game's own hit would; log 'VR: Own car hit #N: credited to the player ...' and the player's XP
    bool     g_blastCredit = true;
    uint32_t g_creditLogs = 0;
    using AvFloatFn       = float (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);
    using TrackedGetFn    = float (__fastcall*)(uintptr_t process, void* unused);
    using ModTrackedFn    = void  (__fastcall*)(uintptr_t process, void* unused, uintptr_t aggressor, float amount);
    constexpr uintptr_t ModTrackedDamage = 0x009134C0;
    constexpr uintptr_t TrackedDamageSlot = 0x730;
    constexpr uint32_t  AvExperience = 0x18;

    float avOf(uintptr_t actor, uintptr_t slot, uint32_t index) {
      uintptr_t owner = actor + VrGame::ActorValueOwnerBase;
      uintptr_t vt = VrGameMemory::readable(owner, 4) ? rd<uintptr_t>(owner, 0) : 0;

      if (!vt || !VrGameMemory::readable(vt + slot, 4))
        return -1.0f;

      return reinterpret_cast<AvFloatFn>(rd<uintptr_t>(vt, slot))(owner, nullptr, index);
    }

    float trackedOf(uintptr_t process) {
      uintptr_t vt = process && VrGameMemory::readable(process, 4) ? rd<uintptr_t>(process, 0) : 0;

      if (!vt || !VrGameMemory::readable(vt + TrackedDamageSlot, 4))
        return -1.0f;

      return reinterpret_cast<TrackedGetFn>(rd<uintptr_t>(vt, TrackedDamageSlot))(process, nullptr);
    }

    void hitOnMainLoop(uintptr_t actor, uint32_t form, float force, float damage, VrVector3 throwV, uint32_t id) {
      if (!listed(actor) || !refLive(actor, form)) {
        Logger::info(str::format("VR: Own car hit #", id, ": he was no longer in the high process on the main loop"));
        return;
      }

      // 06/12 (d3d9.vrBlastCreditsPlayer): our damage counted as the player's (see g_blastCredit)
      std::string credit;
      uintptr_t self = player();
      float xpBefore = -1.0f;

      if (g_blastCredit && damage > 0.0f && self) {
        uintptr_t process = VrGameMemory::readable(actor + VrGame::ActorProcess, 4) ? rd<uintptr_t>(actor, VrGame::ActorProcess) : 0;
        bool teammate = VrGameMemory::readable(actor + 0x18D, 1) && rd<uint8_t>(actor, 0x18D) != 0;
        float health = avOf(actor, VrGame::AvOwnerFloatSlot, VrGame::AvHealth);
        float base   = avOf(actor, VrGame::AvOwnerBaseFloatSlot, VrGame::AvHealth);
        float before = trackedOf(process);

        if (process && !teammate && health > 0.0f && before >= 0.0f) {
          float amount = std::min(damage, health);
          reinterpret_cast<ModTrackedFn>(ModTrackedDamage)(process, nullptr, self, amount);
          float after = trackedOf(process);
          xpBefore = avOf(self, VrGame::AvOwnerFloatSlot, AvExperience);

          if (g_creditLogs < 60)
            credit = str::format("; credited to the player: his damage from the player ", before, " -> ", after, " of base health ", base, " (",
              base > 0.0f ? int(after / base * 100.0f) : 100, " %; the game's kill XP needs over iXPDeathRewardHealthThreshold, 40 %) (d3d9.vrBlastCreditsPlayer)");
        } else if (g_creditLogs < 60) {
          credit = str::format("; NOT credited (", !process ? "no process" : teammate ? "a teammate" : health <= 0.0f ? "health 0" : "tracked damage not read", ")");
        }
      }

      double r = -1.0;
      bool ran = g_ramScript && vrNvseNumberRefNumbers(g_ramScript, reinterpret_cast<void*>(actor), force, damage, 0.0f, 0.0f, r);
      int code = ran ? int(r + 0.5) : -1;

      if (!credit.empty()) {
        g_creditLogs++;

        if (code == 4 && xpBefore >= 0.0f)
          credit += str::format("; the player's XP ", xpBefore, " -> ", avOf(self, VrGame::AvOwnerFloatSlot, AvExperience), " at his death");
      }
      const char* what = code == 5 ? "a teammate: pushed, no damage" : code == 1 ? "alive: damaged and pushed" : code == 2 ? "dead: his body thrown"
                       : code == 3 ? "already ragdolled: thrown" : code == 4 ? "killed by the hit: his body thrown" : "the script did not run";
      uint32_t bodies = 0;

      if (code == 2 || code == 3)
        bodies = throwBodies(actor, code == 2 ? throwV * 0.6f : throwV, true);

      if (code == 1 || code == 4 || code == 5) {
        for (Throw& t : g_throws) {
          if (!t.actor || t.actor == actor) {
            t = { actor, form, code == 5 ? throwV * 0.4f : throwV, 0.6f, id };
            g_throwPending++;
            break;
          }
        }
      }

      Logger::info(str::format("VR: Own car hit #", id, ": ", what, code == 2 || code == 3 ? str::format(" (", bodies, " bodies at once)") : std::string(), credit));
    }

    void ramFrame(Car& c, uint32_t k) {
      if (!g_ramOn)
        return;

      if (!g_ramTried) {
        g_ramTried = true;
        g_ramScript = vrNvseCompile(RamText);
        Logger::info(str::format("VR: Own car: the hit script ", g_ramScript ? "compiled" : "did NOT compile (no NPC hits)"));
      }

      if (g_throwPending > 0 && !g_throwQueued.exchange(true))
        vrNvseRunOnMainLoop([] { throwTick(); }, "our car's hit throws");

      float speed = flat(c.v);

      if (speed < 2.5f || !g_ramScript || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (!actors || end > 4096 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t)))
        return;

      const KindRow& row = g_kinds[k];
      Frame fr = frameOf(c);
      VrVector3 dir = v3(c.v.x / speed, c.v.y / speed, 0.0f), side = v3(dir.y, -dir.x, 0.0f);
      float hw = row.halfWidth * row.scale + 0.35f, fy = row.front * row.scale, ry = row.rear * row.scale;
      float lead = speed * 0.12f + 0.4f;
      uintptr_t self = player();
      double now = clockNow();
      uint32_t hits = 0;

      for (uint32_t i = 0; i < end && hits < 4; i++) {
        uintptr_t actor = actors[i];

        // 30/11 later: a follower riding in a seat is never hit
        if (!actor || actor == self || isRider(actor) || !VrGameMemory::readable(actor + VrGame::RefLocation, sizeof(VrVector3)))
          continue;

        // 02/12 (log e84c: 'Own car hit #1: form ff001424', the buggy's own collision box): only characters (ACHR 0x3B / ACRE 0x3C), never
        // one of our cars' boxes
        uint8_t type = rd<uint8_t>(actor, 0x04);
        uint32_t who = rd<uint32_t>(actor, VrGame::FormId);
        bool ownBox = false;

        for (uint32_t b = 1; b < KindCount; b++)
          ownBox = ownBox || (g_cars[b].colForm && who == g_cars[b].colForm);

        if ((type != 0x3B && type != 0x3C) || ownBox) {
          static uint32_t skipped = 0;

          if (skipped++ < 20)
            Logger::info(str::format("VR: Own car: the hit check passed over form ", std::hex, who, " (type 0x", uint32_t(type), std::dec,
              ownBox ? ", one of our cars' collision boxes" : ", not a character", ") in the process list (#", skipped, ")"));

          continue;
        }

        VrVector3 rel = rd<VrVector3>(actor, VrGame::RefLocation) * (1.0f / U) - c.p;

        if (rel.z < -1.5f || rel.z > 2.0f)
          continue;

        // in the car's box (its own frame), grown by the travel of 0.12 s along the way it moves
        float lx = vrDot(rel, fr.rl), ly = vrDot(rel, fr.fl);
        float ahead = vrDot(rel, dir);
        bool inBox = std::fabs(lx) < hw && ly < fy + 0.35f && ly > -ry - 0.35f;
        bool inLead = ahead > 0.0f && ahead < std::max(fy, ry) + lead && std::fabs(vrDot(rel, side)) < hw;

        if (!inBox && !inLead)
          continue;

        bool cooling = false;
        Cool* freeSlot = nullptr;

        for (Cool& cl : g_cool) {
          if (cl.actor == actor && now < cl.until)
            cooling = true;

          if (!freeSlot && (!cl.actor || now >= cl.until))
            freeSlot = &cl;
        }

        if (cooling)
          continue;

        if (vrNetIsPeerCharacter(actor))
          continue;

        if (freeSlot)
          *freeSlot = { actor, now + 1.5 };

        hits++;
        c.rams++;
        uint32_t id = ++g_ramIds;
        uint32_t form = rd<uint32_t>(actor, VrGame::FormId);
        float force = std::clamp(speed * g_ramForce, 4.0f, 150.0f);
        float over = std::max(0.0f, speed - 3.0f);
        float damage = std::clamp(over * over * g_ramDamage * row.ramShare, 0.0f, 2000.0f);
        float away = vrDot(rel, side) >= 0.0f ? 1.0f : -1.0f;
        VrVector3 throwV = dir * (speed * g_ramThrow) + side * (away * speed * 0.25f) + v3(0.0f, 0.0f, 2.0f + speed * 0.12f);
        // the car: a person's mass against its own (a few % of the speed, never a stop)
        float keep = 1.0f - std::clamp(80.0f / (row.tracked ? 50000.0f : 1100.0f), 0.0f, 0.15f);
        c.v.x *= keep;
        c.v.y *= keep;

        if (g_ramLogs++ < 300)
          Logger::info(str::format("VR: Own car hit #", id, ": form ", std::hex, form, std::dec, " ", ly, " m along / ", lx, " m across the ", row.name,
            " at ", speed, " m/s: force ", force, ", damage ", damage, ", throw ", vrLength(throwV), " m/s; the car keeps ", keep * 100.0f, " % of its speed"));

        // 04/12: the hit heard (the car's body and a body's fall, by the speed) and felt
        impactEvent(k, ImpactRunOver, speed, 0, 0, SurfFlesh, rd<VrVector3>(actor, VrGame::RefLocation) + v3(0.0f, 0.0f, 0.8f * U), actor);
        vrNvseRunOnMainLoop([actor, form, force, damage, throwV, id] { hitOnMainLoop(actor, form, force, damage, throwV, id); }, "our car's hit");
      }
    }

    // ---- boarding: what the ray from the hand / head meets of a car's box (its local frame), the free seat nearest it ----
    bool rayBox(const Car& c, uint32_t k, const VrVector3& from, const VrVector3& dir, float range, float& t, VrVector3& local) {
      const KindRow& row = g_kinds[k];
      Frame fr = frameOf(c);
      VrVector3 o = (from - fr.o) * (1.0f / U);
      VrVector3 lo = v3(vrDot(o, fr.r), vrDot(o, fr.f), vrDot(o, fr.u));
      VrVector3 ld = v3(vrDot(dir, fr.r), vrDot(dir, fr.f), vrDot(dir, fr.u));
      float lo3[3] = { lo.x, lo.y, lo.z }, ld3[3] = { ld.x, ld.y, ld.z };
      float mn[3] = { -row.halfWidth * row.scale, -row.rear * row.scale, 0.0f };
      float mx[3] = { row.halfWidth * row.scale, row.front * row.scale, row.height * row.scale + 0.3f };
      float t0 = 0.0f, t1 = range;

      for (int i = 0; i < 3; i++) {
        if (std::fabs(ld3[i]) < 1e-6f) {
          if (lo3[i] < mn[i] || lo3[i] > mx[i])
            return false;
          continue;
        }

        float a = (mn[i] - lo3[i]) / ld3[i], b = (mx[i] - lo3[i]) / ld3[i];

        if (a > b)
          std::swap(a, b);

        t0 = std::max(t0, a);
        t1 = std::min(t1, b);

        if (t0 > t1)
          return false;
      }

      t = t0;
      local = lo + ld * t0;
      return true;
    }

    bool pickSeat(const VrOwnCarInput& in, uint32_t& kind, int& seat, float& metres) {
      kind = 0;
      seat = -1;
      float bestT = 1e9f;
      VrVector3 bestLocal = { };

      for (uint32_t k = 1; k < KindCount; k++) {
        Car& c = g_cars[k];

        if (!c.ref || !c.root || !c.have || c.destroyed || c.delivery)
          continue;

        for (int source = 0; source < 2; source++) {
          VrVector3 from, dir;
          float range;

          if (source == 0) {
            if (!in.tracked[1])
              continue;
            from = in.hand[1];
            dir = unit(in.aim[1], v3(0, 1, 0));
            range = 6.0f;
          } else {
            if (!in.headKnown)
              continue;
            from = in.head;
            dir = unit(in.headForward, v3(0, 1, 0));
            range = 4.0f;
          }

          float t = 0.0f;
          VrVector3 local;

          if (rayBox(c, k, from, dir, range, t, local) && t < bestT) {
            bestT = t;
            bestLocal = local;
            kind = k;
          }
        }
      }

      if (!kind)
        return false;

      const KindRow& row = g_kinds[kind];
      float nearest = 1e9f;

      for (uint32_t s = 0; s < row.seatCount; s++) {
        VrVector3 d = g_cars[kind].seatLocal[s] - bestLocal;
        float dist = std::hypot(d.x, d.y);

        if (dist < nearest) {
          nearest = dist;
          seat = int(s);
        }
      }

      // 05/12 C (the test 052001: boarded into seat 1, the roof gun, where the ray met the turret): a tank is boarded at its driver's seat
      // (it drives and lays the main gun); B moves to the other
      if (g_kinds[kind].tank)
        seat = 0;

      metres = bestT;
      return seat >= 0;
    }

    VrVector3 seatWorld(const Car& c, int s) {
      s = std::clamp(s, 0, 5);
      VrVector3 local = c.seatLocal[s];
      int k = int(&c - g_cars);

      // 05/12 C: a tank's seat IN its hatch: the pelvis from the hatch's rim and the chosen height (not the game's head-out point)
      if (k > 0 && k < int(KindCount) && g_kinds[k].tank && uint32_t(s) < g_kinds[k].seatCount && g_kinds[k].seats[s].hatchZ > 0.0f)
        local.z = g_kinds[k].seats[s].hatchZ + (vrOwnTankSetting(8) == 1 ? 0.60f : 0.30f) - g_eyeAbove;

      // 05/12: a tank's turret seat turned with the turret about the hull's up through its middle
      if (k > 0 && k < int(KindCount) && g_kinds[k].tank && uint32_t(s) < g_kinds[k].seatCount && g_kinds[k].seats[s].turret) {
        float a = vrOwnTankTurretYaw(g_kinds[k].tank), cs = std::cos(a), sn = std::sin(a);
        local = v3(local.x * cs + local.y * sn, local.y * cs - local.x * sn, local.z);
      }

      return toWorld(frameOf(c), local);
    }

    // ---- getting out: beside the seat's door, on the ground ----
    bool exitSpot(const Car& c, uint32_t k, int s, VrVector3& out, std::string& how) {
      const KindRow& row = g_kinds[k];
      Frame fr = frameOf(c);
      VrVector3 seat = c.seatLocal[std::clamp(s, 0, 5)];
      float side = seat.x > 0.05f ? 1.0f : -1.0f;
      float hw = row.halfWidth * row.scale;
      VrVector3 tries[4] = {
        v3(side * (hw + 0.55f), seat.y, 0.0f), v3(-side * (hw + 0.55f), seat.y, 0.0f),
        v3(0.0f, -(row.rear * row.scale + 0.7f), 0.0f), v3(0.0f, row.front * row.scale + 0.7f, 0.0f) };
      const char* names[4] = { "its door's side", "the other side", "behind it", "in front of it" };
      VrVector3 chest = toWorld(fr, v3(seat.x, seat.y, seat.z + 0.5f));

      for (int i = 0; i < 4; i++) {
        VrVector3 spot = toWorld(fr, v3(tries[i].x, tries[i].y, 0.0f));
        VrVector3 high = v3(spot.x, spot.y, chest.z);
        Hit h;

        if (ray(chest, high, h) && h.hit)
          continue;

        Hit g;
        VrVector3 from = v3(spot.x, spot.y, chest.z + 0.3f * U), to = v3(spot.x, spot.y, fr.o.z - 3.0f * U);

        if (!ray(from, to, g) || !g.hit)
          continue;

        out = v3(spot.x, spot.y, g.point.z + 0.05f * U);
        how = names[i];
        return true;
      }

      return false;
    }

    // a seat's own floor (m, the model's) or the car's
    float seatFloorM(uint32_t k, int s) {
      const KindRow& row = g_kinds[k];

      // 05/12 C: a tank's hatch seat: the feet 0.45 m under its pelvis (inside the turret)
      if (row.tank && s >= 0 && uint32_t(s) < row.seatCount && row.seats[s].hatchZ > 0.0f)
        return row.seats[s].hatchZ + (vrOwnTankSetting(8) == 1 ? 0.60f : 0.30f) - g_eyeAbove - 0.45f;
      return s >= 0 && uint32_t(s) < row.seatCount && row.seats[s].floorM >= 0.0f ? row.seats[s].floorM : row.floorM;
    }

    // ---- 30/11 later: the horn (d3d9.vrOwnCarHorn; user: "a buzina", the Halo Warthog's horn.wav for his own use only): our plugin's SOUN
    // 'FNVVRCarroBuzina' (form A00, fx\FNVVR\Carro\horn.wav, looping), held while the driver holds the right stick's click (the
    // bullet time's button: taken from it in the seat), 3D over the front axle; a tap sounds 0.15 s at least ----
    constexpr const char* HornSound = "FNVVRCarroBuzina";
    constexpr const char* HornFormLow = "A00";
    constexpr uint8_t     TypeSound = 0x0D;
    const uint8_t* g_horn = nullptr;
    void*    g_hornFind = nullptr;
    uint32_t g_hornLooks = 0, g_hornPresses = 0;
    bool     g_hornWanted = false;

    const uint8_t* hornSound() {
      if (g_horn || g_hornLooks >= 3)
        return g_horn;

      g_hornLooks++;
      g_horn = vrFindGameSound(HornSound);
      const char* how = "by its editor id";

      if (!g_horn) {
        if (!g_hornFind)
          g_hornFind = vrNvseCompile(str::format("ref rWho\nref rS\nBegin Function { rWho }\nlet rS := GetFormFromMod \"", Plugin, "\" \"", HornFormLow,
            "\"\nif eval IsFormValid rS\nSetFunctionValue rS\nendif\nEnd\n").c_str());

        void* form = nullptr;
        uintptr_t self = player();

        if (g_hornFind && self && vrNvseForm(g_hornFind, reinterpret_cast<void*>(self), form) && form
         && rd<uint8_t>(reinterpret_cast<uintptr_t>(form), 0x04) == TypeSound) {
          g_horn = reinterpret_cast<const uint8_t*>(form);
          how = "by GetFormFromMod (its editor id was not found)";
        }
      }

      Logger::info(g_horn ? str::format("VR: Own car: the horn: ", Plugin, "'s SOUN ", HornSound, " found ", how, ", its file '", vrGameSoundFile(g_horn), "', ",
                                        vrGameSoundLoops(g_horn) ? "looping (held while the click is held)" : "NOT looping (once per press)")
                          : str::format("VR: Own car: the horn: SOUN ", HornSound, " (", Plugin, " ", HornFormLow, ") NOT found (try ", g_hornLooks,
                                        " of 3): the esp without it? no horn"));
      return g_horn;
    }

    void hornStop(const char* why) {
      if (g_hornId == -1)
        return;

      vrStopGameSound(g_hornId);
      g_hornId = -1;

      if (g_hornPresses <= 60)
        Logger::info(str::format("VR: Own car: the horn off (", why, ") after ", clockNow() - g_hornAt, " s"));
    }

    void hornFrame(const Car& c, uint32_t k, bool driver) {
      bool want = g_hornOn && driver && g_hornHeld;
      bool pressed = want && !g_hornWanted;
      g_hornWanted = want;
      VrVector3 at = toWorld(frameOf(c), v3(0.0f, c.wheelLocal[0].y, 0.7f));

      if (pressed && g_hornId == -1) {
        if (const uint8_t* sound = hornSound()) {
          g_hornId = vrPlayGameSound(sound, VrGame::SoundFlag3D, at, 1.0f, 1.0f);
          g_hornAt = clockNow();

          if (++g_hornPresses <= 60)
            Logger::info(str::format("VR: Own car: the horn ON (the ", g_kinds[k].name, "'s driver, right stick click; sound id ", g_hornId, ") at ",
              at.x, " ", at.y, " ", at.z));
        }
      } else if (want && g_hornId != -1) {
        soundSet(g_hornId, at, 1.0f, 1.0f);
      } else if (!want && g_hornId != -1 && clockNow() - g_hornAt > 0.15) {
        hornStop("the click let go");
      }
    }

    // ---- 30/11 later: the player's followers in the free seats (d3d9.vrOwnCarFollowers; user: the followers sit in our cars and ride
    // along, only the player drives). The Vertibird's passengers' way (vr_aircraft.cpp xreRiders*, approved 09/11, 864E10D06CC6), not a new
    // one: each restrained, its real reference parked 2000 units over its seat (SetPos every 0.2 s, on the main loop: never in the car's
    // hit box, no capsule against the player's), its ragdoll's collision objects kept off its 3D, and its drawn root placed on the seat
    // every frame on the car's drawn frame (tilt, speed, jumps and drops); a person in the game's chair sit (kNVSE ActivateAnim
    // dynamicidle_chairsit.kf, the Vertibird's: the pelvis 43 units over the root), its pelvis node then fitted onto the seat's pelvis
    // point in its first seconds (measured, logged). Never the driver's seat. Out with the player (A), or alone when dead / no longer a
    // teammate / disabled / gone: beside the car on the ground (its seat's door side, as the player's way out), else MoveTo the player.
    // Each one is marked in its JIP aux variable 'FNVVRCarroPassageiro' (saved with the game) and listed in fnvvr\own_car_riders.txt:
    // 3 s after every load each listed follower still restrained AND marked is let go and brought to the player (a save made seated) ----
    constexpr int      MostRiders = 4;
    constexpr float    RiderParkUp = 2000.0f;
    constexpr float    RiderParkEvery = 0.2f;
    constexpr uint8_t  TypeNpcRef = 0x3B, TypeCreatureRef = 0x3C;
    constexpr uintptr_t ActorTeammate = 0x18D;   // Actor::SetPlayerTeammate's byte (vr_net.cpp / vr_weapon_hand.cpp)
    constexpr const char* RiderAux = "FNVVRCarroPassageiro";

    struct Rider {
      uintptr_t ref = 0;
      uint32_t  form = 0;
      uint32_t  car = 0;
      int       seat = -1;
      bool      npc = false;
      bool      active = false;      // its start script said yes
      bool      posed = false;
      double    asked = 0.0, activeAt = 0.0;
      uintptr_t root = 0, pelvis = 0;
      std::vector<std::pair<uintptr_t, uintptr_t>> collisions;
      float     parkIn = 0.0f;
      VrVector3 fit = { };           // units, in the car's frame (right, forward, up)
      bool      fitSaid = false;
    };

    Rider g_riders[MostRiders];
    // what the main loop's jobs found: 0 nothing, 10 seated (not sitting), 11 seated sitting, 1 dead, 2 not a teammate, 3 disabled,
    // 4 gone, 5 the script did not run; a job of an older rider of the slot (gen) changes nothing
    std::atomic<int>      g_riderVerdict[MostRiders];
    std::atomic<uint32_t> g_riderGen[MostRiders];
    std::vector<uint32_t> g_riderRefused;   // not asked again this ride
    float    g_riderScanIn = 0.0f;
    bool     g_riderScriptsTried = false;
    void*    g_riderStart = nullptr;
    void*    g_riderPose = nullptr;
    void*    g_riderPark = nullptr;
    void*    g_riderEnd = nullptr;
    void*    g_riderMark = nullptr;
    void*    g_riderClean = nullptr;
    std::vector<uint32_t> g_riderIds;   // every follower ever seated by us (fnvvr\own_car_riders.txt)
    bool     g_riderIdsRead = false;
    bool     g_cleanupDue = true;

    const char* verdictText(int v) {
      return v == 1 ? "dead" : v == 2 ? "no longer a teammate (dismissed)" : v == 3 ? "disabled" : v == 4 ? "gone (no longer in the high process / its form changed)"
           : v == 5 ? "the script did not run" : "?";
    }

    bool riderScripts() {
      if (!g_riderScriptsTried) {
        g_riderScriptsTried = true;
        const std::string head = "ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nint iOk\nBegin Function { rWho, fA, fB, fC, fD }\n";
        const std::string check = "if rWho.GetDead\nSetFunctionValue 1\nreturn\nendif\nif rWho.GetDisabled\nSetFunctionValue 3\nreturn\nendif\n"
                                  "if rWho.GetPlayerTeammate == 0\nSetFunctionValue 2\nreturn\nendif\n";
        g_riderStart = vrNvseCompile((head + check + "rWho.SetRestrained 1\nrWho.ResetFallTime\nSetFunctionValue 10\nEnd\n").c_str());
        g_riderPark  = vrNvseCompile((head + check + "rWho.SetPos X fA\nrWho.SetPos Y fB\nrWho.SetPos Z fC\nrWho.ResetFallTime\nSetFunctionValue 20\nEnd\n").c_str());
        g_riderEnd   = vrNvseCompile((head + "rWho.SetRestrained 0\nif fD == 1\nrWho.SetPos X fA\nrWho.SetPos Y fB\nrWho.SetPos Z fC\nelse\nrWho.MoveTo player\n"
                                            "endif\nrWho.ResetFallTime\nSetFunctionValue 10\nEnd\n").c_str());
        // the Vertibird's sitting (kNVSE), apart: without it they ride standing
        g_riderPose  = vrNvseCompile((head +
          "if fA == 1\nlet iOk := rWho.ActivateAnim \"meshes\\characters\\_male\\idleanims\\dynamicidle_chairsit.kf\" 0 10 1 1 0.2\n"
          "else\nlet iOk := rWho.DeactivateAnim \"meshes\\characters\\_male\\idleanims\\dynamicidle_chairsit.kf\" 0.2\nendif\nSetFunctionValue 1\nEnd\n").c_str());
        // the mark (JIP), apart: without it the load's check has nothing to go by
        // 30/11 later (c724d6dcae94's log: both "did NOT compile"): JIP's names are AuxVarSetFlt / AuxVarGetFlt (as the P51's bounce
        // scripts in vr_aircraft.cpp, which compile), not ...Float
        g_riderMark  = vrNvseCompile((head + "rWho.AuxVarSetFlt \"" + RiderAux + "\" fA\nSetFunctionValue 1\nEnd\n").c_str());
        const std::string cleanTail = std::string("if eval rWho.AuxVarGetFlt \"") + RiderAux + "\" != 1\nSetFunctionValue 0\nreturn\nendif\n"
          "rWho.SetRestrained 0\nrWho.AuxVarSetFlt \"" + RiderAux + "\" 0\nrWho.MoveTo player\nrWho.ResetFallTime\nSetFunctionValue 1\nEnd\n";
        g_riderClean = vrNvseCompile((std::string("ref rWho\nBegin Function { rWho }\nif rWho.GetRestrained == 0\nSetFunctionValue 0\nreturn\nendif\n") + cleanTail).c_str());
        const char* cleanHow = "restrained AND marked";

        if (!g_riderClean) {
          // without GetRestrained: the mark alone (set only while we hold it)
          g_riderClean = vrNvseCompile((std::string("ref rWho\nBegin Function { rWho }\n") + cleanTail).c_str());
          cleanHow = "marked (GetRestrained did not compile)";
        }

        Logger::info(str::format("VR: Own car: the after-load check of the followers goes by: ", g_riderClean ? cleanHow : "nothing (it did NOT compile)"));
        Logger::info(str::format("VR: Own car: the followers' scripts: seat ", g_riderStart ? "ok" : "did NOT compile", ", keep ", g_riderPark ? "ok" : "did NOT compile",
          ", out ", g_riderEnd ? "ok" : "did NOT compile", ", sitting (kNVSE) ", g_riderPose ? "ok" : "did NOT compile (they ride standing)",
          ", mark (JIP aux) ", g_riderMark ? "ok" : "did NOT compile", ", after-load check ", g_riderClean ? "ok" : "did NOT compile"));
      }

      return g_riderStart && g_riderPark && g_riderEnd;
    }

    std::wstring riderFile() {
      std::wstring directory = vrModuleDirectory();
      return directory.empty() ? directory : directory + L"fnvvr\\own_car_riders.txt";
    }

    void readRiderIds() {
      if (g_riderIdsRead)
        return;

      g_riderIdsRead = true;
      std::wstring path = riderFile();
      HANDLE file = path.empty() ? INVALID_HANDLE_VALUE : CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (file == INVALID_HANDLE_VALUE)
        return;

      char buffer[2048] = { };
      DWORD got = 0;
      ReadFile(file, buffer, sizeof(buffer) - 1, &got, nullptr);
      CloseHandle(file);
      buffer[std::min<DWORD>(got, sizeof(buffer) - 1)] = 0;
      char* at = buffer;

      while (*at && g_riderIds.size() < 32) {
        char* end = nullptr;
        unsigned long id = std::strtoul(at, &end, 16);

        if (end == at)
          break;

        if (id && std::find(g_riderIds.begin(), g_riderIds.end(), uint32_t(id)) == g_riderIds.end())
          g_riderIds.push_back(uint32_t(id));

        at = end;

        while (*at == '\r' || *at == '\n' || *at == ' ')
          at++;
      }

      Logger::info(str::format("VR: Own car: ", g_riderIds.size(), " follower(s) ever seated in our cars listed (fnvvr\\own_car_riders.txt)"));
    }

    void noteRiderId(uint32_t id) {
      readRiderIds();

      if (std::find(g_riderIds.begin(), g_riderIds.end(), id) != g_riderIds.end())
        return;

      g_riderIds.push_back(id);

      if (g_riderIds.size() > 32)
        g_riderIds.erase(g_riderIds.begin());

      std::string text;

      for (uint32_t known : g_riderIds)
        text += str::format(std::hex, known, "\r\n");

      std::wstring path = riderFile();
      HANDLE file = path.empty() ? INVALID_HANDLE_VALUE : CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (file == INVALID_HANDLE_VALUE)
        return;

      DWORD wrote = 0;
      WriteFile(file, text.data(), DWORD(text.size()), &wrote, nullptr);
      CloseHandle(file);
    }

    bool isRider(uintptr_t actor) {
      for (const Rider& r : g_riders)
        if (r.ref && r.ref == actor)
          return true;

      return false;
    }

    int riderOfSeat(uint32_t k, int s) {
      for (int i = 0; i < MostRiders; i++)
        if (g_riders[i].ref && g_riders[i].car == k && g_riders[i].seat == s)
          return i;

      return -1;
    }

    // the seat's frame turned to its facing: the right, forward of the one sitting
    void seatAxes(const Frame& fr, float facingDegrees, VrVector3& right, VrVector3& forward) {
      float a = facingDegrees * D2R, ca = std::cos(a), sa = std::sin(a);
      forward = fr.f * ca + fr.r * sa;
      right   = fr.r * ca - fr.f * sa;
    }

    void riderRelease(int i, const char* why, bool place) {
      Rider& r = g_riders[i];

      if (!r.ref)
        return;

      bool valid = refLive(r.ref, r.form);
      std::string how = "nothing done (its form is gone)";

      if (valid) {
        // the ragdoll's objects back only on the same 3D (the Vertibird's xreRiderLet)
        if (r.root && ref3D(r.ref) == r.root) {
          for (const auto& kept : r.collisions)
            wr<uintptr_t>(kept.first, VrGame::ObjectCollision, kept.second);
        }

        if (r.active) {
          Car& c = g_cars[r.car];
          VrVector3 spot = { };
          std::string side;
          bool at = place && c.have && exitSpot(c, r.car, r.seat, spot, side);
          how = at ? str::format("put beside the car, ", side, " (", spot.x, " ", spot.y, " ", spot.z, ")") : std::string("brought to the player (MoveTo)");
          uintptr_t ref = r.ref;
          uint32_t form = r.form;
          bool posed = r.posed;
          vrNvseRunOnMainLoop([ref, form, posed, at, spot] {
            if (!refLive(ref, form))
              return;

            double v = 0.0;

            if (posed && g_riderPose)
              vrNvseNumberRefNumbers(g_riderPose, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v);

            bool ran = g_riderEnd && vrNvseNumberRefNumbers(g_riderEnd, reinterpret_cast<void*>(ref), spot.x, spot.y, spot.z, at ? 1.0f : 0.0f, v);

            if (g_riderMark)
              vrNvseNumberRefNumbers(g_riderMark, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v);

            if (!ran)
              Logger::warn(str::format("VR: Own car: follower ", std::hex, form, std::dec, ": the way-out script did NOT run (still restrained?)"));
          }, "a follower out of our car");
        } else {
          how = "not seated yet (nothing to undo)";
        }
      }

      Logger::info(str::format("VR: Own car: follower ", std::hex, r.form, std::dec, " out of the ", g_kinds[r.car].name, "'s seat ", r.seat, " (", why, "): ", how,
        r.active ? str::format("; rode ", clockNow() - r.activeAt, " s") : std::string()));
      r = Rider();
      g_riderGen[i]++;
      g_riderVerdict[i] = 0;
    }

    void ridersRelease(const char* why, bool place) {
      for (int i = 0; i < MostRiders; i++)
        if (g_riders[i].ref)
          riderRelease(i, why, place);
    }

    // the player's teammates near the car into its free seats (never the driver's, never the player's)
    void ridersScan(uint32_t k, const char* why) {
      if (!g_followersOn || !g_seatCar || g_seatCar != k || !riderScripts())
        return;

      const KindRow& row = g_kinds[k];
      Car& c = g_cars[k];
      int freeSeats[6];
      int freeCount = 0;

      for (uint32_t s = 0; s < row.seatCount; s++)
        if (int(s) != g_seatIndex && !row.seats[s].driver && riderOfSeat(k, int(s)) < 0)
          freeSeats[freeCount++] = int(s);

      if (!freeCount || !c.have || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (!actors || end > 4096 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t)))
        return;

      uintptr_t self = player();
      struct Near { uintptr_t actor; float metres; };
      Near found[16];
      int n = 0;
      std::string skipped;

      for (uint32_t i = 0; i < end && n < 16; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !VrGameMemory::readable(actor, ActorTeammate + 1) || isRider(actor))
          continue;

        uint8_t type = rd<uint8_t>(actor, 0x04);

        if ((type != TypeNpcRef && type != TypeCreatureRef) || !rd<uint8_t>(actor, ActorTeammate))
          continue;

        uint32_t form = rd<uint32_t>(actor, VrGame::FormId);

        if (std::find(g_riderRefused.begin(), g_riderRefused.end(), form) != g_riderRefused.end())
          continue;

        float metres = vrLength(rd<VrVector3>(actor, VrGame::RefLocation) - c.p * U) / U;

        if (metres > g_followerRange)
          continue;

        // never another player, a PvP bot, or a BT (TitanFallout's / BT-7274: its palms' or hatch's node)
        uintptr_t root = ref3D(actor);
        const char* no = vrNetIsPeerCharacter(actor) ? "another player" : vrNvcoopInPvp() ? "PvP" : vrTitanIsBtId(form) ? "BT"
                       : root && (vrFindGameObject(root, "##Palms", 32) || vrFindGameObject(root, "BT def_c_hatchTop", 32)) ? "BT (its model)" : nullptr;

        if (no) {
          g_riderRefused.push_back(form);
          skipped += str::format(skipped.empty() ? "" : ", ", std::hex, form, std::dec, " (", no, ")");
          continue;
        }

        found[n++] = { actor, metres };
      }

      std::sort(found, found + n, [] (const Near& a, const Near& b) { return a.metres < b.metres; });
      int seated = 0;

      for (int f = 0; f < n && seated < freeCount; f++) {
        int slot = -1;

        for (int i = 0; i < MostRiders && slot < 0; i++)
          if (!g_riders[i].ref)
            slot = i;

        if (slot < 0)
          break;

        Rider& r = g_riders[slot];
        r = Rider();
        r.ref = found[f].actor;
        r.form = rd<uint32_t>(r.ref, VrGame::FormId);
        r.car = k;
        r.seat = freeSeats[seated++];
        r.npc = rd<uint8_t>(r.ref, 0x04) == TypeNpcRef;
        r.asked = clockNow();
        uint32_t gen = ++g_riderGen[slot];
        g_riderVerdict[slot] = 0;
        noteRiderId(r.form);
        uintptr_t ref = r.ref;
        uint32_t form = r.form;
        bool npc = r.npc;
        Logger::info(str::format("VR: Own car: follower ", std::hex, form, std::dec, " (", npc ? "a person" : "a creature", ", ", found[f].metres,
          " m from the car) asked into the ", row.name, "'s seat ", r.seat, " (", why, ")"));
        vrNvseRunOnMainLoop([slot, gen, ref, form, npc] {
          if (g_riderGen[slot] != gen)
            return;

          if (!refLive(ref, form) || !listed(ref)) {
            g_riderVerdict[slot] = 4;
            return;
          }

          double v = -1.0;
          int code = vrNvseNumberRefNumbers(g_riderStart, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v) ? int(v + 0.5) : 5;

          if (code == 10) {
            double ignored = 0.0;

            if (g_riderMark)
              vrNvseNumberRefNumbers(g_riderMark, reinterpret_cast<void*>(ref), 1.0f, 0.0f, 0.0f, 0.0f, ignored);

            if (npc && g_riderPose && vrNvseNumberRefNumbers(g_riderPose, reinterpret_cast<void*>(ref), 1.0f, 0.0f, 0.0f, 0.0f, ignored))
              code = 11;
          }

          g_riderVerdict[slot] = code;
        }, "a follower into our car");
      }

      if (!skipped.empty())
        Logger::info(str::format("VR: Own car: teammates near the ", row.name, " that do not ride: ", skipped));
    }

    // once a frame with the player seated: the jobs' answers, the parking, the drawn followers on their seats
    void ridersFrame(float dt) {
      double now = clockNow();

      for (int i = 0; i < MostRiders; i++) {
        Rider& r = g_riders[i];

        if (!r.ref)
          continue;

        if (!refLive(r.ref, r.form)) {
          Logger::info(str::format("VR: Own car: follower ", std::hex, r.form, std::dec, "'s reference is gone (its form changed): forgotten, nothing touched"));
          r = Rider();
          g_riderGen[i]++;
          continue;
        }

        int v = g_riderVerdict[i].exchange(0);

        if (!r.active) {
          if (v == 10 || v == 11) {
            r.active = true;
            r.posed = v == 11;
            r.activeAt = now;
            r.parkIn = 0.0f;
            Logger::info(str::format("VR: Own car: follower ", std::hex, r.form, std::dec, " SEATED in the ", g_kinds[r.car].name, "'s seat ", r.seat,
              " (restrained, parked ", RiderParkUp / U, " m over it, drawn on it; ", r.posed ? "the chair sit asked" : r.npc ? "NOT sitting: kNVSE's ActivateAnim did not run"
              : "a creature: no chair sit", ")"));
          } else if (v != 0 || now - r.asked > 3.0) {
            Logger::info(str::format("VR: Own car: follower ", std::hex, r.form, std::dec, " NOT seated: ", v ? verdictText(v) : "no answer from the main loop in 3 s"));
            g_riderRefused.push_back(r.form);
            r = Rider();
            g_riderGen[i]++;
            continue;
          } else {
            continue;
          }
        } else if (v != 0 && v != 10 && v != 11) {
          g_riderRefused.push_back(r.form);
          riderRelease(i, verdictText(v), true);
          continue;
        }

        Car& c = g_cars[r.car];

        if (!c.have)
          continue;

        Frame fr = frameOf(c);
        const SeatRow& seat = g_kinds[r.car].seats[r.seat];
        VrVector3 seatAt = seatWorld(c, r.seat);

        // the real reference over the seat (on the main loop; its answer says when it died, was dismissed...)
        r.parkIn -= dt;

        if (r.parkIn <= 0.0f && g_riderPark) {
          r.parkIn = RiderParkEvery;
          uintptr_t ref = r.ref;
          uint32_t form = r.form, gen = g_riderGen[i];
          VrVector3 park = seatAt + v3(0.0f, 0.0f, RiderParkUp);
          vrNvseRunOnMainLoop([i, gen, ref, form, park] {
            if (g_riderGen[i] != gen)
              return;

            if (!refLive(ref, form)) {
              g_riderVerdict[i] = 4;
              return;
            }

            double v = -1.0;
            int code = vrNvseNumberRefNumbers(g_riderPark, reinterpret_cast<void*>(ref), park.x, park.y, park.z, 0.0f, v) ? int(v + 0.5) : 5;

            if (code != 20)
              g_riderVerdict[i] = code;
          }, "a follower kept over our car");
        }

        if (!c.root)
          continue;

        uintptr_t root = ref3D(r.ref);

        if (!root) {
          r.root = r.pelvis = 0;
          r.collisions.clear();
          continue;
        }

        if (root != r.root) {
          r.root = root;
          r.collisions.clear();
          vrVisitGameObjects(root, 32, [&r] (uintptr_t node, uint32_t) {
            uintptr_t collision = rd<uintptr_t>(node, VrGame::ObjectCollision);

            if (collision) {
              r.collisions.push_back({ node, collision });
              wr<uintptr_t>(node, VrGame::ObjectCollision, 0);
            }
          });
          r.pelvis = r.npc ? vrFindGameObject(root, "Bip01 Pelvis", 16) : 0;
          Logger::info(str::format("VR: Own car: follower ", std::hex, r.form, "'s 3D (root 0x", root, std::dec, "): ", r.collisions.size(),
            " collision object(s) kept off it while it rides, its pelvis node ", r.pelvis ? "found" : (r.npc ? "MISSING (no fit)" : "not looked for (a creature)")));
        }

        VrVector3 right, forward;
        seatAxes(fr, seat.facing, right, forward);
        const float m[9] = { right.x, forward.x, fr.u.x, right.y, forward.y, fr.u.y, right.z, forward.z, fr.u.z };
        float scale = rd<float>(root, VrGame::ObjectLocalScale);
        scale = scale > 0.05f && scale < 20.0f ? scale : 1.0f;
        // sitting: the chair sit's pelvis over the root; standing (a creature, or no sitting): the root on the cushion
        float down = r.posed ? g_riderSitDown * scale : seat.up * U;
        VrVector3 at = seatAt - fr.u * down + fr.r * r.fit.x + fr.f * r.fit.y + fr.u * r.fit.z;
        wr(root, VrGame::ObjectLocalRotation, m);
        wr(root, VrGame::ObjectLocalTranslation, at);
        updateNode(root);

        // its pelvis onto the seat's pelvis point while the sitting blends in (0.6 .. 2.6 s), then kept
        if (r.pelvis && r.posed && under(r.pelvis, root)) {
          double age = now - r.activeAt;

          if (age > 0.6 && age < 2.6) {
            VrVector3 e = seatAt - rd<VrVector3>(r.pelvis, VrGame::ObjectWorldTranslation);
            float k = std::min(1.0f, dt * 3.0f);
            const float most = 0.35f * U, mostUp = 0.25f * U;
            r.fit = v3(std::clamp(r.fit.x + vrDot(e, fr.r) * k, -most, most), std::clamp(r.fit.y + vrDot(e, fr.f) * k, -most, most),
                       std::clamp(r.fit.z + vrDot(e, fr.u) * k, -mostUp, mostUp));
          } else if (age >= 2.6 && !r.fitSaid) {
            r.fitSaid = true;
            VrVector3 pelvis = rd<VrVector3>(r.pelvis, VrGame::ObjectWorldTranslation);
            Logger::info(str::format("VR: Own car: follower ", std::hex, r.form, std::dec, " seat fit: the root moved ", r.fit.x / U * 100.0f, " cm right, ",
              r.fit.y / U * 100.0f, " cm forward, ", r.fit.z / U * 100.0f, " cm up (the car's axes; the sit's pelvis ", g_riderSitDown, " units over the root); its pelvis now ",
              vrLength(seatAt - pelvis) / U * 100.0f, " cm from the seat's point (", seatAt.x, " ", seatAt.y, " ", seatAt.z, ")"));
          }
        }
      }

      // more of them while the car stands (one who came later): every 3 s
      g_riderScanIn -= dt;

      if (g_seatCar && g_riderScanIn <= 0.0f) {
        g_riderScanIn = 3.0f;

        if (flat(g_cars[g_seatCar].v) < 2.0f)
          ridersScan(g_seatCar, "the car standing, a free seat");
      }
    }

    // 3 s after a load: every follower we ever seated that is still restrained AND marked by us (a save made while it rode) let go and
    // brought to the player
    uintptr_t actorById(uint32_t id) {
      static int ok = -1;
      constexpr uintptr_t LookupFormById = 0x004839C0;
      constexpr uint8_t   LookupPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0xC7, 0x45, 0xFC, 0x00, 0x00, 0x00, 0x00 };

      if (ok < 0)
        ok = VrGameMemory::matches(LookupFormById, LookupPrologue, sizeof(LookupPrologue)) ? 1 : 0;

      if (!ok || !id)
        return 0;

      uintptr_t form = reinterpret_cast<uintptr_t (__cdecl*)(uint32_t)>(LookupFormById)(id);

      if (!form || !VrGameMemory::readable(form, 0x10))
        return 0;

      uint8_t type = rd<uint8_t>(form, 0x04);
      return type == TypeNpcRef || type == TypeCreatureRef ? form : 0;
    }

    void cleanupFrame() {
      uintptr_t self = player();

      if (!g_cleanupDue || clockNow() - g_loadedAt < 3.0 || !self || !rd<uintptr_t>(self, RefCell))
        return;

      g_cleanupDue = false;
      readRiderIds();

      if (g_riderIds.empty() || !riderScripts() || !g_riderClean)
        return;

      std::vector<uint32_t> ids;

      for (uint32_t id : g_riderIds) {
        bool riding = false;

        for (const Rider& r : g_riders)
          riding = riding || (r.ref && r.form == id);

        if (!riding)
          ids.push_back(id);
      }

      vrNvseRunOnMainLoop([ids] {
        uint32_t found = 0, freed = 0;

        for (uint32_t id : ids) {
          uintptr_t actor = actorById(id);

          if (!actor)
            continue;

          found++;
          double v = 0.0;

          if (!vrNvseNumber(g_riderClean, reinterpret_cast<void*>(actor), v) || v < 0.5)
            continue;

          freed++;

          if (rd<uint8_t>(actor, 0x04) == TypeNpcRef && g_riderPose)
            vrNvseNumberRefNumbers(g_riderPose, reinterpret_cast<void*>(actor), 0.0f, 0.0f, 0.0f, 0.0f, v);

          Logger::warn(str::format("VR: Own car: after the load follower ", std::hex, id, std::dec,
            " was still held by our seat (restrained, marked): let go, its sitting ended, brought to the player"));
        }

        Logger::info(str::format("VR: Own car: after the load: ", ids.size(), " follower(s) we ever seated checked, ", found, " in the game, ", freed, " let go"));
      }, "our car's followers after a load");
    }

    // ---- 01/12 (user: "os carros estao sem fisica de colisao, eu consigo entrar dentro deles andando"; cdd5's box in the car's own NIF
    // was NOT where the car is: 'collision box checked ... NOT ours: layer 1 2.80222 m down' with the car never moved since the load, and
    // the Barbie car drawn glowing cyan with it): the collision is a SEPARATE invisible reference per car, a STAT of our plugin (0xA10 /
    // 0xA11, fnvvr-aviao\scripts\veiculos_colisao.py: a BSFadeNode with no geometry, a bhkRigidBodyT box at the car's DRAWN size, layer
    // ANIM_STATIC as the Halo Warthog's parked chassis, keyframed, mass 0), kept in the player's aux 'FNVVRCarroCol<n>'. Parked: placed on
    // the car (the console's SetPos / SetAngle by script) AND its Havok body set exactly there (hkpRigidBody::setPositionAndRotation
    // 0x00CA8860: the body of an ACTIVATOR / STAT reference is not moved by the game when the reference moves), its collision ON;
    // someone seated: its collision OFF (bhkWorldObject::EnableCollision 0x00C85D20, the no-collision bit 0x4000). All on the game's main
    // loop, once per boarding / parking (never toggled fast: the 20/11 ToggleObjectCollision recursion). Our own rays pass through it ----
    using EnableCollisionFn  = void (__fastcall*)(uintptr_t body, void* unused, char on);
    using SetPosRotFn        = void (__fastcall*)(uintptr_t hkBody, void* unused, const float* position, const float* rotation);
    constexpr uintptr_t EnableCollision = 0x00C85D20;
    constexpr uintptr_t SetPositionAndRotation = 0x00CA8860;
    constexpr uint8_t   EnableCollisionPrologue[] = { 0x8B, 0x51, 0x08, 0x85, 0xD2, 0x74, 0x0C, 0x8D, 0x42, 0x10, 0x85, 0xC0 };
    constexpr uint8_t   SetPosRotPrologue[] = { 0x8B, 0x54, 0x24, 0x08, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0xE0, 0x00, 0x00 };
    constexpr const char* ColFormLow[KindCount] = { "", "A10", "A11", "A10", "A11" };
    constexpr float     BoxBottom = 0.20f;   // m, as veiculos_colisao.py
    int   g_collisionOk = -1;
    void* g_colSpawn[KindCount] = { };
    // 02/12 (d3d9.vrOwnCarBoxRetryLimit)
    bool g_boxRetryLimit = true;
    bool  g_colTried[KindCount] = { };

    // the bhkRigidBody of a root's collision object (vr_npc_touch's chain: NiAVObject +0x1C -> bhkCollisionObject -> GetBody)
    uintptr_t carBody(uintptr_t root) {
      uintptr_t collision = root && VrGameMemory::readable(root + VrGame::ObjectCollision, 4) ? rd<uintptr_t>(root, VrGame::ObjectCollision) : 0;
      return collision ? reinterpret_cast<GetBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
    }

    bool ownCarCollidable(uintptr_t collidable) {
      if (!collidable)
        return false;

      for (uint32_t k = 1; k < KindCount; k++) {
        const Car& c = g_cars[k];

        if ((c.hkBody && collidable == c.hkBody + 0x10) || (c.colHk && collidable == c.colHk + 0x10))
          return true;
      }

      return false;
    }

    bool collisionReady() {
      if (g_collisionOk < 0) {
        g_collisionOk = VrGameMemory::matches(EnableCollision, EnableCollisionPrologue, sizeof(EnableCollisionPrologue))
                     && VrGameMemory::matches(SetPositionAndRotation, SetPosRotPrologue, sizeof(SetPosRotPrologue)) ? 1 : 0;
        Logger::info(g_collisionOk ? "VR: Own car: EnableCollision / hkpRigidBody::setPositionAndRotation found: each car's collision box placed on it parked"
                                   : "VR: Own car: EnableCollision / setPositionAndRotation NOT where they were found: no collision box");
      }

      return g_collisionOk == 1;
    }

    // 05/12 D (crash 05/12 20:17:56 in the Havok step, crash-0512-cfe112.md): our cars' boxes' Havok bodies listed in the log (the crash
    // record lists the bodies of a Havok crash: these pointers findable), and registered with the crash log (vrCrashHavokBody, slot = kind)
    void havokBodiesLine(const char* why) {
      std::string all;
      double now = clockNow();

      for (uint32_t k = 1; k < KindCount; k++) {
        Car& c = g_cars[k];
        uintptr_t hk = c.colHk;

        if (!hk && !c.colRef)
          continue;

        bool ok = hk && VrGameMemory::readable(hk, 0x100);
        all += str::format(all.empty() ? "" : "; ", g_kinds[k].name, ": box ref ", std::hex, c.colForm, " hkpRigidBody 0x", hk, " (collidable 0x", hk ? hk + 0x10 : 0,
          ")", std::dec, ok ? str::format(", motion type ", uint32_t(rd<uint8_t>(hk, VrGame::BodyMotionType)), ", filter 0x", std::hex, rd<uint32_t>(hk, 0x10 + 0x1C), std::dec,
          " (layer ", rd<uint32_t>(hk, 0x10 + 0x1C) & 0x7F, ", group 0x", std::hex, rd<uint32_t>(hk, 0x10 + 0x1C) >> 16, std::dec, "), in a world ", rd<uintptr_t>(hk, 0x08) ? "yes" : "no")
          : std::string(hk ? ", NOT readable" : ", no body"), ", collision ", c.collisionOn ? "on" : "off", c.boxRides ? " riding along" : "", ", moved ", c.colMoves,
          " time(s)", c.colMoves ? str::format(", the last ", now - c.colMovedAt, " s ago") : std::string());
        c.colHkSaid = hk;
        vrCrashHavokBody(k, hk, c.colForm, "an own car's collision box (vr_own_car.cpp)");
      }

      Logger::info(str::format("VR: Own car: FNVVR's Havok bodies (", why, "): ", all.empty() ? std::string("none") : all));
    }

    void compileCollision(uint32_t k) {
      if (g_colTried[k] || k == 0 || k >= KindCount)
        return;

      g_colTried[k] = true;
      std::string var = str::format("FNVVRCarroCol", k);
      g_colSpawn[k] = vrNvseCompile(str::format(
        "ref rWho\nref rB\nref rE\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
        "let rB := GetFormFromMod \"", pluginOf(k), "\" \"", ColFormLow[k], "\"\n"
        "if eval IsFormValid rB == 0\nreturn\nendif\n"
        "let rE := player.AuxVarGetRef \"", var, "\"\n"
        "if eval IsFormValid rE == 0\n"
        "let rE := player.PlaceAtMe rB 1\nrE.SetPersistent 1\nplayer.AuxVarSetRef \"", var, "\" rE\n"
        "endif\n"
        "rE.SetPos X fA\nrE.SetPos Y fB\nrE.SetPos Z fC\nrE.SetAngle X 0\nrE.SetAngle Y 0\nrE.SetAngle Z fD\n"
        "SetFunctionValue rE\nEnd\n").c_str());
      Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s collision reference script ", g_colSpawn[k] ? "compiled" : "did NOT compile",
        " (STAT ", pluginOf(k), " ", ColFormLow[k], ", kept in the player's aux '", var, "')"));
    }

    // 05/12 E (crash-0512-cfe112.md, 'Rodada 2/3 - receita': the box riding along is the first suspect of the two Havok crashes, unproven; a
    // FIXED body put somewhere new every frame by hkpRigidBody::setPositionAndRotation): d3d9.vrOwnCarRideBoxKeyframed (off by default) makes
    // the riding box KEYFRAMED (bhkRigidBody::SetMotionType 4, 0x00C8DD10) while it rides and moves it BY VELOCITY each game frame as the
    // hand spheres are (hkpRigidBody::setLinearVelocity 0x005616D0 / setAngularVelocity 0x00561800), a jump over 3 m only by a position set
    // with its collision off around it (EnableCollision 0 -> set -> 1); parked it is FIXED (5) again, set once where it stops
    bool g_boxKeyframed = false;
    using SetMotionTypeFn = bool (__fastcall*)(uintptr_t bhkBody, void* unused, int motion);
    using SetVelocityFn = void (__fastcall*)(uintptr_t hkBody, void* unused, const float* value);
    constexpr uintptr_t BhkSetMotionType = 0x00C8DD10;
    constexpr uint8_t   BhkSetMotionTypePrologue[] = { 0x53, 0x55, 0x8B, 0xE9, 0x57, 0x8B, 0x7D, 0x08 };
    int g_motionOk = -1;

    bool motionReady() {
      if (g_motionOk < 0) {
        g_motionOk = VrGameMemory::matches(BhkSetMotionType, BhkSetMotionTypePrologue, sizeof(BhkSetMotionTypePrologue))
                  && VrGameMemory::matches(VrGame::BodySetLinearVelocity, VrGame::BodySetVelocityPrologue, sizeof(VrGame::BodySetVelocityPrologue))
                  && VrGameMemory::matches(VrGame::BodySetAngularVelocity, VrGame::BodySetVelocityPrologue, sizeof(VrGame::BodySetVelocityPrologue)) ? 1 : 0;
        Logger::info(g_motionOk ? "VR: Own car: bhkRigidBody::SetMotionType and the velocity setters found (the keyframed riding box can be used)"
                                : "VR: Own car: bhkRigidBody::SetMotionType / the velocity setters NOT where they were found: the riding box stays as before");
      }

      return g_motionOk == 1;
    }

    // on the main loop: the box's motion type set (4 keyframed while riding, 5 fixed parked); logged with its collidable's quality after
    void boxMotion(uint32_t k, uintptr_t body, uintptr_t hk, int motion, const char* why) {
      Car& c = g_cars[k];

      if (!body || !hk || !motionReady() || rd<uint8_t>(hk, VrGame::BodyMotionType) == uint8_t(motion))
        return;

      uint8_t was = rd<uint8_t>(hk, VrGame::BodyMotionType);
      vrCrashHavokTouch("own car riding box: SetMotionType", c.colForm);
      vrCrashPhysicsBegin("bhkRigidBody::SetMotionType our car's riding box");
      bool ok = reinterpret_cast<SetMotionTypeFn>(BhkSetMotionType)(body, nullptr, motion);
      vrCrashPhysicsEnd();
      uintptr_t now = rd<uintptr_t>(body, VrGame::RefObjectHavok);
      c.colHk = now;
      vrCrashHavokBody(k, now, c.colForm, "own car riding box");
      vrCrashHavokBodyEvent(now, c.colForm, motion == 4 ? "riding box: motion type -> KEYFRAMED" : "riding box: motion type -> FIXED");
      Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s box motion type ", uint32_t(was), " -> ", uint32_t(rd<uint8_t>(now, VrGame::BodyMotionType)),
        " (asked ", motion, ok ? "" : ", the call said no", "; ", why, "), its collidable's quality ", int(rd<int8_t>(now, 0x2A)), ", hkpRigidBody 0x", std::hex, now,
        hk != now ? str::format(" (was 0x", hk, ")") : std::string(), std::dec, " (d3d9.vrOwnCarRideBoxKeyframed)"));
    }

    uint32_t playerControllerFilter();
    bool lifeMovingCol();

    // 05/12 E: the player's feet within a car's drawn shape grown by `margin` m (the car at `at` units, heading `yaw`)
    bool playerInShape(uint32_t k, const VrVector3& at, float yaw, float margin) {
      uintptr_t self = player();

      if (!self || k == 0 || k >= KindCount)
        return false;

      const KindRow& row = g_kinds[k];
      VrVector3 rel = (rd<VrVector3>(self, VrGame::RefLocation) - at) * (1.0f / U);
      float along = rel.x * std::sin(yaw) + rel.y * std::cos(yaw);
      float across = rel.x * std::cos(yaw) - rel.y * std::sin(yaw);
      return std::fabs(across) < row.halfWidth * row.scale + margin && along < row.front * row.scale + margin && along > -row.rear * row.scale - margin
          && rel.z > -1.0f && rel.z < row.height * row.scale + margin;
    }

    // on the main loop: the collision reference put on the car (at a pose given: the car's, or where a call brings it), its Havok body set
    // there, its collision on (or only switched off; `place`: placed even so). 02/12 (log e84c: the buggy DELIVERED by air and boarded at
    // once never had its box: no 'buggy's collision' line, no 'riding box', no 'HIT by'; 'Own car hit #1: form ff001424' = its box left
    // at its old spot): switched on while the player sits in this car it RIDES ALONG at once (his controller's system group, as
    // setBoxGroup), never against him; switched on with nobody seated: group 0, against everyone
    void collisionAt(uint32_t k, bool on, const char* why, VrVector3 at, float yaw, bool place) {
      Car& c = g_cars[k];

      if (!c.ref || !vrClimbEnsureLoop())
        return;

      compileCollision(k);

      if (!g_colSpawn[k])
        return;

      const KindRow& row = g_kinds[k];
      float offY = (row.front - row.rear) * 0.5f * row.scale, cz = (BoxBottom + row.height * row.scale) * 0.5f;
      uint32_t gen = g_clearGen, carForm = c.form;
      uintptr_t carRef = c.ref;
      vrNvseRunOnMainLoop([k, on, why, gen, at, yaw, offY, cz, carForm, carRef, place] {
        if (gen != g_clearGen || !refLive(carRef, carForm) || !collisionReady())
          return;

        Car& c = g_cars[k];
        float degrees = std::fmod(yaw / D2R, 360.0f);
        void* form = nullptr;
        // off: the reference left where it is (unless `place`); on: placed on the car first
        bool put = on || place;
        bool placed = put && vrNvseFormRefNumbers(g_colSpawn[k], reinterpret_cast<void*>(player()), at.x, at.y, at.z, degrees < 0.0f ? degrees + 360.0f : degrees, form) && form;

        if (put && !placed) {
          Logger::warn(str::format("VR: Own car: the ", g_kinds[k].name, "'s collision reference NOT placed (", why, "): its script gave no reference"));
          return;
        }

        if (placed) {
          c.colRef = reinterpret_cast<uintptr_t>(form);
          c.colForm = rd<uint32_t>(c.colRef, VrGame::FormId);
        }

        if (!c.colRef || !refLive(c.colRef, c.colForm))
          return;

        uintptr_t body = carBody(ref3D(c.colRef));
        uintptr_t hk = body ? rd<uintptr_t>(body, VrGame::RefObjectHavok) : 0;
        c.colHk = hk;
        vrCrashHavokBody(k, hk, c.colForm, "an own car's collision box (vr_own_car.cpp)");

        if (!hk) {
          c.colRetryIn = on ? 1.0f : 0.0f;
          Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s collision reference ", std::hex, c.colForm, std::dec, " has NO Havok body yet (",
            why, "; its 3D ", ref3D(c.colRef) ? "loaded" : "not loaded", ")", on ? ": tried again in 1 s (once the car itself is drawn)" : ""));
          return;
        }

        // 05/12 E: a keyframed box (it rode) stopped and made FIXED again before it is placed parked / switched
        if (rd<uint8_t>(hk, VrGame::BodyMotionType) == VrGame::MotionKeyframed && !(on && g_seatCar == k && g_boxKeyframed && lifeMovingCol())) {
          alignas(16) float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
          reinterpret_cast<SetVelocityFn>(VrGame::BodySetLinearVelocity)(hk, nullptr, zero);
          reinterpret_cast<SetVelocityFn>(VrGame::BodySetAngularVelocity)(hk, nullptr, zero);
          reinterpret_cast<EnableCollisionFn>(EnableCollision)(body, nullptr, 0);
          boxMotion(k, body, hk, 5, why);
          hk = c.colHk;

          if (!hk)
            return;
        }

        if (on) {
          // the body exactly on the car: position (Havok units) = the car's origin + its box's centre turned by the heading; rotation
          // about up by -heading (the car's forward = sin, cos)
          float hs = VrGameMemory::readable(VrGame::HavokScale, 4) ? *reinterpret_cast<const float*>(VrGame::HavokScale) : 0.142875f;
          float sy = std::sin(yaw), cy = std::cos(yaw);
          alignas(16) float pos[4] = { (at.x + sy * offY * U) * hs, (at.y + cy * offY * U) * hs, (at.z + cz * U) * hs, 0.0f };
          alignas(16) float rot[4] = { 0.0f, 0.0f, std::sin(-yaw * 0.5f), std::cos(-yaw * 0.5f) };
          char note[140];
          std::snprintf(note, sizeof(note), "setPositionAndRotation our car's collision %08X to %.1f %.1f %.1f (Havok)", c.colForm, pos[0], pos[1], pos[2]);
          vrCrashPhysicsBegin(note);
          reinterpret_cast<SetPosRotFn>(SetPositionAndRotation)(hk, nullptr, pos, rot);
          vrCrashPhysicsEnd();
        }

        // 02/12: the seated player's car: riding along (his group) or, without one / without the riding key, switched off
        bool switchOn = on, rides = false;
        uint32_t group = 0;

        if (on && g_seatCar == k) {
          group = lifeMovingCol() ? (playerControllerFilter() & 0xFFFF0000u) : 0u;
          rides = group != 0;
          switchOn = rides;
        }

        // 05/12 E (PROVEN, the crash session 052122: MARK #3 / #4 the player's feet at -256 84010, 1.6 m from the anti-air tank's origin
        // -370 84006, i.e. inside its 3.3 x 7.4 m shape; its box switched ON at L6509 between the two marks with him in it): never switched
        // on against everyone around the player standing in its shape (+0.4 m): kept off, switched on once he is out (boxWaitFrame)
        if (switchOn && !rides && playerInShape(k, at, yaw, 0.4f)) {
          switchOn = false;

          if (!c.colWaitPlayer)
            Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s box NOT switched on (", why, "): the player stands in its shape; on once he is out"));

          c.colWaitPlayer = true;
        } else if (switchOn) {
          c.colWaitPlayer = false;
        }

        if (switchOn)
          wr<uint32_t>(hk, 0x10 + 0x1C, (rd<uint32_t>(hk, 0x10 + 0x1C) & 0x0000FFFFu) | group);

        c.boxRides = rides;
        char note[120];
        std::snprintf(note, sizeof(note), "EnableCollision %d of our car's collision %08X", switchOn ? 1 : 0, c.colForm);
        vrCrashPhysicsBegin(note);
        reinterpret_cast<EnableCollisionFn>(EnableCollision)(body, nullptr, switchOn ? 1 : 0);
        vrCrashPhysicsEnd();
        c.collisionOn = switchOn;
        c.colRetryIn = 0.0f;
        c.colRetries = 0;
        vrCrashHavokBodyEvent(hk, c.colForm, switchOn ? (rides ? "riding box: collision ON riding along (boarded)" : "riding box: collision ON (parked / called)")
                                                    : "riding box: collision OFF");
        uint32_t filter = rd<uint32_t>(hk, 0x10 + 0x1C);
        VrVector3 hkAt = rd<VrVector3>(hk, VrGame::BodyPosition);
        float hs = VrGameMemory::readable(VrGame::HavokScale, 4) ? *reinterpret_cast<const float*>(VrGame::HavokScale) : 0.142875f;
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s collision ", switchOn ? "ON" : "OFF", rides ? " RIDING ALONG (the seated player's group, never against him)" : "",
          placed ? " and PLACED on the car" : "", " (", why, "): reference ", std::hex, c.colForm,
          ", its Havok body in a world ", rd<uintptr_t>(hk, 0x08) ? "yes" : "NO (bhkWorld::AddObjects 0x00C69E10 skips a 3D without a BSXFlags 'Havok' bit 2: veiculos_colisao.py of 01/12 later gives it one)", ", motion type ", std::dec, uint32_t(rd<uint8_t>(hk, VrGame::BodyMotionType)),
          ", at ", hkAt.x / hs, " ", hkAt.y / hs, " ", hkAt.z / hs, " (the car at ", at.x, " ", at.y, " ", at.z, "), filter 0x", std::hex, filter, std::dec,
          " (layer ", filter & 0x7F, filter & 0x4000 ? ", no-collision bit SET" : ", colliding", "), on the main loop"));

        if (switchOn && !rides) {
          c.boxDiagDone = false;
          c.diagIn = 0.5f;
        }

        // 05/12 D: listed at each boarding / parking and whenever the body is a new one
        if (g_seatCar == k || hk != c.colHkSaid)
          havokBodiesLine(why);
      }, "our car's collision");
    }

    void collisionJob(uint32_t k, bool on, const char* why) {
      Car& c = g_cars[k];

      if (!c.ref || !c.have)
        return;

      collisionAt(k, on, why, c.p * U, c.yaw, false);
    }

    void collisionOnMainLoop(uint32_t k, bool on, const char* why) {
      collisionJob(k, on, why);
    }

    // once a car is parked: a ray down onto it from over its roof, our own box included: where its collision really is
    void collisionDiag(uint32_t k) {
      Car& c = g_cars[k];

      if (!c.root || !c.colHk || c.boxDiagDone)
        return;

      c.boxDiagDone = true;
      const KindRow& row = g_kinds[k];
      Frame fr = frameOf(c);
      VrVector3 top = toWorld(fr, v3(0.0f, 0.0f, row.height * row.scale + 1.0f));
      VrVector3 under = toWorld(fr, v3(0.0f, 0.0f, -0.5f));
      Hit h;
      bool hit = rawRay(top, under, h) && h.hit;
      bool ours = hit && h.collidable == c.colHk + 0x10;
      float below = hit ? (top.z - h.point.z) / U : -1.0f;
      Logger::info(str::format("VR: Own car: the ", row.name, "'s collision box checked by a ray down from 1 m over its drawn roof: ",
        !hit ? std::string("nothing hit") : ours ? str::format("OURS hit ", below - 1.0f, " m under the drawn roof (", row.height * row.scale, " m high drawn; the box's top ",
        row.height * row.scale - (below - 1.0f), " m over the ground)") : str::format("NOT ours: layer ", h.layer, " ", below, " m down"),
        "; its filter 0x", std::hex, rd<uint32_t>(c.colHk, 0x10 + 0x1C), std::dec, ", collision ", c.collisionOn ? "on" : "off"));
    }

    // ---- 30/11 later: everything of ours let go: a load, the main menu, a new game, the player's death (Filthy's clear() on PreLoadGame,
    // ExitMenu, ExitGame). PROVEN needed: logs-3011 FalloutNV_d3d9-b28a-sessao2: the player died seated (5648), 'Game state: loading' (5778)
    // and in game again (5798) with 'the buggy's 3D unloaded WITH THE PLAYER IN IT' (5801) and 'MoveTo player' (5840): our seat was never
    // cleared (no 'Own car: a load' and no 'Warthog: a load' line in any log: the renderer's load block is not reached while loading) ----

    // ================================================================================================================================
    // 01/12 (user: "faca tudo isso"): the cars' life, each part behind its own key (vrOwnCarConfigureLife):
    //  - d3d9.vrOwnCarMovingCollision: the collision box rides with the car (setPositionAndRotation on the main loop each frame) while
    //    someone of ours is seated, its filter's system group made the seated player's character controller's: bhkCollisionFilter::
    //    IsCollisionEnabled 0x00C84740 (decomp staging\blk_00c80000_o2.cpp) gives FALSE for two filters of the same non-zero group unless
    //    both are bipeds (layers 8 / 29), and TRUE for a group 0 or another group (projectiles, other actors) by the layer table.
    //  - d3d9.vrOwnCarHealth (+ MaxHP): damage from projectiles hitting the box (Projectile::AddImpact 0x009BF5A0, its 5 callers redirected:
    //    Missile 0x009B89F7, Beam 0x0097956D, ContinuousBeam 0x009ABA21, Flame 0x009B3D82, Grenade 0x009B45DD; the target hkpCollidable
    //    compared with our box's) and from wall crashes; kept on the car reference in JIP aux floats (saved with the game).
    //  - d3d9.vrOwnCarWreck: at 0 HP a vanilla LargeExplosion (FalloutNV.esm 021204) on it, the occupants out (and hurt), a vanilla burnt
    //    hulk (Car01HulkBodyStatic 0225E8) left, the car and its box disabled; called again from the menu: new, for ReplaceCost caps.
    //  - d3d9.vrOwnCarHeal: slow heal while parked; the menu's call next to the car = service: repair for caps, refuel with Flamer Fuel.
    //  - d3d9.vrOwnCarFuel: the tank drains with throttle and speed; empty = no throttle.
    // ================================================================================================================================
    bool  g_lifeMovingCol = true, g_lifeHealth = true, g_lifeWreck = true, g_lifeHeal = true, g_lifeFuel = true;
    bool lifeMovingCol() { return g_lifeMovingCol; }
    float g_maxHp = 400.0f, g_fuelRate = 1.0f, g_healPerSecond = 0.5f, g_capsPerHp = 0.5f, g_fuelPerFlamer = 2.5f;
    int   g_replaceCost = 200;

    // 05/12: a row's own HP (the tanks'), else d3d9.vrOwnCarMaxHP
    float maxHpOf(uint32_t k) {
      return k < KindCount && g_kinds[k].maxHp > 0.0f ? g_kinds[k].maxHp : g_maxHp;
    }
    std::atomic<int> g_pendingHit[KindCount];        // HP x 10 from projectiles, per kind (any thread)
    std::atomic<int> g_pendingHits[KindCount];
    std::atomic<uint32_t> g_hitSite[KindCount];
    bool  g_hitsHooked = false;

    // the projectile's hit (thiscall on the Projectile: collidee, contact point, normal, the target hkpCollidable, key, material)
    using ProjectileHitFn = bool (__fastcall*)(void* projectile, void* unused, void* collidee, void* point, void* normal, uintptr_t collidable, int key, int material);
    constexpr uintptr_t ProjectileHit = 0x009BF5A0;

    int hitKindOf(uintptr_t collidable) {
      for (uint32_t k = 1; k < KindCount; k++) {
        const Car& c = g_cars[k];

        if (collidable && c.colHk && collidable == c.colHk + 0x10)
          return int(k);
      }

      return 0;
    }

    // 05/12 D: another of our cars' boxes, parked with its collision on (not riding along): a wall in g_wallPassCar's wall rays
    bool otherParkedBox(uintptr_t collidable) {
      int other = hitKindOf(collidable);

      if (!other || uint32_t(other) == g_wallPassCar || !g_cars[other].collisionOn || g_cars[other].boxRides)
        return false;

      static uint32_t said = 0;

      if (said++ < 20)
        Logger::info(str::format("VR: Own car: the ", g_kinds[g_wallPassCar].name, "'s wall ray met the parked ", g_kinds[other].name, "'s box: a wall (#", said, ")"));

      return true;
    }

    // 04/12 later (user: "e os PNEUS, da para furar?"): where each projectile met our box (Projectile::AddImpact's aContactPoint, a
    // NiPoint3 in the game's units, fnv-decomp projectile.cpp @fnv 0x009bf5a0), kept for the tyres (at most 8 per car between two frames)
    struct TyreShot { VrVector3 at; uint32_t site; };
    std::mutex g_tyreShotsLock;
    TyreShot   g_tyreShots[KindCount][8];
    uint32_t   g_tyreShotCount[KindCount] = { };
    bool       g_tyresOn = true;
    uint32_t   g_tyreHitsToBurst = 2;
    std::atomic<bool> g_tyreRepairAsk[KindCount];   // a repair asked (the main loop's service / replacement, the heal): tyreFrame does it

    template<uint32_t Site, int TenthHp>
    bool __fastcall projectileHitHook(void* projectile, void* unused, void* collidee, void* point, void* normal, uintptr_t collidable, int key, int material) {
      VrVector3 at = { };
      bool atKnown = point && VrGameMemory::readable(reinterpret_cast<uintptr_t>(point), sizeof(VrVector3));

      if (atKnown)
        std::memcpy(&at, point, sizeof(at));

      bool r = reinterpret_cast<ProjectileHitFn>(ProjectileHit)(projectile, unused, collidee, point, normal, collidable, key, material);
      // 05/12 D: the tanks' own rounds: where and on what each ended (only compared with the few kept; nothing written to the game)
      vrOwnTankProjectileHit(projectile, collidee, atKnown ? &at : nullptr, collidable,
        collidable && VrGameMemory::readable(collidable + 0x1C, 4) ? (rd<uint32_t>(collidable, 0x1C) & 0x7F) : 0xFFu, hitKindOf(collidable) != 0);

      // 05/12 E: one of the tanks' own rounds meeting our own box: never damage (vr_own_tank logs it)
      int hitK = hitKindOf(collidable);

      if (hitK && vrOwnTankOwnRound(projectile)) {
        // 05/12 E: one of our rounds on ANOTHER of our cars: a direct hit (vr_own_tank's shell / missile weight); on the one ridden: nothing
        if (uint32_t(hitK) != g_seatCar) {
          float heavy = vrOwnTankDirectHit(projectile);
          g_pendingHit[hitK] += int(heavy * 10.0f);
          g_pendingHits[hitK]++;
          Logger::info(str::format("VR: Own car: the ", g_kinds[hitK].name, " took a DIRECT hit of one of our tank's rounds: ", heavy, " HP"));
        }

        return r;
      }

      if (int k = hitK) {
        g_pendingHit[k] += TenthHp;
        g_pendingHits[k]++;
        g_hitSite[k] = Site;

        // 04/12 later: the bullets', the lasers' and the grenades' points for the tyres (flames and beams: never a tyre)
        if (g_tyresOn && atKnown && (Site == 0x009B89F7 || Site == 0x0097956D || Site == 0x009B45DD)) {
          std::lock_guard<std::mutex> lock(g_tyreShotsLock);

          if (g_tyreShotCount[k] < 8)
            g_tyreShots[k][g_tyreShotCount[k]++] = { at, Site };
        }
      }

      return r;
    }

    // ================================================================================================================================
    // 02/12 (user: "eu quero que ao atirar nesses carros mostre os tiros neles etc, igual nos carros que tem no jogo"): bullet holes on our
    // cars. PROVEN in the decomp and the exe: Projectile::SpawnCollisionEffects 0x009C20E0 (staging\blk_009c0000_od.cpp) takes the
    // impact by the hit shape's Havok material (bhkShape +0x10 & 0x1F, 0x006205A0; our boxes' NIF: 11 HEAVY_METAL = the weapon's metal
    // impact: sparks, sound), then casts the decal into the cell's Havok world and, for each surface of that material, asks
    // bhkUtilFunctions::GetNiAVObject 0x00C7FA90 (call at 0x009C2602) for the node to put it on; TESObjectREFR::FindReferenceFor3D +
    // BGSDecalManager::IsValidDecalImpact, then TESObjectCELL AddDecal type 1 -> BGSDecalManager::AddGeometryDecalRecurse 0x004A1A70: a
    // BSTempEffectSimpleDecal clipped from each NiTriShape under that node (BSShaderPPLightingProperty, not 'Decal'/'Bip01'/'FaceGen'
    // named), its geometry hung in a BGSDecalNode beside the shape with the shape's own transform (FinalizeGeometry): it moves with it.
    // Our box's node has no geometry (no decal ever): that call answers our car's own 3D for our boxes' collidables, so the holes go on
    // the visible car and ride with it. Behind d3d9.vrOwnCarBulletDecals. The box is the car's drawn size: a hole shows where the car's
    // surface is within the decal's depth of the box's face (the sides; the buggy's open frame less)
    // ================================================================================================================================
    using AvForCollidableFn = uintptr_t (__cdecl*)(uintptr_t collidable);
    constexpr uintptr_t AvForCollidable = 0x00C7FA90, DecalSurfaceSite = 0x009C2602;
    bool g_decalsOn = true, g_decalsHooked = false;
    std::atomic<uint32_t> g_decalSwaps[KindCount];
    std::atomic<uint32_t> g_decalMaterial[KindCount];
    std::atomic<uintptr_t> g_decalFrom[KindCount];

    const char* rttiOf(uintptr_t object) {
      uintptr_t table = VrGameMemory::readable(object, 4) ? rd<uintptr_t>(object, 0) : 0;
      uintptr_t fn = table && VrGameMemory::readable(table + 8, 4) ? rd<uintptr_t>(table, 8) : 0;

      if (!fn || !VrGameMemory::readable(fn, 4))
        return "?";

      uintptr_t rtti = reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(fn)(object, nullptr);
      const char* label = rtti && VrGameMemory::readable(rtti, 4) ? rd<const char*>(rtti, 0) : nullptr;
      return label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1) ? label : "?";
    }

    uintptr_t __cdecl decalSurfaceHook(uintptr_t collidable) {
      uintptr_t av = reinterpret_cast<AvForCollidableFn>(AvForCollidable)(collidable);
      int k = g_decalsOn ? hitKindOf(collidable) : 0;

      if (!k)
        return av;

      const Car& c = g_cars[k];
      uintptr_t root = c.root;

      if (!root || clockNow() - c.rootSeenAt > 0.5)
        return av;

      uintptr_t shape = VrGameMemory::readable(collidable, 4) ? rd<uintptr_t>(collidable, 0) : 0;
      uintptr_t bhk = shape && VrGameMemory::readable(shape + 8, 4) ? rd<uintptr_t>(shape, 8) : 0;
      g_decalMaterial[k] = bhk && VrGameMemory::readable(bhk + 0x10, 4) ? (rd<uint32_t>(bhk, 0x10) & 0x1F) : 0xFFu;
      g_decalFrom[k] = av;
      g_decalSwaps[k]++;
      return root;
    }

    void hookDecals() {
      if (g_decalsHooked || !g_decalsOn)
        return;

      g_decalsHooked = true;
      bool ok = VrGameMemory::redirectCall(DecalSurfaceSite, AvForCollidable, reinterpret_cast<const void*>(&decalSurfaceHook));
      Logger::info(str::format("VR: Own car: bullet holes on our cars ", ok ? "hooked" : "NOT hooked (another plugin there?)",
        ": Projectile::SpawnCollisionEffects' surface node (call 0x009C2602 -> bhkUtilFunctions::GetNiAVObject 0x00C7FA90) given as the car's own 3D for our boxes (d3d9.vrOwnCarBulletDecals)"));
    }

    // the shots' decals on the car now (BGSDecalNode objects under its 3D, each holding the holes of one shape)
    void decalCensus(uint32_t k) {
      Car& c = g_cars[k];
      uint32_t nodes = 0;

      vrVisitGameObjects(c.root, 8, [&] (uintptr_t object, uint32_t) {
        if (!std::strcmp(rttiOf(object), "BGSDecalNode"))
          nodes++;
      });

      Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s 3D now holds ", nodes, " BGSDecalNode(s) (the shots' holes on its shapes; ",
        c.decalNodesSaid, " before)", nodes > c.decalNodesSaid ? ": the hole(s) MADE on the car" : nodes ? "" : ": NO hole made (the car's surface farther than the decal's depth from the box's face there?)"));
      c.decalNodesSaid = nodes;
    }

    void hookProjectileHits() {
      if (g_hitsHooked)
        return;

      g_hitsHooked = true;
      struct Site { uintptr_t at; const void* hook; const char* what; };
      const Site sites[] = {
        { 0x009B89F7, reinterpret_cast<const void*>(&projectileHitHook<0x009B89F7, 80>), "MissileProjectile (bullets, 8 HP)" },
        { 0x0097956D, reinterpret_cast<const void*>(&projectileHitHook<0x0097956D, 80>), "BeamProjectile (lasers, 8 HP)" },
        { 0x009ABA21, reinterpret_cast<const void*>(&projectileHitHook<0x009ABA21, 10>), "ContinuousBeamProjectile (1 HP a contact)" },
        { 0x009B3D82, reinterpret_cast<const void*>(&projectileHitHook<0x009B3D82, 10>), "FlameProjectile (1 HP a contact)" },
        { 0x009B45DD, reinterpret_cast<const void*>(&projectileHitHook<0x009B45DD, 600>), "GrenadeProjectile (60 HP)" },
      };
      std::string said;

      for (const Site& s : sites) {
        bool ok = VrGameMemory::redirectCall(s.at, ProjectileHit, s.hook);
        said += str::format(said.empty() ? "" : ", ", s.what, ok ? " hooked" : " NOT hooked (another plugin there?)");
      }

      Logger::info(str::format("VR: Own car: projectile hits on our cars' boxes counted at Projectile::AddImpact's callers: ", said));
    }

    // ---- the state kept on the car reference (JIP aux floats: damage taken, fuel used, destroyed; 0 = new) ----
    void* g_stateRead = nullptr;
    void* g_stateWrite = nullptr;
    bool  g_stateTried = false;

    bool stateScripts() {
      if (!g_stateTried) {
        g_stateTried = true;
        g_stateRead = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let fA := rWho.AuxVarGetFlt \"FNVVRCarroDano\"\nlet fB := rWho.AuxVarGetFlt \"FNVVRCarroGasto\"\nlet fC := rWho.AuxVarGetFlt \"FNVVRCarroDestruido\"\n"
          "SetFunctionValue (fA + 10000 * fC + 100000 * fB)\nEnd\n");
        g_stateWrite = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "rWho.AuxVarSetFlt \"FNVVRCarroDano\" fA\nrWho.AuxVarSetFlt \"FNVVRCarroGasto\" fB\nrWho.AuxVarSetFlt \"FNVVRCarroDestruido\" fC\nSetFunctionValue 1\nEnd\n");
        Logger::info(str::format("VR: Own car: the cars' state on their references (JIP aux FNVVRCarroDano / Gasto / Destruido): read ",
          g_stateRead ? "ok" : "did NOT compile", ", write ", g_stateWrite ? "ok" : "did NOT compile"));
      }

      return g_stateRead && g_stateWrite;
    }

    void fxCleanOnMainLoop(uintptr_t ref);   // 04/12 later b: the effects a save kept on the car taken away

    void readState(uint32_t k) {
      Car& c = g_cars[k];

      if (!c.ref || !stateScripts() || !vrClimbEnsureLoop())
        return;

      uintptr_t ref = c.ref;
      uint32_t form = c.form, gen = g_clearGen;
      vrNvseRunOnMainLoop([k, ref, form, gen] {
        if (gen != g_clearGen || !refLive(ref, form))
          return;

        double v = 0.0;

        if (!vrNvseNumberRefNumbers(g_stateRead, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v))
          return;

        Car& c = g_cars[k];
        float fuel = float(std::floor(v / 100000.0));
        double rest = v - fuel * 100000.0;
        bool destroyed = rest >= 10000.0 - 0.5;
        c.damage = float(destroyed ? rest - 10000.0 : rest);
        c.fuelUsed = fuel;
        c.destroyed = destroyed;
        c.stateKnown = true;
        fxCleanOnMainLoop(ref);
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s state read from its reference: HP ", std::max(0.0f, maxHpOf(k) - c.damage), " of ", maxHpOf(k),
          ", fuel ", std::max(0.0f, 100.0f - c.fuelUsed), " %", destroyed ? ", DESTROYED (call it again from the menu)" : ""));
      }, "our car's state read");
    }

    void writeState(uint32_t k) {
      Car& c = g_cars[k];

      if (!c.ref || !c.stateKnown || !stateScripts() || !vrClimbEnsureLoop())
        return;

      uintptr_t ref = c.ref;
      uint32_t form = c.form, gen = g_clearGen;
      // 04/12 later b: destroyed written once the hulk is placed (a save during the wreck's flight keeps the car)
      float damage = c.damage, fuel = std::round(c.fuelUsed), destroyed = c.destroyed && !c.wreckPending ? 1.0f : 0.0f;
      c.stateDirty = false;
      vrNvseRunOnMainLoop([ref, form, gen, damage, fuel, destroyed] {
        if (gen != g_clearGen || !refLive(ref, form))
          return;

        double v = 0.0;
        vrNvseNumberRefNumbers(g_stateWrite, reinterpret_cast<void*>(ref), damage, fuel, destroyed, 0.0f, v);
      }, "our car's state written");
    }

    // ---- the player's character controller's collision filter (vr_climb.cpp: process +0x68 -> controller +0x138 -> its physics +0x594
    // -> body +0x08 -> filter +0x2C) ----
    uint32_t playerControllerFilter() {
      uintptr_t self = player();
      uintptr_t control = self ? controllerOf(self) : 0;
      uintptr_t physics = control && VrGameMemory::readable(control + 0x594, 4) ? rd<uintptr_t>(control, 0x594) : 0;
      uintptr_t body = physics && VrGameMemory::readable(physics + 0x08, 4) ? rd<uintptr_t>(physics, 0x08) : 0;
      return body && VrGameMemory::readable(body + 0x2C, 4) ? rd<uint32_t>(body, 0x2C) : 0;
    }

    // the box's group set (seated: the player's; parked: 0) and its filter applied (EnableCollision rewrites only the 0x4000 bit and
    // asks the world to update the entity's filter); on the main loop
    void setBoxGroup(uint32_t k, bool seated, const char* why) {
      Car& c = g_cars[k];

      if (!c.colRef || !vrClimbEnsureLoop())
        return;

      uint32_t gen = g_clearGen;
      vrNvseRunOnMainLoop([k, seated, why, gen] {
        Car& c = g_cars[k];

        if (gen != g_clearGen || !c.colRef || !refLive(c.colRef, c.colForm) || !collisionReady())
          return;

        uintptr_t body = carBody(ref3D(c.colRef));
        uintptr_t hk = body ? rd<uintptr_t>(body, VrGame::RefObjectHavok) : 0;

        if (!hk)
          return;

        uint32_t playerFilter = playerControllerFilter();
        uint32_t group = seated ? (playerFilter & 0xFFFF0000u) : 0;
        uint32_t filter = rd<uint32_t>(hk, 0x10 + 0x1C);

        if (seated && !group) {
          Logger::warn(str::format("VR: Own car: the ", g_kinds[k].name, "'s box NOT riding along (", why, "): the player's controller has no system group (filter 0x",
            std::hex, playerFilter, std::dec, "): it would push him; switched off instead"));
          reinterpret_cast<EnableCollisionFn>(EnableCollision)(body, nullptr, 0);
          c.collisionOn = false;
          c.boxRides = false;
          return;
        }

        wr<uint32_t>(hk, 0x10 + 0x1C, (filter & 0x0000FFFFu) | group);
        vrCrashHavokBodyEvent(hk, c.colForm, seated ? "riding box: group set (boarded)" : "riding box: group 0 (parked)");
        char note[120];
        std::snprintf(note, sizeof(note), "our car's box group 0x%X (EnableCollision 1)", group >> 16);
        vrCrashPhysicsBegin(note);
        reinterpret_cast<EnableCollisionFn>(EnableCollision)(body, nullptr, 1);
        vrCrashPhysicsEnd();
        c.collisionOn = true;
        c.boxRides = seated;
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s box ", seated ? "RIDES ALONG" : "PARKED", " (", why, "): its filter 0x", std::hex,
          rd<uint32_t>(hk, 0x10 + 0x1C), " (the player's controller 0x", playerFilter, std::dec, seated ? "; the same group: never against him, hit by bullets and others"
          : "; group 0: against everyone", ")"));
      }, "our car's box group");
    }

    // the riding box moved onto the car as drawn this frame (one job a frame at most, on the main loop)
    bool g_boxMoveQueued = false;


    void moveBoxFrame(uint32_t k) {
      Car& c = g_cars[k];

      if (!g_lifeMovingCol || !c.boxRides || !c.colRef || g_boxMoveQueued || !vrClimbEnsureLoop())
        return;

      const KindRow& row = g_kinds[k];
      Frame fr = frameOf(c);
      float offY = (row.front - row.rear) * 0.5f * row.scale, cz = (BoxBottom + row.height * row.scale) * 0.5f;
      VrVector3 centre = toWorld(fr, v3(0.0f, offY, cz));
      VrVector3 origin = toWorld(fr, v3(0.0f, 0.0f, 0.0f));
      float yaw = c.yaw;
      uint32_t gen = g_clearGen;
      g_boxMoveQueued = true;
      vrNvseRunOnMainLoop([k, centre, origin, yaw, gen] {
        g_boxMoveQueued = false;
        Car& c = g_cars[k];

        if (gen != g_clearGen || !c.colRef || !refLive(c.colRef, c.colForm) || !collisionReady())
          return;

        // 01/12 (PROVEN, fnvvr_crash.log 2026-12-01 12:44:34, 'STILL RUNNING: setPositionAndRotation our car's riding box', eip on the
        // stack 0x001AF9F0, edi the box reference FF001424 base A11; FalloutNV_d3d9.log just before: 'our car's reference re-filed from
        // cell 0xe19a7 to 0xe19a6' and 'the Barbie car's 3D unloaded', the game loading cells): only the car's reference followed it into
        // the new cell; the box reference stayed filed in the old one (its own position never changes: only its Havok body is moved), the
        // game let that cell go, the box's 3D and Havok body were freed, and the body cached at collision time (c.colHk) was called through
        // a freed vtable. Now: (1) the box reference is set on the car and re-filed into the car's cell whenever the car's cell differs,
        // as the car's own is; (2) the body is read again from the reference's 3D every frame, never the cached one, and used only while
        // it is in a Havok world
        uintptr_t carCell = c.ref ? rd<uintptr_t>(c.ref, RefCell) : 0;
        uintptr_t boxCell = rd<uintptr_t>(c.colRef, RefCell);

        if (carCell && boxCell != carCell) {
          static uint32_t refiledBox = 0;
          uint32_t was = boxCell ? rd<uint32_t>(boxCell, VrGame::FormId) : 0;

          if (setPosNow(c.colRef, origin)) {   // 02/12: the car's origin, as collisionJob places it (the NIF has the box's centre)
            setYawNow(c.colRef, yaw);
            refileCell(c.colRef);
            vrCrashHavokBodyEvent(c.colHk, c.colForm, "riding box: reference re-filed to the car's cell");
          }

          uintptr_t now = rd<uintptr_t>(c.colRef, RefCell);

          if (refiledBox++ < 40)
            Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s riding box reference set on the car and re-filed: cell 0x", std::hex, was,
              " -> 0x", now ? rd<uint32_t>(now, VrGame::FormId) : 0u, " (the car's 0x", rd<uint32_t>(carCell, VrGame::FormId), std::dec, "); its 3D ",
              ref3D(c.colRef) ? "kept" : "GONE", " (#", refiledBox, ")"));
        }

        uintptr_t body = carBody(ref3D(c.colRef));
        uintptr_t hk = body ? rd<uintptr_t>(body, VrGame::RefObjectHavok) : 0;

        if (hk != c.colHk) {
          static uint32_t changed = 0;

          if (changed++ < 40)
            Logger::warn(str::format("VR: Own car: the ", g_kinds[k].name, "'s riding box Havok body ", hk ? "CHANGED" : "GONE", " (its 3D ",
              ref3D(c.colRef) ? "loaded" : "not loaded", "): the cached one no longer used (#", changed, ")"));
          c.colHk = hk;
          havokBodiesLine("the riding box's body changed");
        }

        if (!hk || !rd<uintptr_t>(hk, 0x08))
          return;

        float hs = VrGameMemory::readable(VrGame::HavokScale, 4) ? *reinterpret_cast<const float*>(VrGame::HavokScale) : 0.142875f;
        alignas(16) float pos[4] = { centre.x * hs, centre.y * hs, centre.z * hs, 0.0f };
        alignas(16) float rot[4] = { 0.0f, 0.0f, std::sin(-yaw * 0.5f), std::cos(-yaw * 0.5f) };

        // 05/12 E (d3d9.vrOwnCarRideBoxKeyframed): keyframed, moved by velocity toward where the car is drawn (the game integrates it this
        // frame); a jump over 3 m: its collision off, set there, on again
        if (g_boxKeyframed && motionReady()) {
          uintptr_t bodyNow = carBody(ref3D(c.colRef));

          if (rd<uint8_t>(hk, VrGame::BodyMotionType) != VrGame::MotionKeyframed)
            boxMotion(k, bodyNow, hk, VrGame::MotionKeyframed, "riding along");

          hk = c.colHk;

          if (!hk || rd<uint8_t>(hk, VrGame::BodyMotionType) != VrGame::MotionKeyframed)
            return;

          VrVector3 at = rd<VrVector3>(hk, VrGame::BodyPosition);
          VrVector3 want = v3(pos[0], pos[1], pos[2]);
          float gap = vrLength(want - at) / hs / U;
          double nowT = clockNow();
          float step = std::clamp(float(nowT - c.colMovedAt), 0.008f, 0.1f);
          c.colMovedAt = nowT;
          c.colMoves++;

          if (gap > 3.0f) {
            reinterpret_cast<EnableCollisionFn>(EnableCollision)(bodyNow, nullptr, 0);
            vrCrashPhysicsBegin("setPositionAndRotation our car's keyframed box (a jump)");
            reinterpret_cast<SetPosRotFn>(SetPositionAndRotation)(hk, nullptr, pos, rot);
            vrCrashPhysicsEnd();
            reinterpret_cast<EnableCollisionFn>(EnableCollision)(bodyNow, nullptr, 1);
            vrCrashHavokBodyEvent(hk, c.colForm, "riding box: keyframed jump (collision off, set, on)");
            Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s keyframed box JUMPED ", gap, " m (collision off around it)"));
          } else {
            alignas(16) float lin[4] = { (want.x - at.x) / step, (want.y - at.y) / step, (want.z - at.z) / step, 0.0f };
            alignas(16) float ang[4] = { 0.0f, 0.0f, -c.yawRate, 0.0f };
            reinterpret_cast<SetVelocityFn>(VrGame::BodySetLinearVelocity)(hk, nullptr, lin);
            reinterpret_cast<SetVelocityFn>(VrGame::BodySetAngularVelocity)(hk, nullptr, ang);
          }

          if (c.colMoves % 300 == 1)
            Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s keyframed box ", gap * 100.0f, " cm from the car as drawn (moved by velocity ", c.colMoves, " times)"));

          vrCrashHavokBody(k, hk, c.colForm, "own car riding box");
          return;
        }

        vrCrashPhysicsBegin("setPositionAndRotation our car's riding box");
        reinterpret_cast<SetPosRotFn>(SetPositionAndRotation)(hk, nullptr, pos, rot);
        vrCrashPhysicsEnd();
        c.colMoves++;
        c.colMovedAt = clockNow();
        vrCrashHavokBody(k, hk, c.colForm, "an own car's riding box, moved (vr_own_car.cpp)");
      }, "our car's box moved with it");
    }

    // ---- 0 HP: the explosion, the occupants out, the hulk, the car and its box off (on the main loop) ----
    void* g_wreckScript = nullptr;
    bool  g_wreckTried = false;
    void leave(const char* why, bool place);

    void destroyCar(uint32_t k, const char* why) {
      Car& c = g_cars[k];

      if (c.destroyed || !c.ref)
        return;

      c.destroyed = true;
      bool seated = g_seatCar == k;
      Logger::warn(str::format("VR: Own car: the ", g_kinds[k].name, " DESTROYED (", why, "; damage ", c.damage, " of ", maxHpOf(k), ")", seated ? ": the player thrown out, hurt" : ""));

      if (seated) {
        g_clearGen++;
        leave("the car was destroyed", true);
      }

      // 04/12 later b (user: "veja tudo que for relevante"; d3d9.vrOwnCarWreckFlight / WreckExplosion): the explosion at once where the car
      // is drawn, the car thrown up and turning in our physics, the hulk placed where it comes down 1.5 s later (wreckFrame); without the
      // flight the hulk at once, as before
      if (!g_wreckTried) {
        g_wreckTried = true;
        const char* hex = g_wreckExplosion == 1 ? "07044A" : "021204";
        g_wreckScript = vrNvseCompile(str::format("ref rWho\nref rX\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let rX := GetFormFromMod \"FalloutNV.esm\" \"", hex, "\"\nif eval IsFormValid rX\nrWho.PlaceAtMe rX 1\nendif\n"
          "if fB > 0\nplayer.DamageAV Health fB\nendif\nSetFunctionValue 1\nEnd\n").c_str());
        Logger::info(str::format("VR: Own car: the wreck's explosion script (", g_wreckExplosion == 1 ? "VertibirdExplosion 07044A" : "LargeExplosion 021204", ") ",
          g_wreckScript ? "compiled" : "did NOT compile (no explosion)"));
      }

      uintptr_t ref = c.ref;
      uint32_t form = c.form;
      // 05/12 B: a tank's crew dies with it, as the game (d3d9.vrOwnTankCrewDies / the VR menu)
      float hurt = seated ? (g_kinds[k].tank && vrOwnTankSetting(4) == 1 ? 100000.0f : 40.0f) : 0.0f;
      VrVector3 at = c.p * U;
      float yaw = c.yaw;
      vrNvseRunOnMainLoop([ref, form, hurt, at, yaw] {
        if (!refLive(ref, form))
          return;

        if (setPosNow(ref, at))
          setYawNow(ref, yaw);

        double v = 0.0;

        if (g_wreckScript)
          vrNvseNumberRefNumbers(g_wreckScript, reinterpret_cast<void*>(ref), 0.0f, hurt, 0.0f, 0.0f, v);

        Logger::info(str::format("VR: Own car: the wreck's explosion at ", at.x, " ", at.y, " ", at.z));
      }, "our car's explosion");

      c.wreckPending = true;
      c.wreckLeft = g_wreckFlight && !g_kinds[k].tank ? 1.5f : g_kinds[k].tank ? 0.3f : 0.0f;

      if (g_wreckFlight && !g_kinds[k].tank) {   // 05/12 B: a 50 t tank is not thrown; its turret is (tankWreckFrame)
        c.v.x *= 0.7f;
        c.v.y *= 0.7f;
        c.v.z = std::max(c.v.z, 0.0f) + 4.5f;
        c.yawRate += (impactRandom() < 0.5f ? -1.0f : 1.0f) * (0.8f + impactRandom());
        c.settle = std::max(c.settle, 2.0f);
        c.asleep = false;
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s wreck THROWN: up 4.5 m/s, turning ", c.yawRate / D2R, " deg/s; its hulk where it lands in 1.5 s"));
      }
    }

    // each frame per car: projectile hits taken in, healing, saving
    void lifeFrame(uint32_t k, float dt, bool here) {
      Car& c = g_cars[k];

      if (!g_lifeHealth || !c.stateKnown)
        return;

      int tenth = g_pendingHit[k].exchange(0);
      int hits = g_pendingHits[k].exchange(0);

      if (tenth > 0 && !c.destroyed) {
        c.damage += tenth * 0.1f * g_kinds[k].hitShare;
        c.stateDirty = true;

        if (c.hitLogs++ < 80)
          Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " HIT by ", hits, " projectile(s) (the last at 0x", std::hex, uint32_t(g_hitSite[k]), std::dec,
            "): -", tenth * 0.1f * g_kinds[k].hitShare, " HP, now ", std::max(0.0f, maxHpOf(k) - c.damage), " of ", maxHpOf(k)));
      }

      if (g_lifeHeal && !here && c.asleep && c.damage > 0.0f && !c.destroyed) {
        c.damage = std::max(0.0f, c.damage - g_healPerSecond * dt);
        c.stateDirty = true;

        // 04/12 later (tyres): healed to full HP, the tyres too (asked: tyreFrame does it on this thread)
        if (c.damage <= 0.0f)
          g_tyreRepairAsk[k] = true;
      }

      if (g_lifeWreck && !c.destroyed && c.damage >= maxHpOf(k))
        destroyCar(k, "its HP at 0");

      c.stateWriteIn -= dt;

      if (c.stateDirty && c.stateWriteIn <= 0.0f) {
        c.stateWriteIn = 2.0f;
        writeState(k);
      }
    }

    // a wall hit: damage over 15 km/h into it
    void crashDamage(uint32_t k, float kmhInto) {
      Car& c = g_cars[k];

      if (!g_lifeHealth || !c.stateKnown || c.destroyed || kmhInto <= 15.0f)
        return;

      float d = (kmhInto - 15.0f) * 1.5f;
      c.damage += d;
      c.stateDirty = true;
      Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " CRASHED at ", kmhInto, " km/h into a wall: -", d, " HP, now ", std::max(0.0f, maxHpOf(k) - c.damage), " of ", maxHpOf(k)));
    }

    // ================================================================================================================================
    // 04/12 later (user: "e os PNEUS, da para furar?"; d3d9.vrOwnCarTyres, d3d9.vrOwnCarTyreHits): a bullet or a laser that meets our box
    // within the tyre's radius + 30 cm of a wheel's hub (the wheel's node, or the row's place) counts one hit on that tyre; TyreHits hits
    // burst it; a grenade that meets the box bursts every tyre within 1.5 m. A burst tyre: its corner rides on the rim (the ground taken
    // (1 - RimShare) x its radius lower: springs, chassis and drawn tilt follow, the tyre sinks into the road), its axle's grip x0.8, the
    // drive and brakes a tenth less, a drag of FlatDrag m/s2 and a pull toward its side. Heard: the burst (the game's steam burst + a tyre's
    // thump + the body's), then the rim: on hard ground a metal scrape and now and then sparks, on dirt the rubber flapping, quicker with
    // the speed; felt: a pulse at the burst, the rim in the rumble. Sound only for the sparks: the game's sparks NIF cloned onto our root is
    // not proven to animate (our node update passes no time), a diagnostic first. Repaired by the service (the menu's call next to the car),
    // a wreck's replacement, or the slow heal reaching full HP. Not saved with the game (a load: four good tyres)
    // ================================================================================================================================
    const char* const TyreNames[4] = { "FL", "FR", "RL", "RR" };
    GameSound g_tyreBurst = { "AMBHooverTrbnRmSteamOS", 0x157C84, nullptr, false };
    GameSound g_tyreThump = { "EMTTireWall", 0x14EFBB, nullptr, false };
    GameSound g_rimScrape = { "AMBRMetalScrape", 0x01C81D, nullptr, false };
    GameSound g_rimSparks = { "AMBVaultSpark", 0x16AECE, nullptr, false };
    uint32_t g_tyreBursts = 0, g_rimSounds = 0;

    const char* shotName(uint32_t site) {
      return site == 0x009B89F7 ? "a bullet" : site == 0x0097956D ? "a laser" : site == 0x009B45DD ? "a grenade" : "a projectile";
    }

    std::string flatList(const Car& c) {
      std::string s;

      for (int i = 0; i < 4; i++)
        if (c.flat[i])
          s += str::format(s.empty() ? "" : " ", TyreNames[i]);

      return s.empty() ? std::string("none") : s;
    }

    void tyresRepair(Car& c, uint32_t k, const char* why) {
      bool any = false;

      for (int i = 0; i < 4; i++) {
        any = any || c.flat[i] || c.tyreHits[i];
        c.flat[i] = false;
        c.tyreHits[i] = 0;
        c.flatDrop[i] = 0.0f;
        c.gapKnown[i] = false;
      }

      // 04/12 later b: the wheels drawn whole again and the car settled on them
      c.settle = std::max(c.settle, 1.0f);
      c.asleep = false;
      c.dirty = true;

      if (any)
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s tyres REPAIRED (", why, "): four good tyres"));
    }

    void tyreBurst(Car& c, uint32_t k, int i, const char* by) {
      if (c.flat[i])
        return;

      const KindRow& row = g_kinds[k];
      c.flat[i] = true;
      c.flatDrop[i] = (1.0f - RimShare) * row.radius[i / 2] * row.scale;
      g_tyreBursts++;
      // 04/12 later b (log 88c8: the burst shot at a parked car changed nothing drawn: its physics sleeps): the physics woken 1.5 s (the
      // corner settles down on its rim), the wheel drawn as its rim at once; the drawn hub's height before, and 1.5 s after
      c.settle = std::max(c.settle, 1.5f);
      c.asleep = false;
      c.dirty = true;
      c.hubZBefore[i] = c.wheel[i] ? rd<VrVector3>(c.wheel[i], VrGame::ObjectWorldTranslation).z : 0.0f;
      c.hubLogIn[i] = 1.5f;
      VrVector3 at = toWorld(frameOf(c), c.wheelLocal[i]);
      const uint8_t* burst = gameSound(g_tyreBurst);
      const uint8_t* thump = gameSound(g_tyreThump);
      const uint8_t* body = gameSound(g_bodySounds[1][0]);
      int32_t a = burst ? vrPlayGameSound(burst, VrGame::SoundFlag3D, at, 1.0f, 1.15f) : -1;
      int32_t b = thump ? vrPlayGameSound(thump, VrGame::SoundFlag3D, at, 1.0f, 0.9f) : -1;
      int32_t d = body ? vrPlayGameSound(body, VrGame::SoundFlag3D, at, 0.6f, 1.0f) : -1;

      if (g_hapticsOn && g_seatCar == k) {
        g_pulseAmp = g_pulseLeft > 0.0f ? std::max(g_pulseAmp, 0.7f * g_hapticsAmp) : std::clamp(0.7f * g_hapticsAmp, 0.0f, 1.0f);
        g_pulseLeft = std::max(g_pulseLeft, 0.15f);
        g_pulseNew = true;
      }

      Logger::info(str::format("VR: Own car: tyre ", TyreNames[i], " of the ", row.name, " BURST by ", by, " (", c.tyreHits[i], " hit(s)): its corner ",
        c.flatDrop[i] * 100.0f, " cm lower on the rim, grip x0.8 on its axle, drag ", FlatDrag, " m/s2, pull to the ", i % 2 ? "right" : "left",
        "; sounds burst id ", a, ", thump id ", b, ", body id ", d, "; flat now: ", flatList(c)));
    }

    // each frame per car: the shots' points taken in (a tyre hit / burst), the rim's sounds, a repair asked from the main loop
    void tyreFrame(Car& c, uint32_t k, float dt) {
      TyreShot shots[8];
      uint32_t n = 0;

      {
        std::lock_guard<std::mutex> lock(g_tyreShotsLock);
        n = g_tyreShotCount[k];
        std::memcpy(shots, g_tyreShots[k], n * sizeof(TyreShot));
        g_tyreShotCount[k] = 0;
      }

      if (g_tyreRepairAsk[k].exchange(false))
        tyresRepair(c, k, "serviced / replaced");

      if (!g_tyresOn || !c.have || c.destroyed || g_kinds[k].tracked)
        return;

      const KindRow& row = g_kinds[k];
      Frame fr = frameOf(c);

      // 04/12 later b: the drawn hub of a burst tyre 1.5 s after (its node's world height, its scale), proving the corner dropped
      for (int i = 0; i < 4; i++) {
        if (c.hubLogIn[i] <= 0.0f)
          continue;

        c.hubLogIn[i] -= dt;

        if (c.hubLogIn[i] <= 0.0f && c.wheel[i])
          Logger::info(str::format("VR: Own car: tyre ", TyreNames[i], " of the ", row.name, " drawn: its hub ", c.hubZBefore[i], " -> ",
            rd<VrVector3>(c.wheel[i], VrGame::ObjectWorldTranslation).z, " units high (", (rd<VrVector3>(c.wheel[i], VrGame::ObjectWorldTranslation).z - c.hubZBefore[i]) / U * 100.0f,
            " cm), the wheel's scale ", rd<float>(c.wheel[i], VrGame::ObjectLocalScale), " (its own ", c.wheelScale[i], g_tyreVisible ? ", drawn as the rim" : ", d3d9.vrOwnCarTyreVisible off", ")"));
      }

      for (uint32_t s = 0; s < n; s++) {
        bool grenade = shots[s].site == 0x009B45DD;
        int best = -1;
        float bestDist = 1e9f;
        VrVector3 bestLocal = { };

        for (int i = 0; i < 4; i++) {
          VrVector3 hub = toWorld(fr, c.wheelLocal[i]);
          VrVector3 rel = (shots[s].at - hub) * (1.0f / U);
          float dist = vrLength(rel);
          float reach = grenade ? 1.5f : row.radius[i / 2] * row.scale + 0.30f;

          if (grenade && dist < reach) {
            c.tyreHits[i] = std::max(c.tyreHits[i] + 1, g_tyreHitsToBurst);
            Logger::info(str::format("VR: Own car: tyre ", TyreNames[i], " hit by a grenade ", dist * 100.0f, " cm from the wheel"));
            tyreBurst(c, k, i, "a grenade");
            continue;
          }

          if (!grenade && dist < reach && dist < bestDist) {
            best = i;
            bestDist = dist;
            bestLocal = v3(vrDot(rel, fr.r), vrDot(rel, fr.f), vrDot(rel, fr.u));
          }
        }

        if (best < 0 || c.flat[best])
          continue;

        c.tyreHits[best]++;
        Logger::info(str::format("VR: Own car: tyre ", TyreNames[best], " of the ", row.name, " hit (", c.tyreHits[best], " of ", g_tyreHitsToBurst, ") by ",
          shotName(shots[s].site), " at ", bestLocal.x * 100.0f, " ", bestLocal.y * 100.0f, " ", bestLocal.z * 100.0f, " (cm from the wheel: right, forward, up)"));

        if (c.tyreHits[best] >= g_tyreHitsToBurst)
          tyreBurst(c, k, best, shotName(shots[s].site));
      }

      // the rims on the road: a scrape (hard ground) or a flapping tyre (dirt) each 0.12-0.6 s, quicker with the speed; sparks every 3rd
      float speed = flat(c.v);

      for (int i = 0; i < 4; i++) {
        if (!c.flat[i] || !c.contact[i] || speed < 1.5f)
          continue;

        c.rimIn[i] -= dt;

        if (c.rimIn[i] > 0.0f)
          continue;

        c.rimIn[i] = std::clamp(2.5f / speed, 0.12f, 0.6f);
        uint32_t material = 0xFF;
        bool dirt = surfaceOf(c.groundCol[i], c.groundLayer[i], material) == SurfDirt;
        VrVector3 at = toWorld(fr, v3(c.wheelLocal[i].x, c.wheelLocal[i].y, 0.0f));
        float share = std::clamp(speed / 20.0f, 0.0f, 1.0f);
        const uint8_t* sound = gameSound(dirt ? g_tyreThump : g_rimScrape);
        int32_t id = sound ? vrPlayGameSound(sound, VrGame::SoundFlag3D, at, 0.3f + 0.5f * share, 0.9f + 0.25f * share) : -1;
        int32_t sparks = -1;

        if (!dirt && (++c.rimCount % 3) == 0)
          if (const uint8_t* sp = gameSound(g_rimSparks))
            sparks = vrPlayGameSound(sp, VrGame::SoundFlag3D, at, 0.4f + 0.4f * share, 1.0f);

        if (id != -1 || sparks != -1)
          g_rimSounds++;

        static uint32_t rimLogs = 0;

        if (rimLogs++ < 12)
          Logger::info(str::format("VR: Own car: rim ", TyreNames[i], " on ", dirt ? "dirt (the tyre flapping)" : "hard ground (a scrape)", " at ", speed * 3.6f,
            " km/h: id ", id, sparks != -1 ? str::format(", sparks id ", sparks) : std::string()));
      }
    }

    // ---- the service at the car (the menu's call when it is already here) and the paid replacement of a wreck ----
    void* g_serviceScript = nullptr;
    void* g_replaceScript = nullptr;
    bool  g_serviceTried = false;

    bool serviceScripts() {
      if (!g_serviceTried) {
        g_serviceTried = true;
        // fA caps wanted (repair), fB flamer fuel wanted (refuel); gives back caps used + 10000 x fuel used
        g_serviceScript = vrNvseCompile("ref rWho\nref rC\nref rF\nint iC\nint iF\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let rC := GetFormFromMod \"FalloutNV.esm\" \"00000F\"\nlet rF := GetFormFromMod \"FalloutNV.esm\" \"029371\"\n"
          "let iC := player.GetItemCount rC\nif iC > fA\nlet iC := fA\nendif\nif iC > 0\nplayer.RemoveItem rC iC 1\nendif\n"
          "let iF := player.GetItemCount rF\nif iF > fB\nlet iF := fB\nendif\nif iF > 0\nplayer.RemoveItem rF iF 1\nendif\n"
          "SetFunctionValue (iC + 10000 * iF)\nEnd\n");
        // fA the price: 1 paid, 0 not enough caps
        g_replaceScript = vrNvseCompile("ref rWho\nref rC\nref rH\nint iC\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let rC := GetFormFromMod \"FalloutNV.esm\" \"00000F\"\nlet iC := player.GetItemCount rC\nif iC < fA\nSetFunctionValue 0\nreturn\nendif\n"
          "if fA > 0\nplayer.RemoveItem rC fA 1\nendif\n"
          "let rH := rWho.AuxVarGetRef \"FNVVRCarroCasco\"\nif eval IsFormValid rH\nrH.Disable 0\nendif\n"
          "rWho.AuxVarSetFlt \"FNVVRCarroDano\" 0\nrWho.AuxVarSetFlt \"FNVVRCarroGasto\" 0\nrWho.AuxVarSetFlt \"FNVVRCarroDestruido\" 0\n"
          "rWho.Enable 0\nSetFunctionValue 1\nEnd\n");
        Logger::info(str::format("VR: Own car: the service scripts: repair / refuel ", g_serviceScript ? "ok" : "did NOT compile", ", replacement ",
          g_replaceScript ? "ok" : "did NOT compile"));
      }

      return g_serviceScript && g_replaceScript;
    }

    // ================================================================================================================================
    // 01/12 stage 2.
    //  - d3d9.vrOwnCarMapMarker: the parked car is the player's own map marker. PROVEN in the decomp: the Pip-Boy map's 'place marker'
    //    (MapMenu::SetPlayerMarkerCallback 0x00798840, fallout\interface\menus\mapmenu.cpp) calls PlayerCharacter's PlaceMarker 0x00952E60
    //    (fallout\ai\playercharacter.cpp: m_pMarkerReference at +0x6F4 made if missing, its position set, its cell = a CELL (kind 0x39)
    //    or a worldspace's persistent cell (0x41)); the same call, on the main loop, with the car's place and its worldspace.
    //  - d3d9.vrOwnCarDelivery: a call from the vehicle menu flies the car in under the helicopter selected in the menu (its airframe
    //    NIF, vr_options_menu.cpp vrOptionsVertibirdAirframeOf; the Vertibird's hull by default), loaded and copied the way vr_aircraft's
    //    shells are (ModelLoader::LoadFile, Clone, its collision taken out) and hung on the car's own root: 10 s in from 150 m away and 35
    //    m up to 12 m over the spot, 5 s lowered to the ground, released, 10 s away and gone. The game's Vertibird blades loop
    //    (OBJVertibirdBladesALP) at the helicopter. Physics, boarding and collision wait meanwhile; the reference is on the spot all along.
    // ================================================================================================================================
    bool g_mapMarkerOn = true, g_deliveryOn = true;
    using PlaceMarkerFn = void (__fastcall*)(uintptr_t player, void* unused, float x, float y, float z, uintptr_t space);
    constexpr uintptr_t PlaceMarker = 0x00952E60;
    constexpr uint8_t   PlaceMarkerPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xFB, 0xB0, 0xEE, 0x00 };
    int g_markerOk = -1;

    void markCarOnMap(uint32_t k) {
      Car& c = g_cars[k];

      if (!g_mapMarkerOn || !c.ref || c.destroyed || !vrClimbEnsureLoop())
        return;

      uintptr_t ref = c.ref;
      uint32_t form = c.form, gen = g_clearGen;
      vrNvseRunOnMainLoop([k, ref, form, gen] {
        if (gen != g_clearGen || !refLive(ref, form))
          return;

        if (g_markerOk < 0) {
          g_markerOk = VrGameMemory::matches(PlaceMarker, PlaceMarkerPrologue, sizeof(PlaceMarkerPrologue)) ? 1 : 0;
          Logger::info(g_markerOk ? "VR: Own car: PlayerCharacter's PlaceMarker found: the parked car is the player's map marker"
                                  : "VR: Own car: PlaceMarker NOT where it was found: no map marker");
        }

        uintptr_t self = player();
        uintptr_t cell = rd<uintptr_t>(ref, RefCell);

        if (g_markerOk != 1 || !self || !cell)
          return;

        bool interior = rd<uint8_t>(cell, 0x24) & 1;
        uintptr_t space = interior ? cell : rd<uintptr_t>(cell, 0xC0);

        if (!space)
          return;

        VrVector3 at = rd<VrVector3>(ref, VrGame::RefLocation);
        reinterpret_cast<PlaceMarkerFn>(PlaceMarker)(self, nullptr, at.x, at.y, at.z, space);
        uintptr_t marker = rd<uintptr_t>(self, 0x6F4);
        VrVector3 m = marker ? rd<VrVector3>(marker, VrGame::RefLocation) : v3(0, 0, 0);
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " is the player's map marker: the marker reference ", marker ? "at " : "NOT made",
          marker ? str::format(m.x, " ", m.y, " ", m.z, " (the car at ", at.x, " ", at.y, " ", at.z, ", ", vrLength(m - at) / U, " m off)") : std::string(),
          ", in ", interior ? "an interior cell" : "its worldspace"));
      }, "our car on the map");
    }

    // ---- the delivery by helicopter ----
    // 01/12 later (user, b97f: "ao chamar com o helicoptero ... nao estao rodando as helices e parece que falta parte" / "pega do mod
    // original a corrente que segura o carro"): the helicopter drawn from outside with the SAME parts list as the other player's in co-op
    // (vr_net.cpp: the Original = XRocketVertibirdOnGround.nif at {-EyeX, -140, -215} from the eyes; any other model = its airframe AND its
    // cockpit, both at its size about its seat, at {0, 0, -drop} + shift from the eyes, vr_aircraft's own numbers), its rotors
    // (vb_rotor_left / vb_rotor_right, depth 3) turned at the flight's 42 rad/s; every model's lowest point is 215 units under the eyes
    // (measured: Airframe1..5, Gazelle, Alouette, Trotter, Shark, OnGround). The chain is the Halo Warthog mod's (DeliveryCraft.nif's
    // VDChainRoot alone: Meshes\FNVVR\Carro\CorrenteEntrega.nif, fnvvr-aviao\scripts\corrente_entrega.py; PERSONAL USE ONLY), moved as its
    // Render.gek does: link i at -length + i * 28.2765 under the hook, hidden over +25 (in the winch), the magnet at -length - 26.002, its
    // face 49.4 under it on the car's roof. Its winch as the mod's: 210 units of chain in flight, let out to 368.4 to set the car down,
    // taken in to 63 leaving. The hook under the rotor's mast (the Vertibirds: between their two rotors), 45 units over the skids.
    using LoadModelFn = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneModelFn = void* (__thiscall*)(void* object, void* process);
    using CloningInitFn = void (__thiscall*)(void* process, float scale);
    using CloningFreeFn = void (__thiscall*)(void* process);
    using AttachChildFn = void (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachChildFn = void (__thiscall*)(void* node, void* child);
    constexpr float DeliverIn = 10.0f, DeliverLower = 5.0f, DeliverHold = 1.0f, DeliverAway = 10.0f, DeliverReel = 3.0f;
    constexpr float DeliverFrom = 150.0f, DeliverUp = 35.0f;
    constexpr float ChainFlight = 209.974f, ChainDown = 368.428f, ChainHome = 62.992f;   // units, the mod's Render.gek
    constexpr float ChainLink = 28.2765f, ChainHidden = 25.0f, ChainMagnet = 26.002f, MagnetFace = 49.4f;
    constexpr float DeliverHang = (ChainDown - ChainFlight) / 70.0f;   // m the car hangs over the spot when it arrives
    constexpr float SkidsUnderEyes = 215.0f, HookOverSkids = 45.0f;
    constexpr float RotorRate = 42.0f;   // rad/s, vr_aircraft's
    constexpr const char* ChainPath = "Meshes\\FNVVR\\Carro\\CorrenteEntrega.nif";
    constexpr const char* OriginalHull = "Meshes\\XRocket\\Vertibird_Main\\XRocketVertibirdOnGround.nif";

    template<typename Fn>
    Fn nodeMethod(void* object, uintptr_t slot) {
      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(vtable + slot));
    }

    // a copy of a model as vr_aircraft's shells are made (nothing of it in the physics); null if not read
    void* cloneModel(const char* path) {
      void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, 4) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
      void* cached = loader && path ? reinterpret_cast<LoadModelFn>(VrGame::ModelLoaderLoadFile)(loader, path, 0, 1, 0, 0, 0) : nullptr;

      if (!cached)
        return nullptr;

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<CloningInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneModelFn>(VrGame::ObjectClone)(cached, process);
      reinterpret_cast<CloningFreeFn>(VrGame::CloningProcessDestruct)(process);

      if (copy) {
        vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 32, [] (uintptr_t node, uint32_t) {
          wr<uintptr_t>(node, VrGame::ObjectCollision, 0);
        });
      }

      return copy;
    }

    void setCulled(uintptr_t node, bool culled) {
      uint32_t flags = rd<uint32_t>(node, VrGame::ObjectFlags);
      wr<uint32_t>(node, VrGame::ObjectFlags, culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled));
    }

    void deliveryEnd(Car& c, uint32_t k, const char* why) {
      for (void*& part : c.heliParts) {
        if (!part)
          continue;

        uintptr_t node = reinterpret_cast<uintptr_t>(part);
        uintptr_t parent = rd<uintptr_t>(node, VrGame::ObjectParent);

        if (parent && parent == c.heliParent && c.root == c.heliParent)
          nodeMethod<DetachChildFn>(reinterpret_cast<void*>(parent), VrGame::NodeDetachChildSlot)(reinterpret_cast<void*>(parent), part);

        vrNodeAssign(&part, nullptr);
      }

      c.heliParent = 0;
      c.heliRotors[0] = c.heliRotors[1] = 0;
      c.chainMagnet = 0;
      std::memset(c.chainLinks, 0, sizeof(c.chainLinks));
      vrStopGameSound(c.heliSound);
      c.heliSound = -1;
      c.delivery = 0;
      c.boxAfterDelivery = true;
      c.settle = std::max(c.settle, 2.0f);
      c.asleep = false;
      c.dirty = true;
      Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s delivery ended (", why, ")"));
    }

    void deliveryStart(Car& c, uint32_t k) {
      uint32_t model = vrOptionsVertibirdModel();
      model = model > 11 ? 0 : model;
      const float size = model ? vrAircraftHeliSizeOf(model) : 1.0f;
      const VrVector3 at = model ? v3(0.0f, 0.0f, -vrAircraftHeliDropOf(model)) + vrAircraftHeliShiftOf(model)
                                 : v3(-VrCabinScreens::EyeX, -140.0f, -SkidsUnderEyes);
      const char* paths[2] = { model ? vrOptionsVertibirdAirframeOf(model) : OriginalHull,
                               model ? vrOptionsVertibirdCockpitOf(model, vrOptionsVertibirdCockpitChoice()) : nullptr };

      if (!c.root) {
        c.delivery = 0;
        return;
      }

      std::string parts;

      for (uint32_t i = 0; i < 3; i++) {
        const char* path = i < 2 ? paths[i] : ChainPath;

        if (!path)
          continue;

        void* copy = cloneModel(path);
        parts += str::format(parts.empty() ? "" : ", ", path, copy ? "" : " (NOT read)");

        if (!copy)
          continue;

        vrNodeAssign(&c.heliParts[i], copy);
        nodeMethod<AttachChildFn>(reinterpret_cast<void*>(c.root), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(c.root), copy, 1);
        c.heliOrigin[i] = i < 2 ? at : v3(0, 0, 0);
        c.heliSize[i] = i < 2 ? size : 1.0f;
      }

      if (!c.heliParts[0]) {
        Logger::warn(str::format("VR: Own car: the delivery helicopter (model ", model, ": ", parts, ") was not read: the car simply appears"));
        deliveryEnd(c, k, "no helicopter");
        return;
      }

      c.heliParent = c.root;
      uintptr_t frame = reinterpret_cast<uintptr_t>(c.heliParts[0]);
      c.heliRotors[0] = vrFindGameObject(frame, "vb_rotor_left", 3);
      c.heliRotors[1] = vrFindGameObject(frame, "vb_rotor_right", 3);
      // the hook (from the eyes, the aircraft's axes): under the main rotor's mast, or midway between a Vertibird's two rotors
      VrVector3 mast = v3(-VrCabinScreens::EyeX, -166.0f, 0.0f);
      std::string mastHow = "the Original's middle (no rotor of its own)";

      if (c.heliRotors[0]) {
        VrVector3 left = rd<VrVector3>(c.heliRotors[0], VrGame::ObjectLocalTranslation);
        bool twin = c.heliRotors[1] && rd<uintptr_t>(c.heliRotors[1], VrGame::ObjectParent) == frame;
        VrVector3 hub = twin ? (left + rd<VrVector3>(c.heliRotors[1], VrGame::ObjectLocalTranslation)) * 0.5f : left;
        mast = at + hub * size;
        mastHow = twin ? "between its two rotors" : "under its main rotor";
      }

      c.heliHook = v3(mast.x, mast.y, -SkidsUnderEyes + HookOverSkids);

      if (uintptr_t chain = reinterpret_cast<uintptr_t>(c.heliParts[2])) {
        for (uint32_t i = 0; i < ChainLinks; i++)
          c.chainLinks[i] = vrFindGameObject(chain, str::format("VDLink", i < 10 ? "0" : "", i).c_str(), 3);

        c.chainMagnet = vrFindGameObject(chain, "VDMagnet", 3);
      }

      uint32_t links = 0;

      for (uintptr_t link : c.chainLinks)
        links += link ? 1 : 0;

      c.rotorAngle = 0.0f;
      const uint8_t* blades = vrFindGameSound("OBJVertibirdBladesALP");
      c.heliSound = blades ? vrPlayGameSound(blades, VrGame::SoundFlag3D, c.p * U, 1.0f, 1.0f) : -1;
      Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " DELIVERED by air (the vehicle menu's helicopter ", model, ", size ", size, "): ", parts,
        "; its rotors ", c.heliRotors[0] ? "left" : "-", "/", c.heliRotors[1] ? "right" : "-", " turned at ", RotorRate, " rad/s; the hook ", mastHow, " at ",
        c.heliHook.x, " ", c.heliHook.y, " ", c.heliHook.z, " from the eyes; the chain ", links, " of ", ChainLinks, " links, its magnet ",
        c.chainMagnet ? "found" : "NOT found", "; from ", DeliverFrom, " m, ", DeliverUp, " m up; the blades' loop ", blades ? "on" : "NOT found"));
    }

    float smooth(float t) {
      t = std::clamp(t, 0.0f, 1.0f);
      return t * t * (3.0f - 2.0f * t);
    }

    // a frame of the delivery: the car's drawn pose (c.p), the helicopter's parts and the chain on its root; true while it lasts
    bool deliveryFrame(Car& c, uint32_t k, float dt) {
      if (c.delivery == 1) {
        c.delivery = 2;
        c.deliveryT = 0.0f;
        deliveryStart(c, k);

        if (!c.delivery)
          return false;
      }

      if (!c.heliParts[0] || c.root != c.heliParent) {
        deliveryEnd(c, k, c.root != c.heliParent ? "its 3D changed" : "no helicopter");
        c.p = c.deliverySpot;
        return false;
      }

      c.deliveryT += dt;
      float t = c.deliveryT;
      const KindRow& row = g_kinds[k];
      VrVector3 fwd = v3(std::sin(c.yaw), std::cos(c.yaw), 0.0f);
      float chain = ChainFlight, climb = 0.0f, ahead = 0.0f;   // units of chain out; m the helicopter climbs and goes on after it let go

      if (t < DeliverIn) {
        float s = smooth(t / DeliverIn);
        c.p = c.deliverySpot - fwd * (DeliverFrom * (1.0f - s)) + v3(0.0f, 0.0f, DeliverHang + DeliverUp * (1.0f - s));
      } else if (t < DeliverIn + DeliverLower) {
        float s = smooth((t - DeliverIn) / DeliverLower);
        chain = ChainFlight + (ChainDown - ChainFlight) * s;
        c.p = c.deliverySpot + v3(0.0f, 0.0f, (ChainDown - chain) / U);
      } else if (t < DeliverIn + DeliverLower + DeliverHold) {
        chain = ChainDown;
        c.p = c.deliverySpot;

        if (!c.deliveryReleased) {
          c.deliveryReleased = true;
          Logger::info(str::format("VR: Own car: the ", row.name, " set down and released by the helicopter (the chain ", ChainDown / U, " m out)"));
        }
      } else if (t < DeliverIn + DeliverLower + DeliverHold + DeliverAway) {
        float away = t - DeliverIn - DeliverLower - DeliverHold;
        float s = smooth((away - DeliverReel) / (DeliverAway - DeliverReel));
        chain = ChainDown + (ChainHome - ChainDown) * smooth(away / DeliverReel);
        c.p = c.deliverySpot;
        climb = 40.0f * s;
        ahead = 150.0f * s;
      } else {
        c.p = c.deliverySpot;
        deliveryEnd(c, k, "the helicopter gone");
        return false;
      }

      c.v = v3(0, 0, 0);
      c.yawRate = 0.0f;
      c.pitch = c.roll = 0.0f;
      c.bodyGX = c.bodyGY = 0.0f;
      c.dirty = true;

      // in the car's root (x right, y forward, z up, as the airframes are authored; vr_aircraft's XreFromAircraft only turns them into the
      // cockpit's frame); the root's scale divided out (all at their own size). The hook over the car's middle, the magnet's face on its roof
      // (while it hangs; set down, the helicopter stays where it was and the chain is reeled in)
      float rootScale = std::max(0.05f, row.scale);
      const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
      float roof = row.height * row.scale * U;
      float hookZ = roof + MagnetFace + ChainMagnet + (t < DeliverIn + DeliverLower + DeliverHold ? chain : ChainDown);
      VrVector3 hook = v3(0.0f, (row.front - row.rear) * 0.5f * row.scale * U, hookZ) + v3(0.0f, ahead * U, climb * U);
      VrVector3 eyes = hook - c.heliHook;
      c.rotorAngle = std::fmod(c.rotorAngle + dt * RotorRate, 6.2831853f);

      for (int side = 0; side < 2; side++) {
        if (!c.heliRotors[side])
          continue;

        float co = std::cos(c.rotorAngle), si = std::sin(c.rotorAngle) * (side ? 1.0f : -1.0f);
        const float turn[9] = { co, -si, 0.0f, si, co, 0.0f, 0.0f, 0.0f, 1.0f };
        wr(c.heliRotors[side], VrGame::ObjectLocalRotation, turn);
      }

      for (uint32_t i = 0; i < 3; i++) {
        uintptr_t part = reinterpret_cast<uintptr_t>(c.heliParts[i]);

        if (!part)
          continue;

        VrVector3 place = i < 2 ? eyes + c.heliOrigin[i] : hook;
        wr(part, VrGame::ObjectLocalRotation, identity);
        wr(part, VrGame::ObjectLocalTranslation, place * (1.0f / rootScale));
        wr<float>(part, VrGame::ObjectLocalScale, c.heliSize[i] / rootScale);
      }

      // the mod's Render.gek: each link along the chain, the ones still in the winch hidden
      for (uint32_t i = 0; i < ChainLinks; i++) {
        if (!c.chainLinks[i])
          continue;

        float z = -chain + float(i) * ChainLink;
        wr(c.chainLinks[i], VrGame::ObjectLocalTranslation, v3(0.0f, 0.0f, z));
        setCulled(c.chainLinks[i], z > ChainHidden);
      }

      if (c.chainMagnet)
        wr(c.chainMagnet, VrGame::ObjectLocalTranslation, v3(0.0f, 0.0f, -chain - ChainMagnet));

      soundSet(c.heliSound, toWorld(frameOf(c), eyes * (1.0f / U)), 1.0f, 1.0f);
      return true;
    }

    void clearAll(const char* why, bool keepCars);

    // ---- the seat taken / left ----
    // ================================================================================================================================
    // 04/12 later b (user: "nao pega FOGO; nao tem MARCA DE PNEU no chao; veja tudo que for relevante"): the car's effects, each behind its
    // own key, only the game's own effects (FalloutNV.esm) and our own tyre mark (fnvvr-aviao\scripts\marca_pneu.py, MarcaPneu.nif/.dds):
    //  - d3d9.vrOwnCarFire: the HP's stages: <= 50 % smoke from the engine, <= 15 % FIRE with a countdown (d3d9.vrOwnCarFireSeconds, 8)
    //    and then the wreck; a repair over 15 % puts it out; burning, the seated player is hurt (d3d9.vrOwnCarFireHurt HP a second) and
    //    feels a pulse a second; the fire's loop (FXFireBLP) at the engine, a gas whoosh (FXFireGasHigh) when it catches.
    //  - the effects' way (d3d9.vrOwnCarFxMethod): 2 (default) the game's own MSTT placed at the car (PlaceAtMe, kept in the car's JIP aux
    //    'FNVVRCarroFx<slot>' and taken away when off or after a load), its 3D moved onto the car every frame (its reference every second);
    //    3 the effect's NIF cloned onto our car's root; 1 the game's effect shader on the car (PlayMagicShaderVisuals: smoke / fire only).
    //    d3d9.vrOwnCarFxDiag: the first time the player drives this session, 15 s of all three side by side (log 'FX diag'), each
    //    particle system's controller's last time read twice (NiObjectNET +0x0C -> NiTimeController +0x20): ANIMATES when it moved.
    //  - d3d9.vrOwnCarTyreSmoke: the rear wheels' smoke (FXTireSmoke) skidding / burning out on hard ground, dust (FXDust01) on dirt.
    //  - d3d9.vrOwnCarSkidMarks: a mark (MarcaPneu.nif, 24 x 60 cm) every 45 cm under each wheel that slides (sideways over 2.5 m/s,
    //    the handbrake, hard braking, a burnout, a donut), flat on the ground's plane, kept d3d9.vrOwnCarMarkSeconds (40) or 72 at most,
    //    then reused; children of the car's root, put back where they were laid in the world each frame.
    //  - d3d9.vrOwnCarWreckFlight: the wreck keeps its motion: the explosion (d3d9.vrOwnCarWreckExplosion: 1 VertibirdExplosion 07044A,
    //    0 LargeExplosion 021204) at once, the car thrown up and turning in our physics 1.5 s, then the hulk where it came down
    // ================================================================================================================================
    bool  g_fireOn = true, g_fxDiagOn = true, g_tyreSmokeOn = true, g_marksOn = true;
    float g_fireSeconds = 8.0f, g_fireHurt = 5.0f, g_markSeconds = 40.0f;
    int   g_fxMethod = 2;
    bool  g_fxDiagDone = false;

    enum FxSlot { FxSmoke = 0, FxFire, FxTyreSmoke, FxDust, FxDiagClone, FxDiagPlaced, FxDiagShader, FxSlots };
    struct FxForm { const char* name; const char* hex; const char* nif; const char* shaderHex; };
    const FxForm g_fxForms[FxSlots] = {
      { "FXLightSmoke", "13ACB4", "Meshes\\Effects\\FXLightSmoke.NIF", "05F9B8" },
      { "FXFireMed01NoSound", "17120E", "Meshes\\Effects\\Ambient\\FXFireMed01.NIF", "061DDE" },
      { "FXTireSmoke", "158537", "Meshes\\Effects\\NV\\FXTireSmoke.NIF", nullptr },
      { "FXDust01", "125E93", "Meshes\\Effects\\NV\\SandDust\\SandDust01.NIF", nullptr },
      { "FXLightSmoke (diag: cloned)", "13ACB4", "Meshes\\Effects\\FXLightSmoke.NIF", nullptr },
      { "FXLightSmoke (diag: placed)", "13ACB4", "Meshes\\Effects\\FXLightSmoke.NIF", nullptr },
      { "Smoke01 (diag: shader)", "13ACB4", nullptr, "05F9B8" },
    };
    const char* const FxSlotNames[FxSlots] = { "smoke", "fire", "tyre smoke", "dust", "diag clone", "diag placed", "diag shader" };

    struct FxState {
      bool   want = false, on = false;
      int    method = 0;          // 1 shader, 2 placed, 3 cloned
      void*  clone = nullptr;
      float  syncIn = 0.0f, checkIn = 0.0f;
      float  ctlTime = -1.0f;
      int    ctlChecks = 0;
      float  placeRetry = 0.0f;
    };
    FxState g_fx[KindCount][FxSlots];
    std::atomic<uintptr_t> g_fxRef[KindCount][FxSlots];     // the placed effect's reference (written on the main loop)
    std::atomic<bool>      g_fxAsking[KindCount][FxSlots];
    std::atomic<bool>      g_fxReset[KindCount];
    void* g_fxPlaceScript[FxSlots] = { };
    void* g_fxRemoveScript[FxSlots] = { };
    void* g_fxShaderOn[FxSlots] = { };
    void* g_fxShaderOff[FxSlots] = { };
    bool  g_fxScriptsTried[FxSlots] = { };
    void* g_fxCleanAll = nullptr;
    bool  g_fxCleanTried = false;
    double g_fxDiagUntil = -100.0;

    // the car's engine (where its smoke and fire come from), metres in the car's frame before its scale: the Barbie car's bonnet, the
    // buggy's engine behind the seats
    VrVector3 enginePoint(const Car& c, uint32_t k) {
      const KindRow& row = g_kinds[k];
      return k == 1 ? v3(0.0f, row.front * row.scale * 0.70f, row.height * row.scale * 0.65f)
                    : v3(0.0f, -row.rear * row.scale * 0.55f, row.height * row.scale * 0.75f);
    }

    VrVector3 fxPoint(const Car& c, uint32_t k, int slot) {
      switch (slot) {
        case FxSmoke: case FxFire: case FxDiagShader: return enginePoint(c, k);
        case FxTyreSmoke: case FxDust: return v3(0.0f, c.wheelLocal[2].y, 0.15f);
        case FxDiagClone:  return v3(c.wheelLocal[0].x, c.wheelLocal[0].y, c.wheelLocal[0].z + 0.6f);
        default:           return v3(c.wheelLocal[1].x, c.wheelLocal[1].y, c.wheelLocal[1].z + 0.6f);
      }
    }

    void fxScripts(int slot) {
      if (g_fxScriptsTried[slot])
        return;

      g_fxScriptsTried[slot] = true;
      const FxForm& f = g_fxForms[slot];
      std::string aux = str::format("FNVVRCarroFx", slot);
      g_fxPlaceScript[slot] = vrNvseCompile(str::format("ref rWho\nref rF\nref rX\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
        "let rX := rWho.AuxVarGetRef \"", aux, "\"\nif eval IsFormValid rX\nrX.Disable 0\nrX.MarkForDelete\nendif\n"
        "let rF := GetFormFromMod \"FalloutNV.esm\" \"", f.hex, "\"\nif eval IsFormValid rF\nlet rX := rWho.PlaceAtMe rF 1\nrWho.AuxVarSetRef \"", aux, "\" rX\n"
        "SetFunctionValue rX\nendif\nEnd\n").c_str());
      g_fxRemoveScript[slot] = vrNvseCompile(str::format("ref rWho\nref rX\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
        "let rX := rWho.AuxVarGetRef \"", aux, "\"\nif eval IsFormValid rX\nrX.Disable 0\nrX.MarkForDelete\nendif\nrWho.AuxVarErase \"", aux, "\"\nSetFunctionValue 1\nEnd\n").c_str());

      if (f.shaderHex) {
        g_fxShaderOn[slot] = vrNvseCompile(str::format("ref rWho\nref rF\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let rF := GetFormFromMod \"FalloutNV.esm\" \"", f.shaderHex, "\"\nif eval IsFormValid rF\nrWho.PlayMagicShaderVisuals rF\nendif\nSetFunctionValue 1\nEnd\n").c_str());
        g_fxShaderOff[slot] = vrNvseCompile(str::format("ref rWho\nref rF\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let rF := GetFormFromMod \"FalloutNV.esm\" \"", f.shaderHex, "\"\nif eval IsFormValid rF\nrWho.StopMagicShaderVisuals rF\nendif\nSetFunctionValue 1\nEnd\n").c_str());
      }

      Logger::info(str::format("VR: Own car: effect '", FxSlotNames[slot], "' (", f.name, "): place ", g_fxPlaceScript[slot] ? "ok" : "did NOT compile", ", remove ",
        g_fxRemoveScript[slot] ? "ok" : "did NOT compile", f.shaderHex ? str::format(", shader on/off ", g_fxShaderOn[slot] ? "ok" : "NO", "/", g_fxShaderOff[slot] ? "ok" : "NO")
        : std::string()));
    }

    // after a load (the car found, its state read): every effect a save kept on the car taken away
    void fxCleanOnMainLoop(uintptr_t ref) {
      if (!g_fxCleanTried) {
        g_fxCleanTried = true;
        std::string text = "ref rWho\nref rX\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n";

        for (int s = 0; s < FxSlots; s++)
          text += str::format("let rX := rWho.AuxVarGetRef \"FNVVRCarroFx", s, "\"\nif eval IsFormValid rX\nrX.Disable 0\nrX.MarkForDelete\nendif\nrWho.AuxVarErase \"FNVVRCarroFx", s, "\"\n");

        text += "let rX := rWho.AuxVarGetRef \"FNVVRCarroFogoCasco\"\nif eval IsFormValid rX\nrX.Disable 0\nrX.MarkForDelete\nendif\nrWho.AuxVarErase \"FNVVRCarroFogoCasco\"\n";
        text += "SetFunctionValue 1\nEnd\n";
        g_fxCleanAll = vrNvseCompile(text.c_str());
        Logger::info(str::format("VR: Own car: the effects' clean-up after a load ", g_fxCleanAll ? "compiled" : "did NOT compile"));
      }

      double v = 0.0;

      if (g_fxCleanAll)
        vrNvseNumberRefNumbers(g_fxCleanAll, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v);

      for (uint32_t k = 1; k < KindCount; k++)
        if (g_cars[k].ref == ref)
          g_fxReset[k] = true;
    }

    // the first particle system's controller's last time under a 3D (-1 none / not readable)
    float fxControllerTime(uintptr_t root, const char** what) {
      float t = -1.0f;
      *what = "no particle system";

      vrVisitGameObjects(root, 8, [&] (uintptr_t object, uint32_t) {
        if (t >= 0.0f)
          return;

        const char* name = rttiOf(object);

        if (!std::strstr(name, "Particle"))
          return;

        *what = name;
        uintptr_t ctl = VrGameMemory::readable(object + 0x0C, 4) ? rd<uintptr_t>(object, 0x0C) : 0;

        if (ctl && VrGameMemory::readable(ctl + 0x20, 4)) {
          float last = rd<float>(ctl, 0x20);
          t = std::isfinite(last) ? std::max(0.0f, last) : -1.0f;
        }
      });

      return t;
    }

    void fxStart(Car& c, uint32_t k, int slot) {
      FxState& f = g_fx[k][slot];
      const FxForm& form = g_fxForms[slot];
      int method = slot == FxDiagClone ? 3 : slot == FxDiagPlaced ? 2 : slot == FxDiagShader ? 1 : g_fxMethod;

      if (method == 1 && !form.shaderHex)
        method = 2;

      // d3d9.vrOwnCarFxMethod 0: no effect drawn (the sounds stay)
      if (method == 0) {
        f.method = 0;
        f.on = true;
        return;
      }

      f.method = method;
      f.on = true;
      f.ctlTime = -1.0f;
      f.ctlChecks = 0;
      f.checkIn = 0.5f;
      f.placeRetry = 2.0f;
      fxScripts(slot);

      if (method == 3) {
        if (!f.clone && form.nif) {
          void* copy = cloneModel(form.nif);

          if (copy) {
            vrNodeAssign(&f.clone, copy);
            nodeMethod<AttachChildFn>(reinterpret_cast<void*>(c.root), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(c.root), copy, 1);
          }
        }

        if (f.clone) {
          uintptr_t node = reinterpret_cast<uintptr_t>(f.clone);
          wr(node, VrGame::ObjectLocalTranslation, fxPoint(c, k, slot) * (70.0f / g_kinds[k].scale));
          wr<float>(node, VrGame::ObjectLocalScale, 1.0f / g_kinds[k].scale);
          setCulled(node, false);
        }

        Logger::info(str::format("VR: Own car: effect '", FxSlotNames[slot], "' ON the ", g_kinds[k].name, ": its NIF '", form.nif ? form.nif : "-", "' cloned onto the car ",
          f.clone ? "(attached)" : "NOT read"));
        return;
      }

      uintptr_t ref = c.ref;
      uint32_t refForm = c.form, gen = g_clearGen;

      if (method == 1) {
        void* script = g_fxShaderOn[slot];
        vrNvseRunOnMainLoop([ref, refForm, gen, script] {
          double v = 0.0;

          if (gen == g_clearGen && refLive(ref, refForm) && script)
            vrNvseNumberRefNumbers(script, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v);
        }, "our car's effect shader on");
        Logger::info(str::format("VR: Own car: effect '", FxSlotNames[slot], "' ON the ", g_kinds[k].name, ": the effect shader ", form.shaderHex, " played on the car (PlayMagicShaderVisuals)"));
        return;
      }

      // placed: the MSTT next to the car (its reference back from the main loop)
      if (g_fxAsking[k][slot].exchange(true))
        return;

      void* script = g_fxPlaceScript[slot];
      int s = slot;
      vrNvseRunOnMainLoop([k, s, ref, refForm, gen, script] {
        void* placed = nullptr;

        if (gen == g_clearGen && refLive(ref, refForm) && script)
          vrNvseFormRefNumbers(script, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, placed);

        g_fxRef[k][s] = reinterpret_cast<uintptr_t>(placed);
        g_fxAsking[k][s] = false;
      }, "our car's effect placed");
      Logger::info(str::format("VR: Own car: effect '", FxSlotNames[slot], "' ON the ", g_kinds[k].name, ": the game's ", form.name, " (FalloutNV.esm ", form.hex, ") placed at the car, moved with it"));
    }

    void fxStop(Car& c, uint32_t k, int slot, const char* why) {
      FxState& f = g_fx[k][slot];

      if (!f.on)
        return;

      f.on = false;

      if (f.method == 3) {
        if (f.clone)
          setCulled(reinterpret_cast<uintptr_t>(f.clone), true);
      } else if (c.ref) {
        uintptr_t ref = c.ref;
        uint32_t refForm = c.form;
        void* script = f.method == 1 ? g_fxShaderOff[slot] : g_fxRemoveScript[slot];
        g_fxRef[k][slot] = 0;
        vrNvseRunOnMainLoop([ref, refForm, script] {
          double v = 0.0;

          if (refLive(ref, refForm) && script)
            vrNvseNumberRefNumbers(script, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v);
        }, "our car's effect off");
      }

      Logger::info(str::format("VR: Own car: effect '", FxSlotNames[slot], "' OFF the ", g_kinds[k].name, " (", why, ")"));
    }

    // each frame per car with its 3D: the effects wanted on / off, the placed ones moved onto the car, the controllers checked
    void fxFrame(Car& c, uint32_t k, float dt) {
      Frame fr = frameOf(c);

      // the placed effects taken away on the main loop (a load's clean-up): forgotten here
      if (g_fxReset[k].exchange(false)) {
        for (int s = 0; s < FxSlots; s++) {
          g_fxRef[k][s] = 0;

          if (g_fx[k][s].method != 3)
            g_fx[k][s].on = false;
        }
      }

      // d3d9.vrOwnCarFxDiag: the first drive of the session, 15 s of the three ways side by side
      if (g_fxDiagOn && !g_fxDiagDone && g_seatCar == k && seatIsDriver()) {
        g_fxDiagDone = true;
        g_fxDiagUntil = clockNow() + 15.0;
        Logger::info(str::format("VR: Own car: FX diag (d3d9.vrOwnCarFxDiag, 15 s): over the FRONT LEFT wheel the smoke CLONED onto the car (", g_fxForms[FxDiagClone].nif,
          "), over the FRONT RIGHT wheel the game's FXLightSmoke PLACED and moved with the car, on the whole car the effect shader Smoke01 (PlayMagicShaderVisuals); "
          "which ones move and follow the car decides d3d9.vrOwnCarFxMethod (now ", g_fxMethod, ")"));
      }

      bool diag = clockNow() < g_fxDiagUntil && g_seatCar == k;

      for (int s = 0; s < FxSlots; s++) {
        FxState& f = g_fx[k][s];
        bool want = s >= FxDiagClone ? diag : f.want;

        if (want && !f.on)
          fxStart(c, k, s);
        else if (!want && f.on)
          fxStop(c, k, s, s >= FxDiagClone ? "the diagnostic's 15 s are over" : "no longer wanted");

        if (!f.on) {
          // an effect placed after it was switched off (its main-loop job came late): taken away
          if (f.method == 2 && g_fxRef[k][s] && !g_fxAsking[k][s] && c.ref) {
            g_fxRef[k][s] = 0;
            uintptr_t ref = c.ref;
            uint32_t refForm = c.form;
            void* script = g_fxRemoveScript[s];
            vrNvseRunOnMainLoop([ref, refForm, script] {
              double v = 0.0;

              if (refLive(ref, refForm) && script)
                vrNvseNumberRefNumbers(script, reinterpret_cast<void*>(ref), 0.0f, 0.0f, 0.0f, 0.0f, v);
            }, "our car's late effect taken away");
          }

          continue;
        }

        uintptr_t root3d = 0;

        if (f.method == 2) {
          uintptr_t ref = g_fxRef[k][s];

          // the placed effect lost (a cell let go of it): placed again, at most every 2 s
          if (!ref || !ref3D(ref)) {
            f.placeRetry -= dt;

            if (ref && f.placeRetry <= 0.0f && !g_fxAsking[k][s]) {
              f.placeRetry = 2.0f;
              f.on = false;   // fxStart next frame
            }

            continue;
          }

          root3d = ref3D(ref);
          VrVector3 at = toWorld(fr, fxPoint(c, k, s));
          wr(root3d, VrGame::ObjectLocalTranslation, at);
          updateNode(root3d);
          f.syncIn -= dt;

          if (f.syncIn <= 0.0f) {
            f.syncIn = 1.0f;
            moveOnMainLoop(ref, at, false, 0.0f, false, "our car's effect kept at it");
          }
        } else if (f.method == 3 && f.clone) {
          root3d = reinterpret_cast<uintptr_t>(f.clone);
        }

        // the proof: the particle system's controller's last time, 0.5 s and 3 s after it came on
        if (root3d && f.ctlChecks < 2) {
          f.checkIn -= dt;

          if (f.checkIn <= 0.0f) {
            const char* what = "";
            float t = fxControllerTime(root3d, &what);

            if (f.ctlChecks == 0) {
              f.ctlTime = t;
              f.checkIn = 2.5f;
            } else {
              Logger::info(str::format("VR: Own car: effect '", FxSlotNames[s], "' (", f.method == 3 ? "cloned" : "placed", ") on the ", g_kinds[k].name, ": its ", what,
                "'s controller time ", f.ctlTime, " -> ", t, ": ", t < 0.0f || f.ctlTime < 0.0f ? "not readable (see it in the headset)"
                : t != f.ctlTime ? "ANIMATES" : "NOT animating (frozen)"));
            }

            f.ctlChecks++;
          }
        }
      }
    }

    void fxAllOff(Car& c, uint32_t k, const char* why) {
      for (int s = 0; s < FxSlots; s++) {
        g_fx[k][s].want = false;
        fxStop(c, k, s, why);
      }
    }

    // ---- the fire's stages (HP), its countdown, the burning driver ----
    void* g_hurtScript = nullptr;
    bool  g_hurtTried = false;
    GameSound g_fireLoop = { "FXFireBLP", 0x171219, nullptr, false };
    GameSound g_fireWhoosh = { "FXFireGasHigh", 0x035E6F, nullptr, false };

    void fireFrame(Car& c, uint32_t k, float dt) {
      bool here = g_seatCar == k;
      float hp = c.stateKnown ? std::max(0.0f, 1.0f - c.damage / std::max(1.0f, maxHpOf(k))) : 1.0f;
      int stage = !g_fireOn || !c.stateKnown ? 0 : c.destroyed ? (c.wreckPending ? 3 : 0) : hp <= 0.15f ? 3 : hp <= 0.25f ? 2 : hp <= 0.50f ? 1 : 0;
      VrVector3 engine = toWorld(frameOf(c), enginePoint(c, k));

      if (stage != c.fireStage) {
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s damage stage ", c.fireStage, " -> ", stage, " (HP ", hp * 100.0f, " %): ",
          stage == 0 ? "no smoke" : stage == 1 ? "SMOKE from the engine" : stage == 2 ? "heavy smoke" : str::format("ON FIRE: the wreck in ", g_fireSeconds, " s unless repaired over 15 %")));

        if (stage == 3) {
          c.fireLeft = g_fireSeconds;
          c.fireTick = 0.0f;

          if (const uint8_t* whoosh = gameSound(g_fireWhoosh))
            vrPlayGameSound(whoosh, VrGame::SoundFlag3D, engine, 1.0f, 1.0f);
        }

        c.fireStage = stage;
      }

      g_fx[k][FxSmoke].want = stage >= 1;
      g_fx[k][FxFire].want = stage == 3;

      // the fire's loop at the engine
      if (stage == 3) {
        if (c.fireSound == -1)
          if (const uint8_t* loop = gameSound(g_fireLoop))
            c.fireSound = vrPlayGameSound(loop, VrGame::SoundFlag3D, engine, 1.0f, 1.0f);

        soundSet(c.fireSound, engine, 1.0f, 1.0f);
      } else if (c.fireSound != -1 && !c.wreckPending) {
        vrStopGameSound(c.fireSound);
        c.fireSound = -1;
      }

      if (stage != 3 || c.destroyed)
        return;

      c.fireLeft -= dt;
      c.fireTick -= dt;

      // a second gone: a pulse (stronger near the end), the seated player burnt
      if (c.fireTick <= 0.0f) {
        c.fireTick = 1.0f;
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " BURNING: ", std::max(0.0f, c.fireLeft), " s to the explosion", here ? str::format(", the player in it burnt ", g_fireHurt, " HP") : std::string()));

        if (here && g_hapticsOn) {
          float amp = std::clamp((0.35f + 0.5f * (1.0f - c.fireLeft / std::max(1.0f, g_fireSeconds))) * g_hapticsAmp, 0.0f, 1.0f);
          g_pulseAmp = g_pulseLeft > 0.0f ? std::max(g_pulseAmp, amp) : amp;
          g_pulseLeft = std::max(g_pulseLeft, 0.12f);
          g_pulseNew = true;
        }

        if (here && g_fireHurt > 0.0f) {
          if (!g_hurtTried) {
            g_hurtTried = true;
            g_hurtScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\nplayer.DamageAV Health fA\nSetFunctionValue 1\nEnd\n");
            Logger::info(str::format("VR: Own car: the burning seat's script ", g_hurtScript ? "compiled" : "did NOT compile (no burn)"));
          }

          float hurt = g_fireHurt;
          vrNvseRunOnMainLoop([hurt] {
            double v = 0.0;
            uintptr_t self = player();

            if (self && g_hurtScript)
              vrNvseNumberRefNumbers(g_hurtScript, reinterpret_cast<void*>(self), hurt, 0.0f, 0.0f, 0.0f, v);
          }, "our burning car hurts its rider");
        }
      }

      if (c.fireLeft <= 0.0f)
        destroyCar(k, "it burned");
    }

    // ---- the wreck's flight: the hulk placed where the thrown car came down ----
    void* g_hulkScript = nullptr;
    bool  g_hulkTried = false;

    // 05/12 B (the personal tanks): the wreck = our plugin's STAT A20 / A21 (the game's destroyed model: the hull and its turret node),
    // placed where the tank was, the tank disabled, its box off; then the turret node thrown up and off, turning, laid on the ground
    void*    g_tankHulkScript[KindCount] = { };
    bool     g_tankHulkTried[KindCount] = { };
    std::atomic<uintptr_t> g_throwHulk { 0 };
    std::atomic<uint32_t>  g_throwKind { 0 };
    struct TurretThrow { uintptr_t hulk = 0; uint32_t form = 0, kind = 0; uintptr_t node = 0; VrVector3 rest = { }, v = { };
                         float spinX = 0.0f, spinY = 0.0f, t = 0.0f, wait = 0.0f, floorZ = 0.0f; bool live = false; };
    TurretThrow g_throw;

    void tankWreck(uint32_t k, uintptr_t ref, uint32_t form, uintptr_t colRef, uint32_t colForm, VrVector3 at, float yaw, float heading, float burning) {
      if (!g_tankHulkTried[k]) {
        g_tankHulkTried[k] = true;
        g_tankHulkScript[k] = vrNvseCompile(str::format("ref rWho\nref rH\nref rC\nref rF\nref rY\nfloat fA\nfloat fB\nfloat fC\nfloat fD\n"
          "Begin Function { rWho, fA, fB, fC, fD }\nlet rH := GetFormFromMod \"", pluginOf(k), "\" \"", k == 3 ? "A20" : "A21", "\"\n"
          "if eval IsFormValid rH\nlet rC := rWho.PlaceAtMe rH 1\nrC.SetAngle Z fA\nrWho.AuxVarSetRef \"FNVVRCarroCasco\" rC\n"
          "if fB > 0\nlet rF := GetFormFromMod \"FalloutNV.esm\" \"17120E\"\nif eval IsFormValid rF\nlet rY := rC.PlaceAtMe rF 1\n"
          "rWho.AuxVarSetRef \"FNVVRCarroFogoCasco\" rY\nendif\nendif\nendif\nrWho.Disable 0\nSetFunctionValue rC\nEnd\n").c_str());
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s wreck script (", pluginOf(k), " ", k == 3 ? "A20" : "A21", ") ",
          g_tankHulkScript[k] ? "compiled" : "did NOT compile (no wreck)"));
      }

      void* script = g_tankHulkScript[k];
      vrNvseRunOnMainLoop([k, ref, form, colRef, colForm, at, yaw, heading, burning, script] {
        if (!refLive(ref, form))
          return;

        if (setPosNow(ref, at))
          setYawNow(ref, yaw);

        void* hulk = nullptr;
        bool ok = script && vrNvseFormRefNumbers(script, reinterpret_cast<void*>(ref), heading, burning, 0.0f, 0.0f, hulk) && hulk;

        if (colRef && refLive(colRef, colForm) && collisionReady()) {
          if (uintptr_t body = carBody(ref3D(colRef)))
            reinterpret_cast<EnableCollisionFn>(EnableCollision)(body, nullptr, 0);
        }

        if (ok) {
          g_throwKind = k;
          g_throwHulk = reinterpret_cast<uintptr_t>(hulk);
        }

        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s WRECK ", ok ? "placed" : "NOT placed (its script)", " at ", at.x, " ", at.y, " ", at.z,
          ", heading ", heading, burning > 0.0f ? ", burning" : "", "; the tank disabled, its box off; its turret thrown next"));
      }, "a tank's wreck");
    }

    // each frame: the wreck's turret node flown (up 9 m/s, 2-4 m/s aside, turning) until it lies on the ground
    void tankWreckFrame(float dt) {
      if (uintptr_t hulk = g_throwHulk.exchange(0)) {
        g_throw = TurretThrow();
        g_throw.hulk = hulk;
        g_throw.form = rd<uint32_t>(hulk, VrGame::FormId);
        g_throw.kind = g_throwKind;
        g_throw.live = true;
        float a = impactRandom() * 6.2831853f, side = 2.0f + 2.0f * impactRandom();
        g_throw.v = v3(std::cos(a) * side, std::sin(a) * side, 9.0f);
        g_throw.spinX = (impactRandom() - 0.5f) * 6.0f;
        g_throw.spinY = (impactRandom() - 0.5f) * 6.0f;
        g_throw.floorZ = g_throw.kind == 3 ? -1.40f : 0.0f;   // the turret's lowest point under its node (m): it lies on the ground there
      }

      TurretThrow& th = g_throw;

      if (!th.live)
        return;

      if (!refLive(th.hulk, th.form)) {
        th.live = false;
        return;
      }

      uintptr_t root = ref3D(th.hulk);

      if (!th.node) {
        th.wait += dt;

        if (root)
          th.node = vrFindGameObject(root, th.kind == 3 ? "TanqueCanhaoWreckTurret" : "TanqueAAWreckTurret", 6);

        if (th.node)
          th.rest = rd<VrVector3>(th.node, VrGame::ObjectLocalTranslation);
        else if (th.wait > 3.0f) {
          th.live = false;
          Logger::info("VR: Own car: the wreck's turret NOT found (its 3D not loaded in 3 s): left on the hull");
        }

        return;
      }

      if (!root || !under(th.node, root)) {
        th.live = false;
        return;
      }

      th.t += dt;
      VrVector3 off = v3(th.v.x * th.t, th.v.y * th.t, th.v.z * th.t - 4.905f * th.t * th.t);
      bool down = th.t > 0.3f && off.z <= th.floorZ;

      if (down)
        off.z = th.floorZ;

      float rx[9], ry[9], m[9];
      rotX(th.spinX * th.t, rx);
      rotY(th.spinY * th.t, ry);
      mul(rx, ry, m);
      wr(th.node, VrGame::ObjectLocalRotation, m);
      wr(th.node, VrGame::ObjectLocalTranslation, th.rest + off * U);
      updateNode(root);

      if (down) {
        th.live = false;
        Logger::info(str::format("VR: Own car: the wreck's turret came down ", std::hypot(off.x, off.y), " m away after ", th.t, " s"));
      }
    }

    void wreckFrame(Car& c, uint32_t k, float dt) {
      if (!c.wreckPending)
        return;

      c.wreckLeft -= dt;

      if (c.wreckLeft > 0.0f)
        return;

      c.wreckPending = false;
      c.stateDirty = true;

      if (!g_hulkTried) {
        g_hulkTried = true;
        g_hulkScript = vrNvseCompile("ref rWho\nref rH\nref rC\nref rF\nref rY\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let rH := GetFormFromMod \"FalloutNV.esm\" \"0225E8\"\nif eval IsFormValid rH\nlet rC := rWho.PlaceAtMe rH 1\nrC.SetAngle Z fA\n"
          "rWho.AuxVarSetRef \"FNVVRCarroCasco\" rC\n"
          "if fB > 0\nlet rF := GetFormFromMod \"FalloutNV.esm\" \"17120E\"\nif eval IsFormValid rF\nlet rY := rC.PlaceAtMe rF 1\nrWho.AuxVarSetRef \"FNVVRCarroFogoCasco\" rY\nendif\nendif\n"
          "endif\nrWho.Disable 0\nSetFunctionValue 1\nEnd\n");
        Logger::info(str::format("VR: Own car: the hulk script ", g_hulkScript ? "compiled" : "did NOT compile (no hulk)"));
      }

      uintptr_t ref = c.ref, colRef = c.colRef;
      uint32_t form = c.form, colForm = c.colForm;
      VrVector3 at = c.p * U;
      float yaw = c.yaw;
      float heading = std::fmod(c.yaw / D2R + 360.0f, 360.0f);
      float burning = g_fireOn ? 1.0f : 0.0f;
      fxAllOff(c, k, "the wreck");
      vrStopGameSound(c.fireSound);   // the car goes (disabled): its fire's loop with it
      c.fireSound = -1;
      // 05/12 B: a tank leaves the game's own wreck and its turret thrown off (tankWreck / tankWreckFrame)
      if (g_kinds[k].tank) {
        tankWreck(k, ref, form, colRef, colForm, at, yaw, heading, burning);
        writeState(k);
        return;
      }

      vrNvseRunOnMainLoop([ref, form, colRef, colForm, at, yaw, heading, burning] {
        if (!refLive(ref, form))
          return;

        if (setPosNow(ref, at))
          setYawNow(ref, yaw);

        double v = 0.0;

        if (g_hulkScript)
          vrNvseNumberRefNumbers(g_hulkScript, reinterpret_cast<void*>(ref), heading, burning, 0.0f, 0.0f, v);

        if (colRef && refLive(colRef, colForm) && collisionReady()) {
          if (uintptr_t body = carBody(ref3D(colRef)))
            reinterpret_cast<EnableCollisionFn>(EnableCollision)(body, nullptr, 0);
        }

        Logger::info(str::format("VR: Own car: the hulk (Car01HulkBodyStatic) placed where the wreck came down (", at.x, " ", at.y, " ", at.z, ", heading ", heading,
          burning > 0.0f ? "), burning (FXFireMed01 on it)" : ")", "; the car disabled, its box off"));
      }, "our car's hulk");
      writeState(k);
    }

    // ---- the rear wheels' smoke and dust ----
    void tyreFxFrame(Car& c, uint32_t k, float dt, bool driver) {
      float speed = flat(c.v);
      Frame fr = frameOf(c);
      float side = std::fabs(vrDot(c.v, fr.rl));
      bool rearDown = c.contact[2] || c.contact[3];
      uint32_t material = 0xFF;
      bool dirt = surfaceOf(c.groundCol[2], c.groundLayer[2], material) == SurfDirt;
      bool slide = rearDown && (side > 2.5f || (c.handbrake && speed > 3.0f) || g_spinning);
      bool burnout = rearDown && driver && c.throttle > 0.8f && c.driveGripCut;
      bool smoke = g_tyreSmokeOn && !dirt && (slide || burnout);
      bool dust = g_tyreSmokeOn && dirt && rearDown && (speed > 7.0f || slide || burnout);

      c.skidSmokeHold = smoke ? 1.2f : std::max(0.0f, c.skidSmokeHold - dt);
      c.dustHold = dust ? 1.5f : std::max(0.0f, c.dustHold - dt);
      g_fx[k][FxTyreSmoke].want = c.skidSmokeHold > 0.0f && !c.destroyed;
      g_fx[k][FxDust].want = c.dustHold > 0.0f && !c.destroyed;
    }

    // ---- the tyre marks ----
    constexpr uint32_t MostMarks = 72;
    struct Mark { void* node = nullptr; bool on = false; double at = 0.0; VrVector3 pos = { }; float rot[9] = { }; };
    Mark     g_marks[KindCount][MostMarks];
    uint32_t g_markNext[KindCount] = { };
    uint32_t g_marksLaid = 0, g_marksFailed = 0;
    const char* const MarkPath = "Meshes\\FNVVR\\Carro\\MarcaPneu.nif";

    void marksDrop(uint32_t k) {
      for (Mark& m : g_marks[k]) {
        if (m.node)
          vrNodeAssign(&m.node, nullptr);
        m = Mark();
      }
    }

    // a mark laid under wheel i where it is now (the ground's plane, the car's heading)
    void markLay(Car& c, uint32_t k, int i) {
      Mark& m = g_marks[k][g_markNext[k] % MostMarks];
      g_markNext[k]++;

      if (!m.node) {
        void* copy = cloneModel(MarkPath);

        if (!copy) {
          if (g_marksFailed++ < 3)
            Logger::warn(str::format("VR: Own car: the tyre mark '", MarkPath, "' NOT read (the 'FNVVR Veiculos' mod without it?): no marks"));
          return;
        }

        vrNodeAssign(&m.node, copy);
        nodeMethod<AttachChildFn>(reinterpret_cast<void*>(c.root), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(c.root), copy, 1);
      }

      Frame fr = frameOf(c);
      VrVector3 n = unit(v3(-c.gradX, -c.gradY, 1.0f), v3(0.0f, 0.0f, 1.0f));
      VrVector3 f = unit(fr.fl - n * vrDot(fr.fl, n), fr.fl);
      VrVector3 r = unit(cross(f, n), fr.rl);
      VrVector3 xy = toWorld(fr, v3(c.wheelLocal[i].x, c.wheelLocal[i].y, 0.0f));
      float groundZ = c.ground[i] + (c.flat[i] ? c.flatDrop[i] : 0.0f);
      m.pos = v3(xy.x, xy.y, (groundZ + 0.025f) * U);
      const float rot[9] = { r.x, f.x, n.x, r.y, f.y, n.y, r.z, f.z, n.z };
      std::memcpy(m.rot, rot, sizeof(rot));
      m.on = true;
      m.at = clockNow();
      g_marksLaid++;
    }

    // each frame per car with its 3D: marks laid under the sliding wheels, every mark put back where it lies in the world (it is a child
    // of the moving root), the old ones hidden
    void marksFrame(Car& c, uint32_t k, float dt, bool driver) {
      if (!g_marksOn || !c.root)
        return;

      Frame fr = frameOf(c);
      float side = std::fabs(vrDot(c.v, fr.rl));
      float fwd = vrDot(c.v, fr.fl);
      float speed = flat(c.v);
      bool hardBrake = driver && c.brake > 0.7f && fwd > 4.0f;
      bool burnout = driver && c.throttle > 0.8f && c.driveGripCut;

      for (int i = 0; i < 4; i++) {
        bool rear = i >= 2;
        bool sliding = c.contact[i] && speed > 1.0f && (side > 2.5f || hardBrake || g_spinning || (rear && (c.handbrake || burnout)));

        if (!sliding) {
          c.markTravel[i] = 0.45f;   // the next slide starts with a mark
          continue;
        }

        c.markTravel[i] += std::max(speed, burnout ? 3.0f : 0.0f) * dt;

        if (c.markTravel[i] >= 0.45f) {
          c.markTravel[i] = 0.0f;
          markLay(c, k, i);
        }
      }

      // the marks onto the root's frame as writePose writes it this frame: local = R^T (world - origin) / scale, rotation R^T M, scale
      // 1 / the root's
      const float R[9] = { fr.r.x, fr.f.x, fr.u.x, fr.r.y, fr.f.y, fr.u.y, fr.r.z, fr.f.z, fr.u.z };
      VrVector3 o = fr.o;
      float scale = std::max(0.01f, g_kinds[k].scale);
      double now = clockNow();
      bool any = false;

      for (Mark& m : g_marks[k]) {
        if (!m.node)
          continue;

        uintptr_t node = reinterpret_cast<uintptr_t>(m.node);

        if (m.on && (now - m.at > g_markSeconds || vrLength(m.pos - o) > 150.0f * U))
          m.on = false;

        setCulled(node, !m.on);

        if (!m.on)
          continue;

        any = true;
        VrVector3 d = m.pos - o;
        // R is row-major: R[row*3+col], its columns the root's axes
        VrVector3 local = v3(R[0] * d.x + R[3] * d.y + R[6] * d.z, R[1] * d.x + R[4] * d.y + R[7] * d.z, R[2] * d.x + R[5] * d.y + R[8] * d.z) * (1.0f / scale);
        float lr[9];

        for (int a = 0; a < 3; a++)
          for (int b = 0; b < 3; b++)
            lr[a * 3 + b] = R[0 * 3 + a] * m.rot[0 * 3 + b] + R[1 * 3 + a] * m.rot[1 * 3 + b] + R[2 * 3 + a] * m.rot[2 * 3 + b];

        wr(node, VrGame::ObjectLocalRotation, lr);
        wr(node, VrGame::ObjectLocalTranslation, local);
        wr<float>(node, VrGame::ObjectLocalScale, 1.0f / scale);
      }

      if (any)
        c.dirty = true;   // the root (and the marks under it) updated this frame
    }

    // the car's reference gone or a load: every effect of it forgotten (the placed ones go with the world or the next clean-up)
    void fxRootLost(uint32_t k);

    void fxForget(uint32_t k) {
      fxRootLost(k);

      for (int s = 0; s < FxSlots; s++) {
        g_fx[k][s] = FxState();
        g_fxRef[k][s] = 0;
        g_fxAsking[k][s] = false;
      }
    }

    std::string fxOnList(uint32_t k) {
      std::string s;

      for (int i = 0; i < FxSlots; i++)
        if (g_fx[k][i].on)
          s += str::format(" ", FxSlotNames[i], g_fx[k][i].method == 1 ? " (shader)" : g_fx[k][i].method == 2 ? (g_fxRef[k][i] ? " (placed)" : " (placing)")
            : g_fx[k][i].method == 3 ? " (cloned)" : " (none drawn)");

      return s.empty() ? std::string(" none") : s;
    }

    // the car's 3D changed or gone: the clones and marks on the old root forgotten (released)
    void fxRootLost(uint32_t k) {
      for (int s = 0; s < FxSlots; s++) {
        FxState& f = g_fx[k][s];

        if (f.clone)
          vrNodeAssign(&f.clone, nullptr);

        if (f.method == 3)
          f.on = false;
      }

      marksDrop(k);
    }

    void board(uint32_t k, int s) {
      Car& c = g_cars[k];
      g_seatCar = k;
      g_seatIndex = s;
      g_seatAt = clockNow();
      g_fitTime = 0.0f;
      g_fitSaid = false;
      g_third = g_kinds[k].tank && vrOwnTankSetting(2) == 1;   // 05/12 B: a tank boarded in our third person when asked (the game has none)
      g_wheelHeld[0] = g_wheelHeld[1] = false;
      g_pinOn[0] = g_pinOn[1] = false;
      g_wheelTurn = 0.0f;
      c.asleep = false;
      c.settle = std::max(c.settle, 0.5f);
      VrGameCameraPose reset;
      vrWarthogEyeSmoothFrame(reset, -1.0f);   // the eyes' yaw smoothing starts fresh
      const KindRow& row = g_kinds[k];
      VrVector3 at = seatWorld(c, s);
      // 30/11 later: every seat's pelvis point in the world now (the buggy's rear one checked against the drawn car)
      std::string all;

      for (uint32_t i = 0; i < row.seatCount; i++) {
        VrVector3 w = seatWorld(c, int(i));
        all += str::format(i ? "; " : "", i, " ", row.seats[i].driver ? "driver" : "passenger", " ", w.x, " ", w.y, " ", w.z, " (local m ", c.seatLocal[i].x, " ",
          c.seatLocal[i].y, " ", c.seatLocal[i].z, ", facing ", row.seats[i].facing, ")");
      }

      Logger::info(str::format("VR: Own car: boarded the ", row.name, ", seat ", s, " (", row.seats[s].driver ? "the driver's: it drives" : "a passenger's: it rides",
        row.seats[s].facing != 0.0f ? str::format(", facing ", row.seats[s].facing, " degrees from the car's forward") : std::string(),
        "); the seat at ", at.x, " ", at.y, " ", at.z, ", fit kept ", g_fit[k][s].x / U * 100.0f, " ", g_fit[k][s].y / U * 100.0f, " ",
        g_fit[k][s].z / U * 100.0f, " cm; the car at ", c.p.x * U, " ", c.p.y * U, " ", c.p.z * U, " heading ", c.yaw / D2R, "; its seats: ", all));
      g_riderRefused.clear();
      g_riderScanIn = 3.0f;
      // 02/12: placed on the car where it is and riding along at once (a delivered or called car had none there)
      collisionJob(k, true, g_lifeMovingCol ? "the player boarded" : "the player boarded (no riding box: off)");
      ridersScan(k, "the player boarded");
    }

    void leave(const char* why, bool place) {
      if (!g_seatCar)
        return;

      uint32_t k = g_seatCar;
      Car& c = g_cars[k];
      int s = g_seatIndex;
      uintptr_t self = player();
      std::string how = "not moved";

      if (place && self && c.have) {
        VrVector3 spot;

        // 30/11 later: placed on the game's main loop (moveOnMainLoop), never from here
        if (exitSpot(c, k, s, spot, how) && moveOnMainLoop(self, spot, false, 0.0f, true, "the player out of our car")) {
          how = str::format(how, " (", spot.x, " ", spot.y, " ", spot.z, ", on the main loop)");
        } else if (place) {
          VrVector3 top = toWorld(frameOf(c), v3(0.0f, 0.0f, g_kinds[k].height * g_kinds[k].scale + 0.1f));

          if (moveOnMainLoop(self, top, false, 0.0f, true, "the player out of our car (its roof)"))
            how = "on its roof (no free side; on the main loop)";
        }
      }

      if (seatIsDriver()) {
        soundsOff(c);
        g_controls = Controls();
      }

      // 30/11 later: the horn off, the followers out with him (beside the car, or brought to him when it is not there)
      g_hornHeld = false;
      hornStop("out of the seat");
      ridersRelease(str::format("the player out: ", why).c_str(), place);

      g_seatCar = 0;
      g_seatIndex = -1;
      g_seatLeftAt = clockNow();
      g_third = false;
      g_wheelHeld[0] = g_wheelHeld[1] = false;
      g_pinOn[0] = g_pinOn[1] = false;
      c.settle = std::max(c.settle, 2.0f);
      c.asleep = false;
      VrGameCameraPose reset;
      vrWarthogEyeSmoothFrame(reset, -1.0f);
      Logger::info(str::format("VR: Own car: out of the ", g_kinds[k].name, " (", why, "): ", how, "; first person kept (the game's view never changed)"));
    }

    // ---- the wheel by the hands (the driver) ----
    void wheelHands(const VrOwnCarInput& in, Car& c, uint32_t k, float dt, bool& takeGrips) {
      takeGrips = true;   // the driver's grips are the wheel's (never a grab of something)

      if (!c.steering || !c.have) {
        g_wheelHeld[0] = g_wheelHeld[1] = false;
        g_pinOn[0] = g_pinOn[1] = false;
        return;
      }

      Frame fr = frameOf(c);
      VrVector3 centre = toWorld(fr, c.steerLocal);
      float rim = c.rim ? vrLength(c.rimLocal - c.steerLocal) * U : 0.17f * U;
      int before = int(g_wheelHeld[0]) + int(g_wheelHeld[1]);

      for (int h = 0; h < 2; h++) {
        bool was = g_wheelHeld[h];
        float dist = vrLength(in.hand[h] - centre);
        // 30/11 later: armed, the right hand (the gun's) never takes the wheel
        g_wheelHeld[h] = in.tracked[h] && in.grip[h] && (was || dist < rim + 0.10f * U) && !(h == 1 && g_weaponOut);

        if (g_wheelHeld[h] != was)
          Logger::info(str::format("VR: Own car: the wheel ", g_wheelHeld[h] ? "taken" : "let go", " by the ", h ? "right" : "left", " hand (",
            dist / U * 100.0f, " cm from its centre, its rim ", rim / U * 100.0f, " cm)"));
      }

      int count = int(g_wheelHeld[0]) + int(g_wheelHeld[1]);
      auto angleOf = [&] (const VrVector3& v) { return std::atan2(vrDot(v, fr.u), vrDot(v, fr.r)) / D2R; };
      float now = count == 2 ? angleOf(in.hand[1] - in.hand[0]) : count == 1 ? angleOf(in.hand[g_wheelHeld[1] ? 1 : 0] - centre) : 0.0f;

      if (count == 0) {
        g_wheelTurn = 0.0f;
      } else if (count != before || count != g_wheelCount) {
        g_wheelLast = now;
      } else {
        float d = std::remainder(now - g_wheelLast, 360.0f);
        g_wheelTurn = std::clamp(g_wheelTurn + d, -g_wheelDegrees * 1.5f, g_wheelDegrees * 1.5f);
        g_wheelLast = now;
      }

      g_wheelCount = count;
      g_wheelSaid += dt;

      if (count && g_wheelSaid >= 2.0f) {
        g_wheelSaid = 0.0f;
        Logger::info(str::format("VR: Own car: the wheel held by ", count, " hand(s), turned ", g_wheelTurn, " degrees (", -g_wheelTurn / g_wheelDegrees, " of the lock)"));
      }

      for (int h = 0; h < 2; h++) {
        g_pinOn[h] = g_wheelHeld[h];

        if (g_wheelHeld[h]) {
          VrVector3 v = in.hand[h] - centre;
          v = v - fr.f * vrDot(v, fr.f);
          float l = vrLength(v);
          VrVector3 pin = l > 1e-3f ? centre + v * (rim / l) : centre + fr.r * (h ? rim : -rim);
          // 30/11 later: kept in the car's own frame (metres), put in the world when asked, on the car as drawn that frame
          VrVector3 rel = (pin - fr.o) * (1.0f / U);
          g_pinAt[h] = v3(vrDot(rel, fr.r), vrDot(rel, fr.f), vrDot(rel, fr.u));
        }
      }

      (void) k;
    }

    // ---- finding our cars (each 2 s while one is not known, and after a load) ----
    void findCars(float dt) {
      g_findIn -= dt;

      if (g_findIn > 0.0f)
        return;

      g_findIn = 2.0f;
      uintptr_t self = player();

      for (uint32_t k = 1; k < KindCount; k++) {
        Car& c = g_cars[k];

        if (c.ref && refLive(c.ref, c.form))
          continue;

        // 05/12: each row's own plugin (the personal tanks' may be off)
        if (pluginIndex(pluginOf(k)) < 0)
          continue;

        compileKind(k);
        void* form = nullptr;

        if (!g_find[k] || !self || !vrNvseForm(g_find[k], reinterpret_cast<void*>(self), form) || !form)
          continue;

        Car fresh;
        c = fresh;
        c.ref = reinterpret_cast<uintptr_t>(form);
        c.form = rd<uint32_t>(c.ref, VrGame::FormId);
        VrVector3 at = rd<VrVector3>(c.ref, VrGame::RefLocation);
        uint32_t flags = rd<uint32_t>(c.ref, VrGame::FormFlags);
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " found (ref ", std::hex, c.form, ", flags 0x", flags, std::dec,
          (flags & 0x400) ? " persistent" : " NOT persistent", ") at ", at.x, " ", at.y, " ", at.z, ", ", vrLength(at - rd<VrVector3>(self, VrGame::RefLocation)) / U,
          " m from the player"));
        readState(k);
        // 30/11 later: the reference's own scale = the row's (the Havok box is loaded at it); on the main loop
        static void* scaleScript = nullptr;

        if (!scaleScript)
          scaleScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\nlet fB := rWho.GetScale\n"
            "if eval (fB - fA) > 0.01 || (fA - fB) > 0.01\nrWho.SetScale fA\nendif\nSetFunctionValue fB\nEnd\n");

        if (scaleScript) {
          uintptr_t ref = c.ref;
          uint32_t form = c.form, gen = g_clearGen;
          // 01/12: back to the scale the reference had in b28a (the row's before d3d9.vrOwnCarSize; the drawn root is written at the
          // row's with the pose): cdd5 made it 1.4375 and the Barbie car was drawn glowing cyan in that session (which of the two changes
          // did it is not proven: the box in its NIF is gone too)
          float want = g_kinds[k].scale / sizeOf(k);
          const char* name = g_kinds[k].name;
          vrNvseRunOnMainLoop([ref, form, want, name, gen] {
            if (gen != g_clearGen || !refLive(ref, form))
              return;

            double was = 0.0;
            bool ran = vrNvseNumberRefNumbers(scaleScript, reinterpret_cast<void*>(ref), want, 0.0f, 0.0f, 0.0f, was);
            Logger::info(str::format("VR: Own car: the ", name, "'s reference scale ", ran ? str::format(was) : std::string("?"),
              std::fabs(was - want) > 0.01 ? str::format(" -> ", want, " (made the row's)") : std::string(" (the row's)")));
          }, "our car's scale");
        }
      }
    }

    double g_costLogAt = 0.0;
  }


  // ================================================================================================================================

  void vrOwnCarConfigure(bool on, bool diag, float gravity, float speedScale, float grip, float eyeAbove, float wheelDegrees,
                         bool ram, float ramForce, float ramDamage, float ramThrow, bool sounds) {
    g_on = on;
    g_diag = diag;
    g_gravity = std::clamp(gravity, 1.0f, 30.0f);
    g_speedScale = std::clamp(speedScale, 0.2f, 3.0f);
    g_grip = std::clamp(grip, 0.2f, 3.0f);
    g_eyeAbove = std::clamp(eyeAbove, 0.2f, 1.5f);
    g_wheelDegrees = std::clamp(wheelDegrees, 20.0f, 540.0f);
    g_ramOn = ram;
    g_ramForce = std::clamp(ramForce, 0.0f, 50.0f);
    g_ramDamage = std::clamp(ramDamage, 0.0f, 50.0f);
    g_ramThrow = std::clamp(ramThrow, 0.0f, 3.0f);
    g_soundsOn = sounds;
    Logger::info(str::format("VR: Own car: d3d9.vrOwnCar ", on ? "on" : "off", " (our cars, ", Plugin, "; no Halo Warthog), gravity ", g_gravity,
      " m/s2, speed x", g_speedScale, ", grip x", g_grip, ", eyes ", g_eyeAbove * 100.0f, " cm over the pelvis, the wheel's lock ", g_wheelDegrees,
      " degrees, hits ", ram ? "on" : "off", " (force ", g_ramForce, "/(m/s), damage ", g_ramDamage, "/(m/s over 3)^2, throw x", g_ramThrow, "), engine sounds ",
      sounds ? "on" : "off", ", logs ", diag ? "on" : "off"));
  }


  void vrOwnCarConfigureMore(bool horn, bool followers, float followerRange, float riderSitDown, float size) {
    // 30/11 later (user: "o bug e o da barbie estao no tamanho errado pequeno"): the rows' scales (the Warthog path's approved 1.25 / 1.15)
    // times d3d9.vrOwnCarSize; the seats, wheels, box and steering wheel are all read x the row's scale, so they follow; the drawn root's
    // scale is written with the pose every frame (writePose)
    static bool scaled = false;

    if (!scaled) {
      scaled = true;
      g_size = std::clamp(size, 0.5f, 2.0f);

      for (uint32_t k = 1; k < KindCount; k++)
        if (!g_kinds[k].tank)   // 05/12: the tanks at their own size
          g_kinds[k].scale *= g_size;

      Logger::info(str::format("VR: Own car: d3d9.vrOwnCarSize x", g_size, ": the Barbie car drawn at ", g_kinds[1].scale, ", the buggy at ", g_kinds[2].scale,
        " (the Warthog path's 1.25 / 1.15 x it)"));
    }

    g_hornOn = horn;
    g_followersOn = followers;
    g_followerRange = std::clamp(followerRange, 2.0f, 200.0f);
    g_riderSitDown = std::clamp(riderSitDown, 0.0f, 120.0f);
    Logger::info(str::format("VR: Own car: the horn ", horn ? "on (the driver's right stick click; no bullet time from it while driving)" : "off",
      " (d3d9.vrOwnCarHorn); followers ", followers ? str::format("into the free passenger seats within ", g_followerRange, " m") : std::string("never seated"),
      " (d3d9.vrOwnCarFollowers / FollowerRange), the chair sit's pelvis ", g_riderSitDown, " units over the root (d3d9.vrOwnCarRiderSitDown)"));
  }


  void vrOwnCarConfigureFeel(bool impactSounds, bool haptics, float hapticsAmp, float rumble) {
    g_impactSoundsOn = impactSounds;
    g_hapticsOn = haptics;
    g_hapticsAmp = std::clamp(hapticsAmp, 0.0f, 2.0f);
    g_rumbleAmp = std::clamp(rumble, 0.0f, 3.0f);
    Logger::info(str::format("VR: Own car: impact sounds ", impactSounds ? "on (walls, landings, kerbs, people run over, splashes; FalloutNV.esm's own sounds by the surface)" : "off",
      " (d3d9.vrOwnCarImpactSounds); controller pulses ", haptics ? str::format("on x", g_hapticsAmp) : std::string("off"), " (d3d9.vrOwnCarHaptics / HapticsAmp), the driver's engine rumble x",
      g_rumbleAmp, g_rumbleAmp > 0.0f ? "" : " (none)", " (d3d9.vrOwnCarHapticsRumble)"));
  }


  void vrOwnCarConfigureTyres(bool on, int hits) {
    g_tyresOn = on;
    g_tyreHitsToBurst = uint32_t(std::clamp(hits, 1, 20));

    if (on)
      hookProjectileHits();

    Logger::info(str::format("VR: Own car: tyres ", on ? str::format("puncturable: ", g_tyreHitsToBurst, " bullet / laser hit(s) within the tyre's radius + 30 cm of its wheel burst it, "
      "a grenade on the box bursts those within 1.5 m; repaired by the service, a replacement or the heal to full HP") : std::string("off"),
      " (d3d9.vrOwnCarTyres / TyreHits)"));
  }


  void vrOwnCarConfigureEffects(bool tyreVisible, bool fire, float fireSeconds, float fireHurt, int fxMethod, bool fxDiag, bool tyreSmoke, bool marks,
                                float markSeconds, bool wreckFlight, int wreckExplosion) {
    g_tyreVisible = tyreVisible;
    g_fireOn = fire;
    g_fireSeconds = std::clamp(fireSeconds, 1.0f, 120.0f);
    g_fireHurt = std::clamp(fireHurt, 0.0f, 100.0f);
    g_fxMethod = std::clamp(fxMethod, 0, 3);
    g_fxDiagOn = fxDiag;
    g_tyreSmokeOn = tyreSmoke;
    g_marksOn = marks;
    g_markSeconds = std::clamp(markSeconds, 2.0f, 600.0f);
    g_wreckFlight = wreckFlight;
    g_wreckExplosion = std::clamp(wreckExplosion, 0, 1);
    Logger::info(str::format("VR: Own car: effects: a burst tyre drawn as its rim ", tyreVisible ? "on" : "off", " (d3d9.vrOwnCarTyreVisible); fire ",
      fire ? str::format("on: smoke at 50 % HP, fire at 15 % with ", g_fireSeconds, " s to the wreck, the rider burnt ", g_fireHurt, " HP/s") : std::string("off"),
      " (d3d9.vrOwnCarFire / FireSeconds / FireHurt); the effects' way ", g_fxMethod == 0 ? "none (sound only)" : g_fxMethod == 1 ? "1 the effect shader on the car" : g_fxMethod == 2
      ? "2 the game's effect placed and moved with the car" : "3 the effect's NIF cloned onto the car", " (d3d9.vrOwnCarFxMethod), the 15 s diagnostic ", fxDiag ? "on" : "off",
      " (d3d9.vrOwnCarFxDiag); tyre smoke / dust ", tyreSmoke ? "on" : "off", " (d3d9.vrOwnCarTyreSmoke); tyre marks ", marks ? str::format("on, ", g_markSeconds, " s") : std::string("off"),
      " (d3d9.vrOwnCarSkidMarks / MarkSeconds); the wreck ", wreckFlight ? "thrown, its hulk where it lands" : "at once", ", its explosion ",
      g_wreckExplosion ? "VertibirdExplosion" : "LargeExplosion", " (d3d9.vrOwnCarWreckFlight / WreckExplosion)"));
  }


  bool vrOwnCarHaptics(float amp[2], float& seconds) {
    amp[0] = amp[1] = 0.0f;
    seconds = 0.0f;

    // 05/12: a tank's gun fired (both hands)
    if (g_on && g_seatCar && g_kinds[g_seatCar].tank && vrOwnTankHaptics(amp, seconds))
      return true;

    if (!g_on || !g_hapticsOn || !g_seatCar) {
      g_pulseNew = false;
      return false;
    }

    // an impact's pulse: both hands
    if (g_pulseNew) {
      g_pulseNew = false;
      amp[0] = amp[1] = g_pulseAmp;
      seconds = std::max(0.03f, g_pulseLeft);
      g_pulses++;
      g_pulseMost = std::max(g_pulseMost, g_pulseAmp);
      return true;
    }

    // the driver's engine (not over a pulse still running): the hands on the wheel, or both when none holds it
    if (g_pulseLeft > 0.0f || g_rumbleAmp <= 0.0f || !seatIsDriver())
      return false;

    const Car& c = g_cars[g_seatCar];

    if (!c.have || c.destroyed)
      return false;

    float share = std::clamp(flat(c.v) / std::max(5.0f, g_kinds[g_seatCar].topSpeed * g_speedScale), 0.0f, 1.0f);
    // 04/12 later (tyres): each rim on the road shakes it more with the speed
    int rims = int(c.flat[0]) + int(c.flat[1]) + int(c.flat[2]) + int(c.flat[3]);
    float r = std::clamp((0.015f + 0.035f * share + 0.03f * c.throttle + 0.04f * std::min(1.0f, c.rough) + 0.05f * float(rims) * share) * g_rumbleAmp, 0.0f, 0.3f);
    bool held = g_wheelHeld[0] || g_wheelHeld[1];

    for (int h = 0; h < 2; h++)
      amp[h] = !held || g_wheelHeld[h] ? r : 0.0f;

    seconds = 0.03f;
    g_rumbleFrames++;
    g_rumbleSum += r;
    g_rumbleMost = std::max(g_rumbleMost, r);
    return true;
  }


  namespace {
    // 05/12 (the personal tanks; user: "driving as in the game: the tank moves in the direction of the stick; classic as a menu option"):
    // d3d9.vrOwnTankStickMode 0: the left stick's way taken in the view (the head's heading): the hull turns toward it on its tracks and
    // drives once it faces it (back: it backs that way); 1 classic: the stick forward / back drives / backs, its X turns the hull
    // (05/12 B: the mode as the VR menu / d3d9.vrOwnTankStickMode say: vrOwnTankSetting(1))
    bool g_bWas = true, g_wantSwitchSeat = false, g_seatClickWas = true;

    void tankDrive(const VrOwnCarInput& in, Car& c, float dt) {
      float step = std::clamp(dt, 0.0f, 0.1f);
      float wantT = 0.0f, wantB = 0.0f, wantS = 0.0f;
      float mag = std::hypot(in.move.x, in.move.y);
      // 06/12 (user: "ao virar com o analogico right o tanque tem que virar junto tambem"): 'Tanques: analogico direito' = Vira o tanque
      // (default): the right stick's X steers the HULL (on the spot standing, a steering turn moving; at its turn rate, never a jump: the view
      // rides it through the vehicle comfort's smoothing and tunnel); the left stick then drives classic (Y forward / back, X turns too)
      const bool hullStick = vrOwnTankRightStickMode() == 0;
      float rx = hullStick && std::fabs(in.turn.x) > 0.15f ? std::clamp((in.turn.x - (in.turn.x > 0.0f ? 0.15f : -0.15f)) / 0.85f, -1.0f, 1.0f) : 0.0f;

      if (vrOwnTankSetting(1) == 1 || hullStick) {
        wantT = std::clamp((in.move.y - 0.15f) / 0.85f, 0.0f, 1.0f);
        wantB = std::clamp((-in.move.y - 0.15f) / 0.85f, 0.0f, 1.0f);
        wantS = std::fabs(in.move.x) > 0.15f ? std::clamp((in.move.x - (in.move.x > 0.0f ? 0.15f : -0.15f)) / 0.85f, -1.0f, 1.0f) : 0.0f;
      } else if (mag > 0.2f) {
        float view = in.headKnown && std::hypot(in.headForward.x, in.headForward.y) > 0.1f ? std::atan2(in.headForward.x, in.headForward.y) : c.yaw;
        float error = std::remainder(view + std::atan2(in.move.x, in.move.y) - c.yaw, 6.2831853f);
        float drive = std::clamp((mag - 0.2f) / 0.8f, 0.0f, 1.0f);

        if (std::fabs(error) <= 110.0f * D2R) {
          wantS = std::clamp(error / (30.0f * D2R), -1.0f, 1.0f);
          wantT = drive * std::clamp(1.0f - std::fabs(error) / (75.0f * D2R), 0.0f, 1.0f);
        } else {
          float back = std::remainder(error - 3.1415927f, 6.2831853f);
          wantS = std::clamp(back / (30.0f * D2R), -1.0f, 1.0f);
          wantB = drive * std::clamp(1.0f - std::fabs(back) / (75.0f * D2R), 0.0f, 1.0f);
        }
      }

      if (rx != 0.0f)
        wantS = std::clamp(wantS + rx, -1.0f, 1.0f);

      // the turn by the right stick logged: once it ends (stick, hull turned, its rate's most, the turret off the hull)
      {
        static bool turning = false;
        static float startYaw = 0.0f, rateMost = 0.0f, stickMost = 0.0f, held = 0.0f;

        if (rx != 0.0f) {
          if (!turning) {
            turning = true;
            startYaw = c.yaw;
            rateMost = stickMost = held = 0.0f;
          }

          held += step;
          rateMost = std::max(rateMost, std::fabs(c.yawRate));
          stickMost = std::max(stickMost, std::fabs(rx));
        } else if (turning) {
          turning = false;
          const KindRow& row = g_kinds[g_seatCar];
          Logger::info(str::format("VR: Own tank: the right stick turned the ", row.name, "'s hull ", std::remainder(c.yaw - startYaw, 6.2831853f) / D2R, " deg in ", held,
            " s (the stick at most ", stickMost, "; the hull's rate at most ", rateMost / D2R, " deg/s of its ", row.turnRate / D2R, "; ", flat(c.v) * 3.6f,
            " km/h); the hull now ", c.yaw / D2R, " deg, the view on the hull (its seat), the turret ", vrOwnTankTurretYaw(row.tank) / D2R, " deg off the hull"));
        }
      }

      // an empty tank (d3d9.vrOwnCarFuel): no drive
      if (g_lifeFuel && c.stateKnown && c.fuelUsed >= 100.0f)
        wantT = wantB = 0.0f;

      g_controls.throttle += std::clamp(wantT - g_controls.throttle, -6.0f * step, 3.0f * step);
      g_controls.brake += std::clamp(wantB - g_controls.brake, -8.0f * step, 4.0f * step);
      g_controls.steer += std::clamp(wantS - g_controls.steer, -5.0f * step, 5.0f * step);
      g_controls.handbrake = false;
      g_controls.driven = true;
    }
  }


  void vrOwnCarInputFrame(const VrOwnCarInput& in, float dt, VrOwnCarTake& take) {
    take = VrOwnCarTake();
    g_in = in;

    bool aPressed = in.a && !g_aWas;
    bool sneakPressed = in.sneak && !g_sneakWas;
    bool bPressed = in.b && !g_bWas;   // 05/12: a tank's next seat
    g_bWas = in.b;
    g_aWas = in.a;
    g_sneakWas = in.sneak;

    if (!in.a)
      g_aOurs = false;

    if (!g_on || !in.live) {
      g_pinOn[0] = g_pinOn[1] = false;
      g_controls = Controls();
      g_hornHeld = false;
      return;
    }

    if (g_aOurs)
      take.activate = true;

    if (g_seatCar) {
      Car& c = g_cars[g_seatCar];
      bool driver = seatIsDriver();
      take.activate = take.sneak = take.move = take.jump = true;

      if (sneakPressed) {
        g_third = !g_third;
        Logger::info(str::format("VR: Own car: the view ", g_third ? "THIRD person (behind the car)" : "FIRST person (the seat)", " (left stick click)"));
      }

      if (aPressed && !in.y) {
        g_wantExit = true;
        g_aOurs = true;
      }

      // 05/12 (the personal tanks): every seat's triggers are its guns (vr_own_tank), B the next seat (the game's), the right stick
      // the aim's turn when d3d9.vrOwnTankAim asks; the driver drives by the left stick only (tankDrive)
      if (g_kinds[g_seatCar].tank) {
        take.triggers = true;
        take.turn = true;
        g_pinOn[0] = g_pinOn[1] = false;
        g_hornHeld = false;

        // 05/12 B: the next seat's button (d3d9.vrOwnTankSeatButton / the VR menu: 0 B, 1 the right stick's click, 2 none)
        int seatButton = vrOwnTankSetting(3);
        bool clickPressed = in.horn && !g_seatClickWas;
        g_seatClickWas = in.horn;
        take.vats = seatButton == 1;

        if ((seatButton == 0 && bPressed) || (seatButton == 1 && clickPressed))
          g_wantSwitchSeat = true;

        // 05/12 C (the test 052001: no seat change logged): the buttons seen, said
        if (bPressed || clickPressed)
          Logger::info(str::format("VR: Own car: in the ", g_kinds[g_seatCar].name, ": ", bPressed ? "B" : "the right stick's click", " pressed; the next seat's button is ",
            seatButton == 0 ? "B" : seatButton == 1 ? "the right stick's click" : "none", (seatButton == 0 && bPressed) || (seatButton == 1 && clickPressed) ? ": the seat changes" : ""));

        if (driver)
          tankDrive(in, c, dt);
        else
          g_controls = Controls();

        return;
      }

      if (driver) {
        take.triggers = true;
        take.turn = true;
        // 30/11 later (user: "eu quero que de para atirar com a arma dentro dos carros"): the weapon out (player.IsWeaponOut, read on the
        // main loop) = one-hand driving: RT is the game's (it fires), the right grip the game's (never the wheel: the gun hand was pinned
        // to the rim), the throttle on the left stick forward (back = brake / reverse, as LT), the left grip / left stick X steer
        const bool armed = g_weaponOut;
        take.keepAttack = armed;
        take.keepRightGrip = armed;

        if (armed != g_armedSaid) {
          g_armedSaid = armed;
          Logger::info(armed ? "VR: Own car: driving ARMED (the weapon out): RT fires (the game's), the throttle on the left stick forward, LT or the stick back brakes / reverses, "
                               "the left grip holds the wheel (the right hand never: it holds the gun), left stick X steers, B handbrake, right stick click horn"
                             : "VR: Own car: driving UNARMED (the weapon away): RT throttle, LT brake / reverse, both grips on the wheel or left stick X, B handbrake, right stick click horn");
        }

        bool grips = false;
        wheelHands(in, c, g_seatCar, dt, grips);
        take.grips = grips;
        // the pedals ramp (digital triggers), the steering from the wheel held or the left stick
        float step = std::clamp(dt, 0.0f, 0.1f);
        auto ramp = [&] (float& value, bool on, float up, float down) { value = on ? std::min(1.0f, value + up * step) : std::max(0.0f, value - down * step); };

        if (armed) {
          float wantGas = std::clamp((in.move.y - 0.2f) / 0.7f, 0.0f, 1.0f);
          g_controls.throttle += std::clamp(wantGas - g_controls.throttle, -6.0f * step, 3.0f * step);
          ramp(g_controls.brake, in.triggerLeft || in.move.y < -0.35f, 5.0f, 8.0f);
        } else {
          ramp(g_controls.throttle, in.triggerRight, 3.0f, 6.0f);
          ramp(g_controls.brake, in.triggerLeft, 5.0f, 8.0f);
        }
        g_controls.handbrake = in.b;

        // 01/12: an empty tank (d3d9.vrOwnCarFuel): no throttle
        if (g_lifeFuel && c.stateKnown && c.fuelUsed >= 100.0f) {
          g_controls.throttle = 0.0f;

          if (!c.outOfFuelSaid) {
            c.outOfFuelSaid = true;
            Logger::info(str::format("VR: Own car: the ", g_kinds[g_seatCar].name, " is OUT OF FUEL: no throttle (refuel: call it from the vehicle menu next to it, with Flamer Fuel)"));
          }
        } else {
          c.outOfFuelSaid = false;
        }
        // 30/11 later: the right stick's click = the horn (taken from the bullet time while driving)
        g_hornHeld = g_hornOn && in.horn;
        take.vats = g_hornOn;
        float want = 0.0f;

        if (g_wheelHeld[0] || g_wheelHeld[1])
          want = std::clamp(-g_wheelTurn / g_wheelDegrees, -1.0f, 1.0f);
        else if (std::fabs(in.move.x) > 0.15f)
          want = std::clamp((in.move.x - (in.move.x > 0 ? 0.15f : -0.15f)) / 0.85f, -1.0f, 1.0f);

        float rate = (g_wheelHeld[0] || g_wheelHeld[1]) ? 20.0f : (std::fabs(want) > std::fabs(g_controls.steer) ? 3.0f : 4.5f);
        g_controls.steer += std::clamp(want - g_controls.steer, -rate * step, rate * step);
        g_controls.driven = true;
      } else {
        g_pinOn[0] = g_pinOn[1] = false;
        g_controls = Controls();
        g_hornHeld = false;
      }

      return;
    }

    g_hornHeld = false;

    g_pinOn[0] = g_pinOn[1] = false;
    g_controls = Controls();

    // on foot: A pointed at one of our cars boards it (not with Y held: the vehicle menu's chord; not in another vehicle)
    if (aPressed && !in.y && !vrAircraftPiloting() && !vrTitanModeActive()) {
      uint32_t kind = 0;
      int seat = -1;
      float metres = 0.0f;

      if (pickSeat(in, kind, seat, metres)) {
        g_wantBoardCar = kind;
        g_wantBoardSeat = seat;
        g_aOurs = true;
        take.activate = true;
        Logger::info(str::format("VR: Own car: A pointed at the ", g_kinds[kind].name, " ", metres, " m away: seat ", seat, " (the nearest to where it was pointed)"));
      }
    }
  }


  void vrOwnCarFrame(float dt) {
    if (!g_on)
      return;

    auto from = std::chrono::steady_clock::now();
    dt = std::clamp(dt, 0.0f, 0.1f);
    g_raysThisFrame = 0;
    // 04/12: the controllers' last pulse running out (no rumble over it)
    g_pulseLeft = std::max(0.0f, g_pulseLeft - dt);
    uintptr_t self = player();

    if (!self)
      return;

    findCars(dt);
    // 07/12 (html0712; log 1946: 30 'Block hitch' of 6-15 ms from 'Titan wheel, net update' to 'Warthog glide, own car frame' driving the
    // cannon tank L9133-L11638, the line's "the frame's cost ... (most 6-14.9 ms)"): the pieces of this frame, timing only (d3d9.vrBlockProbes)
    vrHitchMark("own car: cars found");

    // 05/12 E (the 052122 log: the FIRST boarding of the session a 44 ms 'input, camera and aircraft' hitch with the hit, weapon-out and
    // water scripts compiled in it (each once a session: the second boarding 11.6 ms, nothing compiled); the HUD and the sounds read):
    // the scripts compiled ahead, one a frame, while one of our cars is near and nobody is seated (the tanks' own: vr_own_tank's warm-up)
    if (!g_seatCar) {
      static int warmed = 0;
      bool anyCar = false;

      for (uint32_t k = 1; k < KindCount && !anyCar; k++)
        anyCar = g_cars[k].ref && g_cars[k].root;

      if (anyCar && warmed < 3) {
        auto t0 = std::chrono::steady_clock::now();
        const char* what = "";

        if (warmed == 0 && !g_ramTried) {
          g_ramTried = true;
          g_ramScript = vrNvseCompile(RamText);
          what = "the hit script";
        } else if (warmed == 1 && !g_weaponScript) {
          g_weaponScript = vrNvseCompile("ref rWho\nint iW\nBegin Function { rWho }\nlet iW := player.IsWeaponOut\nSetFunctionValue iW\nEnd\n");
          what = "the weapon-out check";
        } else if (warmed == 2 && !g_waterTried) {
          g_waterTried = true;
          g_waterScript = vrNvseCompile("ref rWho\nfloat fImm\nBegin Function { rWho }\nlet fImm := player.GetWaterImmersionPerc\nSetFunctionValue fImm\nEnd\n");
          what = "the water check";
        }

        warmed++;

        if (*what)
          Logger::info(str::format("VR: Own car: ", what, " compiled AHEAD (a car near, nobody seated) in ",
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms: not at the boarding"));
      }
    }

    // 30/11 later: the player dead or dying while seated (life state not 0): out of the seat at once, nothing moved, every queued move dropped
    if (g_seatCar && VrGameMemory::readable(self + VrGame::ActorLifeState, 4) && rd<uint32_t>(self, VrGame::ActorLifeState) != 0) {
      g_clearGen++;
      Logger::info(str::format("VR: Own car: the player is down or dead (life state ", rd<uint32_t>(self, VrGame::ActorLifeState),
        ") in the seat: out of it, not moved; the queued moves dropped (clear #", g_clearGen, ")"));
      leave("the player died", false);
    }

    for (uint32_t k = 1; k < KindCount; k++) {
      Car& dc = g_cars[k];

      if (dc.colRetryIn > 0.0f) {
        dc.colRetryIn -= dt;

        // 02/12 (log e84c: 'the Barbie car's collision reference ... NO Havok body yet' every second while the car was unloaded, far):
        // waited for while the car has no 3D or is still flown in; tried also with the player seated (it then rides along)
        if (dc.colRetryIn <= 0.0f) {
          if (!dc.root || dc.delivery) {
            dc.colRetryIn = 1.0f;
          } else if (dc.colRetries >= 3) {
            // 02/12 (crash a0df at 0x004B59AA: LoadedAreaBound::Update on a freed Havok collidable while changing cells, driving; the box's
            // reference had been placed again every second for 2 minutes and never had 3D: 35 tries): after 3 tries it is left alone
            // until the next boarding, parking or delivery (d3d9.vrOwnCarBoxRetryLimit)
            dc.colRetryIn = 0.0f;
            Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s collision reference still has no 3D after ", dc.colRetries,
              " tries: not placed again until the next boarding, parking or delivery (d3d9.vrOwnCarBoxRetryLimit)"));
          } else {
            if (g_boxRetryLimit)
              dc.colRetries++;
            collisionJob(k, true, "its 3D was not there: again");
          }
        }
      }

      // 05/12 E: the box kept off for the player in its shape: on once he is out of it (0.6 m clear)
      if (dc.colWaitPlayer && g_seatCar != k && dc.have && !dc.destroyed && !playerInShape(k, dc.p * U, dc.yaw, 0.6f)) {
        dc.colWaitPlayer = false;
        collisionJob(k, true, "the player stepped out of its shape");
      }

      // 02/12: a delivery set the car down: its box on it now
      if (dc.boxAfterDelivery && !dc.delivery && dc.root && dc.have) {
        dc.boxAfterDelivery = false;
        collisionJob(k, true, "delivered: set down by the helicopter");
      }

      // 02/12: a shot's decal asked onto this car (decalSurfaceHook): told, and the holes counted a moment later
      if (uint32_t swaps = g_decalSwaps[k].exchange(0)) {
        static uint32_t said = 0;
        uintptr_t from = g_decalFrom[k];

        if (said++ < 60)
          Logger::info(str::format("VR: Own car: ", swaps, " shot(s)' decal asked on the ", g_kinds[k].name, ": the surface was our box (Havok material ",
            g_decalMaterial[k].load(), g_decalMaterial[k].load() == 11 ? " HEAVY_METAL: the weapon's metal impact" : "", ", its node 0x", std::hex, from, " ",
            from ? rttiOf(from) : "-", ") -> the car's own 3D 0x", dc.root, std::dec, " '", dc.root && rd<const char*>(dc.root, VrGame::ObjectName)
            ? rd<const char*>(dc.root, VrGame::ObjectName) : "", "' (#", said, ")"));

        dc.decalCheckIn = 1.0f;
      }

      // 02/12: the decals the shots left on the car (BGSDecalNode under its 3D), told a moment after a hit
      if (dc.decalCheckIn > 0.0f) {
        dc.decalCheckIn -= dt;

        if (dc.decalCheckIn <= 0.0f && dc.root)
          decalCensus(k);
      }

      if (dc.diagIn > 0.0f) {
        dc.diagIn -= dt;

        if (dc.diagIn <= 0.0f)
          collisionDiag(k);
      }
    }
    cleanupFrame();
    tankWreckFrame(dt);   // 05/12 B: a tank wreck's turret in the air
    vrHitchMark("own car: cleanup, wreck");   // 07/12 html0712

    for (uint32_t k = 1; k < KindCount; k++) {
      Car& c = g_cars[k];

      if (!c.ref)
        continue;

      if (!refLive(c.ref, c.form)) {
        Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s reference is gone (form changed): looked for again"));

        if (g_seatCar == k)
          leave("the car's reference is gone", false);

        soundsOff(c);
        // 04/12 later b: its effects, clones and marks forgotten with it
        fxForget(k);
        Car fresh;
        c = fresh;
        continue;
      }

      uintptr_t root = ref3D(c.ref);
      c.rootSeenAt = root ? clockNow() : -100.0;

      if (root != c.root) {
        // 04/12 later b: the clones and marks were on the old root
        fxRootLost(k);
        c.root = root;
        c.nodesRead = false;

        if (root) {
          readNodes(c, k);
          c.dirty = true;

          if (!c.have)
            initFromRef(c);
        } else {
          c.lostAt = clockNow();
          Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s 3D unloaded", g_seatCar == k ? " WITH THE PLAYER IN IT" : ""));
        }
      }

      if (!c.have && c.root)
        initFromRef(c);

      // 3D lost with the player in it: brought to the player (MoveTo), logged with what it cost
      if (!c.root) {
        if (g_seatCar == k && clockNow() - c.lostAt > 0.2) {
          if (!g_moveToPlayer)
            g_moveToPlayer = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.MoveTo player\nEnd\n");

          uintptr_t ref = c.ref;
          uint32_t form = c.form;
          const char* name = g_kinds[k].name;
          vrNvseRunOnMainLoop([ref, form, name] {
            if (!refLive(ref, form))
              return;

            auto t0 = std::chrono::steady_clock::now();
            bool ran = g_moveToPlayer && vrNvseRun(g_moveToPlayer, reinterpret_cast<void*>(ref));
            Logger::warn(str::format("VR: Own car: the ", name, " had no 3D while seated: MoveTo player ", ran ? "run" : "NOT run", " (",
              std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms, on the main loop)"));
          }, "our car brought back to the player");
          c.lostAt = clockNow() + 0.8;
        }

        continue;
      }

      if (!c.nodesRead)
        readNodes(c, k);

      // 01/12 stage 2: flown in under a helicopter: its pose only (no physics, no boarding, no collision meanwhile)
      if (c.delivery && g_seatCar != k) {
        if (deliveryFrame(c, k, dt)) {
          writePose(c, k);
          continue;
        }
      }

      bool here = g_seatCar == k;
      bool driver = here && seatIsDriver();

      // the boarding asked by the input
      if (g_wantBoardCar == k && !g_seatCar) {
        board(k, g_wantBoardSeat);
        here = true;
        driver = seatIsDriver();
      }

      // a call's placement, kept for 2 s (a MoveTo may land a frame later)
      if (c.placeLeft > 0.0f) {
        c.placeLeft -= dt;
        VrVector3 at = rd<VrVector3>(c.ref, VrGame::RefLocation);

        c.placeWait -= dt;

        // 30/11 later: the reference moved on the game's main loop; our state takes the spot at once
        // 05/12 E (PROVEN, the crash session 052122 L6418-6463: the anti-air tank "put back on its call's spot (0.506 / 0.66 m off; fix 1-4)",
        // each time after it had only settled 0.45-0.49 m down from the call's +0.3 m: the height counted as "off"): only the ground plane
        if (c.placeWait <= 0.0f && flat(at - c.placeAt) > 0.5f * U && flat(c.p * U - c.placeAt) > 0.5f * U
         && moveOnMainLoop(c.ref, c.placeAt, true, c.placeYaw, false, "our car put back on its call's spot")) {
          c.placeFixes++;
          c.placeWait = 0.3f;
          Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " put back on its call's spot (", vrLength(at - c.placeAt) / U, " m off; fix ", c.placeFixes,
            "; on the main loop)"));
          initFromRef(c);
          c.p = c.placeAt * (1.0f / U);
          c.yaw = c.placeYaw;
        }
      }

      // the physics: driven, ridden, settling, or still moving
      Controls in = driver ? g_controls : Controls();
      bool moving = vrLength(c.v) > 0.05f || c.airTime > 0.0f;
      bool run = here || c.settle > 0.0f || moving;

      if (run && c.have) {
        c.asleep = false;
        c.settle = std::max(0.0f, c.settle - dt);
        vrHitchMark("own car: before its rays");   // 07/12 html0712
        groundRays(c, dt);
        // 04/12: a kerb or a hole under a wheel (heard, felt), the road's roughness (the rumble)
        kerbFrame(c, k, dt);
        WallResult w = wallRays(c, k, dt);

        if (w.hit) {
          VrVector3 vh = v3(c.v.x, c.v.y, 0.0f);
          float speed = flat(vh);
          float allowed = w.clearance - 0.05f;

          if (speed * dt > allowed) {
            float vn = vrDot(vh, w.normal);

            if (vn < 0.0f) {
              VrVector3 tangent = vh - w.normal * vn;
              VrVector3 after = tangent * 0.85f - w.normal * (vn * 0.15f);
              c.v.x = after.x;
              c.v.y = after.y;
              float turn = vrDot(cross(v3(std::sin(c.yaw), std::cos(c.yaw), 0.0f), w.normal), v3(0, 0, 1));
              c.yawRate += std::clamp(-vn * 0.08f, 0.0f, 1.2f) * (turn > 0.0f ? 1.0f : -1.0f);
              c.wallHits++;
              crashDamage(k, -vn * 3.6f);
              // 04/12: the hit heard by the surface the bumper ray met, and felt (a scrape along it: taps, 0.3 s apart at most)
              impactEvent(k, ImpactWall, -vn, w.collidable, w.layer, -1, w.point, w.collidable ? w.collidable : 0x10 + k);

              if (g_diag && (c.wallHits < 40 || c.wallHits % 50 == 0))
                Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " hit a wall (layer ", w.layer, w.byNormal ? str::format(", its normal read, up ", c.lastWallNormalZ) : std::string(", no normal: by the rays"),
                  ") at ", speed * 3.6f, " km/h, ", -vn * 3.6f, " km/h into it; ", w.clearance * 100.0f, " cm clear; now ", flat(c.v) * 3.6f, " km/h along it (hit ", c.wallHits, ")"));
            }

            if (w.clearance < 0.0f) {
              VrVector3 back = w.normal * (-w.clearance + 0.02f);
              c.p.x += back.x;
              c.p.y += back.y;
            }
          }
        }

        bool airWas = c.airTime > 0.0f;
        float vzBefore = c.v.z;
        Contacts ct;
        turnWallCheck(c, k, dt, in.driven ? in.steer : 0.0f);   // 05/12 D: a tank's corners swinging into a wall
        vrHitchMark("own car: ground and wall rays");   // 07/12 html0712
        physicsSteps(c, k, dt, in, ct);
        vrHitchMark("own car: physics steps");   // 07/12 html0712

        // 30/11 later (user: "bato em alguma coisa ele nao anda mais nem vira nem acelera"): the driver's pedal held and the car not moving
        // for 1.5 s = stuck: lifted and put a little the way he wants (forward with the throttle, back with the brake / reverse), its
        // speed zeroed; three within 15 s lift more and move further. Each one logged with the state it was found in
        if (driver) {
          c.stuckCool -= dt;
          bool pushing = in.throttle > 0.3f || in.brake > 0.3f;
          float speed = flat(c.v);

          if (pushing && speed < 0.6f && c.stuckCool <= 0.0f)
            c.stuckFor += dt;
          else if (!pushing || speed > 1.5f)
            c.stuckFor = 0.0f;

          if (c.stuckFor > 1.5f) {
            double now = clockNow();
            c.recoveriesNear = now - c.lastRecoveryAt < 15.0 ? c.recoveriesNear + 1 : 1;
            c.lastRecoveryAt = now;
            c.recoveries++;
            bool hard = c.recoveriesNear >= 3;
            float lift = hard ? 1.2f : 0.5f, move = hard ? 2.0f : 0.6f;
            float sign = in.throttle > 0.3f ? 1.0f : -1.0f;
            VrVector3 fl = v3(std::sin(c.yaw), std::cos(c.yaw), 0.0f);
            VrVector3 to = c.p + fl * (sign * move);
            // never into a wall: the move tried at bumper height first, else only the lift
            Hit h;
            bool blocked = ray((c.p + v3(0.0f, 0.0f, lift + BumperUp)) * U, (to + v3(0.0f, 0.0f, lift + BumperUp)) * U, h) && h.hit;
            VrVector3 was = c.p;
            c.p = (blocked ? c.p : to) + v3(0.0f, 0.0f, lift);
            c.v = v3(0.0f, 0.0f, 0.0f);
            c.yawRate = 0.0f;
            c.settle = std::max(c.settle, 1.0f);
            c.stuckFor = 0.0f;
            c.stuckCool = 1.0f;
            Logger::warn(str::format("VR: Own car: the ", g_kinds[k].name, " STUCK 1.5 s (throttle ", in.throttle, " brake ", in.brake, ", ", speed * 3.6f,
              " km/h, wheels on the ground ", ct.n, "/4, front ", ct.front ? "on" : "off", " rear ", ct.rear ? "on" : "off", ", the last surface the bumper rays met: layer ",
              c.lastWallLayer, " normal z ", c.lastWallNormalZ, c.lastWallWall ? " (a WALL)" : " (a ramp, not a wall)", ", wall hits ", c.wallHits, "; ", slopeDiag(c), "): FREED #", c.recoveries, hard ? " (hard: the 3rd in 15 s)" : "",
              ": lifted ", lift, " m", blocked ? ", not moved (a wall that way)" : str::format(", moved ", move, sign > 0.0f ? " m forward" : " m back"),
              "; from ", was.x * U, " ", was.y * U, " ", was.z * U));
          }
        }

        if (ct.n == 0) {
          if (!airWas) {
            c.airTop = c.p.z;
            if (g_diag)
              Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " left the ground at ", flat(c.v) * 3.6f, " km/h, going up ", c.v.z, " m/s"));
          }

          c.airTime += dt;
          c.airTop = std::max(c.airTop, c.p.z);
        } else if (airWas) {
          if (g_diag && c.airTime > 0.15f)
            Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " landed after ", c.airTime, " s in the air (", c.airTop - c.p.z, " m down from its top), coming down at ",
              -vzBefore, " m/s, ", flat(c.v) * 3.6f, " km/h on"));

          // 04/12: the landing heard by the ground under the first wheel down, and felt (its speed coming down)
          if (c.airTime > 0.15f) {
            int first = 0;

            for (int i = 0; i < 4; i++)
              if (c.contact[i]) { first = i; break; }

            impactEvent(k, ImpactLanding, -vzBefore, c.groundCol[first], c.groundLayer[first], -1, c.p * U, 0x20 + k);
          }

          c.airTime = 0.0f;
        }

        // the drawn tilt: the wheels' grounds (a wheel in the air hangs) in the car's frame, smoothed over 75 ms. 02/12: on the chassis'
        // own tilt (each wheel's ground taken against its rest on that plane); it was the level body's, each wheel clamped to -0.16..+0.4 m:
        // at most atan(0.56 / 3.0) = 10.6 degrees, 6.6 drawn on the 44 % (24 degree) road of logs-0112 0a77 with the nose in the slope
        {
          float hz[4];
          Frame lv = frameOf(c);
          VrVector3 moved = c.p - c.rayAt;

          for (int i = 0; i < 4; i++) {
            VrVector3 off = lv.rl * c.wheelLocal[i].x + lv.fl * c.wheelLocal[i].y;
            float rest = c.p.z + c.bodyGX * off.x + c.bodyGY * off.y;
            float gi = c.ground[i] + c.gradX * moved.x + c.gradY * moved.y;
            hz[i] = c.groundHit[i] ? std::clamp(gi - rest, -Travel, 0.4f) : -Travel;
          }

          float wheelbase = std::max(1.0f, c.wheelLocal[0].y - c.wheelLocal[2].y);
          float track = std::max(0.8f, c.wheelLocal[1].x - c.wheelLocal[0].x);
          float bodyPitch = std::atan(c.bodyGX * lv.fl.x + c.bodyGY * lv.fl.y);
          float bodyRoll = std::atan(c.bodyGX * lv.rl.x + c.bodyGY * lv.rl.y);
          float pitch = bodyPitch + std::atan2(0.5f * (hz[0] + hz[1]) - 0.5f * (hz[2] + hz[3]), wheelbase);
          float roll = bodyRoll + std::atan2(0.5f * (hz[1] + hz[3]) - 0.5f * (hz[0] + hz[2]), track);

          if (ct.n == 0) {
            pitch = c.pitch;   // in the air the drawn tilt is kept, the roll eased level
            roll = c.roll * std::exp(-dt);
          }

          float k75 = 1.0f - std::exp(-dt / 0.075f);
          c.pitch += (std::clamp(pitch, -1.1f, 1.1f) - c.pitch) * k75;
          c.roll += (std::clamp(roll, -0.9f, 0.9f) - c.roll) * k75;
        }

        // 02/12: the slope too steep for the wheels' grip, said when it starts (at most every 3 s)
        if (driver && g_diag && c.driveGripCut && !c.gripCutWas && clockNow() - c.gripCutSaidAt > 3.0) {
          c.gripCutSaidAt = clockNow();
          Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, " at the grip's most: the engine wants more than the wheels hold (pull ",
            c.driveAlong, " m/s2 along the road, the most ", c.driveMost, "), climb along the heading ", c.climb * 100.0f, " % (",
            std::atan(c.climb) / D2R, " deg), wheels on the ground ", ct.n, "/4, front ", ct.front ? "on" : "off", " rear ", ct.rear ? "on" : "off",
            ", ", flat(c.v) * 3.6f, " km/h"));
        }

        c.gripCutWas = c.driveGripCut;

        // the wheels rolled
        Frame fr = frameOf(c);
        float along = vrDot(c.v, fr.fl) * dt;
        const KindRow& row = g_kinds[k];
        c.spin[0] = std::remainder(c.spin[0] - along / std::max(0.1f, row.radius[0] * row.scale), 6.2831853f);
        c.spin[1] = std::remainder(c.spin[1] - along / std::max(0.1f, row.radius[1] * row.scale) * (in.handbrake ? 0.0f : 1.0f), 6.2831853f);
        c.steer = in.steer;
        c.throttle = in.throttle;
        c.brake = in.brake;
        c.handbrake = in.handbrake;
        c.wheelAngle = driver && (g_wheelHeld[0] || g_wheelHeld[1]) ? g_wheelTurn : -in.steer * g_wheelDegrees;
        c.dirty = true;
        c.speedMost = std::max(c.speedMost, flat(c.v));

        if (driver)
          ramFrame(c, k);

        // the reference kept where the car is (4 times a second while it moves; once when it stops)
        c.syncIn -= dt;
        bool still = vrLength(c.v) < 0.05f && ct.n > 0 && c.settle <= 0.0f && !here;

        VrVector3 refAt = rd<VrVector3>(c.ref, VrGame::RefLocation);
        bool changed = vrLength(refAt - c.p * U) > 0.02f * U || std::fabs(wrapPi(rd<float>(c.ref, VrGame::RefHeading) - c.yaw)) > 0.01f;

        if ((c.syncIn <= 0.0f && changed) || still) {
          c.syncIn = 0.25f;
          VrVector3 at = c.p * U;
          bool ok = moveOnMainLoop(c.ref, at, true, c.yaw, false, "our car's reference kept where it is drawn");
          uint32_t cell = rd<uint32_t>(rd<uintptr_t>(c.ref, RefCell), VrGame::FormId);
          uint32_t playerCell = rd<uint32_t>(rd<uintptr_t>(self, RefCell), VrGame::FormId);

          if (g_diag && cell != c.cellWas) {
            Logger::info(str::format("VR: Own car: the ", row.name, "'s reference ", ok ? "placed" : "NOT placed", "; its cell 0x", std::hex, cell, ", the player's 0x",
              playerCell, std::dec, " (", cell == playerCell ? "the same" : "different: a persistent reference is filed by its place", "); 3D ",
              ref3D(c.ref) ? "kept" : "GONE"));
            c.cellWas = cell;
          }

          c.dirty = true;

          if (still) {
            // 01/12: the collision reference on the parked car, its collision on (nobody seated)
            collisionJob(k, true, "parked");
            markCarOnMap(k);

            if (c.boxRides)
              setBoxGroup(k, false, "parked");
            c.asleep = true;
            c.v = v3(0, 0, 0);
            c.yawRate = 0.0f;
            Logger::info(str::format("VR: Own car: the ", row.name, " parked at ", at.x, " ", at.y, " ", at.z, ", heading ", c.yaw / D2R, " degrees (pitch ",
              c.pitch / D2R, ", roll ", c.roll / D2R, ", drawn only)"));
          }
        }
      }

      // 04/12 later b: the tyre marks laid and put back in the world on the pose written now (d3d9.vrOwnCarSkidMarks)
      vrHitchMark("own car: moves, ram, parked");   // 07/12 html0712
      marksFrame(c, k, dt, driver);
      vrHitchMark("own car: tyre marks");   // 07/12 html0712

      if (c.dirty)
        writePose(c, k);

      // 05/12: a tank's turret, gun, tracks and wheels (vr_own_tank) on the pose written now; each track ran the hull's way plus its
      // turn (a turn on the spot runs them opposite)
      if (g_kinds[k].tank && c.root && c.have) {
        Frame tfr = frameOf(c);
        VrOwnTankFrame tf;
        tf.model = g_kinds[k].tank;
        tf.root = c.root;
        tf.origin = tfr.o;
        tf.right = tfr.r;
        tf.forward = tfr.f;
        tf.up = tfr.u;
        float along = vrDot(c.v, tfr.fl) * dt, half = g_kinds[k].halfWidth * 0.7f;
        tf.leftRun = along + c.yawRate * half * dt;
        tf.rightRun = along - c.yawRate * half * dt;
        tf.seated = here;
        tf.seat = here ? g_seatIndex : -1;
        tf.destroyed = c.destroyed;
        tf.speed = flat(c.v);
        tf.throttle = std::max(c.throttle, c.brake);
        tf.hpShare = c.stateKnown ? std::clamp(1.0f - c.damage / std::max(1.0f, maxHpOf(k)), 0.0f, 1.0f) : 1.0f;
        vrOwnTankUpdate(tf, g_in, dt);
        vrHitchMark("own car: the tank's update");   // 07/12 html0712
      }

      g_soundDt = dt;
      // 01/12: the fuel (the driver's throttle and speed), the car's life, the box riding along and its check every 5 s
      if (driver && g_lifeFuel && c.stateKnown) {
        float use = (c.throttle * 0.05f + flat(c.v) * 0.004f) * g_fuelRate * dt;

        if (use > 0.0f) {
          c.fuelUsed = std::min(100.0f, c.fuelUsed + use);
          c.stateDirty = true;
        }

        c.fuelSaidIn -= dt;

        if (c.fuelSaidIn <= 0.0f) {
          c.fuelSaidIn = 30.0f;
          Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s fuel ", 100.0f - c.fuelUsed, " %, HP ", std::max(0.0f, maxHpOf(k) - c.damage), " of ", maxHpOf(k)));
        }
      }

      lifeFrame(k, dt, here);
      // 04/12 later: the tyres (shots near a wheel, bursts, the rims' sounds, repairs)
      tyreFrame(c, k, dt);
      // 04/12 later b: the damage's smoke and fire, the wreck's flight, the rear wheels' smoke / dust, the effects themselves
      fireFrame(c, k, dt);
      wreckFrame(c, k, dt);
      tyreFxFrame(c, k, dt, driver);
      fxFrame(c, k, dt);
      vrHitchMark("own car: life, tyres, fire, wreck, effects");   // 07/12 html0712

      if (here && c.boxRides) {
        moveBoxFrame(k);
        c.colCheckIn -= dt;

        if (c.colCheckIn <= 0.0f && c.colChecks < 8 && c.colHk) {
          c.colCheckIn = 5.0f;
          c.colChecks++;
          const KindRow& row = g_kinds[k];
          Frame fr = frameOf(c);
          VrVector3 top = toWorld(fr, v3(0.0f, row.front * row.scale * 0.6f, row.height * row.scale + 1.0f));
          VrVector3 under = toWorld(fr, v3(0.0f, row.front * row.scale * 0.6f, -0.5f));
          Hit h;
          bool hit = rawRay(top, under, h) && h.hit;
          bool ours = hit && h.collidable == c.colHk + 0x10;
          Logger::info(str::format("VR: Own car: the riding box checked on the moving ", row.name, " (", flat(c.v) * 3.6f, " km/h) by a ray down over its bonnet: ",
            !hit ? std::string("nothing hit") : ours ? str::format("OURS hit ", (top.z - h.point.z) / U - 1.0f, " m under the drawn roof")
            : str::format("NOT ours: layer ", h.layer, " ", (top.z - h.point.z) / U, " m down")));
        }
      }

      soundsFrame(c, k, driver && !g_kinds[k].tank);   // 05/12 B: a tank's own sounds (vr_own_tank)
      vrHitchMark("own car: box, sounds");   // 07/12 html0712

      if (here)
        hornFrame(c, k, driver);

      if (driver) {
        c.logIn -= dt;

        if (g_diag && c.logIn <= 0.0f) {
          c.logIn = 2.0f;
          Frame fr = frameOf(c);
          Logger::info(str::format("VR: Own car: driving the ", g_kinds[k].name, ": ", flat(c.v) * 3.6f, " km/h (forward ", vrDot(c.v, fr.fl), " side ", vrDot(c.v, fr.rl),
            " up ", c.v.z, " m/s, most ", c.speedMost * 3.6f, "), yaw rate ", c.yawRate / D2R, " deg/s, steer ", c.steer, ", throttle ", c.throttle, " brake ", c.brake,
            c.handbrake ? " HANDBRAKE" : "", g_spinning ? " SPINNING" : "", ", wheels on the ground ", int(c.contact[0]) + int(c.contact[1]) + int(c.contact[2]) + int(c.contact[3]),
            "/4 (rays hit ", int(c.groundHit[0]) + int(c.groundHit[1]) + int(c.groundHit[2]) + int(c.groundHit[3]), "), flat tyres ", flatList(c),
            " (hits FL ", c.tyreHits[0], " FR ", c.tyreHits[1], " RL ", c.tyreHits[2], " RR ", c.tyreHits[3], "), slope ", std::hypot(c.gradX, c.gradY) * 100.0f,
            " %, drawn pitch ", c.pitch / D2R, " roll ", c.roll / D2R, ", wall hits ", c.wallHits, ", NPC hits ", c.rams, ", the frame's cost ",
            c.costFrames ? c.costMs / c.costFrames : 0.0f, " ms (most ", c.costMost, ", ", g_raysThisFrame, " rays; normals read ", g_normalGood, "/", g_normalGood + g_normalBad,
            "; passed phantoms ", g_phantomPasses, " in all; moves on the main loop asked ", g_movesAsked, ", done ", g_movesDone, ", skipped ", g_movesSkipped, ")"));
          Logger::info(str::format("VR: Own car: the ", g_kinds[k].name, "'s slope: ", slopeDiag(c)));
          c.wallRamps = c.wallWalls = 0;
          c.costMs = c.costMost = 0.0f;
          c.costFrames = 0;
          c.speedMost = 0.0f;
        }
      }
    }

    g_wantBoardCar = 0;

    vrHitchMark("own car: horn, its line");   // 07/12 html0712
    // 05/12: a tank's next seat (B), the next free one in turn (a follower's skipped)
    if (g_wantSwitchSeat) {
      g_wantSwitchSeat = false;

      if (g_seatCar && g_kinds[g_seatCar].tank) {
        const KindRow& row = g_kinds[g_seatCar];
        bool moved = false;

        for (uint32_t i = 1; i < row.seatCount && !moved; i++) {
          int s = int((uint32_t(std::max(g_seatIndex, 0)) + i) % row.seatCount);

          if (riderOfSeat(g_seatCar, s) >= 0)
            continue;

          int was = g_seatIndex;

          if (seatIsDriver())
            g_controls = Controls();

          g_seatIndex = s;
          g_fitTime = 0.0f;
          g_fitSaid = false;
          VrGameCameraPose reset;
          vrWarthogEyeSmoothFrame(reset, -1.0f);
          moved = true;
          Logger::info(str::format("VR: Own car: the ", row.name, ": seat ", was, " -> ", s, " (B, the next seat): ", row.seats[s].driver ? "the driver's (it drives, the main gun)"
            : "the roof machine gun's (on the turret)"));
        }

        if (!moved)
          Logger::info(str::format("VR: Own car: the ", row.name, ": no other free seat (B)"));
      }
    }

    // the seated player: moved onto the car's floor under his seat (no fall), out when asked
    if (g_seatCar) {
      Car& c = g_cars[g_seatCar];

      if (g_wantExit) {
        g_wantExit = false;
        leave("A", true);
      } else if (c.root && c.have) {
        const KindRow& row = g_kinds[g_seatCar];
        Frame fr = frameOf(c);
        VrVector3 seat = seatWorld(c, g_seatIndex);
        VrVector3 feet = v3(seat.x, seat.y, fr.o.z + seatFloorM(g_seatCar, g_seatIndex) * row.scale * U);
        // 30/11 later (the crash of 21:32: this SetPos, every frame from here): on the game's main loop, one job a frame at most
        playerToSeatFloor(feet, g_seatCar);
        g_fitTime += dt;
      }
    } else {
      g_wantExit = false;
    }

    vrHitchMark("own car: seat change, the player on the floor");   // 07/12 html0712
    // 30/11 later: the followers on their seats (after the car and the player: the car's pose of this frame)
    if (g_seatCar)
      ridersFrame(dt);

    // 30/11 later: the player's weapon out or not (the armed driver's controls), read on the main loop 4 times a second while seated
    if (g_seatCar) {
      g_weaponIn -= dt;

      if (g_weaponIn <= 0.0f && !g_weaponAsked && vrClimbEnsureLoop()) {
        g_weaponIn = 0.25f;

        if (!g_weaponScript) {
          g_weaponScript = vrNvseCompile("ref rWho\nint iW\nBegin Function { rWho }\nlet iW := player.IsWeaponOut\nSetFunctionValue iW\nEnd\n");
          Logger::info(str::format("VR: Own car: the weapon-out check (player.IsWeaponOut) ", g_weaponScript ? "compiled" : "did NOT compile (driving always unarmed)"));
        }

        if (g_weaponScript) {
          g_weaponAsked = true;
          vrNvseRunOnMainLoop([] {
            g_weaponAsked = false;
            double v = 0.0;
            uintptr_t self = player();
            g_weaponOut = self && seatCarNow() && vrNvseNumber(g_weaponScript, reinterpret_cast<void*>(self), v) && v > 0.5;
          }, "our car: the weapon out?");
        }
      }
    } else {
      g_weaponOut = false;
      g_weaponIn = 0.0f;
      ridersRelease("the player not seated", true);
    }

    // 04/12 (impact sounds / haptics: the splashes): the player's water immersion (JIP LN's GetWaterImmersionPerc; seated he is on the
    // car's floor) read on the main loop 4 times a second; the car going into water splashes (the game's CWater*, by the speed), and
    // driving in it splashes again every 0.25-0.8 s (quicker the faster)
    if (g_seatCar && (g_impactSoundsOn || g_hapticsOn)) {
      g_waterIn -= dt;

      if (g_waterIn <= 0.0f && !g_waterAsked && vrClimbEnsureLoop()) {
        g_waterIn = 0.25f;

        if (!g_waterTried) {
          g_waterTried = true;
          g_waterScript = vrNvseCompile("ref rWho\nfloat fImm\nBegin Function { rWho }\nlet fImm := player.GetWaterImmersionPerc\nSetFunctionValue fImm\nEnd\n");
          Logger::info(str::format("VR: Own car: the water check (player.GetWaterImmersionPerc, JIP LN) ", g_waterScript ? "compiled: splashes on" : "did NOT compile: no splashes"));
        }

        if (g_waterScript) {
          g_waterAsked = true;
          vrNvseRunOnMainLoop([] {
            g_waterAsked = false;
            double v = 0.0;
            uintptr_t self = player();
            g_immersionMilli = self && seatCarNow() && vrNvseNumber(g_waterScript, reinterpret_cast<void*>(self), v) && std::isfinite(v) ? int(v * 1000.0) : 0;
          }, "our car: in the water?");
        }
      }

      Car& c = g_cars[g_seatCar];
      float immersion = float(g_immersionMilli.load()) / 1000.0f;
      bool wet = immersion > 0.02f;
      float speed = flat(c.v);
      VrVector3 at = c.p * U + v3(0.0f, 0.0f, 0.3f * U);

      if (wet != c.wet)
        Logger::info(str::format("VR: Own car: the ", g_kinds[g_seatCar].name, wet ? " went INTO the water" : " came out of the water", " (the player's immersion ",
          immersion * 100.0f, " %) at ", speed * 3.6f, " km/h"));

      if (wet && !c.wet) {
        impactEvent(g_seatCar, ImpactSplash, std::max(speed, std::max(3.0f, -c.v.z)), 0, 0, SurfWater, at, 0x30 + g_seatCar);
        c.wadeIn = 0.6f;
      } else if (wet && speed > 2.0f) {
        c.wadeIn -= dt;

        if (c.wadeIn <= 0.0f) {
          c.wadeIn = std::clamp(4.0f / speed, 0.25f, 0.8f);
          impactEvent(g_seatCar, ImpactSplash, 0.7f * speed, 0, 0, SurfWater, at, 0x30 + g_seatCar);
        }
      }

      c.wet = wet;
    } else {
      g_immersionMilli = 0;
    }

    vrHitchMark("own car: followers, weapon out, water");   // 07/12 html0712
    // 04/12: the impacts heard and the controllers' pulses / rumble of the last 5 s (a line only when something happened)
    g_feelLogIn -= dt;

    if (g_feelLogIn <= 0.0f) {
      g_feelLogIn = 5.0f;
      uint32_t total = 0;

      for (uint32_t n : g_impactCount)
        total += n;

      if (total || g_pulses || g_rumbleFrames || g_tyreBursts || g_rimSounds || g_marksLaid) {
        std::string kinds, surfaces;

        for (int i = 0; i < ImpactKinds; i++)
          if (g_impactCount[i])
            kinds += str::format(kinds.empty() ? "" : ", ", ImpactNames[i], " ", g_impactCount[i]);

        for (int i = 0; i < SurfCount; i++)
          if (g_impactSurf[i])
            surfaces += str::format(surfaces.empty() ? "" : ", ", SurfaceNames[i], " ", g_impactSurf[i]);

        Logger::info(str::format("VR: Own car: impacts (5 s): ", total, total ? str::format(" (", kinds, "; on ", surfaces, "; the hardest ", g_impactMost, " m/s)") : std::string(),
          ", sounds played ", g_impactPlayed, g_impactSoundsOn ? "" : " (d3d9.vrOwnCarImpactSounds off)", ", skipped by the 0.06 / 0.3 s limits ", g_impactSkipCool,
          ", by the 2 voices ", g_impactSkipVoices, "; haptics: ", g_pulses, " pulse(s) (the strongest ", g_pulseMost, "), engine rumble ", g_rumbleFrames, " frame(s)",
          g_rumbleFrames ? str::format(" (mean ", g_rumbleSum / float(g_rumbleFrames), ", most ", g_rumbleMost, ")") : std::string(),
          g_hapticsOn ? "" : " (d3d9.vrOwnCarHaptics off)", "; tyres burst ", g_tyreBursts, ", rim sounds ", g_rimSounds,
          g_seatCar ? str::format(", flat now: ", flatList(g_cars[g_seatCar])) : std::string(), "; tyre marks laid ", g_marksLaid,
          g_seatCar ? str::format("; effects on:", fxOnList(g_seatCar)) : std::string()));
      }

      for (uint32_t& n : g_impactCount)
        n = 0;

      for (uint32_t& n : g_impactSurf)
        n = 0;

      g_impactPlayed = g_impactSkipCool = g_impactSkipVoices = g_pulses = g_rumbleFrames = 0;
      g_tyreBursts = g_rimSounds = g_marksLaid = 0;
      g_impactMost = g_pulseMost = g_rumbleSum = g_rumbleMost = 0.0f;
    }

    float ms =std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count();

    if (g_seatCar) {
      Car& c = g_cars[g_seatCar];
      c.costMs += ms;
      c.costMost = std::max(c.costMost, ms);
      c.costFrames++;
    }

    (void) g_costLogAt;
  }


  void vrOwnCarLoading() {
    vrOwnCarClear("a load / the main menu / a new game");
  }


  void vrOwnCarClear(const char* why) {
    // 30/11 later: everything of ours let go, the reason logged (once per call that found something)
    bool had = g_seatCar != 0 || g_playerMoveQueued || g_hornId != -1 || g_weaponOut;
    uint32_t riders = 0;

    for (const Rider& r : g_riders)
      riders += r.ref ? 1 : 0;

    g_clearGen++;

    if (had || riders || g_seatCar)
      Logger::info(str::format("VR: Own car: CLEARED (", why, "): the seat ", g_seatCar ? "left (nothing moved)" : "none", ", ", riders,
        " follower(s) forgotten (let go by the after-load check), the queued player moves dropped, the horn and engine stopped, the armed driving, "
        "the third person, the wheel hands and the controls reset (clear #", g_clearGen, ")"));

    for (uint32_t k = 1; k < KindCount; k++) {
      soundsOff(g_cars[k]);
      // 01/12 stage 2: a delivery's helicopter let go (its parent, the car's 3D, goes with the load)
      vrStopGameSound(g_cars[k].heliSound);

      for (void*& part : g_cars[k].heliParts)
        vrNodeAssign(&part, nullptr);

      // 04/12 later b: the fire's loop stopped, the effects, clones and marks forgotten
      vrStopGameSound(g_cars[k].fireSound);
      fxForget(k);
      Car fresh;
      g_cars[k] = fresh;
    }

    g_weaponOut = false;
    g_armedSaid = false;
    g_weaponIn = 0.0f;
    g_wantExit = false;

    // 30/11 later: the horn and the followers forgotten without touching them (their references may be gone); 3 s after the load
    // every follower we ever seated that the loaded game still has restrained and marked is let go (cleanupFrame)
    hornStop("a load");
    g_hornHeld = false;
    g_hornWanted = false;

    for (int i = 0; i < MostRiders; i++) {
      if (g_riders[i].ref)
        Logger::info(str::format("VR: Own car: a load with follower ", std::hex, g_riders[i].form, std::dec, " in the seat: forgotten here, let go by the check 3 s after it"));

      g_riders[i] = Rider();
      g_riderGen[i]++;
      g_riderVerdict[i] = 0;
    }

    g_cleanupDue = true;
    g_playerMoveQueued = false;
    g_seatCar = 0;
    g_seatIndex = -1;
    g_third = false;
    g_wantExit = false;
    g_wantBoardCar = 0;
    g_pinOn[0] = g_pinOn[1] = false;
    g_wheelHeld[0] = g_wheelHeld[1] = false;
    g_controls = Controls();
    g_findIn = 0.0f;
    g_loadedAt = clockNow();
    g_seatLeftAt = -100.0;   // never "just out" of a seat across a load (the body, the holsters)
  }


  bool vrOwnCarSeated() {
    return g_on && g_seatCar != 0;
  }


  // 06/12 round 12 (perf-0512): 'VR: Stats world' vehicle= / seat= / third_person= (1 Barbie car, 2 buggy, 3 cannon tank, 4 anti-air tank)
  uint32_t vrOwnCarSeatedKind() {
    return g_on ? g_seatCar : 0;
  }


  int32_t vrOwnCarSeatIndexNow() {
    return g_on && g_seatCar ? int32_t(g_seatIndex) : -1;
  }


  bool vrOwnCarThirdNow() {
    return g_on && g_seatCar && g_third;
  }


  bool vrOwnCarDriving() {
    return g_on && seatIsDriver();
  }


  bool vrOwnCarJustLeft() {
    return !g_seatCar && clockNow() - g_seatLeftAt < 2.0;
  }


  bool vrOwnCarSeat(VrGameCameraPose& eye, bool& third) {
    third = false;

    if (!g_on || !g_seatCar)
      return false;

    const Car& c = g_cars[g_seatCar];

    if (!c.have || !c.root)
      return false;

    Frame fr = frameOf(c);
    const KindRow& row = g_kinds[g_seatCar];
    // 05/12 E: a tank's driver seat faces the view's base the right stick turned (vr_own_tank's vrOwnTankViewYaw; 0 with the head's aim)
    float facing = row.seats[g_seatIndex].facing * D2R + (row.tank && row.seats[g_seatIndex].turret ? vrOwnTankTurretYaw(row.tank)
      : row.tank && seatIsDriver() ? vrOwnTankViewYaw(row.tank) : 0.0f);
    VrVector3 f = fr.f, r = fr.rl;

    if (std::fabs(facing) > 1e-3f) {
      VrVector3 ff = unit(fr.fl * std::cos(facing) + fr.rl * std::sin(facing), fr.fl);
      f = v3(ff.x, ff.y, 0.0f);
      r = v3(ff.y, -ff.x, 0.0f);
    }

    const VrVector3& fit = g_fit[g_seatCar][g_seatIndex];
    eye.position = seatWorld(c, g_seatIndex) + fr.u * (g_eyeAbove * U) + fr.r * fit.x + fr.f * fit.y + fr.u * fit.z;
    eye.forward = f;
    eye.right = r;
    eye.up = unit(cross(r, f), v3(0.0f, 0.0f, 1.0f));
    third = g_third;
    return true;
  }


  // 03/12 (vr_ride_comfort.cpp, the horizon lock): the seat's full frame (the car's pitch and roll; a seat facing back turned with it)
  bool vrOwnCarRideFrame(VrVector3& forward, VrVector3& up) {
    if (!g_on || !g_seatCar)
      return false;

    const Car& c = g_cars[g_seatCar];

    if (!c.have || !c.root)
      return false;

    Frame fr = frameOf(c);
    float facing = g_kinds[g_seatCar].seats[std::clamp(g_seatIndex, 0, 5)].facing * D2R
      + (g_kinds[g_seatCar].tank && g_kinds[g_seatCar].seats[std::clamp(g_seatIndex, 0, 5)].turret ? vrOwnTankTurretYaw(g_kinds[g_seatCar].tank)
        : g_kinds[g_seatCar].tank && seatIsDriver() ? vrOwnTankViewYaw(g_kinds[g_seatCar].tank) : 0.0f);
    forward = unit(fr.f * std::cos(facing) + fr.r * std::sin(facing), fr.f);
    up = fr.u;
    return true;
  }


  // 02/12 d3d9.vrCarChaseSpeed: one ray of the game's Havok (the own cars' own boxes passed) for the third person's camera; the fraction
  // 0..1 of the way from `from` to `to` that is free
  bool vrOwnCarCameraRay(const VrVector3& from, const VrVector3& to, float& fraction) {
    Hit h;
    fraction = 1.0f;

    if (!ray(from, to, h) || !h.hit)
      return false;

    fraction = h.fraction;
    return true;
  }


  bool vrOwnCarSpinning() {
    return g_on && seatIsDriver() && g_spinning;
  }


  bool vrOwnCarHandPin(uint32_t hand, VrVector3& at) {
    if (!g_on || hand > 1 || !g_seatCar || !g_pinOn[hand] || !g_cars[g_seatCar].have)
      return false;

    // 30/11 later: the pin in the car's frame as it is drawn now (never the frame before the physics moved it)
    at = toWorld(frameOf(g_cars[g_seatCar]), g_pinAt[hand]);
    return true;
  }


  bool vrOwnCarSeatPose(float& thighDeg, float& shinDeg, float& reclineDeg, float& floorZ) {
    if (!g_on || !g_seatCar)
      return false;

    const Car& c = g_cars[g_seatCar];

    if (!c.have)
      return false;

    const KindRow& row = g_kinds[g_seatCar];
    const SeatRow& seat = row.seats[std::clamp(g_seatIndex, 0, 5)];
    // 30/11 later: a seat's own legs (the buggy's rear one) or the car's
    thighDeg = seat.thighDeg >= 0.0f ? seat.thighDeg : row.thighDeg;
    shinDeg = seat.shinDeg >= 0.0f ? seat.shinDeg : row.shinDeg;
    reclineDeg = seat.reclineDeg >= 0.0f ? seat.reclineDeg : row.reclineDeg;
    floorZ = c.p.z * U + seatFloorM(g_seatCar, g_seatIndex) * row.scale * U;
    return std::isfinite(floorZ);
  }


  void vrOwnCarBodyPelvis(bool has, const VrVector3& pelvis, float dt) {
    if (!g_on || !g_seatCar || !has)
      return;

    const Car& c = g_cars[g_seatCar];

    if (!c.have)
      return;

    // for 3 s after sitting: the eyes moved by the pelvis's distance from the seat's pelvis point (the body hangs from the eyes), then kept
    VrVector3& fit = g_fit[g_seatCar][g_seatIndex];

    if (g_fitTime <= 3.0f) {
      Frame fr = frameOf(c);
      VrVector3 e = seatWorld(c, g_seatIndex) - pelvis;
      VrVector3 inSeat = v3(vrDot(e, fr.r), vrDot(e, fr.f), vrDot(e, fr.u));
      float k = std::min(1.0f, dt * 2.0f);
      const float most = 0.45f * U, mostUp = 0.15f * U;
      fit = v3(std::clamp(fit.x + inSeat.x * k, -most, most), std::clamp(fit.y + inSeat.y * k, -most, most), std::clamp(fit.z + inSeat.z * k, -mostUp, mostUp));
    } else if (!g_fitSaid) {
      g_fitSaid = true;
      Logger::info(str::format("VR: Own car: seat fit: the eyes moved ", fit.x / U * 100.0f, " cm right, ", fit.y / U * 100.0f, " cm forward, ", fit.z / U * 100.0f,
        " cm up; the pelvis now ", vrLength(seatWorld(c, g_seatIndex) - pelvis) / U * 100.0f, " cm from the seat's point; kept for this seat"));
    }
  }


  uint32_t vrOwnCarPickHide(uintptr_t* roots, uint32_t most) {
    // 30/11 later (the crash of 23:48 going to the main menu: activatePickHook read our buggy's root after the game had freed it): only a
    // root vrOwnCarFrame confirmed as the reference's own 3D in the last 0.25 s (no frames drawn = none)
    uint32_t n = 0;
    double now = clockNow();

    for (uint32_t k = 1; k < KindCount && n < most; k++)
      if (g_on && g_cars[k].root && now - g_cars[k].rootSeenAt < 0.25)
        roots[n++] = g_cars[k].root;

    return n;
  }


  bool vrOwnCarCondition(uint32_t kind, float& hpPercent, float& fuelPercent, int& replaceCost) {
    if (!g_on || kind == 0 || kind >= KindCount || !g_cars[kind].stateKnown)
      return false;

    const Car& c = g_cars[kind];
    hpPercent = g_lifeHealth ? std::clamp(100.0f * (maxHpOf(kind) - c.damage) / maxHpOf(kind), 0.0f, 100.0f) : -1.0f;
    fuelPercent = g_lifeFuel ? std::clamp(100.0f - c.fuelUsed, 0.0f, 100.0f) : -1.0f;
    replaceCost = g_replaceCost;
    return true;
  }


  void vrOwnCarConfigureBoxRetry(bool limit) {
    g_boxRetryLimit = limit;
    Logger::info(limit ? "VR: Own car: a collision box whose reference never gets 3D is placed again 3 times at most, then left until the next boarding, "
                         "parking or delivery (d3d9.vrOwnCarBoxRetryLimit)"
                       : "VR: Own car: a collision box with no 3D placed again every second (d3d9.vrOwnCarBoxRetryLimit = False)");
  }


  void vrOwnCarConfigureDecals(bool on) {
    g_decalsOn = on;
    hookDecals();
    Logger::info(str::format("VR: Own car: bullet holes on our cars ", on ? "on (put on the visible car, riding with it)" : "off", " (d3d9.vrOwnCarBulletDecals)"));
  }


  void vrOwnCarConfigureStage2(bool mapMarker, bool delivery) {
    g_mapMarkerOn = mapMarker;
    g_deliveryOn = delivery;
    Logger::info(str::format("VR: Own car: the parked car on the map ", mapMarker ? "on (the player's own map marker)" : "off", " (d3d9.vrOwnCarMapMarker); a call ",
      delivery ? "flown in under the vehicle menu's helicopter" : "appears at once", " (d3d9.vrOwnCarDelivery)"));
  }


  void vrOwnCarConfigureLife(bool movingCollision, bool health, float maxHp, bool wreck, int replaceCost, bool heal, float healPerSecond,
                             float capsPerHp, bool fuel, float fuelRate, float fuelPerFlamer) {
    g_lifeMovingCol = movingCollision;
    g_lifeHealth = health;
    g_maxHp = std::clamp(maxHp, 10.0f, 100000.0f);
    g_lifeWreck = wreck && health;
    g_replaceCost = std::clamp(replaceCost, 0, 100000);
    g_lifeHeal = heal && health;
    g_healPerSecond = std::clamp(healPerSecond, 0.0f, 100.0f);
    g_capsPerHp = std::clamp(capsPerHp, 0.0f, 100.0f);
    g_lifeFuel = fuel;
    g_fuelRate = std::clamp(fuelRate, 0.0f, 100.0f);
    g_fuelPerFlamer = std::clamp(fuelPerFlamer, 0.1f, 100.0f);

    if (health)
      hookProjectileHits();

    Logger::info(str::format("VR: Own car: life: the box riding along ", movingCollision ? "on" : "off", " (d3d9.vrOwnCarMovingCollision); HP ",
      health ? str::format(g_maxHp, " (d3d9.vrOwnCarHealth / MaxHP): bullets 8, lasers 8, flames 1 a contact, grenades 60, wall crashes 1.5 a km/h over 15")
      : std::string("off"), "; wreck ", g_lifeWreck ? str::format("on, replaced for ", g_replaceCost, " caps") : std::string("off"),
      " (d3d9.vrOwnCarWreck / ReplaceCost); heal ", g_lifeHeal ? str::format(g_healPerSecond, " HP/s parked, repair ", g_capsPerHp, " caps an HP") : std::string("off"),
      " (d3d9.vrOwnCarHeal / HealPerSecond / RepairCapsPerHp); fuel ", fuel ? str::format("on x", g_fuelRate, ", a Flamer Fuel = ", g_fuelPerFlamer, " %") : std::string("off"),
      " (d3d9.vrOwnCarFuel / FuelRate / FuelPerFlamerFuel); service = the vehicle menu's call next to the car"));
  }


  // 05/12: a row listed in the vehicle menu (the personal tanks only with their plugin)
  bool vrOwnCarPresent(uint32_t kind) {
    if (!g_on || kind == 0 || kind >= KindCount)
      return false;

    return !g_kinds[kind].plugin || pluginIndex(g_kinds[kind].plugin) >= 0;
  }


  uint32_t vrOwnCarKinds() {
    return KindCount;
  }


  const char* vrOwnCarName(uint32_t kind) {
    return kind > 0 && kind < KindCount ? g_kinds[kind].menuName : "";
  }


  int vrOwnCarMenuStatus(uint32_t kind, float& metres) {
    metres = 0.0f;

    if (!g_on || kind == 0 || kind >= KindCount)
      return -3;

    if (!vrNvseAvailable())
      return -3;

    if (pluginIndex(pluginOf(kind)) < 0)
      return -1;

    if (g_seatCar == kind)
      return -2;

    // 01/12: a wreck: called again new, for caps
    if (g_cars[kind].destroyed)
      return -4;

    const Car& c = g_cars[kind];
    uintptr_t self = player();

    if (c.ref && self) {
      metres = vrLength(rd<VrVector3>(c.ref, VrGame::RefLocation) - rd<VrVector3>(self, VrGame::RefLocation)) / U;
      return metres < 12.0f && c.root ? 1 : 0;
    }

    metres = -1.0f;
    return 0;
  }


  namespace {
    void callOnMainLoop(uint32_t kind, VrVector3 at, float yawDegrees);
  }

  // the call itself (PlaceAtMe / MoveTo / SetPos) on the game's main loop, where the AI threads are not running
  bool vrOwnCarCall(uint32_t kind, const VrVector3& at, float yawDegrees) {
    if (!g_on || kind == 0 || kind >= KindCount || g_seatCar == kind)
      return false;

    Car& car = g_cars[kind];
    uintptr_t me = player();

    // 01/12: a wreck: replaced (the caps paid, its hulk off, its state new, enabled), then called as usual
    if (car.destroyed) {
      if (!car.ref || !serviceScripts())
        return false;

      uintptr_t ref = car.ref;
      uint32_t form = car.form;
      VrVector3 spot = at;
      vrNvseRunOnMainLoop([kind, ref, form, spot, yawDegrees] {
        if (!refLive(ref, form))
          return;

        double paid = 0.0;
        vrNvseNumberRefNumbers(g_replaceScript, reinterpret_cast<void*>(ref), float(g_replaceCost), 0.0f, 0.0f, 0.0f, paid);

        if (paid < 0.5) {
          Logger::info(str::format("VR: Own car: the ", g_kinds[kind].name, " NOT replaced: ", g_replaceCost, " caps needed"));
          vrPlayInterfaceSound("UIMenuCancel");
          return;
        }

        Car& c = g_cars[kind];
        c.destroyed = false;
        c.damage = 0.0f;
        c.fuelUsed = 0.0f;
        c.stateKnown = true;
        g_tyreRepairAsk[kind] = true;   // 04/12 later: new tyres
        Logger::info(str::format("VR: Own car: the ", g_kinds[kind].name, " REPLACED for ", g_replaceCost, " caps (the hulk taken away, new HP and a full tank)"));
        callOnMainLoop(kind, spot, yawDegrees);
      }, "our wrecked car replaced");
      return true;
    }

    // 01/12: already here (12 m) and not new: the service, not a move: repaired for caps, refuelled with Flamer Fuel
    if (car.ref && car.stateKnown && me && vrLength(rd<VrVector3>(car.ref, VrGame::RefLocation) - rd<VrVector3>(me, VrGame::RefLocation)) < 12.0f * U
     && (car.damage > 1.0f || car.fuelUsed > 1.0f || car.flat[0] || car.flat[1] || car.flat[2] || car.flat[3]) && serviceScripts()) {
      uintptr_t ref = car.ref;
      uint32_t form = car.form;
      float capsWanted = std::ceil(car.damage * g_capsPerHp), fuelWanted = std::ceil(car.fuelUsed / g_fuelPerFlamer);
      vrNvseRunOnMainLoop([kind, ref, form, capsWanted, fuelWanted] {
        if (!refLive(ref, form))
          return;

        double v = 0.0;
        vrNvseNumberRefNumbers(g_serviceScript, reinterpret_cast<void*>(ref), capsWanted, fuelWanted, 0.0f, 0.0f, v);
        float fuelUsedItems = float(std::floor(v / 10000.0)), capsUsed = float(v - fuelUsedItems * 10000.0);
        Car& c = g_cars[kind];
        float repaired = std::min(c.damage, capsUsed / std::max(0.01f, g_capsPerHp));
        float refuelled = std::min(c.fuelUsed, fuelUsedItems * g_fuelPerFlamer);
        c.damage -= repaired;
        c.fuelUsed -= refuelled;
        c.stateDirty = true;

        // 04/12 later (tyres): the service changes the burst tyres when it repaired something or nothing was left to repair
        if (repaired > 0.0f || c.damage <= 1.0f)
          g_tyreRepairAsk[kind] = true;
        c.stateWriteIn = 0.0f;
        Logger::info(str::format("VR: Own car: the ", g_kinds[kind].name, " SERVICED: ", capsUsed, " caps -> +", repaired, " HP (now ", maxHpOf(kind) - c.damage, " of ", maxHpOf(kind),
          "), ", fuelUsedItems, " Flamer Fuel -> +", refuelled, " % fuel (now ", 100.0f - c.fuelUsed, " %)",
          capsUsed < capsWanted || fuelUsedItems < fuelWanted ? " (not enough caps / Flamer Fuel for all of it)" : ""));
        vrPlayInterfaceSound(capsUsed > 0.0f || fuelUsedItems > 0.0f ? "UIRepairWeapon" : "UIMenuCancel");
      }, "our car serviced");
      return true;
    }

    compileKind(kind);

    if (!g_spawn[kind] || !player())
      return false;

    VrVector3 spot = at;
    vrNvseRunOnMainLoop([kind, spot, yawDegrees] { callOnMainLoop(kind, spot, yawDegrees); }, "our car's call");
    return true;
  }

  namespace {
  void callOnMainLoop(uint32_t kind, VrVector3 at, float yawDegrees) {
    uintptr_t self = player();
    Car& c = g_cars[kind];

    if (!g_spawn[kind] || !self || g_seatCar == kind)
      return;

    // far (or without 3D) it is first brought into the player's cell by MoveTo
    bool distant = c.ref && (!c.root || vrLength(rd<VrVector3>(c.ref, VrGame::RefLocation) - rd<VrVector3>(self, VrGame::RefLocation)) > 100.0f * U);
    float yaw = std::fmod(yawDegrees, 360.0f);
    yaw = yaw < 0.0f ? yaw + 360.0f : yaw;
    void* form = nullptr;
    auto t0 = std::chrono::steady_clock::now();
    bool ok = vrNvseFormRefNumbers(g_spawn[kind], reinterpret_cast<void*>(self), at.x, at.y, at.z + 0.3f * U, yaw + (distant ? 1000.0f : 0.0f), form) && form;
    float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    if (!ok) {
      Logger::warn(str::format("VR: Own car: the ", g_kinds[kind].name, "'s call FAILED (", Plugin, " loaded? its script returned no reference; ", ms, " ms)"));
      return;
    }

    auto ref = reinterpret_cast<uintptr_t>(form);
    bool fresh = ref != c.ref;

    if (fresh) {
      soundsOff(c);
      Car blank;
      c = blank;
      c.ref = ref;
      c.form = rd<uint32_t>(ref, VrGame::FormId);
    }

    c.have = false;
    c.placeLeft = 2.0f;
    c.placeAt = v3(at.x, at.y, at.z + 0.3f * U);

    // 01/12 stage 2: brought by air (d3d9.vrOwnCarDelivery), the reference already on the spot
    if (g_deliveryOn && c.delivery == 0 && (fresh || distant) && !g_kinds[kind].tank) {   // 05/12: a tank is never airlifted
      c.delivery = 1;
      c.deliveryReleased = false;
      c.deliverySpot = c.placeAt * (1.0f / U);
      c.placeLeft = 0.0f;
    }
    c.placeYaw = yaw * D2R;
    c.placeFixes = 0;
    c.settle = 2.5f;
    c.asleep = false;
    // 02/12 (log e84c: 'Own car hit #1: form ff001424', the buggy into its own box left where it had been parked): the box taken with the
    // call to where the car arrives, switched off until the car is there (set down by the helicopter, or parked)
    // 05/12 E (PROVEN, 052122: the called anti-air tank's box stayed OFF ~10 s until it settled 'parked', the player walked into it): a car
    // not flown in has its box ON at once at its spot (unless the player stands there: then once he is out); a flown one: off until set down
    if (c.delivery == 0)
      collisionAt(kind, true, "called: ON at once at its spot", c.placeAt, yaw * D2R, true);
    else
      collisionAt(kind, false, "called: taken to where the car arrives, off until it is there", c.placeAt, yaw * D2R, true);
    uint32_t flags = rd<uint32_t>(ref, VrGame::FormFlags);
    Logger::info(str::format("VR: Own car: the ", g_kinds[kind].name, " called (", fresh ? "placed" : (distant ? "brought from far by MoveTo" : "moved"), ", ref ", std::hex, c.form,
      ", flags 0x", flags, std::dec, (flags & 0x400) ? " persistent" : " NOT persistent", ") to ", at.x, " ", at.y, " ", at.z, " heading ", yaw, " degrees (", ms,
      " ms, on the main loop)"));
    readState(kind);
  }
  }


  // 05/12 D (user: "os tiros nao vao onde to mirando"): the tanks' aim point. Cast in pieces of at most 140 m (rawRay refuses over 150 m);
  // statics, props, terrain (solidLayer), clutter 4, bipeds 8, dead bipeds 29 and character controllers 30 stop it; our boxes and anything
  // in the player's own controller's system group (his capsule, his riding box) are passed through
  // 06/12 (perf proof, logs-0412 052153: the first frame in play 330 ms, 52 ms of it the four cars' scripts compiling): compiled on main-menu
  // frames instead, one a call: the four cars' place / find scripts, their boxes', the hit, weapon-out, water and riders' scripts, then the
  // tanks' (vrOwnTankPrecompileStep)
  void vrOwnCarPrecompileMenuFrame() {
    static uint32_t step = 0, done = 0;
    static double ms = 0.0;
    static bool said = false;

    if (said || !g_on || !vrNvseAvailable())
      return;

    auto from = std::chrono::steady_clock::now();
    bool more = true;
    uint32_t s = step++;

    if (s >= 1 && s < KindCount)
      compileKind(s);
    else if (s >= KindCount && s < 2 * KindCount - 1)
      compileCollision(s - KindCount + 1);
    else if (s == 2 * KindCount - 1) {
      if (!g_ramTried) { g_ramTried = true; g_ramScript = vrNvseCompile(RamText); }
    } else if (s == 2 * KindCount) {
      if (!g_weaponScript)
        g_weaponScript = vrNvseCompile("ref rWho\nint iW\nBegin Function { rWho }\nlet iW := player.IsWeaponOut\nSetFunctionValue iW\nEnd\n");
    } else if (s == 2 * KindCount + 1) {
      if (!g_waterTried) {
        g_waterTried = true;
        g_waterScript = vrNvseCompile("ref rWho\nfloat fImm\nBegin Function { rWho }\nlet fImm := player.GetWaterImmersionPerc\nSetFunctionValue fImm\nEnd\n");
      }
    } else if (s == 2 * KindCount + 2) {
      riderScripts();
    } else if (s > 2 * KindCount + 2) {
      more = vrOwnTankPrecompileStep();
    }

    ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    done++;

    if (!more) {
      said = true;
      Logger::info(str::format("VR: Main menu warm-up: the own cars' and tanks' scripts compiled out of play: ", done, " steps, ", ms, " ms (none left for play's first frame)"));
    }
  }


  // 05/12 E: from a point inside the seated car's drawn shape along `way` (unit), the distance (units) to leave it; 0 if outside
  float vrOwnCarBoxExit(const VrVector3& from, const VrVector3& way) {
    if (!g_seatCar)
      return 0.0f;

    const Car& c = g_cars[g_seatCar];
    const KindRow& row = g_kinds[g_seatCar];
    float sy = std::sin(c.yaw), cy = std::cos(c.yaw);
    VrVector3 rel = from * (1.0f / U) - c.p;
    float px = rel.x * cy - rel.y * sy, py = rel.x * sy + rel.y * cy, pz = rel.z;
    float dx = way.x * cy - way.y * sy, dy = way.x * sy + way.y * cy, dz = way.z;
    const float lo[3] = { -row.halfWidth * row.scale, -row.rear * row.scale, BoxBottom }, hi[3] = { row.halfWidth * row.scale, row.front * row.scale, row.height * row.scale };
    const float p[3] = { px, py, pz }, d[3] = { dx, dy, dz };
    float leave = 1e9f;

    for (int i = 0; i < 3; i++) {
      if (p[i] < lo[i] || p[i] > hi[i])
        return 0.0f;

      if (std::fabs(d[i]) > 1e-5f)
        leave = std::min(leave, ((d[i] > 0.0f ? hi[i] : lo[i]) - p[i]) / d[i]);
    }

    return leave < 1e8f ? leave * U : 0.0f;
  }


  // 06/12 (combate, painel 'explosao-sem-xp'): see g_blastCredit
  void vrOwnCarConfigureBlastCredit(bool enabled) {
    g_blastCredit = enabled;
    Logger::info(enabled ? "VR: Own car: our blast's / ram's damage is counted as the player's (LowProcess::ModTrackedDamage): a kill by it gives the game's XP (d3d9.vrBlastCreditsPlayer)"
                         : "VR: Own car: our blast's / ram's damage NOT counted as the player's: kills by it give no XP (d3d9.vrBlastCreditsPlayer False)");
  }


  void vrOwnCarConfigureRideBox(bool keyframed) {
    g_boxKeyframed = keyframed;
    Logger::info(str::format("VR: Own car: the riding box ", keyframed ? "KEYFRAMED while it rides, moved by velocity (as the hand spheres), FIXED again parked"
      : "FIXED, put on the car each frame (as before)", " (d3d9.vrOwnCarRideBoxKeyframed; only with d3d9.vrOwnCarMovingCollision)"));
  }


  // 05/12 E (user: "os tiros de canhao tambem tem que aumentar a area de explosao para pegar o npc"): the area damage of a shell / missile
  // of ours (also for the aircraft's rockets / cannon: one shared helper; call it on the game's main loop). Every character in the high
  // process within `radiusM` of `at` whose torso the blast sees (one ray of ours from 0.3 m over the point, solid world only), not the
  // player, not a rider of our cars, not a co-op peer: `damage` x a share (1 within 30 % of the radius, down to 0.25 at its edge), pushed
  // away (PushActorAway `force` x share; a dead or ragdolled body thrown), a teammate only pushed (the hit script's rule); our other cars
  // within it take `damage` x share x vehicleShare as HP. One line per blast: the point, the radius, who was inside and what each took
  void vrOwnCarBlast(const VrVector3& at, float radiusM, float damage, float force, float vehicleShare, const char* what, uint32_t shot) {
    vrOwnCarBlastFull(at, radiusM, damage, force, vehicleShare, what, shot, 0.3f, 0.0f, 0.0f);
  }


  void vrOwnCarBlastFull(const VrVector3& at, float radiusM, float damage, float force, float vehicleShare, const char* what, uint32_t shot,
                         float fullShare, float gameDamage, float gameRadiusM) {
    if (radiusM <= 0.0f || damage <= 0.0f || !std::isfinite(at.x))
      return;

    fullShare = std::clamp(fullShare, 0.05f, 0.95f);

    if (!g_ramTried) {
      g_ramTried = true;
      g_ramScript = vrNvseCompile(RamText);
    }

    uintptr_t self = player();
    std::string who;
    uint32_t inside = 0, covered = 0;
    VrVector3 from = at + v3(0.0f, 0.0f, 0.3f * U);

    if (g_ramScript && VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) && VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t))) {
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (actors && end <= 4096 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t))) {
        for (uint32_t i = 0; i < end && inside < 24; i++) {
          uintptr_t a = actors[i];

          if (!a || a == self || !VrGameMemory::readable(a + VrGame::RefLocation, sizeof(VrVector3)) || isRider(a) || vrNetIsPeerCharacter(a))
            continue;

          uint8_t type = rd<uint8_t>(a, 0x04);

          if (type != 0x3B && type != 0x3C)
            continue;

          VrVector3 torso = rd<VrVector3>(a, VrGame::RefLocation) + v3(0.0f, 0.0f, 0.9f * U);
          float d = vrLength(torso - at) / U;

          if (d > radiusM)
            continue;

          Hit h;
          float span = vrLength(torso - from);

          if (span > 0.5f * U && ray(from, torso, h) && h.hit && h.fraction < 0.97f) {
            covered++;
            who += str::format(who.empty() ? "" : "; ", std::hex, rd<uint32_t>(a, VrGame::FormId), std::dec, " ", d, " m BEHIND COVER (layer ", h.layer, ")");
            continue;
          }

          float share = d <= radiusM * fullShare ? 1.0f : 1.0f - 0.75f * (d - radiusM * fullShare) / (radiusM * (1.0f - fullShare));
          // 06/12: the round's own explosion already hurt those within its radius (the game's, credited): only the rest up to the wanted
          float already = gameRadiusM > 0.0f && d <= gameRadiusM ? gameDamage : 0.0f;
          float hurt = std::max(0.0f, damage * share - already), push = force * share;
          VrVector3 away = unit(v3(torso.x - at.x, torso.y - at.y, 0.0f), v3(1.0f, 0.0f, 0.0f));
          VrVector3 throwV = away * (22.0f * share) + v3(0.0f, 0.0f, 4.0f + 6.0f * share);   // 06/12: thrown harder
          uint32_t form = rd<uint32_t>(a, VrGame::FormId), id = ++g_ramIds;
          inside++;
          who += str::format(who.empty() ? "" : "; ", std::hex, form, std::dec, type == 0x3C ? " (creature) " : " (NPC) ", d, " m: ", hurt, " HP, push ", push, " (hit #", id, ")");
          hitOnMainLoop(a, form, push, hurt, throwV, id);
        }
      }
    }

    // our other cars inside it (never the one ridden)
    std::string cars;

    for (uint32_t k = 1; k < KindCount; k++) {
      Car& c = g_cars[k];

      if (!c.ref || !c.have || c.destroyed || k == g_seatCar || vehicleShare <= 0.0f)
        continue;

      float d = vrLength(c.p * U + v3(0.0f, 0.0f, 1.0f * U) - at) / U;

      if (d > radiusM + g_kinds[k].halfWidth * g_kinds[k].scale)
        continue;

      float share = d <= radiusM * fullShare ? 1.0f : std::max(0.25f, 1.0f - 0.75f * (d - radiusM * fullShare) / (radiusM * (1.0f - fullShare)));
      int tenths = int(damage * share * vehicleShare * 10.0f);
      g_pendingHit[k] += tenths;
      g_pendingHits[k]++;
      cars += str::format("; the ", g_kinds[k].name, " ", d, " m: ", tenths / 10.0f, " HP");
    }

    if (g_throwPending > 0 && !g_throwQueued.exchange(true))
      vrNvseRunOnMainLoop([] { throwTick(); }, "a blast's throws");

    vrStatsAdd(VrStatK::Blasts);                        // 05/12 round 11 (perf-0512)
    vrStatsAdd(VrStatK::BlastVictims, double(inside));
    Logger::info(str::format("VR: Blast (", what, shot ? str::format(" #", shot) : std::string(), ") at ", at.x, " ", at.y, " ", at.z, ": radius ", radiusM, " m (full within ",
      radiusM * fullShare, "), damage ", damage, gameRadiusM > 0.0f ? str::format(" (the round's own explosion ", gameDamage, " within ", gameRadiusM, " m left out)") : std::string(),
      ", force ", force, "; ", inside, " character(s) hit", covered ? str::format(", ", covered, " behind cover") : std::string(), who.empty() ? std::string() : str::format(": ", who), cars));
  }


  bool vrOwnCarIsRider(uintptr_t actor) {
    return actor && isRider(actor);
  }


  uint32_t vrOwnCarOtherCars(uintptr_t* refs, uint32_t most) {
    uint32_t n = 0;

    for (uint32_t k = 1; k < KindCount && n < most; k++) {
      const Car& c = g_cars[k];

      if (c.ref && k != g_seatCar && !c.destroyed && c.form && refLive(c.ref, c.form))
        refs[n++] = c.ref;
    }

    return n;
  }


  bool vrOwnCarAimRay(const VrVector3& from, const VrVector3& to, VrVector3& point, uint32_t& layer) {
    const float total = vrLength(to - from);

    if (!std::isfinite(total) || total < 1.0f)
      return false;

    const VrVector3 dir = (to - from) * (1.0f / total);
    const uint32_t mine = playerControllerFilter() & 0xFFFF0000u;
    VrVector3 start = from;

    for (int n = 0; n < 24; n++) {
      float done = vrLength(start - from);
      float left = total - done;

      if (left <= 1.0f)
        return false;

      VrVector3 end = start + dir * std::min(left, 140.0f * U);
      Hit h;

      if (!rawRay(start, end, h))
        return false;

      if (!h.hit) {
        start = end;
        continue;
      }

      uint32_t filter = h.collidable && VrGameMemory::readable(h.collidable + 0x1C, 4) ? rd<uint32_t>(h.collidable, 0x1C) : 0;
      bool own = ownCarCollidable(h.collidable) || (mine && (filter & 0xFFFF0000u) == mine);
      bool stops = solidLayer(h.layer) || h.layer == 4 || h.layer == 8 || h.layer == 29 || h.layer == 30;

      if (!own && stops) {
        point = h.point;
        layer = h.layer;
        return true;
      }

      start = h.point + dir * (0.05f * U);
    }

    return false;
  }

}
