// 05/12: the turrets, guns, tracks, HUD and sounds of our own cars' tracked rows (see vr_own_tank.h). Written from scratch; no code of any
// game is used: the behaviour (the turret chasing the aim within its limits, the reloads, the rates, the lock) is our own, its numbers
// d3d9 keys and the models' own nodes; the sprites and sounds are files of the user's personal mod, found by name.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_stats.h"   // 06/12 round 12 (perf-0512)
#include "vr_own_tank.h"
#include "vr_crash_log.h"   // 06/12 crash 0x9D80E5 diag
#include "vr_audio_device.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_options_menu.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  namespace {

    constexpr float U   = VrGameUnitsPerMetre;
    constexpr float D2R = 0.0174532925f;
    constexpr int   TrackFrames = 8;
    constexpr uint32_t FormMissileLauncher = 0x004340u, FormMinigun = 0x00433Fu, FormGrenadeLauncher = 0x07EA25u;

    bool  g_on = true;
    int   g_aim = 2;                 // 0 head, 1 right hand, 2 the right stick (the view's base) + the head, 3 the right stick only (05/12 E)
    float g_traverse = 40.0f;        // deg/s, the turret (the AA's x2)
    float g_elevate = 20.0f;         // deg/s, the gun (the AA's x2.5)
    bool  g_diag = true;
    // 05/12 B
    int   g_stickMode = 0, g_seatButton = 0, g_hudSize = 100, g_hudDrop = 0;   // 06/12: 100 % / 0 = Forefront's HUD exactly
    bool  g_third = false, g_crewDies = true, g_hud = true, g_sounds = true, g_homing = true;
    int   g_seatHeight = 0;   // 05/12 C
    // 05/12 E (user: "os tiros de canhao tambem tem que aumentar a area de explosao para pegar o npc"): our own area damage where a shell /
    // missile of ours ends (vr_own_car's vrOwnCarBlast), on top of the game's explosion (d3d9.vrOwnTankShellBlast* / MissileBlast*)
    float g_shellBlastRadius = 15.0f, g_shellBlastDamage = 600.0f, g_missileBlastRadius = 10.0f, g_missileBlastDamage = 300.0f;   // 06/12: bigger
    constexpr float ShellDirectHit = 600.0f, MissileDirectHit = 300.0f, ShellBlastForce = 250.0f, MissileBlastForce = 160.0f;   // 06/12: harder
    bool  g_blastFormSaid[2] = { false, false };   // the shell's, the missile's
    float g_gameBlastDamage[2] = { 0.0f, 0.0f }, g_gameBlastRadius[2] = { 0.0f, 0.0f };   // 06/12: the round's own explosion (read at its first shot)
    void* g_blastFx = nullptr;
    void* g_blastMarkScript = nullptr;
    void* g_blastFxOff = nullptr;
    bool  g_blastFxTried = false;
    uint32_t g_blastFxCount = 0;
    int   g_stickSpeed = 60;
    // 06/12 (user: "ao virar com o analogico right o tanque tem que virar junto tambem, nao so a escotilha"): what the right stick's X does
    // (setting 12, 'Tanques: analogico direito'): 0 turns the TANK (its hull, at its turn rate: vr_own_car's tankDrive), 1 turns only the
    // view and the turret (the 05/12 E behaviour), 2 nothing. Y raises / lowers the aim in 0 and 1
    int   g_rightStick = 0;
    // 06/12 (user: "da para melhorar mais"): the blast's menu rows (settings 13 / 14: the shell's radius m and damage; the missile's scaled)
    int   g_blastRadiusRow = 15, g_blastDamageRow = 600;  // 05/12 E: deg/s, the right stick's turn of the view / the turret (d3d9.vrOwnTankStickSpeed, setting 11)
    // 05/12 D (user: "os tiros nao estao certos ainda, nao vai onde to mirando"; the 052017 log: each round born at the player, "moved to
    // the muzzle" 3 m away and turned to the barrel's own way: parallel to it, the AA's two barrels 2.3 m apart, never meeting the gaze):
    // the aim POINT is what the gaze's ray meets (else 600 m out along it); the turret and the gun are laid from their pivot onto that point
    // (the cannon with the elevation for its shell's fall); each round leaves its muzzle toward that point (when the barrel is within 4
    // degrees of it), with no spread
    bool  g_hideBody = true;
    int   g_fireAligned = 0;
    float g_shellDrop = 1.5f;   // 06/12 (PROVEN 060134: the shell's form gravity 1.5; two 8 s flights fell 1.48508 / 1.48517 g; the 0.28-0.35 s measures of 052225 were the impact point's noise): 1.5 g
    constexpr float AimRange = 900.0f, AimDefault = 600.0f, ConvergeMost = 4.0f, AlignedMost = 1.5f;
    // 05/12 D (user: "o meu corpo nao deve aparecer na primeira pessoa igual no forefront, o corpo fica aparecendo na terceira pessoa
    // tambem"; the 052017 MARKs #3-#8 in the tank: "body: POSED ... first person drawn, third person drawn"): when a seated tank frame was
    // last seen (vrOwnTankUpdate), the first-person root we culled
    std::atomic<double> g_seatSeenAt { -100.0 };
    // 05/12 E (the 21:22 session: 52 'anti-air tank HIT by' / 51 'decal asked ... the surface was our box' while its twin guns fired): every
    // round of ours remembered (the last 64), so a hit of our own box by one of them is never damage; and the game's casings (TESObjectWEAP::
    // ExpelShellCasing 0x00524DB0, its two callers) not thrown from the player's hidden weapon (inside the tank and its box) while seated
    struct OwnRound { std::atomic<uintptr_t> made { 0 }; std::atomic<uint32_t> kind { 0 }; };   // kind: 0 gun, 1 shell, 2 missile
    OwnRound   g_ownRounds[64];
    std::atomic<uint32_t> g_ownNext { 0 }, g_selfHits { 0 }, g_casingsKept { 0 };
    using ExpelCasingFn = void (__fastcall*)(void* weapon, void* unused, void* source);
    constexpr uintptr_t ExpelShellCasing = 0x00524DB0, ExpelSiteWeapon = 0x00524A93, ExpelSiteActor = 0x008BB4C5;
    bool g_casingHooked = false;
    uintptr_t g_fpCulled = 0;
    bool      g_hiddenSaid = false;
    // 06/12: every turn of the view's base by the right stick, summed (radians): the view's smoothing applies it as it is (no lag, no glide)
    double    g_viewTurnSum = 0.0;
    constexpr float ShellSpeed = 245.0f;      // m/s: the 40 mm grenade's 1.5 g drops as 200 m/s under 9.81 would
    constexpr float MissileSpeed = 200.0f;    // m/s
    constexpr float LockCone = 20.0f, LockRange = 650.0f, LockHold = 1.0f, MissileTurn = 60.0f;
    // 06/12 (user: "deixar exatamente igual do forefront ... o tamanho e posicao corretas"; forefront-ref\FASE2-HUD.md): the NIFs carry the
    // prefab's sizes at 10 m (hud_tanques_ff.py): the reticles drawn x 1
    constexpr float ReticleScale = 1.0f;
    const char* const SoundDir = "Data\\Sound\\fx\\FNVVR\\TanquePessoal\\";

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
    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) { float l = vrLength(v); return l > 1e-6f ? v * (1.0f / l) : fallback; }
    VrVector3 cross(const VrVector3& a, const VrVector3& b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    void rotZ(float a, float m[9]) { float c = std::cos(a), s = std::sin(a); const float r[9] = { c, -s, 0, s, c, 0, 0, 0, 1 }; std::memcpy(m, r, sizeof(r)); }
    void rotX(float a, float m[9]) { float c = std::cos(a), s = std::sin(a); const float r[9] = { 1, 0, 0, 0, c, -s, 0, s, c }; std::memcpy(m, r, sizeof(r)); }

    using ObjectUpdateFn = void (__fastcall*)(uintptr_t object, void* unused, void* updateData);

    void updateNode(uintptr_t node) {
      uint8_t data[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, data);
    }

    void setCulled(uintptr_t node, bool culled) {
      if (!node)
        return;

      uint32_t flags = rd<uint32_t>(node, VrGame::ObjectFlags);
      uint32_t want = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);

      if (want != flags)
        wr<uint32_t>(node, VrGame::ObjectFlags, want);
    }

    // ---- the settings in use: the VR menu's choice, else the key ----
    int32_t keyOf(uint32_t which) {
      switch (which) {
        case 0: return g_aim;
        case 1: return g_stickMode;
        case 2: return g_third ? 1 : 0;
        case 3: return g_seatButton;
        case 4: return g_crewDies ? 1 : 0;
        case 5: return g_hudSize;
        case 6: return g_hudDrop;
        case 7: return g_hud ? 1 : 0;
        case 8: return g_seatHeight;
        case 9: return g_fireAligned;
        case 10: return g_hideBody ? 1 : 0;
        case 11: return g_stickSpeed;
        case 12: return g_rightStick;
        case 13: return g_blastRadiusRow;
        case 14: return g_blastDamageRow;
        default: return 0;
      }
    }

    int32_t setting(uint32_t which) {
      int32_t chosen = vrOptionsTankChoice(which);
      return chosen >= 0 ? chosen : keyOf(which);
    }

    // ---- the models (the NIFs of forefront-ref\scripts\tanque_escrever.py / hud_tanques.py; nothing else of them in the source) ----
    struct Gun {
      const char* name;
      uint32_t    form;              // FalloutNV.esm's weapon fired (FireWeapon)
      float       perSecond;         // shots a second while held (0: one a pull)
      int         magazine;
      float       reload;            // s
      const char* muzzles[4];        // point nodes (the prefix + this), taken in turn
      int         muzzleCount;
      float       kick;              // m the barrel node goes back on a shot
      bool        exact;             // no spread (the cannon, the missiles)
    };

    struct Model {
      const char* prefix;
      const char* name;
      const char* hud;
      float pitchDown, pitchUp;      // the gun's limits (deg)
      float traverseShare, elevateShare;
      float mgDown, mgUp;            // the roof machine gun's (deg), when it has one
      float trackLink;               // m: one link of the track (one UV frame cycle)
      float trackSign;               // the UV's way along the track
      float wheelRadius;             // m
      int   wheels;                  // per side
      Gun   main, second;            // the driver's right trigger / left trigger
      Gun   gunner;                  // the second seat's right trigger
      bool  hasGunner;
      const char* engine;            // the sounds (SoundDir + this + .wav)
      const char* tracksSlow;
      const char* tracksFast;
      const char* start;
      const char* stop;
    };

    const Model Models[3] = {
      { },
      { "TanqueCanhao", "cannon tank", "Meshes\\FNVVR\\TanquePessoal\\HudTanqueCanhao.nif", 5.0f, 22.5f, 1.0f, 1.0f, 10.0f, 45.0f, 0.249f, -1.0f, 0.280f, 9,
        { "cannon", FormGrenadeLauncher, 0.0f, 1, 3.0f, { "_BarrelMuzzle" }, 1, 0.30f, true },
        { "", 0u, 0.0f, 0, 0.0f, { }, 0, 0.0f, false },
        { "machine gun", FormMinigun, 650.0f / 60.0f, 60, 2.0f, { "_MGBarrelMuzzle" }, 1, 0.03f, false }, true,
        "veic_canhao_battlefall_tank_revengine_002", "veic_canhao_tracks_slow_loopinwwise", "veic_canhao_tracks_fast_loopinwwise",
        "veic_canhao_vehmil_modern_tank_war_vehicle_start_fire_up", "veic_canhao_vehmil_modern_tank_war_vehicle_shut_down_eng" },
      { "TanqueAA", "anti-air tank", "Meshes\\FNVVR\\TanquePessoal\\HudTanqueAA.nif", 10.0f, 80.0f, 2.0f, 2.5f, 0.0f, 0.0f, 0.142f, 1.0f, 0.348f, 7,
        { "twin guns", FormMinigun, 20.0f, 187, 4.0f, { "_BarrelMuzzleLeftUp", "_BarrelMuzzleRightUp", "_BarrelMuzzleLeftDown", "_BarrelMuzzleRightDown" }, 4, 0.06f, false },
        { "missiles", FormMissileLauncher, 2.0f, 2, 7.0f, { "_MissileMuzzleLeftUp", "_MissileMuzzleRightUp", "_MissileMuzzleLeftDown", "_MissileMuzzleRightDown" }, 4, 0.0f, true },
        { "", 0u, 0.0f, 0, 0.0f, { }, 0, 0.0f, false }, false,
        "veic_aa_engine_forward", "veic_aa_tracks_cpt_loop_2", nullptr, "veic_aa_aa_startup_cpt", "veic_aa_aa_shutdown_cpt" },
    };

    // ---- the sounds (vr_audio_device's voices: free while a tank is ridden, the personal helicopters' when flying) ----
    enum Voice : uint32_t { VoEngine = 6, VoTracksSlow = 7, VoTracksFast = 8, VoStartStop = 9, VoReload = 10, VoCannonA = 11, VoCannonB = 12,
                            VoGunA = 13, VoGunB = 14, VoGunC = 15, VoGunLoop = 16, VoGunEdge = 17, VoMissile = 18, VoLock = 19, VoBleep = 20,
                            VoLockOn = 35 };   // 05/12 D: the locked tone on its own voice (no file switch on one voice: a disk read each time)

    std::string soundPath(const char* name) {
      return std::string(SoundDir) + name + ".wav";
    }

    void loop(uint32_t voice, const char* name, bool on, float db, float pitch) {
      vrAudioLoop(voice, on && name ? soundPath(name).c_str() : "", on && name, db, pitch);
    }

    void once(uint32_t voice, const char* name, float db = 0.0f, float pitch = 1.0f) {
      if (g_sounds && name)
        vrAudioOnce(voice, soundPath(name).c_str(), db, pitch);
    }

    struct GunState {
      int    left = -1;              // rounds left (-1 not loaded yet)
      float  reloadLeft = 0.0f;
      float  wait = 0.0f;
      int    next = 0;               // the muzzle in turn
      bool   held = false;
      bool   firing = false;
      float  kick = 0.0f;
      uint32_t asked = 0;
    };

    struct Hud {
      void*     copy = nullptr;      // the clone hung on the root
      uintptr_t parent = 0;
      uintptr_t root = 0, aim = 0, barrel = 0, mg = 0, mgAim = 0, lockBox = 0, lockOn = 0, panel = 0, ready = 0, heat = 0, warn = 0;
      uintptr_t health[10] = { }, ammo[10] = { };
      uintptr_t missile[2] = { }, reload[10] = { }, arrowL = 0, arrowR = 0, repairs = 0;   // 06/12: Forefront's layout (HudPlane)
      bool      tried = false, said = false;
      void*     marks[6] = { };      // 05/12 D: copies of the lock box on the lock's other candidates in view
      bool      marksTried = false;
      VrVector3 panelWay = { };
    };

    struct Tank {
      uintptr_t root = 0;
      uintptr_t turret = 0, gun = 0, mgRing = 0, mg = 0, barrels = 0;
      uintptr_t tracks[2][TrackFrames] = { };
      uintptr_t wheels[2][12] = { };
      VrVector3 gunRest = { }, mgRest = { }, barrelsRest = { };
      bool      read = false;
      float     yaw = 0.0f, pitch = 0.0f;          // the turret off the hull (+ right), the gun up (radians)
      float     mgYaw = 0.0f, mgPitch = 0.0f;      // the roof gun off the turret
      float     run[2] = { 0.0f, 0.0f };           // m each track ran (mod one link)
      int       frame[2] = { -1, -1 };
      float     spin[2] = { 0.0f, 0.0f };
      float     stickYaw = 0.0f;                   // (old)
      float     viewYaw = 0.0f, stickPitch = 0.0f;   // 05/12 E: the view's base off the hull (the stick's X), the stick's raise
      float     viewTurns = 0.0f, viewTurnedAt = 0.0f;
      bool      seatedWas = false;
      int       warm = 0;                          // 05/12 E: the warm-up done before boarding (HUD, shot scripts, lock message)
      bool      snapWas = false;
      GunState  guns[3];                           // main, second, gunner
      float     logIn = 0.0f;
      Hud       hud;
      // the lock (the AA)
      uintptr_t lockCandidate = 0, lockTarget = 0;
      // 05/12 D: the candidates seen at the last scan (by their angle off the aim), the target's kind / hostility, the grip's edge
      struct Cand { uintptr_t ref = 0; uint32_t form = 0; int kind = 0; bool hostile = false; float angle = 0.0f, dist = 0.0f; };
      Cand      cands[8];
      uint32_t  candCount = 0;
      int       lockKind = 0;
      bool      lockHostile = false, gripWas = false;
      uint32_t  locks = 0;
      uint32_t  lockForm = 0;
      float     lockHeld = 0.0f, lockLost = 0.0f, lockScanIn = 0.0f;
      VrVector3 lockAt = { };
      // the sounds
      bool      soundOn = false, wasSeated = false, reloadSound = false;
      int       cannonVoice = 0, gunVoice = 0;
      // 05/12 D: the aim point (units) this frame, from where it was cast, what the ray met
      VrVector3 aimPoint = { }, aimFrom = { };
      bool      aimValid = false, aimHit = false;
      uint32_t  aimLayer = 0;
      float     heldLogIn = 0.0f;
    };

    Tank g_tanks[3];

    // ---- the shots: asked (FireWeapon), then met in the projectile hook (any thread) ----
    struct Pending { uint32_t form = 0; VrVector3 from = { }, way = { }; std::chrono::steady_clock::time_point at; bool used = true; bool exact = false;
                     uintptr_t target = 0; uint32_t targetForm = 0;
                     VrVector3 aim = { }; uint32_t shotNo = 0; bool converged = false; bool track = false; int targetKind = 0; };   // 05/12 D
    std::mutex g_shotLock;
    Pending    g_pending[8];
    Pending    g_lastMatched;                       // the hook's thread: the one just matched (vrOwnTankShotMade right after)
    bool       g_lastValid = false;
    uint32_t   g_made = 0, g_madeLogs = 0, g_askedTotal = 0;
    void*      g_fire[3] = { nullptr, nullptr, nullptr };    // the missile launcher, the minigun, the grenade launcher
    bool       g_fireTried = false;
    float      g_hapticAmp = 0.0f, g_hapticLeft = 0.0f;
    bool       g_hapticNew = false;

    // the rounds kept after they are made: the locked missiles steered, the first shells and missiles measured (the log)
    // 05/12 D: each kept round measured to its end (the aim point it was sent to, its closest pass, where and on what it ended); a round that
    // ended (its reference gone / deleted / disabled, an impact met, or still on two readings) is never written to again
    struct Flying { uintptr_t made = 0; uint32_t id = 0; uintptr_t target = 0; uint32_t targetForm = 0; VrVector3 way = { }, last = { };
                    double at = 0.0, saidAt = 0.0, steerAt = 0.0; bool steer = false; const char* what = ""; bool live = false;
                    VrVector3 from = { }, way0 = { }, aim = { }, prev = { }; double prevAt = 0.0, movedAt = 0.0; uint32_t shotNo = 0, still = 0;
                    float closest = 1e9f, closestTarget = 1e9f; bool shell = false, converged = false;
                    int targetKind = 0; VrVector3 tPrev = { }, tVel = { }; double tPrevAt = 0.0; bool rotSaid = false;
                    bool impact = false, impactOwnBox = false; VrVector3 impactAt = { }; uint32_t impactForm = 0, impactType = 0, impactLayer = 0;
                    uint8_t type = 0; };   // 06/12: the reference's form type when made (a projectile's), checked before any write
    std::mutex g_flyLock;
    Flying     g_flying[24];
    uint32_t   g_flyingNext = 0, g_flyingLogs = 0, g_shotNo = 0, g_shotLogs = 0, g_endLogs = 0, g_spreadLogs = 0, g_bornOutLogs = 0, g_rotLogs = 0;

    // 06/12 (combate, painel 'tanque-missil-preso'; ONLY a measurement, d3d9.vrOwnTankDiag): every 'still on two readings' in 9 sessions
    // (24 missiles, 7 shells) said 'moving 0 s': the round never left the muzzle, no impact seen, and was forgotten at 0.18 s. In the game's
    // MissileProjectile::UpdateProjectile (0x009B8030, fnv-decomp) a round moves only with no impact data (+0x90), impact flag 1 or state 3
    // (+0x150), stops with speed 0 (+0xD0 x the form's), and goes off once its time (+0x124) passes the detonation delay WITH an impact. Which
    // one held it is not proven: its state is written at the 'still' end, then it is only READ (live by id and type) for 5 s: when it moves,
    // goes off / is gone, or still is
    struct StuckWatch { uintptr_t made = 0; uint32_t id = 0; uint8_t type = 0; uint32_t shotNo = 0; double at = 0.0; VrVector3 where = { }; bool on = false; };
    StuckWatch g_stuckWatch[6];
    uint32_t   g_stuckLogs = 0;

    std::string projectileState(uintptr_t p) {
      if (!VrGameMemory::readable(p, 0x15C))
        return "its fields not readable";

      uintptr_t head = rd<uintptr_t>(p, 0x88);
      return str::format("impact data +0x90 ", uint32_t(rd<uint8_t>(p, 0x90)), ", first impact in its list +0x88 ", head ? "YES" : "none",
        ", flags +0xC8 0x", std::hex, rd<uint32_t>(p, 0xC8), std::dec, ", speed multiplier +0xD0 ", rd<float>(p, 0xD0), ", reach +0xD4 ", rd<float>(p, 0xD4) / U,
        " m, its time +0x124 ", rd<float>(p, 0x124), " s, missile state +0x150 ", rd<int32_t>(p, 0x150), ", +0x154 ", uint32_t(rd<uint8_t>(p, 0x154)),
        ", ref flags +0x08 0x", std::hex, rd<uint32_t>(p, 0x08), std::dec, ", parent cell +0x40 ", rd<uintptr_t>(p, 0x40) ? "yes" : "NONE");
    }
    std::atomic<bool> g_steerQueued { false };

    double clockNow() {
      static auto start = std::chrono::steady_clock::now();
      return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    void __fastcall expelCasingHook(void* weapon, void* unused, void* source) {
      uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

      if (source && reinterpret_cast<uintptr_t>(source) == self && clockNow() - g_seatSeenAt.load() < 0.5) {
        uint32_t n = ++g_casingsKept;

        if (n <= 5 || n % 200 == 0)
          Logger::info(str::format("VR: Own tank: a shell casing NOT thrown from the player's hidden weapon (seated in a tank; inside its box) (#", n, ")"));

        return;
      }

      reinterpret_cast<ExpelCasingFn>(ExpelShellCasing)(weapon, unused, source);
    }

    void hookCasings() {
      if (g_casingHooked)
        return;

      g_casingHooked = true;
      bool a = VrGameMemory::redirectCall(ExpelSiteWeapon, ExpelShellCasing, reinterpret_cast<const void*>(&expelCasingHook));
      bool b = VrGameMemory::redirectCall(ExpelSiteActor, ExpelShellCasing, reinterpret_cast<const void*>(&expelCasingHook));
      Logger::info(str::format("VR: Own tank: the game's shell casings kept from the player's hidden weapon while seated in a tank: TESObjectWEAP::ExpelShellCasing's callers 0x00524A93 ",
        a ? "hooked" : "NOT hooked", ", 0x008BB4C5 ", b ? "hooked" : "NOT hooked"));
    }

    bool ownRound(uintptr_t p) {
      if (!p)
        return false;

      for (const OwnRound& r : g_ownRounds)
        if (r.made.load() == p)
          return true;

      return false;
    }

    void* fireScript(uint32_t form) {
      if (!g_fireTried) {
        g_fireTried = true;
        // 05/12 C (the test 052001: the three 'did NOT compile': 0 shots made): the short reference name 'rW' is one the script compiler
        // refuses (as rS / rO / rK, 11/11); written as the helicopters' own rounds, which compile and fire: 'rWeapon', lower-case hex
        const char* hex[3] = { "4340", "433f", "7ea25" };

        for (int i = 0; i < 3; i++)
          g_fire[i] = vrNvseCompile(str::format("ref rWho\nref rWeapon\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
            "let rWeapon := GetFormFromMod \"FalloutNV.esm\" \"", hex[i], "\"\nplayer.FireWeapon rWeapon\nEnd\n").c_str());

        Logger::info(str::format("VR: Own tank: the shot scripts (player.FireWeapon): the missile launcher ", g_fire[0] ? "compiled" : "did NOT compile",
          ", the minigun ", g_fire[1] ? "compiled" : "did NOT compile", ", the grenade launcher (the cannon) ", g_fire[2] ? "compiled" : "did NOT compile"));
      }

      return form == FormMissileLauncher ? g_fire[0] : form == FormMinigun ? g_fire[1] : form == FormGrenadeLauncher ? g_fire[2] : nullptr;
    }

    bool askShot(uint32_t form, const VrVector3& from, const VrVector3& way, bool exact, uintptr_t target, uint32_t targetForm,
                 const VrVector3& aim, uint32_t shotNo, bool converged, bool track, int targetKind = 0) {
      void* script = fireScript(form);
      uintptr_t self = player();

      if (!script || !self)
        return false;

      {
        std::lock_guard<std::mutex> lock(g_shotLock);
        Pending* slot = nullptr;
        auto now = std::chrono::steady_clock::now();

        for (Pending& p : g_pending) {
          if (p.used || std::chrono::duration<float>(now - p.at).count() > 0.3f) {
            slot = &p;
            break;
          }
        }

        if (!slot)
          return false;

        slot->form = form;
        slot->from = from;
        slot->way = way;
        slot->at = now;
        slot->used = false;
        slot->exact = exact;
        slot->target = target;
        slot->targetForm = targetForm;
        slot->aim = aim;
        slot->shotNo = shotNo;
        slot->converged = converged;
        slot->track = track;
        slot->targetKind = targetKind;
      }

      g_askedTotal++;
      bool ran = vrNvseRunRefNumbers(script, reinterpret_cast<void*>(self), 0.0f, 0.0f, 0.0f);

      if (!ran) {
        std::lock_guard<std::mutex> lock(g_shotLock);

        for (Pending& p : g_pending)
          if (!p.used && p.form == form && p.from.x == from.x && p.from.y == from.y)
            p.used = true;
      }

      return ran;
    }

    uintptr_t find(uintptr_t root, const std::string& name) {
      return root ? vrFindGameObject(root, name.c_str(), 16) : 0;
    }

    void readNodes(Tank& t, uint32_t model) {
      const Model& m = Models[model];
      std::string p = m.prefix;
      t.turret = find(t.root, p + "Turret");
      t.gun = find(t.root, p + "Gun");
      t.mgRing = m.hasGunner ? find(t.root, p + "MGRing") : 0;
      t.mg = m.hasGunner ? find(t.root, p + "MG") : 0;
      t.barrels = find(t.root, p + "Barrels");
      t.gunRest = rd<VrVector3>(t.gun, VrGame::ObjectLocalTranslation);
      t.mgRest = rd<VrVector3>(t.mg, VrGame::ObjectLocalTranslation);
      t.barrelsRest = rd<VrVector3>(t.barrels, VrGame::ObjectLocalTranslation);
      uint32_t frames = 0, wheels = 0;

      for (int s = 0; s < 2; s++) {
        for (int f = 0; f < TrackFrames; f++) {
          t.tracks[s][f] = find(t.root, str::format(p, s ? "TrackR" : "TrackL", f));
          frames += t.tracks[s][f] ? 1 : 0;
        }

        for (int w = 0; w < m.wheels && w < 12; w++) {
          t.wheels[s][w] = find(t.root, str::format(p, s ? "WheelR" : "WheelL", w + 1));
          wheels += t.wheels[s][w] ? 1 : 0;
        }
      }

      t.read = true;
      t.frame[0] = t.frame[1] = -1;
      Logger::info(str::format("VR: Own tank: the ", m.name, "'s nodes (root 0x", std::hex, t.root, std::dec, "): turret ", t.turret ? "found" : "MISSING",
        ", gun ", t.gun ? "found" : "MISSING", m.hasGunner ? str::format(", roof gun ring ", t.mgRing ? "found" : "MISSING", " / gun ", t.mg ? "found" : "MISSING") : std::string(),
        model == 2 ? str::format(", barrels ", t.barrels ? "found" : "MISSING") : std::string(), "; track frames ", frames, " of ", 2 * TrackFrames,
        ", road wheels ", wheels, " of ", 2 * m.wheels));
    }

    VrVector3 worldPos(uintptr_t node) { return rd<VrVector3>(node, VrGame::ObjectWorldTranslation); }

    // a node's forward (+Y) in the world, from its world rotation (row-major, its columns the node's axes)
    VrVector3 worldForward(uintptr_t node, const VrVector3& fallback) {
      float m[9];

      if (!node || !VrGameMemory::readable(node + VrGame::ObjectWorldRotation, sizeof(m)))
        return fallback;

      std::memcpy(m, reinterpret_cast<const void*>(node + VrGame::ObjectWorldRotation), sizeof(m));
      return unit(v3(m[1], m[4], m[7]), fallback);
    }

    float chase(float now, float want, float most) {
      float d = std::remainder(want - now, 6.2831853f);
      return std::remainder(now + std::clamp(d, -most, most), 6.2831853f);
    }

    float degreesBetween(const VrVector3& a, const VrVector3& b) {
      return std::acos(std::clamp(vrDot(unit(a, v3(0, 1, 0)), unit(b, v3(0, 1, 0))), -1.0f, 1.0f)) / D2R;
    }

    // 05/12 D: the way to send a round from `from` so it passes through `to`: straight, or (g > 0, m/s2) raised for its fall at `speed` m/s
    // (the lower of the two solutions; out of reach: 45 degrees)
    VrVector3 solution(const VrVector3& from, const VrVector3& to, float speed, float g) {
      VrVector3 d = (to - from) * (1.0f / U);
      float x = std::hypot(d.x, d.y), y = d.z;
      VrVector3 flatWay = unit(v3(d.x, d.y, 0.0f), v3(0.0f, 1.0f, 0.0f));

      if (g <= 0.0f || x < 1.0f || speed < 1.0f)
        return unit(d, flatWay);

      float v2 = speed * speed;
      float disc = v2 * v2 - g * (g * x * x + 2.0f * y * v2);
      float theta = disc >= 0.0f ? std::atan((v2 - std::sqrt(disc)) / (g * x)) : 45.0f * D2R;
      return unit(flatWay * std::cos(theta) + v3(0.0f, 0.0f, std::sin(theta)), unit(d, flatWay));
    }

    // where the aim's ray starts: the eyes, or the right hand when it aims
    VrVector3 aimOrigin(const VrOwnTankFrame& f, const VrOwnCarInput& in) {
      if (setting(0) == 1 && in.tracked[1])
        return in.hand[1];

      return in.headKnown ? in.head : f.origin + f.up * (3.4f * U);
    }

    // the aim (a world direction) by the chosen way
    // 05/12 E (user: "os tanques do forefront eu quero poder virar a parte do tanque etc no analogico right tambem e a camera seguir ele"):
    // the aim by the chosen way (d3d9.vrOwnTankAim / 'Tanques: mira'): 0 the head; 1 the right hand; 2 the right stick + the head (the
    // default): the stick's X turns the VIEW's base about the hull (the driver's seat and the third person's camera turn with it: vr_own_car's
    // seat facing = vrOwnTankViewYaw), its Y raises / lowers the aim; the head looks (and aims) inside that view; 3 the stick only: the turret
    // where the view's base points, the gun at the stick's raise. The stick turns at d3d9.vrOwnTankStickSpeed deg/s, or by 30-degree steps
    // when the player's own turning is by steps (the VR menu's Smooth turn off). The driver's seat only; the roof gunner aims by the head
    VrVector3 aimOf(Tank& t, const VrOwnTankFrame& f, const VrOwnCarInput& in, float dt) {
      VrVector3 head = in.headKnown ? unit(in.headForward, f.forward) : f.forward;
      int aim = setting(0);
      bool driverSeat = f.seat == 0;

      if (aim == 1 && in.tracked[1])
        return unit(in.aim[1], head);

      if ((aim != 2 && aim != 3) || !driverSeat) {
        if (t.viewYaw != 0.0f)
          g_viewTurnSum -= std::remainder(t.viewYaw, 6.2831853f);   // 06/12: the view's own base given back as a turn, never a hidden jump

        t.viewYaw = 0.0f;
        t.stickPitch = 0.0f;
        return head;
      }

      float speed = float(std::clamp(setting(11), 10, 240));
      bool smooth = vrOptionsSmoothTurn();
      const int rightStick = setting(12);
      // 06/12: the stick's X turns the view's base only in 'Vira so a torre' (1); in 'Vira o tanque' (0) the hull turns (tankDrive) and
      // the view rides it; 'Desligado' (2): neither, nor the raise
      float x = rightStick == 1 && std::fabs(in.turn.x) > 0.15f ? in.turn.x : 0.0f;

      if (rightStick != 1 && t.viewYaw != 0.0f) {
        g_viewTurnSum -= std::remainder(t.viewYaw, 6.2831853f);
        t.viewYaw = 0.0f;
      }
      float was = t.viewYaw;

      if (smooth) {
        t.viewYaw = std::remainder(t.viewYaw + x * speed * D2R * dt, 6.2831853f);
      } else {
        // 06/12 (PROVEN, logs-0412 060038: 'the tank's stick turn 30 deg applied to the first-person view', +30 / -30 alternating, 60 times,
        // in 'Vira o tanque': this step read the raw stick, not `x` (zero outside 'Vira so a torre'), and the reset above took it back the
        // next frame: the view jumped 30 degrees each way, the 'piscando'): only the turret-view mode's stick steps
        bool push = std::fabs(x) > 0.7f;

        if (push && !t.snapWas)
          t.viewYaw = std::remainder(t.viewYaw + (x > 0.0f ? 30.0f : -30.0f) * D2R, 6.2831853f);

        t.snapWas = std::fabs(x) > 0.4f;
      }

      float y = rightStick != 2 && std::fabs(in.turn.y) > 0.15f ? in.turn.y : 0.0f;
      const Model& m = Models[f.model];
      float lowest = aim == 3 ? -m.pitchDown * D2R : -20.0f * D2R, highest = aim == 3 ? m.pitchUp * D2R : 20.0f * D2R;
      t.stickPitch = std::clamp(t.stickPitch + y * speed * 0.5f * D2R * dt, lowest, highest);

      if (t.viewYaw != was) {
        float turned = std::remainder(t.viewYaw - was, 6.2831853f);
        t.viewTurns += std::fabs(turned);
        t.viewTurnedAt = 0.0f;
        g_viewTurnSum += turned;
      }

      VrVector3 base = unit(f.forward * std::cos(t.viewYaw) + f.right * std::sin(t.viewYaw), f.forward);

      if (aim == 3)
        return unit(base * std::cos(t.stickPitch) + f.up * std::sin(t.stickPitch), base);

      if (std::fabs(t.stickPitch) < 1e-4f)
        return head;

      // the head's way raised by the stick (about the head's own right)
      VrVector3 side = unit(cross(head, f.up), f.right);
      VrVector3 up = cross(side, head);
      return unit(head * std::cos(t.stickPitch) + up * std::sin(t.stickPitch), head);
    }

    // ---- 05/12 D (user: "o tanque que tem o negocio de missil que segue tem que melhorar ele para identificar npcs e criaturas"): the AA's
    // lock. Candidates: every living loaded character (NPCs 0x3B, creatures 0x3C, the flying ones too) not the player, not a teammate, not one
    // of our cars' riders, and our other cars (vehicles); within 25 degrees of the aim and 800 m. With no target: the hostile (in combat)
    // first, then the nearest to the aim, within 15 degrees (acquire < keep: hysteresis), held 0.8 s. A target kept while alive and within 25
    // degrees, lost after 1.5 s out. The right grip: the next candidate at once. Each lock logged (form, base, kind, hostile, distance, why)
    // and told on the game's HUD (name, kind, distance) ----
    constexpr float AcquireCone = 15.0f, KeepCone = 25.0f, LockRangeD = 800.0f, LockGrace = 1.5f, LockHoldD = 0.8f;
    const char* const KindNames[3] = { "NPC", "criatura", "veiculo" };
    using ActorTestFn = bool (__fastcall*)(uintptr_t actor, void* unused);
    constexpr uintptr_t ActorIsInCombat = 0x00493BB0, ActorIsInCombatCallSite = 0x00977D73;
    int   g_combatOk = -1;
    void* g_lockSay = nullptr;
    bool  g_lockSayTried = false;

    bool inCombat(uintptr_t actor) {
      if (g_combatOk < 0) {
        g_combatOk = VrGameMemory::callsTo(ActorIsInCombatCallSite, ActorIsInCombat) ? 1 : 0;
        Logger::info(g_combatOk ? "VR: Own tank: the lock prefers the hostile: Actor::IsInCombat 0x00493BB0 found"
                                : "VR: Own tank: Actor::IsInCombat NOT where it was found: the lock takes the nearest to the aim only");
      }

      return g_combatOk == 1 && actor && reinterpret_cast<ActorTestFn>(ActorIsInCombat)(actor, nullptr);
    }

    VrVector3 torsoOf(uintptr_t ref, int kind) {
      return rd<VrVector3>(ref, VrGame::RefLocation) + v3(0.0f, 0.0f, (kind == 0 ? 1.1f : kind == 1 ? 0.8f : 1.2f) * U);
    }

    bool candidateAlive(uintptr_t ref, uint32_t form, int kind) {
      if (!ref || !VrGameMemory::readable(ref, 0x190) || !refLive(ref, form))
        return false;

      return kind == 2 || rd<uint32_t>(ref, VrGame::ActorLifeState) == 0;
    }

    void sayLock(const Tank& t) {
      if (!g_lockSayTried) {
        g_lockSayTried = true;
        g_lockSay = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "if fB == 2\nMessageEx \"Alvo: %n - veiculo - %.0f m\" rWho fA\n"
          "elseif fB == 1\nif fC\nMessageEx \"Alvo: %n - criatura HOSTIL - %.0f m\" rWho fA\nelse\nMessageEx \"Alvo: %n - criatura - %.0f m\" rWho fA\nendif\n"
          "else\nif fC\nMessageEx \"Alvo: %n - NPC HOSTIL - %.0f m\" rWho fA\nelse\nMessageEx \"Alvo: %n - NPC - %.0f m\" rWho fA\nendif\nendif\nEnd\n");
        Logger::info(str::format("VR: Own tank: the lock's HUD message (MessageEx: name, kind, distance) ", g_lockSay ? "compiled" : "did NOT compile (the lock told in the log only)"));
      }

      if (g_lockSay && t.lockTarget)
        vrNvseRunRefNumbers(g_lockSay, reinterpret_cast<void*>(t.lockTarget), vrLength(t.lockAt - rd<VrVector3>(player(), VrGame::RefLocation)) / U,
          float(t.lockKind), t.lockHostile ? 1.0f : 0.0f);
    }

    void lockOn(Tank& t, const Tank::Cand& c, const char* why) {
      t.lockTarget = c.ref;
      t.lockForm = c.form;
      t.lockKind = c.kind;
      t.lockHostile = c.hostile;
      t.lockLost = 0.0f;
      t.lockCandidate = c.ref;
      t.lockAt = torsoOf(c.ref, c.kind);
      t.locks++;
      once(VoBleep, "arma_aamissil_stinger_lock_bleep");
      uintptr_t base = rd<uintptr_t>(c.ref, VrGame::RefBaseForm);
      Logger::info(str::format("VR: Own tank: LOCKED #", t.locks, " on form ", std::hex, c.form, " (base ", base ? rd<uint32_t>(base, VrGame::FormId) : 0u, std::dec,
        "), ", KindNames[std::clamp(c.kind, 0, 2)], c.hostile ? ", HOSTILE (in combat)" : ", not in combat", ", ", c.dist, " m, ", c.angle, " degrees off the aim; why: ", why,
        " (", t.candCount, " candidate(s) in the 25-degree cone)"));
      sayLock(t);
    }

    void lockFrame(Tank& t, const VrOwnTankFrame& f, const VrOwnCarInput& in, const VrVector3& aim, float dt) {
      t.lockScanIn -= dt;
      VrVector3 eye = in.headKnown ? in.head : f.origin + f.up * (3.4f * U);
      uintptr_t self = player();

      // the scan (10 a second): the candidates by their angle
      if (t.lockScanIn <= 0.0f) {
        t.lockScanIn = 0.1f;
        t.candCount = 0;
        auto consider = [&] (uintptr_t a, int kind) {
          VrVector3 to = torsoOf(a, kind) - eye;
          float l = vrLength(to);

          if (l < 3.0f * U || l > LockRangeD * U)
            return;

          float angle = degreesBetween(to, aim);

          if (angle > KeepCone)
            return;

          Tank::Cand c;
          c.ref = a;
          c.form = rd<uint32_t>(a, VrGame::FormId);
          c.kind = kind;
          c.hostile = kind != 2 && inCombat(a);
          c.angle = angle;
          c.dist = l / U;
          uint32_t at = t.candCount < 8 ? t.candCount++ : 7;

          if (at == 7 && t.candCount == 8 && t.cands[7].ref && t.cands[7].angle < angle)
            return;

          t.cands[at] = c;

          for (uint32_t i = at; i > 0 && t.cands[i].angle < t.cands[i - 1].angle; i--)
            std::swap(t.cands[i], t.cands[i - 1]);
        };

        if (VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) && VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t))) {
          auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
          uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

          if (actors && end <= 4096 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t))) {
            for (uint32_t i = 0; i < end; i++) {
              uintptr_t a = actors[i];

              if (!a || a == self || !VrGameMemory::readable(a, 0x190))
                continue;

              uint8_t type = rd<uint8_t>(a, 0x04);

              if ((type != 0x3B && type != 0x3C) || rd<uint32_t>(a, VrGame::ActorLifeState) != 0 || rd<uint8_t>(a, 0x18D) || vrOwnCarIsRider(a))
                continue;

              consider(a, type == 0x3C ? 1 : 0);
            }
          }
        }

        uintptr_t cars[8];
        uint32_t carCount = vrOwnCarOtherCars(cars, 8);

        for (uint32_t i = 0; i < carCount; i++)
          consider(cars[i], 2);
      }

      // the right grip: the next candidate at once (after the target in the angle order; none locked: the first)
      bool grip = in.grip[1];
      bool cycle = grip && !t.gripWas;
      t.gripWas = grip;

      if (cycle && t.candCount) {
        uint32_t next = 0;

        for (uint32_t i = 0; i < t.candCount; i++)
          if (t.cands[i].ref == t.lockTarget)
            next = (i + 1) % t.candCount;

        lockOn(t, t.cands[next], t.lockTarget ? "the right grip: the next candidate" : "the right grip: the nearest to the aim");
        return;
      }

      // the target kept: alive, within the keep cone and the range; lost after the grace
      if (t.lockTarget) {
        bool alive = candidateAlive(t.lockTarget, t.lockForm, t.lockKind);
        VrVector3 at = alive ? torsoOf(t.lockTarget, t.lockKind) : t.lockAt;
        VrVector3 to = at - eye;
        t.lockAt = at;

        if (!alive || vrLength(to) > LockRangeD * U || degreesBetween(to, aim) > KeepCone)
          t.lockLost += dt;
        else
          t.lockLost = 0.0f;

        if (t.lockLost > (alive ? LockGrace : 0.3f)) {
          Logger::info(str::format("VR: Own tank: the lock #", t.locks, " LOST (", alive ? "out of the 25-degree cone or the 800 m for 1.5 s" : "gone or dead", ")"));
          t.lockTarget = 0;
          t.lockCandidate = 0;
          t.lockHeld = 0.0f;
        }

        return;
      }

      // no target: the hostile first, then the nearest to the aim, within the acquire cone; held LockHoldD
      const Tank::Cand* best = nullptr;

      for (uint32_t i = 0; i < t.candCount; i++) {
        const Tank::Cand& c = t.cands[i];

        if (c.angle > AcquireCone || !candidateAlive(c.ref, c.form, c.kind))
          continue;

        if (!best || (c.hostile && !best->hostile))
          best = &c;
      }

      uintptr_t pick = best ? best->ref : 0;

      if (pick != t.lockCandidate) {
        t.lockCandidate = pick;
        t.lockHeld = 0.0f;

        if (pick)
          once(VoBleep, "arma_aamissil_stinger_shortbleep_1");
      } else if (pick) {
        t.lockHeld += dt;
      }

      if (best) {
        t.lockAt = torsoOf(best->ref, best->kind);

        if (t.lockHeld >= LockHoldD)
          lockOn(t, *best, best->hostile ? "hostile (in combat) first, held 0.8 s" : "the nearest to the aim, held 0.8 s");
      }
    }

    void fireGun(Tank& t, uint32_t model, int slot, const Gun& g, uintptr_t axisNode, bool trigger, float dt, const VrOwnTankFrame& f) {
      GunState& st = t.guns[slot];

      if (!g.form)
        return;

      if (st.left < 0)
        st.left = g.magazine;

      st.kick = std::max(0.0f, st.kick - dt * 3.0f);

      if (st.reloadLeft > 0.0f) {
        st.reloadLeft -= dt;

        if (st.reloadLeft <= 0.0f) {
          st.left = g.magazine;
          Logger::info(str::format("VR: Own tank: the ", Models[model].name, "'s ", g.name, " RELOADED (", g.magazine, ")"));

          if (f.seated)
            once(VoReload, model == 1 && slot == 0 ? "arma_canhao_tankshell_end_300ms_001" : slot == 2 ? "arma_mg_turret_reload_003"
              : g.form == FormMissileLauncher ? "arma_aamissil_tankshell_end_300ms_001" : "arma_aagun_vehmil_tank_mechanics_handling_noise_metal_w");
        }
      }

      // 05/12 D: the round's way from the muzzle onto the aim point (the cannon: raised for its fall), and the barrel's own way
      const bool cannonShell = model == 1 && slot == 0;
      const float shellG = cannonShell ? g_shellDrop * 9.81f : 0.0f;
      auto solveFrom = [&] (const VrVector3& muzzleAt) {
        return solution(muzzleAt, t.aimPoint, cannonShell ? ShellSpeed : MissileSpeed, shellG);
      };
      bool lockedShot = model == 2 && slot == 1 && t.lockTarget && g_homing;

      // d3d9.vrOwnTankFireAligned / the VR menu: the trigger held back while the barrel is off the aim point (a locked missile always goes)
      if (trigger && setting(9) == 1 && t.aimValid && !lockedShot && axisNode) {
        float off = degreesBetween(worldForward(axisNode, f.forward), solveFrom(worldPos(axisNode)));

        if (off > AlignedMost) {
          t.heldLogIn -= dt;

          if (t.heldLogIn <= 0.0f) {
            t.heldLogIn = 1.0f;
            Logger::info(str::format("VR: Own tank: the ", Models[model].name, "'s ", g.name, " HELD: the barrel ", off, " degrees off the aim point (fires within ",
              AlignedMost, "; d3d9.vrOwnTankFireAligned / 'Tanques: atirar')"));
          }

          trigger = false;
        }
      }

      bool pressed = trigger && !st.held;
      st.held = trigger;
      int shots = 0;

      if (g.perSecond <= 0.0f) {
        if (pressed && st.left > 0 && st.reloadLeft <= 0.0f)
          shots = 1;
      } else if (trigger && st.left > 0 && st.reloadLeft <= 0.0f) {
        st.wait -= dt;

        while (st.wait <= 0.0f && shots < 2 && st.left - shots > 0) {
          st.wait += 1.0f / g.perSecond;
          shots++;
        }
      } else {
        st.wait = 0.0f;
      }

      // the AA's twin guns: their loop while they fire (start / stop at its ends)
      bool aaGuns = model == 2 && slot == 0;
      bool firingNow = trigger && st.left > 0 && st.reloadLeft <= 0.0f;

      if (aaGuns && f.seated && g_sounds && firingNow != st.firing) {
        once(VoGunEdge, firingNow ? "arma_aagun_2a38_start" : "arma_aagun_2a38_stop_1");
        loop(VoGunLoop, "arma_aagun_2a38_loop", firingNow, 0.0f, 1.0f);
      }

      st.firing = firingNow;
      bool locked = lockedShot;

      for (int i = 0; i < shots; i++) {
        uintptr_t muzzle = g.muzzleCount ? find(t.root, std::string(Models[model].prefix) + g.muzzles[st.next % g.muzzleCount]) : 0;
        st.next++;
        VrVector3 barrel = worldForward(axisNode, f.forward);
        VrVector3 muzzleAt = muzzle ? worldPos(muzzle) : worldPos(axisNode);
        // 05/12 D: converged on the aim point when the barrel is within ConvergeMost of it; else along the barrel (the barrel marker shows it)
        VrVector3 onAim = t.aimValid ? solveFrom(muzzleAt) : barrel;
        float off = degreesBetween(barrel, onAim);
        bool converged = t.aimValid && off <= ConvergeMost;
        VrVector3 way = converged ? onAim : barrel;
        // 05/12 E: born out of our own box (the muzzles of the AA's barrels and pods sit inside its 7.4 x 3.3 x 2.9 m), 0.3 m past it
        float out = vrOwnCarBoxExit(muzzleAt, way);
        VrVector3 from = muzzleAt + way * std::max(0.3f * U, out > 0.0f ? out + 0.3f * U : 0.0f);
        uint32_t shotNo = ++g_shotNo;

        if (out > 0.0f && g_bornOutLogs < 10) {
          g_bornOutLogs++;
          Logger::info(str::format("VR: Own tank: shot #", shotNo, "'s muzzle is INSIDE our box: the round born ", out / U + 0.3f, " m along its way, past the box"));
        }
        bool measured = cannonShell || g.form == FormMissileLauncher || g_shotLogs < 30 || shotNo % 10 == 0;

        // the measure (user: "olhe os logs do tanque"): the gaze's point, where the barrel's own line meets something, the two apart
        if (measured && g_diag) {
          g_shotLogs++;
          VrVector3 barrelHit = { };
          uint32_t barrelLayer = 0;
          bool barrelMet = vrOwnCarAimRay(muzzleAt + barrel * (0.5f * U), muzzleAt + barrel * (AimRange * U), barrelHit, barrelLayer);
          float aimDist = vrLength(t.aimPoint - muzzleAt);
          VrVector3 barrelThere = muzzleAt + barrel * aimDist;
          Logger::info(str::format("VR: Own tank: shot #", shotNo, " (the ", Models[model].name, "'s ", g.name, "): the gaze's point ",
            t.aimValid ? str::format(t.aimPoint.x, " ", t.aimPoint.y, " ", t.aimPoint.z, t.aimHit ? str::format(" (the ray met layer ", t.aimLayer, ")") : std::string(" (nothing met: 600 m out)"),
              " ", vrLength(t.aimPoint - t.aimFrom) / U, " m from the eyes, ", aimDist / U, " m from the muzzle") : std::string("NOT known"),
            "; the barrel's own line ", barrelMet ? str::format("meets layer ", barrelLayer, " at ", vrLength(barrelHit - muzzleAt) / U, " m, ", vrLength(barrelHit - t.aimPoint) / U,
              " m from the gaze's point") : std::string("meets nothing within 900 m"), "; the barrel ", off, " degrees off the aim point (", vrLength(barrelThere - t.aimPoint) / U,
            " m apart at its distance); the round sent ", converged ? "CONVERGED onto the aim point" : "ALONG THE BARREL (over 4 degrees off: the turret still turning)",
            cannonShell && shellG > 0.0f ? str::format(", raised ", degreesBetween(onAim, unit(t.aimPoint - muzzleAt, onAim)), " degrees for its fall (", g_shellDrop, " g)") : std::string()));
        }

        bool ok = askShot(g.form, from, way, g.exact, locked ? t.lockTarget : 0, locked ? t.lockForm : 0, t.aimPoint, shotNo, converged, measured, t.lockKind);

        // 05/12 C: nothing fired, nothing counted (the test 052001: 'FIRED (NOT asked: its script)' took rounds with no shot)
        if (!ok) {
          static uint32_t refused = 0;

          if (refused++ < 10)
            Logger::warn(str::format("VR: Own tank: the ", Models[model].name, "'s ", g.name, " could NOT fire (its FireWeapon script ",
              fireScript(g.form) ? "ran without a shot" : "did not compile", "): no round counted"));

          break;
        }

        st.left--;
        st.asked++;
        st.kick = g.kick;

        if (ok)
          vrStatsAdd(VrStatK::TankShots);   // 06/12 round 12 (perf-0512)

        if (g_madeLogs < 30 || g.perSecond <= 0.0f || g.form == FormMissileLauncher)
          Logger::info(str::format("VR: Own tank: the ", Models[model].name, "'s ", g.name, " FIRED ", ok ? "(asked)" : "(NOT asked: its script)", " from ",
            from.x, " ", from.y, " ", from.z, " along ", way.x, " ", way.y, " ", way.z, "; ", st.left, " left", locked ? ", LOCKED: it will be steered" : ""));

        if (f.seated) {
          if (model == 1 && slot == 0) {
            t.cannonVoice ^= 1;
            once(t.cannonVoice ? VoCannonA : VoCannonB, str::format("arma_canhao_tank_fire_00", 1 + (st.asked % 6)).c_str());
          } else if (slot == 2) {
            t.gunVoice = (t.gunVoice + 1) % 3;
            once(VoGunA + t.gunVoice, st.asked % 16 == 0 ? "arma_mg_weapmisc_big_chain_gun_heavy_artillery_autom"
              : str::format("arma_mg_weapmisc_big_chain_gun_heavy_artillery_autom_", (st.asked % 16) + 1 < 10 ? "0" : "", (st.asked % 16) + 1).c_str(), -3.0f);
          } else if (g.form == FormMissileLauncher) {
            once(VoMissile, str::format("arma_aamissil_tunguska_lightrocket_", 1 + (st.asked % 3)).c_str());
          }
        }

        g_hapticAmp = std::max(g_hapticAmp, g.perSecond <= 0.0f || g.form == FormMissileLauncher ? 0.8f : 0.3f);
        g_hapticLeft = std::max(g_hapticLeft, g.perSecond <= 0.0f ? 0.25f : 0.05f);
        g_hapticNew = true;
      }

      if (st.left <= 0 && st.reloadLeft <= 0.0f) {
        st.reloadLeft = g.reload;
        Logger::info(str::format("VR: Own tank: the ", Models[model].name, "'s ", g.name, " empty: reloading ", g.reload, " s"));

        if (f.seated && slot == 2)
          once(VoReload, "arma_mg_turret_reload_001");
      }
    }

    // ---- the HUD: our quads (hud_tanques.py), hung on the root, placed in the world each frame ----
    using LoadModelFn   = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneModelFn  = void* (__thiscall*)(void* object, void* process);
    using CloningInitFn = void (__thiscall*)(void* process, float scale);
    using CloningFreeFn = void (__thiscall*)(void* process);
    using AttachChildFn = void (__thiscall*)(void* node, void* child, uint32_t firstFree);

    template<typename Fn>
    Fn nodeMethod(void* object, uintptr_t slot) {
      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(vtable + slot));
    }

    void* cloneModel(const char* path) {
      void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, 4) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
      void* cached = loader && path ? reinterpret_cast<LoadModelFn>(VrGame::ModelLoaderLoadFile)(loader, path, 0, 1, 0, 0, 0) : nullptr;

      if (!cached)
        return nullptr;

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<CloningInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneModelFn>(VrGame::ObjectClone)(cached, process);
      reinterpret_cast<CloningFreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    // 05/12 D: a copy of one of our HUD's nodes (the cloning process as cloneModel's)
    void* cloneNode(uintptr_t node) {
      if (!node)
        return nullptr;

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<CloningInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneModelFn>(VrGame::ObjectClone)(reinterpret_cast<void*>(node), process);
      reinterpret_cast<CloningFreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    void hudRelease(Hud& h) {
      for (void*& mark : h.marks)
        vrNodeAssign(&mark, nullptr);

      vrNodeAssign(&h.copy, nullptr);
    }

    void hudHang(Tank& t, uint32_t model) {
      Hud& h = t.hud;

      if (h.parent == t.root && h.copy)
        return;

      if (h.parent != t.root) {
        hudRelease(h);
        h = Hud();
      }

      if (h.tried)
        return;

      h.tried = true;
      void* copy = cloneModel(Models[model].hud);

      if (!copy) {
        Logger::warn(str::format("VR: Own tank: the ", Models[model].name, "'s HUD (", Models[model].hud, ") NOT read: no HUD (the personal mod's files?)"));
        return;
      }

      vrNodeAssign(&h.copy, copy);
      nodeMethod<AttachChildFn>(reinterpret_cast<void*>(t.root), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(t.root), copy, 1);
      h.parent = t.root;
      uintptr_t r = reinterpret_cast<uintptr_t>(copy);
      h.root = r;
      h.aim = find(r, "HudAim");
      h.barrel = find(r, "HudBarrel");
      h.mg = find(r, "HudMG");
      h.mgAim = find(r, "HudMGAim");
      h.lockBox = find(r, "HudLockBox");
      h.lockOn = find(r, "HudLockBoxOn");
      h.panel = find(r, "HudPlane");   // 06/12: Forefront's plane (hud_tanques_ff.py); the old NIF's panel else

      if (!h.panel)
        h.panel = find(r, "HudPanel");

      for (int i = 0; i < 10; i++)
        h.reload[i] = find(r, str::format("HudReload", i));

      for (int i = 0; i < 2; i++)
        h.missile[i] = find(r, str::format("HudMissile", i));

      h.arrowL = find(r, "HudArrowL");
      h.arrowR = find(r, "HudArrowR");
      h.repairs = find(r, "HudRepairs");
      h.ready = find(r, "HudReady");
      h.heat = find(r, "HudHeat");
      h.warn = find(r, "HudWarn");
      uint32_t bars = 0;

      for (int i = 0; i < 10; i++) {
        h.health[i] = find(r, str::format("HudHealth", i));
        h.ammo[i] = find(r, str::format("HudAmmo", i));
        bars += (h.health[i] ? 1 : 0) + (h.ammo[i] ? 1 : 0);
      }

      Logger::info(str::format("VR: Own tank: the ", Models[model].name, "'s HUD hung on its root (", Models[model].hud, "): reticles ", h.aim ? "aim" : "-", "/",
        h.barrel ? "barrel" : "-", model == 1 ? str::format("/", h.mg ? "mg" : "-") : str::format("/", h.lockBox ? "lock" : "-"), ", the panel ", h.panel ? "found" : "MISSING",
        " (", bars, " of 20 bar pieces)"));
    }

    // a node placed in the world: at the eye + way x 10 m, facing the eye, scaled; written as its local under the HUD's root (the root's world)
    struct RootFrame { float m[9]; VrVector3 o; float s; };

    void place(uintptr_t node, const RootFrame& rf, const VrVector3& eye, const VrVector3& way, float scale) {
      if (!node)
        return;

      VrVector3 y = unit(way, v3(0, 1, 0));
      VrVector3 x = unit(cross(y, v3(0, 0, 1)), v3(1, 0, 0));
      VrVector3 z = cross(x, y);
      VrVector3 at = eye + y * (10.0f * U);
      // local = R^T (world - o) / s ; local rotation = R^T W (row-major: R's columns are the root's axes)
      VrVector3 d = (at - rf.o) * (1.0f / std::max(rf.s, 1e-3f));
      const float* R = rf.m;
      VrVector3 local = v3(R[0] * d.x + R[3] * d.y + R[6] * d.z, R[1] * d.x + R[4] * d.y + R[7] * d.z, R[2] * d.x + R[5] * d.y + R[8] * d.z);
      const float W[9] = { x.x, y.x, z.x, x.y, y.y, z.y, x.z, y.z, z.z };
      float L[9];

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          L[3 * i + j] = R[i] * W[j] + R[3 + i] * W[3 + j] + R[6 + i] * W[6 + j];

      wr(node, VrGame::ObjectLocalRotation, L);
      wr(node, VrGame::ObjectLocalTranslation, local);
      wr<float>(node, VrGame::ObjectLocalScale, scale / std::max(rf.s, 1e-3f));
      setCulled(node, false);
    }

    void hudFrame(Tank& t, uint32_t model, const VrOwnTankFrame& f, const VrOwnCarInput& in, VrVector3 aim, float dt) {
      Hud& h = t.hud;
      bool show = f.seated && !f.destroyed && setting(7) != 0 && g_on;

      if (show)
        hudHang(t, model);

      if (!h.root || h.parent != t.root)
        return;

      setCulled(h.root, !show);

      if (!show)
        return;

      RootFrame rf;

      if (!VrGameMemory::readable(t.root + VrGame::ObjectWorldRotation, sizeof(rf.m)))
        return;

      std::memcpy(rf.m, reinterpret_cast<const void*>(t.root + VrGame::ObjectWorldRotation), sizeof(rf.m));
      rf.o = rd<VrVector3>(t.root, VrGame::ObjectWorldTranslation);
      rf.s = rd<float>(t.root, VrGame::ObjectWorldScale);
      VrVector3 eye = in.headKnown ? in.head : f.origin + f.up * (3.4f * U);
      VrVector3 head = in.headKnown ? unit(in.headForward, f.forward) : f.forward;
      const Model& m = Models[model];
      bool gunner = f.seat == 1 && m.hasGunner;

      // the centre: only the reticles
      auto barrelWay = [&] (uintptr_t axis, const std::string& muzzleName) {
        uintptr_t muzzle = find(t.root, std::string(m.prefix) + muzzleName);
        VrVector3 way = worldForward(axis, f.forward);
        VrVector3 at = muzzle ? worldPos(muzzle) : worldPos(axis);
        // 05/12 D: the barrel's line at the aim point's distance (no parallax: the two marks meet when the barrel is on the aim point)
        float reach = t.aimValid ? std::max(vrLength(t.aimPoint - at), 5.0f * U) : 300.0f * U;
        return unit(at + way * reach - eye, way);
      };

      // 05/12 D: the aim reticle on the aim point (the gaze's)
      if (t.aimValid)
        aim = unit(t.aimPoint - eye, aim);

      if (!gunner) {
        place(h.aim, rf, eye, aim, ReticleScale);
        place(h.barrel, rf, eye, model == 1 ? barrelWay(t.gun, "_BarrelMuzzle") : barrelWay(t.barrels, "_BarrelMuzzleLeftUp"), ReticleScale);
        setCulled(h.mg, true);
        setCulled(h.mgAim, true);
      } else {
        place(h.mgAim, rf, eye, aim, ReticleScale);
        place(h.mg, rf, eye, barrelWay(t.mg, "_MGBarrelMuzzle"), ReticleScale);
        setCulled(h.aim, true);
        setCulled(h.barrel, true);
      }

      if (model == 2) {
        bool locked = t.lockTarget != 0, tracking = !locked && t.lockCandidate != 0;
        VrVector3 to = unit(t.lockAt - eye, aim);

        if (locked)
          place(h.lockOn, rf, eye, to, ReticleScale);
        else
          setCulled(h.lockOn, true);

        if (tracking)
          place(h.lockBox, rf, eye, to, ReticleScale * (1.6f - 0.6f * std::min(1.0f, t.lockHeld / LockHoldD)));
        else
          setCulled(h.lockBox, true);

        // 05/12 D: every other candidate in view marked small (copies of the lock box hung on the HUD's root)
        if (!h.marksTried && h.lockBox) {
          h.marksTried = true;
          uint32_t made = 0;

          for (void*& mark : h.marks) {
            void* copy = cloneNode(h.lockBox);

            if (!copy)
              break;

            vrNodeAssign(&mark, copy);
            nodeMethod<AttachChildFn>(reinterpret_cast<void*>(h.root), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(h.root), copy, 1);
            made++;
          }

          Logger::info(str::format("VR: Own tank: the lock's candidate marks: ", made, " of 6 made (copies of the lock box)"));
        }

        uint32_t shown = 0;

        for (uint32_t i = 0; i < t.candCount && shown < 6; i++) {
          const Tank::Cand& c = t.cands[i];

          if (c.ref == t.lockTarget || c.ref == t.lockCandidate || !h.marks[shown] || !candidateAlive(c.ref, c.form, c.kind))
            continue;

          place(reinterpret_cast<uintptr_t>(h.marks[shown]), rf, eye, unit(torsoOf(c.ref, c.kind) - eye, aim), ReticleScale * 0.5f);
          shown++;
        }

        for (uint32_t i = shown; i < 6; i++)
          setCulled(reinterpret_cast<uintptr_t>(h.marks[i]), true);
      }

      // 06/12: the HUD's plane as Forefront's (FASE2-HUD.md): 10 m ahead of the eyes; the cannon tank's on the HEAD (TankHUD's UIHeadAnchor:
      // it follows the gaze softly [the smoothing inferred]), the anti-air tank's on the BARREL (AATankHUD under Barrel: centred on the eye,
      // along the guns' way); the VR menu's size / height rows a fine offset (100 % / 0 degrees = exactly the game's)
      float drop = float(std::clamp(setting(6), 0, 45)) * D2R;
      float planeSize = float(std::clamp(setting(5), 20, 150)) / 100.0f;
      VrVector3 base = head;
      // the old NIF (its small panel, no HudPlane / HudReload: the personal mod not updated yet): its old place, 22 degrees low at 60 %
      const bool ffLayout = h.reload[0] != 0;

      if (!ffLayout) {
        drop = std::max(drop, 22.0f * D2R);
        planeSize = std::min(planeSize, 0.6f);
      }

      if (ffLayout && model == 2 && t.barrels && !gunner)
        base = worldForward(t.barrels, f.forward);

      VrVector3 side = unit(cross(base, v3(0, 0, 1)), v3(1, 0, 0));
      VrVector3 upish = cross(side, base);
      VrVector3 want = unit(base * std::cos(drop) - upish * std::sin(drop), base);
      float k = model == 2 ? 1.0f : 1.0f - std::exp(-dt * 6.0f);
      h.panelWay = vrLength(h.panelWay) < 0.5f ? want : unit(h.panelWay + (want - h.panelWay) * k, want);
      place(h.panel, rf, eye, h.panelWay, planeSize);

      // the AA's off-sight arrows (ArrowPointerLeft / Right): the lock's target beyond the plane's sides (+-5 m at 10 m) [their rule inferred]
      if (model == 2) {
        bool left = false, right = false;

        if (t.lockTarget || t.lockCandidate) {
          VrVector3 to = unit(t.lockAt - eye, h.panelWay);
          float x = vrDot(to, side), y = vrDot(to, h.panelWay);
          float across = y > 0.05f ? x / y * 10.0f : (x >= 0.0f ? 99.0f : -99.0f);
          left = across < -5.0f * planeSize;
          right = across > 5.0f * planeSize;
        }

        setCulled(h.arrowL, !left);
        setCulled(h.arrowR, !right);
      }
      int hp = int(std::ceil(std::clamp(f.hpShare, 0.0f, 1.0f) * 10.0f - 0.01f));

      for (int i = 0; i < 10; i++)
        setCulled(h.health[i], i >= hp);

      const GunState& st = gunner ? t.guns[2] : t.guns[0];
      const Gun& g = gunner ? m.gunner : m.main;
      bool reloading = st.reloadLeft > 0.0f;
      int bar = reloading ? int(std::floor((1.0f - st.reloadLeft / std::max(0.1f, g.reload)) * 10.0f))
                          : int(std::ceil(float(std::max(st.left, 0)) / float(std::max(1, g.magazine)) * 10.0f - 0.01f));

      for (int i = 0; i < 10; i++)
        setCulled(h.ammo[i], i >= bar);

      // 06/12: the reload's bar (the cannon's HeatBar_Canon under its reticle, the AA's ReloadInfo) filling while it reloads; the AA's
      // missiles (AmmoInGunMissles' place) one piece each
      {
        const GunState& rs = model == 2 && !gunner ? t.guns[1] : st;
        const Gun& rg = model == 2 && !gunner ? m.second : g;
        bool rl = rs.reloadLeft > 0.0f || (model == 1 && reloading);
        int fill = rl ? int(std::floor((1.0f - (model == 1 ? st.reloadLeft / std::max(0.1f, g.reload) : rs.reloadLeft / std::max(0.1f, rg.reload))) * 10.0f)) : 0;

        for (int i = 0; i < 10; i++)
          setCulled(h.reload[i], !rl || i >= fill);

        for (int i = 0; i < 2; i++)
          setCulled(h.missile[i], i >= std::max(t.guns[1].left, 0) || t.guns[1].reloadLeft > 0.0f);
      }

      setCulled(h.ready, reloading || st.left <= 0);
      setCulled(h.heat, !reloading);
      setCulled(h.warn, f.hpShare > 0.25f);
      setCulled(h.repairs, true);

      if (!h.said) {
        h.said = true;
        float hx = (model == 2 ? 5.0f : 6.0f) * planeSize, hy = 2.0f * planeSize;
        Logger::info(str::format("VR: Own tank: the HUD (Forefront's layout, ", h.reload[0] ? "HudPlane" : "the OLD panel NIF", "): its plane ", 10.0f, " m from the eyes, x",
          planeSize, ", centred on ", model == 2 ? "the BARREL's way (AATankHUD on the gun)" : "the HEAD's way (TankHUD's UIHeadAnchor)", drop > 0.0f ? str::format(", ", drop / D2R, " degrees lower")
          : std::string(), "; its corners at +-", hx, " x +-", hy, " m = +-", std::atan(hx / 10.0f) / D2R, " x +-", std::atan(hy / 10.0f) / D2R, " degrees (the game's: +-",
          model == 2 ? "5 x +-2 m = +-26.6 x +-11.3" : "6 x +-2 m = +-31.0 x +-11.3", " degrees at 100 %, 0 degrees); the reticles x", ReticleScale,
          " (d3d9.vrOwnTankHudSize / HudDrop or the VR menu: 100 % / 0 = the game's)"));
      }

      updateNode(h.root);
    }

    // ---- the sounds of the tank ridden ----
    void soundsFrame(Tank& t, uint32_t model, const VrOwnTankFrame& f) {
      const Model& m = Models[model];
      bool on = f.seated && !f.destroyed && g_on && g_sounds;

      if (on && !t.wasSeated)
        once(VoStartStop, m.start);
      else if (!on && t.wasSeated && !f.destroyed)
        once(VoStartStop, m.stop);

      t.wasSeated = on;

      if (!on) {
        if (t.soundOn) {
          for (uint32_t v : { uint32_t(VoEngine), uint32_t(VoTracksSlow), uint32_t(VoTracksFast), uint32_t(VoReload), uint32_t(VoGunLoop), uint32_t(VoLock), uint32_t(VoLockOn) })
            vrAudioLoop(v, "", false, 0.0f, 1.0f);

          t.soundOn = false;
        }

        return;
      }

      t.soundOn = true;
      float share = std::clamp(f.speed / 11.0f, 0.0f, 1.0f);
      loop(VoEngine, m.engine, true, -8.0f + 6.0f * std::max(share, f.throttle), 0.85f + 0.4f * share + 0.15f * f.throttle);
      float slow = std::clamp(f.speed / 2.0f, 0.0f, 1.0f) * (m.tracksFast ? 1.0f - std::clamp((f.speed - 4.0f) / 4.0f, 0.0f, 1.0f) : 1.0f);
      float fast = m.tracksFast ? std::clamp((f.speed - 3.0f) / 4.0f, 0.0f, 1.0f) : 0.0f;
      loop(VoTracksSlow, m.tracksSlow, slow > 0.02f, -14.0f + 12.0f * slow, m.tracksFast ? 1.0f : 0.8f + 0.4f * share);
      loop(VoTracksFast, m.tracksFast, fast > 0.02f, -14.0f + 12.0f * fast, 0.9f + 0.2f * share);
      // the cannon's / the missiles' reload: the breech's loop while it runs
      bool reload = (model == 1 && t.guns[0].reloadLeft > 0.0f) || (model == 2 && t.guns[1].reloadLeft > 0.0f);

      if (reload != t.reloadSound) {
        t.reloadSound = reload;
        loop(VoReload, model == 1 ? "arma_canhao_mech_loopinwwise_v2_low" : "arma_aamissil_mech_loopinwwise_v2_low", reload, -6.0f, 1.0f);
      }

      // the lock's tone: tracking, then locked
      bool tracking = model == 2 && f.seat == 0 && t.lockCandidate && !t.lockTarget;
      bool locked = model == 2 && f.seat == 0 && t.lockTarget;
      loop(VoLock, "arma_aamissil_stinger_lock_loop1", tracking, -6.0f, 1.0f);
      loop(VoLockOn, "arma_aamissil_stinger_lock_loopinwwise2", locked, -6.0f, 1.0f);
    }

    // ---- the rounds in flight (the game's main loop): a locked missile turned toward its target; the first ones measured ----
    float missileSpeedCap() {
      static float cap = -1.0f;

      if (cap < 0.0f) {
        float value = VrGameMemory::readable(0x011CE684 + 4, 4) ? rd<float>(0x011CE684, 4) : 0.0f;
        cap = value > 5000.0f && value < 1.0e7f ? 0.95f * value : 0.0f;
      }

      return cap;
    }

    // 06/12 (PROVEN, the 060523 log: every 'big explosion PLACED after 6 frame(s): it stands 445 / 18.9 / 155 ... m from the impact (the
    // marker's 3D ... no 3D: its place used; NOT there after 6 frames)': the XMarker never has 3D and its SetPos never took effect, the
    // explosion placed where the marker sat: the previous shell's place). No marker: the explosion is placed (PlaceAtMe from the player) and
    // its OWN position set to the impact in the same script, before its first update; read back at once (the reference's place written
    // again if it is off) and on the next frame (the reference and its 3D); over 2 m from the impact on that check: disabled, logged
    void checkBlastFx(uintptr_t made, uint32_t form, VrVector3 at, int frames) {
      using Get3DFn = uintptr_t (__fastcall*)(uintptr_t ref, void* unused);

      if (!refLive(made, form)) {
        if (g_blastFxCount < 40)
          Logger::info(str::format("VR: Own tank: the shell's big explosion gone by the check (frame ", frames, ")"));
        return;
      }

      VrVector3 place = rd<VrVector3>(made, VrGame::RefLocation);
      uintptr_t vtable = rd<uintptr_t>(made, 0);
      uintptr_t fn = vtable && VrGameMemory::readable(vtable + VrGame::RefGet3DSlot, 4) ? rd<uintptr_t>(vtable, VrGame::RefGet3DSlot) : 0;
      uintptr_t node = fn ? reinterpret_cast<Get3DFn>(fn)(made, nullptr) : 0;
      VrVector3 drawn = node ? rd<VrVector3>(node, VrGame::ObjectWorldTranslation) : place;
      float offRef = vrLength(place - at) / U, offDrawn = vrLength(drawn - at) / U;

      if (!node && frames < 3) {
        vrNvseRunOnMainLoop([made, form, at, frames] { checkBlastFx(made, form, at, frames + 1); }, "the tank shell's big explosion check");
        return;
      }

      bool tooFar = offRef > 2.0f || offDrawn > 2.0f;

      if (tooFar && g_blastFxOff)
        vrNvseRunRefNumbers(g_blastFxOff, reinterpret_cast<void*>(made), 0.0f, 0.0f, 0.0f);

      if (g_blastFxCount++ < 40)
        Logger::info(str::format("VR: Own tank: the shell's big explosion ", tooFar ? "REFUSED (disabled): " : "SHOWN: ", "its reference ", offRef, " m from the impact ", at.x, " ",
          at.y, " ", at.z, ", its 3D ", node ? str::format(offDrawn, " m") : std::string("not made"), " (after ", frames + 1, " frame(s)) (#", g_blastFxCount, ")"));
    }

    // 06/12 (user: "da para melhorar mais"): the blast where a shell / missile went off, on the game's main loop:
    //  - the radius / damage: the menu rows (the shell's; the missile 2/3 of the radius, half the damage), full damage within 1/3 of it;
    //  - the game's own explosion of the round already hurt them (the player's own round: credited): ours only tops it up to the wanted
    //    damage (wanted - the round's explosion damage where its radius reaches), never twice the whole;
    //  - the shell's big visible explosion: FalloutNV.esm VMS02FakeLargeExplosion (0D7F60: radius 11 m, damage 0, force 2000: the fire ball,
    //    the sound, the bodies and clutter thrown, no damage of its own) placed there from a marker of ours (aux 'FNVVRBlastMark');
    //  - a kill credited to the player (the hit script's Kill player), the controllers felt within 1.5 x the radius
    void blastAt(const VrVector3& at, bool shell, uint32_t shot) {
      float radius = float(std::clamp(setting(13), 4, 40));
      float damage = float(std::clamp(setting(14), 50, 3000));

      if (!shell) {
        radius *= g_missileBlastRadius / std::max(1.0f, g_shellBlastRadius);
        damage *= g_missileBlastDamage / std::max(1.0f, g_shellBlastDamage);
      }

      int k = shell ? 0 : 1;
      float gameDamage = g_gameBlastRadius[k] > 0.0f ? g_gameBlastDamage[k] : 0.0f;
      float topUp = std::max(0.0f, damage - gameDamage);
      (void) topUp;
      vrOwnCarBlastFull(at, radius, damage, shell ? ShellBlastForce : MissileBlastForce, 1.0f, shell ? "the cannon's shell" : "a missile", shot, 1.0f / 3.0f,
        gameDamage, g_gameBlastRadius[k]);

      if (shell) {
        if (!g_blastFxTried) {
          g_blastFxTried = true;
          g_blastFx = vrNvseCompile("ref rWho\nref rBoom\nref rMade\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
            "let rBoom := GetFormFromMod \"FalloutNV.esm\" \"0D7F60\"\nif eval IsFormValid rBoom\nlet rMade := player.PlaceAtMe rBoom 1\n"
            "rMade.SetPos X fA\nrMade.SetPos Y fB\nrMade.SetPos Z fC\nSetFunctionValue rMade\nendif\nEnd\n");
          g_blastFxOff = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\nrWho.Disable\nEnd\n");
          Logger::info(str::format("VR: Own tank: the shell's big explosion (VMS02FakeLargeExplosion 0D7F60, no damage of its own; placed and moved to the impact, no marker): ",
            g_blastFx ? "compiled" : "did NOT compile", ", its refusal ", g_blastFxOff ? "compiled" : "did NOT compile"));
        }

        void* made = nullptr;

        if (g_blastFx && vrNvseFormRefNumbers(g_blastFx, reinterpret_cast<void*>(player()), at.x, at.y, at.z, 0.0f, made) && made) {
          auto m = reinterpret_cast<uintptr_t>(made);
          VrVector3 placeNow = rd<VrVector3>(m, VrGame::RefLocation);

          // the reference's place written again where the script's SetPos did not take (before its first update)
          if (vrLength(placeNow - at) > 0.5f * U && VrGameMemory::readable(m + VrGame::RefLocation, sizeof(VrVector3)))
            wr<VrVector3>(m, VrGame::RefLocation, at);

          if (g_blastFxCount < 40)
            Logger::info(str::format("VR: Own tank: the shell's big explosion placed: its reference ", vrLength(placeNow - at) / U, " m from the impact as made",
              vrLength(placeNow - at) > 0.5f * U ? " (its place written to the impact)" : ""));

          vrNvseRunOnMainLoop([m, form = rd<uint32_t>(m, VrGame::FormId), at] { checkBlastFx(m, form, at, 0); }, "the tank shell's big explosion check");
        } else if (g_blastFxCount++ < 40) {
          Logger::info("VR: Own tank: the shell's big explosion NOT placed: its script gave no reference");
        }
      }

      // felt: within 1.5 x the radius, stronger the nearer
      uintptr_t self = player();
      float d = self ? vrLength(rd<VrVector3>(self, VrGame::RefLocation) - at) / U : 1e9f;

      if (d < radius * 1.5f) {
        float closeness = 1.0f - d / (radius * 1.5f);
        g_hapticAmp = std::max(g_hapticAmp, 0.4f + 0.6f * closeness);
        g_hapticLeft = std::max(g_hapticLeft, 0.2f + 0.4f * closeness);
        g_hapticNew = true;
      }
    }

    void steerOnMainLoop() {
      struct Boom { VrVector3 at; bool shell; uint32_t shot; };
      Boom booms[8];
      int boomCount = 0;
      std::unique_lock<std::mutex> lock(g_flyLock);
      double now = clockNow();

      // 06/12 (combate, painel 'tanque-missil-preso'): the stuck rounds only READ until they move, go off / are gone, or 5 s pass
      for (StuckWatch& w : g_stuckWatch) {
        if (!w.on)
          continue;

        bool alive = VrGameMemory::readable(w.made, 0x15C) && refLive(w.made, w.id) && rd<uint8_t>(w.made, VrGame::FormType) == w.type;
        uint32_t flags = alive ? rd<uint32_t>(w.made, 0x08) : 0u;
        VrVector3 here = alive ? rd<VrVector3>(w.made, VrGame::RefLocation) : w.where;
        float moved = vrLength(here - w.where) / U;
        const char* end = !alive ? "its reference gone (went off or removed)" : (flags & 0x20u) ? "deleted (went off?)" : (flags & 0x800u) ? "disabled"
                        : moved > 0.05f ? "MOVED" : now - w.at > 5.0 ? "still after 5 s" : nullptr;

        if (!end)
          continue;

        Logger::info(str::format("VR: Own tank: stuck shot #", w.shotNo, " (", std::hex, w.id, std::dec, ") watched: ", end, " ", now - w.at, " s after it was called stuck",
          moved > 0.05f ? str::format(", ", moved, " m from where it stood") : std::string(), alive ? str::format("; ", projectileState(w.made)) : std::string()));
        w.on = false;
      }

      for (Flying& fl : g_flying) {
        if (!fl.live)
          continue;

        // 05/12 D (the 052017 log: "a locked missile ... 0 m/s ... (homing NOT followed?)" for up to 8 s after it had stopped; the crash study
        // crash-0512-cfe112.md, candidate 3: writes into a projectile that may have ended): the round's end found at once, then never
        // written again: its reference gone (form id), deleted / disabled (+0x08 bits 0x20 / 0x800), an impact met (the hit hook), still on
        // two readings in a row past 0.15 s, or 8 s
        // 06/12 (prevention, the crash agent's review): live = the game still files THIS pointer under the id (refLive), the same form type
        // as made, and it still has its 3D (asked only once the lookup said it is the game's); else no write, the pointer forgotten
        bool valid = VrGameMemory::readable(fl.made, 0x130) && refLive(fl.made, fl.id) && rd<uint8_t>(fl.made, VrGame::FormType) == fl.type;
        const char* deadWhy = !valid ? "its reference no longer the game's (the lookup by id) or another type" : nullptr;

        if (valid) {
          using Get3DFn = uintptr_t (__fastcall*)(uintptr_t ref, void* unused);
          uintptr_t vtable = rd<uintptr_t>(fl.made, 0);
          uintptr_t fn = vtable && VrGameMemory::readable(vtable + VrGame::RefGet3DSlot, 4) ? rd<uintptr_t>(vtable, VrGame::RefGet3DSlot) : 0;
          valid = fn && reinterpret_cast<Get3DFn>(fn)(fl.made, nullptr) != 0;

          if (!valid)
            deadWhy = "its 3D gone";
        }
        uint32_t flags = valid ? rd<uint32_t>(fl.made, 0x08) : 0u;
        VrVector3 at = valid ? rd<VrVector3>(fl.made, VrGame::RefLocation) : fl.prev;
        const char* why = !valid ? "its reference gone" : (flags & 0x20u) ? "deleted" : (flags & 0x800u) ? "disabled" : nullptr;

        if (valid) {
          // the closest pass to the aim point it was sent to (and to a locked target's torso), along the step since the last look
          auto pass = [&] (const VrVector3& p) {
            VrVector3 seg = at - fl.prev;
            float l2 = vrDot(seg, seg);
            float s = l2 > 1e-6f ? std::clamp(vrDot(p - fl.prev, seg) / l2, 0.0f, 1.0f) : 0.0f;
            return vrLength(fl.prev + seg * s - p) / U;
          };
          fl.closest = std::min(fl.closest, pass(fl.aim));

          if (fl.steer && fl.target && refLive(fl.target, fl.targetForm))
            fl.closestTarget = std::min(fl.closestTarget, pass(rd<VrVector3>(fl.target, VrGame::RefLocation) + v3(0.0f, 0.0f, 1.0f * U)));

          bool moved = vrLength(at - fl.prev) > 0.02f * U;
          fl.still = (!moved && now - fl.at > 0.15) ? fl.still + 1 : 0;

          if (moved)
            fl.movedAt = now;

          fl.prev = at;
          fl.prevAt = now;

          if (!why && fl.impact)
            why = "it met something (its impact)";
          else if (!why && fl.still >= 2)
            why = "still on two readings";
          else if (!why && now - fl.at > 8.0)
            why = "8 s";
        }

        if (why) {
          fl.live = false;

          if (deadWhy && fl.steer && g_endLogs < 120)
            Logger::info(str::format("VR: Own tank: shot #", fl.shotNo, " (", fl.what, " ", std::hex, fl.id, std::dec, "): steering stopped, the pointer forgotten: ", deadWhy));

          // 05/12 E: a shell / missile that went off (an impact, or its reference deleted / gone: the game's explosion) blasts there; one
          // stuck still (born in our box) or timed out does not
          bool wentOff = (fl.shell || std::strcmp(fl.what, "a missile") == 0 || fl.steer) && (fl.impact || !valid || (flags & 0x20u)) && fl.movedAt > fl.at;

          if (wentOff && boomCount < 8)
            booms[boomCount++] = { fl.impact ? fl.impactAt : at, fl.shell, fl.shotNo };

          // 06/12 (combate, painel 'tanque-missil-preso'): a round that never moved: its state now, then watched (read only)
          if (g_diag && valid && fl.still >= 2 && !fl.impact && fl.movedAt <= fl.at && g_stuckLogs < 40) {
            g_stuckLogs++;
            Logger::info(str::format("VR: Own tank: shot #", fl.shotNo, " (", fl.what, " ", std::hex, fl.id, std::dec, ") STUCK at the muzzle ", now - fl.at,
              " s after it was made: ", projectileState(fl.made)));

            for (StuckWatch& w : g_stuckWatch) {
              if (!w.on) {
                w = { fl.made, fl.id, fl.type, fl.shotNo, now, at, true };
                break;
              }
            }
          }

          if (g_diag && g_endLogs < 120) {
            g_endLogs++;
            VrVector3 end = fl.impact ? fl.impactAt : at;
            float flown = float(fl.movedAt - fl.at);
            std::string drop;

            // the shell's fall measured: the height under its first line at the distance it went, over its time in the air
            if (fl.shell && flown > 0.15f) {
              VrVector3 d = end - fl.from;
              float flat0 = std::hypot(fl.way0.x, fl.way0.y);
              float hd = std::hypot(d.x, d.y);
              float lineZ = fl.from.z + (flat0 > 1e-3f ? fl.way0.z / flat0 * hd : 0.0f);
              float fell = (lineZ - end.z) / U;
              float gm = 2.0f * fell / (flown * flown);
              drop = str::format("; it fell ", fell, " m under its first line in ", flown, " s = ", gm, " m/s2 (", gm / 9.81f, " g; the elevation used ", g_shellDrop,
                " g, d3d9.vrOwnTankShellDrop)");
            }

            Logger::info(str::format("VR: Own tank: shot #", fl.shotNo, " (", fl.what, " ", std::hex, fl.id, std::dec, ") ENDED (", why, ") after ", now - fl.at,
              " s (moving ", flown, " s) at ", end.x, " ", end.y, " ", end.z, ": ", vrLength(end - fl.aim) / U, " m from the aim point it was sent to (",
              fl.converged ? "converged" : "along the barrel", "), its closest pass ", fl.closest, " m",
              fl.impact ? str::format("; it met form ", std::hex, fl.impactForm, " (type 0x", fl.impactType, std::dec, ") layer ", fl.impactLayer,
                fl.impactOwnBox ? " = OUR OWN tank's box" : "") : std::string("; no impact seen"),
              fl.steer ? str::format("; locked: its closest pass to the target's torso ", fl.closestTarget, " m; steering stopped") : std::string(), drop));
          }

          fl.made = 0;   // 06/12: forgotten
          continue;
        }

        // 05/12 E (052122: the twin guns' converged rounds passed 1-5 m from the aim point, climbing 0.4-0.9 % at 0.7-1 s): the round's own
        // pitch / heading (+0x24 / +0x2C) and movement way (+0x104) against the way we sent, at its first look
        if (g_diag && g_rotLogs < 12 && now - fl.at > 0.02 && now - fl.at < 0.2 && !fl.rotSaid) {
          fl.rotSaid = true;
          g_rotLogs++;
          VrHeadAngles sent = vrComputeAimAngles(fl.way0);
          VrVector3 mv = rd<VrVector3>(fl.made, 0x104);
          VrVector3 flown = at - fl.from;
          Logger::info(str::format("VR: Own tank: shot #", fl.shotNo, " (", fl.what, ") at ", now - fl.at, " s: sent heading ", sent.yaw, " pitch ", sent.pitch,
            " (way ", fl.way0.x, " ", fl.way0.y, " ", fl.way0.z, "); its own heading ", rd<float>(fl.made, VrGame::RefHeading), " pitch ", rd<float>(fl.made, 0x24),
            ", +0x104 ", mv.x, " ", mv.y, " ", mv.z, ", flown ", vrLength(flown) / U, " m along ", unit(flown, fl.way0).x, " ", unit(flown, fl.way0).y, " ", unit(flown, fl.way0).z,
            " (", degreesBetween(flown, fl.way0), " degrees off the way sent)"));
        }

        float dt = float(now - fl.saidAt);

        // the measure: its true way and speed since the last look (proves whether our heading is followed, and the shell's drop)
        if (dt >= 0.25f) {
          VrVector3 moved = at - fl.last;
          float speed = vrLength(moved) / U / dt;

          if (g_flyingLogs < 60) {
            g_flyingLogs++;
            float off = vrLength(moved) > 1.0f ? std::acos(std::clamp(vrDot(unit(moved, fl.way), fl.way), -1.0f, 1.0f)) / D2R : -1.0f;
            Logger::info(str::format("VR: Own tank: ", fl.what, " ", std::hex, fl.id, std::dec, " at ", now - fl.at, " s: ", speed, " m/s, its way ",
              moved.z / std::max(1.0f, vrLength(moved)) * 100.0f, " % up", fl.steer ? str::format(", ", off, " degrees off the way we steer (homing ",
              off >= 0.0f && off < 10.0f ? "FOLLOWED" : "NOT followed?", ")") : std::string()));
          }

          fl.last = at;
          fl.saidAt = now;
        }

        if (!fl.steer)
          continue;

        if (!fl.target || !refLive(fl.target, fl.targetForm))
          continue;

        // 05/12 D: the target's torso (by its kind) led by its own speed for the time to reach it; the turn sharper near it
        VrVector3 torso = torsoOf(fl.target, fl.targetKind);

        if (fl.tPrevAt > 0.0 && now - fl.tPrevAt > 0.005) {
          VrVector3 v = (torso - fl.tPrev) * (1.0f / float(now - fl.tPrevAt));
          fl.tVel = vrLength(fl.tVel) > 0.0f ? fl.tVel + (v - fl.tVel) * 0.3f : v;
        }

        fl.tPrev = torso;
        fl.tPrevAt = now;
        float range = vrLength(torso - at);
        float toGo = std::clamp(range / (MissileSpeed * U), 0.0f, 3.0f);
        VrVector3 want = unit(torso + fl.tVel * toGo - at, fl.way);
        float turn = range < 80.0f * U ? 150.0f : MissileTurn;
        float most = turn * D2R * std::clamp(float(now - fl.steerAt), 0.008f, 0.1f);
        fl.steerAt = now;
        float angle = std::acos(std::clamp(vrDot(fl.way, want), -1.0f, 1.0f));
        VrVector3 way = angle <= most ? want : unit(fl.way * std::cos(most) + unit(want - fl.way * vrDot(want, fl.way), want) * std::sin(most), want);
        fl.way = way;
        VrHeadAngles a = vrComputeAimAngles(way);
        // 06/12: checked again right before the write (the target's reads above may have taken time)
        if (!refLive(fl.made, fl.id) || rd<uint8_t>(fl.made, VrGame::FormType) != fl.type) {
          Logger::info(str::format("VR: Own tank: shot #", fl.shotNo, " (", fl.what, "): steering stopped before a write, the pointer forgotten: no longer the game's"));
          fl.live = false;
          fl.made = 0;
          continue;
        }

        vrCrashProjectileWrite("tank missile steered (+0x24 pitch, +0x2C heading)", fl.made, fl.id);   // 06/12 crash 0x9D80E5 diag
        wr<float>(fl.made, 0x24, a.pitch);
        wr<float>(fl.made, VrGame::RefHeading, a.yaw);
      }

      lock.unlock();

      for (int i = 0; i < boomCount; i++)
        blastAt(booms[i].at, booms[i].shell, booms[i].shot);

      g_steerQueued = false;
    }
  }


  void vrOwnTankConfigure(bool on, int aim, float traverseDeg, float elevateDeg, bool diag) {
    g_on = on;
    g_aim = std::clamp(aim, 0, 3);
    g_traverse = std::clamp(traverseDeg, 5.0f, 360.0f);
    g_elevate = std::clamp(elevateDeg, 2.0f, 180.0f);
    g_diag = diag;
    const char* ways[4] = { "the head (where you look)", "the right hand's pointing", "the right stick turns the view and the turret, the head aims in it",
                            "the right stick only (the turret and the gun)" };
    Logger::info(str::format("VR: Own tank: d3d9.vrOwnTanks ", on ? "on" : "off", "; the aim ", ways[g_aim], " (d3d9.vrOwnTankAim); the turret ", g_traverse,
      " deg/s, the gun ", g_elevate, " deg/s (the anti-air tank x2 / x2.5) (d3d9.vrOwnTankTraverse / Elevate); logs ", diag ? "on" : "off"));
  }


  void vrOwnTankConfigureMore(int stickMode, bool thirdPerson, int seatButton, bool crewDies, bool hud, int hudSize, int hudDrop, bool sounds, bool homing) {
    g_stickMode = std::clamp(stickMode, 0, 1);
    g_third = thirdPerson;
    g_seatButton = std::clamp(seatButton, 0, 2);
    g_crewDies = crewDies;
    g_hud = hud;
    g_hudSize = std::clamp(hudSize, 20, 150);
    g_hudDrop = std::clamp(hudDrop, 0, 45);
    g_sounds = sounds;
    g_homing = homing;
    const char* buttons[3] = { "B", "the right stick's click", "none" };
    Logger::info(str::format("VR: Own tank: driving ", g_stickMode ? "classic" : "the game's way (toward where the left stick points in the view)",
      " (d3d9.vrOwnTankStickMode); boarding in ", g_third ? "our third person" : "first person (the hatch)", " (vrOwnTankThirdPerson); the next seat by ",
      buttons[g_seatButton], " (vrOwnTankSeatButton); the crew ", crewDies ? "dies" : "is hurt (40 HP)", " with the tank (vrOwnTankCrewDies); the HUD ",
      hud ? str::format("on, its panel ", g_hudSize, " % and ", g_hudDrop, " degrees under the gaze") : std::string("off"), " (vrOwnTankHud / HudSize / HudDrop); sounds ",
      sounds ? "on" : "off", " (vrOwnTankSounds); the AA's missiles ", homing ? "steered to the lock" : "straight", " (vrOwnTankHoming); the VR menu's rows rule over these"));
  }


  void vrOwnTankConfigureSeat(int height) {
    g_seatHeight = std::clamp(height, 0, 1);
    Logger::info(str::format("VR: Own tank: in the hatch ", g_seatHeight ? "head out (the eyes 0.60 m over its rim)" : "INSIDE (the eyes 0.30 m over its rim, the shoulders at it)",
      ", the pelvis and legs in the turret (d3d9.vrOwnTankSeatHeight / the VR menu's 'Tanques: altura no veiculo')"));
  }


  int32_t vrOwnTankSetting(uint32_t which) {
    return setting(which);
  }


  int32_t vrOwnTankKey(uint32_t which) {
    return keyOf(which);
  }


  void vrOwnTankUpdate(const VrOwnTankFrame& f, const VrOwnCarInput& in, float dt) {
    if (f.model < 1 || f.model > 2 || !f.root)
      return;

    dt = std::clamp(dt, 0.0f, 0.1f);
    hookCasings();   // 05/12 E
    Tank& t = g_tanks[f.model];
    const Model& m = Models[f.model];

    if (f.root != t.root || !t.read) {
      float yaw = t.root == f.root ? t.yaw : 0.0f;
      hudRelease(t.hud);
      Tank fresh;
      fresh.yaw = yaw;
      t = fresh;
      t.root = f.root;
      readNodes(t, f.model);
    }

    // (1) the turret and the gun chase the aim (the driver's seat; nobody in it: they stay)
    bool driver = f.seated && f.seat == 0 && !f.destroyed && g_on;
    bool gunner = f.seated && f.seat == 1 && m.hasGunner && !f.destroyed && g_on;
    // 05/12 E (the 052122 log: the first boarding a 44 ms hitch, the HUD's NIF read in it; the shot scripts compiled at the first shot):
    // done ahead while nobody sits in it, one a frame: the HUD hung (hidden), the three shot scripts, the lock's message
    if (!f.seated && t.warm < 3) {
      auto t0 = std::chrono::steady_clock::now();
      const char* what = t.warm == 0 ? "the HUD read and hung (hidden)" : t.warm == 1 ? "the shot scripts compiled" : "the lock's message compiled";

      if (t.warm == 0)
        hudHang(t, f.model);
      else if (t.warm == 1)
        fireScript(0);
      else
        sayLock(t);

      t.warm++;
      Logger::info(str::format("VR: Own tank: the ", m.name, ": ", what, " AHEAD (nobody in it) in ",
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms: not at the boarding"));
    }

    // 05/12 E: boarding the driver's seat: the view's base starts on the turret (the view behind its gun)
    if (driver && !t.seatedWas && (setting(0) == 2 || setting(0) == 3) && setting(12) == 1) {
      g_viewTurnSum += std::remainder(t.yaw - t.viewYaw, 6.2831853f);
      t.viewYaw = t.yaw;
      t.stickPitch = 0.0f;
      Logger::info(str::format("VR: Own tank: the ", m.name, "'s view starts on its turret (", t.yaw / D2R, " deg off the hull); the right stick turns it (",
        setting(0) == 2 ? "the head aims inside it" : "the stick only", "; ", vrOptionsSmoothTurn() ? str::format(setting(11), " deg/s") : std::string("30-degree steps: the player's turning is by steps"), ")"));
    }

    t.seatedWas = driver;
    VrVector3 aim = f.seated ? aimOf(t, f, in, dt) : f.forward;

    // 05/12 D: the aim point: what the aim's ray meets (from 2 m out of the eyes / the hand), else 600 m out along it
    t.aimValid = false;

    if (driver || gunner) {
      VrVector3 origin = aimOrigin(f, in);
      VrVector3 hit = { };
      uint32_t layer = 0;
      t.aimFrom = origin;
      t.aimHit = vrOwnCarAimRay(origin + aim * (2.0f * U), origin + aim * (AimRange * U), hit, layer);
      t.aimLayer = t.aimHit ? layer : 0;
      t.aimPoint = t.aimHit ? hit : origin + aim * (AimDefault * U);
      t.aimValid = true;
      g_seatSeenAt = clockNow();
    }

    // the gun laid from its pivot onto the aim point (the cannon raised for its shell's fall), not along the eyes' line
    VrVector3 lay = aim;

    if (driver && t.aimValid) {
      uintptr_t pivot = t.gun ? t.gun : t.turret;
      lay = pivot ? solution(worldPos(pivot), t.aimPoint, f.model == 1 ? ShellSpeed : MissileSpeed, f.model == 1 ? g_shellDrop * 9.81f : 0.0f) : aim;
    } else if (gunner && t.aimValid && t.mg) {
      lay = unit(t.aimPoint - worldPos(t.mg), aim);
    }

    if (driver) {
      float lx = vrDot(lay, f.right), ly = vrDot(lay, f.forward), lz = vrDot(lay, f.up);
      float wantYaw = std::atan2(lx, ly);
      float wantPitch = std::clamp(std::atan2(lz, std::hypot(lx, ly)), -m.pitchDown * D2R, m.pitchUp * D2R);
      t.yaw = chase(t.yaw, wantYaw, g_traverse * m.traverseShare * D2R * dt);
      t.pitch += std::clamp(wantPitch - t.pitch, -g_elevate * m.elevateShare * D2R * dt, g_elevate * m.elevateShare * D2R * dt);
    }

    if (gunner) {
      float c = std::cos(t.yaw), s = std::sin(t.yaw);
      VrVector3 tf = f.forward * c + f.right * s, tr = f.right * c - f.forward * s;
      float lx = vrDot(lay, tr), ly = vrDot(lay, tf), lz = vrDot(lay, f.up);
      float wantYaw = std::atan2(lx, ly);
      float wantPitch = std::clamp(std::atan2(lz, std::hypot(lx, ly)), -m.mgDown * D2R, m.mgUp * D2R);
      t.mgYaw = chase(t.mgYaw, wantYaw, 120.0f * D2R * dt);
      t.mgPitch += std::clamp(wantPitch - t.mgPitch, -90.0f * D2R * dt, 90.0f * D2R * dt);
    }

    float r[9];

    if (t.turret) {
      rotZ(-t.yaw, r);
      wr(t.turret, VrGame::ObjectLocalRotation, r);
    }

    if (t.gun) {
      rotX(t.pitch, r);
      wr(t.gun, VrGame::ObjectLocalRotation, r);
      float kick = f.model == 1 ? t.guns[0].kick : 0.0f;
      VrVector3 back = v3(0.0f, -kick * U * std::cos(t.pitch), -kick * U * std::sin(t.pitch));
      wr(t.gun, VrGame::ObjectLocalTranslation, t.gunRest + back);
    }

    if (t.barrels)
      wr(t.barrels, VrGame::ObjectLocalTranslation, t.barrelsRest + v3(0.0f, -t.guns[0].kick * U, 0.0f));

    if (t.mgRing) {
      rotZ(-t.mgYaw, r);
      wr(t.mgRing, VrGame::ObjectLocalRotation, r);
    }

    if (t.mg) {
      rotX(t.mgPitch, r);
      wr(t.mg, VrGame::ObjectLocalRotation, r);
    }

    // (2) the tracks' frames and the road wheels (each side by its own run: a turn on the spot runs them opposite)
    float runs[2] = { f.leftRun, f.rightRun };

    for (int s = 0; s < 2; s++) {
      t.run[s] = std::fmod(t.run[s] + runs[s], m.trackLink);

      if (t.run[s] < 0.0f)
        t.run[s] += m.trackLink;

      float share = t.run[s] / m.trackLink * m.trackSign;
      int frame = int(std::floor((share - std::floor(share)) * TrackFrames)) % TrackFrames;

      if (frame != t.frame[s]) {
        for (int i = 0; i < TrackFrames; i++)
          setCulled(t.tracks[s][i], i != frame);

        t.frame[s] = frame;
      }

      t.spin[s] = std::remainder(t.spin[s] - runs[s] / m.wheelRadius, 6.2831853f);
      rotX(t.spin[s], r);

      for (int w = 0; w < m.wheels && w < 12; w++)
        if (t.wheels[s][w])
          wr(t.wheels[s][w], VrGame::ObjectLocalRotation, r);
    }

    updateNode(f.root);

    // (3) the AA's lock (its driver's aim)
    if (f.model == 2 && driver)
      lockFrame(t, f, in, aim, dt);
    else if (f.model == 2) {
      t.lockTarget = t.lockCandidate = 0;
      t.candCount = 0;
      t.lockHeld = 0.0f;
    }

    // (4) the weapons (the world of the nodes now up to date); the reloads run on with nobody pulling
    fireGun(t, f.model, 0, m.main, f.model == 1 ? t.gun : t.barrels, driver && in.triggerRight, dt, f);
    fireGun(t, f.model, 1, m.second, t.gun, driver && in.triggerLeft, dt, f);
    fireGun(t, f.model, 2, m.gunner, t.mg, gunner && in.triggerRight, dt, f);

    // (5) the HUD, the sounds, the rounds in flight
    hudFrame(t, f.model, f, in, aim, dt);
    soundsFrame(t, f.model, f);

    bool flying = false;
    {
      std::lock_guard<std::mutex> lock(g_flyLock);

      for (const Flying& fl : g_flying)
        flying = flying || fl.live;

      // 06/12 (combate): a stuck round still watched (read only) keeps the main-loop look going
      for (const StuckWatch& w : g_stuckWatch)
        flying = flying || w.on;
    }

    if (flying && !g_steerQueued.exchange(true))
      vrNvseRunOnMainLoop([] { steerOnMainLoop(); }, "a tank's rounds in flight");

    t.logIn -= dt;

    if (g_diag && f.seated && t.logIn <= 0.0f) {
      t.logIn = 2.0f;
      VrHeadAngles a = vrComputeAimAngles(aim);
      uint32_t made;
      {
        std::lock_guard<std::mutex> lock(g_shotLock);
        made = g_made;
      }
      Logger::info(str::format("VR: Own tank: the ", m.name, ", seat ", f.seat, ": the aim heading ", a.yaw / D2R, " pitch ", a.pitch / D2R,
        " deg; the turret ", t.yaw / D2R, " deg off the hull, the gun ", t.pitch / D2R, m.hasGunner ? str::format("; the roof gun ", t.mgYaw / D2R, " / ", t.mgPitch / D2R) : std::string(),
        "; rounds ", t.guns[0].left, t.guns[0].reloadLeft > 0.0f ? " (reloading)" : "", " / ", t.guns[1].left, " / ", t.guns[2].left,
        "; shots asked ", g_askedTotal, ", made ", made, "; the tracks' frames ", t.frame[0], " ", t.frame[1], "; ", f.speed * 3.6f, " km/h, HP ",
        f.hpShare * 100.0f, " %", f.model == 2 ? str::format("; lock ", t.lockTarget ? "ON" : t.lockCandidate ? "tracking" : "none") : std::string(),
        (setting(0) == 2 || setting(0) == 3) && f.seat == 0 ? str::format("; the view's base ", t.viewYaw / D2R, " deg off the hull (the stick; turned ", t.viewTurns / D2R,
          " deg in all), the stick's raise ", t.stickPitch / D2R, " deg, the turret ", std::remainder(t.yaw - t.viewYaw, 6.2831853f) / D2R, " deg off the view (the head's part)") : std::string(),
        t.aimValid ? str::format("; the aim point ", vrLength(t.aimPoint - t.aimFrom) / U, " m out", t.aimHit ? str::format(" (layer ", t.aimLayer, ")") : std::string(" (nothing met)"),
          ", the barrel ", degreesBetween(worldForward(f.model == 1 ? t.gun : t.barrels, f.forward), unit(t.aimPoint - worldPos(f.model == 1 ? t.gun : t.barrels), aim)),
          " degrees off it") : std::string()));
    }
  }


  float vrOwnTankViewYaw(uint32_t model) {
    return model >= 1 && model <= 2 && g_on ? g_tanks[model].viewYaw : 0.0f;
  }


  float vrOwnTankTurretYaw(uint32_t model) {
    return model >= 1 && model <= 2 ? g_tanks[model].yaw : 0.0f;
  }


  void vrOwnTankForget(uint32_t model) {
    if (model >= 1 && model <= 2) {
      float yaw = g_tanks[model].yaw;
      hudRelease(g_tanks[model].hud);
      g_tanks[model] = Tank();
      g_tanks[model].yaw = yaw;
      g_tanks[model].viewYaw = yaw;
    }
  }


  bool vrOwnTankShot(void* weapon, float& x, float& y, float& z, float& heading, float& pitch, float& spreadHeading, float& spreadPitch) {
    if (!weapon || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon) + VrGame::FormId, 4))
      return false;

    uint32_t form = rd<uint32_t>(reinterpret_cast<uintptr_t>(weapon), VrGame::FormId);

    if (form != FormMissileLauncher && form != FormMinigun && form != FormGrenadeLauncher)
      return false;

    Pending got;
    {
      std::lock_guard<std::mutex> lock(g_shotLock);
      auto now = std::chrono::steady_clock::now();
      Pending* best = nullptr;

      for (Pending& p : g_pending)
        if (!p.used && p.form == form && std::chrono::duration<float>(now - p.at).count() <= 0.3f && (!best || p.at < best->at))
          best = &p;

      if (!best)
        return false;

      best->used = true;
      got = *best;
      g_made++;
    }

    g_lastMatched = got;
    g_lastValid = true;
    VrHeadAngles aim = vrComputeAimAngles(got.way);

    if (g_madeLogs < 30) {
      g_madeLogs++;
      Logger::info(str::format("VR: Own tank: shot (form ", std::hex, form, std::dec, ") moved to the muzzle: from ", x, " ", y, " ", z, " to ", got.from.x, " ",
        got.from.y, " ", got.from.z, ", heading ", heading, " -> ", aim.yaw, ", pitch ", pitch, " -> ", aim.pitch, " (radians)", got.exact ? ", no spread" : ""));
    }

    x = got.from.x;
    y = got.from.y;
    z = got.from.z;
    heading = aim.yaw;
    pitch = aim.pitch;

    // 05/12 D: no game spread on any of the tanks' rounds (the twin guns and the machine gun too: they go onto the aim point); the spread
    // taken away logged for the first ones
    if (g_spreadLogs < 20 && (spreadHeading != 0.0f || spreadPitch != 0.0f)) {
      g_spreadLogs++;
      Logger::info(str::format("VR: Own tank: shot #", got.shotNo, " (form ", std::hex, form, std::dec, "): the game's spread taken away: ", spreadHeading / D2R, " / ",
        spreadPitch / D2R, " degrees"));
    }

    spreadHeading = spreadPitch = 0.0f;
    return true;
  }


  void vrOwnTankShotMade(void* form, void* made) {
    if (!g_lastValid)
      return;

    g_lastValid = false;
    const Pending shot = g_lastMatched;
    auto p = reinterpret_cast<uintptr_t>(made);
    auto pf = reinterpret_cast<uintptr_t>(form);

    // 05/12 E: every round of ours remembered (its own box never takes it as damage)
    if (p) {
      OwnRound& r = g_ownRounds[g_ownNext++ % std::size(g_ownRounds)];
      r.kind = shot.form == FormGrenadeLauncher ? 1u : shot.form == FormMissileLauncher ? 2u : 0u;
      r.made = p;
    }

    // 05/12 E: the game's own blast of this round as it is (its projectile form's explosion: force, damage, radius) and its gravity, once
    if (pf && shot.form != FormMinigun && !g_blastFormSaid[shot.form == FormGrenadeLauncher ? 0 : 1] && VrGameMemory::readable(pf + 0x88, 4)) {
      g_blastFormSaid[shot.form == FormGrenadeLauncher ? 0 : 1] = true;
      uintptr_t ex = rd<uintptr_t>(pf, 0x84);
      bool exOk = ex && VrGameMemory::readable(ex + 0x80, 4);

      if (exOk) {
        g_gameBlastDamage[shot.form == FormGrenadeLauncher ? 0 : 1] = rd<float>(ex, 0x78);
        g_gameBlastRadius[shot.form == FormGrenadeLauncher ? 0 : 1] = rd<float>(ex, 0x7C) / U;
      }
      Logger::info(str::format("VR: Own tank: the ", shot.form == FormGrenadeLauncher ? "cannon's shell" : "missile", " (projectile form ", std::hex, rd<uint32_t>(pf, VrGame::FormId),
        ") as the game has it: gravity ", rd<float>(pf, 0x64), ", speed ", rd<float>(pf, 0x68) / U, " m/s, its explosion ", exOk ? str::format("form ", rd<uint32_t>(ex, VrGame::FormId),
        std::dec, ": force ", rd<float>(ex, 0x74), ", damage ", rd<float>(ex, 0x78), ", radius ", rd<float>(ex, 0x7C) / U, " m") : std::string("NOT read"), std::dec,
        "; ours on top: the shell ", g_shellBlastRadius, " m / ", g_shellBlastDamage, " HP, the missile ", g_missileBlastRadius, " m / ", g_missileBlastDamage, " HP"));
    }

    if (!p || !pf || !VrGameMemory::readable(p + 0xD4, 4) || !VrGameMemory::readable(pf + 0x68, 4))
      return;

    // 05/12 D: a measured machine-gun round kept (its speed and reach the game's own)
    if (shot.form == FormMinigun) {
      if (shot.track) {
        std::lock_guard<std::mutex> lock(g_flyLock);
        Flying& fl = g_flying[g_flyingNext++ % std::size(g_flying)];
        fl = Flying();
        fl.made = p;
        fl.id = rd<uint32_t>(p, VrGame::FormId);
        fl.way = fl.way0 = shot.way;
        fl.last = fl.prev = fl.from = shot.from;
        fl.aim = shot.aim;
        fl.shotNo = shot.shotNo;
        fl.converged = shot.converged;
        fl.at = fl.saidAt = fl.steerAt = fl.prevAt = fl.movedAt = clockNow();
        fl.what = "a machine-gun round";
        fl.type = rd<uint8_t>(p, VrGame::FormType);
        fl.live = fl.id != 0;
      }

      return;
    }

    // the projectile's own speed multiplier (+0xD0, Projectile::GetSpeed: power x form speed x it) and reach (+0xD4), as the helicopters'
    const float mult = rd<float>(p, 0xD0), speed = rd<float>(pf, 0x68);
    const char* what = shot.form == FormGrenadeLauncher ? "the cannon's shell" : "a missile";
    float target = (shot.form == FormGrenadeLauncher ? ShellSpeed : MissileSpeed) * U;
    float cap = shot.form == FormMissileLauncher ? missileSpeedCap() : 0.0f;

    if (cap > 0.0f && target > cap)
      target = std::max(speed, cap);

    if (mult > 0.25f && mult < 4.0f && speed > 1.0f) {
      const float want = mult * target / speed;
      vrCrashProjectileWrite("tank round made (+0xD0 speed)", p, rd<uint32_t>(p, VrGame::FormId));   // 06/12 crash 0x9D80E5 diag
      wr<float>(p, 0xD0, want);

      if (g_madeLogs < 40) {
        g_madeLogs++;
        Logger::info(str::format("VR: Own tank: ", what, " made: ", speed * mult / U, " -> ", speed * want / U, " m/s", cap > 0.0f && target <= cap + 1.0f
          ? " (a missile kept under its update's setting)" : ""));
      }
    }

    const float reach = 3000.0f * U;
    wr<float>(p, 0xD4, reach);
    // kept: a locked missile to steer; the first shells / missiles measured
    bool steer = shot.form == FormMissileLauncher && shot.target && g_homing;

    // 05/12 D: every shell and missile kept and measured to its end
    {
      std::lock_guard<std::mutex> lock(g_flyLock);
      Flying& fl = g_flying[g_flyingNext++ % std::size(g_flying)];
      fl = Flying();
      fl.made = p;
      fl.id = rd<uint32_t>(p, VrGame::FormId);
      fl.target = shot.target;
      fl.targetForm = shot.targetForm;
      fl.way = fl.way0 = shot.way;
      fl.last = fl.prev = fl.from = shot.from;
      fl.aim = shot.aim;
      fl.shotNo = shot.shotNo;
      fl.converged = shot.converged;
      fl.shell = shot.form == FormGrenadeLauncher;
      fl.targetKind = shot.targetKind;
      fl.at = fl.saidAt = fl.steerAt = fl.prevAt = fl.movedAt = clockNow();
      fl.steer = steer;
      fl.what = steer ? "a locked missile" : what;
      fl.type = rd<uint8_t>(p, VrGame::FormType);
      fl.live = fl.id != 0;
    }
  }


  void vrOwnTankConfigureRightStick(int mode, int blastRadius, int blastDamage) {
    g_rightStick = std::clamp(mode, 0, 2);
    g_blastRadiusRow = std::clamp(blastRadius, 4, 40);
    g_blastDamageRow = std::clamp(blastDamage, 50, 3000);
    const char* modes[3] = { "turns the TANK (its hull, at its turn rate; the view rides it, the turret keeps the head's aim)", "turns only the view and the turret",
                             "does nothing" };
    Logger::info(str::format("VR: Own tank: the right stick ", modes[g_rightStick], " (d3d9.vrOwnTankRightStick / 'Tanques: analogico direito'); the left stick drives ",
      g_rightStick == 0 ? "forward / back, its X turning too (classic) while the right stick turns the hull" : "as set (d3d9.vrOwnTankStickMode)",
      "; the shell's blast ", g_blastRadiusRow, " m / ", g_blastDamageRow, " HP (full within a third), the missile's ", float(g_blastRadiusRow) * g_missileBlastRadius / std::max(1.0f, g_shellBlastRadius),
      " m / ", float(g_blastDamageRow) * g_missileBlastDamage / std::max(1.0f, g_shellBlastDamage), " HP (d3d9.vrOwnTankBlastRadius / BlastDamage / the menu)"));
  }


  int32_t vrOwnTankRightStickMode() {
    return setting(12);
  }


  void vrOwnTankConfigureStick(int degreesPerSecond) {
    g_stickSpeed = std::clamp(degreesPerSecond, 10, 240);
    Logger::info(str::format("VR: Own tank: the right stick turns the view and the turret at ", g_stickSpeed, " deg/s (d3d9.vrOwnTankStickSpeed / 'Tanques: velocidade do analogico'; ",
      "by 30-degree steps when the player's turning is by steps); 'Tanques: mira' 2 (the default) = the stick + the head"));
  }


  void vrOwnTankConfigureAim(bool hideBody, int fireAligned, float shellDrop) {
    g_hideBody = hideBody;
    g_fireAligned = std::clamp(fireAligned, 0, 1);
    g_shellDrop = std::isfinite(shellDrop) ? std::clamp(shellDrop, 0.0f, 5.0f) : 1.5f;
    Logger::info(str::format("VR: Own tank: the aim POINT = what the gaze's ray meets (else 600 m out); the turret and gun laid onto it, each round from its muzzle onto it, "
      "no spread; the cannon raised for its shell's fall of ", g_shellDrop, " g (d3d9.vrOwnTankShellDrop; 0 straight); firing ",
      g_fireAligned ? "only with the barrel within 1.5 degrees of the aim point" : "always", " (d3d9.vrOwnTankFireAligned / 'Tanques: atirar'); our body ",
      hideBody ? "HIDDEN" : "drawn", " in the tanks (d3d9.vrOwnTankHideBody / 'Tanques: esconder o corpo')"));
  }


  bool vrOwnTankBodyHidden() {
    bool seated = clockNow() - g_seatSeenAt.load() < 0.3;
    bool hide = g_on && seated && setting(10) != 0;
    // the game's first-person model (the arms, the weapon, the Pip-Boy): culled with the body, shown while a menu (the Pip-Boy) is open
    bool menu = VrGameMemory::readable(VrGame::MenuMode, 1) && *reinterpret_cast<const uint8_t*>(VrGame::MenuMode) != 0;
    bool cull = hide && !menu;
    uintptr_t pc = player();
    uintptr_t fp = pc && VrGameMemory::readable(pc + VrGame::PlayerFirstPersonRoot, 4) ? rd<uintptr_t>(pc, VrGame::PlayerFirstPersonRoot) : 0;

    if (g_fpCulled && g_fpCulled != fp)
      g_fpCulled = 0;   // a new model (a load): nothing of ours on it

    if (fp && VrGameMemory::readable(fp + VrGame::ObjectFlags, 4)) {
      uint32_t flags = rd<uint32_t>(fp, VrGame::ObjectFlags);

      if (cull && !(flags & VrGame::ObjectFlagAppCulled)) {
        wr<uint32_t>(fp, VrGame::ObjectFlags, flags | VrGame::ObjectFlagAppCulled);

        if (!g_fpCulled)
          Logger::info("VR: Own tank: the first-person arms and weapon HIDDEN in the tank (d3d9.vrOwnTankHideBody)");

        g_fpCulled = fp;
      } else if (!cull && g_fpCulled == fp) {
        wr<uint32_t>(fp, VrGame::ObjectFlags, flags & ~VrGame::ObjectFlagAppCulled);
        g_fpCulled = 0;
        Logger::info(menu && hide ? "VR: Own tank: the first-person arms shown for the menu (the Pip-Boy)" : "VR: Own tank: the first-person arms and weapon shown again");
      }
    }

    if (hide != g_hiddenSaid) {
      g_hiddenSaid = hide;
      Logger::info(hide ? "VR: Own tank: our body NOT drawn while seated in the tank, in both views (d3d9.vrOwnTankHideBody / 'Tanques: esconder o corpo')"
                        : "VR: Own tank: our body drawn again (out of the tank)");
    }

    return hide;
  }


  bool vrOwnTankOwnRound(void* projectile) {
    return ownRound(reinterpret_cast<uintptr_t>(projectile));
  }


  float vrOwnTankDirectHit(void* projectile) {
    auto p = reinterpret_cast<uintptr_t>(projectile);

    for (const OwnRound& r : g_ownRounds)
      if (p && r.made.load() == p)
        return r.kind.load() == 1 ? ShellDirectHit : r.kind.load() == 2 ? MissileDirectHit : 8.0f;

    return 8.0f;
  }


  void vrOwnTankConfigureBlast(float shellRadius, float shellDamage, float missileRadius, float missileDamage) {
    g_shellBlastRadius = std::clamp(shellRadius, 0.0f, 30.0f);
    g_shellBlastDamage = std::clamp(shellDamage, 0.0f, 5000.0f);
    g_missileBlastRadius = std::clamp(missileRadius, 0.0f, 30.0f);
    g_missileBlastDamage = std::clamp(missileDamage, 0.0f, 5000.0f);
    Logger::info(str::format("VR: Own tank: our blast where a round goes off (on top of the game's explosion): the cannon's shell ", g_shellBlastRadius, " m, ", g_shellBlastDamage,
      " HP at its middle (d3d9.vrOwnTankShellBlastRadius / Damage), a missile ", g_missileBlastRadius, " m, ", g_missileBlastDamage, " HP (d3d9.vrOwnTankMissileBlastRadius / Damage); ",
      "a quarter of it at the edge, behind cover nothing, never the player / the crew / our tank; a direct hit on another of our cars ", ShellDirectHit, " / ", MissileDirectHit, " HP"));
  }


  double vrOwnTankViewTurns() {
    return g_viewTurnSum;
  }


  // 06/12: main-menu frames (vr_own_car's vrOwnCarPrecompileMenuFrame): the shot scripts, then the lock's message; false when all done
  bool vrOwnTankPrecompileStep() {
    // 06/12 (the 052325 log: 'the HUD read and hung (hidden) AHEAD ... in 79.3492 ms', an 80 ms hitch in play after a call: the HUD's NIF and its
    // 25 textures read then): both HUDs read on main-menu frames and HELD (the model loader keeps them cached; the clone in play is quick)
    static void* held[3] = { };
    static int heldNext = 1;

    if (heldNext <= 2) {
      int i = heldNext++;
      void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, 4) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
      auto from = std::chrono::steady_clock::now();
      void* model = loader ? reinterpret_cast<LoadModelFn>(VrGame::ModelLoaderLoadFile)(loader, Models[i].hud, 0, 1, 0, 0, 0) : nullptr;

      if (model)
        vrNodeAssign(&held[i], model);

      Logger::info(str::format("VR: Main menu warm-up: the ", Models[i].name, "'s HUD ", model ? "read and held" : "NOT read", " (", Models[i].hud, ") in ",
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count(), " ms"));
      return true;
    }

    if (!g_fireTried) {
      fireScript(0);
      return true;
    }

    if (!g_lockSayTried) {
      Tank none;
      sayLock(none);
      return true;
    }

    return false;
  }


  bool vrOwnTankBodyHiddenNow() {
    return g_hiddenSaid;
  }


  bool vrOwnTankSeatedNow() {
    return g_on && clockNow() - g_seatSeenAt.load() < 0.3;
  }


  void vrOwnTankProjectileHit(void* projectile, void* collidee, const VrVector3* at, uintptr_t collidable, uint32_t layer, bool ownBox) {
    if (!projectile)
      return;

    auto p = reinterpret_cast<uintptr_t>(projectile);

    if (ownBox && ownRound(p)) {
      uint32_t n = ++g_selfHits;

      if (n <= 20 || n % 50 == 0)
        Logger::warn(str::format("VR: Own tank: one of OUR OWN rounds met OUR OWN box (layer ", layer, at ? str::format(", at ", at->x, " ", at->y, " ", at->z) : std::string(),
          "): no damage taken from it (#", n, ")"));
    }

    std::lock_guard<std::mutex> lock(g_flyLock);

    for (Flying& fl : g_flying) {
      if (!fl.live || fl.made != p || fl.impact)
        continue;

      auto who = reinterpret_cast<uintptr_t>(collidee);
      fl.impact = true;
      fl.impactAt = at ? *at : fl.prev;
      fl.impactForm = who && VrGameMemory::readable(who + VrGame::FormId, 4) ? rd<uint32_t>(who, VrGame::FormId) : 0;
      fl.impactType = who && VrGameMemory::readable(who + 4, 1) ? rd<uint8_t>(who, 0x04) : 0;
      fl.impactLayer = layer;
      fl.impactOwnBox = ownBox;
      (void) collidable;
      break;
    }
  }


  bool vrOwnTankHaptics(float amp[2], float& seconds) {
    if (!g_hapticNew)
      return false;

    g_hapticNew = false;
    amp[0] = amp[1] = g_hapticAmp;
    seconds = g_hapticLeft;
    g_hapticAmp = 0.0f;
    g_hapticLeft = 0.0f;
    return true;
  }

}
