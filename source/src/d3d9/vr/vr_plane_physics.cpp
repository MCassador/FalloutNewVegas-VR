#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_plane_physics.h"
#include "vr_crash_log.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_sound.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_options_menu.h"

namespace dxvk {

  namespace {

    // ---- the keys (vr_system.cpp) ----
    bool  g_rulesOn = true, g_aheadOn = true, g_gearAnimOn = true, g_warnOn = true, g_brakeLT = true, g_gearChord = true;
    float g_crashSink = 7.0f;     // m/s, the world's (the HUD's FT/M / 196.85)
    float g_wreckKnots = 60.0f;   // the HUD's knots

    // 04/12: the rest, fixed (the analysis' numbers; fnv-re\avioes-comparacao.md)
    constexpr float SafeKnots      = 20.0f;   // under it a touch never wrecks (Drivables' PlaneCrash kSafeSpeed idea)
    constexpr float BellyWreckKn   = 70.0f;   // gear up: at or over it the belly touch is a crash
    constexpr float BellySink      = 5.0f;    // gear up: sinking at or over it (m/s) a crash
    constexpr float BellyDamage    = 30.0f;
    constexpr float HardBase       = 8.0f, HardPerMs = 6.0f, SoftSink = 3.5f;   // the mod's own soft limit: 8 m/s x 0.44
    constexpr float ScrapeDamage   = 5.0f;
    constexpr float U              = VrGameUnitsPerMetre;

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    double clockNow() {
      using namespace std::chrono;
      return duration<double>(steady_clock::now().time_since_epoch()).count();
    }

    // ---- the mod's state, read each frame ----
    void*  g_stateScript = nullptr;
    void*  g_rulesScript = nullptr;
    void*  g_hitScript   = nullptr;
    bool   g_scriptsTried = false;
    bool   g_known = false;          // the state read this flight
    float  g_gear = 1.0f;            // the mod's gear position (its [16]): 1 down, 0 up
    float  g_gearTarget = 1.0f;      // its [17]
    bool   g_ground = false, g_stall = false, g_engineOff = false;
    // 04/12 later (log af42-avioes-pipboy: taxiing, the mod's [18] flips every few frames: 30 TOUCHDOWN / LIFT-OFF pairs at 3-7 kt, each with
    // a thump and a pulse): g_ground is now the steady state (in the air only after 0.5 s off the ground); the raw one apart
    bool   g_groundRaw = false;
    double g_groundRawSince = 0.0;
    float  g_clearance = -1.0f;      // its *_P51Clearance (units under the lowest wheel / belly)
    float  g_clearWait = 0.0f;

    // our own measure of the flight: the roll node's velocity (units/s), smoothed; the HUD's knots = world m/s x 1.944
    bool      g_velOk = false;
    uint32_t  g_velFrames = 0;
    VrVector3 g_lastAt = { }, g_vel = { };
    float     g_airVz = 0.0f;        // the last vertical speed in the air (m/s, the world's): the touchdown's sink
    double    g_flightSince = 0.0, g_groundSince = 0.0;
    bool      g_wasPiloting = false;

    // ---- haptics asked ----
    bool  g_pulseNew = false;
    float g_pulseAmp = 0.0f, g_pulseSec = 0.0f;

    void pulse(float amp, float seconds) {
      if (!g_pulseNew || amp > g_pulseAmp) {
        g_pulseAmp = amp;
        g_pulseSec = seconds;
      }

      g_pulseNew = true;
    }

    // ---- sounds (vanilla FalloutNV.esm forms; found by editor ID, logged once) ----
    struct SoundPick { const char* names[3]; const uint8_t* form = nullptr; bool tried = false; };
    SoundPick g_sndTouch  = { { "PHYVehicleMetalSolidL", "PHYGenericMetalLargeL", nullptr } };
    SoundPick g_sndHard   = { { "PHYVehicleMetalBodyH", "PHYGenericMetalLargeH", nullptr } };
    SoundPick g_sndBelly  = { { "AMBRMetalScrape", "PHYVehicleMetalHollowH", "PHYGenericMetalSheetLarge" } };
    SoundPick g_sndGear   = { { "PHYGenericMetalSmallH", "PHYGenericMetalMediumL", nullptr } };
    int32_t   g_bellyLoop = -1;
    double    g_bellyLoopUntil = 0.0;

    const uint8_t* soundOf(SoundPick& pick) {
      if (!pick.tried) {
        pick.tried = true;

        for (const char* name : pick.names) {
          if (name && (pick.form = vrFindGameSound(name))) {
            Logger::info(str::format("VR: Plane physics: sound ", name, " found (", vrGameSoundFile(pick.form) ? vrGameSoundFile(pick.form) : "?", ")"));
            break;
          }
        }

        if (!pick.form)
          Logger::warn(str::format("VR: Plane physics: none of the sounds ", pick.names[0], " ... found: silent"));
      }

      return pick.form;
    }

    void play(SoundPick& pick, const VrVector3& at, float volume, bool belly = false) {
      const uint8_t* form = soundOf(pick);

      if (!form)
        return;

      int32_t id = vrPlayGameSound(form, VrGame::SoundFlag3D | VrGame::SoundFlagOneShot, at, volume, 1.0f);

      // a looping one (the scrape) stopped after 2 s
      if (belly && id >= 0 && vrGameSoundLoops(form)) {
        g_bellyLoop = id;
        g_bellyLoopUntil = clockNow() + 2.0;
      }
    }

