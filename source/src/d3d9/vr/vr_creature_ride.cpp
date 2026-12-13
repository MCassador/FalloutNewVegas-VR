/*
 * Ported from Filthy Casual TTR (https://github.com/nikamigaming-create/filthy-casual-ttr), vehicle-vr/bighorner_ride.hpp,
 * vehicle-vr/ride_challenge.hpp and scene_adapter.hpp, by nikamigaming-create / Nikami contributors, used under the MIT License:
 *
 * Copyright (c) 2026 Nikami contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * FNVVR changes: MODWVR's hands / grips / seat publication replaced by FNVVR's (vrCreatureRideInput, vrCreatureRideSeat);
 * FC's scripts run through FNVVR's xNVSE bridge (the calling reference passed as the first argument); FC's test JSON files left out.
 */
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_npc_touch.h"
#include "vr_creature_ride.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_nvse.h"

namespace dxvk {

  namespace {

    // ---- FC ride_challenge.hpp --------------------------------------------------------------------------------------------------------
    namespace creature_ride {
      constexpr float bighornerDefaultSeconds = 30.f, deathclawDefaultSeconds = 60.f;
      struct Challenge {
        float elapsed = 0, unheld = 0, duration = bighornerDefaultSeconds; bool controlled = false, thrown = false, warning = false, bucking = false; unsigned cue = 0;
        void reset(float seconds = bighornerDefaultSeconds) { *this = { }; duration = std::isfinite(seconds) && seconds >= 0 ? seconds : bighornerDefaultSeconds; controlled = duration == 0; }
        void update(float dt, bool live, bool bodyGrip) {
          if (!live || controlled || thrown) return; dt = std::clamp(dt, 0.f, .1f); elapsed += dt;
          if (elapsed >= duration) { elapsed = duration; controlled = true; warning = bucking = false; ++cue; return; }
          float phase = std::fmod(elapsed, 10.f); bool warn = phase >= 7.f && phase < 8.f; bool buck = phase >= 8.f;
          if (warn && !warning) ++cue; warning = warn; bucking = buck;
          unheld = buck && !bodyGrip ? unheld + dt : 0;
          if (unheld > .65f) thrown = true;
        }
      };
    }

    // ---- FC scene_adapter.hpp (FalloutNV 1.4.0.525 layouts, JIP LN GameObjects.h / netimmerse.h) ----------------------------------------
    namespace scene {
      struct Vec { float x = 0, y = 0, z = 0; };
      inline Vec operator+(Vec a, Vec b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
      inline Vec operator-(Vec a, Vec b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
      inline Vec operator*(Vec a, float s) { return { a.x * s, a.y * s, a.z * s }; }
      inline float distance(Vec a, Vec b) { Vec d = a - b; return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z); }
      struct Transform { float r[3][3]; Vec p; float scale; };
      static_assert(sizeof(Transform) == 0x34);
      template<class T> inline T& field(void* p, size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(p) + offset); }
      inline bool readable(const void* p, size_t n) { return p && VrGameMemory::readable(reinterpret_cast<uintptr_t>(p), n); }
      inline Vec rotate(const Transform& t, Vec v) { return { t.r[0][0] * v.x + t.r[0][1] * v.y + t.r[0][2] * v.z, t.r[1][0] * v.x + t.r[1][1] * v.y + t.r[1][2] * v.z, t.r[2][0] * v.x + t.r[2][1] * v.y + t.r[2][2] * v.z }; }
      inline Vec inverseRotate(const Transform& t, Vec v) { return { t.r[0][0] * v.x + t.r[1][0] * v.y + t.r[2][0] * v.z, t.r[0][1] * v.x + t.r[1][1] * v.y + t.r[2][1] * v.z, t.r[0][2] * v.x + t.r[1][2] * v.y + t.r[2][2] * v.z }; }
      inline void* root(void* ref) { if (!readable(ref, 0x68)) return nullptr; void* state = field<void*>(ref, 0x64); return readable(state, 0x18) ? field<void*>(state, 0x14) : nullptr; }
      inline Transform& local(void* node) { return field<Transform>(node, 0x34); }
      inline const char* name(void* node) { const char* n = node ? field<const char*>(node, 8) : nullptr; return n ? n : ""; }
      inline void* parent(void* node) { return node ? field<void*>(node, 0x18) : nullptr; }
      inline Transform world(void* node) { return field<Transform>(node, 0x68); }
      using TestFn = void* (__thiscall*)(void*);
      inline bool isNode(void* node) { void** vt = field<void**>(node, 0); return readable(vt, 16) && reinterpret_cast<TestFn>(vt[3])(node) != nullptr; }
      inline void* find(void* node, const char* wanted, int depth = 0) {
        if (!readable(node, 0xAC) || depth > 48) return nullptr; if (!std::strcmp(name(node), wanted)) return node;
        if (!isNode(node)) return nullptr;
        unsigned count = field<unsigned short>(node, 0xA6); void** children = field<void**>(node, 0xA0); if (count > 4096 || !readable(children, count * sizeof(void*))) return nullptr;
        for (unsigned i = 0; i < count; i++) if (void* found = find(children[i], wanted, depth + 1)) return found; return nullptr;
      }
      inline void retain(void* node) { if (node) InterlockedIncrement(&field<LONG>(node, 4)); }
      inline void release(void* node) { using DtorFn = void (__thiscall*)(void*); if (node && !InterlockedDecrement(&field<LONG>(node, 4))) reinterpret_cast<DtorFn>(field<void**>(node, 0)[1])(node); }
      inline void update(void* node) { using UpdateFn = void (__thiscall*)(void*, const void*, unsigned); static unsigned char data[12] { }; reinterpret_cast<UpdateFn>(field<void**>(node, 0)[0xA4 / 4])(node, data, 0); }
      inline void moveParent(void* node, void* target) {
        using DetachFn = void (__thiscall*)(void*, void*); using AttachFn = void (__thiscall*)(void*, void*, bool);
        retain(node); void* old = parent(node); if (old) reinterpret_cast<DetachFn>(field<void**>(old, 0)[0xE8 / 4])(old, node);
        reinterpret_cast<AttachFn>(field<void**>(target, 0)[0xDC / 4])(target, node, true); release(node);
      }
      inline bool setWorld(void* node, const Transform& wanted) {
        void* p = parent(node); if (!p) return false; Transform base = world(p); if (!std::isfinite(base.scale) || std::abs(base.scale) < .01f) return false;
        Transform l { }; l.p = inverseRotate(base, wanted.p - base.p) * (1 / base.scale); l.scale = wanted.scale / base.scale;
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) l.r[r][c] += base.r[k][r] * wanted.r[k][c];
        field<Transform>(node, 0x34) = l; update(node); return true;
      }
    }