    // ---- the game's Havok ray (as vr_own_car.cpp rawRay / vr_weapon_hand.cpp titanRayCast: bhkPickData 0x004A3C20, its ends 0x004A3DA0 /
    // 0x004A3EB0, the filter 0x004A3F70 (layer 0x23, the camera's pick), cast by the player's cell's bhkWorld 0x004543C0 via vtable +0xC8;
    // fraction +0x40, collidable +0x80 (layer +0x1C & 0x7F)); our copy here so the P-51's own box is skipped ----
    using PickInitFn   = void  (__fastcall*)(void* pick, void* unused);
    using PickPointFn  = void  (__fastcall*)(void* pick, void* unused, const VrVector3* point);
    using PickFilterFn = void  (__fastcall*)(void* pick, void* unused, uint32_t filter);
    using CellWorldFn  = void* (__fastcall*)(void* cell, void* unused);
    using WorldPickFn  = bool  (__fastcall*)(void* world, void* unused, void* pick);
    using GetBodyFn    = uintptr_t (__fastcall*)(uintptr_t collision, void* unused);
    constexpr uintptr_t PickInit      = 0x004A3C20;
    constexpr uintptr_t PickFrom      = 0x004A3DA0;
    constexpr uintptr_t PickTo        = 0x004A3EB0;
    constexpr uintptr_t PickFilter    = 0x004A3F70;
    constexpr uintptr_t CellWorld     = 0x004543C0;
    constexpr uintptr_t WorldPickSlot = 0xC8;
    constexpr uintptr_t RefCell       = 0x40;
    constexpr uint8_t PickInitPrologue[]   = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x4D, 0xFC };
    constexpr uint8_t PickPointPrologue[]  = { 0x53, 0x8B, 0xDC, 0x51, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04 };
    constexpr uint8_t PickFilterPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8D, 0x4D, 0x08 };
    constexpr uint8_t CellWorldPrologue[]  = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xFC };
    constexpr uint32_t RayLayer = 0x23;
    int g_rayOk = -1;
    uint32_t g_rays = 0;

    struct Hit { bool hit = false; float fraction = 1.0f; uint32_t layer = 0; uintptr_t collidable = 0; };

    bool rawRay(uintptr_t self, const VrVector3& from, const VrVector3& to, Hit& out) {
      out = Hit();

      if (g_rayOk < 0) {
        g_rayOk = VrGameMemory::matches(PickInit, PickInitPrologue, sizeof(PickInitPrologue))
               && VrGameMemory::matches(PickFrom, PickPointPrologue, sizeof(PickPointPrologue))
               && VrGameMemory::matches(PickTo, PickPointPrologue, sizeof(PickPointPrologue))
               && VrGameMemory::matches(PickFilter, PickFilterPrologue, sizeof(PickFilterPrologue))
               && VrGameMemory::matches(CellWorld, CellWorldPrologue, sizeof(CellWorldPrologue)) ? 1 : 0;
        Logger::info(g_rayOk ? "VR: Plane physics: the game's Havok ray found (the look ahead)"
                             : "VR: Plane physics: the game's Havok ray NOT where it was found: no look ahead");
      }

      if (g_rayOk != 1 || !self)
        return false;

      auto sane = [] (const VrVector3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < 1.0e6f && std::fabs(v.y) < 1.0e6f && std::fabs(v.z) < 1.0e6f;
      };

      // the 150 m cap (as vr_own_car: a stack overflow in Havok's queue with wild ends)
      if (!sane(from) || !sane(to) || vrLength(to - from) > 150.0f * U)
        return false;

      void* cell = VrGameMemory::readable(self + RefCell, 4) ? rd<void*>(self, RefCell) : nullptr;
      void* world = cell ? reinterpret_cast<CellWorldFn>(CellWorld)(cell, nullptr) : nullptr;

      if (!world)
        return false;

      char note[160];
      std::snprintf(note, sizeof(note), "plane look-ahead ray %.1f %.1f %.1f -> %.1f %.1f %.1f, world %p", from.x, from.y, from.z, to.x, to.y, to.z, world);
      vrCrashPhysicsBegin(note);
      alignas(16) uint8_t pick[0x100] = { };
      reinterpret_cast<PickInitFn>(PickInit)(pick, nullptr);
      reinterpret_cast<PickPointFn>(PickFrom)(pick, nullptr, &from);
      reinterpret_cast<PickPointFn>(PickTo)(pick, nullptr, &to);
      reinterpret_cast<PickFilterFn>(PickFilter)(pick, nullptr, RayLayer);
      auto vtable = rd<uintptr_t>(reinterpret_cast<uintptr_t>(world), 0);
      reinterpret_cast<WorldPickFn>(rd<uintptr_t>(vtable, WorldPickSlot))(world, nullptr, pick);
      vrCrashPhysicsEnd();
      g_rays++;

      uintptr_t collidable = 0;
      std::memcpy(&collidable, pick + 0x80, sizeof(collidable));

      if (!collidable)
        return true;

      float fraction = 1.0f;
      std::memcpy(&fraction, pick + 0x40, sizeof(fraction));
      out.hit = true;
      out.collidable = collidable;
      out.fraction = std::clamp(fraction, 0.0f, 1.0f);
      out.layer = VrGameMemory::readable(collidable + 0x1C, 4) ? (rd<uint32_t>(collidable, 0x1C) & 0x7F) : 0;
      return true;
    }

    // statics, animated statics, glass, trees, props, terrain, traps, ground, invisible walls (as vr_own_car solidLayer)
    bool solidLayer(uint32_t layer) {
      return layer == 1 || layer == 2 || layer == 3 || layer == 9 || layer == 10 || layer == 13 || layer == 14 || layer == 17 || layer == 27;
    }

    // a solid hit along from -> to, the P-51's own box (its roll node's Havok body) and anything not solid passed through
    bool solidRay(uintptr_t self, uintptr_t ownCollidable, const VrVector3& from, const VrVector3& to, float& fraction, uint32_t& layer) {
      const float total = vrLength(to - from);
      fraction = 1.0f;

      if (total < 1e-3f)
        return false;

      const VrVector3 dir = (to - from) * (1.0f / total);
      VrVector3 start = from;

      for (int i = 0; i < 5; i++) {
        Hit h;

        if (!rawRay(self, start, to, h) || !h.hit)
          return false;

        VrVector3 point = start + (to - start) * h.fraction;

        if (solidLayer(h.layer) && h.collidable != ownCollidable) {
          fraction = std::clamp(vrLength(point - from) / total, 0.0f, 1.0f);
          layer = h.layer;
          return true;
        }

        start = point + dir * (0.03f * U);

        if (vrLength(start - from) >= total)
          return false;
      }

      return false;
    }

    // ---- our models' outer points (NIF units, +X right, +Y forward, +Z up; read from the NIFs by trem_pouso_nif.py --pontos, 04/12):
    // nose, tail, left tip, right tip, top, under the nose ----
    struct Outline { VrVector3 p[6]; };
    const Outline Outlines[6] = {
      { { { -2, 161, -39 }, { 0, -341, -23 }, { -342, 3, -70 }, { 342, 3, -70 }, { 0, -286, 47 }, { 0, 120, -80 } } },     // 0 = 1 Stearman
      { { { -2, 161, -39 }, { 0, -341, -23 }, { -342, 3, -70 }, { 342, 3, -70 }, { 0, -286, 47 }, { 0, 120, -80 } } },     // 1 Stearman
      { { { 19, 145, -36 }, { 19, -327, 1 }, { -332, 5, 22 }, { 371, 5, 22 }, { 19, -290, 40 }, { 19, 120, -70 } } },      // 2 Maule
      { { { 0, 276, -47 }, { -2, -239, -21 }, { -351, 179, 11 }, { 351, 179, 11 }, { 0, -140, 59 }, { 0, 250, -100 } } },  // 3 Biplano
      { { { 18, 165, -18 }, { 18, -304, 69 }, { -272, 32, -43 }, { 308, 32, -43 }, { 18, -269, 77 }, { 18, 140, -60 } } }, // 4 SF.260
      { { { 17, 151, -10 }, { 17, -500, -33 }, { -501, 3, -50 }, { 535, 3, -50 }, { 17, -489, 21 }, { 17, 130, -80 } } },  // 5 Junkers
    };
    const char* OutlineNames[6] = { "nose", "tail", "left wing tip", "right wing tip", "top", "under the nose" };

    // ---- the gear nodes of our model ----
    uintptr_t g_gearModel = 0;
    uintptr_t g_gearNode[3] = { };   // L, R, N
    float     g_gearDrawn = -1.0f;

    // ---- the scripts ----
    void compileScripts() {
      if (g_scriptsTried)
        return;

      g_scriptsTried = true;

      // fA 0: packed: gear [16] x 100 + 1000 on the ground [18] + 2000 stalled [23] + 4000 engine stopped [19] + 8000 gear asked down [17]
      // fA 1: *_P51Clearance; -1 when not piloting
      g_stateScript = vrNvseCompile(
        "ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\narray_var aS\nfloat fV\n"
        "Begin Function { rWho, fA, fB, fC, fD }\n"
        "let fV := -1\n"
        "if eval rWho.AuxVarGetFlt \"_P51Piloting\" == 0\nSetFunctionValue fV\nreturn\nendif\n"
        "let aS := rWho.AuxVarGetAsArr \"_P51State\"\n"
        "if eval (ar_Size aS) != 30\nSetFunctionValue fV\nreturn\nendif\n"
        "if fA == 0\n"
        "let fV := aS[16] * 100 + 1000 * aS[18] + 2000 * aS[23] + 8000 * aS[17]\n"
        "if eval aS[19] > 0\nlet fV += 4000\nendif\n"
        "else\nlet fV := rWho.AuxVarGetFlt \"*_P51Clearance\"\nendif\n"
        "SetFunctionValue fV\nEnd\n");

      // The landing / impact rules. Each frame: without an impact the state is kept (the stash p51Bounce used: speed, throttle, hull);
      // with the mod's *_P51Impact (1 the wheels / belly, 10-16 its hull rays) judged. Returns 0 nothing, 2 hard landing, 3 belly,
      // 4 scrape, 5 bounce, 10 + n a crash (1 sink, 2 bank, 3 nose down, 4 belly too fast, 5 hull hit fast, 6 the hull gone)
      std::string rules = str::format(
        "ref rWho\nref rCraft\nfloat fA\nfloat fB\nfloat fC\nfloat fD\narray_var aS\narray_var aCfg\n"
        "float fImp\nfloat fHull\nfloat fWas\nfloat fKn\nfloat fSink\nfloat fCfg\nfloat fUpZ\nfloat fNoseZ\nfloat fGear\nfloat fDmg\nfloat fGoal\nfloat fRet\nint iCrash\n"
        "Begin Function { rWho, fA, fB, fC, fD }\n"
        "let fRet := 0\n"
        "if eval rWho.AuxVarGetFlt \"_P51Piloting\" == 0\nSetFunctionValue 0\nreturn\nendif\n"
        "let aS := rWho.AuxVarGetAsArr \"_P51State\"\n"
        "if eval (ar_Size aS) != 30\nSetFunctionValue 0\nreturn\nendif\n"
        "let fImp := rWho.AuxVarGetFlt \"*_P51Impact\"\n"
        "let fHull := rWho.AuxVarGetFlt \"_P51HullHealth\"\n"
        "if fImp == 0\n"
        "if eval aS[19] == 0\n"
        "rWho.AuxVarSetFlt \"*_FNVVRBounceVX\" aS[0]\nrWho.AuxVarSetFlt \"*_FNVVRBounceVY\" aS[1]\nrWho.AuxVarSetFlt \"*_FNVVRBounceVZ\" aS[2]\n"
        "rWho.AuxVarSetFlt \"*_FNVVRBounceThr\" aS[15]\nrWho.AuxVarSetFlt \"*_FNVVRBounceHull\" fHull\n"
        "endif\n"
        "SetFunctionValue 0\nreturn\nendif\n"
        "rWho.AuxVarSetFlt \"*_P51Impact\" 0\n"
        "if eval rWho.AuxVarGetFlt \"_P51Crashed\" || rWho.AuxVarGetFlt \"*_P51CrashPending\" || fHull <= 0\nSetFunctionValue 0\nreturn\nendif\n"
        "let fCfg := 0.44\n"
        "let aCfg := rWho.AuxVarGetAsArr \"*_P51Config\"\n"
        "if eval (ar_Size aCfg) == 8\nlet fCfg := aCfg[5]\nendif\n"
        "let fKn := rWho.AuxVarGetFlt \"*_P51ImpactSpeedKnots\"\n"
        "let fSink := 0 - (rWho.AuxVarGetFlt \"*_FNVVRBounceVZ\") * fCfg\n"
        "let fGear := aS[16]\nlet fUpZ := aS[11]\nlet fNoseZ := aS[5]\n"
        "let fWas := rWho.AuxVarGetFlt \"*_FNVVRBounceHull\"\n"
        "if fWas <= 0\nlet fWas := fHull\nendif\n"
        "let iCrash := 0\nlet fDmg := 0\n"
        "if fImp == 1\n"
        "if fSink >= ", g_crashSink, "\nlet iCrash := 1\n"
        "elseif fUpZ < 0.5 && fKn >= ", SafeKnots, "\nlet iCrash := 2\n"
        "elseif fNoseZ < -0.45 && fKn >= ", SafeKnots, "\nlet iCrash := 3\n"
        "elseif fGear < 0.95 && fKn >= ", BellyWreckKn, "\nlet iCrash := 4\n"
        "elseif fGear < 0.95 && fSink >= ", BellySink, "\nlet iCrash := 4\n"
        "elseif fGear < 0.95\n"
        // belly: sliding on, 85 % of its speed over the ground, the engine stopped (the mod's [19]: throttle 0, +0.25 drag), no rollout
        "let aS[0] := 0.85 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVX\")\nlet aS[1] := 0.85 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVY\")\n"
        "let aS[2] := 0\nlet aS[18] := 1\nlet aS[19] := 1\nlet aS[15] := 0\n"
        "let fDmg := ", BellyDamage, "\nlet fRet := 3\n"
        "else\n"
        // hard on its wheels: rolls on at its speed, the engine kept, the hull's loss by the sink
        "let aS[0] := rWho.AuxVarGetFlt \"*_FNVVRBounceVX\"\nlet aS[1] := rWho.AuxVarGetFlt \"*_FNVVRBounceVY\"\n"
        "let aS[2] := 0\nlet aS[18] := 1\nlet aS[19] := 0\nlet aS[15] := rWho.AuxVarGetFlt \"*_FNVVRBounceThr\"\n"
        "let fDmg := ", HardBase, " + ", HardPerMs, " * (fSink - ", SoftSink, ")\n"
        "if fDmg < ", HardBase, "\nlet fDmg := ", HardBase, "\nendif\n"
        "let fRet := 2\n"
        "endif\n"
        "else\n"
        "if fKn >= ", g_wreckKnots, "\nlet iCrash := 5\n"
        "elseif fKn < ", SafeKnots, "\n"
        // a scrape: the mod stopped it where it was; the engine kept
        "let aS[19] := 0\nlet aS[15] := rWho.AuxVarGetFlt \"*_FNVVRBounceThr\"\n"
        "let fDmg := ", ScrapeDamage, "\nlet fRet := 4\n"
        "else\n"
        // a bounce off it: half its speed, a kick up, the engine kept, the hull's loss as the mod's (20 + 1.4 per knot, at most 75)
        "let aS[0] := 0.5 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVX\")\nlet aS[1] := 0.5 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVY\")\n"
        "let aS[2] := 0 - 0.4 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVZ\")\n"
        "if eval aS[2] < 4\nlet aS[2] := 4\nendif\n"
        "let aS[18] := 0\nlet aS[19] := 0\nlet aS[15] := rWho.AuxVarGetFlt \"*_FNVVRBounceThr\"\n"
        "let fDmg := 20 + 1.4 * fKn\n"
        "if fDmg > 75\nlet fDmg := 75\nendif\n"
        "let fRet := 5\n"
        "endif\n"
        "endif\n"
        "if iCrash == 0\n"
        "let fGoal := fWas - fDmg\n"
        "if fGoal <= 0\nlet iCrash := 6\nelse\n"
        "let fDmg := fGoal - fHull\n"
        "if fDmg > 0\nCall (CompileScript \"P51Flight/Health.gek\") 4 fDmg\n"
        "elseif fDmg < 0\nlet fDmg := 0 - fDmg\nCall (CompileScript \"P51Flight/Health.gek\") 1 fDmg\nendif\n"
        "rWho.AuxVarSetFlt \"*_FNVVRBounceHull\" fGoal\n"
        "rWho.AuxVarSetFromArr \"_P51State\" aS\n"
        "endif\n"
        "endif\n"
        "if iCrash\n"
        "rWho.AuxVarSetFlt \"*_P51CrashPending\" 1\n"
        "rWho.AuxVarSetFromArr \"_P51State\" aS\n"
        "let rCraft := rWho.AuxVarGetRef \"_P51Craft\"\n"
        "if eval IsFormValid rCraft\nCall (CompileScript \"P51Flight/Crash.gek\") rCraft aS\nendif\n"
        "let fRet := 10 + iCrash\n"
        "endif\n"
        "SetFunctionValue fRet\nEnd\n");
      g_rulesScript = vrNvseCompile(rules.c_str());

      // the look ahead's hit: fA 1 a crash (the mod's Crash.gek), 2 stopped short of it with fB hull lost (a crash if none is left)
      g_hitScript = vrNvseCompile(
        "ref rWho\nref rCraft\nfloat fA\nfloat fB\nfloat fC\nfloat fD\narray_var aS\nfloat fHull\nfloat fRet\n"
        "Begin Function { rWho, fA, fB, fC, fD }\n"
        "let fRet := 0\n"
        "if eval rWho.AuxVarGetFlt \"_P51Piloting\" == 0\nSetFunctionValue 0\nreturn\nendif\n"
        "if eval rWho.AuxVarGetFlt \"_P51Crashed\" || rWho.AuxVarGetFlt \"*_P51CrashPending\"\nSetFunctionValue 0\nreturn\nendif\n"
        "let aS := rWho.AuxVarGetAsArr \"_P51State\"\n"
        "if eval (ar_Size aS) != 30\nSetFunctionValue 0\nreturn\nendif\n"
        "let fRet := 2\n"
        "if fA == 2\n"
        "let aS[0] := 0\nlet aS[1] := 0\n"
        "if eval aS[2] < 0\nlet aS[2] := 0\nendif\n"
        "rWho.AuxVarSetFromArr \"_P51State\" aS\n"
        "let fHull := Call (CompileScript \"P51Flight/Health.gek\") 1 fB\n"
        "rWho.AuxVarSetFlt \"*_FNVVRBounceHull\" fHull\n"
        "if fHull > 0\nSetFunctionValue fRet\nreturn\nendif\n"
        "endif\n"
        "rWho.AuxVarSetFlt \"*_P51CrashPending\" 1\n"
        "let rCraft := rWho.AuxVarGetRef \"_P51Craft\"\n"
        "if eval IsFormValid rCraft\nCall (CompileScript \"P51Flight/Crash.gek\") rCraft aS\nendif\n"
        "let fRet := 1\n"
        "SetFunctionValue fRet\nEnd\n");

      Logger::info(str::format("VR: Plane physics: scripts compiled: the state ", g_stateScript ? "yes" : "NO", ", the landing rules ",
        g_rulesScript ? "yes" : "NO (21/11's bounce used instead)", ", the look ahead's hit ", g_hitScript ? "yes" : "NO"));
    }

    // a gear node folded: 1 down (its own pose), 0 up (90 deg inward, 40 % size, hidden)
    void poseGear(uintptr_t node, int which, float g) {
      float a = (1.0f - g) * 1.5707963f;
      float c = std::cos(a), s = std::sin(a);
      float r[9];

      if (which == 2) {
        // the nose (or the tail) wheel: about X, toward the middle (the nose backward, a tail wheel forward)
        float y = rd<VrVector3>(node, VrGame::ObjectLocalTranslation).y;
        float t = y > 0.0f ? -s : s;
        const float m[9] = { 1.0f, 0.0f, 0.0f, 0.0f, c, -t, 0.0f, t, c };
        std::memcpy(r, m, sizeof(r));
      } else {
        // the left leg's foot inward (+X): about Y by -a; the right's by +a
        float t = which == 0 ? -s : s;
        const float m[9] = { c, 0.0f, t, 0.0f, 1.0f, 0.0f, -t, 0.0f, c };
        std::memcpy(r, m, sizeof(r));
      }

      float scale = 0.4f + 0.6f * g;
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), r, sizeof(r));
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalScale), &scale, sizeof(scale));
      uint32_t flags = rd<uint32_t>(node, VrGame::ObjectFlags);
      flags = g < 0.03f ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectFlags), &flags, sizeof(flags));
    }

    VrVector3 modelPoint(uintptr_t model, const VrVector3& local) {
      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(model + VrGame::ObjectWorldRotation), sizeof(r));
      VrVector3 right   = { r[0], r[3], r[6] };
      VrVector3 forward = { r[1], r[4], r[7] };
      VrVector3 up      = { r[2], r[5], r[8] };
      float scale = rd<float>(model, VrGame::ObjectWorldScale);
      return rd<VrVector3>(model, VrGame::ObjectWorldTranslation) + (right * local.x + forward * local.y + up * local.z) * scale;
    }

    uintptr_t ownCollidable(uintptr_t roll) {
      if (!roll || !VrGameMemory::readable(roll + VrGame::ObjectCollision, 4))
        return 0;

      uintptr_t collision = rd<uintptr_t>(roll, VrGame::ObjectCollision);
      uintptr_t body = collision ? reinterpret_cast<GetBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
      uintptr_t hk = body && VrGameMemory::readable(body + VrGame::RefObjectHavok, 4) ? rd<uintptr_t>(body, VrGame::RefObjectHavok) : 0;
      return hk ? hk + 0x10 : 0;
    }

    // ---- the look ahead ----
    float    g_aheadWarnWait = 0.0f, g_aheadLogWait = 0.0f;
    double   g_aheadHitAt = -100.0;
    uint32_t g_aheadHits = 0;

    void lookAhead(uintptr_t self, uintptr_t roll, uintptr_t model, float dt) {
      const float speed = vrLength(g_vel);   // units/s
      const float knots = speed / U * 1.94384f;

      // moving, flown 3 s, not right after a hit we answered
      if (!g_aheadOn || !model || speed < 4.0f * U || clockNow() - g_flightSince < 3.0 || clockNow() - g_aheadHitAt < 0.5)
        return;

      const VrVector3 dir = g_vel * (1.0f / speed);
      const float reach = speed * std::max(dt, 0.011f) * 1.5f + 0.5f * U;
      uint32_t index = std::min<uint32_t>(vrOptionsPlaneIndex(), 5);
      const Outline& o = Outlines[index];
      uintptr_t own = ownCollidable(roll);

      for (int i = 0; i < 6; i++) {
        // on the ground the point under the nose is the runway's
        if (i == 5 && g_ground)
          continue;

        VrVector3 from = modelPoint(model, o.p[i]);
        float frac = 1.0f;
        uint32_t layer = 0;

        if (!solidRay(self, own, from, from + dir * reach, frac, layer))
          continue;

        g_aheadHits++;
        g_aheadHitAt = clockNow();
        bool wreck = knots >= g_wreckKnots;
        float damage = 5.0f + 0.5f * knots;
        double result = 0.0;
        bool ran = g_hitScript && vrNvseNumberRefNumbers(g_hitScript, reinterpret_cast<void*>(self), wreck ? 1.0f : 2.0f, damage, 0.0f, 0.0f, result);
        Logger::info(str::format("VR: Plane physics: ahead: the ", OutlineNames[i], " meets something solid (layer ", layer, ") ", frac * reach / U,
          " m ahead at ", knots, " kt (", speed / U, " m/s): ", !ran ? "its script did NOT run" : result > 1.5 ? str::format("stopped short of it, ", damage, " hull lost")
          : result > 0.5 ? (wreck ? "a CRASH (at or over d3d9.vrPlaneWreckKnots)" : "a CRASH (no hull left)") : "nothing (not piloting / already crashing)",
          " (hit #", g_aheadHits, ")"));

        if (ran && result > 0.5) {
          play(g_sndHard, from, 1.0f);
          pulse(1.0f, 0.35f);
        }

        return;
      }

      // the terrain 4 s ahead of the nose (at most 140 m): a warning only, in the air
      g_aheadWarnWait -= dt;
      g_aheadLogWait -= dt;

      // not on a landing approach (gear down, under 70 kt, the path under 10 deg down: the runway ahead is meant)
      const bool approach = g_gear > 0.95f && knots < 70.0f && -dir.z < 0.17f;

      if (g_ground || approach || g_aheadWarnWait > 0.0f)
        return;

      VrVector3 nose = modelPoint(model, o.p[0]);
      float span = std::min(speed * 4.0f, 140.0f * U);
      float frac = 1.0f;
      uint32_t layer = 0;

      if (solidRay(self, own, nose, nose + dir * span, frac, layer)) {
        float seconds = frac * span / speed;
        g_aheadWarnWait = 0.5f;
        pulse(0.45f, 0.08f);

        if (g_aheadLogWait <= 0.0f) {
          g_aheadLogWait = 5.0f;
          Logger::info(str::format("VR: Plane physics: ahead: the ground or something solid (layer ", layer, ") ", frac * span / U, " m ahead, ",
            seconds, " s at ", knots, " kt: PULL UP (a haptic pulse each 0.5 s)"));
        }
      }
    }

    // ---- the warnings ----
    float g_warnWait = 0.0f, g_stallWait = 0.0f;
    bool  g_gearWarned = false, g_stallSaid = false;

    void warnings(const VrVector3& at, float dt) {
      if (!g_warnOn)
        return;

      const float knots = vrLength(g_vel) / U * 1.94384f;
      const float vz = g_vel.z / U;
      g_warnWait -= dt;
      g_stallWait -= dt;

      // gear up (or not down), low, slow and sinking: Drivables' "GEAR UP / LOWER BEFORE LANDING"
      bool low = g_clearance >= 0.0f && g_clearance < 30.0f * U;
      bool gearUp = !g_ground && g_gear < 0.5f && low && knots < 60.0f && vz < -0.5f;

      if (gearUp && g_warnWait <= 0.0f) {
        g_warnWait = 1.0f;
        pulse(0.6f, 0.15f);
        vrPlayInterfaceSound("UIMenuCancel");

        if (!g_gearWarned) {
          g_gearWarned = true;
          Logger::info(str::format("VR: Plane physics: gear warning: the gear UP ", g_clearance / U, " m over the ground at ", knots, " kt sinking ",
            -vz, " m/s: a pulse and UIMenuCancel each second (A or X + left trigger lowers it)"));
        }
      } else if (!gearUp) {
        g_gearWarned = g_gearWarned && !(g_gear > 0.95f || g_ground);
      }

      // stalled in the air: a buzz (Drivables' "STALL WARNING")
      if (g_stall && !g_ground) {
        if (g_stallWait <= 0.0f) {
          g_stallWait = 0.4f;
          pulse(0.3f, 0.25f);
        }

        if (!g_stallSaid) {
          g_stallSaid = true;
          Logger::info(str::format("VR: Plane physics: STALL (the mod's [23]) at ", knots, " kt, ", g_clearance / U, " m over the ground: a buzz each 0.4 s"));
        }
      } else {
        g_stallSaid = false;
      }
    }

    void resetFlight() {
      g_known = false;
      g_velOk = false;
      g_velFrames = 0;
      g_vel = { };
      g_clearance = -1.0f;
      g_gearWarned = false;
      g_stallSaid = false;
    }

  }


  void vrPlanePhysicsConfigure(bool landingRules, bool lookAhead, bool gearAnim, bool gearWarning, bool brakeTrigger, bool gearChord,
                               float crashSinkMs, float wreckKnots) {
    g_rulesOn    = landingRules;
    g_aheadOn    = lookAhead;
    g_gearAnimOn = gearAnim;
    g_warnOn     = gearWarning;
    g_brakeLT    = brakeTrigger;
    g_gearChord  = gearChord;
    g_crashSink  = std::clamp(crashSinkMs, 2.0f, 30.0f);
    g_wreckKnots = std::clamp(wreckKnots, 25.0f, 500.0f);
    Logger::info(str::format("VR: Plane physics (04/12, the airplanes' landing, collision and gear): d3d9.vrPlaneLandingRules ", landingRules ? "True" : "False",
      ", vrPlaneLookAhead ", lookAhead ? "True" : "False", ", vrPlaneGearAnim ", gearAnim ? "True" : "False", ", vrPlaneGearWarning ", gearWarning ? "True" : "False",
      ", vrPlaneBrakeTrigger ", brakeTrigger ? "True" : "False", ", vrPlaneGearChord ", gearChord ? "True" : "False",
      ", vrPlaneCrashSinkMs ", g_crashSink, " (m/s), vrPlaneWreckKnots ", g_wreckKnots, " (kt); fixed: safe ", SafeKnots, " kt, belly wreck ", BellyWreckKn,
      " kt / ", BellySink, " m/s, belly hull ", BellyDamage, ", hard hull ", HardBase, " + ", HardPerMs, "/(m/s) over ", SoftSink, " m/s"));
  }


  bool vrPlaneLandingRules() {
    // the old bounce (vr_aircraft.cpp p51Bounce) back only if the rules' script did not compile
    return g_rulesOn && (!g_scriptsTried || g_rulesScript);
  }


  bool vrPlaneBrakeTrigger() {
    return g_brakeLT;
  }


  bool vrPlaneGearChord() {
    return g_gearChord;
  }


  bool vrPlaneOnGround() {
    return g_known && g_ground;
  }


  bool vrPlanePhysicsHaptics(float amp[2], float& seconds) {
    amp[0] = amp[1] = 0.0f;
    seconds = 0.0f;

    if (!g_pulseNew)
      return false;

    g_pulseNew = false;
    amp[0] = amp[1] = std::clamp(g_pulseAmp, 0.0f, 1.0f);
    seconds = std::max(0.03f, g_pulseSec);
    return true;
  }


  void vrPlaneGearPose(uintptr_t model, bool piloting) {
    if (!g_gearAnimOn || !model)
      return;

    if (model != g_gearModel) {
      g_gearModel = model;
      const char* names[3] = { "FNVVRGearL", "FNVVRGearR", "FNVVRGearN" };
      uint32_t found = 0;

      for (int i = 0; i < 3; i++)
        found += (g_gearNode[i] = vrFindGameObject(model, names[i], 3)) ? 1 : 0;

      g_gearDrawn = -1.0f;
      Logger::info(found
        ? str::format("VR: Plane physics: gear: ", found, " gear nodes on ", vrOptionsPlaneModel() ? vrOptionsPlaneModel() : "the model",
                      " (L ", g_gearNode[0] ? "yes" : "no", ", R ", g_gearNode[1] ? "yes" : "no", ", nose/tail ", g_gearNode[2] ? "yes" : "no",
                      "): folded with the mod's gear position")
        : str::format("VR: Plane physics: gear: NO gear nodes (FNVVRGearL/R/N) on ", vrOptionsPlaneModel() ? vrOptionsPlaneModel() : "the model",
                      ": its wheels drawn fixed (install the models from fnvvr-aviao\\saida-trem, made by trem_pouso_nif.py)"));
    }

    // parked: drawn as last flown (down unless it was left on its belly)
    float g = std::clamp(g_gear, 0.0f, 1.0f);

    if (!piloting && !g_known)
      g = 1.0f;

    if (std::fabs(g - g_gearDrawn) < 1e-4f)
      return;

    g_gearDrawn = g;

    for (int i = 0; i < 3; i++)
      if (g_gearNode[i])
        poseGear(g_gearNode[i], i, g);
  }


  void vrPlanePhysicsFrame(uintptr_t player, uintptr_t roll, uintptr_t model, bool piloting, float dt) {
    // a looping scrape stopped
    if (g_bellyLoop >= 0 && clockNow() > g_bellyLoopUntil) {
      vrStopGameSound(g_bellyLoop);
      g_bellyLoop = -1;
    }

    if (!piloting || !player || !roll) {
      if (g_wasPiloting)
        Logger::info(str::format("VR: Plane physics: out of the airplane (look-ahead rays this flight ", g_rays, ", hits ", g_aheadHits, ")"));

      g_wasPiloting = false;
      resetFlight();
      return;
    }

    compileScripts();

    if (!g_wasPiloting) {
      g_wasPiloting = true;
      g_flightSince = clockNow();
      g_rays = 0;
      g_aheadHits = 0;
      Logger::info(str::format("VR: Plane physics: piloting: landing rules ", g_rulesOn ? "on" : "off", ", look ahead ", g_aheadOn ? "on" : "off",
        ", gear animation ", g_gearAnimOn ? "on" : "off", ", warnings ", g_warnOn ? "on" : "off", ", model ", model ? "ours" : "the P-51's own"));
    }

    dt = std::clamp(dt, 0.001f, 0.1f);
    const VrVector3 at = rd<VrVector3>(roll, VrGame::ObjectWorldTranslation);

    // the velocity (world units/s) from the roll node, smoothed over ~0.1 s; a jump of 50 m (a load, a recall) starts it again
    if (g_velFrames > 0 && vrLength(at - g_lastAt) < 50.0f * U) {
      VrVector3 now = (at - g_lastAt) * (1.0f / dt);
      float k = std::min(1.0f, dt / 0.1f);
      g_vel = g_velOk ? g_vel + (now - g_vel) * k : now;
      g_velOk = ++g_velFrames > 3;
    } else {
      g_velFrames = 1;
      g_velOk = false;
    }

    g_lastAt = at;

    // the mod's state
    double v = -1.0;

    if (g_stateScript && vrNvseNumberRefNumbers(g_stateScript, reinterpret_cast<void*>(player), 0.0f, 0.0f, 0.0f, 0.0f, v) && v >= 0.0) {
      int hi = int(v / 1000.0 + 1e-6);
      float gear = float(v - double(hi) * 1000.0) / 100.0f;
      bool ground = hi & 1, stall = (hi & 2) != 0, engineOff = (hi & 4) != 0;
      float target = (hi & 8) ? 1.0f : 0.0f;
      const float knots = vrLength(g_vel) / U * 1.94384f;

      if (g_known) {
        if (target != g_gearTarget)
          Logger::info(str::format("VR: Plane physics: gear ", target > 0.5f ? "DOWN" : "UP", " asked (", g_clearance / U, " m over the ground, ", knots, " kt)"));

        if ((gear >= 0.999f && g_gear < 0.999f) || (gear <= 0.001f && g_gear > 0.001f)) {
          Logger::info(str::format("VR: Plane physics: gear locked ", gear > 0.5f ? "DOWN" : "UP", " (", g_gearNode[0] || g_gearNode[1] ? "our model's legs folded" : "no legs drawn", ")"));
          play(g_sndGear, at, 0.6f);
          pulse(0.25f, 0.06f);
        }

        if (ground != g_groundRaw) {
          g_groundRaw = ground;
          g_groundRawSince = clockNow();
        }

        // on the ground at once; back in the air only after 0.5 s off it
        bool steady = g_groundRaw ? true : (g_ground && clockNow() - g_groundRawSince < 0.5 ? true : false);

        if (steady && !g_ground) {
          float sink = -g_airVz;
          Logger::info(str::format("VR: Plane physics: TOUCHDOWN at ", knots, " kt sinking ", sink, " m/s (", sink * 196.85f, " ft/min), gear ",
            g_gear > 0.95f ? "down" : "UP", " after ", clockNow() - g_groundSince, " s in the air", sink < SoftSink && g_gear > 0.95f ? ": soft, it rolls out (the mod's)" : ""));
          play(g_sndTouch, at, std::clamp(0.35f + sink * 0.1f, 0.2f, 1.0f));
          pulse(std::clamp(0.2f + sink * 0.08f, 0.2f, 0.8f), 0.1f);
          g_groundSince = clockNow();
        } else if (!steady && g_ground) {
          Logger::info(str::format("VR: Plane physics: LIFT-OFF at ", knots, " kt after ", clockNow() - g_groundSince, " s on the ground (the lift over the weight; 0.5 s off it)"));
          g_groundSince = clockNow();
        }

        ground = steady;
      } else {
        g_groundSince = clockNow();
        g_groundRaw = ground;
        g_groundRawSince = clockNow();
        Logger::info(str::format("VR: Plane physics: the mod's state read: gear ", gear, " (asked ", target, "), on the ground ", ground ? 1 : 0,
          ", stalled ", stall ? 1 : 0, ", engine stopped ", engineOff ? 1 : 0));
      }

      g_known = true;
      g_gear = gear;
      g_gearTarget = target;
      g_ground = ground;
      g_stall = stall;
      g_engineOff = engineOff;
    }

    if (!g_ground && g_velOk)
      g_airVz = g_vel.z / U;

    g_clearWait -= dt;

    if (g_stateScript && g_clearWait <= 0.0f) {
      g_clearWait = 0.1f;
      double c = -1.0;

      if (vrNvseNumberRefNumbers(g_stateScript, reinterpret_cast<void*>(player), 1.0f, 0.0f, 0.0f, 0.0f, c))
        g_clearance = float(c) > 50000.0f ? -1.0f : float(c);
    }

    // the landing and impact rules (the mod's *_P51Impact answered)
    if (g_rulesOn && g_rulesScript) {
      double r = 0.0;
      // its speed and sink as the stash had them (one frame before the touch)
      const float knots = vrLength(g_vel) / U * 1.94384f;

      if (vrNvseNumberRefNumbers(g_rulesScript, reinterpret_cast<void*>(player), 0.0f, 0.0f, 0.0f, 0.0f, r) && r > 0.5) {
        int code = int(r + 0.5);
        const char* crashWhy[7] = { "", "sinking at or over d3d9.vrPlaneCrashSinkMs", "banked over 60 deg", "nose down over 27 deg",
                                    "gear up too fast / sinking", "a hull hit at or over d3d9.vrPlaneWreckKnots", "the hull gone" };

        if (code >= 10) {
          Logger::info(str::format("VR: Plane physics: CRASH (", crashWhy[std::clamp(code - 10, 0, 6)], ") at ", knots, " kt, sinking ", -g_airVz,
            " m/s, gear ", g_gear, ": the mod's Crash.gek (its fireball, the pilot killed)"));
          pulse(1.0f, 0.6f);
        } else if (code == 3) {
          Logger::info(str::format("VR: Plane physics: BELLY landing (gear ", g_gear, ") at ", knots, " kt sinking ", -g_airVz, " m/s: sliding, engine stopped, ",
            BellyDamage, " hull, no rollout"));
          play(g_sndBelly, at, 1.0f, true);
          pulse(0.8f, 0.5f);
        } else if (code == 2) {
          Logger::info(str::format("VR: Plane physics: HARD landing at ", knots, " kt sinking ", -g_airVz, " m/s (", -g_airVz * 196.85f,
            " ft/min): rolls on at its speed, engine kept, hull lost ", std::max(HardBase, HardBase + HardPerMs * (-g_airVz - SoftSink)), " (about)"));
          play(g_sndHard, at, 0.9f);
          pulse(0.7f, 0.25f);
        } else if (code == 4) {
          Logger::info(str::format("VR: Plane physics: hull hit: a scrape under ", SafeKnots, " kt (", knots, " kt): stopped, engine kept, ", ScrapeDamage, " hull"));
          play(g_sndHard, at, 0.5f);
          pulse(0.4f, 0.12f);
        } else if (code == 5) {
          Logger::info(str::format("VR: Plane physics: hull hit at ", knots, " kt (under ", g_wreckKnots, "): bounced off, half its speed, the hull's loss kept"));
          play(g_sndHard, at, 1.0f);
          pulse(0.8f, 0.3f);
        }
      }
    }

    if (g_velOk && g_known) {
      lookAhead(player, roll, model, dt);
      warnings(at, dt);
    }
  }

}