    using scene::Vec;

    // ---- settings and the state FC keeps ---------------------------------------------------------------------------------------------
    bool  rideEnabled = true, bighornerEnabled = true, deathclawEnabled = true;
    float bighornerChallengeSeconds = creature_ride::bighornerDefaultSeconds, deathclawChallengeSeconds = creature_ride::deathclawDefaultSeconds;

    creature_ride::Challenge rideChallenge; bool rideOwnedRestraint = false;
    bool rideCandidateDeathclaw = false;
    bool rideRestorePending = false; unsigned rideHostileRef = 0; ULONGLONG rideHostileAt = 0, rideHostileUntil = 0;
    unsigned rideCandidateID = 0, rideCarrierID = 0; ULONGLONG rideScan = 0, rideHold = 0, rideStarted = 0, rideLast = 0, rideAnimAt = 0;
    Vec rideHome { }; unsigned char rideMoveFlag = 0; float rideHeading = 0; bool rideBuckPhase = false; float rideSpeed = 0; int rideGait = -1;
    bool riding = false, ridingDeathclaw = false, rideMountReady = false, exitWas = false;
    // 14/11: the buck's animation group (FC: AttackPower), the next one tried when it does not move the back (per Bighorner / Deathclaw)
    const char* const BuckGroups[3] = { "AttackPower", "AttackLeft", "AttackRight" };
    int       g_buckGroup[2] = { 0, 0 };
    ULONGLONG g_buckCheckAt  = 0;
    void* car = nullptr;
    bool grabbed[2] { }; Vec gripLocal[2] { };

    std::mutex     g_mutex;
    VrRideInput    g_in;
    ULONGLONG      g_inAt = 0;
    bool           g_loading = false;
    ULONGLONG      g_lastTick = 0;
    bool           g_hasSeat = false;
    VrGameCameraPose g_seat;
    std::string    g_message;
    float          g_pulse = 0.0f;
    std::string    g_refusedWhy;
    ULONGLONG      g_refusedAt = 0;
    uint32_t       g_logs = 0;
    bool           g_ownsGrips = false;
    bool           g_pinned[2] = { };
    VrVector3      g_pinAt[2]  = { };

    void log(const std::string& text) {
      if (g_logs++ < 600)
        Logger::info(str::format("VR: Ride: ", text));
    }

    void notice(const char* text, float pulse) {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_message = text;
      g_pulse = std::max(g_pulse, pulse);
      log(str::format("notice '", text, "'"));
    }

    // ---- FC's scripts (FC passes the creature as the calling reference; here it is the first argument) ---------------------------------
    void *rideLeaseStore {}, *rideLeaseRef {}, *rideLeaseFlags {}, *rideLeaseVersion {}, *rideLeaseErase {};
    void *rideSneak {}, *rideDetected {}, *rideCombat {}, *rideHostile {};
    void *rideRestrict {}, *rideUnrestrict {};
    void *rideScanActors {}, *rideKind {}, *rideDead {}, *rideAngle {};
    // 18/11 (user: both hands on a creature's back, nothing; the logs: no candidate ever): the diagnostic's nearest-actor walk and a model-name code (optional)
    void *rideNearestAny {}, *rideModelCode {};
    void *rideInsert[3] {}, *rideRemove[3] {}, *rideMount {}, *rideExit {}, *rideMove {}, *rideBuck {}, *rideWalk {}, *rideRun {}, *rideIdle {};
    void *rideBuckGroup[3] {}, *rideThrow {};
    bool  rideCompiled = false, rideScripts = false;
    const char* const rideNodes[3] = { "FCRideCarrier", "FCRideSeat", "FCRideEye" };

    void initRide() {
      if (rideCompiled || !vrNvseAvailable())
        return;

      rideCompiled = true;
      rideLeaseStore   = vrNvseCompile("ref animal\nfloat flags\nfloat unusedA\nfloat unusedB\nbegin function {animal,flags,unusedA,unusedB}\nplayer.AuxVarSetRef \"_FC_CreatureRide\" animal 0\nplayer.AuxVarSetFlt \"_FC_CreatureRide\" flags 1\nplayer.AuxVarSetFlt \"_FC_CreatureRide\" 1 2\nend");
      // 14/11 (the user's log: every script declaring `ref unused` "did not compile", the same text with `ref animal` did): the
      // name `unused` is refused in his game (as rW/rS/rO/rK were, 11/11); the argument is `animal` (proven) where FC had none
      rideLeaseRef     = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (player.AuxVarGetRef \"_FC_CreatureRide\" 0)\nend");
      rideLeaseFlags   = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (player.AuxVarGetFlt \"_FC_CreatureRide\" 1)\nend");
      rideLeaseVersion = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (player.AuxVarGetFlt \"_FC_CreatureRide\" 2)\nend");
      rideLeaseErase   = vrNvseCompile("ref animal\nbegin function {animal}\nplayer.AuxVarErase \"_FC_CreatureRide\"\nend");
      rideSneak      = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (player.IsSneaking)\nend");
      rideDetected   = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (animal.GetDetected player)\nend");
      rideCombat     = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (animal.IsInCombat)\nend");
      rideHostile    = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.StartCombat player\nend");
      rideRestrict   = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.SetRestrained 1\nend");
      rideUnrestrict = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.SetRestrained 0\nend");
      // FC walks GetActorsByProcessingLevel 0 in C++ (nearest within 150 units, living, its skeleton the Deathclaw's or the Bighorner's);
      // FNVVR's bridge returns no arrays: the same walk in the script
      // 18/11: the same walk to 300 units (was 150: a big creature's hand-on-back reach) and its skeleton matched by a case-insensitive piece of its name ("deathclaw", "bighorn": the DLC's and other
      // variants of the path too), not the exact path; the old script stays as the fallback if this one does not compile
      void* scanWide = vrNvseCompile(
        "ref animal\nfloat fcBig\nfloat fcDeath\nfloat unusedA\nfloat unusedB\narray_var fcActors\narray_var fcEntry\nref fcActor\nref fcBest\nfloat fcNearest\nfloat fcAway\nfloat fcPosD\nfloat fcPosB\nstring_var model\n"
        "begin function {animal,fcBig,fcDeath,unusedA,unusedB}\n"
        "let fcNearest := 300\n"
        "let fcActors := GetActorsByProcessingLevel 0\n"
        "foreach fcEntry <- fcActors\n"
        "let fcActor := *fcEntry\n"
        "if fcActor != player\n"
        "if fcActor.GetDead == 0\n"
        "let fcAway := fcActor.GetDistance player\n"
        "if fcAway <= fcNearest\n"
        "let model := GetSkeletonModel (fcActor.GetBaseObject)\n"
        "let fcPosD := sv_Find \"deathclaw\" model\n"
        "let fcPosB := sv_Find \"bighorn\" model\n"
        "if eval (fcDeath != 0 && fcPosD >= 0) || (fcBig != 0 && fcPosB >= 0)\n"
        "let fcBest := fcActor\nlet fcNearest := fcAway\n"
        "endif\nendif\nendif\nendif\n"
        "loop\n"
        "SetFunctionValue fcBest\nend");
      void* kindWide = vrNvseCompile(
        "ref animal\nfloat fcPosD\nfloat fcPosB\nstring_var model\nbegin function {animal}\n"
        "let model := GetSkeletonModel (animal.GetBaseObject)\n"
        "let fcPosD := sv_Find \"deathclaw\" model\n"
        "let fcPosB := sv_Find \"bighorn\" model\n"
        "if eval fcPosD >= 0\nSetFunctionValue 2\nelseif eval fcPosB >= 0\nSetFunctionValue 1\nelse\nSetFunctionValue 0\nendif\nend");
      rideNearestAny = vrNvseCompile(
        "ref animal\nfloat fcMin\nfloat unusedA\nfloat unusedB\nfloat unusedC\narray_var fcActors\narray_var fcEntry\nref fcActor\nref fcBest\nfloat fcNearest\nfloat fcAway\n"
        "begin function {animal,fcMin,unusedA,unusedB,unusedC}\n"
        "let fcNearest := 400\n"
        "let fcActors := GetActorsByProcessingLevel 0\n"
        "foreach fcEntry <- fcActors\n"
        "let fcActor := *fcEntry\n"
        "if fcActor != player\n"
        "let fcAway := fcActor.GetDistance player\n"
        "if fcAway > fcMin\n"
        "if fcAway <= fcNearest\n"
        "let fcBest := fcActor\nlet fcNearest := fcAway\n"
        "endif\nendif\nendif\n"
        "loop\n"
        "SetFunctionValue fcBest\nend");
      // bit 0 "deathclaw" in the skeleton model's name, bit 1 "bighorn", bit 2 "creatures", the name's length x 8
      rideModelCode = vrNvseCompile(
        "ref animal\nfloat fcCode\nfloat fcPos\nstring_var model\nbegin function {animal}\n"
        "let model := GetSkeletonModel (animal.GetBaseObject)\n"
        "let fcCode := (sv_Length model) * 8\n"
        "let fcPos := sv_Find \"deathclaw\" model\nif eval fcPos >= 0\nlet fcCode += 1\nendif\n"
        "let fcPos := sv_Find \"bighorn\" model\nif eval fcPos >= 0\nlet fcCode += 2\nendif\n"
        "let fcPos := sv_Find \"creatures\" model\nif eval fcPos >= 0\nlet fcCode += 4\nendif\n"
        "SetFunctionValue fcCode\nend");
      rideScanActors = vrNvseCompile(
        "ref animal\nfloat fcBig\nfloat fcDeath\nfloat unusedA\nfloat unusedB\narray_var fcActors\narray_var fcEntry\nref fcActor\nref fcBest\nfloat fcNearest\nfloat fcAway\nstring_var model\n"
        "begin function {animal,fcBig,fcDeath,unusedA,unusedB}\n"
        "let fcNearest := 150\n"
        "let fcActors := GetActorsByProcessingLevel 0\n"
        "foreach fcEntry <- fcActors\n"
        "let fcActor := *fcEntry\n"
        "if fcActor != player\n"
        "if fcActor.GetDead == 0\n"
        "let fcAway := fcActor.GetDistance player\n"
        "if fcAway <= fcNearest\n"
        "let model := GetSkeletonModel (fcActor.GetBaseObject)\n"
        "if eval (fcDeath != 0 && model == \"creatures\\DeathClaw\\skeleton.nif\") || (fcBig != 0 && model == \"creatures\\NVBigHorner\\skeleton.nif\")\n"
        "let fcBest := fcActor\nlet fcNearest := fcAway\n"
        "endif\nendif\nendif\nendif\n"
        "loop\n"
        "SetFunctionValue fcBest\nend");
      if (scanWide) rideScanActors = scanWide;
      log(scanWide ? "the scan for a creature to ride: to 300 units, its skeleton's name matched by 'deathclaw' / 'bighorn' (not the exact path)" : "the wide scan did not compile (sv_Find?): the old scan (150 units, exact skeleton paths)");
      rideKind = vrNvseCompile(
        "ref animal\nstring_var model\nbegin function {animal}\n"
        "let model := GetSkeletonModel (animal.GetBaseObject)\n"
        "if eval model == \"creatures\\DeathClaw\\skeleton.nif\"\nSetFunctionValue 2\n"
        "elseif eval model == \"creatures\\NVBigHorner\\skeleton.nif\"\nSetFunctionValue 1\nelse\nSetFunctionValue 0\nendif\nend");
      if (kindWide) rideKind = kindWide;
      rideDead  = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (animal.GetDead)\nend");
      rideAngle = vrNvseCompile("ref animal\nbegin function {animal}\nSetFunctionValue (animal.GetAngle Z)\nend");

      for (int i = 0; i < 3; i++) {
        rideInsert[i] = vrNvseCompile(str::format("ref animal\nbegin function {animal}\nSetFunctionValue (InsertNode animal 3 \"", rideNodes[i], "\")\nend").c_str());
        rideRemove[i] = vrNvseCompile(str::format("ref animal\nbegin function {animal}\nInsertNode animal 2 \"", rideNodes[i], "\"\nend").c_str());
      }

      rideMount = vrNvseCompile("ref animal\nbegin function {animal}\nplayer.SyncPos animal 0 0 \"FCRideSeat\"\nDisablePlayerControls 1 0 0 0 0 0 0\nend");
      rideExit  = vrNvseCompile("float x\nfloat y\nfloat z\nfloat bottom\nfloat range\nbegin function {x,y,z}\nplayer.SyncPos\nlet bottom := z - 300\nlet z += 200\nlet range := GetP2PRayCastRange x y z x y bottom 6\nif range > 0\nlet z := bottom + range + 3\nplayer.SetPosEx x y z\nendif\nend");
      rideMove  = vrNvseCompile("ref animal\nfloat vx\nfloat vy\nfloat heading\nbegin function {animal,vx,vy,heading}\nanimal.SetActorVelocity X vx\nanimal.SetActorVelocity Y vy\nanimal.SetAngle Z heading\nend");
      rideBuck  = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.PlayGroup AttackPower 1\nend");
      rideWalk  = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.PlayGroup Forward 1\nend");
      rideRun   = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.PlayGroup FastForward 1\nend");
      rideIdle  = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.PlayGroup Idle 1\nend");
      // 14/11 (FNVVR): the buck's other groups, and the throw (optional: the ride works without them)
      rideBuckGroup[0] = rideBuck;
      rideBuckGroup[1] = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.PlayGroup AttackLeft 1\nend");
      rideBuckGroup[2] = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.PlayGroup AttackRight 1\nend");
      rideThrow = vrNvseCompile("ref animal\nbegin function {animal}\nanimal.PushActorAway player 30\nend");

      rideScripts = rideLeaseStore && rideLeaseRef && rideLeaseFlags && rideLeaseVersion && rideLeaseErase && rideSneak && rideDetected && rideCombat
        && rideHostile && rideRestrict && rideUnrestrict && rideScanActors && rideKind && rideDead && rideAngle && rideInsert[0] && rideInsert[1]
        && rideInsert[2] && rideRemove[0] && rideRemove[1] && rideRemove[2] && rideMount && rideExit && rideMove && rideBuck && rideWalk && rideRun && rideIdle;
      log(rideScripts ? "Optional creature ride modes ready (Filthy Casual TTR's scripts compiled)"
                      : "Creature ride modes unavailable: a script did not compile (JIP LN NVSE missing?)");
    }

    void* playerForm() { return VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<void**>(VrGame::Player) : nullptr; }

    // vehicle_adapter::lookup: the current form of an id, a live reference only
    void* lookup(unsigned id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t);
      if (!id) return nullptr;
      void* form = reinterpret_cast<FormByIdFn>(VrGame::FormById)(id);
      if (!form || !VrGameMemory::readableNow(reinterpret_cast<uintptr_t>(form), 0x70) || scene::field<uint32_t>(form, VrGame::FormId) != id) return nullptr;
      uintptr_t vtable = scene::field<uintptr_t>(form, 0);
      return vtable >= 0x00400000 && vtable < 0x01400000 ? form : nullptr;
    }

    // Retail Actor::lifeState 108 (JIP LN GameObjects.h): a temporary ride restriction is restored only while it still owns state 5
    bool restrained(void* actor) { return actor && scene::field<unsigned>(actor, 0x108) == 5; }
    Vec position(void* ref) { return scene::field<Vec>(ref, 0x30); }

    double number(void* script, void* ref) { double v = -1; return script && vrNvseNumber(script, ref, v) ? v : -1; }
    void run(void* script, void* ref) { if (script) vrNvseRun(script, ref); }

    // 14/11 (user: "I didn't see it bucking"): FNVVR's seat rides the creature's back bone (its move off its own slow average), so a
    // buck or a gallop under you is felt; FC keeps the level root frame only. Level still (no pitch / roll of the eyes)
    Vec  backRest { };
    bool backKnown = false;
    float buckMove = 0.0f;
    // 14/11: the saddle (where along the hips-to-shoulders bones, units forward of it), the seated eyes over it (m), smoothed
    float g_seatAlong   = 0.3f;
    float g_seatForward = 0.0f;
    float g_eyeHeight   = 0.78f;
    Vec   g_saddleSmooth { };
    bool  g_seatLogged  = false;

    void updateRideNodes(float dt = 0.0f) {
      if (!riding || !car) return; void* root = scene::root(car); if (!root) return;
      void* spine = scene::find(root, "Bip01 Spine1"); void* front = scene::find(root, ridingDeathclaw ? "Bip01 Spine2" : "Bip01 Spine3"); void* carrier = scene::find(root, "FCRideCarrier");
      void* seat = scene::find(root, "FCRideSeat"); void* eye = scene::find(root, "FCRideEye"); if (!spine || !front || !carrier || !seat || !eye) return;
      // The creature's root is the authoritative movement frame. Do not make the HMD inherit spine animation (headbutts/idle breathing
      // are not tracking). Hands, seated body and UI use this same frame, with no camera-only filter.
      scene::Transform base = scene::world(root); scene::Transform t = base; float yaw = std::atan2(base.r[0][1], base.r[1][1]), co = std::cos(yaw), si = std::sin(yaw);
      t.r[0][0] = co; t.r[0][1] = si; t.r[0][2] = 0; t.r[1][0] = -si; t.r[1][1] = co; t.r[1][2] = 0; t.r[2][0] = t.r[2][1] = 0; t.r[2][2] = 1;
      // 14/11 (user's print on 257a0492d8a0: the eyes inside the Bighorner's neck, its horns filling the view; the log: base pose
      // 104-106 cm over the feet, the real eyes 88): FC's fixed carrier (root + 79.5 up, its seat 22 under, its eye 48 over) relied on
      // MODWVR's per-creature seat height. FNVVR: the saddle found on the creature's back from its bones, the carrier there, the seat
      // (the player's feet, SyncPos) on it and the eye target vrRideEyeHeight over it; the renderer brings the real eyes onto it
      float sc = std::abs(base.scale) > .01f ? base.scale : 1.0f;
      Vec saddleLocal;
      {
        // The back between the hips' and the shoulders' spine bones (ride.seatBack along it), on its top: FC's own back shell for
        // the hands (Bighorner: root + (0, 4, 68), 24 high; Deathclaw: the spine bones, 30 high) and the bones' line, the higher
        auto local = [&] (void* node) { return scene::inverseRotate(base, scene::world(node).p - base.p) * (1.0f / sc); };
        Vec a = local(spine), b = local(front);
        Vec along = a + (b - a) * std::clamp(g_seatAlong, 0.0f, 1.0f);
        float shellTop = ridingDeathclaw ? along.z + 30.f : std::max(68.f + 24.f, along.z + 24.f);
        Vec saddle { along.x, along.y + g_seatForward, shellTop };

        if (!backKnown) { backRest = saddle; saddleLocal = saddle; backKnown = true; g_saddleSmooth = saddle; g_seatLogged = false; }

        // Smoothed (0.12 s): the back's bob and a buck move the seat, not every bone's jitter; its move off a slow average for the buck check
        g_saddleSmooth = g_saddleSmooth + (saddle - g_saddleSmooth) * std::min(dt / 0.12f, 1.0f);
        Vec dev = saddle - backRest;
        buckMove = std::max(buckMove, scene::distance(dev, { }));
        backRest = backRest + (saddle - backRest) * std::min(dt / 1.5f, 1.0f);
        saddleLocal = g_saddleSmooth;

        if (!g_seatLogged) {
          g_seatLogged = true;
          log(str::format("seat: the saddle at ", saddleLocal.x, " ", saddleLocal.y, " ", saddleLocal.z, " units from the root (spine bones at ", a.x, " ", a.y, " ", a.z,
            " and ", b.x, " ", b.y, " ", b.z, "; ", ridingDeathclaw ? "Deathclaw" : "Bighorner", "), the eyes ", g_eyeHeight, " m over it (d3d9.vrRideEyeHeight; d3d9.vrRideSeatForward ",
            g_seatForward / VrGameUnitsPerMetre * 100.0f, " cm)"));
        }
      }

      t.p = base.p + scene::rotate(base, saddleLocal) * sc;

      scene::setWorld(carrier, t);
      scene::Transform s { }; s.r[0][0] = s.r[1][1] = s.r[2][2] = 1; s.scale = 1; s.p = { 0, 0, 0 }; scene::local(seat) = s; scene::update(seat);
      s.p = { 0, 0, g_eyeHeight * VrGameUnitsPerMetre / sc }; scene::local(eye) = s; scene::update(eye);

      // FNVVR: the eyes' base for the renderer (MODWVR's seat publication): FCRideEye on the carrier's level frame
      scene::Transform e = scene::world(eye);
      g_seat.position = { e.p.x, e.p.y, e.p.z };
      g_seat.forward  = { t.r[0][1], t.r[1][1], t.r[2][1] };
      g_seat.right    = { t.r[0][0], t.r[1][0], t.r[2][0] };
      g_seat.up       = { 0.0f, 0.0f, 1.0f };
      g_hasSeat = true;
    }

    void stopRide(bool restore) {
      if (!riding) return;
      void* player = playerForm();
      void* animal = lookup(rideCarrierID); rideCarrierID = 0; bool hostile = ridingDeathclaw; riding = false; ridingDeathclaw = false; rideHold = rideStarted = 0;
      g_hasSeat = false; grabbed[0] = grabbed[1] = false;
      { std::lock_guard<std::mutex> g(g_mutex); g_pinned[0] = g_pinned[1] = false; }
      if (restore && player && !animal) {
        vrNvseRunNumbers(rideExit, rideHome.x, rideHome.y, rideHome.z); auto& flags = scene::field<unsigned char>(player, 0x680); flags = (flags & ~1u) | rideMoveFlag; run(rideLeaseErase, player);
      }
      if (restore && player && animal) {
        if (rideOwnedRestraint && restrained(animal)) run(rideUnrestrict, animal);
        void* root = scene::root(animal); scene::Transform t = root ? scene::world(root) : scene::Transform { }; Vec p = root ? t.p + scene::rotate(t, { 115, 0, 0 }) : rideHome;
        vrNvseRunRefNumbers(rideMove, animal, 0, 0, rideHeading);
        vrNvseRunNumbers(rideExit, p.x, p.y, p.z);
        auto& flags = scene::field<unsigned char>(player, 0x680); flags = (flags & ~1u) | rideMoveFlag;
        for (int i = 0; i < 3; i++) run(rideRemove[i], animal);
        double dead = number(rideDead, animal); if (hostile && dead == 0) { rideHostileRef = scene::field<uint32_t>(animal, VrGame::FormId); rideHostileAt = GetTickCount64() + 100; rideHostileUntil = rideHostileAt + 3000; }
        run(rideLeaseErase, player);
      }
      rideChallenge.reset(ridingDeathclaw ? deathclawChallengeSeconds : bighornerChallengeSeconds); rideOwnedRestraint = false; rideCandidateID = 0; rideScan = GetTickCount64() + 700;
      car = nullptr;
      log(hostile ? "Deathclaw dismounted - native combat resumed" : "Bighorner dismounted");
    }

    void clear() { if (riding) stopRide(true); }

    void restoreRideLease() {
      void* player = playerForm();
      if (!rideRestorePending || !player) return; rideRestorePending = false;
      if (number(rideLeaseVersion, player) != 1) return;
      void* animal = nullptr; vrNvseForm(rideLeaseRef, player, animal); unsigned flags = unsigned(std::max(0.0, number(rideLeaseFlags, player)));
      if (animal && (flags & 2) && restrained(animal)) run(rideUnrestrict, animal);
      Vec p = position(player);
      if (animal && scene::root(animal)) { scene::Transform t = scene::world(scene::root(animal)); p = t.p + scene::rotate(t, { 115, 0, 0 }); }
      vrNvseRunNumbers(rideExit, p.x, p.y, p.z);
      auto& move = scene::field<unsigned char>(player, 0x680); move = (move & ~1u) | (flags & 1u);
      if (animal && (flags & 4)) { rideHostileRef = scene::field<uint32_t>(animal, VrGame::FormId); rideHostileAt = GetTickCount64() + 100; rideHostileUntil = rideHostileAt + 3000; }
      run(rideLeaseErase, player); log("Saved ride temporary AI/movement lease restored; challenge reset");
    }

    void tickRideHostility() {
      if (!rideHostileRef || !playerForm()) return; ULONGLONG now = GetTickCount64(); if (now < rideHostileAt) return;
      if (now > rideHostileUntil) { rideHostileRef = 0; return; } rideHostileAt = now + 250;
      void* animal = lookup(rideHostileRef);
      if (!animal || !scene::root(animal)) { rideHostileRef = 0; return; }
      if (number(rideDead, animal) != 0) { rideHostileRef = 0; return; }
      if (number(rideCombat, animal) > 0) { rideHostileRef = 0; log("Dismounted Deathclaw native combat confirmed (hostile)"); return; }
      run(rideHostile, animal);
    }

    scene::Transform rideContactFrame(void* root) {
      scene::Transform c = scene::world(scene::find(root, "FCRideCarrier"));
      if (ridingDeathclaw) { void* bone = scene::find(root, "Bip01 Spine2"); if (bone) c.p = scene::world(bone).p; }
      return c;
    }

    bool rideSurface(void* root, Vec worldPoint, float tolerance = 8, bool deathclaw = false) {
      if (!root) return false; scene::Transform t = scene::world(root); if (t.scale < .1f) return false;
      auto shellDistance = [] (Vec p, Vec radii) {
        float n = std::sqrt(p.x * p.x / (radii.x * radii.x) + p.y * p.y / (radii.y * radii.y) + p.z * p.z / (radii.z * radii.z));
        return n > .1f ? scene::distance(p, p * (1 / n)) : 10000.f;
      };
      if (deathclaw) {
        for (const char* name : { "Bip01 Spine1", "Bip01 Spine2" }) { void* bone = scene::find(root, name); if (!bone) continue;
          Vec p = scene::inverseRotate(t, worldPoint - scene::world(bone).p) * (1 / t.scale);
          if (shellDistance(p, { 40, 36, 30 }) <= tolerance) return true;
        } return false;
      }
      Vec p = scene::inverseRotate(t, worldPoint - t.p) * (1 / t.scale) - Vec { 0, 4, 68 };
      return shellDistance(p, { 26, 42, 24 }) <= tolerance;
    }

    // FC rideContacts: a hand holds the creature while its grip is closed on the body (8 units), and stays within 18 of where it took hold
    void rideContacts(const VrRideInput& h, bool fresh) {
      void* root = scene::root(car); void* carrier = root ? scene::find(root, "FCRideCarrier") : nullptr;
      if (!carrier) { grabbed[0] = grabbed[1] = false; std::lock_guard<std::mutex> g(g_mutex); g_pinned[0] = g_pinned[1] = false; return; }
      scene::Transform c = rideContactFrame(root);
      for (int i = 0; i < 2; i++) {
        Vec raw { h.hand[i].x, h.hand[i].y, h.hand[i].z };
        bool valid = fresh && h.tracked[i];
        Vec p = scene::inverseRotate(c, raw - c.p) * (1 / c.scale);
        bool closeEnough = valid && rideSurface(root, raw, 8, ridingDeathclaw);
        bool wasHeld = grabbed[i];
        if (!valid || !h.grip[i] || h.busy[i]) grabbed[i] = false;
        else if (!grabbed[i] && closeEnough) { grabbed[i] = true; gripLocal[i] = p; }
        Vec target = c.p + scene::rotate(c, gripLocal[i]) * c.scale;
        if (grabbed[i] && scene::distance(raw, target) > 18) grabbed[i] = false;
        // 14/11 (user: "the hands sometimes come out of place"; FC: vehicle_grip::targets, the drawn hand pinned where it holds):
        // the renderer draws a holding hand at this point on the creature
        {
          std::lock_guard<std::mutex> g(g_mutex);
          g_pinned[i] = grabbed[i];
          g_pinAt[i]  = { target.x, target.y, target.z };
        }
        if (wasHeld != grabbed[i]) log(str::format(i ? "right" : "left", grabbed[i] ? " hand holds the creature" : str::format(" hand let go of the creature (grip ", h.grip[i] ? 1 : 0, ", ", scene::distance(raw, target), " units from where it held)")));
      }
    }

    void refused(const std::string& why) {
      ULONGLONG now = GetTickCount64();
      if (why != g_refusedWhy || now - g_refusedAt > 5000) { g_refusedWhy = why; g_refusedAt = now; if (!why.empty()) log("mount not possible: " + why); }
    }

    void tickRide() {
      rideMountReady = false;
      ULONGLONG now = GetTickCount64();
      void* player = playerForm();
      void* rideCandidate = lookup(rideCandidateID);
      VrRideInput h; ULONGLONG inputAt;
      { std::lock_guard<std::mutex> g(g_mutex); h = g_in; inputAt = g_inAt; }
      bool live = h.live && now - inputAt < 200 && h.tracked[0] && h.tracked[1];
      float dt = g_lastTick ? std::clamp(float(now - g_lastTick) * .001f, 0.f, .1f) : 0; g_lastTick = now;

      if (riding) {
        if (!car || lookup(rideCarrierID) != car) { clear(); return; }
        if (number(rideDead, player) > 0) { clear(); return; }
        double dead = number(rideDead, car);
        if (!scene::root(car) || scene::distance(position(car), position(player)) > 600 || dead != 0) { log("Bighorner attachment invalid/dead/distant"); clear(); return; }
        if (live && h.b && !exitWas) { log("B: getting off"); clear(); return; } exitWas = h.b;
        if (!live) return;
        rideContacts(h, live);
        unsigned cue = rideChallenge.cue; bool wasBucking = rideChallenge.bucking; float unheldWas = rideChallenge.unheld;
        rideChallenge.update(dt, live, grabbed[0] || grabbed[1]);
        if (cue != rideChallenge.cue) notice(rideChallenge.controlled ? "YOUR RIDE - STICKS TO STEER" : "HOLD ON", rideChallenge.controlled ? 0.6f : 0.8f);
        if (rideChallenge.bucking && !wasBucking) {
          log(str::format("buck at ", rideChallenge.elapsed, " s (hands holding: left ", grabbed[0] ? 1 : 0, ", right ", grabbed[1] ? 1 : 0, ")"));
          buckMove = 0.0f; g_buckCheckAt = now + 700; notice("HOLD ON", 1.0f);
        }
        // 14/11 (user: "I didn't see it bucking"): did the buck's animation move its back? If not, the next group is tried for that creature
        if (g_buckCheckAt && now >= g_buckCheckAt) {
          g_buckCheckAt = 0; int& group = g_buckGroup[ridingDeathclaw ? 1 : 0];
          if (buckMove >= 4.0f) log(str::format("buck: its back moved ", buckMove, " units ('", BuckGroups[group], "' plays)"));
          else { log(str::format("buck: its back did not move (", buckMove, " units): '", BuckGroups[group], "' not on this creature? next time '", BuckGroups[(group + 1) % 3], "'")); group = (group + 1) % 3; run(rideBuckGroup[group], car); }
        }
        if (rideChallenge.unheld > 0 && unheldWas == 0) log("hold lost during the buck (thrown after 0.65 s)");
        if (rideChallenge.thrown) {
          void* animal = car;
          notice("BUCKED OFF", 1.0f); log("thrown off (no hand on the body for over 0.65 s during a buck)"); clear();
          // 14/11 (user: "nor me falling off"): FC only sets you down beside it; FNVVR: it throws you (the game's knock-away, a ragdoll fall)
          if (animal && rideThrow) { bool pushed = vrNvseRun(rideThrow, animal); log(pushed ? "thrown: the creature knocks the player away (PushActorAway 30)" : "thrown: the knock-away script did not run"); }
          return;
        }
        float elapsed = rideChallenge.elapsed; bool buck = rideChallenge.bucking;
        float heading = rideHeading + 20.f * std::sin(elapsed * .3f), speed = buck ? 2.f : 7.f;
        if (rideChallenge.controlled) {
          float y = h.stickY; float demand = std::abs(y) > .15f ? std::copysign((std::min(std::abs(y), 1.f) - .15f) / .85f, y) : 0;
          float target = demand * (demand < 0 ? 5.f : 18.f); rideSpeed += std::clamp(target - rideSpeed, -22.f * dt, 12.f * dt); speed = rideSpeed;
          float turn = std::abs(h.stickX) > .15f ? h.stickX : 0; rideHeading += turn * 60.f * dt; heading = rideHeading;
          static ULONGLONG steerLog = 0; if ((demand != 0 || turn != 0) && now - steerLog > 2000) { steerLog = now; log(str::format("steer: speed ", rideSpeed, ", heading ", rideHeading)); }
        } else rideSpeed = speed;
        float radians = heading * .01745329252f;
        if (now != rideLast) { vrNvseRunRefNumbers(rideMove, car, std::sin(radians) * speed, std::cos(radians) * speed, heading); rideLast = now; }
        int gait = buck ? 3 : std::abs(speed) < .2f ? 0 : speed > 7.f ? 2 : 1;
        if (gait != rideGait || now - rideAnimAt > 6000) {
          void* anim = gait == 3 ? rideBuckGroup[g_buckGroup[ridingDeathclaw ? 1 : 0]] : gait == 2 ? rideRun : gait == 1 ? rideWalk : rideIdle;
          bool ran = anim && vrNvseRun(anim, car);
          if (gait != rideGait) log(str::format("animation '", gait == 3 ? BuckGroups[g_buckGroup[ridingDeathclaw ? 1 : 0]] : gait == 2 ? "FastForward" : gait == 1 ? "Forward" : "Idle", "' ", ran ? "played" : "NOT run", " (speed ", speed, ")"));
          rideAnimAt = now; rideGait = gait;
        } rideBuckPhase = buck;
        updateRideNodes(dt);
        return;
      }

      g_hasSeat = false;

      // 18/11 (user: both hands on a creature's back, nothing; the logs had no "mount not possible" at all: no candidate): with both grips pressed, every 3 s, the gate's state and the nearest
      // 3 actors within 4 m (the form, the distance in units, the dead flag, the skeleton model's name as a code) with why each is not a candidate
      {
        static ULONGLONG diagAt = 0;

        if (h.grip[0] && h.grip[1] && now - diagAt > 3000) {
          diagAt = now;
          log(str::format("both grips pressed: in game ", h.live ? 1 : 0, ", hands tracked ", h.tracked[0] ? 1 : 0, "/", h.tracked[1] ? 1 : 0, ", weapon out ", h.weaponOut ? 1 : 0, ", a hand busy ", h.busy[0] ? 1 : 0, "/",
            h.busy[1] ? 1 : 0, ", candidate ", std::hex, rideCandidateID, std::dec, ", Bighorner ", bighornerEnabled ? 1 : 0, " Deathclaw ", deathclawEnabled ? 1 : 0, ", NPC touch holds ", h.npcHold[0] ? 1 : 0, "/", h.npcHold[1] ? 1 : 0, ", equipped type ", h.weaponType, " form ", std::hex, h.weaponForm, std::dec, ", the ride's scripts ", rideScripts ? 1 : 0,
            ", the walk's script ", rideNearestAny ? 1 : 0));

          if (player && rideNearestAny && rideModelCode) {
            float minDistance = 0.0f;

            for (int k = 0; k < 3; k++) {
              void* actor = nullptr;

              if (!vrNvseFormRefNumbers(rideNearestAny, player, minDistance, 0, 0, 0, actor) || !actor || !scene::readable(actor, 0x70))
                break;

              float away = scene::distance(position(actor), position(player));
              double code = number(rideModelCode, actor);
              double dead = number(rideDead, actor);
              int bits = int(code) & 7;
              std::string why = (bits & 3) == 0 ? "its skeleton's name has neither 'deathclaw' nor 'bighorn' (name length " + std::to_string(int(code) / 8) + ")"
                : dead > 0 ? "dead" : away > 300.0f ? "farther than 300 units"
                : ((bits & 1) && !deathclawEnabled) || ((bits & 2) && !bighornerEnabled) ? "that creature's ride is off"
                : h.weaponOut ? "a weapon is out" : "a candidate (the hands' place on its back decides)";
              log(str::format("  nearest actor ", k + 1, ": form ", std::hex, scene::field<uint32_t>(actor, VrGame::FormId), std::dec, ", ", away, " units, ", dead > 0 ? "dead" : "alive", ", model code ", int(code), " (",
                (bits & 1) ? "deathclaw " : "", (bits & 2) ? "bighorn " : "", (bits & 4) ? "creatures\\" : "", "): ", why));
              minDistance = away + 0.01f;
            }
          }
        }
      }

      if (!player || !live || h.weaponOut) { rideHold = 0; if (rideCandidate) refused(h.weaponOut ? "a weapon is out" : "not live"); return; }

      if (now >= rideScan) {
        rideScan = now + 250; rideCandidate = nullptr; rideCandidateID = 0;
        void* found = nullptr;
        if (vrNvseFormRefNumbers(rideScanActors, player, bighornerEnabled ? 1.f : 0.f, deathclawEnabled ? 1.f : 0.f, 0, 0, found) && found && scene::readable(found, 0x70)) {
          double kind = number(rideKind, found);
          if (kind == 1 || kind == 2) { rideCandidate = found; rideCandidateID = scene::field<uint32_t>(found, VrGame::FormId); rideCandidateDeathclaw = kind == 2; }
        }
      }

      if (!rideCandidate || !scene::root(rideCandidate)) { rideHold = 0; return; }
      void* root = scene::root(rideCandidate);
      void* spine = scene::find(root, "Bip01 Spine1"); void* front = scene::find(root, rideCandidateDeathclaw ? "Bip01 Spine2" : "Bip01 Spine3"); if (!spine || !front) return;
      bool closeEnough = true; std::string why;
      // 18/11 (user: the left hand "took" the Bighorner by NPC touch on the first grip, and the second grip found it busy): with both grips down on a candidate the ride wins, the hold let go
      if (h.grip[0] && h.grip[1] && (h.npcHold[0] || h.npcHold[1]) && vrNpcTouchHoldsActor(reinterpret_cast<uintptr_t>(rideCandidate)))
        vrNpcTouchReleaseCreature(reinterpret_cast<uintptr_t>(rideCandidate));

      for (int i = 0; i < 2; i++) {
        Vec p { h.hand[i].x, h.hand[i].y, h.hand[i].z };
        bool npcBusy = h.npcHold[i] && !vrNpcTouchHoldsActor(reinterpret_cast<uintptr_t>(rideCandidate));
        bool on = !h.busy[i] && !npcBusy && rideSurface(root, p, 30, rideCandidateDeathclaw);
        if (!on && why.empty()) why = str::format(i ? "the right" : "the left", h.busy[i] ? " hand holds something" : " hand is not on its back");
        closeEnough = closeEnough && on;
      }
      if (rideCandidateDeathclaw) {
        double sneak = number(rideSneak, player), detected = number(rideDetected, rideCandidate), combat = number(rideCombat, rideCandidate);
        scene::Transform t = scene::world(root); Vec local = scene::inverseRotate(t, position(player) - t.p);
        float horizontal = std::sqrt(local.x * local.x + local.y * local.y);
        bool behind = horizontal > 1 && local.y / horizontal < -.45f;
        bool eligible = sneak > 0 && detected == 0 && combat == 0 && behind;
        if (!eligible && why.empty()) why = sneak <= 0 ? "Deathclaw: not sneaking" : detected != 0 ? "Deathclaw: it detects you" : combat != 0 ? "Deathclaw: it is in combat" : "Deathclaw: not behind it";
        closeEnough = closeEnough && eligible;
      }
      rideMountReady = closeEnough;
      bool gripped = closeEnough && h.grip[0] && h.grip[1];
      refused(why);
      if (!gripped) { rideHold = 0; }
      else if (!rideHold) { rideHold = now; log(str::format(rideCandidateDeathclaw ? "Deathclaw" : "Bighorner", " ", std::hex, rideCandidateID, std::dec, ": both grips on its back, mounting")); }
      else if (now - rideHold > 100) {
        void* target = rideCandidate; bool dc = rideCandidateDeathclaw;
        clear(); car = target; rideCarrierID = scene::field<uint32_t>(target, VrGame::FormId); ridingDeathclaw = dc;
        for (int i = 0; i < 3; i++) number(rideInsert[i], car);
        void* carrier = scene::find(root, "FCRideCarrier"); void* seat = scene::find(root, "FCRideSeat"); void* eye = scene::find(root, "FCRideEye");
        if (!carrier || !seat || !eye) { log("Ride refused: its nodes were not inserted (InsertNode)"); car = nullptr; return; }
        scene::moveParent(seat, carrier); scene::moveParent(eye, carrier);
        rideHome = position(player); rideMoveFlag = scene::field<unsigned char>(player, 0x680) & 1u;
        double angle = number(rideAngle, car); rideHeading = float(angle); riding = true;
        rideChallenge.reset(ridingDeathclaw ? deathclawChallengeSeconds : bighornerChallengeSeconds); rideOwnedRestraint = !restrained(car);
        unsigned leaseFlags = rideMoveFlag | (rideOwnedRestraint ? 2u : 0u) | (ridingDeathclaw ? 4u : 0u);
        vrNvseRunRefNumbers(rideLeaseStore, car, float(leaseFlags), 0, 0);
        void* lease = nullptr; vrNvseForm(rideLeaseRef, player, lease);
        if (lease != car) { log("Ride refused: temporary state lease unavailable"); clear(); return; }
        run(rideRestrict, car);
        updateRideNodes(); run(rideMount, car); rideStarted = now; rideLast = rideAnimAt = 0; rideBuckPhase = true; rideSpeed = 0; rideGait = -1; exitWas = h.b;
        backKnown = false; buckMove = 0.0f; g_buckCheckAt = 0;
        // 14/11 (challenge 0: steer at once): FC's cue never comes, so its message is said at the mount
        notice(rideChallenge.controlled ? "YOUR RIDE - STICKS TO STEER" : "HOLD ON", 0.8f);
        log(ridingDeathclaw ? str::format("Deathclaw mounted from hidden rear approach (", deathclawChallengeSeconds, " s to hold on)")
                            : str::format("Bighorner mounted with both grips (", bighornerChallengeSeconds, " s to hold on)"));
      }
    }

  }

  void vrCreatureRideSeatConfigure(float eyeHeight, float forwardCm) {
    g_eyeHeight   = std::isfinite(eyeHeight) ? std::clamp(eyeHeight, 0.4f, 1.2f) : 0.78f;
    g_seatForward = std::isfinite(forwardCm) ? std::clamp(forwardCm, -60.0f, 60.0f) * VrGameUnitsPerMetre / 100.0f : 0.0f;
    Logger::info(str::format("VR: Ride: the seat on the creature's back found from its spine bones; the seated eyes ", g_eyeHeight,
      " m over it (d3d9.vrRideEyeHeight), ", forwardCm, " cm forward (d3d9.vrRideSeatForward); the real eyes brought onto it over 2 s"));
  }


  void vrCreatureRideConfigure(bool enabled, float bighornerSeconds, float deathclawSeconds) {
    rideEnabled = enabled;
    bighornerChallengeSeconds = std::isfinite(bighornerSeconds) && bighornerSeconds >= 0 ? bighornerSeconds : creature_ride::bighornerDefaultSeconds;
    deathclawChallengeSeconds = std::isfinite(deathclawSeconds) && deathclawSeconds >= 0 ? deathclawSeconds : creature_ride::deathclawDefaultSeconds;
    Logger::info(str::format("VR: Ride: Filthy Casual TTR's creature rides (nikamigaming-create, MIT) ", enabled ? "on" : "off (d3d9.vrRideCreatures = False)",
      "; challenge ", bighornerChallengeSeconds, " s Bighorner, ", deathclawChallengeSeconds, " s Deathclaw (0 = steer at once)"));
  }


  void vrCreatureRideInput(const VrRideInput& in) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_in   = in;
    g_inAt = GetTickCount64();
  }


  void vrCreatureRideOnMainLoop() {
    if (!rideEnabled)
      return;

    // FC: PostLoadGame / NewGame restores a saved ride's lease; PreLoadGame / ExitGame lets the ride go without restoring
    bool loading = VrGameMemory::readable(VrGame::LoadingMenu, 4) && *reinterpret_cast<void* const*>(VrGame::LoadingMenu) != nullptr;

    if (loading != g_loading) {
      g_loading = loading;

      if (loading) {
        rideHostileRef = 0;
        if (riding) stopRide(false);
        car = nullptr;
      } else {
        rideRestorePending = true;
      }
    }

    if (loading || !playerForm())
      return;

    initRide();

    if (!rideScripts)
      return;

    restoreRideLease();
    tickRideHostility();
    tickRide();

    std::lock_guard<std::mutex> lock(g_mutex);
    g_ownsGrips = riding || rideMountReady;
  }


  bool vrCreatureRideClaims(uint32_t formId) {
    return rideEnabled && formId && formId == rideCandidateID;
  }


  bool vrCreatureRideOwnsGrips() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return rideEnabled && g_ownsGrips;
  }


  bool vrCreatureRiding() {
    return rideEnabled && riding;
  }


  bool vrCreatureRideSeat(VrGameCameraPose& eye) {
    if (!rideEnabled || !riding || !g_hasSeat)
      return false;

    eye = g_seat;
    return true;
  }


  bool vrCreatureRideHandPin(uint32_t hand, VrVector3& at) {
    std::lock_guard<std::mutex> lock(g_mutex);

    if (!rideEnabled || !riding || hand > 1 || !g_pinned[hand])
      return false;

    at = g_pinAt[hand];
    return true;
  }


  bool vrCreatureRideTakeMessage(std::string& text, float& pulse) {
    std::lock_guard<std::mutex> lock(g_mutex);

    if (g_message.empty() && g_pulse <= 0.0f)
      return false;

    text = g_message;
    pulse = g_pulse;
    g_message.clear();
    g_pulse = 0.0f;
    return true;
  }

}
