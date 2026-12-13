#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_stats.h"   // 05/12 round 11 (perf-0512)
#include "vr_aircraft.h"
#include "vr_audio_device.h"
#include "vr_crash_log.h"
#include "vr_net.h"
#include "vr_nvcoop_bridge.h"
#include "vr_xre_text.h"
#include "vr_cabin_panel.h"
#include "vr_cabin_map_anim.h"
#include "vr_cabin_screens.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_options_menu.h"
#include "vr_body.h"
#include "vr_weapon_hand.h"
#include "vr_plane_physics.h"
#include "vr_jet.h"   // 05/12: the personal VTOL jet (model 14)
#include <atomic>
#include "vr_own_car.h"   // 05/12 guns: vrOwnCarBlast (the shared blast)

namespace dxvk {
  // 17/11: our Vertibird call landed (since its last reset)
  static bool g_xreCallLanded = false;
}

namespace dxvk {

  namespace {

    // The reference's base form and its form ID, the player's parent cell and the cell's references (a list of
    // { reference, next } kept in the cell), a form's type
    constexpr uintptr_t RefBaseForm    = 0x20;
    constexpr uintptr_t RefParentCell  = 0x40;
    constexpr uintptr_t CellObjectList = 0xAC;
    constexpr uintptr_t FormTypeAt     = 0x04;
    constexpr uint8_t   TypeCell       = 0x39;
    constexpr uint8_t   TypeActivator  = 0x15;

    // The flight mods' aircraft: their plugins' activator 0x000800, its model's nodes
    constexpr uint32_t  AircraftBaseId = 0x000800;

    struct AircraftNodes {
      VrAircraft::Kind kind;
      const char* name;
      const char* pilot;
      const char* chase;
      const char* roll;
    };

    constexpr AircraftNodes Aircraft[] = {
      { VrAircraft::Kind::P51,    "P-51",   "P51PilotCamera",    "P51ChaseCamera",    "P51Roll"    },
      { VrAircraft::Kind::Bronco, "Bronco", "BroncoPilotCamera", "BroncoChaseCamera", "BroncoRoll" },
    };

    // On its camera node within this (game units) and what the node moved since the last frame, this many frames
    // running, the player pilots it; not seen there this many frames, he left
    constexpr float    OnNode       = 12.0f;
    constexpr float    OnNodeMoved  = 1.5f;
    constexpr uint32_t OnFrames     = 4;
    constexpr uint32_t OffFrames    = 8;
    constexpr float    ScanEvery    = 0.5f;
    constexpr uint32_t MaxReferences = 20000;
    constexpr uint32_t ModelDepth   = 12;

    // The layer's chase view: this far behind the aircraft along its way and this far up (game units, as the mods'
    // chase camera), its heading eased this much (s)
    constexpr float    ChaseBack    = 1020.0f;
    constexpr float    ChaseUp      = 290.0f;
    constexpr float    ChaseEase    = 0.25f;

    // The P-51's pilot's eyes in its model (units, +X right, +Y forward, +Z up): under its canopy (8 to 50 up, -96
    // to 45 along), its camera node being above it
    constexpr VrVector3 P51Eyes     = { 0.0f, -20.0f, 44.0f };

    using Get3DFn = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);

    template<typename T>
    T readField(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    VrVector3 worldTranslation(uintptr_t node) {
      return readField<VrVector3>(node, VrGame::ObjectWorldTranslation);
    }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? readField<uintptr_t>(VrGame::Player, 0) : 0;
    }

    // 26/10: whether an address is in code (the game's, or a plugin's that took the function over)
    bool isCode(uintptr_t address) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!address || !VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT)
        return false;

      return info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
    }

    // 05/12 C (the 18:40:35 crash, crash-eip-na-pilha-0512.md: XRE deleted its references after the crash, our stored cockpit pointer
    // stayed, its freed memory's 'table of functions' sent a call into the middle of the exe): a stored reference is believed only if the
    // game still has it under its form ID (LookupFormByID gives the same pointer back) and its type is a reference's
    bool refStillLive(uintptr_t reference) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      static uint32_t refusals = 0;

      if (!reference || !VrGameMemory::readable(reference, 0x10))
        return false;

      if (!usable)
        return true;

      const uint8_t type = readField<uint8_t>(reference, VrGame::FormType);
      const uint32_t id = readField<uint32_t>(reference, VrGame::FormId);
      const bool typeOk = type >= 0x3A && type <= 0x45;   // REFR, ACHR, ACRE and the projectiles' references
      const uintptr_t back = typeOk && id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id)) : 0;

      if (typeOk && back == reference)
        return true;

      if (refusals < 12 && ++refusals)
        Logger::warn(str::format("VR: Aircraft: a stored reference refused (no longer the game's): 0x", std::hex, reference, " form ID 0x", id,
          " type 0x", uint32_t(type), ", the game's form under that ID 0x", back, std::dec, ", asked from 0x", std::hex,
          reinterpret_cast<uintptr_t>(__builtin_return_address(0)), std::dec));

      return false;
    }

    // Its model, none for a reference the game let go (26/10: its table of functions gone, it crashed here)
    uintptr_t reference3D(uintptr_t reference) {
      if (!reference || !VrGameMemory::readable(reference, sizeof(uintptr_t)) || !refStillLive(reference))
        return 0;

      auto vtable = readField<uintptr_t>(reference, 0);

      if (!vtable || !VrGameMemory::readable(vtable + VrGame::RefGet3DSlot, sizeof(uintptr_t)))
        return 0;

      uintptr_t get3D = readField<uintptr_t>(vtable, VrGame::RefGet3DSlot);
      return isCode(get3D) ? reinterpret_cast<Get3DFn>(get3D)(reference, nullptr) : 0;
    }

    // 08/11 (user: the XRE Vertibird flown in VR): XRocket.esp has no camera nodes: the player's place and look are set by
    // its script every frame. Its globals tell where he is (their form ids in the plugin); the player's look is the
    // aircraft's, its cockpit's middle this many units over his feet (its RPZBias)
    constexpr uint32_t XreFlight   = 0x00B9E7;
    constexpr uint32_t XreInCockpit = 0x010571;
    constexpr uint32_t XreEyeBias  = 0x00B986;
    constexpr uint32_t XreFloorDist = 0x00B9AC;
    constexpr uint32_t XreLanding  = 0x00F96A;
    constexpr uint32_t XreManual   = 0x00B9E9;
    constexpr uint32_t XreShutDown = 0x00B9F2;
    // 08/11 (user: "going in at once, no loading"; "getting out, the old design shows"): how it starts and how it stops
    constexpr uint32_t XreStartup  = 0x00B9E8;
    constexpr uint32_t XreHideBird = 0x00B9EC;
    constexpr uint32_t XreSpawnRefs = 0x00B9EE;
    constexpr uint32_t XreHelperQuest = 0x016E78;
    constexpr uint32_t XreFadeInLow = 0x01448D;
    constexpr uint32_t XreCollision = 0x00B9F7;
    constexpr uint32_t XreMaxAmmoMult = 0x016BD6;
    // What its panel shows
    constexpr uint32_t XreAccel    = 0x00B977;
    constexpr uint32_t XreAccelMax = 0x00B978;
    constexpr uint32_t XreHealth   = 0x00BA0E;
    constexpr uint32_t XreSkipColCheck = 0x00BA06;
    constexpr uint32_t XreHealthBase = 0x00BA07;
    constexpr uint32_t XreFuel     = 0x00BCF7;
    constexpr uint32_t XreFuelBase = 0x00BCF6;
    constexpr uint32_t XreWeapon   = 0x00B9F4;
    constexpr uint32_t XreLight    = 0x00B9EB;
    constexpr uint32_t XreAmmoGone = 0x013C2A;
    // What keeps its nose within 25 degrees up and 45 down, and what turns its tilt into going forward
    constexpr uint32_t XreTiltMax  = 0x00B9A4;
    constexpr uint32_t XreMaxAng   = 0x00BA01;
    constexpr uint32_t XreMinAng   = 0x00BA02;
    constexpr uint32_t XreCrashing = 0x00F969;
    constexpr uint32_t XreDestruct = 0x011515;
    // Its quests, for the variables of their scripts
    constexpr uint32_t XreQuest    = 0x010245;
    constexpr uint32_t XreQuest2   = 0x00F965;
    // Its form lists: what it places for a flight, and the forms of those made for the cockpit's size; the cockpit's form
    constexpr uint32_t XreDelRefs  = 0x00BD17;
    constexpr uint32_t XreBaseScale = 0x00BD12;
    constexpr uint32_t XreCockpitBase = 0x00EA4C;
    constexpr uintptr_t GlobalValue = 0x24;
    constexpr uintptr_t FormListItems = 0x18;
    constexpr uintptr_t RefScale    = 0x3C;

    // The plugin's load index: -1 not looked for yet, -2 not loaded
    int32_t g_xreIndex = -1;

    float xreGlobal(uint32_t id, float otherwise) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      if (!usable || g_xreIndex < 0)
        return otherwise;

      auto form = reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)((uint32_t(g_xreIndex) << 24) | id));

      if (!form || !VrGameMemory::readable(form, GlobalValue + sizeof(float)))
        return otherwise;

      return readField<float>(form, GlobalValue);
    }

    // 20/11 (user: the Gazelle helicopter as a Vertibird model): its eyes 106.5 units over its skids (exported), the Alouette II's
    // (model 9, 21/11) 113.66
    const VrVector3 XreHeliSeat = { 0.0f, -13.3f, -51.1f };   // its seat's pan under the eyes, its back behind them (both exported so)

    // 05/12 (the personal helicopters, 12 the Little Bird and 13 the Apache: models from another game, on the user's PC only, in MO2's
    // 'FNVVR Helis PESSOAL (NAO PUBLICAR)'; never packaged): d3d9.vrHeliProfiles (their own flight feel), d3d9.vrHeliStickAnim (their
    // cyclic / collective follow the sticks, the Apache's turret the sight), d3d9.vrHeliPersonalSeatBack (m the model is drawn back)
    bool  g_heliProfiles = true;
    bool  g_heliStickAnim = true;
    float g_heliPersonalBack = 0.25f;
    float g_heliStickNow[4] = { };            // pitch, yaw, roll, lift as the sticks give them (-1..1)
    VrVector3 g_heliTurretAim = { };          // the Apache's sight from its turret's pivot, on its axes (right, nose, up)
    int   g_heliTurretAimFrames = 0;          // > 0: aimed lately
    float g_heliTurretYaw = 0.0f, g_heliTurretPitch = 0.0f;

    // 05/12 build A (the user: "all of Forefront's helicopters' physics, the way of flying"): the personal 12/13's own force model
    // (d3d9.vrHeliFlightModel 1, the VR menu's row), the stick in the hands (d3d9.vrHeliStickFlying), its assists, the sticks' feel
    int   g_heliFlightKey = 1;
    bool  g_heliStickFlyingKey = true;
    float g_heliAssist = 1.0f;          // d3d9.vrHeliAssist: the bank's coordinated turn (0 off .. 1); 05/12 A2: no levelling any more
    int   g_heliAutoLevelKey = 0;       // 05/12 A2: d3d9.vrHeliAutoLevel / the VR menu: levelling with the stick let go, 0 off, 1 slow, 2 fast

    // 05/12 A2: deg/s of the levelling with the stick let go (0 = the attitude held, as in the game)
    float heliAutoLevelRate() {
      int32_t c = vrOptionsHeliChoice(4);
      int32_t level = c >= 0 ? c : g_heliAutoLevelKey;
      return level == 2 ? 35.0f : level == 1 ? 12.0f : 0.0f;
    }
    float g_heliHoverComp = 0.8f;       // d3d9.vrHeliHoverComp: the thrust grown with the tilt (1 = height kept tilted, 0 = none)
    int   g_heliSensKey = 100;          // d3d9.vrHeliStickSensitivity (%), the helicopters 8-13
    bool  g_heliInvertKey = false;      // d3d9.vrHeliInvertPitch
    bool  g_heliPin[2] = { };           // a hand (0 left, 1 right) on the collective / the cyclic: drawn there
    VrVector3 g_heliPinAt[2] = { };
    bool  g_heliHeld[2] = { };

    // The force model per model. Matched to the game's readable data (HelicopterSettings: Little Bird 700 / Apache 1200 [mass, read as],
    // their rate triples 4/3/6 and 4/4/4 [pitch/roll/yaw, read as], gravity 9.81) and the prefabs (rotor radius 5.44 / 7.0 m); the rest
    // (top speeds, climb, tilt, the collective's reach, easing, levelling) ESTIMATED, tuned by the user's flights (the 5 s log line)
    struct HeliForces { float pitchRate, rollRate, yawRate, ease, levelRate, collective, tilt, topSpeed, climb, rotorRadius, mass; };

    HeliForces heliForces(uint32_t m) {
      if (m == 13)   // the Apache: heavier, all three rates alike (4/4/4)
        return { 45.0f, 45.0f, 45.0f, 2.0f, 25.0f, 0.55f, 30.0f, 50.0f, 8.0f, 7.0f, 1200.0f };
      return { 52.0f, 39.0f, 78.0f, 3.0f, 30.0f, 0.70f, 35.0f, 55.0f, 10.0f, 5.44f, 700.0f };   // the Little Bird: 4/3/6 (x13 deg/s)
    }

    bool heliForceModel(uint32_t m) {
      if (m != 12 && m != 13)
        return false;

      int32_t c = vrOptionsHeliChoice(0);
      return (c >= 0 ? c : g_heliFlightKey) == 1;
    }

    bool heliStickFlyingOn() {
      int32_t c = vrOptionsHeliChoice(1);
      return c >= 0 ? c == 1 : g_heliStickFlyingKey;
    }

    // 05/12 build B (the user: "their REAL weapons"): the loadouts as in the game, with the numbers its WeaponData objects hold (read from
    // its data files: LittleBird_Minigun_data, AttackHelicopter_ChainGun_data, AttackHelicopter_RocketLauncher_data, VehicleFlareGun; the
    // NUMBERS are read, what each one MEANS is our reading: rounds a minute, heat a shot, magazine, reload s) on XRE's own guns (its 20 mm
    // Gatling = the minigun / the chin cannon, its 70 mm = the rockets): the rate, damage and speed of the rounds stay XRE's
    struct HeliGun { const char* name; int xreWeapon; float rpm, heatPerShot, coolPerSec, overheatSeconds; int magazine; float reload; int own; };
    const HeliGun LittleBirdMinigun = { "MINIGUN", 2, 750.0f, 0.07f, 0.5f, 2.0f, 0, 0.0f, 0 };     // read: 750 rpm, 0.07, 2 (s); cooling 0.5/s read as
    const HeliGun ApacheCannon      = { "CANHAO", 2, 600.0f, 0.0f, 0.0f, 0.0f, 30, 2.0f, 1 };      // read: 600 rpm, no heat, 30, 2 (s)
    const HeliGun ApacheRockets     = { "FOGUETES", 1, 350.0f, 0.0f, 0.0f, 0.0f, 8, 8.0f, 2 };     // read: 350 rpm, 8 a load, 8 (s)

    // 05/12 B2 (the user: "their REAL shots"; log 051757: XRE's 20 mm made 454 a minute against the game's 750): our OWN rounds
    // (d3d9.vrHeliOwnShots): the game's rate, speed and spread, made by the player's FireWeapon of a FalloutNV.esm weapon (as our door
    // gun) from XRE's gun place (clear of its unseen Vertibird) to the sight's point; XRE's fire key never pressed. The rounds' damage and
    // explosions are those weapons' (FNV's numbers, not the game's): the minigun (5 mm), the Anti-Materiel rifle (.50) for the Apache's
    // cannon, the missile launcher for its rockets (d3d9.vrHeliMinigunForm / vrHeliCannonForm / vrHeliRocketForm)
    bool     g_heliOwnShots = true;
    uint32_t g_heliOwnForm[3] = { 0x0000433Fu, 0x0008F21Cu, 0x00004340u };
    const float HeliSpread[3] = { 0.025f, 0.025f, 0.1f };   // read (WeaponData), taken as the cone's width in radians
    constexpr float HeliRoundSpeed = 600.0f;               // read (m/s, the three)
    bool     g_heliSounds = true;                           // d3d9.vrHeliSounds: the game's weapon sounds (Sound\fx\FNVVR\HeliPessoal)
    bool     g_heliSoftLandings = true;                     // d3d9.vrHeliSoftLandings
    int      g_heliSlotNow = 0, g_heliModelArmed = -1;
    VrVector3 g_heliXreMuzzle = { };
    bool     g_heliXreMuzzleKnown = false;
    struct HeliOwnShot { uint32_t form = 0; VrVector3 from = { }, way = { }; double at = 0.0; uintptr_t target = 0; uint32_t targetId = 0; };   // 06/12: + the character hit
    // 06/12 (delivery): the shot just placed (vrAircraftHeliOwnShot) for the made hook right after it, in the same call of Create
    struct HeliShotStash { uintptr_t target = 0; uint32_t targetId = 0; double hitAt = 0.0; bool set = false; } g_heliShotStash;
    std::mutex  g_heliOwnLock;
    HeliOwnShot g_heliOwnPending[8];
    uint32_t    g_heliOwnCount = 0, g_heliOwnMade = 0, g_heliOwnAsked = 0;
    float    g_heliSinkRecent = 0.0f, g_heliTiltRecent = 0.0f;   // the touchdowns' rule
    float    g_heliHudHeading = 0.0f, g_heliHudPitch = 0.0f, g_heliHudBank = 0.0f, g_heliHudAlt = 0.0f;
    // 05/12 B3: the rockets' blast as the game's (5 m): MissileExplosion's radius while ours may fly (d3d9.vrHeliRocketBlast / vrHeliRocketRadius)
    bool     g_heliRocketBlast = true;
    float    g_heliRocketRadius = 5.0f;
    double   g_heliBlastUntil = 0.0;
    bool     g_heliBlastSet = false;
    float    g_heliBlastWas = 0.0f;
    constexpr uint32_t MissileExplosionId = 0x0005F9CDu;      // FalloutNV.esm MissileExplosion: force 450, damage 200, radius 1000 (read from the .esm)
    constexpr uintptr_t ExplosionDamage = 0x78, ExplosionRadius = 0x7C;   // BGSExplosion +0x70 pImpactPlacedObject, then Data: force, damage, radius

    uintptr_t heliMissileExplosion() {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      auto form = usable ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(MissileExplosionId)) : 0;
      return form && VrGameMemory::readable(form + ExplosionRadius, 4) ? form : 0;
    }

    // the radius back when no rocket of ours can still be flying (called each frame and at every projectile made)
    void heliBlastTick() {
      if (!g_heliBlastSet)
        return;

      const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();

      if (now < g_heliBlastUntil)
        return;

      if (uintptr_t form = heliMissileExplosion())
        std::memcpy(reinterpret_cast<void*>(form + ExplosionRadius), &g_heliBlastWas, sizeof(float));

      g_heliBlastSet = false;
      Logger::info(str::format("VR: Heli weapons: the missile explosion's radius back to ", g_heliBlastWas / VrGameUnitsPerMetre, " m (no rocket of ours flying)"));
    }
    constexpr float HeliFlareCooldown = 25.0f, HeliFlareGap = 0.2f;   // VehicleFlareGun: 25, 5, 0.2 (read as cooldown s, flares, s apart)
    constexpr int   HeliFlareCount = 5;
    bool  g_heliWeaponsOn = true;       // d3d9.vrHeliWeapons
    bool  g_heliCannonHeadAim = true;   // d3d9.vrHeliCannonHeadAim
    bool  g_heliWeaponHudOn = true;     // d3d9.vrHeliWeaponHud
    uint32_t g_heliRoundsMade[16] = { };   // our gun's rounds made, by XRE weapon (vrAircraftNoteShot)
    VrVector3 g_heliHeadAt = { }, g_heliHeadFwd = { };
    int   g_heliHeadFrames = 0;
    bool  g_heliCannonAiming = false;

    // The handles, units from the exported eye (heli_exportar.py, the prefabs' hand handles): [0] the collective (left hand), [1] the cyclic
    const VrVector3 LittleBirdHandles[2] = { { -23.92f, 17.69f, -46.37f }, { -1.01f, 31.99f, -29.43f } };
    const VrVector3 ApacheHandles[2]     = { { -22.38f, 17.16f, -43.98f }, { 0.30f, 18.83f, -28.43f } };

    // Per model: the share of the Vertibird's pitch / yaw / roll rates, how fast they ease in (1/s), the lift's share and its easing (s)
    struct HeliProfile { float pitch, yaw, roll, ease, lift, liftEase; };

    HeliProfile heliProfile(uint32_t m) {
      if (m < 8)
        return { 1.0f, 1.0f, 1.0f, 5.0f, 1.0f, 0.0f };          // the Vertibird
      if (g_heliProfiles && m == 12)
        return { 0.55f, 0.65f, 0.75f, 3.0f, 0.70f, 0.4f };      // the Little Bird: quick to turn, less abrupt than the small ones (21/11)
      if (g_heliProfiles && m == 13)
        return { 0.45f, 0.45f, 0.65f, 2.0f, 0.60f, 0.6f };      // the Apache: heavier
      return { 0.6f, 0.6f, 1.0f, 3.0f, 0.7f, 0.4f };            // 8-11 (21/11: 60 % pitch / yaw, eased 3/s, lift 70 % over 0.4 s)
    }

    // A local rotation (row-major, as the rotors' turn is written): about Z (twist), then X (forward / back), then Y (to the side)
    void heliSetTurn(uintptr_t node, float aboutX, float aboutY, float aboutZ) {
      const float cx = std::cos(aboutX), sx = std::sin(aboutX), cy = std::cos(aboutY), sy = std::sin(aboutY), cz = std::cos(aboutZ), sz = std::sin(aboutZ);
      const float rx[9] = { 1.0f, 0.0f, 0.0f, 0.0f, cx, -sx, 0.0f, sx, cx };
      const float ry[9] = { cy, 0.0f, sy, 0.0f, 1.0f, 0.0f, -sy, 0.0f, cy };
      const float rz[9] = { cz, -sz, 0.0f, sz, cz, 0.0f, 0.0f, 0.0f, 1.0f };
      float a[9], m[9];

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          a[i * 3 + j] = rx[i * 3] * rz[j] + rx[i * 3 + 1] * rz[3 + j] + rx[i * 3 + 2] * rz[6 + j];

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          m[i * 3 + j] = ry[i * 3] * a[j] + ry[i * 3 + 1] * a[3 + j] + ry[i * 3 + 2] * a[6 + j];

      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), m, sizeof(m));
    }

    float xreModelSizeOf(uint32_t m) {
      return m == 8 ? 1.4f : m == 9 ? 1.2f : m == 10 ? 0.85f : m == 11 ? 1.25f : 1.0f;   // 10: the Trotter Fly (21/11: 1.0 -> 0.85, user: "a bit smaller"); 11: the Shark (22/11: 1.0 -> 1.25, user: "small, my knees in the panel")
    }

    float xreModelSize() {
      return xreModelSizeOf(vrOptionsVertibirdModel());
    }

    // 01/12 (vr_own_car's delivery helicopter): by model, the same numbers
    float xreModelDropOf(uint32_t m) {
      if (m < 8 || m > 14)   // 05/12: 14 the personal VTOL jet
        return 0.0f;

      // 05/12: 12 the Little Bird (its skids), 13 the Apache (its wheels), measured by heli_exportar.py (the eye 0.73 m over the seat)
      float skids = m == 8 ? 106.5f : m == 10 ? 180.94f : m == 11 ? 156.81f : m == 12 ? 133.3f : m == 13 ? 194.4f : m == 14 ? 220.8f : 113.66f;
      float above = -XreHeliSeat.z + xreModelSizeOf(m) * (skids + XreHeliSeat.z);
      return 215.0f - above;
    }

    float xreModelDrop() {
      return xreModelDropOf(vrOptionsVertibirdModel());
    }

    // Where the model's own eye point goes (grown about the seat), from the eyes
    VrVector3 xreModelShiftOf(uint32_t m) {
      // 22/11: the Shark's seat is moved back in its model (0.30 m): the model drawn 0.05 m ahead of the eyes, not 0.45 behind
      VrVector3 back = { 0.0f, m == 11 ? 0.05f * 70.0f : m == 8 || m == 9 || m == 10 ? -0.45f * 70.0f : m == 12 || m == 13 || m == 14 ? -g_heliPersonalBack * 70.0f : 0.0f, 0.0f };   // 05/12: 12/13 d3d9.vrHeliPersonalSeatBack   // 21/11: 0.15 + the body's 0.30   // 21/11: the seat's back behind the body's (0.25, then 0.15)
      return XreHeliSeat * (1.0f - xreModelSizeOf(m)) + back;
    }

    VrVector3 xreModelShift() {
      return xreModelShiftOf(vrOptionsVertibirdModel());
    }

    uintptr_t xreForm(uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      return usable && g_xreIndex >= 0 ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)((uint32_t(g_xreIndex) << 24) | id)) : 0;
    }

    template<typename Visit>
    void xreEachInList(uint32_t id, const Visit& visit) {
      uintptr_t list = xreForm(id);

      if (!list || !VrGameMemory::readable(list, FormListItems + 8))
        return;

      uintptr_t item = readField<uintptr_t>(list, FormListItems);
      uintptr_t next = readField<uintptr_t>(list, FormListItems + 4);

      for (uint32_t i = 0; i < 512; i++) {
        if (item)
          visit(item);

        if (!next || !VrGameMemory::readable(next, 8))
          break;

        item = readField<uintptr_t>(next, 0);
        next = readField<uintptr_t>(next, 4);
      }
    }

    // 08/11 (user: "full control of the Vertibird, loops, rolling over, no limits"): its script has heading and tilt only, the tilt
    // held between limits; its forward push comes from the tilt. Its flight variables are written from here (its plugin stays as it
    // is): TESQuest's script locals (+0x5C), ScriptLocals' list of variables (+0x0C), Script's list of names (+0x4C)
    constexpr uintptr_t QuestLocals = 0x5C;
    constexpr uintptr_t LocalsVars  = 0x0C;
    constexpr uintptr_t ScriptNames = 0x4C;
    constexpr uintptr_t NameText    = 0x18;
    constexpr uintptr_t VarValue    = 0x08;
    // A reference's angles, radians
    constexpr uintptr_t RefAngles   = 0x24;

    void xreSetGlobal(uint32_t id, float value) {
      uintptr_t form = xreForm(id);

      if (form && VrGameMemory::readable(form, GlobalValue + sizeof(float)))
        std::memcpy(reinterpret_cast<void*>(form + GlobalValue), &value, sizeof(value));
    }

    // Of another of its plugins, by that plugin's load index
    uintptr_t xreFormOf(int32_t index, uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      return usable && index >= 0 ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)((uint32_t(index) << 24) | id)) : 0;
    }

    double* localsVariable(uintptr_t locals, const char* name);

    double* xreVariable(uint32_t questId, const char* name, int32_t index = -1) {
      uintptr_t quest = index >= 0 ? xreFormOf(index, questId) : xreForm(questId);

      if (!quest || !VrGameMemory::readable(quest, QuestLocals + sizeof(uintptr_t)))
        return nullptr;

      return localsVariable(readField<uintptr_t>(quest, QuestLocals), name);
    }

    // 10/11: a reference's object script's variable (its ExtraScript, extra data 0x0B: the script, then its locals)
    double* refVariable(uintptr_t reference, const char* name) {
      if (!reference || !VrGameMemory::readable(reference, VrGame::RefExtraData + 8))
        return nullptr;

      uintptr_t extra = readField<uintptr_t>(reference, VrGame::RefExtraData + 4);

      for (uint32_t i = 0; i < 64 && extra && VrGameMemory::readable(extra, 0x14); i++) {
        if (readField<uint8_t>(extra, 4) == 0x0B)
          return localsVariable(readField<uintptr_t>(extra, 0x10), name);

        extra = readField<uintptr_t>(extra, 8);
      }

      return nullptr;
    }

    double* localsVariable(uintptr_t locals, const char* name) {

      if (!locals || !VrGameMemory::readable(locals, LocalsVars + sizeof(uintptr_t)))
        return nullptr;

      uintptr_t script = readField<uintptr_t>(locals, 0);

      if (!script || !VrGameMemory::readable(script, ScriptNames + 8))
        return nullptr;

      uintptr_t item = readField<uintptr_t>(script, ScriptNames);
      uintptr_t next = readField<uintptr_t>(script, ScriptNames + 4);
      uint32_t  id   = 0;
      bool      found = false;

      for (uint32_t i = 0; i < 4096 && !found; i++) {
        if (item && VrGameMemory::readable(item, NameText + sizeof(uintptr_t))) {
          uintptr_t text = readField<uintptr_t>(item, NameText);

          if (text && VrGameMemory::readable(text, 1) && !_stricmp(reinterpret_cast<const char*>(text), name)) {
            id = readField<uint32_t>(item, 0);
            found = true;
            break;
          }
        }

        if (!next || !VrGameMemory::readable(next, 8))
          break;

        item = readField<uintptr_t>(next, 0);
        next = readField<uintptr_t>(next, 4);
      }

      if (!found)
        return nullptr;

      uintptr_t node = readField<uintptr_t>(locals, LocalsVars);

      for (uint32_t i = 0; i < 4096 && node && VrGameMemory::readable(node, 8); i++) {
        uintptr_t variable = readField<uintptr_t>(node, 0);

        if (variable && VrGameMemory::readable(variable, VarValue + sizeof(double)) && readField<uint32_t>(variable, 0) == id)
          return reinterpret_cast<double*>(variable + VarValue);

        node = readField<uintptr_t>(node, 4);
      }

      return nullptr;
    }

    struct XreVariables {
      double* tilt     = nullptr;
      double* heading  = nullptr;
      double* velX     = nullptr;
      double* velY     = nullptr;
      double* velZ     = nullptr;
      double* steerT   = nullptr;
      double* steerH   = nullptr;
      double* boosters = nullptr;
      double* boost    = nullptr;
    };

    XreVariables g_xreVars;
    bool         g_xreVarsLogged = false;
    float        g_xreSavedTiltMax = 35.0f;
    float        g_xreSavedMaxAng  = 135.0f;
    float        g_xreSavedMinAng  = 65.0f;

    bool xreFindVariables() {
      g_xreVars.tilt     = xreVariable(XreQuest, "RTilt");
      g_xreVars.heading  = xreVariable(XreQuest, "RHeading");
      g_xreVars.velX     = xreVariable(XreQuest, "RVelX");
      g_xreVars.velY     = xreVariable(XreQuest, "RVelY");
      g_xreVars.velZ     = xreVariable(XreQuest, "RVelZ");
      g_xreVars.steerT   = xreVariable(XreQuest, "SteerT");
      g_xreVars.steerH   = xreVariable(XreQuest, "SteerH");
      g_xreVars.boosters = xreVariable(XreQuest2, "RunBoosters");
      g_xreVars.boost    = xreVariable(XreQuest2, "BoostersAccel");
      return g_xreVars.tilt && g_xreVars.heading && g_xreVars.velX && g_xreVars.velY && g_xreVars.velZ && g_xreVars.steerT && g_xreVars.steerH;
    }

    struct XreMatrix {
      float m[9];
    };

    XreMatrix xreMultiply(const XreMatrix& a, const XreMatrix& b) {
      XreMatrix r;

      for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t j = 0; j < 3; j++)
          r.m[i * 3 + j] = a.m[i * 3] * b.m[j] + a.m[i * 3 + 1] * b.m[3 + j] + a.m[i * 3 + 2] * b.m[6 + j];
      }

      return r;
    }

    XreMatrix xreTranspose(const XreMatrix& a) {
      return {{ a.m[0], a.m[3], a.m[6], a.m[1], a.m[4], a.m[7], a.m[2], a.m[5], a.m[8] }};
    }

    VrVector3 xreApply(const XreMatrix& a, const VrVector3& v) {
      return { a.m[0] * v.x + a.m[1] * v.y + a.m[2] * v.z,
               a.m[3] * v.x + a.m[4] * v.y + a.m[5] * v.z,
               a.m[6] * v.x + a.m[7] * v.y + a.m[8] * v.z };
    }

    // How the game turns a reference from its angles: Rx(-x) Ry(-y) Rz(-z), worked out against the script's own trigonometry
    // (the rotation it means by a tilt and a heading comes out exact)
    XreMatrix xreFromAngles(uintptr_t reference) {
      float x = readField<float>(reference, RefAngles);
      float y = readField<float>(reference, RefAngles + 4);
      float z = readField<float>(reference, RefAngles + 8);
      float cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
      XreMatrix rx = {{ 1.0f, 0.0f, 0.0f, 0.0f, cx, sx, 0.0f, -sx, cx }};
      XreMatrix ry = {{ cy, 0.0f, -sy, 0.0f, 1.0f, 0.0f, sy, 0.0f, cy }};
      XreMatrix rz = {{ cz, sz, 0.0f, -sz, cz, 0.0f, 0.0f, 0.0f, 1.0f }};
      return xreMultiply(xreMultiply(rx, ry), rz);
    }

    VrVector3 xreCross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 xreUnit(const VrVector3& v, const VrVector3& otherwise) {
      float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
      return l > 1e-6f ? v * (1.0f / l) : otherwise;
    }

    VrVector3 xreRotate(const VrVector3& v, const VrVector3& axis, float angle) {
      float c = std::cos(angle), s = std::sin(angle);
      float along = axis.x * v.x + axis.y * v.y + axis.z * v.z;
      return v * c + xreCross(axis, v) * s + axis * (along * (1.0f - c));
    }

    void xreSquare(VrVector3& forward, VrVector3& up, VrVector3& right) {
      forward = xreUnit(forward, { 0.0f, 1.0f, 0.0f });
      right   = xreUnit(xreCross(forward, up), { 1.0f, 0.0f, 0.0f });
      up      = xreCross(right, forward);
    }

    // Turns a basis towards another by at most this much; what is left of the way (radians)
    float xreTurnToward(VrVector3& forward, VrVector3& up, VrVector3& right, const VrVector3& toForward, const VrVector3& toUp, float most) {
      VrVector3 toRight = xreUnit(xreCross(toForward, toUp), { 1.0f, 0.0f, 0.0f });
      const VrVector3 to[3]   = { toRight, toUp, toForward };
      const VrVector3 from[3] = { right, up, forward };
      float q[3][3] = { };
      auto  at = [] (const VrVector3& v, uint32_t i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; };

      for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t j = 0; j < 3; j++) {
          for (uint32_t k = 0; k < 3; k++)
            q[i][j] += at(to[k], i) * at(from[k], j);
        }
      }

      float angle = std::acos(std::clamp((q[0][0] + q[1][1] + q[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f));
      VrVector3 axis = { q[2][1] - q[1][2], q[0][2] - q[2][0], q[1][0] - q[0][1] };
      float length = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);

      if (length < 1e-4f) {
        if (angle < 0.01f) {
          forward = toForward;
          up      = toUp;
          right   = toRight;
          return 0.0f;
        }

        // Half a turn: about the axis it keeps
        float dotForward = forward.x * toForward.x + forward.y * toForward.y + forward.z * toForward.z;
        float dotUp      = up.x * toUp.x + up.y * toUp.y + up.z * toUp.z;
        axis = dotForward > 0.0f ? forward : dotUp > 0.0f ? up : right;
      } else {
        axis = axis * (1.0f / length);
      }

      float step = std::min(angle, most);
      forward = xreRotate(forward, axis, step);
      up      = xreRotate(up, axis, step);
      xreSquare(forward, up, right);
      return angle - step;
    }

    // 08/11 (user: "the rotor is silent", "the panels"...): the parts have been turned by us
    bool g_xreTurned = false;

    // 08/11 (user: he wants to see his body seated in it, and the sides and behind; first the cabin too big): the cockpit's
    // parts, HUD and gauges with them, shrunk round the eyes where the game draws them (the script keeps moving the
    // references, their places taken from those each frame): the world, the body and the hands keep their size. The rest of
    // the aircraft, which the mod hides in flight, round it at its own size: seen from inside only what is outside the
    // hull's skin shows, the wings, the engines and the tail
    using ObjectUpdateFn = void (__fastcall*)(uintptr_t object, void* unused, void* updateData);
    using LoadFn   = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn  = void* (__thiscall*)(void* object, void* process);
    using InitFn   = void  (__thiscall*)(void* process, float scale);
    using FreeFn   = void  (__thiscall*)(void* process);
    using AttachFn = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn = void  (__thiscall*)(void* node, void* child);
    using AssignFn = void* (__thiscall*)(void* pointer, void* object);

    // 08/11 (user, prints and pictures: "remodel this cabin"): a cabin of our own round the eyes, in place of all that is drawn
    // of the XRE's (fnv-re/xre-ferramentas/cabine). 08/11 (user: "remove all of the old one"): all that its cockpit's model draws, always and
    // from the first frame it exists, its HUD's frames too. Only the HUD's own green lines stay, separate parts of its own
    constexpr const char* XreReplaced[] = { "BackWall", "WallSideLeft", "WallSideRight", "Window Left", "Window Right", "Window Front",
                                            "CockpitSideLeft", "CockpitSideRight", "DashBoard",
                                            "InfoScreenFrame", "InfoScreenFrameLeft", "InfoScreenFrameRight", "HudSupport" };

    // The cockpit's model has its front along +Z and its top along -Y (its script tilts it: PlayerTilt = RTilt - 90). From the
    // aircraft's axes, X right, Y forward, Z up, in which our meshes are
    constexpr float XreFromAircraft[9] = {
      1.0f, 0.0f,  0.0f,
      0.0f, 0.0f, -1.0f,
      0.0f, 1.0f,  0.0f,
    };

    VrVector3 xreToCockpit(const VrVector3& v) {
      return { v.x, -v.z, v.y };
    }

    struct XreShell {
      const char* path;
      VrVector3   origin;      // the model's origin from the eyes, on the aircraft's axes
      void*       node;
      bool        failed;
      const char* loaded = nullptr;
    };

    // 09/11 (user: "more than one for the player to choose"): the airframe round our cabin
    bool  g_xreRotorsOn = false;
    float g_xreRotorAngle = 0.0f;

    // The cabin has the eyes at its origin; the aircraft stands round the cabin's middle, the pilot in the right seat
    XreShell g_xreShells[2] = {
      { "Meshes\\XRocket\\FNVVR\\CabinVR.nif", {  0.0f, 0.0f, 0.0f }, nullptr, false },
      { "Meshes\\XRocket\\FNVVR\\HullVR.nif",  { -VrCabinScreens::EyeX, -140.0f, -215.0f }, nullptr, false },
    };

    // 08/11 (user: our front with the interior's back, one thing, a button, no loading): he walks in the one cabin. The eyes stay where the script
    // puts them: it is the aircraft that moves round them, by this much from the seat, on its axes
    bool      g_xreInterior = false;
    VrVector3 g_xreWalk = { };
    float     g_xreWalkYaw = 0.0f;

    // 08/11 (user: "I want to sit in the left seat too"): the cabin's two seats are as far each side of its middle: the left one is the right one's eyes across
    // twice that. Seated there the aircraft stands that much the other way round the eyes, as when walking; its HUD stays before them
    bool g_xreSeatLeft = false;

    VrVector3 xreSeatWalk() {
      return { g_xreSeatLeft ? -2.0f * VrCabinScreens::EyeX : 0.0f, 0.0f, 0.0f };
    }

    // Standing, on the floor of the whole cabin (build_cabin.py's FLOOR, the seat's eyes at 0)
    constexpr float XreStandingEyes = -86.0f + 115.0f;

    // 08/11 (user: "the things inside working"): what stands in its back, from the seat's eyes on its axes (build_interior.py's refs.json). Each is a real
    // reference of the game's, made once for the save (JIP's aux variables keep them) far under the floor, the game's own activation does the rest:
    // containers keep what is put in them
    enum class XreItemUse { Activate, Radio, Sleep, Seat, Jump };

    struct XreItem {
      const char* name;
      const char* use;
      float       x, y, z, radius;
      XreItemUse  kind;
      uint32_t    form;    // in FalloutNV.esm
      uint32_t    slot;
    };

    constexpr XreItem XreItems[] = {
      { "Arm\xE1" "rio",               "Abrir",    -150.3f, -244.2f, -45.0f, 30.0f, XreItemUse::Activate, 0x167C77, 0 },
      { "Arm\xE1" "rio",               "Abrir",      37.6f, -243.8f, -45.0f, 30.0f, XreItemUse::Activate, 0x167C77, 1 },
      { "Suprimentos m\xE9" "dicos",   "Abrir",    -175.5f,  -72.9f,  30.0f, 16.0f, XreItemUse::Activate, 0x04BDAB, 2 },
      { "Suprimentos m\xE9" "dicos",   "Abrir",    -173.9f,  -73.1f,   5.1f, 16.0f, XreItemUse::Activate, 0x04BDAB, 3 },
      { "Geladeira Nuka-Cola",         "Abrir",    -166.0f,  -86.4f, -54.0f, 30.0f, XreItemUse::Activate, 0x02D06C, 4 },
      { "Quadro",                      "Examinar",   55.2f, -123.6f, -34.0f, 16.0f, XreItemUse::Activate, 0x080E45, 5 },
      { "Caixote",                     "Abrir",    -183.3f, -169.8f, -40.0f, 24.0f, XreItemUse::Activate, 0x06E8DD, 6 },
      { "Pia",                         "Beber",    -201.9f, -163.3f, -60.0f, 18.0f, XreItemUse::Activate, 0x09D786, 7 },
      { "Bancada",                     "Usar",     -200.5f, -179.1f, -50.0f, 20.0f, XreItemUse::Activate, 0x075005, 8 },
      { "R\xE1" "dio",                 "Ligar ou desligar", 60.0f, -144.0f,   3.0f, 22.0f, XreItemUse::Radio, 0x101F43, 9 },
      { "Cama",                        "Deitar",      8.9f, -135.7f, -50.0f, 40.0f, XreItemUse::Sleep, 0, 0 },
      { "Porta de salto",              "Saltar",   -169.0f,  -58.0f, -12.0f, 28.0f, XreItemUse::Jump, 0, 0 },
      { "Assento direito",             "Sentar",      0.0f,    0.0f, -40.0f, 34.0f, XreItemUse::Seat, 0, 0 },
      { "Assento esquerdo",            "Sentar",   -112.0f,    0.0f, -40.0f, 34.0f, XreItemUse::Seat, 0, 1 },
    };

    // 09/11 (user, prints: "the locker comes in front of me, the aircraft falls"; "the fridge shows an object inside my character"; the log: the crash as soon as its
    // collisions are back): a reference placed here stayed at the player, whatever was asked of it next. Disabled at once it has no model nor collision, and
    // the game's activation does not ask (0x573170 only looks at its "activation blocked" flag): containers open and keep their things. Mode 4 only disables those of a save made before this
    constexpr const char* XreItemScript =
      R"(ref rWho
float fA
float fB
float fC
int iB
int iS
ref rB
ref rR
Begin Function { rWho, fA, fB, fC }
set iB to fB
set iS to fC
let rR := rWho.AuxVarGetRef "FNVVRCabinItem" iS
if fA == 4
if IsFormValid rR
rR.Disable 0
endif
else
if IsFormValid rR == 0
set rB to BuildRef 0 iB
set rR to rWho.PlaceAtMe rB 1
rWho.AuxVarSetRef "FNVVRCabinItem" rR iS
endif
rR.Disable 0
rR.Activate rWho 1
endif
End
)";

    // A disabled radio makes no sound: the radio is the Pip-Boy's, as the game's own scripts turn it on and off, its station what he chose there. It goes on with him
    constexpr const char* XreRadioScript =
      "ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\nif fA == 1\nPipboyRadio 1\nelse\nPipboyRadio 0\nendif\nEnd\n";

    void*    g_xreItemScript = nullptr;
    bool     g_xreItemScriptTried = false;
    int32_t  g_xreItemQueued = -1;
    void*    g_xreRadioScript = nullptr;
    bool     g_xreRadioScriptTried = false;
    bool     g_xreRadioOn = false;
    bool     g_xreItemsCleaned = false;
    bool     g_xreLying = false;
    bool     g_xreSleepQueued = false;

    // 09/11 (user: "I tried to use it, it blew up"; the log: its crash just after the kit): what the script takes for a collision crashes it after a few, and a thing of
    // the game's stood under it. Walking inside it collides with nothing, its own state put back when he sits: 0 on the ground already
    bool  g_xreCollisionOff = false;
    float g_xreSavedCollision = 1.0f;

    void xreCollisionOff(bool off) {
      if (off == g_xreCollisionOff)
        return;

      if (off)
        g_xreSavedCollision = xreGlobal(XreCollision, 1.0f);
      else
        xreSetGlobal(XreCollision, g_xreSavedCollision);

      g_xreCollisionOff = off;
    }

    bool xreItemScriptReady() {
      if (!g_xreItemScriptTried) {
        g_xreItemScriptTried = true;
        g_xreItemScript = vrNvseCompile(XreItemScript);

        if (!g_xreItemScript)
          Logger::warn("VR: Aircraft: the script of the cabin's things did not compile (does it have JIP LN NVSE?), they do nothing");
      }

      return g_xreItemScript != nullptr;
    }

    void xreSleepMenu() {
      constexpr uintptr_t ShowSleepWaitMenu = 0x007054F0;
      constexpr uint8_t Prologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18 };

      if (VrGameMemory::matchesExact(ShowSleepWaitMenu, Prologue, sizeof(Prologue))) {
        Logger::info("VR: Aircraft: the bed: the game's sleep menu is asked for");
        reinterpret_cast<void (__cdecl*)(bool)>(ShowSleepWaitMenu)(true);
      } else
        Logger::warn("VR: Aircraft: the game's sleep menu starts in another way, the bed does nothing");
    }

    void xreRunQueuedItem(uintptr_t player) {
      // Those a save made before kept standing where they were placed, in the way of its collisions
      if (!g_xreItemsCleaned && xreItemScriptReady()) {
        g_xreItemsCleaned = true;

        for (const XreItem& item : XreItems) {
          if (item.kind == XreItemUse::Activate || item.kind == XreItemUse::Radio)
            vrNvseRunRefNumbers(g_xreItemScript, reinterpret_cast<void*>(player), 4.0f, float(item.form), float(item.slot));
        }
      }

      if (g_xreItemQueued >= 0) {
        const XreItem& item = XreItems[g_xreItemQueued];
        g_xreItemQueued = -1;

        if (item.kind == XreItemUse::Radio) {
          if (!g_xreRadioScriptTried) {
            g_xreRadioScriptTried = true;
            g_xreRadioScript = vrNvseCompile(XreRadioScript);

            if (!g_xreRadioScript)
              Logger::warn("VR: Aircraft: the script of the cabin's radio did not compile, it does nothing");
          }

          if (g_xreRadioScript) {
            g_xreRadioOn = !g_xreRadioOn;
            vrNvseRunRefNumbers(g_xreRadioScript, reinterpret_cast<void*>(player), g_xreRadioOn ? 1.0f : 0.0f, 0.0f, 0.0f);
            Logger::info(g_xreRadioOn ? "VR: Aircraft: the cabin's radio on (the Pip-Boy's)" : "VR: Aircraft: the cabin's radio off (the Pip-Boy's)");
          }
        } else if (xreItemScriptReady()) {
          bool ran = vrNvseRunRefNumbers(g_xreItemScript, reinterpret_cast<void*>(player), 0.0f, float(item.form), float(item.slot));
          Logger::info(str::format("VR: Aircraft: the cabin's thing ", item.slot, " is used", ran ? "" : ": its script did not run"));
        }
      }

      if (g_xreSleepQueued) {
        g_xreSleepQueued = false;
        xreSleepMenu();
      }
    }

    // Only what the button hid is shown again: the script hides parts of its own (the HUD of the weapons not chosen)
    bool g_xreHudHidden = false;

    // 21/11 (user: the airplane's sight in the helicopters): their HUD off unless the button asks for it
    bool xreHudOff() {
      return g_xreHudHidden != (vrOptionsVertibirdModel() >= 8);
    }
    std::vector<uintptr_t> g_xreHudCulled;

    void xreHudShowAgain();

    std::vector<uintptr_t> g_xreParts;
    uintptr_t g_xreCockpit   = 0;
    uint32_t  g_xrePartsWait = 0;
    bool      g_xrePlaced    = false;

    void xreFindParts() {
      std::vector<uint32_t> bases = { XreCockpitBase };
      xreEachInList(XreBaseScale, [&] (uintptr_t form) {
        if (VrGameMemory::readable(form, 0x10))
          bases.push_back(readField<uint32_t>(form, VrGame::FormId) & 0x00FFFFFFu);
      });

      g_xreParts.clear();
      g_xreCockpit = 0;

      xreEachInList(XreDelRefs, [&] (uintptr_t reference) {
        if (!VrGameMemory::readable(reference, 0x50))
          return;

        uintptr_t base = readField<uintptr_t>(reference, RefBaseForm);

        if (!base || !VrGameMemory::readable(base, 0x10))
          return;

        uint32_t id = readField<uint32_t>(base, VrGame::FormId);

        if ((id >> 24) != uint32_t(g_xreIndex))
          return;

        id &= 0x00FFFFFFu;

        if (std::find(bases.begin(), bases.end(), id) != bases.end())
          g_xreParts.push_back(reference);

        if (id == XreCockpitBase)
          g_xreCockpit = reference;
      });
    }

    void xrePlace(uintptr_t node, const VrVector3& at, float scale) {
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalTranslation), &at, sizeof(at));
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalScale), &scale, sizeof(scale));
      uint8_t update[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, update);
    }

    void xreSetFlag(uintptr_t node, bool culled) {
      uint32_t flags = readField<uint32_t>(node, VrGame::ObjectFlags);
      flags = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectFlags), &flags, sizeof(flags));
    }

    template<typename Fn>
    Fn xreMethod(void* object, uintptr_t slot) {
      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(vtable + slot));
    }

    // 09/11 (crash in the heap while loading, 11:32 and 14:50): a node of the game's we hung ours on could be freed by a load with ours still on it, and
    // ours then detached from freed memory. The node we hang ours on is held by us, by the game's own pointer, until ours is off it
    std::unordered_map<void*, void*> g_heldParents;

    void holdParent(void* node, uintptr_t parent) {
      void*& slot = g_heldParents[node];
      vrNodeAssign(&slot, reinterpret_cast<void*>(parent));
    }

    // Ours off the node it was hung on by us, if it was
    void xreTakeOff(void* node) {
      auto it = g_heldParents.find(node);

      if (it == g_heldParents.end())
        return;

      if (it->second && readField<uintptr_t>(reinterpret_cast<uintptr_t>(node), VrGame::ObjectParent) == reinterpret_cast<uintptr_t>(it->second))
        xreMethod<DetachFn>(it->second, VrGame::NodeDetachChildSlot)(it->second, node);

      vrNodeAssign(&it->second, nullptr);
      g_heldParents.erase(it);
    }

    // On the cockpit's node: turned and moved with it, at their own size
    void xrePlaceShell(XreShell& shell, uintptr_t cockpit) {
      if (shell.node && shell.loaded != shell.path) {
        xreTakeOff(shell.node);

        vrNodeAssign(&shell.node, nullptr);
        shell.failed = false;
      }

      if (shell.failed)
        return;

      if (!shell.node) {
        shell.loaded = shell.path;
        void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
        vrCrashTrace("load model", shell.path);
        void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, shell.path, 0, 1, 0, 0, 0) : nullptr;

        if (!cached) {
          Logger::warn(str::format("VR: Aircraft: ", shell.path, " was not read, it is not shown in flight"));
          shell.failed = true;
          return;
        }

        alignas(4) uint8_t process[VrGame::CloningProcessSize];
        reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
        void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
        reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);

        if (!copy) {
          shell.failed = true;
          return;
        }

        vrNodeAssign(&shell.node, copy);

        // A picture only: nothing of it in the physics
        vrVisitGameObjects(reinterpret_cast<uintptr_t>(shell.node), ModelDepth, [] (uintptr_t node, uint32_t) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectCollision), &none, sizeof(none));
        });

        Logger::info(str::format("VR: Aircraft: ", shell.path, " read and copied"));
      }

      auto node = reinterpret_cast<uintptr_t>(shell.node);
      uintptr_t parent = readField<uintptr_t>(node, VrGame::ObjectParent);

      if (parent != cockpit) {
        xreTakeOff(shell.node);

        if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
        }

        vrCrashTrace("attach node", "vr_aircraft.cpp");

        xreMethod<AttachFn>(reinterpret_cast<void*>(cockpit), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(cockpit), shell.node, 1);
        holdParent(shell.node, cockpit);

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != cockpit)
          return;
      }

      float scale = readField<float>(cockpit, VrGame::ObjectLocalScale);
      scale = scale > 1e-3f ? scale : 1.0f;

      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), XreFromAircraft, sizeof(XreFromAircraft));
      xreSetFlag(node, false);

      // Ours has its rotors as nodes of their own
      for (int side = 0; side < 2; side++) {
        uintptr_t rotor = vrFindGameObject(node, side ? "vb_rotor_right" : "vb_rotor_left", 3);

        if (rotor) {
          float c = std::cos(g_xreRotorAngle), s = std::sin(g_xreRotorAngle) * (side ? 1.0f : -1.0f);
          const float turn[9] = { c, -s, 0.0f, s, c, 0.0f, 0.0f, 0.0f, 1.0f };
          std::memcpy(reinterpret_cast<void*>(rotor + VrGame::ObjectLocalRotation), turn, sizeof(turn));
        }
      }

      // 05/12 (d3d9.vrHeliStickAnim; nodes only the personal helicopters' NIFs have): the cyclic tilts with the right stick (15 degrees at
      // its end, twisted with the turn), the collective rises with the climb (11 degrees); the Apache's turret follows the sight
      if (g_heliStickAnim) {
        if (uintptr_t cyclic = vrFindGameObject(node, "fnvvr_cyclic", 3))
          heliSetTurn(cyclic, -g_heliStickNow[0] * 0.26f, g_heliStickNow[2] * 0.26f, -g_heliStickNow[1] * 0.2f);

        if (uintptr_t collective = vrFindGameObject(node, "fnvvr_collective", 3))
          heliSetTurn(collective, g_heliStickNow[3] * 0.2f, 0.0f, 0.0f);

        if (uintptr_t mount = vrFindGameObject(node, "fnvvr_gunmount", 3)) {
          float yaw = 0.0f, pitch = 0.0f;

          if (g_heliTurretAimFrames > 0) {
            g_heliTurretAimFrames--;
            yaw = std::clamp(std::atan2(g_heliTurretAim.x, std::max(g_heliTurretAim.y, 1.0f)), -1.75f, 1.75f);
            pitch = std::clamp(std::atan2(g_heliTurretAim.z, std::hypot(g_heliTurretAim.x, g_heliTurretAim.y)), -1.05f, 0.17f);
          }

          g_heliTurretYaw += (yaw - g_heliTurretYaw) * 0.15f;
          g_heliTurretPitch += (pitch - g_heliTurretPitch) * 0.15f;
          heliSetTurn(mount, 0.0f, 0.0f, -g_heliTurretYaw);

          if (uintptr_t gun = vrFindGameObject(mount, "fnvvr_gun", 2))
            heliSetTurn(gun, g_heliTurretPitch, 0.0f, 0.0f);
        }
      }

      // 05/12 (the personal jet, model 14): its gear, doors, nozzle, control surfaces, lever and flames from its NIF's markers
      if (vrJetIs(vrOptionsVertibirdModel()))
        vrJetDress(node, false);

      xrePlace(node, xreToCockpit(shell.origin) * (1.0f / scale), xreModelSize() / scale);
    }

    void xreHudShowAgain() {
      for (uintptr_t reference : g_xreHudCulled) {
        if (uintptr_t node = reference3D(reference))
          xreSetFlag(node, false);
      }

      g_xreHudCulled.clear();
    }

    // 09/11 (user, a print of the original: "the map's animations are missing"): its bars and disk go over it, as its file says
    float g_xreFrameDt = 0.0f;
    float g_xreMapTime = 0.0f;

    void xreAnimateMap() {
      auto cabin = reinterpret_cast<uintptr_t>(g_xreShells[0].node);
      static uintptr_t checked = 0;
      static uintptr_t nodes[3] = { };

      if (!cabin)
        return;

      if (cabin != checked) {
        checked = cabin;
        const char* names[3] = { VrCabinMapAnim::BarXName, VrCabinMapAnim::BarYName, VrCabinMapAnim::DiskName };

        for (uint32_t i = 0; i < 3; i++)
          nodes[i] = names[i][0] ? vrFindGameObject(cabin, names[i], ModelDepth) : 0;
      }

      g_xreMapTime = std::fmod(g_xreMapTime + g_xreFrameDt, VrCabinMapAnim::Period);
      float place = g_xreMapTime / VrCabinMapAnim::Step;
      uint32_t at = std::min(uint32_t(place), VrCabinMapAnim::Count - 1);
      uint32_t next = (at + 1) % VrCabinMapAnim::Count;
      float k = place - float(at);
      const float (*tables[3])[3] = { VrCabinMapAnim::BarX, VrCabinMapAnim::BarY, VrCabinMapAnim::Disk };

      for (uint32_t i = 0; i < 3; i++) {
        if (!nodes[i])
          continue;

        VrVector3 moved = {
          tables[i][at][0] + (tables[i][next][0] - tables[i][at][0]) * k,
          tables[i][at][1] + (tables[i][next][1] - tables[i][at][1]) * k,
          tables[i][at][2] + (tables[i][next][2] - tables[i][at][2]) * k,
        };
        std::memcpy(reinterpret_cast<void*>(nodes[i] + VrGame::ObjectLocalTranslation), &moved, sizeof(moved));
      }
    }

    void xreHideOldCabin(uintptr_t cockpit) {
      for (const char* wall : XreReplaced) {
        if (uintptr_t part = vrFindGameObject(cockpit, wall, ModelDepth))
          xreSetFlag(part, true);
      }
    }

    // 09/11 (user: "in the vehicle the companion should go seated at my side, or in the cabin behind if there is more than one"): the mod has passengers, gone: on the way in its
    // script (XRocketVertibirdHelperScript) lists the teammates within two cells (XRocketVertibirdCompanionPassengers) and disables them, on the way out moves them to the player
    // and enables them. Here they are shown in the cabin meanwhile, the first in the free seat by the game's own chair sitting (dynamicidle_chairsit, kNVSE's), the others standing at the
    // back. A real actor near the aircraft would hit its script's thrown collider and crash it (its readme: followers "blocking the vertibird"): each stays well over it, restrained,
    // while what is drawn of it is placed in the cabin every frame, with it, nothing to shake. Their ragdolls' collision objects kept out of those updates, as the player's body's (26/10)
    constexpr uint32_t  XrePassengers     = 0x00B0BB;
    constexpr uintptr_t ListItem          = 0x18;
    constexpr uintptr_t ListNext          = 0x1C;
    constexpr uint8_t   TypeCreatureRef   = 0x3C;
    constexpr uint32_t  XreMostRiders     = 5;
    constexpr float     XreRiderParkUp    = 2000.0f;
    constexpr float     XreRiderParkEvery = 0.2f;
    constexpr uint32_t  XreRiderDepth     = 32;
    // In the walking room's numbers (the right seat's eyes at 0, its floor at -86). 09/11 (user, a print: sunk to the waist in the seat; the 67.8 of the first try was the standing
    // hips, the print's scale says about 43 sitting): its root on the floor, as on any chair of the game's: the hips 11 over the pan (-54)
    constexpr float     XreRiderSeatY     = -12.7f;
    constexpr float     XreRiderSeatZ     = -86.0f;
    constexpr float     XreRiderFloorZ    = -86.0f;
    const VrVector2 XreRiderBack[] = { { -125.0f, -100.0f }, { -125.0f, -140.0f }, { -65.0f, -170.0f }, { -125.0f, -175.0f } };

    struct XreRider {
      uintptr_t reference = 0;
      uintptr_t root      = 0;
      bool      posed     = false;
      float     parkWait  = 0.0f;
      std::vector<std::pair<uintptr_t, uintptr_t>> collisions;
    };

    std::vector<XreRider> g_xreRiders;
    // 09/11 (user: "if I jump with the parachute he has to jump with it too")
    bool  g_xreRidersJump = false;
    bool  g_xreJumpersReady = false;
    void* g_xreRiderOut = nullptr;
    std::vector<uintptr_t> g_xreJumpers;
    bool  g_xreRiderScriptsTried = false;
    void* g_xreRiderStart = nullptr;
    void* g_xreRiderKeep  = nullptr;
    void* g_xreRiderPose  = nullptr;
    void* g_xreRiderEnd   = nullptr;

    bool xreRiderScripts() {
      if (!g_xreRiderScriptsTried) {
        g_xreRiderScriptsTried = true;
        const char* head = "ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iOk\nBegin Function { rWho, fA, fB, fC }\n";
        g_xreRiderStart = vrNvseCompile((std::string(head) + "rWho.Enable 0\nrWho.SetRestrained 1\nrWho.ResetFallTime\nEnd\n").c_str());
        g_xreRiderKeep  = vrNvseCompile((std::string(head) + "rWho.SetPos X fA\nrWho.SetPos Y fB\nrWho.SetPos Z fC\nrWho.ResetFallTime\nEnd\n").c_str());
        g_xreRiderEnd   = vrNvseCompile((std::string(head) + "rWho.SetRestrained 0\nrWho.ResetFallTime\nif fA == 1\nrWho.Disable 0\nendif\nEnd\n").c_str());
        g_xreRiderPose  = vrNvseCompile((std::string(head) +
          "if fA == 1\nlet iOk := rWho.ActivateAnim \"meshes\\characters\\_male\\idleanims\\dynamicidle_chairsit.kf\" 0 10 1 1 0.2\n"
          "else\nlet iOk := rWho.DeactivateAnim \"meshes\\characters\\_male\\idleanims\\dynamicidle_chairsit.kf\" 0.2\nendif\nEnd\n").c_str());

        if (!g_xreRiderStart || !g_xreRiderKeep || !g_xreRiderEnd)
          Logger::warn("VR: Aircraft: the passengers' scripts did not compile, they stay away as the mod has them");

        if (!g_xreRiderPose)
          Logger::warn("VR: Aircraft: the passengers' sitting did not compile (kNVSE?): the one in the seat is not sitting");
      }

      return g_xreRiderStart && g_xreRiderKeep && g_xreRiderEnd;
    }

    // 12/11 (user: "when I have BT and the Vertibird and I board, BT must NOT come along, it must not end up in the ship"; the log: BT
    // was a teammate on the mod's list, shown in the cabin and sent 2000 units over the aircraft each 0.2 s, the layer's park put
    // it back on the aircraft's roof and the keep took it up again): our own BT is taken off the passenger list, enabled where
    // it stands (the mod's script had disabled it) and left on the ground for the layer's park
    void* g_xreBtRefuse = nullptr;
    uint32_t g_xreBtRefused = 0;

    bool xreIsBt(uintptr_t reference) {
      if (vrTitanIsBtId(readField<uint32_t>(reference, VrGame::FormId)))
        return true;

      // Not found by the layer yet (it scans now and then): TitanFallout's robot has the palms' node in its 3D
      uintptr_t root = reference3D(reference);
      return root && vrFindGameObject(root, "##Palms", XreRiderDepth) != 0;
    }

    void xreRefuseBt(uintptr_t reference) {
      // 16/11 (user: "when the BT's time ran out it became invisible, only its gun showing"; logs-1611 especiais L6025/L6333):
      // the PvP special's BT, dismissed (disabled) at its end, was still a follower on XRE's passenger list; this put it back
      // (Enable) as half a BT. A dismissed BT only leaves the list, stays disabled
      if (vrTitanIsDismissedId(readField<uint32_t>(reference, VrGame::FormId))) {
        static void* listOnly = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nref rL\nint iM\nint iI\nBegin Function { rWho, fA, fB, fC }\n"
          "set iM to GetModIndex \"XRocket.esp\"\nset iI to 45243\nset rL to BuildRef iM iI\nListRemoveForm rL rWho\nEnd\n");
        if (listOnly)
          vrNvseRunRefNumbers(listOnly, reinterpret_cast<void*>(reference), 0.0f, 0.0f, 0.0f);
        Logger::info(str::format("VR: Aircraft: BT (0x", std::hex, readField<uint32_t>(reference, VrGame::FormId), std::dec,
          ") dismissed: only taken off the passenger list, left disabled (not enabled again)"));
        return;
      }

      if (!g_xreBtRefuse) {
        g_xreBtRefuse = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nref rL\nint iM\nint iI\nBegin Function { rWho, fA, fB, fC }\n"
          "set iM to GetModIndex \"XRocket.esp\"\nset iI to 45243\nset rL to BuildRef iM iI\nListRemoveForm rL rWho\nrWho.SetRestrained 0\nrWho.Enable 0\nrWho.ResetFallTime\nEnd\n");

        if (!g_xreBtRefuse)
          Logger::warn("VR: Aircraft: the script that leaves BT off the passenger list did not compile");
      }

      if (g_xreBtRefuse)
        vrNvseRunRefNumbers(g_xreBtRefuse, reinterpret_cast<void*>(reference), 0.0f, 0.0f, 0.0f);

      if (++g_xreBtRefused <= 5)
        Logger::info(str::format("VR: Aircraft: BT (0x", std::hex, readField<uint32_t>(reference, VrGame::FormId), std::dec,
        ") was on the passenger list: taken off it and enabled where it stands, it does NOT ride (", g_xreBtRefused, " time(s) this session)"));
    }

    void xreRiderLet(XreRider& rider, bool hideAgain) {
      // The ragdoll's objects back only on the same 3D
      if (rider.root && reference3D(rider.reference) == rider.root) {
        // 04/12: FNVVR's Havok touches kept for the crash log (a crash in Havok's heap, 04/12 00:44:59)
        vrCrashHavokTouch("Vertibird passenger let go: his ragdoll's collision objects put back on his nodes", readField<uint32_t>(rider.reference, VrGame::FormId));
        for (const auto& kept : rider.collisions)
          std::memcpy(reinterpret_cast<void*>(kept.first + VrGame::ObjectCollision), &kept.second, sizeof(kept.second));
      }

      rider.collisions.clear();

      if (rider.posed && g_xreRiderPose)
        vrNvseRunRefNumbers(g_xreRiderPose, reinterpret_cast<void*>(rider.reference), 0.0f, 0.0f, 0.0f);

      if (g_xreRiderEnd)
        vrNvseRunRefNumbers(g_xreRiderEnd, reinterpret_cast<void*>(rider.reference), hideAgain ? 1.0f : 0.0f, 0.0f, 0.0f);
    }

    // As the mod had them: disabled, for its script to bring them out
    void xreRidersLet() {
      if (g_xreRiders.empty())
        return;

      for (XreRider& rider : g_xreRiders)
        xreRiderLet(rider, true);

      Logger::info(str::format("VR: Aircraft: the ", g_xreRiders.size(), " passenger(s) out of the cabin, left to the mod's way out"));
      g_xreRiders.clear();
    }

    // In the air he left: they go too. Off the mod's list, or its way out takes them to the ground
    void xreRidersOut() {
      if (!g_xreRiderOut) {
        g_xreRiderOut = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nref rL\nint iM\nint iI\nBegin Function { rWho, fA, fB, fC }\n"
          "set iM to GetModIndex \"XRocket.esp\"\nset iI to 45243\nset rL to BuildRef iM iI\nListRemoveForm rL rWho\nrWho.ResetFallTime\nEnd\n");

        if (!g_xreRiderOut)
          Logger::warn("VR: Aircraft: the passengers' jump did not compile: they leave as the mod has them");
      }

      if (!g_xreRiderOut) {
        xreRidersLet();
        return;
      }

      g_xreJumpers.clear();

      for (XreRider& rider : g_xreRiders) {
        if (rider.root && reference3D(rider.reference) == rider.root) {
          vrCrashHavokTouch("Vertibird passenger jumps: his ragdoll's collision objects put back on his nodes", readField<uint32_t>(rider.reference, VrGame::FormId));

          for (const auto& kept : rider.collisions)
            std::memcpy(reinterpret_cast<void*>(kept.first + VrGame::ObjectCollision), &kept.second, sizeof(kept.second));
        }

        if (rider.posed && g_xreRiderPose)
          vrNvseRunRefNumbers(g_xreRiderPose, reinterpret_cast<void*>(rider.reference), 0.0f, 0.0f, 0.0f);

        vrNvseRunRefNumbers(g_xreRiderOut, reinterpret_cast<void*>(rider.reference), 0.0f, 0.0f, 0.0f);
        g_xreJumpers.push_back(rider.reference);

        if (uintptr_t list = xreForm(XrePassengers)) {
          uintptr_t first = readField<uintptr_t>(list, ListItem), after = readField<uintptr_t>(list, ListNext);

          if (first == rider.reference) {
            uintptr_t item = after ? readField<uintptr_t>(after, 0) : 0;
            uintptr_t next = after ? readField<uintptr_t>(after, 4) : 0;
            std::memcpy(reinterpret_cast<void*>(list + ListItem), &item, sizeof(item));
            std::memcpy(reinterpret_cast<void*>(list + ListNext), &next, sizeof(next));
            Logger::warn("VR: Aircraft: a passenger was still on the mod's list: taken off it here");
          } else {
            uintptr_t node = list + ListItem, hop = after;

            while (hop && VrGameMemory::readable(hop, 8)) {
              uintptr_t next = readField<uintptr_t>(hop, 4);

              if (readField<uintptr_t>(hop, 0) == rider.reference) {
                std::memcpy(reinterpret_cast<void*>(node + 4), &next, sizeof(next));
                Logger::warn("VR: Aircraft: a passenger was still on the mod's list: taken off it here");
                break;
              }

              node = hop;
              hop = next;
            }
          }
        }
      }

      g_xreJumpersReady = !g_xreJumpers.empty();

      if (g_xreJumpersReady)
        Logger::info(str::format("VR: Aircraft: the ", g_xreJumpers.size(), " passenger(s) jump with him"));

      g_xreRiders.clear();
    }

    void xreRidersUpdate(const VrVector3& eyes, uintptr_t cockpit, float dt) {
      if (xreGlobal(XreShutDown, 0.0f) > 0.5f) {
        if (g_xreRidersJump)
          xreRidersOut();
        else
          xreRidersLet();

        g_xreRidersJump = false;
        return;
      }

      uintptr_t list = xreForm(XrePassengers);

      if (!list || !VrGameMemory::readable(list + ListItem, 8) || !xreRiderScripts())
        return;

      uintptr_t listed[XreMostRiders] = { };
      uint32_t count = 0;
      uintptr_t item = readField<uintptr_t>(list, ListItem);
      uintptr_t next = readField<uintptr_t>(list, ListNext);

      while (item && count < XreMostRiders) {
        listed[count++] = item;

        if (!next || !VrGameMemory::readable(next, 8))
          break;

        item = readField<uintptr_t>(next, 0);
        next = readField<uintptr_t>(next, 4);
      }

      // Gone from its list: left by its script on the ground
      for (size_t i = g_xreRiders.size(); i-- > 0;) {
        if (std::find(listed, listed + count, g_xreRiders[i].reference) == listed + count) {
          xreRiderLet(g_xreRiders[i], false);
          g_xreRiders.erase(g_xreRiders.begin() + i);
        }
      }

      for (uint32_t i = 0; i < count; i++) {
        bool known = false;

        for (const XreRider& rider : g_xreRiders)
          known = known || rider.reference == listed[i];

        // 16/11 (PvP, logs-1611 especiais: "a passenger (3 aboard)": the team's bots are teammates, XRE took them aboard and
        // dropped them with him: bodies in and out of the aircraft): in PvP only another player rides
        if (!known && (xreIsBt(listed[i]) || (vrNvcoopInPvp() && !vrNetIsPeerCharacter(listed[i])))) {
          if (!xreIsBt(listed[i]))
            Logger::info(str::format("VR: Aircraft: PvP: a bot (0x", std::hex, readField<uint32_t>(listed[i], VrGame::FormId), std::dec,
              ") on the passenger list: taken off it, it does not ride"));
          xreRefuseBt(listed[i]);
          continue;
        }

        if (!known) {
          XreRider rider;
          rider.reference = listed[i];
          g_xreRiders.push_back(rider);
          vrNvseRunRefNumbers(g_xreRiderStart, reinterpret_cast<void*>(listed[i]), 0.0f, 0.0f, 0.0f);
          Logger::info(str::format("VR: Aircraft: a passenger (", g_xreRiders.size(), " aboard), in the cabin"));
        }
      }

      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(cockpit + VrGame::ObjectWorldRotation), sizeof(r));
      const VrVector3 right = { r[0], r[3], r[6] }, forward = { r[2], r[5], r[8] }, up = { -r[1], -r[4], -r[7] };
      const float turned[9] = { right.x, forward.x, up.x, right.y, forward.y, up.y, right.z, forward.z, up.z };
      bool seatTaken = false;
      uint32_t back = 0;

      for (XreRider& rider : g_xreRiders) {
        // Over the aircraft, for the cells it flies through to keep it
        rider.parkWait -= dt;

        if (rider.parkWait <= 0.0f) {
          rider.parkWait = XreRiderParkEvery;
          vrNvseRunRefNumbers(g_xreRiderKeep, reinterpret_cast<void*>(rider.reference), eyes.x, eyes.y, eyes.z + XreRiderParkUp);
        }

        uintptr_t root = reference3D(rider.reference);

        if (!root) {
          rider.root = 0;
          rider.posed = false;
          rider.collisions.clear();
          continue;
        }

        if (root != rider.root) {
          // 04/12: FNVVR's Havok touches kept for the crash log (a crash in Havok's heap, 04/12 00:44:59)
          vrCrashHavokTouch("Vertibird passenger seated: his ragdoll's collision objects taken off his nodes (kept aside)", readField<uint32_t>(rider.reference, VrGame::FormId));
          rider.root = root;
          rider.posed = false;
          rider.collisions.clear();
          vrVisitGameObjects(root, XreRiderDepth, [&rider] (uintptr_t node, uint32_t) {
            uintptr_t collision = readField<uintptr_t>(node, VrGame::ObjectCollision);

            if (collision) {
              rider.collisions.push_back({ node, collision });
              const uintptr_t none = 0;
              std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectCollision), &none, sizeof(none));
            }
          });
        }

        // The first person in the seat he is not in; the others, and creatures (no chair for them), at the back
        bool seated = !seatTaken && readField<uint8_t>(rider.reference, FormTypeAt) != TypeCreatureRef;
        float x, y, z;

        if (seated) {
          seatTaken = true;
          x = g_xreSeatLeft ? 0.0f : -2.0f * VrCabinScreens::EyeX;
          y = XreRiderSeatY;
          z = XreRiderSeatZ;

          if (!rider.posed && g_xreRiderPose) {
            rider.posed = true;
            vrNvseRunRefNumbers(g_xreRiderPose, reinterpret_cast<void*>(rider.reference), 1.0f, 0.0f, 0.0f);
          }
        } else {
          const VrVector2& spot = XreRiderBack[std::min<size_t>(back, std::size(XreRiderBack) - 1)];
          back++;
          x = spot.x;
          y = spot.y;
          z = XreRiderFloorZ;
        }

        VrVector3 at = eyes + right * (x - g_xreWalk.x) + forward * (y - g_xreWalk.y) + up * (z - g_xreWalk.z);
        std::memcpy(reinterpret_cast<void*>(root + VrGame::ObjectLocalRotation), turned, sizeof(turned));
        xrePlace(root, at, readField<float>(root, VrGame::ObjectLocalScale));
      }
    }

    void xrePlaceParts(const VrVector3& eyes, float size, const XreMatrix* delta) {
      if (g_xrePartsWait == 0 || !g_xrePlaced) {
        size_t had = g_xreParts.size();
        xreFindParts();
        g_xrePartsWait = 45;

        if (g_xreParts.size() != had)
          Logger::info(str::format("VR: Aircraft: the Vertibird's cockpit: ", g_xreParts.size(), " parts at ", size * 100.0f, " % round the eyes, the cockpit itself ", g_xreCockpit ? "found" : "missing"));
      }

      g_xrePartsWait--;
      g_xrePlaced = true;

      for (uintptr_t reference : g_xreParts) {
        uintptr_t node = reference3D(reference);

        if (!node)
          continue;

        VrVector3 at = readField<VrVector3>(reference, VrGame::RefLocation);
        VrVector3 from = (at - eyes) * size;

        // In free flight the whole of it round the eyes, as the script's own turn of the cockpit is from ours
        if (delta) {
          from = xreApply(*delta, from);
          XreMatrix turned = xreMultiply(*delta, xreFromAngles(reference));
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), turned.m, sizeof(turned.m));
        } else if (g_xreTurned) {
          XreMatrix own = xreFromAngles(reference);
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), own.m, sizeof(own.m));
        }

        xrePlace(node, eyes + from, readField<float>(reference, RefScale) * size);

        if ((xreHudOff() || g_xreInterior) && reference != g_xreCockpit && !(readField<uint32_t>(node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)) {
          xreSetFlag(node, true);
          g_xreHudCulled.push_back(reference);
        }
      }

      // 21/11: the weapon's own HUD (its sight and name) too
      if (xreHudOff() && vrOptionsVertibirdModel() >= 8) {
        static double* weaponHuds[3] = { };
        static bool weaponHudLooked = false;
        static uint32_t weaponHudLogs = 0;

        if (!weaponHudLooked) {
          weaponHudLooked = true;
          weaponHuds[0] = xreVariable(XreQuest, "WeaponHud");
          weaponHuds[1] = xreVariable(XreHelperQuest, "Weapon70mmHud");
          weaponHuds[2] = xreVariable(XreHelperQuest, "Weapon20mmHud");
          Logger::info(str::format("VR: Aircraft: the weapons' HUDs: WeaponHud ", weaponHuds[0] ? "found" : "MISSING", ", Weapon70mmHud ", weaponHuds[1] ? "found" : "MISSING",
                                   ", Weapon20mmHud ", weaponHuds[2] ? "found" : "MISSING", " (hidden in the helicopters)"));
        }

        for (double* weaponHud : weaponHuds) {
          if (!weaponHud)
            continue;

          uint32_t id = 0;
          std::memcpy(&id, weaponHud, sizeof(id));
          using FormByIdFn = void* (__cdecl*)(uint32_t id);
          static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
          uintptr_t hud = usable && id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id)) : 0;
          // 21/11 (two crashes of a corrupted memory after this came in): only a placed reference (REFR, form type 0x3A) is asked its 3D;
          // anything else's virtual slot there is another function
          uintptr_t node = hud && VrGameMemory::readable(hud, 0x70) && readField<uint8_t>(hud, VrGame::FormType) == 0x3A ? reference3D(hud) : 0;

          const char* hudName = node ? readField<const char*>(node, VrGame::ObjectName) : nullptr;
          bool isHud = hudName && VrGameMemory::readable(reinterpret_cast<uintptr_t>(hudName), 4) && std::strstr(hudName, "Hud");

          if (node && isHud && !(readField<uint32_t>(node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)) {
            xreSetFlag(node, true);

            if (weaponHudLogs < 10 && ++weaponHudLogs) {
              const char* label = hudName;
              Logger::info(str::format("VR: Aircraft: the weapon's HUD ", std::hex, id, std::dec, " '", label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1) ? label : "-",
                                       "' hidden (helicopter)"));
            }
          }
        }
      }

      // 21/11 DIAGNOSTIC: the parts with the HUD off in the helicopters (the remains seen: which reference)
      {
        static double partsSayAt = 0.0, partsClock = 0.0;
        static uint32_t partsSaid = 0;
        partsClock += g_xreFrameDt;

        if (xreHudOff() && vrOptionsVertibirdModel() >= 8 && partsSaid < 6 && partsClock >= partsSayAt) {
          partsSayAt = partsClock + 10.0;
          partsSaid++;
          std::string list;

          for (uintptr_t reference : g_xreParts) {
            uintptr_t node = reference3D(reference);
            uintptr_t base = readField<uintptr_t>(reference, RefBaseForm);
            const char* label = node ? readField<const char*>(node, VrGame::ObjectName) : nullptr;
            list += str::format(" | ", base ? str::format(std::hex, readField<uint32_t>(base, VrGame::FormId) & 0x00FFFFFFu) : std::string("?"), " '",
              label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1) ? label : "-", "'",
              !node ? " no3D" : (readField<uint32_t>(node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? " culled" : " SHOWN",
              reference == g_xreCockpit ? " (cockpit)" : "");
          }

          Logger::info(str::format("VR: Aircraft DIAG: helicopter HUD off, the cockpit's ", g_xreParts.size(), " parts:", list));
        }
      }

      g_xreTurned = delta != nullptr;

      if (!xreHudOff() && !g_xreInterior)
        xreHudShowAgain();

      if (uintptr_t cockpit = reference3D(g_xreCockpit)) {
        xreAnimateMap();

        uint32_t model = vrOptionsVertibirdModel();
        g_xreShells[1].path = model == 0 ? "Meshes\\XRocket\\FNVVR\\HullVR.nif" : vrOptionsVertibirdAirframe();
        g_xreShells[0].path = vrOptionsVertibirdCockpit();
        g_xreShells[1].origin = model == 0 ? VrVector3 { -VrCabinScreens::EyeX, -140.0f, -215.0f } : VrVector3 { 0.0f, 0.0f, -xreModelDrop() } + xreModelShift();
        g_xreShells[0].origin = VrVector3 { 0.0f, 0.0f, -xreModelDrop() } + xreModelShift();
        static uint32_t saidModel = ~0u;

        if (saidModel != model) {
          saidModel = model;
          Logger::info(str::format("VR: Aircraft: Vertibird model ", model, ": drawn at ", xreModelSize(), "x about its seat, the eyes ", xreModelDrop(),
                                   " units under the Vertibird's (its skids on its ground)"));
        }

        if (g_xreRotorsOn)
          g_xreRotorAngle = std::fmod(g_xreRotorAngle + g_xreFrameDt * 42.0f, 6.2831853f);

        for (XreShell& shell : g_xreShells) {
          VrVector3 origin = shell.origin;
          shell.origin = origin - g_xreWalk;
          xrePlaceShell(shell, cockpit);
          shell.origin = origin;
        }

        xreHideOldCabin(cockpit);
        xreRidersUpdate(eyes, cockpit, g_xreFrameDt);
      }
    }

    // Its way in has waits, a dark fade and its HUD lit a part at a time, 6.6 s before its controls. Each step its script takes in
    // order is let through as soon as the one before it has happened (nothing of it is skipped); only its take-off stays as it is
    struct XreEntry {
      double*  stage = nullptr;
      double*  delay = nullptr;
      uint32_t wait  = 0;
      uint32_t lifts = 0;
      void*    lift  = nullptr;
      bool     tried = false;
    };

    XreEntry g_xreEntry;

    // 09/11 (user, a print: "why is the one I fly still the old one?"; then "it is overlapped, delete the old one"): the aircraft parked on its pad is a reference of the mod's, with others
    // at the same spot (door knob, lit windows, strobes): all of what they draw hidden, their collision and activation as they are, the chosen one on it. The reference's axes are the
    // aircraft's own, its nose at +Y (its tail fins at -Y, the same as HullVR.nif's), the eyes at this point of it
    constexpr uint32_t XreGrounded = 0x012668;
    constexpr uint32_t XreGroundedOthers[] = { 0x01CF3C, 0x01CF3D, 0x01CF3E, 0x01CF3F, 0x01CF46, 0x01CF47, 0x01CF48 };
    const VrVector3    XreGroundedEyes = { VrCabinScreens::EyeX, 140.0f, 215.0f };

    constexpr uint32_t XreFormDisabled = 0x800;

    struct XreDress {
      const char* path;
      void*       node;
      const char* loaded;
    };

    XreDress g_xreDress[2] = { { nullptr, nullptr, nullptr }, { "Meshes\\XRocket\\FNVVR\\CabinVR.nif", nullptr, nullptr } };
    float    g_xreDressWait = 0.0f;
    bool     g_xreDressedOld = false;

    // 11/11 (user: call the Vertibird as the Titan's Drop Marker calls BT): while it comes down to where it was called,
    // its dress follows it every frame; once down there it is not taken back to the platform (the spot it was set on)
    bool      g_xreCallMoving = false;
    bool      g_xreCalledAway = false;
    VrVector3 g_xreCalledAt = { };

    // 09/11 (user: "I cannot get into the new aircraft, the button does not show"; they got in as soon as they chose the original): the prompt's target (ViewCaster, 0x00631D60) is
    // found by picking the geometry of what the ray meets, among it the reference's own 3D. So: the door knob, already drawn with no alpha, is never touched, and ours is not hung
    // on the parked reference, whose target it would be, in front of the knob, but beside the player's 3D as the other player's aircraft is; only geometry is hidden, never a node, which may hold collision
    void xreShowDrawn(uintptr_t object, bool show, uint32_t depth = 0) {
      if (!object || object == reinterpret_cast<uintptr_t>(g_xreDress[0].node) || object == reinterpret_cast<uintptr_t>(g_xreDress[1].node))
        return;

      uintptr_t node = vrGameAsNode(object);

      if (!node) {
        xreSetFlag(object, !show);
        return;
      }

      uintptr_t children = readField<uintptr_t>(node, VrGame::NodeChildren);
      uint32_t  count = readField<uint16_t>(node, VrGame::NodeChildCount);

      if (depth >= 8 || !children || !count || !VrGameMemory::readable(children, count * sizeof(uintptr_t)))
        return;

      for (uint32_t i = 0; i < count; i++)
        xreShowDrawn(reinterpret_cast<const uintptr_t*>(children)[i], show, depth + 1);
    }

    void* xreCloneModel(const char* path) {
      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      vrCrashTrace("load model", path);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, path, 0, 1, 0, 0, 0) : nullptr;

      if (!cached)
        return nullptr;

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
      reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    void xreDressGrounded(uintptr_t player, float dt) {
      g_xreDressWait -= dt;

      if ((g_xreDressWait > 0.0f && !g_xreCallMoving) || g_xreIndex < 0)
        return;

      g_xreDressWait = 0.1f;
      uintptr_t reference = xreForm(XreGrounded);
      uintptr_t root = reference ? reference3D(reference) : 0;
      uintptr_t own = reference3D(player);
      uintptr_t scene = own ? readField<uintptr_t>(own, VrGame::ObjectParent) : 0;
      uint32_t  model = vrOptionsVertibirdModel();
      bool      there = root && scene && !(readField<uint32_t>(reference, VrGame::FormFlags) & XreFormDisabled);

      g_xreDress[0].path = vrOptionsVertibirdAirframe();
      g_xreDress[1].path = vrOptionsVertibirdCockpit();

      for (XreDress& dress : g_xreDress) {
        if (dress.node && (model == 0 || dress.loaded != dress.path))
          xreTakeOff(dress.node);

        if (model == 0)
          continue;

        // Not until there is somewhere to put it
        if (!root && !dress.node)
          continue;

        if (dress.loaded != dress.path || !dress.node) {
          void* copy = xreCloneModel(dress.path);

          if (!copy) {
            Logger::warn(str::format("VR: Aircraft: ", dress.path, " was not read for the parked aircraft"));
            continue;
          }

          vrNodeAssign(&dress.node, copy);
          dress.loaded = dress.path;

          vrVisitGameObjects(reinterpret_cast<uintptr_t>(dress.node), ModelDepth, [] (uintptr_t node, uint32_t) {
            uintptr_t none = 0;
            std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectCollision), &none, sizeof(none));
          });
          Logger::info(str::format("VR: Aircraft: the parked aircraft wears ", dress.path));
        }

        auto node = reinterpret_cast<uintptr_t>(dress.node);

        if (!there) {
          xreSetFlag(node, true);
          continue;
        }

        uintptr_t was = readField<uintptr_t>(node, VrGame::ObjectParent);

        if (was != scene) {
          xreTakeOff(dress.node);

          if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
            uintptr_t none = 0;
            std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
          }

          vrCrashTrace("attach node", "vr_aircraft.cpp");

          xreMethod<AttachFn>(reinterpret_cast<void*>(scene), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(scene), dress.node, 1);
          holdParent(dress.node, scene);

          if (readField<uintptr_t>(node, VrGame::ObjectParent) != scene)
            continue;
        }

        // Where the reference is drawn
        float r[9];
        std::memcpy(r, reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(r));
        VrVector3 t = readField<VrVector3>(root, VrGame::ObjectWorldTranslation);
        const VrVector3 ge = VrVector3 { XreGroundedEyes.x, XreGroundedEyes.y, XreGroundedEyes.z - xreModelDrop() } + (model != 0 ? xreModelShift() : VrVector3 { });
        VrVector3 at = {
          t.x + r[0] * ge.x + r[1] * ge.y + r[2] * ge.z,
          t.y + r[3] * ge.x + r[4] * ge.y + r[5] * ge.z,
          t.z + r[6] * ge.x + r[7] * ge.y + r[8] * ge.z };
        at = at - readField<VrVector3>(scene, VrGame::ObjectWorldTranslation);
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), r, sizeof(r));
        xreSetFlag(node, false);
        if (vrJetIs(model))
          vrJetDress(node, true);   // 05/12: the jet parked: gear down, canopy open

        xrePlace(node, at, model != 0 ? xreModelSize() : 1.0f);
      }

      // Not to leave a bare pad if ours could not be read
      bool worn = model != 0 && g_xreDress[0].node && there && readField<uintptr_t>(reinterpret_cast<uintptr_t>(g_xreDress[0].node), VrGame::ObjectParent) == scene;

      if (worn || g_xreDressedOld) {
        if (root)
          xreShowDrawn(root, !worn);

        for (uint32_t id : XreGroundedOthers) {
          uintptr_t other = xreForm(id);
          uintptr_t drawn = other ? reference3D(other) : 0;

          xreShowDrawn(drawn, !worn);
        }

        g_xreDressedOld = worn;
      }
    }

    // 09/11 (user: "you did not set my aircraft's place on the platform, I cannot leave with it, it falls and explodes"): its script leaves it where it last came
    // down, at the platform's edge. Parked near the platform, it goes back to the middle of it, where the plugin has it: its references there, then each moved to
    // itself as its script does after a landing, for their 3D and collision
    constexpr float    XrePadX = 35058.887f, XrePadY = 142444.578f, XrePadZ = 5924.575f, XrePadAngle = 109.948f;
    constexpr uint32_t XrePadRefs[] = { 0x012668, 0x013E91, 0x01CF3C, 0x01CF3D, 0x01CF3E, 0x01CF3F, 0x01CF46, 0x01CF47, 0x01CF48 };
    // 09/11 (user: "a sudden FPS drop from yesterday to today"; the log: input, camera and aircraft 0.12 -> 3.5 ms a frame): what each part costs
    struct PartClock {
      const char* names[8] = { };
      double      sums[8] = { };
      uint32_t    frames = 0;
      std::chrono::steady_clock::time_point mark;

      void start() {
        mark = std::chrono::steady_clock::now();
      }

      void lap(int part, const char* name) {
        auto now = std::chrono::steady_clock::now();
        sums[part] += std::chrono::duration<double, std::milli>(now - mark).count();
        names[part] = name;
        mark = now;
      }

      void frame(const char* what) {
        if (++frames < 900)
          return;

        std::string text = str::format("VR: ", what, " per frame over 900 frames (ms):");

        for (int i = 0; i < 8; i++) {
          if (names[i])
            text += str::format(" ", names[i], " ", sums[i] / 900.0);

          sums[i] = 0.0;
        }

        Logger::info(text);
        frames = 0;
      }
    };

    PartClock g_xreClock;

    float g_xrePadOff = 0.0f, g_xrePadWait = 0.0f;
    bool  g_xreBoarded = false;
    bool  g_xreSendHome = false;
    void* g_xrePadHome = nullptr;
    // XRocketVPlatformPad, a persistent reference of the platform: the parked aircraft's place from it
    constexpr uint32_t XrePadAnchor = 0x00C31A;
    constexpr float    XrePadFromAnchorX = -20.304f, XrePadFromAnchorY = -87.110f, XrePadFromAnchorZ = 31.537f;
    constexpr float XreFullHealth = 2500.0f;
    int   g_xrePadStep = 0;
    bool  g_xrePadTried = false;
    void* g_xrePadPlace = nullptr;
    void* g_xrePadSettle = nullptr;

    // 10/11: its parked aircraft off while it is in the air, away from the platform, to be sent home
    bool  g_xreParkedOff = false;
    void* g_xreParkedSwitch = nullptr;

    void xreParkedSwitch(uintptr_t player, bool on) {
      if (!g_xreParkedSwitch)
        g_xreParkedSwitch = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nref rR\nint iM\nint iI\nBegin Function { rWho, fA, fB, fC }\n"
          "set iM to GetModIndex \"XRocket.esp\"\nset iI to 75368\nset rR to BuildRef iM iI\nif IsFormValid rR\nif fA == 1\nrR.Enable 0\nelse\nrR.Disable 0\nendif\nendif\nEnd\n");

      if (g_xreParkedSwitch)
        vrNvseRunRefNumbers(g_xreParkedSwitch, reinterpret_cast<void*>(player), on ? 1.0f : 0.0f, 0.0f, 0.0f);
    }

    // 10/11: out by its door, set beside it if its way out left him in its pieces
    bool  g_xreDoorOut = false;
    bool  g_xreDoorOutSaw = false;
    float g_xreDoorOutClock = 0.0f;
    void* g_xreDoorOutMove = nullptr;

    void xreDoorOutCheck(uintptr_t player, float dt) {
      // 10/11 (the log: out by its own key, Num Enter, not by ours): any start of its way out with it on the ground
      static float s_shutWas = 0.0f;
      float shutNow = xreGlobal(XreShutDown, 0.0f);

      if (s_shutWas < 0.5f && shutNow > 0.5f && !g_xreDoorOut && (std::fabs(xreGlobal(XreLanding, 0.0f) - 3.0f) < 0.5f || xreGlobal(XreFloorDist, 1e9f) < 3.0f * VrGameUnitsPerMetre)) {
        g_xreDoorOut = true;
        g_xreDoorOutSaw = false;
        g_xreDoorOutClock = 0.0f;
        Logger::info("VR: Aircraft: its way out started on the ground: where it sets him is looked at");
      }

      s_shutWas = shutNow;

      if (!g_xreDoorOut)
        return;

      g_xreDoorOutClock += dt;
      float shut = xreGlobal(XreShutDown, 0.0f);

      if (shut > 0.5f)
        g_xreDoorOutSaw = true;

      if (g_xreDoorOutClock > 20.0f) {
        g_xreDoorOut = false;
        Logger::info("VR: Aircraft: out by the door: its way out did not end within 20 s, he is left where he is");
        return;
      }

      // Its way out sets him at its step 6
      if (!g_xreDoorOutSaw || (shut > 0.5f && shut < 7.5f))
        return;

      g_xreDoorOut = false;
      uintptr_t root = reference3D(xreForm(XreGrounded));

      if (!root || !player)
        return;

      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(r));
      VrVector3 t = readField<VrVector3>(root, VrGame::ObjectWorldTranslation);
      VrVector3 g = readField<VrVector3>(player, VrGame::RefLocation) - t;
      const float o[3] = { r[0] * g.x + r[3] * g.y + r[6] * g.z, r[1] * g.x + r[4] * g.y + r[7] * g.z, r[2] * g.x + r[5] * g.y + r[8] * g.z };
      bool under = o[0] > -660.0f && o[0] < 660.0f && o[1] > -880.0f && o[1] < 520.0f && o[2] > -100.0f && o[2] < 620.0f;
      Logger::info(str::format("VR: Aircraft: out by the door, he is at ", o[0], " ", o[1], " ", o[2], " in the parked aircraft's frame (nose +Y)", under ? ": in its footprint, set beside it" : ""));

      if (!under)
        return;

      if (!g_xreDoorOutMove)
        g_xreDoorOutMove = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\nrWho.SetPos X fA\nrWho.SetPos Y fB\nrWho.SetPos Z fC\nrWho.ResetFallTime\nEnd\n");

      // On its left, ahead of the wing and its gear, out of the cabin's shell
      const float l[3] = { -300.0f, 150.0f, 20.0f };
      VrVector3 at = t + VrVector3 { r[0] * l[0] + r[1] * l[1] + r[2] * l[2], r[3] * l[0] + r[4] * l[1] + r[5] * l[2], r[6] * l[0] + r[7] * l[1] + r[8] * l[2] };

      if (g_xreDoorOutMove) {
        vrNvcoopRebasePlace(2000, VrNvcoopRebasePad, "out by the door: set beside the parked aircraft");  // 11/11 (passo 4)
        vrNvseRunRefNumbers(g_xreDoorOutMove, reinterpret_cast<void*>(player), at.x, at.y, at.z);
      }
    }

    // 10/11 (user: "my aircraft explodes, stuck, his flies"; "mine on the ground, elsewhere, not in conflict with his"):
    // in co-op the one who joined parks on the ground beside the platform (the host in its middle, where the plugin has
    // it): the first of a few places round it where a ray down meets the ground
    struct XreGuestPad {
      bool      known = false;
      bool      saidNone = false;
      float     wait = 0.0f;
      VrVector3 at = { };
      void*     place = nullptr;
    };

    XreGuestPad g_xreGuestPad;

    bool xreGuestPadKnown(float dt) {
      if (!vrNetIsGuest())
        return false;

      if (g_xreGuestPad.known)
        return true;

      g_xreGuestPad.wait -= dt;

      if (g_xreGuestPad.wait > 0.0f)
        return false;

      g_xreGuestPad.wait = 5.0f;
      const float u = VrGameUnitsPerMetre;
      const float a = XrePadAngle * 0.017453293f;
      const VrVector3 pad = { XrePadX, XrePadY, XrePadZ };
      const VrVector3 ahead = { std::sin(a), std::cos(a), 0.0f };
      const VrVector3 side  = { std::cos(a), -std::sin(a), 0.0f };
      const VrVector3 tries[] = { side * (30.0f * u), side * (-30.0f * u), ahead * (-30.0f * u), ahead * (30.0f * u),
                                  side * (45.0f * u), side * (-45.0f * u) };

      (void)tries;
      // 10/11 (user: "you put my aircraft by some crates, it blows up as I take off; put it in the middle of the street"):
      // every 30 degrees round the platform at 30, 45 and 60 m, the ground under 9 points of its footprint (17 by 14 m);
      // the flattest one taken, its points within 0.8 m of each other (crates, walls, a slope left out)
      VrVector3 best = { };
      float bestSpread = 1e9f;
      float bestDist = 0.0f;
      int tested = 0;

      for (float dist : { 30.0f, 45.0f, 60.0f }) {
        for (int k = 0; k < 12; k++) {
          float b = float(k) * 0.5235988f;
          VrVector3 middle = pad + (side * std::cos(b) + ahead * std::sin(b)) * (dist * u);
          float low = 1e9f, high = -1e9f;
          bool all = true;

          for (float fx : { -7.0f, 0.0f, 7.0f }) {
            for (float fy : { -9.0f, 0.0f, 8.0f }) {
              VrVector3 point = middle + side * (fx * u) + ahead * (fy * u);
              VrVector3 top    = point + VrVector3 { 0.0f, 0.0f, 30.0f * u };
              VrVector3 bottom = point - VrVector3 { 0.0f, 0.0f, 100.0f * u };
              float share = 1.0f;
              int hit = vrNetRay(top, bottom, share);

              if (hit < 0)
                return false;

              if (hit == 0) {
                all = false;
                break;
              }

              float z = top.z + (bottom.z - top.z) * share;
              low = std::min(low, z);
              high = std::max(high, z);
            }

            if (!all)
              break;
          }

          tested++;

          if (!all)
            continue;

          float spread = high - low;

          if (spread < bestSpread - 0.1f * u || (spread < bestSpread + 0.1f * u && dist < bestDist)) {
            bestSpread = spread;
            bestDist = dist;
            // 10/11 (the review: on a slope its high side was under the ground): on the highest of its points
            best = { middle.x, middle.y, high };
          }
        }
      }

      if (bestSpread < 1e8f) {
        VrVector3 at = best;
        Logger::info(str::format("VR: Aircraft: co-op: ", tested, " places tried round the platform; the flattest one's ground within ",
          bestSpread / u, " m", bestSpread < 0.8f * u ? "" : " (none flat: the best taken)"));
        g_xreGuestPad.at = at;
        g_xreGuestPad.known = true;
        std::string text = str::format("ref rWho\nfloat fI\nfloat fB\nfloat fC\nref rR\nint iM\nint iI\nBegin Function { rWho, fI, fB, fC }\n",
          "set iM to GetModIndex \"XRocket.esp\"\nset iI to fI\nset rR to BuildRef iM iI\nif IsFormValid rR\n",
          "rR.SetPos X ", std::to_string(at.x), "\nrR.SetPos Y ", std::to_string(at.y), "\nrR.SetPos Z ", std::to_string(at.z),
          "\nrR.SetAngle X 0\nrR.SetAngle Y 0\nrR.SetAngle Z ", std::to_string(XrePadAngle), "\nendif\nEnd\n");
        g_xreGuestPad.place = vrNvseCompile(text.c_str());
        Logger::info(str::format("VR: Aircraft: co-op, joined another's game: our aircraft parks on the ground at ", at.x, " ", at.y, " ", at.z,
          " (", vrLength(at - pad) / u, " m from the platform's middle, ", (at.z - XrePadZ) / u, " m under it; the host's stays in the middle)",
          g_xreGuestPad.place ? "" : ": its script did not compile"));
        return g_xreGuestPad.place != nullptr;
      }

      if (!g_xreGuestPad.saidNone) {
        g_xreGuestPad.saidNone = true;
        Logger::warn("VR: Aircraft: co-op: no ground found beside the platform for our aircraft, it stays in the middle (looked for again every 5 s)");
      }

      return false;
    }

    // 10/11 (user: "my aircraft explodes, stuck"; NVCoop.log: "Quests: detached 461 quest scripts (the host's game runs
    // the story)"): the Vertibird flies by its quests' scripts; in the game of one who joined, New Vegas Co-op takes them
    // off, and his aircraft stood there, its health going. Its own quests' scripts given back (only XRocket.esp's)
    struct XreQuestScript {
      uint32_t    quest;
      uint32_t    script;
      const char* name;
    };

    constexpr XreQuestScript XreQuestScripts[] = {
      { 0x00F965, 0x00D10A, "XRocketVertibirdHelper2" }, { 0x010245, 0x00EA4F, "XRocketVertiBirdQuest" },
      { 0x016E78, 0x016E77, "XRocketVertibirdHelper" },  { 0x01F343, 0x01ED45, "XRocketInitializeQuest" },
      { 0x006BBB, 0x006BBC, "XRocketMainQuest" },        { 0x00BD0E, 0x00BD0D, "XRocketVertibirdSetupGlobalsQuest" },
    };
    constexpr uintptr_t QuestScript = 0x1C;
    constexpr uintptr_t QuestFlags  = 0x3C;
    float    g_xreQuestsWait = 0.0f;
    uint32_t g_xreQuestsGiven = 0;
    bool     g_xreQuestsSaid = false;

    void xreQuestsBack(float dt) {
      g_xreQuestsWait -= dt;

      if (g_xreQuestsWait > 0.0f)
        return;

      g_xreQuestsWait = 2.0f;

      if (!vrNetIsGuest())
        return;

      std::string said;

      for (const XreQuestScript& q : XreQuestScripts) {
        uintptr_t quest  = xreForm(q.quest);
        uintptr_t script = xreForm(q.script);

        if (!quest || !script || !VrGameMemory::readable(quest, QuestFlags + 1))
          continue;

        uintptr_t has = readField<uintptr_t>(quest, QuestScript);

        if (!g_xreQuestsSaid)
          said += str::format(" ", q.name, " (running ", readField<uint8_t>(quest, QuestFlags) & 1, ", its script ", has == script ? "on" : has ? "another" : "off", ")");

        // (10/11, the audit: given back for good, its Main/Initialize/Setup ran the host's story's way): only while we fly
        if (has == script || !vrAircraftPiloting())
          continue;

        std::memcpy(reinterpret_cast<void*>(quest + QuestScript), &script, sizeof(script));

        if (g_xreQuestsGiven++ < 30)
          Logger::info(str::format("VR: Aircraft: co-op, joined another's game: ", q.name, "'s script given back here (it was ",
            has ? "another" : "taken off", "): the Vertibird flies by it"));
      }

      if (!g_xreQuestsSaid && !said.empty()) {
        g_xreQuestsSaid = true;
        Logger::info("VR: Aircraft: co-op, joined another's game, XRE's quests as found:" + said);
      }

      // 10/11 (the log: its three flight quests "running 0" here, the co-op keeps the host's quests' states; flying ours
      // its health went 708 -> 4 taking off, its collision on): while we fly ours, they run
      static const uint32_t FlightQuests[] = { 0x010245, 0x016E78, 0x00F965 };
      static uint32_t started = 0;

      // 10/11 (the review): the ones we set running, stopped again once we are out of it
      static bool setHere[3] = { };

      if (!vrAircraftPiloting()) {
        for (uint32_t q = 0; q < 3; q++) {
          uintptr_t quest = setHere[q] ? xreForm(FlightQuests[q]) : 0;

          if (quest && VrGameMemory::readable(quest, QuestFlags + 1)) {
            uint8_t flags = readField<uint8_t>(quest, QuestFlags) & uint8_t(~1u);
            std::memcpy(reinterpret_cast<void*>(quest + QuestFlags), &flags, sizeof(flags));
          }

          setHere[q] = false;
        }
      }

      if (vrAircraftPiloting()) {
        for (uint32_t q = 0; q < 3; q++) {
          uint32_t id = FlightQuests[q];
          uintptr_t quest = xreForm(id);

          if (!quest || !VrGameMemory::readable(quest, QuestFlags + 1))
            continue;

          uint8_t flags = readField<uint8_t>(quest, QuestFlags);

          if (flags & 1)
            continue;

          flags |= 1;
          std::memcpy(reinterpret_cast<void*>(quest + QuestFlags), &flags, sizeof(flags));
          setHere[q] = true;

          if (started++ < 30)
            Logger::info(str::format("VR: Aircraft: co-op, joined another's game: its quest ", std::hex, id, std::dec, " was not running here: run while we fly"));
        }
      }
    }

    // 10/11 (user: "going up the platform only his body goes up, the platform not with it"): the XRE's lifts run by their
    // switch's object script in each game alone; one started in either game is started in the other's too (each game's
    // own then moves it, and whoever stands on it there)
    // 10/11 (user: "I fly his aircraft, he flies mine"): our parked aircraft's home taken from the other player's (the two
    // swapped their spots): its place, its heading, its own placing script
    struct XreHomeOverride {
      bool      on = false;
      VrVector3 at = { };
      float     yaw = 0.0f;
      void*     place = nullptr;
    };

    XreHomeOverride g_xreHome;

    constexpr uint32_t XreLifts[] = { 0x00D531, 0x01007A, 0x01142C, 0x0100A3, 0x010CE5, 0x010DDF, 0x0126D3, 0x0126F6 };
    constexpr uint32_t XreLiftCount = sizeof(XreLifts) / sizeof(XreLifts[0]);
    int    g_xreLiftStage[XreLiftCount] = { };
    double g_xreLiftQuietUntil[XreLiftCount] = { };
    double g_xreLiftFloorTold[XreLiftCount] = { };
    float  g_xreLiftWait = 0.0f;
    double g_xreLiftClock = 0.0;
    void*  g_xreLiftPress = nullptr;
    bool   g_xreLiftPressTried = false;

    void xreLiftsWatch(uintptr_t player, float dt) {
      g_xreLiftClock += dt;
      g_xreLiftWait -= dt;

      if (g_xreLiftWait > 0.0f)
        return;

      g_xreLiftWait = 0.1f;
      VrVector3 own = readField<VrVector3>(player, VrGame::RefLocation);

      for (uint32_t i = 0; i < XreLiftCount; i++) {
        uintptr_t lift = xreForm(XreLifts[i]);

        if (!lift || !VrGameMemory::readable(lift, VrGame::RefLocation + sizeof(VrVector3))
         || vrLength(readField<VrVector3>(lift, VrGame::RefLocation) - own) > 400.0f * VrGameUnitsPerMetre)
          continue;

        double* stage = refVariable(lift, "ElevatorStage");
        double* floor = refVariable(lift, "ElevatorFloor");

        if (!stage || !floor)
          continue;

        int now = int(*stage);

        // Started here (not by the other player's, just now): told to him, with the floor it leaves
        if (g_xreLiftStage[i] == 0 && now > 0 && g_xreLiftClock >= g_xreLiftQuietUntil[i]) {
          vrNetNoteLift(uint8_t(i), uint8_t(*floor));
          Logger::info(str::format("VR: Aircraft: the platform's lift ", i, " starts here from floor ", int(*floor), ": started in the other player's game too"));
        }

        g_xreLiftStage[i] = now;

        // 10/11 (the review: each save has its own lift floor, the first ride after joining missed): the host tells his
        // idle lifts' floors every 2 s; the guest's follows
        if (now == 0 && !vrNetIsGuest() && vrNetHasPeers() && g_xreLiftClock >= g_xreLiftFloorTold[i] && reference3D(lift)) {
          g_xreLiftFloorTold[i] = g_xreLiftClock + 2.0;
          vrNetNoteLift(uint8_t(0x80 | i), uint8_t(*floor));
        }
      }
    }

  }

  bool vrAircraftParkedSpot(VrVector3& at, float& yawDegrees, float& health) {
    if (g_xreIndex < 0 || vrAircraftPiloting())
      return false;

    uintptr_t parked = xreForm(XreGrounded);

    if (!parked || !VrGameMemory::readable(parked, VrGame::RefLocation + sizeof(VrVector3)) || (readField<uint32_t>(parked, VrGame::FormFlags) & XreFormDisabled))
      return false;

    at = readField<VrVector3>(parked, VrGame::RefLocation);
    yawDegrees = readField<float>(parked, RefAngles + 8) * 57.29578f;
    health = xreGlobal(XreHealth, XreFullHealth);
    return std::isfinite(at.x) && std::isfinite(yawDegrees);
  }


  // 05/12 night (perf-0512, d3d9.vrAircraftModelPreload): on the main menu, the chosen Vertibird model's airframe and cockpit read once
  // by the game's model loader and held (one reference each), so a call's xreCloneModel clones from the cache instead of reading the file
  void vrAircraftModelPreload() {
    static bool done = false;
    static void* held[2] = { };

    if (done)
      return;

    done = true;

    if (!vrOptionsVertibirdModel()) {
      Logger::info("VR: Main menu warm-up: no Vertibird model chosen: nothing to read ahead (d3d9.vrAircraftModelPreload)");
      return;
    }

    void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, sizeof(void*)) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
    const char* paths[2] = { vrOptionsVertibirdAirframe(), vrOptionsVertibirdCockpit() };
    std::string said;

    for (uint32_t i = 0; i < 2 && loader; i++) {
      if (!paths[i] || !*paths[i])
        continue;

      auto from = std::chrono::steady_clock::now();
      vrCrashTrace("preload model", paths[i]);
      void* cached = reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, paths[i], 0, 1, 0, 0, 0);

      if (cached)
        vrNodeAssign(&held[i], cached);

      said += str::format(said.empty() ? "" : ", ", paths[i], cached ? " " : " NOT READ ",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(), " ms");
    }

    Logger::info(str::format("VR: Main menu warm-up: the Vertibird model read ahead and held: ", said.empty() ? std::string("(none)") : said,
      " (in play a call read them: 11-21 ms; d3d9.vrAircraftModelPreload)"));
  }


  void vrAircraftSetHome(bool on, const VrVector3& at, float yawDegrees, float health) {
    if (!on) {
      if (g_xreHome.on)
        Logger::info("VR: Aircraft: our parked aircraft's own home back");

      g_xreHome.on = false;
      return;
    }

    std::string text = str::format("ref rWho\nfloat fI\nfloat fB\nfloat fC\nref rR\nint iM\nint iI\nBegin Function { rWho, fI, fB, fC }\n",
      "set iM to GetModIndex \"XRocket.esp\"\nset iI to fI\nset rR to BuildRef iM iI\nif IsFormValid rR\n",
      "rR.SetPos X ", std::to_string(at.x), "\nrR.SetPos Y ", std::to_string(at.y), "\nrR.SetPos Z ", std::to_string(at.z),
      "\nrR.SetAngle X 0\nrR.SetAngle Y 0\nrR.SetAngle Z ", std::to_string(yawDegrees), "\nendif\nEnd\n");
    g_xreHome.place = vrNvseCompile(text.c_str());
    g_xreHome.at = at;
    g_xreHome.yaw = yawDegrees;
    g_xreHome.on = g_xreHome.place != nullptr;
    // 11/11: a spot swapped after a call: the swap's spot is its home
    g_xreCalledAway = false;
    // Moved there now (the return to its home waits for its own time otherwise)
    g_xrePadWait = 0.0f;
    g_xrePadOff = 10.0f;

    if (std::isfinite(health) && health > 0.0f && health <= XreFullHealth * 2.0f)
      xreSetGlobal(XreHealth, health);

    Logger::info(str::format("VR: Aircraft: spots swapped with the other player: our parked aircraft's home at ", at.x, " ", at.y, " ", at.z,
      ", heading ", yawDegrees, ", its health ", health, g_xreHome.on ? "" : " (its placing did not compile)"));
  }


  void vrXreLiftHeard(uint8_t index, uint8_t fromFloor) {
    uintptr_t player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

    // 10/11: the host's idle lift's floor: ours, idle on the other floor, sent there empty (a ride of its own)
    if (index & 0x80) {
      index &= 0x7F;

      if (index >= XreLiftCount || g_xreIndex < 0 || !player || !vrNetIsGuest())
        return;

      uintptr_t lift = xreForm(XreLifts[index]);
      double* stage = lift && reference3D(lift) ? refVariable(lift, "ElevatorStage") : nullptr;
      double* floor = lift ? refVariable(lift, "ElevatorFloor") : nullptr;

      if (!stage || !floor || *stage != 0.0 || int(*floor) == int(fromFloor) || g_xreLiftClock < g_xreLiftQuietUntil[index])
        return;

      Logger::info(str::format("VR: Aircraft: the platform's lift ", int(index), " is on floor ", int(fromFloor), " in the host's game, ",
        int(*floor), " here: sent there"));
      fromFloor = uint8_t(*floor);
    }

    if (index >= XreLiftCount || g_xreIndex < 0 || !player)
      return;

    uintptr_t lift = xreForm(XreLifts[index]);
    double* stage = lift ? refVariable(lift, "ElevatorStage") : nullptr;
    double* floor = lift ? refVariable(lift, "ElevatorFloor") : nullptr;

    if (!stage || !floor) {
      Logger::info(str::format("VR: Aircraft: the other player started the platform's lift ", int(index), ": not loaded here"));
      return;
    }

    if (*stage != 0.0 || int(*floor) != int(fromFloor)) {
      Logger::info(str::format("VR: Aircraft: the other player started the platform's lift ", int(index), " from floor ", int(fromFloor),
        "; here it is ", *stage != 0.0 ? "moving already" : "on the other floor already", ": left as it is"));
      return;
    }

    if (!g_xreLiftPressTried) {
      g_xreLiftPressTried = true;
      g_xreLiftPress = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iM\nint iI\nref rR\nBegin Function { rWho, fA, fB, fC }\n"
        "set iM to GetModIndex \"XRocket.esp\"\nset iI to fA\nset rR to BuildRef iM iI\nif IsFormValid rR\nrR.Activate rWho 1\nendif\nEnd\n");

      if (!g_xreLiftPress)
        Logger::warn("VR: Aircraft: the lift's start did not compile: the other player's lift does not move here");
    }

    if (!g_xreLiftPress)
      return;

    // Not loaded here (no 3D): left (it would ride later, when we come)
    if (!reference3D(lift)) {
      Logger::info(str::format("VR: Aircraft: the other player started the platform's lift ", int(index), ": its 3D not loaded here, left"));
      return;
    }

    // Not told back to him as ours
    g_xreLiftQuietUntil[index] = g_xreLiftClock + 2.0;
    vrNvseRunRefNumbers(g_xreLiftPress, reinterpret_cast<void*>(player), float(XreLifts[index]), 0.0f, 0.0f);

    // 10/11 (the review: its script refuses to start with our own player 1 to 6 m from it, and crushes him if he is under
    // it while it comes down): refused, started by hand (its static pieces off, its moving ones on, as its OnActivate
    // does); not carrying us, never crushing us (PlayerOnElevator 2: neither of its two cases)
    double* onIt = refVariable(lift, "PlayerOnElevator");
    bool forced = false;

    if (*stage == 0.0) {
      static void* swap = nullptr;
      static bool  swapTried = false;

      if (!swapTried) {
        swapTried = true;
        swap = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iM\nint iI\nref rR\nref rF\nref rM\nref rScrpt\nref rG\nref rN\n"
          "Begin Function { rWho, fA, fB, fC }\nset iM to GetModIndex \"XRocket.esp\"\nset iI to fA\nset rR to BuildRef iM iI\n"
          "if IsFormValid rR == 0\nreturn\nendif\nset rF to rR.GetLinkedRef\nset rM to rF.GetLinkedRef\nset rScrpt to rM.GetLinkedRef\n"
          "set rG to rScrpt.GetLinkedRef\nset rN to rG.GetLinkedRef\nrF.Disable 0\nrR.Disable 0\nrM.Disable 0\nrG.Enable 0\nrS.Enable 0\nrN.Enable 0\nEnd\n");
      }

      if (swap) {
        vrNvseRunRefNumbers(swap, reinterpret_cast<void*>(player), float(XreLifts[index]), 0.0f, 0.0f);
        double* travel = refVariable(lift, "TravelPos");
        double* speed = refVariable(lift, "Velocity");

        if (travel)
          *travel = 0.0;

        if (speed)
          *speed = 0.0;

        if (onIt)
          *onIt = 2.0;

        *stage = 1.0;
        forced = true;
      }
    } else if (onIt && *onIt == 0.0) {
      *onIt = 2.0;
    }

    Logger::info(str::format("VR: Aircraft: the other player started the platform's lift ", int(index), " from floor ", int(fromFloor), ": started here too",
      forced ? " (by hand: its script refused with us near it)" : "", onIt && *onIt == 1.0 ? ", we ride it" : ", not carrying nor crushing us"));
  }

  namespace {

    void xreReturnToPad(uintptr_t player, float dt) {
      bool on = xreGlobal(XreFlight, 0.0f) > 0.0f;
      // 10/11: the one who joined parks beside the platform, on the ground
      bool guest = xreGuestPadKnown(dt);
      // 10/11: a spot swapped with the other player's first
      bool home2 = g_xreHome.on && g_xreHome.place;
      const float padX = home2 ? g_xreHome.at.x : guest ? g_xreGuestPad.at.x : XrePadX;
      const float padY = home2 ? g_xreHome.at.y : guest ? g_xreGuestPad.at.y : XrePadY;
      const float padZ = home2 ? g_xreHome.at.z : guest ? g_xreGuestPad.at.z : XrePadZ;
      void* placeHome = home2 ? g_xreHome.place : guest && g_xreGuestPad.place ? g_xreGuestPad.place : g_xrePadPlace;
      g_xrePadOff = on ? 0.0f : g_xrePadOff + dt;
      g_xrePadWait -= dt;

      // 11/11: called somewhere by the player's flare: it stays there until it flies again
      if (on)
        g_xreCalledAway = false;

      // Out of it in the air: the mod's way out enables it where the aircraft was. Off at once, out of the way of those falling by it
      if (g_xreSendHome && !g_xreParkedOff) {
        uintptr_t parked = xreForm(XreGrounded);

        if (parked && !(readField<uint32_t>(parked, VrGame::FormFlags) & XreFormDisabled)) {
          VrVector3 at = readField<VrVector3>(parked, VrGame::RefLocation);
          float dx = at.x - padX, dy = at.y - padY;

          if (dx * dx + dy * dy > 60.0f * 60.0f || std::fabs(at.z - padZ) > 200.0f) {
            xreParkedSwitch(player, false);
            g_xreParkedOff = true;
            Logger::info(str::format("VR: Aircraft: its parked aircraft came on in the air (", at.x, " ", at.y, " ", at.z, "): off until it is at the platform"));
          }
        }
      }

      if (g_xrePadStep == 2) {
        if (g_xrePadWait > 0.0f)
          return;

        for (uint32_t id : XrePadRefs)
          vrNvseRunRefNumbers(placeHome ? placeHome : g_xrePadPlace, reinterpret_cast<void*>(player), float(id), 0.0f, 0.0f);

        g_xrePadStep = 1;
        g_xrePadWait = 0.3f;
        return;
      }

      if (g_xrePadStep == 1) {
        if (g_xrePadWait > 0.0f)
          return;

        for (uint32_t id : XrePadRefs)
          vrNvseRunRefNumbers(g_xrePadSettle, reinterpret_cast<void*>(player), float(id), 0.0f, 0.0f);

        if (g_xreParkedOff) {
          g_xreParkedOff = false;
          xreParkedSwitch(player, true);
          Logger::info("VR: Aircraft: its parked aircraft on again, at the platform");
        }

        g_xrePadStep = 0;
        g_xrePadWait = 2.0f;
        return;
      }

      if (on || g_xrePadOff < (g_xreSendHome ? 6.0f : 5.0f) || g_xrePadWait > 0.0f)
        return;

      // 11/11: where the player's flare called it (and still there): not taken back to the platform
      if (g_xreCalledAway && !g_xreSendHome) {
        uintptr_t called = xreForm(XreGrounded);

        if (g_xreCallMoving || (called && vrLength(readField<VrVector3>(called, VrGame::RefLocation) - g_xreCalledAt) < 3.0f * VrGameUnitsPerMetre))
          return;

        g_xreCalledAway = false;
      }

      g_xrePadWait = 1.0f;
      uintptr_t reference = xreForm(XreGrounded);
      bool home = g_xreSendHome;

      if (!reference || (!home && (readField<uint32_t>(reference, VrGame::FormFlags) & XreFormDisabled)))
        return;

      VrVector3 at = readField<VrVector3>(reference, VrGame::RefLocation);
      float dx = at.x - padX, dy = at.y - padY;
      float flat = dx * dx + dy * dy;

      // 10/11: at its place (the guest's: on the ground, its height there)
      if (!home && ((flat < 60.0f * 60.0f && std::fabs(at.z - padZ) < 200.0f) || flat > (guest || home2 ? 8400.0f * 8400.0f : 3500.0f * 3500.0f) || std::fabs(at.z - padZ) > 3500.0f))
        return;

      if (!g_xrePadTried) {
        g_xrePadTried = true;
        const std::string head = "ref rWho\nfloat fI\nfloat fB\nfloat fC\nref rR\nint iM\nint iI\nBegin Function { rWho, fI, fB, fC }\n"
          "set iM to GetModIndex \"XRocket.esp\"\nset iI to fI\nset rR to BuildRef iM iI\nif IsFormValid rR\n";
        g_xrePadPlace = vrNvseCompile((head + "rR.SetPos X " + std::to_string(XrePadX) + "\nrR.SetPos Y " + std::to_string(XrePadY) + "\nrR.SetPos Z " + std::to_string(XrePadZ)
          + "\nrR.SetAngle X 0\nrR.SetAngle Y 0\nrR.SetAngle Z " + std::to_string(XrePadAngle) + "\nendif\nEnd\n").c_str());
        g_xrePadSettle = vrNvseCompile((head + "rR.MoveTo rR\nendif\nEnd\n").c_str());
        g_xrePadHome = vrNvseCompile((head + "ref rP\nset rP to BuildRef iM " + std::to_string(XrePadAnchor) + "\nif IsFormValid rP\nrR.MoveTo rP "
          + std::to_string(XrePadFromAnchorX) + " " + std::to_string(XrePadFromAnchorY) + " " + std::to_string(XrePadFromAnchorZ) + "\nendif\nendif\nEnd\n").c_str());

        if (!g_xrePadPlace || !g_xrePadSettle)
          Logger::warn("VR: Aircraft: the move back to the platform did not compile");
      }

      if (!g_xrePadPlace || !g_xrePadSettle)
        return;

      // Shot down far off, it is taken back to the platform's cell first; close by, it is set straight there
      if (home && g_xrePadHome) {
        for (uint32_t id : XrePadRefs)
          vrNvseRunRefNumbers(g_xrePadHome, reinterpret_cast<void*>(player), float(id), 0.0f, 0.0f);

        g_xrePadStep = 2;
        g_xrePadWait = 0.3f;
        g_xreSendHome = false;
        Logger::info(str::format("VR: Aircraft: after its crash the aircraft waits at the platform (it was ", std::sqrt(flat) / VrGameUnitsPerMetre, " m from it)"));
        return;
      }

      g_xreSendHome = false;

      for (uint32_t id : XrePadRefs)
        vrNvseRunRefNumbers(placeHome ? placeHome : g_xrePadPlace, reinterpret_cast<void*>(player), float(id), 0.0f, 0.0f);

      g_xrePadStep = 1;
      g_xrePadWait = 0.3f;
      Logger::info(str::format("VR: Aircraft: the parked aircraft was ", std::sqrt(flat) / VrGameUnitsPerMetre, " m from ",
        guest ? "our place beside the platform (co-op, joined another's game)" : "the platform's middle", ": moved back to it"));
    }

    // 11/11 (user: "call the aircraft as the Titan's Drop Marker calls BT"): FNVVR's own "Sinalizador do Vertibird" (FNVVR -
    // Chamar Vertibird.esp) fired, the parked aircraft comes down from the sky ahead of the player, its door towards him.
    // XRE has one aircraft: XRocketVertibird1DoorKnob and the 8 references linked from it, all at one spot (XrePadRefs).
    // Its script takes off from where they stand (GroundedBird's place and heading), so of its state only "on its
    // platform" is set off. Moved as its own script moves them after a landing: MoveTo (the cell), SetPos/SetAngle, then
    // each MoveTo itself (its 3D and collision)
    constexpr uint32_t XreOnPlatform  = 0x016BD5;   // RVertibirdOnPlatform
    constexpr uint32_t XreOnPlatform2 = 0x00F956;   // ROnPlatform
    constexpr float    XreCallHeight  = 40.0f;      // m over its spot it comes down from
    constexpr float    XreCallFall    = 4.0f;       // s coming down
    constexpr float    XreCallNear    = 30.0f;      // m: nearer than this it is not called
    constexpr char     XreCallBlades[] = "Data\\Sound\\fx\\XRocket\\XREVertibird\\XRocketVertibirdBlades700rpm_5st_Amb.wav";

    struct XreCall {
      bool      asked = false;
      float     heading = 0.0f;   // the shot's, radians
      int       stage = 0;        // 0 none, 1 set high over its spot, 2 coming down, 3 down, settling
      float     clock = 0.0f;
      VrVector3 to = { };
      float     yaw = 0.0f;       // degrees (SetAngle Z)
      bool      tried = false;
      void*     move = nullptr;
      void*     pos = nullptr;
      void*     angle = nullptr;
      void*     settle = nullptr;
      void*     say = nullptr;
      bool      sayTried = false;
      float     sound = 0.0f;     // s the blades are still heard
      bool      soundOn = false;
      uint32_t  calls = 0;
      // 30/11 (the vehicle menu: "it appears right in front of me"): put on its spot at once, no descent from 40 m, no rotor sound
      bool      instant = false;
      // 14/11 (online: "I tried to get into the Vertibird, nothing appeared to enter"; no activation of it in the log): its
      // door knob healed after it lands as XRocketVertibirdDoorKnobScript heals it after a load (Disable, MoveTo itself,
      // Enable: its collision, the activation's pick, follows); stages 4-6 (d3d9.vrVertibirdCallHealKnob)
      void*     knobOff = nullptr;
      void*     knobOn = nullptr;
    };

    XreCall g_xreCall;
    bool g_xreCallHealKnob = true;

    void xreCallSay(uintptr_t player, int code, float number = 0.0f) {
      XreCall& c = g_xreCall;

      if (!c.sayTried) {
        c.sayTried = true;
        c.say = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "if fA == 1\nMessageEx \"Vertibird a caminho: pousa a %.0f m daqui\" fB\n"
          "elseif fA == 2\nMessageEx \"Nao da para chamar o Vertibird em lugar fechado\"\n"
          "elseif fA == 3\nMessageEx \"O Vertibird esta em voo ou em uso\"\n"
          "elseif fA == 4\nMessageEx \"Vertibird nao encontrado: precisa do XRE Vertibird instalado\"\n"
          "elseif fA == 5\nMessageEx \"Sem lugar plano e livre para o Vertibird pousar aqui\"\n"
          "elseif fA == 6\nMessageEx \"O Vertibird ja esta aqui perto (%.0f m)\" fB\n"
          "elseif fA == 7\nMessageEx \"Vertibird pousado: entre pela porta\"\n"
          "elseif fA == 8\nMessageEx \"O Vertibird esta ocupado, tente de novo daqui a pouco\"\n"
          "endif\nEnd\n");

        if (!c.say)
          Logger::warn("VR: Vertibird call: its messages did not compile (nothing shown on the screen)");
      }

      if (c.say && player)
        vrNvseRunRefNumbers(c.say, reinterpret_cast<void*>(player), float(code), number, 0.0f);
    }

    bool xreCallScripts() {
      XreCall& c = g_xreCall;

      if (!c.tried) {
        c.tried = true;
        const std::string head = "ref rWho\nfloat fI\nfloat fA\nfloat fB\nfloat fC\nref rR\nint iM\nint iI\nBegin Function { rWho, fI, fA, fB, fC }\n"
          "set iM to GetModIndex \"XRocket.esp\"\nif iM >= 255\nSetFunctionValue 0\nreturn\nendif\n"
          "set iI to fI\nset rR to BuildRef iM iI\nif IsFormValid rR == 0\nSetFunctionValue 0\nreturn\nendif\n";
        c.move   = vrNvseCompile((head + "rR.MoveTo rWho fA fB fC\nSetFunctionValue 1\nEnd\n").c_str());
        c.pos    = vrNvseCompile((head + "rR.SetPos X fA\nrR.SetPos Y fB\nrR.SetPos Z fC\nSetFunctionValue 1\nEnd\n").c_str());
        c.angle  = vrNvseCompile((head + "rR.SetAngle X 0\nrR.SetAngle Y 0\nrR.SetAngle Z fA\nSetFunctionValue 1\nEnd\n").c_str());
        c.settle = vrNvseCompile((head + "rR.MoveTo rR\nSetFunctionValue 1\nEnd\n").c_str());
        c.knobOff = vrNvseCompile((head + "rR.Disable 0\nSetFunctionValue 1\nEnd\n").c_str());
        c.knobOn  = vrNvseCompile((head + "rR.Enable 0\nSetFunctionValue 1\nEnd\n").c_str());

        if (!c.knobOff || !c.knobOn)
          Logger::warn("VR: Vertibird call: the door knob's heal scripts did not compile: its door is left as the move leaves it");

        if (!c.move || !c.pos || !c.angle || !c.settle)
          Logger::warn(str::format("VR: Vertibird call: its scripts did not compile (move ", c.move != nullptr, ", place ", c.pos != nullptr,
            ", turn ", c.angle != nullptr, ", settle ", c.settle != nullptr, "): it cannot be called"));
      }

      return c.move && c.pos && c.angle && c.settle;
    }

    // Each of its references; how many took it
    uint32_t xreCallEach(uintptr_t player, void* script, float a, float b, float c) {
      uint32_t done = 0;

      for (uint32_t id : XrePadRefs) {
        double result = 0.0;

        if (vrNvseNumberRefNumbers(script, reinterpret_cast<void*>(player), float(id), a, b, c, result) && result > 0.5)
          done++;
      }

      return done;
    }

    void xreCallStart(uintptr_t player) {
      XreCall& c = g_xreCall;
      const float u = VrGameUnitsPerMetre;
      c.calls++;

      if (c.stage != 0) {
        Logger::info("VR: Vertibird call: fired again while it is coming down: left as it is");
        return;
      }

      if (g_xreIndex < 0) {
        Logger::info(g_xreIndex == -2 ? "VR: Vertibird call: refused, XRocket.esp is not loaded" : "VR: Vertibird call: refused, XRocket.esp not looked for yet");
        xreCallSay(player, 4);
        return;
      }

      uintptr_t cell = readField<uintptr_t>(player, RefParentCell);

      if (!cell || !VrGameMemory::readable(cell, 0xC4) || (readField<uint8_t>(cell, 0x24) & 1)) {
        Logger::info("VR: Vertibird call: refused, the player is in an interior");
        xreCallSay(player, 2);
        return;
      }

      double* starting = xreVariable(XreQuest, "StartFlight");
      float flight = xreGlobal(XreFlight, 0.0f), shut = xreGlobal(XreShutDown, 0.0f), startup = xreGlobal(XreStartup, 0.0f);

      if (std::fabs(flight) > 0.5f || shut > 0.5f || startup > 0.5f || (starting && *starting > 0.5) || vrAircraftPiloting()) {
        Logger::info(str::format("VR: Vertibird call: refused, it is in use (XRocketFlight ", flight, ", RShutDown ", shut, ", XRocketStartup ", startup,
          ", StartFlight ", starting ? *starting : -1.0, ", piloting ", vrAircraftPiloting(), ")"));
        xreCallSay(player, 3);
        return;
      }

      if (g_xreSendHome || g_xrePadStep != 0 || g_xreParkedOff) {
        Logger::info(str::format("VR: Vertibird call: refused, FNVVR is moving it already (sent home ", g_xreSendHome, ", platform step ", g_xrePadStep,
          ", switched off ", g_xreParkedOff, ")"));
        xreCallSay(player, 8);
        return;
      }

      uintptr_t knob = xreForm(XrePadRefs[1]);
      uintptr_t grounded = xreForm(XreGrounded);

      if (!knob || !grounded || !VrGameMemory::readable(grounded, VrGame::RefLocation + sizeof(VrVector3))) {
        Logger::info(str::format("VR: Vertibird call: refused, its references were not found (door knob ", knob != 0, ", aircraft ", grounded != 0, ")"));
        xreCallSay(player, 4);
        return;
      }

      if (readField<uint32_t>(grounded, VrGame::FormFlags) & XreFormDisabled) {
        Logger::info("VR: Vertibird call: refused, the parked aircraft is switched off (in use by its scripts)");
        xreCallSay(player, 8);
        return;
      }

      const VrVector3 feet = readField<VrVector3>(player, VrGame::RefLocation);
      const VrVector3 parked = readField<VrVector3>(grounded, VrGame::RefLocation);
      float away = std::hypot(parked.x - feet.x, parked.y - feet.y) / u;

      if (away < XreCallNear && std::fabs(parked.z - feet.z) < 10.0f * u) {
        Logger::info(str::format("VR: Vertibird call: refused, it stands ", away, " m from the player already"));
        xreCallSay(player, 6, away);
        return;
      }

      if (!xreCallScripts()) {
        xreCallSay(player, 8);
        return;
      }

      // Its spot: ahead along the shot (then aside, nearer, further), its door (its left, -X) towards the player; the
      // ground under 9 points of its footprint (17 by 14 m, as the co-op's spot beside the platform), those within 1 m
      // of each other taken at once, else the flattest within 2 m. Its height is the highest of them (a slope's high
      // side not under the ground)
      const float angles[] = { 0.0f, 25.0f, -25.0f, 50.0f, -50.0f, 80.0f, -80.0f };
      const float dists[]  = { 18.0f, 15.0f, 22.0f, 26.0f, 12.0f };
      VrVector3 best = { };
      float bestSpread = 1e9f, bestYaw = 0.0f, bestDist = 0.0f, bestAngle = 0.0f;
      int tested = 0, steep = 0, blocked = 0;
      bool noRay = false, good = false;

      for (float angle : angles) {
        for (float dist : dists) {
          float h = c.heading + angle * 0.017453293f;
          VrVector3 middle = feet + VrVector3 { std::sin(h), std::cos(h), 0.0f } * (dist * u);
          float yaw = h - 1.5707963f;
          VrVector3 side  = { std::cos(yaw), -std::sin(yaw), 0.0f };
          VrVector3 ahead = { std::sin(yaw), std::cos(yaw), 0.0f };
          float low = 1e9f, high = -1e9f;
          bool all = true;

          for (float fx : { -7.0f, 0.0f, 7.0f }) {
            for (float fy : { -9.0f, 0.0f, 8.0f }) {
              VrVector3 point = middle + side * (fx * u) + ahead * (fy * u);
              VrVector3 top    = { point.x, point.y, feet.z + XreCallHeight * u };
              VrVector3 bottom = { point.x, point.y, feet.z - 40.0f * u };
              float share = 1.0f;
              int hit = vrNetRay(top, bottom, share);

              if (hit < 0) {
                noRay = true;
                break;
              }

              if (hit == 0) {
                all = false;
                break;
              }

              float z = top.z + (bottom.z - top.z) * share;
              low = std::min(low, z);
              high = std::max(high, z);
            }

            if (!all || noRay)
              break;
          }

          if (noRay)
            break;

          tested++;

          if (!all) {
            blocked++;
            continue;
          }

          if (std::fabs(high - feet.z) > 12.0f * u || std::fabs(low - feet.z) > 12.0f * u) {
            steep++;
            continue;
          }

          float spread = high - low;

          if (spread < bestSpread) {
            bestSpread = spread;
            best = { middle.x, middle.y, high };
            bestYaw = yaw;
            bestDist = dist;
            bestAngle = angle;
          }

          if (spread < 1.0f * u) {
            good = true;
            break;
          }
        }

        if (good || noRay)
          break;
      }

      if (noRay) {
        Logger::warn("VR: Vertibird call: refused, no ray to find the ground with (the game's ray not hooked yet)");
        xreCallSay(player, 5);
        return;
      }

      if (bestSpread > 2.0f * u) {
        Logger::info(str::format("VR: Vertibird call: refused, no flat spot: ", tested, " tried, ", blocked, " with no ground under a point, ", steep,
          " more than 12 m over or under the player", bestSpread < 1e8f ? str::format(", the flattest's ground within ", bestSpread / u, " m") : std::string()));
        xreCallSay(player, 5);
        return;
      }

      float yawDegrees = std::fmod(bestYaw * 57.29578f, 360.0f);

      if (yawDegrees < 0.0f)
        yawDegrees += 360.0f;

      c.to = best;
      c.yaw = yawDegrees;
      // Up there first (the cell it is in changed by MoveTo, its offsets on the world's axes)
      VrVector3 up = best + VrVector3 { 0.0f, 0.0f, (c.instant ? 0.0f : XreCallHeight) * u } - feet;
      uint32_t moved = xreCallEach(player, c.move, up.x, up.y, up.z);

      if (moved == 0) {
        Logger::warn("VR: Vertibird call: none of its references took the move: left where it was");
        xreCallSay(player, 8);
        return;
      }

      // Not on its platform any more (its shop and arsenal panels ask that)
      xreSetGlobal(XreOnPlatform, 0.0f);
      xreSetGlobal(XreOnPlatform2, 0.0f);

      // 11/11 (passo 3): New Vegas Co-op leaves our moved aircraft alone (each player calls his own)
      for (uint32_t id : XrePadRefs)
        vrNvcoopIgnoreRef((uint32_t(g_xreIndex) << 24) | id, true, "the called Vertibird");

      c.stage = 1;
      c.clock = 0.0f;
      c.sound = 0.0f;
      g_xreCallMoving = true;
      g_xreCalledAway = true;
      g_xreCalledAt = best;
      float metres = vrLength(best - feet) / u;
      Logger::info(str::format("VR: Vertibird call #", c.calls, ": from ", parked.x, " ", parked.y, " ", parked.z, " (", away, " m away) to ",
        best.x, " ", best.y, " ", best.z, ", ", metres, " m from the player (", bestDist, " m along the shot turned ", bestAngle, " degrees), ground within ",
        bestSpread / u, " m (", tested, " spots tried), the ground ", (best.z - feet.z) / u, " m from his feet, heading ", yawDegrees,
        "; ", moved, " of ", sizeof(XrePadRefs) / sizeof(XrePadRefs[0]), " references set ", XreCallHeight, " m over it",
        vrNetIsGuest() ? " (co-op, joined another's game)" : "", c.instant ? " (the vehicle menu: put down at once, no descent)" : ""));
      if (!c.instant)
        xreCallSay(player, 1, metres);
    }

    void xreCallSound(uintptr_t player, float dt) {
      XreCall& c = g_xreCall;
      bool on = (c.stage != 0 && !c.instant) || c.sound > 0.0f;

      if (c.stage == 0 && c.sound > 0.0f)
        c.sound -= dt;

      if (!on) {
        if (c.soundOn)
          vrAudioLoop(5, XreCallBlades, false, -60.0f, 1.0f);

        c.soundOn = false;
        return;
      }

      // Louder as it comes, the rotor slowing once down
      uintptr_t grounded = xreForm(XreGrounded);
      VrVector3 at = grounded ? readField<VrVector3>(grounded, VrGame::RefLocation) : c.to;
      float metres = std::max(vrLength(at - readField<VrVector3>(player, VrGame::RefLocation)) / VrGameUnitsPerMetre, 1.0f);
      float db = -3.0f - 20.0f * std::log10(std::max(metres / 15.0f, 1.0f));
      float pitch = 1.0f;

      if (c.stage == 0) {
        float left = std::clamp(c.sound / 3.0f, 0.0f, 1.0f);
        db += -24.0f * (1.0f - left);
        pitch = 0.6f + 0.4f * left;
      }

      vrAudioLoop(5, XreCallBlades, true, db, pitch);
      c.soundOn = true;
    }

    void xreCallTick(uintptr_t player, float dt) {
      XreCall& c = g_xreCall;

      if (c.asked) {
        c.asked = false;
        xreCallStart(player);
      }

      xreCallSound(player, dt);

      if (c.stage == 0)
        return;

      const float u = VrGameUnitsPerMetre;
      c.clock += dt;

      if (c.stage == 1) {
        // A moment for the move into its cell, then turned and coming down
        if (c.clock < 0.3f)
          return;

        uint32_t turned = xreCallEach(player, c.angle, c.yaw, 0.0f, 0.0f);
        xreCallEach(player, c.pos, c.to.x, c.to.y, c.to.z + (c.instant ? 0.0f : XreCallHeight) * u);
        uintptr_t grounded = xreForm(XreGrounded);
        Logger::info(str::format("VR: Vertibird call: turned (", turned, " references), coming down; its model ",
          grounded && reference3D(grounded) ? "loaded" : "not loaded yet"));
        c.stage = c.instant ? 3 : 2;
        c.clock = 0.0f;
        return;
      }

      if (c.stage == 2) {
        float e = std::clamp(c.clock / XreCallFall, 0.0f, 1.0f);
        float over = XreCallHeight * (1.0f - e) * (1.0f - e);
        xreCallEach(player, c.pos, c.to.x, c.to.y, c.to.z + over * u);

        if (e < 1.0f)
          return;

        xreCallEach(player, c.angle, c.yaw, 0.0f, 0.0f);
        c.stage = 3;
        c.clock = 0.0f;
        return;
      }

      // 14/11: the door knob healed, a stage a moment: off, moved to itself, on (as its own script after a load)
      if (c.stage >= 4) {
        if (c.clock < 0.15f)
          return;

        c.clock = 0.0f;
        uintptr_t knob = xreForm(XrePadRefs[1]);
        double done = 0.0;
        void* step = c.stage == 4 ? c.knobOff : c.stage == 5 ? c.settle : c.knobOn;
        bool ran = step && vrNvseNumberRefNumbers(step, reinterpret_cast<void*>(player), float(XrePadRefs[1]), 0.0f, 0.0f, 0.0f, done) && done > 0.5;

        if (c.stage < 6 && ran) {
          c.stage++;
          return;
        }

        uintptr_t grounded = xreForm(XreGrounded);
        VrVector3 knobAt = knob ? readField<VrVector3>(knob, VrGame::RefLocation) : VrVector3 { };
        VrVector3 birdAt = grounded ? readField<VrVector3>(grounded, VrGame::RefLocation) : VrVector3 { };
        Logger::info(str::format("VR: Vertibird call: its door knob ", ran ? "healed (Disable, MoveTo itself, Enable, as XRE does after a load)" : "NOT healed (a step failed)",
          ": ", knob ? ((readField<uint32_t>(knob, VrGame::FormFlags) & XreFormDisabled) ? "switched off" : "on") : "not found", ", its 3D ",
          knob && reference3D(knob) ? "there" : "NOT there", ", ", vrLength(knobAt - birdAt) / VrGameUnitsPerMetre, " m from the aircraft, ",
          vrLength(knobAt - readField<VrVector3>(player, VrGame::RefLocation)) / VrGameUnitsPerMetre, " m from the player (d3d9.vrVertibirdCallHealKnob)"));
        c.stage = 0;
        return;
      }

      // Down: each moved to itself, for its collision there, as its script does after a landing
      if (c.clock < 0.3f)
        return;

      uint32_t settled = xreCallEach(player, c.settle, 0.0f, 0.0f, 0.0f);
      c.stage = 0;
      c.sound = c.instant ? 0.0f : 3.0f;
      g_xreCallMoving = false;
      uintptr_t grounded = xreForm(XreGrounded);
      VrVector3 at = grounded ? readField<VrVector3>(grounded, VrGame::RefLocation) : VrVector3 { };
      g_xreCallLanded = true;   // 17/11: the PvP special's time starts here (vrVertibirdCallLanded)
      Logger::info(str::format("VR: Vertibird call: landed at ", at.x, " ", at.y, " ", at.z, " (", vrLength(at - c.to) / u, " m from its spot), ",
        settled, " references settled, its model ", grounded && reference3D(grounded) ? "loaded" : "NOT loaded", ", ",
        vrLength(at - readField<VrVector3>(player, VrGame::RefLocation)) / u, " m from the player"));
      xreCallSay(player, 7);

      // 14/11: then its door knob healed (stages 4-6)
      if (g_xreCallHealKnob && c.knobOff && c.knobOn) {
        c.stage = 4;
        c.clock = 0.0f;
      }
    }

    void xreLiftFadeIn(uintptr_t player) {
      if (!g_xreEntry.tried) {
        g_xreEntry.tried = true;
        std::string text = str::format("ref rWho\nint iM\nref rI\nBegin Function { rWho }\nset iM to GetModIndex \"XRocket.esp\"\nset rI to BuildRef iM ", XreFadeInLow,
          "\nif rI\nrWho.RemoveImageSpaceModifier rI\nendif\nSetFunctionValue 1\nEnd\n");
        g_xreEntry.lift = vrNvseCompile(text.c_str());

        if (!g_xreEntry.lift)
          Logger::warn("VR: Aircraft: the script that lifts the Vertibird's fade did not compile, it fades in slowly");
      }

      if (g_xreEntry.lift && g_xreEntry.lifts < 8) {
        g_xreEntry.lifts++;
        double done = 0.0;
        vrNvseNumber(g_xreEntry.lift, reinterpret_cast<void*>(player), done);
      }
    }

    void xreHurryEntry(uintptr_t player) {
      if (xreGlobal(XreStartup, 0.0f) == 0.0f)
        return;

      if (!g_xreEntry.stage || !g_xreEntry.delay) {
        if (g_xreEntry.wait > 0) {
          g_xreEntry.wait--;
          return;
        }

        g_xreEntry.wait  = 30;
        g_xreEntry.stage = xreVariable(XreQuest, "StartFlight");
        g_xreEntry.delay = xreVariable(XreQuest, "DelayTime");

        if (!g_xreEntry.stage || !g_xreEntry.delay)
          return;
      }

      int32_t stage = int32_t(*g_xreEntry.stage);

      if (stage >= 3 && stage <= 5) {
        xreFindParts();

        if (uintptr_t cockpit = reference3D(g_xreCockpit))
          xreHideOldCabin(cockpit);
      }

      if (stage < 5)
        g_xreEntry.lifts = 0;

      switch (stage) {
        case 2:
          *g_xreEntry.delay = -1.0;
          break;

        // Waits only for what its helper places, which is done in order, a step a frame
        case 3:
          if (*g_xreEntry.delay > 0.08 && xreGlobal(XreHideBird, 1.0f) == 0.0f && xreGlobal(XreSpawnRefs, 1.0f) == 0.0f)
            *g_xreEntry.delay = 0.08;
          break;

        // Its first frame here is told by the exact 0.75: left alone
        case 5:
          if (*g_xreEntry.delay > 0.0 && *g_xreEntry.delay < 0.745)
            *g_xreEntry.delay = 0.0;

          xreLiftFadeIn(player);
          break;

        // Its HUD a part a frame
        case 6:
          if (*g_xreEntry.delay < 4.7)
            *g_xreEntry.delay = 4.7;

          xreLiftFadeIn(player);
          break;

        default:
          break;
      }
    }

    // 12/11 (user: "when he boards, don't let it go up by itself: then it bugs for me to get in as a passenger"; the host's log:
    // boarded, then "key Up pressed" 22 times, the guest's: "it moves too fast to board"): the XRE's own lift-off at boarding
    // (StartFlight 7: 1.55 s climbing, 110 units/s2, its power at 550) lifts it by itself; and the pilot walked in with the left
    // stick pushed, which is its climb key (the renderer now holds that back until it is let go). With another player in the
    // session that lift-off is skipped and it is set down by its own landing (RLanding 1, faster down): it stays on the ground,
    // its controls on, until the pilot climbs (the left stick up: its ReTakeOff). Over its platform (there a landing starts its
    // service and climbing is refused) it only hovers still where it starts, 1.4 m up
    enum class XreHold { Off, Armed, Skipped, Landing };
    XreHold g_xreHold = XreHold::Off;
    int32_t g_xreHoldStage = -1;
    float   g_xreHoldClock = 0.0f;

    const char* xreHoldName(XreHold hold) {
      switch (hold) {
        case XreHold::Armed:   return "armed";
        case XreHold::Skipped: return "lift-off skipped";
        case XreHold::Landing: return "landing";
        default:               return "off";
      }
    }

    // Its speed nought (its climb, and the push of its power at 550 for the frame it had it)
    void xreHoldStill(double* velZ) {
      if (velZ)
        *velZ = 0.0;

      if (double* velX = xreVariable(XreQuest, "RVelX"))
        *velX = 0.0;

      if (double* velY = xreVariable(XreQuest, "RVelY"))
        *velY = 0.0;
    }

    void xreHoldOnGround(float dt) {
      bool flight = xreGlobal(XreFlight, 0.0f) > 0.0f;

      if (!flight || !g_xreEntry.stage || !g_xreEntry.delay) {
        if (g_xreHold != XreHold::Off)
          Logger::info(str::format("VR: Aircraft: co-op hold on the ground ended (", xreHoldName(g_xreHold), "): ", flight ? "its start's variables lost" : "out of the Vertibird"));

        g_xreHold = XreHold::Off;
        g_xreHoldStage = -1;
        return;
      }

      int32_t stage = int32_t(*g_xreEntry.stage);
      int32_t was = g_xreHoldStage;
      g_xreHoldStage = stage;
      g_xreHoldClock += dt;

      // Boarding: its start's first stages (a take-off from the ground, its ReTakeOff, goes straight to 7 and is the pilot's)
      if (stage >= 1 && stage <= 6 && was != stage && g_xreHold == XreHold::Off) {
        if (vrNetHasPeers()) {
          g_xreHold = XreHold::Armed;
          Logger::info(str::format("VR: Aircraft: co-op: boarding (its start at stage ", stage, "): its own lift-off will be skipped, it stays down for the passenger"));
        } else if (stage == 1) {
          Logger::info("VR: Aircraft: boarding, nobody else in the session: its own lift-off as the XRE does it");
        }
      }

      if (g_xreHold == XreHold::Off)
        return;

      double* velZ = xreVariable(XreQuest, "RVelZ");

      if (stage == 7 && g_xreHold == XreHold::Armed) {
        // Its climb runs while DelayTime <= 6.25, from 4.7: past it, its power at the least and its controls on next
        *g_xreEntry.delay = std::max(*g_xreEntry.delay, 6.26);

        xreHoldStill(velZ);
        g_xreHold = XreHold::Skipped;
        g_xreHoldClock = 0.0f;
        Logger::info(str::format("VR: Aircraft: co-op: the XRE's own lift-off (StartFlight 7) skipped, its climb ", velZ ? "stopped" : "(its speed not found)",
          "; ", xreGlobal(XreFloorDist, 1e9f) / VrGameUnitsPerMetre, " m over the floor, on its platform ", xreGlobal(XreOnPlatform2, 0.0f) > 0.5f ? 1 : 0));
        return;
      }

      if (g_xreHold == XreHold::Skipped) {
        if (stage == 7 || stage == 8) {
          if (stage == 8)
            *g_xreEntry.delay = std::max(*g_xreEntry.delay, 6.6);

          xreHoldStill(velZ);
          return;
        }

        if (stage != 0) {
          Logger::info(str::format("VR: Aircraft: co-op hold on the ground: its start went to stage ", stage, " (from ", was, "): left to its script"));
          g_xreHold = XreHold::Off;
          return;
        }

        // Its controls on (its stage 8 switched them): down by its own landing, unless over its platform or not near the floor
        if (xreGlobal(XreManual, 0.0f) < 0.5f) {
          if (g_xreHoldClock > 3.0f) {
            Logger::info("VR: Aircraft: co-op hold on the ground: its controls did not come on in 3 s: left to its script");
            g_xreHold = XreHold::Off;
          }

          return;
        }

        float floor = xreGlobal(XreFloorDist, 1e9f);
        bool platform = xreGlobal(XreOnPlatform2, 0.0f) > 0.5f;
        int32_t landing = int32_t(xreGlobal(XreLanding, 0.0f));

        if (velZ)
          *velZ = 0.0;

        if (platform || floor > 4.0f * VrGameUnitsPerMetre || landing != 0) {
          Logger::info(str::format("VR: Aircraft: co-op: its controls on, it hovers still where it started (", floor / VrGameUnitsPerMetre, " m over the floor; ",
            platform ? "over its platform: no landing there, it would start its service and refuse the climb" : landing != 0 ? "already landing" : "too high to set down",
            "): up when the pilot climbs"));
          g_xreHold = XreHold::Off;
          return;
        }

        xreSetGlobal(XreLanding, 1.0f);
        g_xreHold = XreHold::Landing;
        g_xreHoldClock = 0.0f;
        Logger::info(str::format("VR: Aircraft: co-op: its controls on, set down by its own landing from ", floor / VrGameUnitsPerMetre,
          " m over the floor: it stays on the ground for the passenger until the pilot's left stick goes up (its climb key: the XRE's take-off)"));
        return;
      }

      if (g_xreHold == XreHold::Landing) {
        int32_t landing = int32_t(xreGlobal(XreLanding, 0.0f));

        if (landing == 1 || landing == 2) {
          // Its landing goes down at 10 units/s at least: 70 here (1.4 m in 2 s)
          if (velZ && *velZ > -70.0)
            *velZ = -70.0;

          if (g_xreHoldClock > 10.0f) {
            Logger::info(str::format("VR: Aircraft: co-op hold on the ground: not down in 10 s (landing ", landing, ", ", xreGlobal(XreFloorDist, 1e9f) / VrGameUnitsPerMetre,
              " m over the floor): left to its script"));
            g_xreHold = XreHold::Off;
          }

          return;
        }

        Logger::info(landing == 3
          ? str::format("VR: Aircraft: co-op: on the ground (", g_xreHoldClock, " s to set down): it stays there, the passenger can board; the pilot's left stick up takes it up")
          : str::format("VR: Aircraft: co-op hold on the ground: its landing ended at ", landing, " (not down): left to its script"));
        g_xreHold = XreHold::Off;
      }
    }

    // 08/11 (user: "leave the missile installed, nothing to buy, the shop did not work"): with XRE Missiles.esp loaded its two tubes are put in the
    // two slots if free, as its Armory does, and their ammunition is filled each time he sits down, as much as the weapon holds. Run in the
    // game's own script language: its plugin stays as it is. Numbers: CWL1, CWL2, CWLAV in XRocket.esp; the weapons and ammunition in XRE Missiles.esp
    void*    g_xreMissiles = nullptr;
    bool     g_xreMissilesTried = false;
    bool     g_xreMissilesDone = false;

    // 22/11 (user: "the missiles take very long to reach the ground, too slow", airplanes and helicopters): d3d9.vrMissileSpeedScale
    float    g_missileSpeedScale = 6.0f;
    int32_t  g_xreMissilesIndex = -1;          // XRE Missiles.esp's load index (xreGiveMissiles), -1 not known
    bool     g_xreMissileScaled[2] = { };      // its two projectiles' forms raised (0xDFC BSMissileProj 5000, 0xDFD BSNukeProj 1550)
    bool     g_planeMissileFiring = false;     // inside the P-51 missile's script call
    bool     g_planeMissileSeen = false;
    double   g_planeMissileUntil = 0.0;        // 22/11 later: made after the call (FireWeapon): matched until then, near its rocket
    VrVector3 g_planeMissileFrom = { };
    constexpr uintptr_t ProjectileRange = 0xD4, ProjectileHasImpact = 0x90;   // fnv-decomp Projectile.h: floatD4 (SetRange), m_bHasImpactData
    constexpr float MissileReach = 3000.0f * 69.99126f;                      // 3 km: from any height to the ground

    double missileClock() {
      return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    constexpr uintptr_t ProjectileFormSpeed = 0x68, ProjectilePower = 0xCC, ProjectileSpeedMult = 0xD0;

    // The missile's update detonates it when a number it reads passes the game setting at 0x011CE684 (fnv-decomp missileprojectile.cpp
    // reads it as the speed; that binding is not sure): if that setting is of a speed's size (over 5000, the fastest XRE missile that
    // flies today) the new speeds stay under it; a time's (small) it is not one. Its name and value logged once
    float missileSpeedCap() {
      static float cap = -1.0f;

      if (cap >= 0.0f)
        return cap;

      cap = 0.0f;
      constexpr uintptr_t Setting = 0x011CE684;

      if (VrGameMemory::readable(Setting, 12)) {
        float value = readField<float>(Setting, 4);
        uintptr_t name = readField<uintptr_t>(Setting, 8);
        std::string text;

        for (uint32_t i = 0; name && i < 64 && VrGameMemory::readable(name + i, 1); i++) {
          char c = *reinterpret_cast<const char*>(name + i);

          if (!c)
            break;

          text += c;
        }

        cap = value > 5000.0f && value < 1.0e7f ? 0.95f * value : 0.0f;
        Logger::info(str::format("VR: Aircraft: missiles: the setting the missile's update checks (0x011CE684) is '", text, "' = ", value,
                                 cap > 0.0f ? str::format(": the raised speeds kept under ", cap) : std::string(": not a speed, no cap")));
      }

      return cap;
    }

    float missileSpeedFor(float speed) {
      float want = speed * g_missileSpeedScale;
      float cap = missileSpeedCap();
      return cap > 0.0f && want > cap ? std::max(speed, cap) : want;
    }

    // A projectile made: its own speed multiplier raised (its form untouched)
    void projectileFaster(void* form, void* made, const char* what) {
      auto p = reinterpret_cast<uintptr_t>(made);
      auto f = reinterpret_cast<uintptr_t>(form);
      static uint32_t logs = 0;

      if (g_missileSpeedScale <= 1.0f || !VrGameMemory::readable(p + ProjectileSpeedMult, 4) || !VrGameMemory::readable(f + ProjectileFormSpeed, 4))
        return;

      float power = readField<float>(p, ProjectilePower), mult = readField<float>(p, ProjectileSpeedMult);
      float speed = readField<float>(f, ProjectileFormSpeed);

      // what Projectile::GetSpeed reads there: a power 0..1 and a multiplier near 1 (else not that layout: left alone)
      if (!(mult > 0.25f && mult < 4.0f) || !(power >= 0.0f && power <= 1.01f) || !(speed > 1.0f)) {
        if (logs < 12 && ++logs)
          Logger::warn(str::format("VR: Aircraft: missiles: ", what, ": its power +0xCC ", power, ", speed multiplier +0xD0 ", mult, ", form speed ", speed,
                                   ": not as Projectile::GetSpeed reads them, left alone"));
        return;
      }

      float want = mult * missileSpeedFor(speed) / speed;
      vrCrashProjectileWrite("aircraft missile made (+0xD0 speed)", p, readField<uint32_t>(p, VrGame::FormId));   // 06/12 crash 0x9D80E5 diag
      std::memcpy(reinterpret_cast<void*>(p + ProjectileSpeedMult), &want, sizeof(want));

      if (logs < 12 && ++logs)
        Logger::info(str::format("VR: Aircraft: missiles: ", what, " made: its speed multiplier ", mult, " -> ", want, " (form ", speed, " units/s: ",
                                 speed * mult / VrGameUnitsPerMetre, " -> ", speed * want / VrGameUnitsPerMetre, " m/s; d3d9.vrMissileSpeedScale ", g_missileSpeedScale, ")"));
    }

    // XRE Missiles.esp's two missiles: by its load index when known, else by their model (Projectiles\MLProjectile.NIF, read from the form)
    bool xreMissileForm(void* form) {
      auto f = reinterpret_cast<uintptr_t>(form);

      if (!f || !VrGameMemory::readable(f + VrGame::FormId, 4))
        return false;

      uint32_t id = readField<uint32_t>(f, VrGame::FormId);

      if (g_xreMissilesIndex >= 0)
        return (id >> 24) == uint32_t(g_xreMissilesIndex) && ((id & 0x00FFFFFFu) == 0x000DFCu || (id & 0x00FFFFFFu) == 0x000DFDu);

      static std::unordered_map<uintptr_t, bool> known;
      auto it = known.find(f);

      if (it != known.end())
        return it->second;

      bool is = false;

      for (uint32_t at = 0x20; at <= 0x60 && !is; at += 4) {
        if (!VrGameMemory::readable(f + at, 4))
          continue;

        uintptr_t text = readField<uintptr_t>(f, at);
        std::string path;

        for (uint32_t i = 0; text && i < 80 && VrGameMemory::readable(text + i, 1); i++) {
          char c = *reinterpret_cast<const char*>(text + i);

          if (!c)
            break;

          path += char(c >= 'A' && c <= 'Z' ? c + 32 : c);
        }

        is = path == "projectiles\\mlprojectile.nif";
      }

      known[f] = is;
      return is;
    }

    constexpr const char* XreMissilesScript =
      "ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iM\nint iX\nint iN\nref rS1\nref rS2\nref rAv\nref rT\nref rA\n"
      "Begin Function { rWho, fA, fB, fC }\n"
      "set iM to GetModIndex \"XRE Missiles.esp\"\n"
      "if iM >= 0 && iM < 255\n"
      "set iX to GetModIndex \"XRocket.esp\"\n"
      "set rS1 to BuildRef iX 80922\nset rS2 to BuildRef iX 80923\nset rAv to BuildRef iX 88614\n"
      "set rT to BuildRef iM 3585\nset rA to BuildRef iM 3576\n"
      "if ListGetFormIndex rS1 rT < 0 && ListGetFormIndex rS2 rT < 0\n"
      "if ListGetCount rS1 == 0\nAddFormToFormList rS1 rT\nelseif ListGetCount rS2 == 0\nAddFormToFormList rS2 rT\nendif\nendif\n"
      "if ListGetFormIndex rAv rT < 0\nAddFormToFormList rAv rT\nendif\n"
      "rA.SetWeight 0\nSetQuestObject rA 1\n"
      "set iN to (GetWeaponSightUsage rT) * fA - (rWho.GetItemCount rA)\nif iN > 0\nrWho.AddItem rA iN 1\nendif\n"
      "set rT to BuildRef iM 3577\nset rA to BuildRef iM 3579\n"
      "if ListGetFormIndex rS1 rT < 0 && ListGetFormIndex rS2 rT < 0\n"
      "if ListGetCount rS1 == 0\nAddFormToFormList rS1 rT\nelseif ListGetCount rS2 == 0\nAddFormToFormList rS2 rT\nendif\nendif\n"
      "if ListGetFormIndex rAv rT < 0\nAddFormToFormList rAv rT\nendif\n"
      "rA.SetWeight 0\nSetQuestObject rA 1\n"
      "set iN to (GetWeaponSightUsage rT) * fA - (rWho.GetItemCount rA)\nif iN > 0\nrWho.AddItem rA iN 1\nendif\n"
      "endif\nEnd\n";

    void xreGiveMissiles(uintptr_t player) {
      if (g_xreMissilesDone)
        return;

      // 12/11: no AddItem under a menu (the Vertibird's interior is updated with a menu open too)
      if (vrInventoryDefer("Vertibird missiles: AddItem"))
        return;

      g_xreMissilesDone = true;

      if (!g_xreMissilesTried) {
        g_xreMissilesTried = true;
        g_xreMissiles = vrNvseCompile(XreMissilesScript);

        if (!g_xreMissiles)
          Logger::warn("VR: Aircraft: the script that installs the missiles did not compile");
      }

      if (!g_xreMissiles)
        return;

      float mult = xreGlobal(XreMaxAmmoMult, 1.0f);
      bool ran = vrNvseRunRefNumbers(g_xreMissiles, reinterpret_cast<void*>(player), mult >= 1.0f ? mult : 1.0f, 0.0f, 0.0f);

      // Their reach, the 20mm's: from high up they get to the ground
      static void* indexScript = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to GetModIndex \"XRE Missiles.esp\"\nSetFunctionValue iVal\nEnd\n");
      double index = 255.0;

      bool indexed = indexScript && vrNvseNumber(indexScript, reinterpret_cast<void*>(player), index) && index >= 0.0 && index < 255.0;
      static uint32_t indexLogs = 0;

      if (indexLogs < 4 && ++indexLogs)
        Logger::info(str::format("VR: Aircraft: missiles: XRE Missiles.esp's load index ", indexed ? str::format(int32_t(index)) : std::string("NOT read"),
                                 " (its script ", indexScript ? "compiled" : "NOT compiled", ")"));

      if (indexed) {
        g_xreMissilesIndex = int32_t(index);
        constexpr uintptr_t ProjSpeed = 0x68, ProjRange = 0x6C;
        constexpr float Reach = MissileReach;   // 22/11: 3 km (was 50000 units, 714 m)

        for (uint32_t id : { 0x000DFCu, 0x000DFDu }) {
          uintptr_t form = xreFormOf(int32_t(index), id);

          if (!form || !VrGameMemory::readable(form, ProjRange + sizeof(float)))
            continue;

          float speed = readField<float>(form, ProjSpeed), range = readField<float>(form, ProjRange);

          // Only what is theirs as known (5000 and 1550 units a second, 10000 far)
          if (range > 0.0f && range < Reach && speed > 1000.0f && speed < 6000.0f) {
            std::memcpy(reinterpret_cast<void*>(form + ProjRange), &Reach, sizeof(Reach));
            Logger::info(str::format("VR: Aircraft: XRE Missiles.esp's projectile ", id, " goes ", Reach, " units now, not ", range));
          }

          // 22/11: faster (the game reads this every frame), once, by d3d9.vrMissileSpeedScale (the plugin has 5000 and 1550, gravity 0)
          bool& scaled = g_xreMissileScaled[id == 0x000DFCu ? 0 : 1];

          if (!scaled && speed > 1000.0f && speed < 6000.0f && g_missileSpeedScale > 1.0f) {
            scaled = true;
            float faster = missileSpeedFor(speed);
            std::memcpy(reinterpret_cast<void*>(form + ProjSpeed), &faster, sizeof(faster));
            Logger::info(str::format("VR: Aircraft: missiles: XRE Missiles.esp's projectile ", std::hex, id, std::dec, " speed ", speed, " -> ", faster, " units/s (",
                                     speed / VrGameUnitsPerMetre, " -> ", faster / VrGameUnitsPerMetre, " m/s; d3d9.vrMissileSpeedScale ", g_missileSpeedScale, ")"));
          } else if (!scaled) {
            static uint32_t notLogs = 0;

            if (notLogs < 4 && ++notLogs)
              Logger::info(str::format("VR: Aircraft: missiles: XRE Missiles.esp's projectile ", std::hex, id, std::dec, " speed ", speed, " range ", range, ": not raised"));
          }
        }
      }
      Logger::info(ran ? "VR: Aircraft: the missiles' tubes are in the slots if free, their ammunition filled, if XRE Missiles.esp is loaded"
                       : "VR: Aircraft: the script that installs the missiles did not run");
    }

    // On its way out it says it stopped flying (XRocketFlight 0) 4 s before it takes its parts away, with the pilot still in the seat. Until it
    // starts to go dark our cabin stays as it is, its own is never shown again
    bool g_xreLeaving = false;
    bool g_xreShellsToHide = false;

    bool xreLeavingSeat(bool on) {
      float down = xreGlobal(XreShutDown, 0.0f);

      if (on || down < 2.5f || down > 4.5f)
        return false;

      double* boot = xreVariable(XreHelperQuest, "BootStage");
      return boot && *boot >= 0.5 && *boot < 7.5;
    }

    // 09/11 (user: "remove the old messages"): those of its plugins' start are kept from showing (vr_xre_text.cpp); what their scripts wait for is answered
    // here: "don't show this again" to its checks for other mods, and no to Smart Arms' tryout. Its false "no NVSE" goes on as if the check had come back
    constexpr uint32_t XreMainQuest = 0x006BBB;
    constexpr uint32_t XreInitQuest = 0x01F343;
    int32_t  g_xreSmartIndex = -1;
    double*  g_xreNoWall = nullptr;
    double*  g_xreNoStutter = nullptr;
    uint32_t g_xreQuietWait = 0;

    void xreAnswerMessages(uintptr_t player) {
      if (g_xreSmartIndex == -1) {
        void* script = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to GetModIndex \"XRE - Smart Arms.esp\"\nSetFunctionValue iVal\nEnd\n");
        double index = 255.0;
        bool asked = script && vrNvseNumber(script, reinterpret_cast<void*>(player), index);
        g_xreSmartIndex = asked && index >= 0.0 && index < 255.0 ? int32_t(index) : -2;
      }

      if ((!g_xreNoWall || !g_xreNoStutter) && g_xreQuietWait++ % 120 == 0) {
        g_xreNoWall = xreVariable(XreMainQuest, "CheckForWallRemover");
        g_xreNoStutter = xreVariable(XreMainQuest, "CheckForStutterRemover");
      }

      if (g_xreNoWall)
        *g_xreNoWall = -1.0;

      if (g_xreNoStutter)
        *g_xreNoStutter = -1.0;

      bool nvse = false;

      if (!vrXreTakeSkippedMessage(nvse))
        return;

      for (int32_t index : { g_xreIndex, g_xreSmartIndex }) {
        if (index < 0)
          continue;

        if (double* button = xreVariable(XreInitQuest, "ButtonPressedNr", index))
          *button = 2.0;

        if (nvse) {
          double* version = xreVariable(XreInitQuest, "NVSEVer", index);
          double* stage   = xreVariable(XreInitQuest, "Stage", index);

          if (version && stage && *version < 0.0) {
            *version = 6.0;
            *stage   = 2.0;
          }
        }
      }

      if (double* open = xreVariable(XreMainQuest, "MenuOpen"))
        *open = 0.0;
    }

    // 09/11 (user: a parachute, out of the aircraft): out by its own way down, as quick as its steps let: it stays landed on the ground under where he was. He goes back up there and falls
    bool      g_xreJumping = false;
    bool      g_xreJumpSeen = false;
    bool      g_xreEject = false;
    bool      g_xreEjectDone = false;
    bool      g_xreCrashWas = false;
    float     g_xreCrashClock = 0.0f;
    float     g_xreCrashStill = 0.0f;
    float     g_xreCrashLow = 0.0f;
    std::chrono::steady_clock::time_point g_xreJumpStart;
    VrVector3 g_xreJumpAt = { };
    void*     g_xreJumpScript = nullptr;
    bool      g_xreJumpScriptTried = false;

    void xreJumpTick(uintptr_t player) {
      if (!g_xreJumping)
        return;

      float down = xreGlobal(XreShutDown, 0.0f);

      if (down > 0.5f) {
        g_xreJumpSeen = true;

        if (down > 3.5f && down < 4.5f) {
          double* delay = xreVariable(XreHelperQuest, "DelayTime");

          if (delay && *delay < 5.0)
            *delay = 5.0;
        }

        return;
      }

      if (!g_xreJumpSeen)
        return;

      g_xreJumping = false;
      g_xreEjectDone = g_xreEject;
      g_xreEject = false;

      if (!g_xreJumpScriptTried) {
        g_xreJumpScriptTried = true;
        g_xreJumpScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\nrWho.SetPos X fA\nrWho.SetPos Y fB\nrWho.SetPos Z fC\nEnd\n");
      }

      // 14/11 (log 1411 L8789-L8794: shot down, the player dead while XRE took him out, then moved back up into the air as a corpse
      // and fallen again): dead, left where the game put him (d3d9.vrChuteNoDead)
      if (g_xreJumpScript && vrChuteNoDead() && vrPlayerDeadNow()) {
        Logger::info("VR: Aircraft: out of the Vertibird dead: left where the game put him, not moved back into the air (d3d9.vrChuteNoDead)");
      } else if (g_xreJumpScript) {
        vrNvcoopRebasePlace(3000, g_xreEjectDone ? VrNvcoopRebaseEject : VrNvcoopRebaseParachute, "out of the Vertibird: back where it was in the air");
        vrNvseRunRefNumbers(g_xreJumpScript, reinterpret_cast<void*>(player), g_xreJumpAt.x, g_xreJumpAt.y, g_xreJumpAt.z);
        Logger::info(str::format("VR: Aircraft: out of the Vertibird in the air, ", std::chrono::duration<float>(std::chrono::steady_clock::now() - g_xreJumpStart).count(), " s after asking: falling from where it was"));
      }
    }

    void xreLetParts() {
      if (!g_xrePlaced)
        return;

      g_xrePlaced = false;

      for (uintptr_t reference : g_xreParts) {
        uintptr_t node = reference3D(reference);

        if (node) {
          if (g_xreTurned) {
            XreMatrix own = xreFromAngles(reference);
            std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), own.m, sizeof(own.m));
          }

          xrePlace(node, readField<VrVector3>(reference, VrGame::RefLocation), readField<float>(reference, RefScale));
        }
      }

      g_xreTurned = false;
      xreHudShowAgain();

      if (uintptr_t cockpit = reference3D(g_xreCockpit))
        xreHideOldCabin(cockpit);

      for (const XreShell& shell : g_xreShells) {
        if (shell.node)
          xreSetFlag(reinterpret_cast<uintptr_t>(shell.node), true);
      }
    }

    bool g_piloting = false;
    uint32_t g_kindNow = 0;   // 06/12 round 12 (perf-0512): Kind (1 P-51, 2 Bronco, 3 Vertibird) while piloting
    uint32_t g_onFrames = 0;
    uint32_t  g_scanLogs = 0;
    uintptr_t g_lastScannedCell = 0;
    uint32_t g_offFrames = 0;

  }


  bool vrAircraftPiloting() {
    return g_piloting;
  }


  // 06/12 round 12 (perf-0512): 1 P-51, 2 Bronco, 3 Vertibird (its model from the VR menu), 0 none
  uint32_t vrAircraftKindNow() {
    return g_piloting ? g_kindNow : 0;
  }


  namespace {
    bool g_cockpitView = false;
  }


  bool vrAircraftCockpitView() {
    return g_cockpitView;
  }


  namespace {
    bool g_armsBound = true;
  }


  void vrAircraftSetArmsBound(bool on) {
    g_armsBound = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftArmsBound = True: in the cockpit view the first-person meshes' bounds grown (the arms reached from the canopy seen)"
                    : "VR: Aircraft: d3d9.vrAircraftArmsBound = False");
  }


  bool vrAircraftArmsBound() {
    return g_armsBound;
  }


  namespace {
    bool g_freeHands = true;
  }


  void vrAircraftSetFreeHands(bool on) {
    g_freeHands = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftFreeHands = True: in the cockpit view the weapon away and the hands free (as in the Vertibird)"
                    : "VR: Aircraft: d3d9.vrAircraftFreeHands = False");
  }


  bool vrAircraftFreeHands() {
    return g_freeHands;
  }


  namespace {
    bool g_planeBody = true;   // 20/11: the user wants it shown
  }


  void vrAircraftSetPlaneBody(bool on) {
    g_planeBody = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrPlaneBody = True: the body drawn seated in the cockpit"
                    : "VR: Aircraft: d3d9.vrPlaneBody = False: the body not drawn in the cockpit (only the arms)");
  }


  bool vrAircraftPlaneBody() {
    return g_planeBody;
  }


  namespace {
    bool g_planeChaseBody = true;   // 22/11: the user wants it as the helicopters'
  }


  void vrAircraftSetPlaneChaseBody(bool on) {
    g_planeChaseBody = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrPlaneChaseBody = True: in the airplane's chase view the body seated in its pilot seat, its head shown"
                    : "VR: Aircraft: d3d9.vrPlaneChaseBody = False: the body not drawn in the airplane's chase view (the mod's alpha 0)");
  }


  bool vrAircraftPlaneChaseBody() {
    return g_planeChaseBody;
  }


  namespace {
    bool g_handStick = true;
  }


  void vrAircraftSetHandStick(bool on) {
    g_handStick = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftHandStick = True: the P-51 / Bronco's pitch and bank from the right hand on an invisible stick (right grip held)"
                    : "VR: Aircraft: d3d9.vrAircraftHandStick = False: pitch and bank from the right thumbstick");
  }


  bool vrAircraftHandStick() {
    return g_handStick;
  }


  namespace {
    bool g_startCockpit = true;
  }


  void vrAircraftSetStartCockpit(bool on) {
    g_startCockpit = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftStartCockpit = True: the P-51 / Bronco boarded in its chase view, V pressed once (cockpit view)"
                    : "VR: Aircraft: d3d9.vrAircraftStartCockpit = False: it starts in its own view");
  }


  bool vrAircraftStartCockpit() {
    return g_startCockpit;
  }


  bool vrAircraftParkedFrame(VrVector3& eyes, VrVector3& right, VrVector3& forward, VrVector3& up) {
    if (g_xreIndex < 0 || g_piloting)
      return false;

    uintptr_t parked = xreForm(XreGrounded);

    if (!parked || !VrGameMemory::readable(parked, VrGame::FormFlags + sizeof(uint32_t)) || (readField<uint32_t>(parked, VrGame::FormFlags) & XreFormDisabled))
      return false;

    uintptr_t root = reference3D(parked);

    if (!root)
      return false;

    float r[9];
    std::memcpy(r, reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(r));
    VrVector3 t = readField<VrVector3>(root, VrGame::ObjectWorldTranslation);
    right   = { r[0], r[3], r[6] };
    forward = { r[1], r[4], r[7] };
    up      = { r[2], r[5], r[8] };
    // The pilot's eyes from its origin (the other way round from the picture's origin from the eyes in vr_net.cpp)
    eyes = t + right * VrCabinScreens::EyeX + forward * 140.0f + up * 215.0f;
    return std::isfinite(eyes.x) && std::isfinite(eyes.y) && std::isfinite(eyes.z) && vrLength(forward) > 0.5f && vrLength(up) > 0.5f;
  }


  bool VrAircraft::readNodes(uintptr_t craft) {
    uintptr_t root = reference3D(craft);

    if (!root)
      return false;

    for (const AircraftNodes& nodes : Aircraft) {
      uintptr_t pilot = vrFindGameObject(root, nodes.pilot, ModelDepth);

      if (!pilot)
        continue;

      m_craft     = craft;
      m_root      = root;
      m_pilotNode = pilot;
      m_chaseNode = vrFindGameObject(root, nodes.chase, ModelDepth);
      m_rollNode  = vrFindGameObject(root, nodes.roll, ModelDepth);
      m_kind      = nodes.kind;
      return true;
    }

    return false;
  }


  float VrAircraft::vertibirdFloor() const {
    return xreGlobal(XreFloorDist, 1e9f);
  }


  int32_t VrAircraft::vertibirdLanding() const {
    return int32_t(xreGlobal(XreLanding, 0.0f));
  }


  bool VrAircraft::vertibirdInterior() const {
    return g_xreInterior;
  }


  bool VrAircraft::vertibirdSetInterior(bool on) {
    if (!on) {
      if (g_xreInterior)
        Logger::info("VR: Aircraft: back in the Vertibird's seat");

      g_xreInterior = false;
      g_xreLying = false;
      g_xreWalk = xreSeatWalk();
      g_xreWalkYaw = 0.0f;
      xreCollisionOff(false);
      return true;
    }

    int32_t landing = vertibirdLanding();

    if (!g_xreShells[0].node || vertibirdShuttingDown() || !(landing == 3 || (landing == 0 && xreGlobal(XreManual, 0.0f) > 0.5f))) {
      Logger::info(str::format("VR: Aircraft: not to the interior now: the cabin ", g_xreShells[0].node ? "read" : "missing", ", landing ", landing));
      return false;
    }

    g_xreInterior = true;
    g_xreLying = false;
    xreCollisionOff(true);
    g_xreWalkYaw = 0.0f;
    g_xreWalk = { -VrCabinScreens::EyeX, -100.0f, XreStandingEyes };
    vertibirdAssist(true, false);
    Logger::info(landing == 3 ? "VR: Aircraft: in the Vertibird's interior, on the ground" : "VR: Aircraft: in the Vertibird's interior, it hovers");
    return true;
  }


  void VrAircraft::vertibirdWalk(float right, float forward, float dt) {
    if (!g_xreInterior || g_xreLying)
      return;

    constexpr float Speed = 140.0f;
    dt = std::clamp(dt, 0.001f, 0.1f);

    float x = g_xreWalk.x + right * Speed * dt;
    float y = g_xreWalk.y + forward * Speed * dt;
    vrVertibirdCabinWalls(g_xreWalk.x, g_xreWalk.y, x, y);
    g_xreWalk = { x, y, XreStandingEyes };
  }


  void vrVertibirdCabinWalls(float fromX, float fromY, float& x, float& y) {
    // From the seat's eyes, from build_interior.py's section.py: the back's aisle beside its bed, narrower at its end; the front's room; only the door between
    constexpr float Bulkhead = -45.0f;
    constexpr float DoorLeft = -86.0f, DoorRight = -26.0f;
    constexpr float BackLeft = -151.0f, BackRight = -36.0f, BackEnd = -205.0f, NarrowFrom = -210.0f, NarrowLeft = -116.0f;
    constexpr float FrontLeft = -150.0f, FrontRight = 40.0f, FrontEnd = 35.0f;

    y = std::clamp(y, BackEnd, FrontEnd);
    bool wasBack = fromY < Bulkhead;

    if ((y < Bulkhead) != wasBack && (fromX < DoorLeft || fromX > DoorRight))
      y = wasBack ? Bulkhead - 1.0f : Bulkhead + 1.0f;

    if (y < Bulkhead)
      x = std::clamp(x, y < NarrowFrom ? NarrowLeft : BackLeft, BackRight);
    else
      x = std::clamp(x, FrontLeft, FrontRight);
  }


  float vrVertibirdCabinStandingEyes() {
    return XreStandingEyes;
  }


  float vrVertibirdCabinFloor() {
    return -86.0f;
  }


  // 04/12 (user: New Vegas Drivables' door minigun on ours; vr_door_gun.cpp): the cabin the gun hangs on, only ours with its back (as the
  // interior's things, vertibirdItemCount)
  uintptr_t vrAircraftDoorGunCabin() {
    static uintptr_t checked = 0;
    static bool hasBack = false;
    auto cabin = reinterpret_cast<uintptr_t>(g_xreShells[0].node);

    if (cabin != checked) {
      checked = cabin;
      hasBack = cabin && vrFindGameObject(cabin, "rear_00", ModelDepth);
    }

    return hasBack ? cabin : 0;
  }


  bool VrAircraft::vertibirdOwnPlace(VrVector3& place, bool& standing) const {
    if (m_kind != Kind::Vertibird || !m_piloting)
      return false;

    place    = g_xreWalk;
    standing = g_xreInterior;
    return true;
  }


  void VrAircraft::vertibirdSit(bool left) {
    g_xreSeatLeft = left;
    Logger::info(left ? "VR: Aircraft: in the Vertibird's left seat" : "VR: Aircraft: in the Vertibird's right seat");
    vertibirdSetInterior(false);
  }


  void VrAircraft::vertibirdTurn(float angle) {
    if (g_xreInterior)
      g_xreWalkYaw = std::remainder(g_xreWalkYaw + angle, 6.2831853f);
  }


  float VrAircraft::vertibirdStandingEyes() const {
    return XreStandingEyes - (-86.0f) + 0.0f;
  }


  uint32_t VrAircraft::vertibirdItemCount() const {
    // Only the back of our own: the one made for it (build_cabin.py --rear)
    static uintptr_t checked = 0;
    static bool hasBack = false;
    auto cabin = reinterpret_cast<uintptr_t>(g_xreShells[0].node);

    if (cabin != checked) {
      checked = cabin;
      hasBack = cabin && vrFindGameObject(cabin, "rear_00", ModelDepth);
    }

    return hasBack && g_xreInterior && !g_xreLying ? uint32_t(std::size(XreItems)) : 0;
  }


  bool VrAircraft::vertibirdItemPoint(uint32_t item, VrVector3& point, float& radius) const {
    VrVector3 seat, right, forward, up;

    if (item >= std::size(XreItems) || !vertibirdFrame(seat, right, forward, up))
      return false;

    const XreItem& thing = XreItems[item];
    point  = seat + right * (thing.x - g_xreWalk.x) + forward * (thing.y - g_xreWalk.y) + up * (thing.z - g_xreWalk.z);
    radius = thing.radius;
    return true;
  }


  std::string VrAircraft::vertibirdItemLabel(int32_t item) const {
    return std::string(XreItems[item].name) + "   A) " + XreItems[item].use;
  }


  void VrAircraft::vertibirdStandUp() {
    if (vertibirdSetInterior(true))
      g_xreWalk = { g_xreSeatLeft ? -2.0f * VrCabinScreens::EyeX : 0.0f, -33.0f, XreStandingEyes };
  }


  void VrAircraft::vertibirdSitNearest() {
    constexpr float Bulkhead = -45.0f;
    bool left = g_xreWalk.y >= Bulkhead ? g_xreWalk.x < -VrCabinScreens::EyeX : g_xreSeatLeft;

    // 12/11 (user: "inside the cabin, he standing and I getting up, it bugs"): the seat the other player sits in (riding
    // with us) is his: into the other one
    int32_t his = vrNetPeerRideSeatIn();

    if (his == (left ? 1 : 0)) {
      Logger::info(str::format("VR: Aircraft: the ", left ? "left" : "right", " seat is the other player's (he rides in it): into the ",
        left ? "right" : "left", " one"));
      left = !left;
    }

    vertibirdSit(left);
  }


  void VrAircraft::vertibirdJump(bool eject) {
    if (eject && vrJetIs(vrOptionsVertibirdModel()) && g_heliSounds)   // 05/12 jet B: the game's ejection seat
      vrAudioOnce(25, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\veic_ejection_seat_000.wav", 0.0f, 1.0f);

    // Out by its own way, in the air too
    int32_t landing = vertibirdLanding();

    if (uintptr_t object = player()) {
      g_xreJumpAt = readField<VrVector3>(object, VrGame::RefLocation);
      g_xreJumping = landing != 3;
      g_xreDoorOut = landing == 3;
      g_xreDoorOutSaw = false;
      g_xreDoorOutClock = 0.0f;
      g_xreJumpSeen = false;
      g_xreEject = eject && landing != 3;
      g_xreRidersJump = landing != 3;
      // 11/11 (passo 4): the mod's way out, then ours back to where it was in the air: our moves, not a travel of the
      // group (New Vegas Co-op told first)
      vrNvcoopRebasePlace(8000, eject ? VrNvcoopRebaseEject : landing == 3 ? VrNvcoopRebasePad : VrNvcoopRebaseParachute,
        eject ? "ejecting from the Vertibird" : landing == 3 ? "out of the Vertibird by its door" : "jumping out of the Vertibird");

      // 09/11 (user: "when my aircraft blows up I want it to fall to the ground and explode; I jump with the parachute and want to see it falling"): shot down and
      // left in the air, its wreck falls on, drawn as the other player's aircraft is (and sent to him), the aircraft itself back at the platform
      bool downed = xreGlobal(XreCrashing, 0.0f) > 0.0f || xreGlobal(XreHealth, 1.0f) <= 0.0f;
      VrVector3 seat, right, forward, up;

      bool framed = landing != 3 && vertibirdSeatFrame(seat, right, forward, up);
      bool high = false;

      if (framed) {
        float share = 1.0f;
        high = vrNetRay(seat - VrVector3 { 0.0f, 0.0f, 3.0f * VrGameUnitsPerMetre }, seat - VrVector3 { 0.0f, 0.0f, 11.0f * VrGameUnitsPerMetre }, share) == 0
            && vertibirdFloor() > 4.0f * VrGameUnitsPerMetre;
      }

      Logger::info(str::format("VR: Aircraft: out in the air: ", eject ? "ejected" : "jumped", ", shot down ", downed ? 1 : 0, ", high enough to fall ", high ? 1 : 0,
        " (its floor ", vertibirdFloor() / VrGameUnitsPerMetre, " m)"));

      if (framed && (downed || high)) {
        float length = std::sqrt(forward.x * forward.x + forward.y * forward.y);
        VrVector3 flat = length > 1e-4f ? VrVector3 { forward.x / length, forward.y / length, 0.0f } : VrVector3 { 0.0f, 1.0f, 0.0f };
        VrVector3 velocity = flat * (m_vertibirdSpeed * VrGameUnitsPerMetre) + VrVector3 { 0.0f, 0.0f, m_vertibirdClimb * VrGameUnitsPerMetre };
        vrNetOwnWreck(seat, right, forward, up, velocity);
        g_xreSendHome = true;
      }

      // Its crash ends in an explosion that kills him, wherever he is by then
      xreSetGlobal(XreCrashing, 0.0f);
      g_xreJumpStart = std::chrono::steady_clock::now();
      vertibirdSetInterior(false);
      xreSetGlobal(XreLanding, 0.0f);
      xreSetGlobal(XreShutDown, 1.0f);
      Logger::info(landing == 3 ? "VR: Aircraft: out of the Vertibird by its door" : eject ? "VR: Aircraft: ejecting from the Vertibird" : "VR: Aircraft: jumping out of the Vertibird");
    }
  }


  bool VrAircraft::vertibirdTakeJumpers(std::vector<uintptr_t>& jumpers, VrVector3& from) {
    if (!g_xreJumpersReady)
      return false;

    jumpers = g_xreJumpers;
    from = g_xreJumpAt;
    g_xreJumpers.clear();
    g_xreJumpersReady = false;
    return true;
  }


  bool VrAircraft::vertibirdCrashing() const {
    return xreGlobal(XreCrashing, 0.0f) > 0.5f;
  }


  bool VrAircraft::vertibirdTakeEject() {
    bool done = g_xreEjectDone;
    g_xreEjectDone = false;
    return done;
  }


  void VrAircraft::vertibirdItemUse(int32_t item) {
    if (XreItems[item].kind == XreItemUse::Seat) {
      vertibirdSit(XreItems[item].slot == 1);
    } else if (XreItems[item].kind == XreItemUse::Jump) {
      vertibirdJump(false);
    } else if (XreItems[item].kind == XreItemUse::Sleep) {
      // On it, the head on its pillow at its far end, the legs towards the door
      g_xreLying = true;
      g_xreWalk = { XreItems[item].x, -188.0f, -48.0f };
      g_xreWalkYaw = 0.0f;
      Logger::info("VR: Aircraft: lying on the Vertibird's bed");
    } else {
      g_xreItemQueued = item;
    }
  }


  bool VrAircraft::vertibirdLying() const {
    return g_xreLying;
  }


  void VrAircraft::vertibirdGetUp() {
    g_xreLying = false;
    g_xreWalk = { -40.0f, -135.0f, XreStandingEyes };
    Logger::info("VR: Aircraft: up from the Vertibird's bed");
  }


  // 11/11 (user: "lying on the bed in the aircraft I took damage and it exploded"; the log: the sleep menu while it hovered
  // 17 m up, after it our body 20 m under the eyes, then its health 2500 -> 2160 and its script's crash): the game's sleep
  // is only on the ground; hovering, the bed is only for lying
  bool VrAircraft::vertibirdCanSleep() const {
    return vertibirdLanding() == 3 && !vertibirdCrashing();
  }


  void VrAircraft::vertibirdSleep() {
    if (!vertibirdCanSleep()) {
      static uint32_t s_logs = 0;

      if (s_logs++ < 10)
        Logger::info(str::format("VR: Aircraft: the bed: no sleep while it is not landed (landing ", vertibirdLanding(), ", its floor ",
          vertibirdFloor() / VrGameUnitsPerMetre, " m): only lying"));

      return;
    }

    g_xreSleepQueued = true;
  }


  bool VrAircraft::vertibirdShuttingDown() const {
    return xreGlobal(XreShutDown, 0.0f) > 0.5f;
  }


  bool VrAircraft::vertibirdControlsOn() const {
    return xreGlobal(XreManual, 0.0f) > 0.0f;
  }


  void VrAircraft::vertibirdLand() {
    uintptr_t form = xreForm(XreLanding);

    if (form && VrGameMemory::readable(form, GlobalValue + sizeof(float))) {
      float one = 1.0f;
      std::memcpy(reinterpret_cast<void*>(form + GlobalValue), &one, sizeof(one));
    }
  }


  // 05/12 C (user, flying 0af4d19cdd0a: "the Little Bird is HITTING SOMETHING INVISIBLE IN THE AIR and falling; when it explodes, crashes
  // etc. it must follow the SAME LOGIC as the game, not our mod's"; the Apache the same). Proved on log 051838 and in XRocket.esp (read
  // only): every '33 lost' is one destruction stage of XRE's unseen collider (XRocketVertibirdCollider: DEST health 300 in 9 stages, the
  // script's DamagePerStage = RColliderHealth / 9 = 33), whose box is ~4.3 x 5.3 x 6.5 m round the player (its convex shape), far wider
  // than the Little Bird; its OnHit counts ANY round in it (ours left from XRE's gun place, 1.78 m under the cockpit: inside it; an enemy's
  // that would miss the small model). The '1246 lost' was XRE's scripted collision (a bounce: its velocity x RDamagePerVel 2 + 5 stages),
  // its check run with the Vertibird's size because something was within the small model's reach ahead. So in the personal 12/13
  // (d3d9.vrHeliOwnHull): XRE's damage recording (RDamageRecording) and its collision response (RCollision) off while flying; the hull
  // ours: the game's value per model (HelicopterSettings, read: 1250 the Little Bird, 1450 the Apache), mirrored in XRE's health for its
  // gauges and repairs; enemy hits on the collider (its RShotByWeapon) counted only when none of our rounds left in the last 0.3 s, each
  // XRE's own share (a stage, 1.32 %); impacts from OUR rays on the model's real extents (the body along its way, the rotor disc), by
  // speed in three tiers as the game's sounds (REGULAR / MEDIUM / HARD + the low 'sweetener'; thresholds ESTIMATED), touchdowns as the
  // soft-landing rule (up to 4 m/s level: nothing), a flip (landed on its side / upside down) destroys it, the low-hull alarm under 25 %;
  // at zero: XRE's destruction at once (its explosions, the pilot killed: what the game does to a destroyed vehicle's crew), no long fall
  namespace {

    constexpr uint32_t XreDamageRecording = 0x00BA0F;   // RDamageRecording
    constexpr uint32_t XreDrag            = 0x00B97F;   // Rdrag (05/12 jet B: off while the jet flies free)
    float  g_jetDragWas = -1.0f;
    constexpr uint32_t XreShotByWeapon    = 0x00B9FF;   // RShotByWeapon (the collider's OnHit sets it)
    bool   g_heliOwnHull = true;          // d3d9.vrHeliOwnHull
    float  g_heliShotClear = 5.0f;        // d3d9.vrHeliShotClearance (m): our rounds start this far along their way (clear of the collider)
    float  g_heliEnemyHit = 0.0132f;      // d3d9.vrHeliEnemyHitShare: a hit on the collider, a share of the hull
    int    g_heliHudSizeKey = 100;        // d3d9.vrHeliHudSize (%) (05/12 HUD: the game's own size; the menu's row an offset)
    int    g_heliHudDropKey = 0;          // d3d9.vrHeliHudDrop (degrees under the game's place; 0 = its own)
    bool   g_hullOn = false;              // ours now
    int    g_hullModel = -1;
    float  g_hull = 0.0f, g_hullMax = 1.0f, g_hullMirror = -1.0f;
    float  g_hullSavedRec = 1.0f, g_hullSavedCol = 1.0f;
    double g_heliOwnShotAt = -10.0;       // steady-clock seconds of our last round
    bool     g_heliCrewSafe = true;         // d3d9.vrHeliCrewFireSafe (05/12 guns)
    double   g_heliCrewShotAt = -10.0;      // a round made near our gun by another shooter (a passenger, XRE's gunner)
    uint32_t g_heliCrewShooter = 0;
    float  g_hullRayWait = 0.0f, g_hullBodyCool = 0.0f, g_hullRotorCool = 0.0f;
    float  g_hullPulse = 0.0f;            // a haptic pulse for both hands (taken by heliStickFlying)
    bool   g_hullAlarm = false;
    uint32_t g_hullLogs = 0, g_hullHits = 0, g_hullSound = 0;

    double steadyNow() {
      return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    float hullMaxOf(uint32_t m) {
      return m == 14 ? 1750.0f : m == 13 ? 1450.0f : 1250.0f;   // HelicopterSettings (read): the Apache 1450, the Little Bird 1250; JetSettings 1750
    }

    void hullSound(const char* name, uint32_t voice, float decibels) {
      vrAudioOnce(voice, (std::string("Data\\Sound\\fx\\FNVVR\\HeliPessoal\\") + name + ".wav").c_str(), decibels, 1.0f);
    }

    // one impact: tier 0 REGULAR, 1 MEDIUM, 2 HARD (the game's three, its low sweetener with the hard ones)
    void hullImpact(int tier) {
      static const char* const Regular[] = { "hit", "hit_2", "hit_3", "hit_4", "hit_5", "hit_6" };
      static const char* const Medium[]  = { "impact_medium_1", "impact_medium_2", "impact_medium_3", "impact_medium_4" };
      static const char* const Hard[]    = { "crash_metal", "crash_metal_2" };
      static const char* const Sub[]     = { "impact_sub_1", "impact_sub_2", "impact_sub_3", "impact_sub_4" };
      g_hullSound++;

      if (tier == 0)
        hullSound(Regular[g_hullSound % 6], 19, -3.0f);
      else if (tier == 1)
        hullSound(Medium[g_hullSound % 4], 19, -2.0f);
      else
        hullSound(Hard[g_hullSound % 2], 19, 0.0f);

      if (tier >= 1)
        hullSound(Sub[g_hullSound % 4], 20, tier == 2 ? 0.0f : -6.0f);

      g_hullPulse = std::max(g_hullPulse, tier == 0 ? 0.25f : tier == 1 ? 0.55f : 1.0f);
    }

    void hullDamage(float share, const char* why) {
      if (!g_hullOn || share <= 0.0f)
        return;

      const float before = g_hull;
      g_hull = std::max(0.0f, g_hull - share * g_hullMax);

      if (g_hullLogs < 80 && ++g_hullLogs)
        Logger::info(str::format("VR: Heli hull: ", why, ": ", int(before + 0.5f), " -> ", int(g_hull + 0.5f), " of ", int(g_hullMax), " (",
                                 int(share * 1000.0f) / 10.0f, " %)"));
    }

    // the impact's share of the hull by the closing speed (m/s): ESTIMATED tiers
    float impactShare(float closing, int& tier) {
      tier = closing < 3.0f ? 0 : closing < 8.0f ? 1 : 2;

      if (closing < 3.0f)
        return 0.0f;
      if (closing < 8.0f)
        return (closing - 3.0f) / 5.0f * 0.15f;
      if (closing < 18.0f)
        return 0.15f + (closing - 8.0f) / 10.0f * 0.6f;
      return 1.0f;
    }

    // XRE's damage and collision off while ours; back as they were after
    void hullTake(bool on, uint32_t model) {
      if (on == g_hullOn && (!on || int32_t(model) == g_hullModel))
        return;

      if (on) {
        g_hullSavedRec = xreGlobal(XreDamageRecording, 1.0f);
        g_hullSavedCol = xreGlobal(XreCollision, 1.0f);
        g_hullModel = int32_t(model);
        g_hullMax = hullMaxOf(model);
        const float base = xreGlobal(XreHealthBase, 0.0f), health = xreGlobal(XreHealth, 0.0f);
        g_hull = base > 1.0f && health > 0.0f ? g_hullMax * std::clamp(health / base, 0.0f, 1.0f) : g_hullMax;
        g_hullMirror = -1.0f;
        g_hullOn = true;
        Logger::info(str::format("VR: Heli hull: ours in model ", model, " (d3d9.vrHeliOwnHull): ", int(g_hull + 0.5f), " of ", int(g_hullMax),
          " (XRE's health ", health, " of ", base, "); XRE's damage recording (was ", g_hullSavedRec, ") and collision response (was ", g_hullSavedCol,
          ") off while flying; impacts from our rays on the model's extents, enemy hits on its collider counted, our rounds start ",
          g_heliShotClear, " m along their way"));
      } else {
        xreSetGlobal(XreDamageRecording, g_hullSavedRec);
        xreSetGlobal(XreCollision, g_hullSavedCol);
        vrAudioLoop(18, "", false, 0.0f, 1.0f);
        g_hullAlarm = false;
        g_hullOn = false;
        g_hullModel = -1;
        Logger::info(str::format("VR: Heli hull: back to XRE's (recording ", g_hullSavedRec, ", collision ", g_hullSavedCol, ")"));
      }
    }

    bool hullOwnBlast(std::string& why);        // 06/12 own fire (below, with our rounds)
    std::string hullRecentShooters();

    // each frame (updateVertibird): ours on / off, the enemy hits, the mirror in XRE's health, the alarm, zero
    void hullTick(bool flying, uint32_t model, bool forces) {
      hullTake(g_heliOwnHull && flying && ((forces && (model == 12 || model == 13)) || (vrJetIs(model) && vrJetFlightOn())), model);

      if (!g_hullOn)
        return;

      xreSetGlobal(XreDamageRecording, 0.0f);
      xreSetGlobal(XreCollision, 0.0f);

      // a repair of XRE's (its platform's service) raises its health over our mirror: ours follows
      const float base = xreGlobal(XreHealthBase, 0.0f), health = xreGlobal(XreHealth, -1.0f);

      if (base > 1.0f && g_hullMirror >= 0.0f && health > g_hullMirror + 1.0f) {
        g_hull = std::min(g_hullMax, g_hullMax * health / base);
        Logger::info(str::format("VR: Heli hull: repaired by XRE to ", int(g_hull + 0.5f), " of ", int(g_hullMax)));
      }

      // the collider hit (its OnHit): an enemy's unless one of our rounds left now
      if (xreGlobal(XreShotByWeapon, 0.0f) > 0.5f) {
        xreSetGlobal(XreShotByWeapon, 0.0f);
        g_hullHits++;

        if (g_heliCrewSafe && steadyNow() - g_heliCrewShotAt < 0.3) {
          // 05/12 guns (log 052146: 151 rounds made near our gun by another shooter while 29 collider hits were counted as an enemy's): a
          // round of a shooter riding with us left within 0.3 s: not counted (d3d9.vrHeliCrewFireSafe); NOT proven to be the cause: logged
          if (g_hullLogs < 80 && ++g_hullLogs)
            Logger::info(str::format("VR: Heli hull: its collider hit ", steadyNow() - g_heliCrewShotAt, " s after a round of another shooter near our gun (0x", std::hex, g_heliCrewShooter, std::dec,
              ", riding with us?): not counted (d3d9.vrHeliCrewFireSafe)"));
        } else if (std::string own; hullOwnBlast(own)) {
          // 06/12 own fire: one of our rockets / missiles within 25 m of us, or burst within 1 s that close (overtaken while accelerating)
          if (g_hullLogs < 80 && ++g_hullLogs)
            Logger::info(str::format("VR: Heli hull: its collider hit with ", own, ": not counted (never our own fire)"));
        } else if (steadyNow() - g_heliOwnShotAt > 0.3) {
          hullDamage(g_heliEnemyHit, str::format("hit by a weapon (an enemy's; ", hullRecentShooters(), ")").c_str());
          hullImpact(0);
        } else if (g_hullLogs < 80 && ++g_hullLogs) {
          Logger::info("VR: Heli hull: its collider hit while our rounds leave: not counted (never our own fire)");
        }
      }

      if (base > 1.0f) {
        g_hullMirror = base * g_hull / g_hullMax;
        xreSetGlobal(XreHealth, g_hullMirror);
      }

      const bool alarm = g_hull < 0.25f * g_hullMax && g_hull > 0.0f;

      if (alarm != g_hullAlarm) {
        g_hullAlarm = alarm;
        Logger::info(alarm ? "VR: Heli hull: under 25 %: the alarm" : "VR: Heli hull: the alarm off");
      }

      vrAudioLoop(18, "Data\\Sound\\fx\\FNVVR\\HeliPessoal\\alarm.wav", alarm, -4.0f, 1.0f);

      if (g_hull <= 0.0f) {
        Logger::info(str::format("VR: Heli hull: DESTROYED (model ", model, "): XRE's destruction at once (its explosions, the crew killed), ",
                                 "no long fall; hits on the collider so far ", g_hullHits));
        hullImpact(2);
        xreSetGlobal(XreDestruct, 1.0f);
        hullTake(false, model);
      }
    }

    // a touchdown (heliForceStep, the first frame on the skids / wheels): the soft-landing rule, the flip check
    bool hullImpactDamage(float share, float closing, bool grounded, const std::string& why);   // 05/12 hull fix (below)

    void hullTouchdown(float sink, float upZ) {
      if (!g_hullOn)
        return;

      // 05/12 hull fix: nothing while XRE lands / takes off by its script (its own touchdown)
      if (const int32_t landing = int32_t(xreGlobal(XreLanding, 0.0f)); landing == 1 || landing == 2) {
        Logger::info(str::format("VR: Heli hull: a touchdown at ", sink, " m/s during XRE's scripted landing / take-off (landing ", landing, "): not counted"));
        return;
      }

      const float tilt = std::acos(std::clamp(upZ, -1.0f, 1.0f)) * 57.29578f;

      if (upZ < 0.5f) {
        hullDamage(1.0f, str::format("landed on its side / upside down (", int(tilt), " degrees): the flip check").c_str());
        hullImpact(2);
        return;
      }

      float share = sink <= 4.0f ? 0.0f : std::clamp((sink - 4.0f) / 8.0f, 0.0f, 1.0f);

      if (tilt > 25.0f)
        share = std::max(share, 0.3f);

      if (share > 0.0f) {
        if (hullImpactDamage(share, sink, false, str::format("hard touchdown at ", sink, " m/s, ", int(tilt), " degrees")))
          hullImpact(share >= 0.15f ? 2 : 1);
      } else if (sink > 1.5f) {
        hullImpact(0);
      }
    }

    // 05/12 hull fix (user: "the Apache and the helicopter are EXPLODING BY THEMSELVES"; log 051918: the Little Bird's rotor 'struck
    // something' 0.36 / 0.47 / 0.50 m from its hub at 0 m/s closing three times, 778 -> 0, DESTROYED with no hit on the collider; the
    // Apache and the jet 34 'body hit something at 3.2-4.1 m/s', each just over the 3 m/s threshold: our rays met the aircraft itself).
    // Now: our own Havok ray (as vr_plane_physics' rawRay) that says WHAT it met; everything of the aircraft passed through (XRE's
    // references: its collider, cockpit and parts; the player; whatever is not solid world: actors, projectiles, debris, clutter); the
    // rays start OUTSIDE the craft's own box (its real extents, ESTIMATED) and outside the mast / fuselage zone; a hit counts only when it
    // is coming closer (its distance shrinking between two samples: nothing that travels with us), at a real closing speed, within the
    // short reach for that speed; nothing on the ground or while XRE lands / takes off by its script; and a hard safety: one impact per
    // 0.5 s at most, never over 40 % of the hull from impacts within 2 s below the 'destroyed' speed (18 m/s). Each counted hit and each
    // clamp is logged with what was hit (reference, base, form type, layer, distance)
    struct HullHit { bool hit = false; float fraction = 1.0f; uint32_t layer = 0, kind = 0, refId = 0, baseId = 0; int baseType = -1; uintptr_t ref = 0; };
    float  g_hullBodyPrev = -1.0f;            // the body ray's last hit (m from its start), -1 none
    double g_hullBodyPrevAt = 0.0;
    float  g_hullWingPrev[6] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
    double g_hullWingPrevAt[6] = { };
    double g_hullLastImpactAt = -10.0;
    double g_hullRecentAt[8] = { };
    float  g_hullRecentShare[8] = { };
    uint32_t g_hullRecentNext = 0, g_hullSkipLogs = 0, g_hullRaysCast = 0;
    int    g_hullRayOk = -1;

    // the game's Havok ray (bhkPickData 0x004A3C20, its ends 0x004A3DA0 / 0x004A3EB0, the filter 0x004A3F70 (layer 0x23), cast by the
    // player's cell's bhkWorld 0x004543C0 via vtable +0xC8; fraction +0x40, collidable +0x80): what it met, its reference by its body
    bool hullRawRay(const VrVector3& from, const VrVector3& to, HullHit& out) {
      using PickInitFn   = void  (__fastcall*)(void* pick, void* unused);
      using PickPointFn  = void  (__fastcall*)(void* pick, void* unused, const VrVector3* point);
      using PickFilterFn = void  (__fastcall*)(void* pick, void* unused, uint32_t filter);
      using CellWorldFn  = void* (__fastcall*)(void* cell, void* unused);
      using WorldPickFn  = bool  (__fastcall*)(void* world, void* unused, void* pick);
      using ObjectForBodyFn = uint8_t* (__cdecl*)(uint8_t* body);
      using FindReferenceFn = uint8_t* (__cdecl*)(uint8_t* object);
      constexpr uintptr_t PickInit = 0x004A3C20, PickFrom = 0x004A3DA0, PickTo = 0x004A3EB0, PickFilter = 0x004A3F70, CellWorld = 0x004543C0;
      static const uint8_t PickInitPrologue[]   = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x4D, 0xFC };
      static const uint8_t PickPointPrologue[]  = { 0x53, 0x8B, 0xDC, 0x51, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04 };
      static const uint8_t PickFilterPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8D, 0x4D, 0x08 };
      static const uint8_t CellWorldPrologue[]  = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xFC };
      out = HullHit();

      if (g_hullRayOk < 0) {
        g_hullRayOk = VrGameMemory::matches(PickInit, PickInitPrologue, sizeof(PickInitPrologue))
                   && VrGameMemory::matches(PickFrom, PickPointPrologue, sizeof(PickPointPrologue))
                   && VrGameMemory::matches(PickTo, PickPointPrologue, sizeof(PickPointPrologue))
                   && VrGameMemory::matches(PickFilter, PickFilterPrologue, sizeof(PickFilterPrologue))
                   && VrGameMemory::matches(CellWorld, CellWorldPrologue, sizeof(CellWorldPrologue)) ? 1 : 0;
        Logger::info(g_hullRayOk ? "VR: Heli hull: the game's Havok ray found (our impact rays, with what they meet)"
                                 : "VR: Heli hull: the game's Havok ray NOT where it was found: no impact rays (no impact damage)");
      }

      auto sane = [] (const VrVector3& p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::fabs(p.x) < 1.0e6f && std::fabs(p.y) < 1.0e6f && std::fabs(p.z) < 1.0e6f;
      };
      const uintptr_t self = player();

      if (g_hullRayOk != 1 || !self || !sane(from) || !sane(to) || vrLength(to - from) > 150.0f * VrGameUnitsPerMetre)
        return false;

      void* cell = VrGameMemory::readable(self + RefParentCell, 4) ? readField<void*>(self, RefParentCell) : nullptr;
      void* world = cell ? reinterpret_cast<CellWorldFn>(CellWorld)(cell, nullptr) : nullptr;

      if (!world)
        return false;

      vrCrashPhysicsBegin("heli hull impact ray");
      alignas(16) uint8_t pick[0x100] = { };
      reinterpret_cast<PickInitFn>(PickInit)(pick, nullptr);
      reinterpret_cast<PickPointFn>(PickFrom)(pick, nullptr, &from);
      reinterpret_cast<PickPointFn>(PickTo)(pick, nullptr, &to);
      reinterpret_cast<PickFilterFn>(PickFilter)(pick, nullptr, 0x23u);
      auto vtable = readField<uintptr_t>(reinterpret_cast<uintptr_t>(world), 0);
      reinterpret_cast<WorldPickFn>(readField<uintptr_t>(vtable, 0xC8))(world, nullptr, pick);
      vrCrashPhysicsEnd();
      g_hullRaysCast++;

      uintptr_t collidable = 0;
      std::memcpy(&collidable, pick + 0x80, sizeof(collidable));

      if (!collidable)
        return true;

      float fraction = 1.0f;
      std::memcpy(&fraction, pick + 0x40, sizeof(fraction));
      out.hit = true;
      out.fraction = std::clamp(fraction, 0.0f, 1.0f);

      if (!VrGameMemory::readable(collidable, 0x20))
        return true;

      out.layer = readField<uint32_t>(collidable, 0x1C) & 0x7F;
      out.kind = readField<uint8_t>(collidable, 0x18);
      static const bool canFind = VrGameMemory::matches(VrGame::FindReferenceFor3D, VrGame::FindReferenceFor3DPrologue, sizeof(VrGame::FindReferenceFor3DPrologue));

      // a rigid body (the collidable + its owner's offset): its bhkCollisionObject, that one's scene object, its reference
      if (out.kind == 1 && canFind) {
        auto* body = reinterpret_cast<uint8_t*>(collidable + int8_t(readField<uint8_t>(collidable, 0x10)));
        uint8_t* object = VrGameMemory::readable(reinterpret_cast<uintptr_t>(body), 0x40) ? reinterpret_cast<ObjectForBodyFn>(VrGame::CollisionObjectForBody)(body) : nullptr;
        uint8_t* scene = object && VrGameMemory::readable(reinterpret_cast<uintptr_t>(object), 0x10)
          ? readField<uint8_t*>(reinterpret_cast<uintptr_t>(object), VrGame::CollisionSceneObject) : nullptr;
        uint8_t* ref = scene && VrGameMemory::readable(reinterpret_cast<uintptr_t>(scene), 0x20) ? reinterpret_cast<FindReferenceFn>(VrGame::FindReferenceFor3D)(scene) : nullptr;
        out.ref = reinterpret_cast<uintptr_t>(ref);
      }

      if (out.ref && VrGameMemory::readable(out.ref, RefBaseForm + 4)) {
        out.refId = readField<uint32_t>(out.ref, VrGame::FormId);
        const uintptr_t base = readField<uintptr_t>(out.ref, RefBaseForm);

        if (base && VrGameMemory::readable(base, 0x10)) {
          out.baseId = readField<uint32_t>(base, VrGame::FormId);
          out.baseType = int(readField<uint8_t>(base, VrGame::FormType));
        }
      }

      return true;
    }

    std::string hullHitText(const HullHit& h, float metres) {
      return str::format("reference 0x", std::hex, h.refId, " base 0x", h.baseId, std::dec, " form type ", h.baseType, " layer ", h.layer,
                         " collidable type ", h.kind, " at ", metres, " m along the ray");
    }

    // statics, animated statics, glass, trees, props, terrain, traps, ground, invisible walls (as vr_plane_physics' solidLayer): the
    // world a hull can strike; actors (8, 30), projectiles (6), debris, clutter and the like are passed through
    bool hullSolidLayer(uint32_t layer) {
      return layer == 1 || layer == 2 || layer == 3 || layer == 9 || layer == 10 || layer == 13 || layer == 14 || layer == 17 || layer == 27;
    }

    // along from -> to, the first solid thing that is not the aircraft's own (XRE's references, the player) and not inside its own box
    // (by place: XRE's unseen collider, ~4.3 x 5.3 x 6.5 m round the player, when its reference is not read); false = nothing
    bool hullRay(const VrVector3& from, const VrVector3& to, const VrVector3& eyes, float& metres, HullHit& met) {
      const float u = VrGameUnitsPerMetre;
      const float total = vrLength(to - from);
      metres = total / u;

      if (total < 1e-3f)
        return false;

      const uintptr_t self = player();
      VrVector3 start = from;

      for (int i = 0; i < 5; i++) {
        HullHit h;

        if (!hullRawRay(start, to, h) || !h.hit)
          return false;

        const VrVector3 point = start + (to - start) * h.fraction;
        const float along = vrLength(point - from);
        const char* skip = nullptr;
        bool marker = false;   // 06/12

        if (h.ref && h.ref == self)
          skip = "the player";
        else if (h.ref && g_xreIndex >= 0 && (h.baseId >> 24) == uint32_t(g_xreIndex))
          skip = "an XRE reference (XRocket.esp's: its collider, cockpit, parts, platform pads)";
        // 06/12 (user: "up in the air it caught on something and took damage"; logs-0412 060259 L12838-13185: the rotor and the body
        // on references 0x16674e / 0x16688d-f, base 0x21 = FalloutNV.esm's CollisionMarker, layer 3, invisible blockers: the hull
        // 1431 -> 82 of 1450): an invisible collision marker is never a hull impact (nor a round's end)
        else if (h.ref && h.baseId == 0x00000021u) {
          skip = "an invisible collision marker (FalloutNV.esm's CollisionMarker 0x21)";
          marker = true;
        }
        else if (!hullSolidLayer(h.layer))
          skip = "not solid world (actor, projectile, debris, clutter ...)";
        else if (!h.ref && h.layer != 13 && vrLength(point - eyes) < 4.8f * u)
          skip = "inside XRE's collider's reach (by place, no reference)";

        if (!skip) {
          metres = along / u;
          met = h;
          return true;
        }

        static uint32_t s_markerLogs = 0;   // 06/12: the markers' own count (the general one is spent by take-off)

        if ((g_hullSkipLogs < 40 && ++g_hullSkipLogs) || (marker && s_markerLogs < 30 && ++s_markerLogs))
          Logger::info(str::format("VR: Heli hull: a ray passed through ", skip, ": ", hullHitText(h, along / u)));

        start = point + (to - from) * (0.05f * u / total);

        if (vrLength(start - from) >= total)
          return false;
      }

      return false;
    }

    // an impact's damage through the safety: none on the ground or while XRE lands / takes off by its script; one per 0.5 s; at most
    // 40 % of the hull from impacts within 2 s unless at the 'destroyed' speed (18 m/s and over)
    bool hullImpactDamage(float share, float closing, bool grounded, const std::string& why) {
      const int32_t landing = int32_t(xreGlobal(XreLanding, 0.0f));
      const double now = steadyNow();

      if (share <= 0.0f)
        return false;

      if (grounded || landing != 0) {
        if (g_hullLogs < 80 && ++g_hullLogs)
          Logger::info(str::format("VR: Heli hull: SAFETY: not counted (", grounded ? "on the ground" : "XRE's scripted landing / take-off", ", landing ", landing,
                                   "): ", why));
        return false;
      }

      if (now - g_hullLastImpactAt < 0.5) {
        if (g_hullLogs < 80 && ++g_hullLogs)
          Logger::info(str::format("VR: Heli hull: SAFETY: not counted (", now - g_hullLastImpactAt, " s after the last impact, 0.5 s apart at least): ", why));
        return false;
      }

      float recent = 0.0f;

      for (uint32_t i = 0; i < 8; i++)
        if (now - g_hullRecentAt[i] < 2.0)
          recent += g_hullRecentShare[i];

      if (closing < 18.0f && recent + share > 0.4f) {
        const float kept = std::max(0.0f, 0.4f - recent);
        Logger::info(str::format("VR: Heli hull: SAFETY: clamped ", int(share * 1000.0f) / 10.0f, " % to ", int(kept * 1000.0f) / 10.0f, " % (", int(recent * 1000.0f) / 10.0f,
                                 " % from impacts in the last 2 s, 40 % at most below 18 m/s): ", why));
        share = kept;

        if (share <= 0.0f)
          return false;
      }

      g_hullLastImpactAt = now;
      g_hullRecentAt[g_hullRecentNext % 8] = now;
      g_hullRecentShare[g_hullRecentNext % 8] = share;
      g_hullRecentNext++;
      hullDamage(share, why.c_str());
      return true;
    }

    // obstacles: rays on the model's real extents (the body along its way, the rotor disc / the jet's wings), 20 times a second; the
    // velocity in m/s; grounded: on its skids / wheels
    VrVector3 hullCollide(VrVector3 v, const VrVector3& eyes, const VrVector3& forward, const VrVector3& right, const VrVector3& up,
                          uint32_t model, float dt, bool grounded) {
      if (!g_hullOn)
        return v;

      const float u = VrGameUnitsPerMetre;
      const bool apache = model == 13, jet = vrJetIs(model);
      // its box round the eyes over the ground (metres, ESTIMATED from the models): ahead, behind (the tail), each side
      const float front = jet ? 3.7f : apache ? 2.6f : 1.6f, back = jet ? 11.7f : apache ? 12.0f : 5.5f, side = jet ? 1.6f : apache ? 1.6f : 1.0f;
      // the rotor disc (the jet: its wings from their root, 8 m back), and the mast / fuselage zone no strike is counted in
      const float rotor = jet ? 5.3f : apache ? 7.0f : 5.44f, hubZone = jet ? 1.6f : 1.2f;
      const float hubUp = jet ? -0.8f : apache ? 0.9f : 0.62f, hubBack = jet ? 8.0f : apache ? 0.3f : 0.58f;
      g_hullBodyCool = std::max(0.0f, g_hullBodyCool - dt);
      g_hullRotorCool = std::max(0.0f, g_hullRotorCool - dt);
      g_hullRayWait -= dt;

      if (g_hullRayWait > 0.0f)
        return v;

      g_hullRayWait = 0.05f;
      const double now = steadyNow();
      const int32_t landing = int32_t(xreGlobal(XreLanding, 0.0f));

      if (grounded || landing != 0) {
        g_hullBodyPrev = -1.0f;
        for (float& w : g_hullWingPrev)
          w = -1.0f;
        return v;
      }

      // the body: along its way over the ground, from its box's edge that way (outside itself), its distance followed
      const float flatSpeed = std::hypot(v.x, v.y);
      VrVector3 fwdFlat = { forward.x, forward.y, 0.0f }, rightFlat = { right.x, right.y, 0.0f };
      const float fl = vrLength(fwdFlat), rl = vrLength(rightFlat);
      fwdFlat = fl > 1e-3f ? fwdFlat * (1.0f / fl) : VrVector3 { 0.0f, 1.0f, 0.0f };
      rightFlat = rl > 1e-3f ? rightFlat * (1.0f / rl) : VrVector3 { 1.0f, 0.0f, 0.0f };

      if (flatSpeed > 1.0f) {
        const VrVector3 way = VrVector3 { v.x, v.y, 0.0f } * (1.0f / flatSpeed);
        const float wf = vrDot(way, fwdFlat), wr = std::abs(vrDot(way, rightFlat));
        const float tf = wf > 1e-3f ? front / wf : wf < -1e-3f ? back / -wf : 1e6f, tr = wr > 1e-3f ? side / wr : 1e6f;
        const float edge = std::min(tf, tr) + 0.3f;
        const VrVector3 from = eyes - up * (0.6f * u) + way * (edge * u);
        const float track = std::max(3.0f, flatSpeed * 0.6f), contact = flatSpeed * 0.1f + 0.4f;
        float d = 0.0f;
        HullHit met;

        if (hullRay(from, from + way * (track * u), eyes, d, met)) {
          const float elapsed = float(now - g_hullBodyPrevAt);
          const float measured = g_hullBodyPrev >= 0.0f && elapsed > 0.01f && elapsed < 0.2f ? (g_hullBodyPrev - d) / elapsed : 0.0f;

          if (d <= contact && g_hullBodyCool <= 0.0f && measured >= std::max(3.0f, 0.5f * flatSpeed)) {
            const float closing = std::min(measured, flatSpeed * 1.2f);
            int tier = 0;
            const float part = impactShare(closing, tier);
            const std::string why = str::format("the body hit ", hullHitText(met, d), " at ", closing, " m/s closing (speed toward it ", flatSpeed,
              ", the distance ", g_hullBodyPrev, " -> ", d, " m in ", elapsed, " s; ", tier == 0 ? "REGULAR" : tier == 1 ? "MEDIUM" : "HARD", ")");

            if (hullImpactDamage(part, closing, false, why)) {
              hullImpact(tier);
              v = v - way * (closing * 1.3f);
            }

            g_hullBodyCool = 0.5f;
          }

          g_hullBodyPrev = d;
          g_hullBodyPrevAt = now;
        } else {
          g_hullBodyPrev = -1.0f;
        }
      } else {
        g_hullBodyPrev = -1.0f;
      }

      // the rotor disc: six rays in its plane from beyond the mast zone to the blades' tips (the jet: its two wings, beyond the fuselage)
      const VrVector3 hub = eyes + up * (hubUp * u) - forward * (hubBack * u);

      for (int k = 0; k < 6; k++) {
        if (jet && k != 1 && k != 4)
          continue;

        const float a = jet ? (k == 1 ? 1.5707963f : -1.5707963f) : float(k) * 1.0471976f;
        const VrVector3 dir = forward * std::cos(a) + right * std::sin(a);
        const VrVector3 from = hub + dir * (hubZone * u);
        float d = 0.0f;
        HullHit met;

        if (!hullRay(from, hub + dir * (rotor * u), eyes, d, met)) {
          g_hullWingPrev[k] = -1.0f;
          continue;
        }

        const float r = hubZone + d;
        const float toward = vrDot(v, dir);
        const float elapsed = float(now - g_hullWingPrevAt[k]);
        const float measured = g_hullWingPrev[k] >= 0.0f && elapsed > 0.01f && elapsed < 0.2f ? (g_hullWingPrev[k] - r) / elapsed : 0.0f;
        g_hullWingPrev[k] = r;
        g_hullWingPrevAt[k] = now;

        if (g_hullRotorCool > 0.0f || r <= hubZone + 0.05f || toward < 2.0f || measured < std::max(1.0f, 0.4f * toward))
          continue;

        const float closing = std::min(measured, toward * 1.2f);
        const std::string why = str::format(jet ? "a wing struck " : "the rotor struck ", hullHitText(met, d), " (", r, " m from its hub, closing ", closing,
          " m/s, toward it ", toward, " m/s)");

        if (hullImpactDamage(0.25f, closing, false, why)) {
          hullImpact(2);
          v = v - dir * (closing * 1.3f + 2.0f);
        }

        g_hullRotorCool = 1.0f;
      }

      return v;
    }
  }


  void vrAircraftSetHeliHull(bool ownHull, float shotClearance, float enemyHitShare, int32_t hudSize, int32_t hudDrop) {
    g_heliOwnHull = ownHull;
    g_heliShotClear = std::clamp(shotClearance, 0.0f, 15.0f);
    g_heliEnemyHit = std::clamp(enemyHitShare, 0.0f, 0.5f);
    g_heliHudSizeKey = std::clamp(hudSize, 20, 100);
    g_heliHudDropKey = std::clamp(hudDrop, 0, 40);
    Logger::info(str::format("VR: Heli hull (05/12 C): d3d9.vrHeliOwnHull ", ownHull ? "on (the game's hull per model; XRE's damage and collision off in 12/13)" : "off (XRE's)",
      ", d3d9.vrHeliShotClearance ", g_heliShotClear, " m, d3d9.vrHeliEnemyHitShare ", g_heliEnemyHit, "; the HUD: d3d9.vrHeliHudSize ", g_heliHudSizeKey,
      " %, d3d9.vrHeliHudDrop ", g_heliHudDropKey, " degrees under the line of sight (the VR menu's rows win when chosen)"));
  }

  float vrAircraftHeliHudSize() {
    int32_t c = vrOptionsHeliChoice(5);
    return float(c > 0 ? c : g_heliHudSizeKey) / 100.0f;
  }

  float vrAircraftHeliHudDrop() {
    int32_t c = vrOptionsHeliChoice(6);
    return float(c >= 0 ? c : g_heliHudDropKey);
  }

  int32_t vrAircraftHeliHudSizeKey() {
    return g_heliHudSizeKey;
  }

  int32_t vrAircraftHeliHudDropKey() {
    return g_heliHudDropKey;
  }


  bool VrAircraft::vertibirdFrame(VrVector3& eyes, VrVector3& right, VrVector3& forward, VrVector3& up) const {
    if (m_kind != Kind::Vertibird || !m_piloting || !m_hasPose)
      return false;

    uintptr_t cockpit = reference3D(g_xreCockpit);

    if (!cockpit)
      return false;

    float r[9];
    std::memcpy(r, reinterpret_cast<const void*>(cockpit + VrGame::ObjectWorldRotation), sizeof(r));
    eyes    = m_pose.position;
    right   = {  r[0],  r[3],  r[6] };
    forward = {  r[2],  r[5],  r[8] };
    up      = { -r[1], -r[4], -r[7] };
    return true;
  }


  void VrAircraft::vertibirdTakeHit(float damage) const {
    if (m_kind != Kind::Vertibird || !m_piloting)
      return;

    float health = xreGlobal(XreHealth, 0.0f) - damage;
    xreSetGlobal(XreHealth, health);

    if (health <= 0.0f)
      xreSetGlobal(XreCrashing, 1.0f);
  }


  bool VrAircraft::vertibirdSeatFrame(VrVector3& seat, VrVector3& right, VrVector3& forward, VrVector3& up) const {
    VrVector3 eyes;

    if (!vertibirdFrame(eyes, right, forward, up))
      return false;

    seat = eyes - (right * g_xreWalk.x + forward * g_xreWalk.y + up * g_xreWalk.z);
    return true;
  }


  // 21/11 (co-op, user: "the helicopters don't show for my brother"): another player's Vertibird model drawn as he draws it
  float vrAircraftHeliSizeOf(uint32_t model) {
    return xreModelSizeOf(model);
  }

  VrVector3 vrAircraftHeliShiftOf(uint32_t model) {
    return xreModelShiftOf(model);
  }

  float vrAircraftHeliDropOf(uint32_t model) {
    return xreModelDropOf(model);
  }

  // 22/11 (co-op, user: "both of us flying together in the cabins"): the cabin's other seat's eyes from the pilot's, along the
  // aircraft's right (game units, as drawn). Measured on each model: the pilot's eye mirrored about its cabin's centreline (the
  // exporters' info.json, left_seat_eye_x_units / other_seat_eye_x_units: Gazelle -44.56, Alouette II -69.68, Trotter Fly +61.98,
  // Shark +49.76), grown with the model about its seats (its eyes at the pilot's height, its seat as far back); the Vertibird's
  // left seat (twice the cabin's half, 112) otherwise
  float vrAircraftHeliOtherSeatX(uint32_t model) {
    // 05/12: 12 the Little Bird's passenger seat (its prefab's, 53.9 units right); 13 the Apache: tandem, the front seat straight ahead
    if (model == 13)
      return 0.0f;

    const float measured = model == 8 ? -44.557f : model == 9 ? -69.682f : model == 10 ? 61.981f : model == 11 ? 49.764f : model == 12 ? 53.89f : 0.0f;
    return measured != 0.0f ? measured * xreModelSizeOf(model) : -2.0f * VrCabinScreens::EyeX;
  }


  // 05/12 (co-op, the Apache's tandem seats): the other seat's eyes along the nose and up from the pilot's (0 for side-by-side cabins)
  VrVector3 vrAircraftHeliOtherSeatAlong(uint32_t model) {
    return model == 13 ? VrVector3 { 0.0f, 82.21f, -33.87f } * xreModelSizeOf(13) : VrVector3 { 0.0f, 0.0f, 0.0f };
  }


  // 05/12 build A: one step of the force model (units/s in and out). The collective (the left stick or the lever, eased 0.25 s) sets
  // the rotor's thrust along the rotor's axis (its up): 0 = the weight (it hovers), +1 = 1 + collective share of g, -1 = 1 - it; the
  // thrust grown with the tilt by d3d9.vrHeliHoverComp; +8 % translational lift from 8 to 18 m/s; ground effect up to +12 % within a
  // rotor's radius of the floor; gravity 9.81; drag along the nose / across / along the up (the top speed at the model's tilt, the climb
  // at full collective; across 4x, so it never drifts sideways); on its skids/wheels (XRE's floor reading, believed with our ray) it
  // stops sinking, slides to a stop and settles level
  VrVector3 VrAircraft::heliForceStep(VrVector3 vUnits, float dt) {
    constexpr float G = 9.81f, Radians = 3.14159265f / 180.0f;
    const float u = VrGameUnitsPerMetre;
    const uint32_t model = vrOptionsVertibirdModel();
    const HeliForces hf = heliForces(model);
    const float dragQuad = G * std::tan(hf.tilt * Radians) / (hf.topSpeed * hf.topSpeed);
    const float dragUp = G * hf.collective / (hf.climb * hf.climb);
    VrVector3 v = vUnits * (1.0f / u);

    static float s_coll = 0.0f, s_rayWait = 0.0f, s_logClock = 0.0f;
    static bool  s_near = false, s_onGround = false;
    s_coll += (m_stickLift - s_coll) * (1.0f - std::exp(-dt / 0.25f));

    // the floor: XRE's reading (its skids', ours drawn there) believed near the ground only with our own ray (it can read 0 high up)
    float h = vertibirdFloor() / u;
    s_rayWait -= dt;

    if (h > 6.0f) {
      s_near = false;
    } else if (s_rayWait <= 0.0f) {
      s_rayWait = 0.1f;
      float share = 1.0f;
      VrVector3 eyes = m_pose.position;
      s_near = vrNetRay(eyes, eyes - VrVector3 { 0.0f, 0.0f, (215.0f - xreModelDrop()) + 8.0f * u }, share) == 1;   // build B: -1 = no ray
    }

    const float flat = std::hypot(v.x, v.y);
    const float tiltCos = m_freeUp.z;
    const float comp = 1.0f + (1.0f / std::max(tiltCos, 0.6f) - 1.0f) * g_heliHoverComp;
    const float etl = 0.08f * std::clamp((flat - 8.0f) / 10.0f, 0.0f, 1.0f);
    const float ge = s_near ? 0.12f * std::max(0.0f, 1.0f - h / hf.rotorRadius) : 0.0f;
    const float thrust = G * std::max(0.0f, 1.0f + s_coll * hf.collective) * comp * (1.0f + etl + ge);
    const float vf = vrDot(v, m_freeForward), vr = vrDot(v, m_freeRight), vu = vrDot(v, m_freeUp);
    VrVector3 a = m_freeUp * thrust - VrVector3 { 0.0f, 0.0f, G };
    a = a - m_freeForward * (dragQuad * vf * std::abs(vf) + 0.03f * vf) - m_freeRight * (4.0f * dragQuad * vr * std::abs(vr) + 0.35f * vr)
          - m_freeUp * (dragUp * vu * std::abs(vu) + 0.05f * vu);
    v = v + a * dt;

    // on the skids / wheels
    bool ground = s_near && h < 0.08f && v.z <= 0.0f;

    if (ground) {
      if (!s_onGround) {
        Logger::info(str::format("VR: Heli flight: touched down (model ", model, ") at ", -v.z, " m/s down, ", flat, " m/s along", v.z < -4.0f ? ": HARD" : ""));
        hullTouchdown(-v.z, m_freeUp.z);   // 05/12 C
      }

      v.z = 0.0f;
      float k = std::exp(-3.0f * dt);
      v.x *= k;
      v.y *= k;
      VrVector3 level = { m_freeForward.x, m_freeForward.y, 0.0f };

      if (std::hypot(level.x, level.y) > 0.05f)
        xreTurnToward(m_freeForward, m_freeUp, m_freeRight, xreUnit(level, { 0.0f, 1.0f, 0.0f }), { 0.0f, 0.0f, 1.0f }, dt * 60.0f * Radians);
    }

    s_onGround = ground;
    s_logClock += dt;

    if (s_logClock >= 5.0f) {
      s_logClock = 0.0f;
      Logger::info(str::format("VR: Heli flight (model ", model, model == 12 ? " Little Bird" : " Apache", ", forces): sticks pitch ", m_stickPitch, " roll ",
        m_stickRoll, " yaw ", m_stickYaw, " collective ", m_stickLift, " (eased ", s_coll, "); thrust ", thrust, " m/s2 (tilt comp ", comp, ", ETL ", etl,
        ", ground effect ", ge, "); speed ", std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z), " m/s (along the nose ", vf, ", across ", vr, "), climb ", v.z,
        " m/s; tilt ", std::acos(std::clamp(tiltCos, -1.0f, 1.0f)) / Radians, " deg, nose ", std::asin(std::clamp(m_freeForward.z, -1.0f, 1.0f)) / Radians,
        " deg, bank ", std::asin(std::clamp(m_freeRight.z, -1.0f, 1.0f)) / Radians, " deg; skids ", s_near ? str::format(h, " m over the floor") : std::string("high"),
        "; hands on the collective ", g_heliHeld[0] ? 1 : 0, " cyclic ", g_heliHeld[1] ? 1 : 0, "; turn assist ", g_heliAssist,
        ", auto-level ", heliAutoLevelRate(), " deg/s"));
    }

    v = hullCollide(v, m_pose.position, m_freeForward, m_freeRight, m_freeUp, model, dt, ground || (s_near && h < 1.0f));   // 05/12 C: our rays on its real extents (hull fix: not on the skids)
    return v * u;
  }


  // 05/12 build A (the user: Forefront's "Stick Flying"; d3d9.vrHeliStickFlying / the VR menu): in the personal 12/13, flown free, a
  // grip closed with the hand at a handle (15 cm) takes it: the RIGHT hand the cyclic (moved forward/back = nose, to a side = roll,
  // full at 8 cm; the wrist twisted = yaw, full at 30 degrees, measured against its turn when taken, never added up), the LEFT hand the
  // collective (up/down, full at 10 cm, from neutral where it was taken). Let go = the thumbsticks again. The hand is drawn on the handle
  // (vrAircraftHeliHandPin) and buzzes with the stick's deflection
  bool VrAircraft::heliStickFlying(const VrHeliHands& in, float dt, VrHeliSticks& out) {
    out = VrHeliSticks { };
    out.haptic[0] = out.haptic[1] = g_hullPulse;   // 05/12 C: an impact felt in both hands
    g_hullPulse = 0.0f;

    // 05/12: the personal jet: its side-stick (right hand) and throttle (left hand), their grips read from its NIF (vr_jet.cpp)
    if (vrJetIs(vrOptionsVertibirdModel())) {
      VrJetFrame jf;
      const bool framed = vertibirdFrame(jf.eyes, jf.right, jf.forward, jf.up);
      const bool flying = framed && m_kind == Kind::Vertibird && m_piloting && m_free && !m_vertibirdChaseOn;
      bool pin[2] = { };
      VrVector3 pinAt[2];
      VrHeliSticks jo;
      const bool held = vrJetStickFlying(in, jf, xreModelShiftOf(VrJetModel), xreModelSizeOf(VrJetModel), flying, dt, jo, pin, pinAt);

      for (uint32_t h = 0; h < 2; h++) {
        out.taken[h] = jo.taken[h];
        out.haptic[h] = std::max(out.haptic[h], jo.haptic[h]);
        g_heliPin[h] = pin[h];
        g_heliPinAt[h] = pinAt[h];
        g_heliHeld[h] = jo.taken[h];
      }

      out.pitch = jo.pitch;
      out.roll = jo.roll;
      out.yaw = jo.yaw;
      out.lift = jo.lift;
      return held;
    }
    static bool s_grip[2] = { }, s_taken[2] = { };
    static VrVector3 s_start[2] = { }, s_startRight = { };
    static float s_buzz[2] = { }, s_logClock = 0.0f;
    const uint32_t model = vrOptionsVertibirdModel();
    VrVector3 eyes, right, forward, up;
    const bool on = heliStickFlyingOn() && (model == 12 || model == 13) && m_kind == Kind::Vertibird && m_piloting && m_free
                 && !m_vertibirdChaseOn && vertibirdFrame(eyes, right, forward, up);

    if (!on) {
      for (uint32_t h = 0; h < 2; h++) {
        if (s_taken[h])
          Logger::info(str::format("VR: Heli sticks: the ", h ? "cyclic" : "collective", " let go (not flying free in 12/13 now)"));

        s_taken[h] = s_grip[h] = false;
        g_heliPin[h] = g_heliHeld[h] = false;
      }

      return false;
    }

    const float u = VrGameUnitsPerMetre;
    const VrVector3 shift = xreModelShiftOf(model);
    const float size = xreModelSizeOf(model);
    const VrVector3* handles = model == 12 ? LittleBirdHandles : ApacheHandles;
    auto local = [&] (const VrVector3& p) { VrVector3 d = p - eyes; return VrVector3 { vrDot(d, right), vrDot(d, forward), vrDot(d, up) }; };
    auto localDir = [&] (const VrVector3& d) { return VrVector3 { vrDot(d, right), vrDot(d, forward), vrDot(d, up) }; };
    auto axis = [] (float metres, float full, float dead) {
      float a = std::abs(metres) < dead ? 0.0f : (metres - std::copysign(dead, metres)) / (full - dead);
      return std::clamp(a, -1.0f, 1.0f);
    };
    float deflection[2] = { };

    for (uint32_t h = 0; h < 2; h++) {
      const VrVector3 at = shift + handles[h] * size;
      const VrVector3 handle = eyes + right * at.x + forward * at.y + up * at.z;
      const bool grip = in.grip[h] && in.tracked[h];
      const VrVector3 hand = local(in.pose[h].position);

      if (grip && !s_grip[h] && !s_taken[h] && in.tracked[h] && vrLength(in.pose[h].position - handle) < 0.15f * u) {
        s_taken[h] = true;
        s_start[h] = hand;

        if (h == 1)
          s_startRight = localDir(in.pose[h].right);

        out.haptic[h] = 0.4f;
        Logger::info(str::format("VR: Heli sticks: the ", h ? "cyclic taken by the right hand" : "collective taken by the left hand", " (",
          int(vrLength(in.pose[h].position - handle) / u * 100.0f), " cm from its handle)"));
      } else if (!grip && s_taken[h]) {
        s_taken[h] = false;
        Logger::info(str::format("VR: Heli sticks: the ", h ? "cyclic" : "collective", " let go (the thumbstick again)"));
      }

      s_grip[h] = grip;
      out.taken[h] = s_taken[h];
      g_heliHeld[h] = s_taken[h];

      if (!s_taken[h]) {
        g_heliPin[h] = false;
        continue;
      }

      const VrVector3 moved = (hand - s_start[h]) * (1.0f / u);   // m, on the aircraft's axes

      if (h == 1) {
        out.roll  = axis(moved.x, 0.08f, 0.008f);
        out.pitch = axis(moved.y, 0.08f, 0.008f);
        const VrVector3 now = localDir(in.pose[h].right);
        float twist = std::atan2(s_startRight.x * now.y - s_startRight.y * now.x, s_startRight.x * now.x + s_startRight.y * now.y);   // > 0 to the left
        out.yaw = axis(-twist, 0.52f, 0.07f);
        deflection[h] = std::max({ std::abs(out.roll), std::abs(out.pitch), std::abs(out.yaw) });
        // drawn: the hand where the stick's top goes (tilted by the deflection, 8 cm at its end)
        g_heliPinAt[h] = handle + right * (out.roll * 0.08f * u) + forward * (out.pitch * 0.08f * u);
      } else {
        out.lift = axis(moved.z, 0.10f, 0.01f);
        deflection[h] = std::abs(out.lift);
        g_heliPinAt[h] = handle + up * (out.lift * 0.10f * u);
      }

      g_heliPin[h] = true;
      s_buzz[h] -= dt;

      if (s_buzz[h] <= 0.0f && out.haptic[h] <= 0.0f) {
        s_buzz[h] = 0.1f;
        out.haptic[h] = 0.04f + 0.22f * deflection[h] + (deflection[h] >= 0.999f ? 0.2f : 0.0f);
      }
    }

    s_logClock += dt;

    if ((s_taken[0] || s_taken[1]) && s_logClock >= 5.0f) {
      s_logClock = 0.0f;
      Logger::info(str::format("VR: Heli sticks: cyclic ", s_taken[1] ? str::format("pitch ", out.pitch, " roll ", out.roll, " yaw (twist) ", out.yaw) : std::string("free"),
        "; collective ", s_taken[0] ? str::format(out.lift) : std::string("free")));
    }

    return s_taken[0] || s_taken[1];
  }


  bool vrAircraftHeliHandPin(uint32_t hand, VrVector3& at) {
    if (hand > 1 || !g_heliPin[hand])
      return false;

    at = g_heliPinAt[hand];
    return true;
  }


  bool vrAircraftHeliHandleHeld(uint32_t hand) {
    return hand < 2 && g_heliHeld[hand];
  }


  void vrAircraftSetHeliAutoLevel(int32_t level) {
    g_heliAutoLevelKey = std::clamp(level, 0, 2);
    Logger::info(str::format("VR: Aircraft: the personal helicopters' levelling with the stick let go (05/12 A2): d3d9.vrHeliAutoLevel ", g_heliAutoLevelKey,
      g_heliAutoLevelKey == 0 ? " (off: the attitude held, as in the game; B levels)" : g_heliAutoLevelKey == 1 ? " (slow, 12 deg/s)" : " (fast, 35 deg/s)",
      " (the VR menu's row wins when chosen)"));
  }


  int32_t vrAircraftHeliAutoLevelKey() {
    return g_heliAutoLevelKey;
  }


  void vrAircraftSetHeliFlight(int32_t flightModel, bool stickFlying, float assist, float hoverComp, int32_t sensitivity, bool invertPitch) {
    g_heliFlightKey = flightModel == 0 ? 0 : 1;
    g_heliStickFlyingKey = stickFlying;
    g_heliAssist = std::clamp(assist, 0.0f, 1.0f);
    g_heliHoverComp = std::clamp(hoverComp, 0.0f, 1.0f);
    g_heliSensKey = std::clamp(sensitivity, 50, 200);
    g_heliInvertKey = invertPitch;
    Logger::info(str::format("VR: Aircraft: the personal helicopters' flight (05/12 build A): d3d9.vrHeliFlightModel ", g_heliFlightKey,
      g_heliFlightKey ? " (the force model: thrust, gravity, drag, skids)" : " (our free flight)", ", d3d9.vrHeliStickFlying ", stickFlying ? "on" : "off",
      ", d3d9.vrHeliAssist ", g_heliAssist, ", d3d9.vrHeliHoverComp ", g_heliHoverComp, "; the helicopters' sticks (8-13): d3d9.vrHeliStickSensitivity ",
      g_heliSensKey, " %, d3d9.vrHeliInvertPitch ", invertPitch ? "on" : "off", " (the VR menu's rows win when chosen)"));
  }


  int32_t vrAircraftHeliFlightModelKey() {
    return g_heliFlightKey;
  }


  bool vrAircraftHeliStickFlyingKey() {
    return g_heliStickFlyingKey;
  }


  float vrAircraftHeliSensitivity() {
    int32_t c = vrOptionsHeliChoice(2);
    return float(c >= 0 ? c : g_heliSensKey) / 100.0f;
  }


  bool vrAircraftHeliInvertPitch() {
    int32_t c = vrOptionsHeliChoice(3);
    return c >= 0 ? c == 1 : g_heliInvertKey;
  }


  void vrAircraftSetHeliPersonal(bool profiles, bool stickAnim, float seatBack) {
    g_heliProfiles = profiles;
    g_heliStickAnim = stickAnim;
    g_heliPersonalBack = std::clamp(seatBack, -0.5f, 1.0f);
    Logger::info(str::format("VR: Aircraft: personal helicopters (12 Little Bird, 13 Apache; only with their files in Data): d3d9.vrHeliProfiles = ",
      profiles ? "on (their own flight feel)" : "off (as the small helicopters 8-11)", ", d3d9.vrHeliStickAnim = ", stickAnim ? "on" : "off",
      ", d3d9.vrHeliPersonalSeatBack = ", g_heliPersonalBack, " m"));
  }


  bool vrAircraftHeliProfiles() {
    return g_heliProfiles;
  }

  bool VrAircraft::vertibirdHasCabin() const {
    return m_kind == Kind::Vertibird && g_xreShells[0].node != nullptr;
  }


  bool VrAircraft::vertibirdScreen(bool map, VrVector3& centre, VrVector3& normal, VrVector3& side, float& width, float& height) const {
    VrVector3 eyes, right, forward, up;

    if (!vertibirdHasCabin() || m_vertibirdChaseOn || !vertibirdFrame(eyes, right, forward, up))
      return false;

    auto world = [&] (const float* v) { return right * v[0] + forward * v[1] + up * v[2]; };

    if (vrOptionsVertibirdModel() >= 8) {
      static const float FaceAt[3] = { 12.0f, 52.0f, -20.0f }, FaceN[3] = { -0.2105f, -0.9123f, 0.3509f }, FaceR[3] = { 0.9744f, -0.2248f, 0.0f };
      static const float MapAt[3]  = { 44.0f, 50.0f, -12.0f }, MapN[3]  = { -0.6489f, -0.7374f, 0.1770f }, MapR[3]  = { 0.7508f, -0.6606f, 0.0f };
      centre = eyes + world(map ? MapAt : FaceAt) - (right * g_xreWalk.x + forward * g_xreWalk.y + up * g_xreWalk.z);
      normal = world(map ? MapN : FaceN);
      side   = world(map ? MapR : FaceR);
      width  = map ? 26.0f : 38.0f;
      height = map ? 0.0f : 38.0f * VrCabinScreens::FaceHeight / VrCabinScreens::FaceWidth;
      return true;
    }
    centre = eyes + world(map ? VrCabinScreens::MapCentre : VrCabinScreens::FaceCentre) - (right * g_xreWalk.x + forward * g_xreWalk.y + up * g_xreWalk.z);
    normal = world(map ? VrCabinScreens::MapNormal : VrCabinScreens::FaceNormal);
    side   = world(map ? VrCabinScreens::MapRight : VrCabinScreens::FaceRight);
    width  = map ? VrCabinScreens::MapWidth : VrCabinScreens::FaceWidth;
    height = map ? 0.0f : VrCabinScreens::FaceHeight;
    return true;
  }


  void VrAircraft::vertibirdPanel(VrCabinView& view) const {
    view.speed    = m_vertibirdSpeed;
    view.climb    = m_vertibirdClimb;
    view.altitude = vertibirdFloor() / VrGameUnitsPerMetre;

    float accelMax = xreGlobal(XreAccelMax, 0.0f);
    float health   = xreGlobal(XreHealthBase, 0.0f);
    float fuel     = xreGlobal(XreFuelBase, 0.0f);
    view.throttle = accelMax > 1e-3f ? xreGlobal(XreAccel, 0.0f) / accelMax : 0.0f;
    view.hull     = health > 1e-3f ? xreGlobal(XreHealth, health) / health : 1.0f;
    view.fuel     = fuel > 1e-3f ? xreGlobal(XreFuel, fuel) / fuel : 1.0f;
    view.ammo     = 1.0f - std::clamp(xreGlobal(XreAmmoGone, 0.0f), 0.0f, 1.0f);
    view.weapon   = int32_t(xreGlobal(XreWeapon, 0.0f));
    view.light    = xreGlobal(XreLight, 0.0f) > 0.5f;
    view.landing  = vertibirdLanding();
    view.hud      = !xreHudOff();

    VrVector3 eyes, right, forward, up;

    if (vertibirdFrame(eyes, right, forward, up)) {
      constexpr float ToDegrees = 180.0f / 3.14159265f;
      view.heading = std::atan2(forward.x, forward.y) * ToDegrees;
      view.pitch   = std::asin(std::clamp(forward.z, -1.0f, 1.0f)) * ToDegrees;
      view.roll    = std::atan2(-right.z, up.z) * ToDegrees;
    }
  }


  void VrAircraft::vertibirdSticks(float pitch, float yaw, float roll, float lift) {
    // 06/12 (user on the Little Bird: "the way it flies is not good, with the right stick it stutters"; logs-0412 060523 L17336-18303:
    // 32 'Event hitch' of 40-110 ms in its 12 windows, 24 of them the eyes' (the scene / water passes, textures made on the way);
    // the cyclic's values come every frame (vr_stereo_renderer: 0.15 dead zone per axis, rescaled): not proven which he felt): for 3 s
    // from a cyclic push (12 times a session) the frames, the slow ones (> 40 ms), the stick's own jumps and the airframe's turn-rate
    // jumps (> 60 deg/s from one frame to the next with dt under 40 ms) with the hand still (< 0.05) = steps not from the hand
    {
      struct Trace {
        bool on = false, has = false;
        double start = 0.0, last = 0.0;
        float sp = 0.0f, sr = 0.0f, ang[3] = { }, rate[3] = { };
        uint32_t frames = 0, slow = 0, stickSteps = 0, jumps = 0, jumpsNoHand = 0;
        float slowMs = 0.0f, slowWorst = 0.0f, worstJump = 0.0f, worstJumpDt = 0.0f, worstJumpStick = 0.0f;
        int worstAxis = -1;
      };
      static Trace t;
      static uint32_t windows = 0;
      const uint32_t model = vrOptionsVertibirdModel();
      VrVector3 e, r, f, up;
      const bool known = (model == 12 || model == 13) && vertibirdFree() && vertibirdFrame(e, r, f, up);
      const double now = steadyNow();

      if (!t.on && known && windows < 12 && (std::abs(pitch) > 0.05f || std::abs(roll) > 0.05f)) {
        t = Trace { };
        t.on = true;
        t.start = now;
        windows++;
      }

      if (t.on && !known)
        t.on = false;

      if (t.on) {
        constexpr float D = 57.29578f;
        const float ang[3] = { std::atan2(f.x, f.y) * D, std::asin(std::clamp(f.z, -1.0f, 1.0f)) * D, std::atan2(-r.z, up.z) * D };
        const float dt = float(now - t.last);

        if (t.has && dt > 1e-4f) {
          if (dt > 0.040f) {
            t.slow++;
            t.slowMs += dt * 1000.0f;
            t.slowWorst = std::max(t.slowWorst, dt * 1000.0f);
          }

          const float stickMove = std::max(std::abs(pitch - t.sp), std::abs(roll - t.sr));

          if (stickMove > 0.2f)
            t.stickSteps++;

          for (int i = 0; i < 3; i++) {
            float step = ang[i] - t.ang[i];
            step -= 360.0f * std::round(step / 360.0f);
            const float rate = step / dt;

            if (t.frames > 1 && dt < 0.040f && std::abs(rate - t.rate[i]) > 60.0f) {
              t.jumps++;

              if (stickMove < 0.05f)
                t.jumpsNoHand++;

              if (std::abs(rate - t.rate[i]) > t.worstJump) {
                t.worstJump = std::abs(rate - t.rate[i]);
                t.worstJumpDt = dt * 1000.0f;
                t.worstJumpStick = stickMove;
                t.worstAxis = i;
              }
            }

            t.rate[i] = rate;
          }
        }

        for (int i = 0; i < 3; i++)
          t.ang[i] = ang[i];

        t.sp = pitch;
        t.sr = roll;
        t.last = now;
        t.has = true;
        t.frames++;

        if (now - t.start >= 3.0) {
          t.on = false;
          Logger::info(str::format("VR: Heli stick trace (model ", model, "): 3 s from a cyclic push: ", t.frames, " frames, ", t.slow, " over 40 ms (",
            t.slowMs, " ms in all, worst ", t.slowWorst, "); the stick's own jumps over 0.2 in a frame ", t.stickSteps, "; the airframe's turn-rate jumps over 60 deg/s ",
            t.jumps, " (", t.jumpsNoHand, " with the hand still), the worst ", t.worstJump, " deg/s on ", t.worstAxis == 0 ? "the heading" : t.worstAxis == 1 ? "the nose" : t.worstAxis == 2 ? "the bank" : "-",
            " (frame ", t.worstJumpDt, " ms, the stick moved ", t.worstJumpStick, "); now the stick pitch ", pitch, " roll ", roll));
        }
      }
    }

    m_stickPitch = pitch;
    m_stickYaw   = yaw;
    m_stickRoll  = roll;
    m_stickLift  = lift;
    g_heliStickNow[0] = pitch;     // 05/12: the personal helicopters' cyclic / collective drawn from them
    g_heliStickNow[1] = yaw;
    g_heliStickNow[2] = roll;
    g_heliStickNow[3] = lift;
  }


  void VrAircraft::vertibirdAssist(bool level, bool down) {
    if (level && !m_assistLevel)
      Logger::info(down ? "VR: Aircraft: levelling the Vertibird and going down" : "VR: Aircraft: levelling the Vertibird");

    m_assistLevel = level;
    m_assistDown  = level && down;
  }


  float VrAircraft::vertibirdPower() const {
    float most  = xreGlobal(XreAccelMax, 0.0f);
    float share = most > 1e-3f ? xreGlobal(XreAccel, 0.0f) / most : 0.0f;
    return std::clamp(0.75f * share + 0.25f * m_vertibirdSpeed / 16.0f, 0.0f, 1.0f);
  }


  bool VrAircraft::vertibirdBoosting() const {
    return g_xreVars.boosters && *g_xreVars.boosters > 2.5 && *g_xreVars.boosters < 3.5;
  }


  bool VrAircraft::updateFreeFlight(float dt, float* delta) {
    // Degrees a second at the stick's end
    constexpr float MaxPitch = 85.0f, MaxYaw = 65.0f, MaxRoll = 130.0f;
    // Units/s2 along its up, its stick's end; across its nose its speed dies away by this a second, along it with no power by this
    constexpr float LiftUp = 330.0f, LiftDown = 400.0f, Across = 1.3f, Brake = 0.7f;
    constexpr float DownSpeed = 190.0f;
    constexpr float Radians = 3.14159265f / 180.0f;

    if (!g_xreCockpit || !VrGameMemory::readable(g_xreCockpit, RefAngles + 12) || !refStillLive(g_xreCockpit))   // 05/12 C
      return false;

    dt = std::clamp(dt, 0.001f, 0.1f);

    XreMatrix own = xreFromAngles(g_xreCockpit);
    VrVector3 ownRight   = {  own.m[0],  own.m[3],  own.m[6] };
    VrVector3 ownUp      = { -own.m[1], -own.m[4], -own.m[7] };
    VrVector3 ownForward = {  own.m[2],  own.m[5],  own.m[8] };

    bool wanted = vrOptionsVertibirdFree() && xreGlobal(XreManual, 0.0f) > 0.5f && xreGlobal(XreLanding, 0.0f) == 0.0f && xreGlobal(XreCrashing, 0.0f) < 0.5f
               && xreGlobal(XreShutDown, 0.0f) < 0.5f;

    if (wanted && !m_free) {
      if (!xreFindVariables()) {
        if (!g_xreVarsLogged)
          Logger::warn("VR: Aircraft: the Vertibird's flight variables were not found, it flies as its script does");

        g_xreVarsLogged = true;
        wanted = false;
      } else {
        if (!m_freeBlending) {
          m_freeForward = ownForward;
          m_freeUp      = ownUp;
          m_freeRight   = ownRight;
          m_freeHeading = float(*g_xreVars.heading);
        }

        m_free = true;
        m_freeBlending = false;
        m_ratePitch = m_rateYaw = m_rateRoll = 0.0f;

        float tiltMax = xreGlobal(XreTiltMax, 35.0f), maxAng = xreGlobal(XreMaxAng, 135.0f), minAng = xreGlobal(XreMinAng, 65.0f);
        g_xreSavedTiltMax = tiltMax < 1000.0f ? tiltMax : 35.0f;
        g_xreSavedMaxAng  = maxAng < 1000.0f ? maxAng : 135.0f;
        g_xreSavedMinAng  = minAng > -1000.0f ? minAng : 65.0f;
        Logger::info(str::format("VR: Aircraft: free flight, its tilt ", *g_xreVars.tilt, " and heading ", *g_xreVars.heading, " (limits were ", g_xreSavedMinAng, " to ", g_xreSavedMaxAng, ")"));

        if (uintptr_t node = reference3D(g_xreCockpit)) {
          float r[9];
          std::memcpy(r, reinterpret_cast<const void*>(node + VrGame::ObjectWorldRotation), sizeof(r));
          Logger::info(str::format("VR: Aircraft: its nose from its angles ", ownForward.x, ", ", ownForward.y, ", ", ownForward.z,
            ", as drawn ", r[2], ", ", r[5], ", ", r[8], "; its top from its angles ", ownUp.x, ", ", ownUp.y, ", ", ownUp.z, ", as drawn ", -r[1], ", ", -r[4], ", ", -r[7]));
        }
      }
    }

    if (!wanted && m_free) {
      m_free = false;
      m_freeBlending = true;
      m_assistLevel = false;
      m_assistDown = false;
      xreSetGlobal(XreTiltMax, g_xreSavedTiltMax);
      xreSetGlobal(XreMaxAng, g_xreSavedMaxAng);
      xreSetGlobal(XreMinAng, g_xreSavedMinAng);
      Logger::info("VR: Aircraft: free flight off, the script takes it back");
    }

    if (m_free) {
      if (m_assistLevel && !m_assistDown && (std::abs(m_stickPitch) > 0.3f || std::abs(m_stickRoll) > 0.3f || std::abs(m_stickYaw) > 0.3f))
        m_assistLevel = false;

      if (m_assistLevel) {
        m_ratePitch = m_rateYaw = m_rateRoll = 0.0f;
        VrVector3 flat = { m_freeForward.x, m_freeForward.y, 0.0f };

        // Straight up or down: the way its belly or back faces
        if (std::hypot(flat.x, flat.y) < 0.05f)
          flat = { m_freeUp.x * (m_freeForward.z > 0.0f ? -1.0f : 1.0f), m_freeUp.y * (m_freeForward.z > 0.0f ? -1.0f : 1.0f), 0.0f };

        float left = xreTurnToward(m_freeForward, m_freeUp, m_freeRight, xreUnit(flat, { 0.0f, 1.0f, 0.0f }), { 0.0f, 0.0f, 1.0f }, dt * 100.0f * Radians);

        if (left < 1.5f * Radians && !m_assistDown)
          m_assistLevel = false;
      } else {
        // 21/11 (user: "tilting forward and back and turning less abrupt in the small helicopters"): the Gazelle / Alouette / Trotter
        // pitch and turn at 60 % of the Vertibird's rates, eased in more slowly (3 a second, not 5); rolling as before
        // 05/12: by model (heliProfile; the personal 12/13 their own with d3d9.vrHeliProfiles)
        const uint32_t heliModel = vrOptionsVertibirdModel();
        const HeliProfile hp = heliProfile(heliModel);
        // 05/12 build A (d3d9.vrHeliFlightModel 1, the personal 12/13): the force model's own rates (deg/s) and easing, and a coordinated
        // turn: a bank turns the nose along the way it goes (d3d9.vrHeliAssist)
        const bool forces = heliForceModel(heliModel);
        const HeliForces hf = heliForces(heliModel);
        float k = std::min(1.0f, dt * (forces ? hf.ease : hp.ease));
        float pitchMax = forces ? hf.pitchRate : MaxPitch * hp.pitch, yawMax = forces ? hf.yawRate : MaxYaw * hp.yaw;
        float rollMax = forces ? hf.rollRate : MaxRoll * hp.roll;
        // 05/12: the personal jet (14): its own rates (the wings' by the air's speed, the hover's), a pull in the hover is a climb
        float stickP = m_stickPitch, stickY = m_stickYaw, stickR = m_stickRoll;
        const bool jet = vrJetIs(heliModel) && vrJetFlightOn();

        if (jet) {
          float ease = 4.0f;
          vrJetRates(stickP, stickY, stickR, pitchMax, yawMax, rollMax, ease);
          k = std::min(1.0f, dt * ease);
        }

        float yawWanted = stickY * yawMax;

        // 05/12 A2: the coordinated turn no longer in the yaw about its own up (banked, that moved the nose up or down): below, about the
        // world's up

        m_ratePitch += (stickP * pitchMax - m_ratePitch) * k;
        m_rateYaw   += (yawWanted - m_rateYaw) * k;
        m_rateRoll  += (stickR * rollMax - m_rateRoll) * k;

        // Nose down about its right; to the right about its up; right wing down about its forward
        VrVector3 right = m_freeRight, up = m_freeUp, forward = m_freeForward;
        float pitch = -m_ratePitch * dt * Radians, yaw = -m_rateYaw * dt * Radians, roll = m_rateRoll * dt * Radians;

        forward = xreRotate(forward, right, pitch);
        up      = xreRotate(up, right, pitch);
        forward = xreRotate(forward, up, yaw);
        right   = xreCross(forward, up);
        up      = xreRotate(up, forward, roll);
        xreSquare(forward, up, right);
        m_freeForward = forward;
        m_freeUp      = up;
        m_freeRight   = right;

        // 05/12: the jet: the hover's tilt kept and levelled, the nose along its way, a stall's nose drop, the wheels on the slope
        if (jet)
          vrJetAttitude(m_freeForward, m_freeUp, m_freeRight, VrVector3 { float(*g_xreVars.velX), float(*g_xreVars.velY), float(*g_xreVars.velZ) }, dt);

        // 05/12 build A: the stick let go, the force model levels the airframe back (d3d9.vrHeliAssist)
        // 05/12 A2 (log 051757: the levelling at 30 deg/s pulled the nose back up as the stick was let go): the attitude HELD with the stick
        // let go; levelling only if the VR menu asks (Lento 12 / Rapido 35 deg/s); B still levels on purpose (m_assistLevel)
        const float levelRate = forces ? heliAutoLevelRate() : 0.0f;

        if (levelRate > 0.0f && std::abs(m_stickPitch) < 0.1f && std::abs(m_stickRoll) < 0.1f) {
          VrVector3 flat = { m_freeForward.x, m_freeForward.y, 0.0f };

          if (std::hypot(flat.x, flat.y) > 0.05f)
            xreTurnToward(m_freeForward, m_freeUp, m_freeRight, xreUnit(flat, { 0.0f, 1.0f, 0.0f }), { 0.0f, 0.0f, 1.0f }, dt * levelRate * Radians);
        }

        // the bank's coordinated turn (d3d9.vrHeliAssist): the heading turned about the WORLD's up, the nose's pitch and the bank kept
        if (forces && g_heliAssist > 0.0f) {
          const float flat = std::hypot(float(*g_xreVars.velX), float(*g_xreVars.velY)) / VrGameUnitsPerMetre;
          const float bank = std::asin(std::clamp(m_freeRight.z, -1.0f, 1.0f));   // > 0 the right wing up

          if (flat > 5.0f && std::abs(m_freeUp.z) > 0.2f) {
            const float turn = 9.81f * std::tan(std::clamp(bank, -1.2f, 1.2f)) / std::max(flat, 10.0f) * g_heliAssist * dt;   // radians, > 0 to the left
            const VrVector3 worldUp = { 0.0f, 0.0f, 1.0f };
            m_freeForward = xreRotate(m_freeForward, worldUp, turn);
            m_freeUp      = xreRotate(m_freeUp, worldUp, turn);
            m_freeRight   = xreRotate(m_freeRight, worldUp, turn);
            xreSquare(m_freeForward, m_freeUp, m_freeRight);
          }
        }
      }

      // Its speed: what the script has (a bounce is in it), what the power and the stick add, and what keeps it going where it points
      VrVector3 v = { float(*g_xreVars.velX), float(*g_xreVars.velY), float(*g_xreVars.velZ) };
      const VrVector3 vRead = v;   // 05/12 build A: the force model's start
      float boost  = vertibirdBoosting() && g_xreVars.boost ? float(*g_xreVars.boost) : 0.0f;
      float thrust = m_assistDown ? 0.0f : xreGlobal(XreAccel, 0.0f) + boost;
      // 21/11 (user: "going up and down smoother on the left stick"): in the small helicopters the stick's lift eased in over ~0.4 s
      // and at 70 % (the Vertibird's as before)
      static float easedLift = 0.0f;
      const HeliProfile lp = heliProfile(vrOptionsVertibirdModel());
      easedLift += (m_stickLift - easedLift) * (lp.liftEase > 0.0f ? 1.0f - std::exp(-dt / lp.liftEase) : 1.0f);
      float lift   = m_assistDown ? 0.0f : easedLift * (easedLift > 0.0f ? LiftUp : LiftDown) * lp.lift;
      v = v + m_freeForward * (thrust * dt) + m_freeUp * (lift * dt);

      float along = v.x * m_freeForward.x + v.y * m_freeForward.y + v.z * m_freeForward.z;
      VrVector3 across = v - m_freeForward * along;
      across = across * std::exp(-Across * dt);

      if (thrust < 1.0f)
        along *= std::exp(-Brake * dt);

      v = m_freeForward * along + across;

      // 05/12 build A (d3d9.vrHeliFlightModel 1; the personal 12/13): the rotor's thrust, gravity and drag instead (heliForceStep)
      if (heliForceModel(vrOptionsVertibirdModel())) {
        v = heliForceStep(vRead, dt);
      } else if (vrJetIs(vrOptionsVertibirdModel()) && vrJetFlightOn()) {
        // 05/12 jet B (log 051909: pushed in the hover it moved 1.4 m/s along the ground; XRocketVertiBirdScript multiplies its velocity by
        // 1 - Rdrag x V / RDragKneeVel each frame before moving it): XRE's drag off while the jet flies free, back after (vrJetDragBack)
        if (g_jetDragWas < 0.0f) {
          g_jetDragWas = xreGlobal(XreDrag, 0.0f);
          Logger::info(str::format("VR: Jet flight: XRE's drag (Rdrag ", g_jetDragWas, ") off while the jet flies free: it moves as asked"));
        }

        xreSetGlobal(XreDrag, 0.0f);
        // 05/12: the personal jet's flight (vr_jet.cpp): its wings and its hover, its wheels; then our rays on its real size (build C's hull)
        VrJetStepIn ji;
        ji.frame = VrJetFrame { m_pose.position, m_freeRight, m_freeForward, m_freeUp };
        ji.velocity = vRead;
        ji.floor = vertibirdFloor();
        ji.sticks[0] = m_stickPitch;
        ji.sticks[1] = m_stickYaw;
        ji.sticks[2] = m_stickRoll;
        ji.sticks[3] = m_stickLift;
        ji.assistDown = m_assistDown;
        ji.movedSpeed = m_vertibirdSpeed;
        ji.movedClimb = m_vertibirdClimb;
        const uintptr_t self = player();
        ji.cell = self && VrGameMemory::readable(self + RefParentCell, 4) ? readField<uintptr_t>(self, RefParentCell) : 0;
        ji.shift = xreModelShiftOf(VrJetModel);
        ji.size = xreModelSizeOf(VrJetModel);
        ji.dt = dt;
        const VrJetStepOut jo = vrJetStep(ji);
        VrVector3 vm = jo.velocity * (1.0f / VrGameUnitsPerMetre);

        if (jo.touchdown)
          hullTouchdown(jo.sink, m_freeUp.z);

        vm = hullCollide(vm, m_pose.position, m_freeForward, m_freeRight, m_freeUp, VrJetModel, dt, vrJetState().onGround);   // hull fix: not on its wheels
        v = vm * VrGameUnitsPerMetre;

        if (jo.destroy) {
          if (g_hullOn) {
            hullDamage(1.0f, "the jet crashed (its wheels too fast down, or its belly)");
          } else {
            xreSetGlobal(XreHealth, 0.0f);
            xreSetGlobal(XreDestruct, 1.0f);
          }
        }
      }

      if (m_assistDown) {
        float k = std::exp(-1.5f * dt);
        v.x *= k;
        v.y *= k;
        v.z += (-DownSpeed - v.z) * std::min(1.0f, dt * 1.5f);
      }

      *g_xreVars.velX = v.x;
      *g_xreVars.velY = v.y;
      *g_xreVars.velZ = v.z;

      // The script's turn, from which it aims its guns and places its HUD: the nose's way; straight up or down its heading is kept
      if (std::hypot(m_freeForward.x, m_freeForward.y) > 0.02f) {
        m_freeHeading = std::atan2(-m_freeForward.x, m_freeForward.y) / Radians;

        if (m_freeHeading < 0.0f)
          m_freeHeading += 360.0f;
      }

      *g_xreVars.tilt    = 90.0 + std::asin(std::clamp(-m_freeForward.z, -1.0f, 1.0f)) / Radians;
      *g_xreVars.heading = m_freeHeading;
      // 05/12 B2: the personal helicopters' HUD (heading, nose, bank, height over the floor)
      g_heliHudHeading = m_freeHeading;
      g_heliHudPitch   = std::asin(std::clamp(m_freeForward.z, -1.0f, 1.0f)) / Radians;
      g_heliHudBank    = -std::asin(std::clamp(m_freeRight.z, -1.0f, 1.0f)) / Radians;
      g_heliHudAlt     = vertibirdFloor() / VrGameUnitsPerMetre;
      *g_xreVars.steerT  = 0.0;
      *g_xreVars.steerH  = 0.0;
      xreSetGlobal(XreTiltMax, 1.0e7f);
      xreSetGlobal(XreMaxAng, 1.0e7f);
      xreSetGlobal(XreMinAng, -1.0e7f);

      if (++m_freeLogFrames > 600 && m_freeLogs < 40) {
        m_freeLogFrames = 0;
        m_freeLogs++;
        Logger::info(str::format("VR: Aircraft: free flight: forward ", m_freeForward.x, ", ", m_freeForward.y, ", ", m_freeForward.z, " up ", m_freeUp.z,
          ", ", v.x, ", ", v.y, ", ", v.z, " units/s, power ", thrust));
      }
    } else if (m_freeBlending) {
      if (xreTurnToward(m_freeForward, m_freeUp, m_freeRight, ownForward, ownUp, dt * 120.0f * Radians) < 0.5f * Radians)
        m_freeBlending = false;
    }

    if (!m_free && vrJetIs(vrOptionsVertibirdModel()))
      vrJetIdle(dt);   // 05/12: the jet not flown free: the hover's pose, gear down

    if (!m_free && g_jetDragWas >= 0.0f) {   // 05/12 jet B: XRE's drag back
      xreSetGlobal(XreDrag, g_jetDragWas);
      Logger::info(str::format("VR: Jet flight: XRE's drag back (", g_jetDragWas, ")"));
      g_jetDragWas = -1.0f;
    }

    if (!m_free && !m_freeBlending)
      return false;

    m_pose.forward = m_freeForward;
    m_pose.up      = m_freeUp;
    m_pose.right   = m_freeRight;

    XreMatrix actual = {{ m_freeRight.x, -m_freeUp.x, m_freeForward.x,
                          m_freeRight.y, -m_freeUp.y, m_freeForward.y,
                          m_freeRight.z, -m_freeUp.z, m_freeForward.z }};
    XreMatrix turn = xreMultiply(actual, xreTranspose(own));
    std::memcpy(delta, turn.m, sizeof(turn.m));
    return true;
  }


  void VrAircraft::vertibirdToggleHud() {
    g_xreHudHidden = !g_xreHudHidden;
    Logger::info(g_xreHudHidden ? "VR: Aircraft: the Vertibird's HUD is off" : "VR: Aircraft: the Vertibird's HUD is on");
  }


  void vrVertibirdCallShot(float heading) {
    g_xreCall.asked = true;
    g_xreCall.heading = heading;
    g_xreCall.instant = false;
  }


  // 30/11 (the vehicle menu, vr_vehicle_menu.cpp; user: "clicking it, it appears right in front of me"): the flare's call along the
  // player's heading, put down on its spot at once (no 40 m descent, no rotor sound)
  void vrVertibirdCallNow(float heading) {
    g_xreCall.asked = true;
    g_xreCall.heading = heading;
    g_xreCall.instant = true;
  }


  // 30/11 (the vehicle menu): whether our Vertibird can be called now, as xreCallStart refuses: 0 yes (metres = how far it is
  // parked; 30 or more if it is 10 m over or under), 1 XRocket.esp not loaded, 2 flying, in use or switched off, 3 FNVVR moves it
  // already (a call, sent home, its platform), 4 its references not found
  int vrVertibirdMenuStatus(float& metres) {
    metres = 0.0f;

    if (g_xreIndex < 0)
      return 1;

    double* starting = xreVariable(XreQuest, "StartFlight");
    float flight = xreGlobal(XreFlight, 0.0f), shut = xreGlobal(XreShutDown, 0.0f), startup = xreGlobal(XreStartup, 0.0f);

    if (std::fabs(flight) > 0.5f || shut > 0.5f || startup > 0.5f || (starting && *starting > 0.5) || vrAircraftPiloting())
      return 2;

    if (g_xreCall.stage != 0 || g_xreCall.asked || g_xreSendHome || g_xrePadStep != 0 || g_xreParkedOff)
      return 3;

    uintptr_t grounded = xreForm(XreGrounded);
    uintptr_t object = player();

    if (!object || !grounded || !VrGameMemory::readable(grounded, VrGame::RefLocation + sizeof(VrVector3)))
      return 4;

    if (readField<uint32_t>(grounded, VrGame::FormFlags) & XreFormDisabled)
      return 2;

    const VrVector3 feet = readField<VrVector3>(object, VrGame::RefLocation);
    const VrVector3 parked = readField<VrVector3>(grounded, VrGame::RefLocation);
    metres = std::hypot(parked.x - feet.x, parked.y - feet.y) / VrGameUnitsPerMetre;

    if (std::fabs(parked.z - feet.z) >= 10.0f * VrGameUnitsPerMetre)
      metres = std::max(metres, 30.0f);

    return 0;
  }


  void vrSetVertibirdCallHealKnob(bool on) {
    g_xreCallHealKnob = on;
    Logger::info(on ? "VR: Vertibird call: once landed its door knob is healed (Disable, MoveTo itself, Enable) so its door can be activated (d3d9.vrVertibirdCallHealKnob)"
                    : "VR: Vertibird call: its door knob only moved to itself once landed, as before 14/11 (d3d9.vrVertibirdCallHealKnob=False)");
  }


  bool vrVertibirdCallLanded() {
    return g_xreCallLanded;
  }


  void vrVertibirdCallReset() {
    g_xreCallLanded = false;
    if (g_xreCall.stage != 0)
      Logger::info(str::format("VR: Vertibird call: a load while it came down (step ", g_xreCall.stage, "): stopped, it stays as the save has it"));

    g_xreCall.asked = false;
    g_xreCall.stage = 0;
    g_xreCall.sound = 0.0f;
    g_xreCallMoving = false;

    if (g_xreCall.soundOn) {
      vrAudioLoop(5, XreCallBlades, false, -60.0f, 1.0f);
      g_xreCall.soundOn = false;
    }
  }


  namespace {
    // 06/12 (user: "after I died with the Apache and came back the screen went black"; logs-0412 060259 L14041 'DESTROYED', then
    // alive: out of the seat, moved 725 m, shooting, MARK #11 / #12 17 s later, NVCoop.log 'VR busy 1 -> 0' 02:59:19.767):
    // XRE's destruction (XRocketVertibirdHelperScript, RDestruct == 1) does IMOD XRocketCrashedNoseCam (0x..B416, 20 s, one
    // of its picture keys 0 -> 1 over the 20 s) and then Player.DamageAv Health 25000 twice, counting on his death; none of
    // XRE's scripts takes that modifier off (only its enter fade). Measured 1.5 s after RDestruct turns 1: dead = the game's
    // death goes on; alive with health = XRE's image space modifiers taken off (the PvP list, 17/11), with what kept him alive
    uint32_t g_xreEndLogs = 0;

    // 06/12 (user: "it works, but the load comes back late" after dying in the Apache; MEASURED in logs-0412 0603xx-0605xx: every death,
    // on foot or in an aircraft, reaches 'Game state: loading' 9.07-9.19 s after 'Death view: the player is dead' (11.2 once): the
    // game's own wait, nothing of ours holds it (our death view only draws). fnv-decomp blk_00920000 (the player's update): while
    // dying / dead a countdown (the float at 0x011A3B34, -1 = not started) is loaded from the GMST fPlayerDeathReloadTime (its
    // Setting at 0x011CD62C: 5 s in the running image, fnv-re\FalloutNV.mem; no plugin of his sets it) and at nought the last save is
    // loaded. After OUR aircraft's destruction with the player dead: what is left of it cut to 1 s (or, not started yet, the GMST set
    // to 1 s until the load), logged with what it read
    constexpr uintptr_t DeathReloadLeft = 0x011A3B34, DeathReloadSetting = 0x011CD62C;
    constexpr float DeathReloadQuick = 1.0f;
    float  g_deathReloadWas = -1.0f;    // the GMST's own value while ours is set (-1 = not set)
    double g_deathReloadSetAt = 0.0;

    bool deathReloadSettingOk() {
      if (!VrGameMemory::readable(DeathReloadSetting, 12))
        return false;

      const char* name = *reinterpret_cast<const char* const*>(DeathReloadSetting + 8);
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 23) && !std::strncmp(name, "fPlayerDeathReloadTime", 22);
    }

    void deathReloadQuicken() {
      if (!deathReloadSettingOk() || !VrGameMemory::readable(DeathReloadLeft, 4)) {
        Logger::info("VR: Aircraft: the game's death reload wait NOT changed (fPlayerDeathReloadTime / its countdown not where they were found)");
        return;
      }

      float& left = *reinterpret_cast<float*>(DeathReloadLeft);
      float& setting = *reinterpret_cast<float*>(DeathReloadSetting + 4);
      const float leftWas = left, settingWas = setting;

      if (left >= 0.0f && left <= 30.0f) {
        if (left > DeathReloadQuick)
          left = DeathReloadQuick;
      } else if (g_deathReloadWas < 0.0f && setting > DeathReloadQuick && setting <= 30.0f) {
        g_deathReloadWas = setting;
        g_deathReloadSetAt = steadyNow();
        setting = DeathReloadQuick;
      }

      Logger::info(str::format("VR: Aircraft: the game's death reload wait after our aircraft's destruction: its countdown ", leftWas, " s left -> ", left,
        " (fPlayerDeathReloadTime ", settingWas, " -> ", setting, "; -1 = the countdown not started yet)"));
    }

    // the GMST put back once the load has come (or 20 s on)
    void deathReloadRestoreTick() {
      if (g_deathReloadWas < 0.0f || steadyNow() - g_deathReloadSetAt < 20.0)
        return;

      if (deathReloadSettingOk())
        *reinterpret_cast<float*>(DeathReloadSetting + 4) = g_deathReloadWas;

      Logger::info(str::format("VR: Aircraft: fPlayerDeathReloadTime put back to ", g_deathReloadWas, " s"));
      g_deathReloadWas = -1.0f;
    }

    void xreDestructCheckJob() {
      static void* script = nullptr;
      static bool tried = false;

      if (!tried) {
        tried = true;
        script = vrNvseCompile(
          "ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nint iX\nref rA\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "set fV to -100000\nif rWho.GetDead == 0\nset fV to rWho.GetAV Health\nif fV > 0\nset iX to GetModIndex \"XRocket.esp\"\n"
          "set rA to BuildRef iX 123199\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 123201\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 46102\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 83083\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 83085\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 99951\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 95364\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 95365\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 99952\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 73168\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 47621\nRemoveImageSpaceModifier rA\nendif\nendif\nSetFunctionValue fV\nEnd\n");

        if (!script)
          Logger::warn("VR: Aircraft: the script that checks the player after XRE's destruction did NOT compile: its crash fade stays if he lives");
      }

      const uintptr_t p = player();

      if (!p)
        return;

      // what may have kept him alive: the game's god mode (tgm / demigod), the essential flag of his base (TESActorBase +0x30
      // TESActorBaseData, its flags +0x04, bit 1: the co-op makes the player essential to be downed), his life state
      using IsGodModeFn = bool (__cdecl*)();
      static const bool canGod = VrGameMemory::matches(VrGame::PlayerIsGodMode, VrGame::PlayerIsGodModePrologue, sizeof(VrGame::PlayerIsGodModePrologue));
      const int god = canGod ? int(reinterpret_cast<IsGodModeFn>(VrGame::PlayerIsGodMode)()) : -1;
      const uintptr_t base = VrGameMemory::readable(p + RefBaseForm, 4) ? readField<uintptr_t>(p, RefBaseForm) : 0;
      const int essential = base && VrGameMemory::readable(base + 0x34, 4) ? int((readField<uint32_t>(base, 0x34) >> 1) & 1u) : -1;
      const uint32_t life = VrGameMemory::readable(p + VrGame::ActorLifeState, 4) ? readField<uint32_t>(p, VrGame::ActorLifeState) : 99u;
      double health = 0.0;
      const bool asked = script && vrNvseNumberRefNumbers(script, reinterpret_cast<void*>(p), 0.0f, 0.0f, 0.0f, 0.0f, health);
      const std::string why = str::format("life state ", life, ", god mode ", god, ", essential flag ", essential);

      if (g_xreEndLogs >= 20 || !++g_xreEndLogs)
        return;

      if (!asked)
        Logger::info(str::format("VR: Aircraft: 1.5 s after XRE's destruction: the check could not run (", why, "); XRE's crash fade left as it is"));
      else if (health <= -99999.0)
      {
        Logger::info(str::format("VR: Aircraft: 1.5 s after XRE's destruction: the player is DEAD (", why, "): the game's death goes on, its fade with it"));
        deathReloadQuicken();   // 06/12
      }
      else if (health <= 0.0)
        Logger::info(str::format("VR: Aircraft: 1.5 s after XRE's destruction: the player is dying (health ", health, ", not dead yet; ", why,
          "): left to the game"));
      else
        Logger::info(str::format("VR: Aircraft: 1.5 s after XRE's destruction: the player is ALIVE (health ", health, "; ", why,
          ") though XRE's script did Player.DamageAv Health 25000 twice: XRE's image space modifiers (its crash nose camera 0x..B416 and the rest, ",
          "11) taken off: a clean picture"));
    }

    void xreDestructWatch(float dt) {
      static int state = 0;
      static float clock = 0.0f;
      deathReloadRestoreTick();   // 06/12
      const float d = xreGlobal(XreDestruct, -1.0f);

      if (d < 0.5f) {
        state = 0;
        return;
      }

      if (state == 0) {
        state = 1;
        clock = 0.0f;

        if (g_xreEndLogs < 20)
          Logger::info(str::format("VR: Aircraft: XRE's destruction seen (RDestruct ", d, ", piloting ", int(g_piloting),
            "): its script's crash fade and Player.DamageAv Health 25000 x2 come now; the player checked in 1.5 s"));
      }

      if (state != 1)
        return;

      clock += std::clamp(dt, 0.0f, 0.1f);

      if (clock < 1.5f)
        return;

      state = 2;
      vrNvseRunOnMainLoop([] { xreDestructCheckJob(); }, "the player after XRE's destruction");
    }

    // 06/12 (asked: any full-screen darkening left on foot for more than 2 s, logged): JIP's GetActiveIMODs once a second on foot;
    // a set of image space modifiers held 2 s is logged (their count, then their form ids), and when it changes
    void pictureWatchJob(bool onFoot) {
      static void* script = nullptr;
      static bool tried = false;
      static std::string held;
      static double since = 0.0;
      static bool said = false;
      static uint32_t logs = 0;

      if (!tried) {
        tried = true;
        script = vrNvseCompile(
          "ref rWho\narray_var aI\nref rA\nint iN\nint iK\nstring_var sT\nBegin Function { rWho }\n"
          "let aI := GetActiveIMODs\nlet iN := ar_Size aI\nif iN < 0\nlet iN := 0\nendif\nlet sT := sv_Construct \"%.0f\" iN\nlet iK := 0\n"
          "while iK < iN && iK < 8\nlet rA := aI[iK]\nlet sT := sT + \" \" + (GetRawFormIDString rA)\nlet iK += 1\nloop\n"
          "SetFunctionValue sT\nEnd\n");
        Logger::info(script ? "VR: Picture watch: on foot, image space modifiers held over 2 s are logged (JIP's GetActiveIMODs, once a second)"
                            : "VR: Picture watch: the script asking the active image space modifiers (JIP's GetActiveIMODs) did NOT compile: not watched");
      }

      const uintptr_t p = player();
      std::string now;

      if (!script || !p || !onFoot || !vrNvseString(script, reinterpret_cast<void*>(p), now) || now == "0")
        now.clear();

      const double t = steadyNow();

      if (now != held) {
        if (said && logs < 60 && ++logs)
          Logger::info(str::format("VR: Picture watch: the image space modifiers held ", t - since, " s ended (", held, ") -> ",
            now.empty() ? std::string(onFoot ? "none" : "not watched (in a seat)") : now));

        held = now;
        since = t;
        said = false;
        return;
      }

      if (!held.empty() && !said && t - since >= 2.0) {
        said = true;

        if (logs < 60 && ++logs)
          Logger::info(str::format("VR: Picture watch: on foot for ", t - since, " s with image space modifiers on (their count, then their form ids): ", held,
            held.find(" 0D") != std::string::npos || held.find(" 0d") != std::string::npos ? " - one of them XRE's?" : ""));
      }
    }

    void pictureWatch(float dt, bool onFoot) {
      static float wait = 0.0f;
      static std::atomic<bool> queued { false };
      wait -= dt;

      if (wait > 0.0f || queued.load())
        return;

      wait = 1.0f;
      queued = true;
      vrNvseRunOnMainLoop([onFoot] { pictureWatchJob(onFoot); queued = false; }, "the on-foot picture watch");
    }
  }


  bool VrAircraft::updateVertibird(const VrGameCameraPose& gameCamera, float dt) {
    uintptr_t object = player();

    if (!object)
      return false;

    // 17/11 (user: dying in the Vertibird in PvP, the screen BLACK; logs-1611 nave-morte-preta L3995-4027: going down, "crashing
    // 1", then down): XRE's crash puts its image space modifiers on the player (XRocketVertibirdGoingDownISM / ISM2, its
    // crashed nose camera, the enter fades) and its own script takes them off only as the crash ends with him in it; down
    // in PvP he is out and respawned, the dark fades stay. Down in PvP: all of XRE's ISMs taken off (every 0.5 s while down:
    // its crash script may put them on again), its crash flag cleared
    if (g_xreIndex >= 0 && vrNvcoopInPvp()) {
      static float clearWait = 0.0f;
      static bool  said = false;
      bool down = vrNvcoopOwnDowned() == 1;
      clearWait -= dt;
      if (down && clearWait <= 0.0f) {
        clearWait = 0.5f;
        static void* clear = vrNvseCompile(
          "ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iX\nref rA\nBegin Function { rWho, fA, fB, fC }\nset iX to GetModIndex \"XRocket.esp\"\n"
          "set rA to BuildRef iX 123199\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 123201\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 46102\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 83083\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 83085\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 99951\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 95364\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 95365\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 99952\nRemoveImageSpaceModifier rA\nset rA to BuildRef iX 73168\nRemoveImageSpaceModifier rA\n"
          "set rA to BuildRef iX 47621\nRemoveImageSpaceModifier rA\nEnd\n");
        if (clear)
          vrNvseRunOnMainLoop([object] { vrNvseRunRefNumbers(clear, reinterpret_cast<void*>(object), 0.0f, 0.0f, 0.0f); }, "PvP: XRE's fades off");
        xreSetGlobal(XreCrashing, 0.0f);
        // sent back once he is out of its seat (dead in it: the next checks), once a death
        static bool sentHome = false;
        if (!said)
          sentHome = false;
        if (!sentHome && !g_piloting) {
          sentHome = true;
          if (!g_xreSendHome)
            g_xreSendHome = true;
          Logger::info("VR: Aircraft: PvP: down: the Vertibird sent back to its platform");
        }
        if (!said) {
          said = true;
          // 17/11 (nasceu-fora: the rotor went on after the death: our call's loop, voice 5, started at L5530, never told to
          // stop, its winding down ticks only with the call): every aircraft loop of ours stopped now (0 rotor, 1 boosters,
          // 5 the call's)
          vrAudioLoop(0, XreCallBlades, false, -60.0f, 1.0f);
          vrAudioLoop(1, "Data\\Sound\\fx\\XRocket\\XREVertibird\\XRocketVertibirdBoosters.wav", false, -60.0f, 1.0f);
          vrAudioLoop(5, XreCallBlades, false, -60.0f, 1.0f);
          g_xreCall.soundOn = false;
          g_xreCall.sound = 0.0f;
          Logger::info("VR: Aircraft: PvP: down: the aircraft's loops stopped (rotor, boosters, the call's rotor)");
          // 17/11 (nave-preso: the Vertibird stayed where he died): sent back to its platform as a shot-down one is

          Logger::info(str::format("VR: Aircraft: PvP: down: XRE's image space modifiers (crash, nose camera, fades) taken off",
            clear ? "" : " - the script did NOT compile", "; its crash flag cleared (no dark screen into the respawn)"));
        }
      } else if (!down) {
        said = false;
      }
    }

    if (g_xreIndex == -1) {
      void* script = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to GetModIndex \"XRocket.esp\"\nSetFunctionValue iVal\nEnd\n");
      double index = 255.0;
      bool asked = script && vrNvseNumber(script, reinterpret_cast<void*>(object), index);
      g_xreIndex = asked && index >= 0.0 && index < 255.0 ? int32_t(index) : -2;
      Logger::info(g_xreIndex >= 0 ? str::format("VR: Aircraft: XRocket.esp is loaded (index 0x", std::hex, g_xreIndex, std::dec, "), the Vertibird can be flown")
                                   : std::string(asked ? "VR: Aircraft: no XRocket.esp" : "VR: Aircraft: the plugin's index could not be asked for"));
    }

    g_xreClock.start();
    xreDressGrounded(object, dt);
    // 11/11: called by the player's flare (FNVVR - Chamar Vertibird.esp): told, or coming down
    xreCallTick(object, dt);
    g_xreClock.lap(0, "parked look");

    if (g_xreIndex < 0)
      return false;

    // 06/12: XRE's destruction's end state (alive = its crash fade off) and the on-foot picture watch (see xreDestructWatch)
    xreDestructWatch(dt);
    pictureWatch(dt, !g_piloting && xreGlobal(XreFlight, 0.0f) <= 0.0f);

    xreQuestsBack(dt);
    xreLiftsWatch(object, dt);
    xreReturnToPad(object, dt);
    xreDoorOutCheck(object, dt);
    g_xreClock.lap(1, "platform");

    vrInstallXreMenuText();
    xreAnswerMessages(object);
    xreJumpTick(object);
    xreHurryEntry(object);
    xreHoldOnGround(dt);

    bool on      = xreGlobal(XreFlight, 0.0f) > 0.0f;
    bool leaving = xreLeavingSeat(on);
    bool cockpit = (on || leaving) && xreGlobal(XreInCockpit, 0.0f) > 0.5f;
    bool cabin   = on && !cockpit;
    bool was     = m_kind == Kind::Vertibird;

    // 09/11 (user: "it falls and explodes" on taking off; the log: going down as soon as he was in): shot down in the duel he jumped out, and its script's crash was left
    // on, its health gone; boarding it parked took the crash up again, and the forced end below blew it up. Boarded, it is not falling: what was left of that goes
    if (on && !g_xreBoarded) {
      float health = xreGlobal(XreHealth, 1.0f);
      float crash = xreGlobal(XreCrashing, 0.0f);
      float blast = xreGlobal(XreDestruct, 0.0f);

      if (crash > 0.0f || blast > 0.0f || health <= 0.0f) {
        Logger::info(str::format("VR: Aircraft: boarded with a crash left from before (crashing ", crash, ", explosion ", blast, ", health ", health, "): cleared"));
        xreSetGlobal(XreCrashing, 0.0f);
        xreSetGlobal(XreDestruct, 0.0f);

        if (health <= 0.0f)
          xreSetGlobal(XreHealth, XreFullHealth);
      }
    }

    // 10/11 (user: "without depending on the host"; the log: as a guest, its health 708 at boarding, the host's
    // game's, and gone in seconds taking off, its collision flag on): one who joined another's game flies his own with
    // its health full at boarding and the XRE's collision check off (its state is the host's game's); the mod's own
    // ground rays still bring it down
    if (on && !g_xreBoarded && vrNetIsGuest()) {
      Logger::info(str::format("VR: Aircraft: co-op, joined another's game: boarded ours, its health ", xreGlobal(XreHealth, -1.0f),
        " -> full, the XRE's collision check off while we fly it"));
      xreSetGlobal(XreHealth, XreFullHealth);
      xreSetGlobal(XreCrashing, 0.0f);
      xreSetGlobal(XreDestruct, 0.0f);
    }

    static bool guestFlew = false;

    // 11/11 (user: "dying bugs everything"; both logs: the host flew, the guest rode along or lay beside it, and the
    // host's Vertibird went down: 395 and 505 damage on the guest from the host, both down, game over): in the host's
    // game the other player's character is kept beside the aircraft at its height (riding) or stands by it, and the
    // XRE's collision check took it for a crash. With anyone else in the session, as for a guest: off while we fly
    if (on && vrNetHasPeers()) {
      if (!guestFlew)
        Logger::info(str::format("VR: Aircraft: co-op (", vrNetIsGuest() ? "guest" : "host",
          "): the XRE's collision check off while we fly ours (the other player's character beside it is not a crash)"));

      xreSetGlobal(XreSkipColCheck, 1.0f);
      xreSetGlobal(XreCollision, 0.0f);
      guestFlew = true;
    } else if (!on && guestFlew) {
      // 10/11 (the review: left so, and saved with the game): its collision check back once out
      guestFlew = false;
      xreSetGlobal(XreSkipColCheck, 0.0f);
      Logger::info("VR: Aircraft: co-op guest out of ours: the XRE's collision check back on");
    }

    g_xreBoarded = on;

    if (cabin != m_vertibirdCabin)
      Logger::info(cabin ? "VR: Aircraft: walking in the Vertibird's cabin" : "VR: Aircraft: out of the Vertibird's cabin");

    m_vertibirdCabin = cabin;

    if (cockpit != was)
      Logger::info(cockpit ? "VR: Aircraft: piloting the Vertibird, the eyes in its cockpit, turned with it" : "VR: Aircraft: out of the Vertibird's cockpit");

    // 16/11 (user: "the Vertibird's guns had 0 ammo" in PvP; logs-1611 especiais): the PvP character's save keeps XRE's
    // spent-ammunition global from an earlier flight; the special is a new aircraft: its guns full when boarded in PvP.
    // (Its missiles need XRE Missiles.esp, not in the PvP load order)
    if (cockpit && !was && vrNvcoopInPvp()) {
      float gone = xreGlobal(XreAmmoGone, 0.0f);
      xreSetGlobal(XreAmmoGone, 0.0f);
      Logger::info(str::format("VR: Aircraft: PvP: the Vertibird's guns full on boarding (spent was ", gone, ")"));

      // 17/11 (user: "the Vertibird in PvP STILL has no ammo"; logs-1611 nave-municao L3785: the global was 0 already): XRE's
      // guns fire the player's own rounds (XRocketVertiBirdScript: Player.GetItemCount / RemoveItem WeapAmmo), and NVCoop's
      // PvP kit cleaning takes every round out of the kit at the match's start. On boarding in PvP each XRocket.esp gun's
      // rounds are made up to its full load (GetWeaponSightUsage x XRE's ammo capacity, as its store does): 20mm Gatling
      // (0x10E55 / 0x12FFE), 70mm cannon (0x10252 / 0x12FFD), 80s laser (0x13000 / 0x1631F), death ray (0x16ECC / 0x16ECD)
      float mult = xreGlobal(XreMaxAmmoMult, 1.0f);
      {
        int32_t missiles = vrLoadedPluginIndex("XRE Missiles.esp");
        Logger::info(missiles >= 0 ? str::format("VR: Aircraft: PvP: XRE Missiles.esp loaded (index ", missiles, "): its tubes and rounds filled by the missiles' script")
                                   : std::string("VR: Aircraft: PvP: XRE Missiles.esp NOT in the load order: no missiles (both players must enable it)"));
      }
      // 17/11 (nave-municao2 L3411: "the script did not run": the number script's result was not a number): the game's own
      // container calls on the main loop instead (vrTopUpItems), XRE's starting loads (XRocketMainScript: 20mm 200, 70mm 100)
      // times its ammunition capacity; the counts after logged
      if (g_xreIndex >= 0) {
        const float k = mult >= 1.0f ? mult : 1.0f;
        const uint32_t x = uint32_t(g_xreIndex) << 24;
        vrTopUpItems({ { x | 0x012FFEu, int32_t(200 * k) }, { x | 0x012FFDu, int32_t(100 * k) },
                       { x | 0x01631Fu, int32_t(200 * k) }, { x | 0x016ECDu, int32_t(50 * k) } },
                     "Aircraft: PvP: the Vertibird's guns' rounds on boarding (20mm, 70mm, laser, death ray)");
      } else {
        Logger::warn("VR: Aircraft: PvP: XRocket.esp's index not known: the Vertibird's guns' rounds not given");
      }
    }

    if (on) {
      if (xreGlobal(XreManual, 0.0f) > 0.0f)
        m_vertibirdBlades = true;

      if (xreGlobal(XreShutDown, 0.0f) > 0.0f)
        m_vertibirdBlades = false;

      // 09/11 (user: "when it blows up with me in it, or I jump, its hum goes on with me out of it"): its script keeps its flight on a while
      // after a jump or with its wreck; the player is no longer in it then
      if (g_xreJumping || g_xreEject || xreGlobal(XreDestruct, 0.0f) > 0.0f)
        m_vertibirdBlades = false;

      g_xreRotorsOn = m_vertibirdBlades;
    } else {
      m_vertibirdBlades = false;
      g_xreRotorsOn = m_vertibirdBlades;
    }

    if (leaving && cockpit)
      g_xreLeaving = true;

    if (!cockpit) {
      if (g_xreInterior)
        xreCollisionOff(false);

      g_xreInterior = false;
      g_xreLying = false;
      g_xreSeatLeft = false;
      g_xreWalk = { };
      g_xreWalkYaw = 0.0f;
      g_xreMissilesDone = false;
      g_xreItemQueued = -1;
    } else {
      xreGiveMissiles(object);
      xreRunQueuedItem(object);
    }

    // Hovering while he walks: no power pushing it. On the ground its script holds it
    if (cockpit && g_xreInterior && xreGlobal(XreLanding, 0.0f) == 0.0f)
      xreSetGlobal(XreAccel, 0.001f);

    if (!cockpit && g_xreLeaving) {
      // It goes dark now and takes its parts away: they are left as they are, hidden, ours until it is dark
      g_xreLeaving = false;
      g_xreShellsToHide = true;
      g_xrePlaced = false;
      g_xreTurned = false;
      g_xreHudCulled.clear();
      Logger::info("VR: Aircraft: out of the Vertibird: its fade starts, its old cabin stays hidden");
    }

    if (g_xreShellsToHide) {
      double* boot = xreVariable(XreHelperQuest, "BootStage");
      float down = xreGlobal(XreShutDown, 0.0f);

      if (cockpit || down < 0.5f || down > 4.5f || !boot || *boot >= 9.5 || *boot < 0.5) {
        g_xreShellsToHide = false;

        if (!cockpit) {
          for (const XreShell& shell : g_xreShells) {
            if (shell.node)
              xreSetFlag(reinterpret_cast<uintptr_t>(shell.node), true);
          }
        }
      }
    }

    if (!cockpit) {
      if (g_xreRidersJump)
        xreRidersOut();
      else
        xreRidersLet();

      g_xreRidersJump = false;
      xreLetParts();
      m_vertibirdHasLast = false;

      if (m_free) {
        xreSetGlobal(XreTiltMax, g_xreSavedTiltMax);
        xreSetGlobal(XreMaxAng, g_xreSavedMaxAng);
        xreSetGlobal(XreMinAng, g_xreSavedMinAng);
      }

      m_free = false;
      m_freeBlending = false;
      m_assistLevel = false;
      m_assistDown = false;

      if (was) {
        m_kind     = Kind::None;
        m_piloting = false;
        m_cockpit  = false;
        m_hasPose  = false;
        g_piloting = false;
        // 05/12 C (the 18:40:35 crash): its cockpit and parts forgotten on leaving (found again on boarding); XRE deletes them after a crash
        g_xreParts.clear();
        g_xreCockpit = 0;
        g_xrePlaced = false;
        Logger::info("VR: Aircraft: out of the Vertibird: its cockpit and parts forgotten (found again on boarding)");
      }

      return false;
    }

    m_kind     = Kind::Vertibird;
    m_piloting = true;
    m_cockpit  = true;
    g_piloting = true;
    g_kindNow = uint32_t(m_kind);   // 06/12 round 12 (perf-0512): the Vertibird
    m_hasChase = false;

    // Its place: the cockpit's middle over his feet, which the script set; its turn: his look, the aircraft's (heading and tilt)
    // (the global is 0 in the plugin, until its setup quest has run)
    float bias = xreGlobal(XreEyeBias, 119.0f);
    m_pose = gameCamera;
    bias = bias > 1.0f ? bias : 119.0f;
    VrVector3 dropUp = { 0.0f, 0.0f, 1.0f };

    if (xreModelDrop() != 0.0f) {
      if (uintptr_t node = reference3D(g_xreCockpit)) {
        float r[9];
        std::memcpy(r, reinterpret_cast<const void*>(node + VrGame::ObjectWorldRotation), sizeof(r));
        VrVector3 up = { -r[1], -r[4], -r[7] };
        float length = vrLength(up);

        if (length > 0.5f && length < 1.5f)
          dropUp = up * (1.0f / length);
      }
    }

    m_pose.position = readField<VrVector3>(object, VrGame::RefLocation) + VrVector3 { 0.0f, 0.0f, bias } - dropUp * xreModelDrop();
    m_hasPose = true;

    // How fast, for its panel: smoothed, the script moves it in steps
    if (m_vertibirdHasLast && dt > 1e-3f && dt < 0.2f) {
      VrVector3 moved = (m_pose.position - m_vertibirdLast) * (1.0f / (dt * VrGameUnitsPerMetre));
      float k = std::min(1.0f, dt * 3.0f);
      m_vertibirdSpeed += (std::sqrt(moved.x * moved.x + moved.y * moved.y) - m_vertibirdSpeed) * k;
      m_vertibirdClimb += (moved.z - m_vertibirdClimb) * k;
    }

    m_vertibirdLast = m_pose.position;
    m_vertibirdHasLast = true;

    // 09/11 (user, shot down: "stuck on the ground, floating"; the log: over a minute on the ground, its view turned over, no explosion): its crash ends only when its
    // script has counted its bounces, seen by a thrown object that did not see the ground here. Down and no longer falling, it ends as its script ends it: its explosion
    {
      bool crashing = vertibirdCrashing();

      // 12/11 (the host's log: down with the other player riding in it): its height over the floor and how fast it climbs,
      // 10 times a second for the last 3 s, said when it starts going down (with a rider or anyone else in the session)
      struct CrashSample { float age; float floor; float climb; float speed; };
      static CrashSample s_samples[30] = { };
      static uint32_t    s_sampleNext = 0, s_sampleCount = 0;
      static float       s_sampleWait = 0.0f, s_sampleClock = 0.0f;
      s_sampleClock += dt;
      s_sampleWait  -= dt;

      if (s_sampleWait <= 0.0f) {
        s_sampleWait = 0.1f;
        s_samples[s_sampleNext] = { s_sampleClock, vertibirdFloor() / VrGameUnitsPerMetre, m_vertibirdClimb, m_vertibirdSpeed };
        s_sampleNext  = (s_sampleNext + 1) % 30;
        s_sampleCount = std::min(s_sampleCount + 1, 30u);
      }

      if (crashing && !g_xreCrashWas && vrNetHasPeers()) {
        std::string line;

        for (uint32_t k = 0; k < s_sampleCount; k++) {
          const CrashSample& c = s_samples[(s_sampleNext + 30 - s_sampleCount + k) % 30];

          if (s_sampleClock - c.age > 3.05f)
            continue;

          line += str::format(" | -", int((s_sampleClock - c.age) * 10.0f + 0.5f) / 10.0f, " s: ", int(c.floor * 10.0f) / 10.0f, " m up, climbing ",
                              int(c.climb * 10.0f) / 10.0f, " m/s, ", int(c.speed * 10.0f) / 10.0f, " m/s along");
        }

        Logger::info(str::format("VR: Aircraft: going down, ", vrNetPeerRidesOurs() ? "the other player riding in it" : "nobody riding in it",
          "; its last 3 s (over the floor, climbing):", line));
      }

      if (crashing != g_xreCrashWas) {
        g_xreCrashWas = crashing;
        g_xreCrashClock = 0.0f;
        g_xreCrashStill = 0.0f;
        g_xreCrashLow = 0.0f;
        Logger::info(str::format(crashing ? "VR: Aircraft: the Vertibird is going down, " : "VR: Aircraft: no longer going down, ", vertibirdFloor() / VrGameUnitsPerMetre, " m over the floor"));
      }

      if (crashing) {
        g_xreCrashClock += dt;
        g_xreCrashStill = std::abs(m_vertibirdClimb) < 2.0f ? g_xreCrashStill + dt : 0.0f;
        // (on foot in it no bounce is counted at all: the floor's distance says it)
        // 10/11: its floor can read 0 high up (the log: 233 m over the ground): near the floor only if our ray finds the ground under it too
        bool low = vertibirdFloor() < 2.0f * VrGameUnitsPerMetre;

        if (low) {
          float share = 1.0f;
          VrVector3 eyes = m_pose.position;
          low = vrNetRay(eyes, eyes - VrVector3 { 0.0f, 0.0f, 8.0f * VrGameUnitsPerMetre }, share) != 0;
        }

        g_xreCrashLow = low ? g_xreCrashLow + dt : 0.0f;

        if (g_xreCrashClock > 3.0f && (g_xreCrashStill > 3.0f || g_xreCrashLow > 1.5f)) {
          Logger::info(str::format("VR: Aircraft: down and not exploded (still for ", g_xreCrashStill, " s, near the floor for ", g_xreCrashLow, " s; its script's bounces not counted): it explodes"));
          xreSetGlobal(XreCrashing, 0.0f);
          xreSetGlobal(XreDestruct, 1.0f);
        }
      }
    }

    XreMatrix delta;
    g_xreFrameDt = dt;
    bool turned = updateFreeFlight(dt, delta.m);

    // 10/11 (user: "up high it took damage by itself, as if it hit something"): no bounce from nothing in free flight (see the patch's note)
    {
      static float    s_rayWait = 0.0f;
      static bool     s_clear = false;
      static uint32_t s_clearLogs = 0;
      static float    s_health = -1.0f;
      static uint32_t s_healthLogs = 0;
      const float u = VrGameUnitsPerMetre;
      bool flying = xreGlobal(XreFlight, 0.0f) > 0.5f && !g_xreInterior;
      VrVector3 v = { };
      float speed = 0.0f;

      if (flying && xreFindVariables()) {
        v = { float(*g_xreVars.velX), float(*g_xreVars.velY), float(*g_xreVars.velZ) };
        speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
      }

      // 05/12 B2: the sink of the last 0.6 s and the tilt, for the touchdowns' rule below
      {
        static float s_sinkClock = 0.0f;
        const float sinkNow = flying ? -v.z / u : 0.0f;
        s_sinkClock += dt;

        if (sinkNow > g_heliSinkRecent || s_sinkClock > 0.6f) {
          g_heliSinkRecent = std::max(sinkNow, 0.0f);
          s_sinkClock = 0.0f;
        }

        g_heliTiltRecent = std::acos(std::clamp(m_pose.up.z, -1.0f, 1.0f)) * 57.29578f;
      }

      // 21/11 (user: "I used to fly the helicopter between those statues, now I can't"): the mod's collision check is the Vertibird's (its
      // own size, far wider than the Gazelle / Alouette / Trotter): for them it is skipped unless something is within THEIR reach (ahead:
      // 6 m + 0.3 s of their speed along their way; under: 2 m under their skids), even slow
      const bool smallHeli = vrOptionsVertibirdModel() >= 8;
      bool guard = flying && m_free && xreGlobal(XreLanding, 0.0f) == 0.0f && !vertibirdCrashing() && speed > (smallHeli ? 50.0f : 400.0f);

      if (guard) {
        s_rayWait -= dt;

        if (s_rayWait <= 0.0f) {
          s_rayWait = 0.1f;
          VrVector3 eyes = m_pose.position;
          VrVector3 way = v * (1.0f / speed);
          float reach = smallHeli ? 6.0f * u + speed * 0.3f : std::max(30.0f * u, speed * 0.8f), share = 1.0f;
          const float underFrom = smallHeli ? 0.5f * u : 3.0f * u;
          const float underTo = smallHeli ? (215.0f - xreModelDrop()) + 2.0f * u : 30.0f * u;   // its skids' depth under the eyes + 2 m
          int under = vrNetRay(eyes - VrVector3 { 0.0f, 0.0f, underFrom }, eyes - VrVector3 { 0.0f, 0.0f, underTo }, share);
          float underAt = share;
          int ahead = under == 0 ? vrNetRay(eyes + way * ((smallHeli ? 1.0f : 8.0f) * u), eyes + way * reach, share) : under;
          bool clear = under == 0 && ahead == 0;

          if (clear != s_clear && s_clearLogs < 30) {
            s_clearLogs++;
            Logger::info(clear ? str::format("VR: Aircraft: free flight at ", speed / u, " m/s, nothing within 30 m under it nor ", reach / u, " m ahead: its collision check skipped (its floor reads ",
                                             vertibirdFloor() / u, " m)")
                               : str::format("VR: Aircraft: something near (under it ", under, (under == 1 ? str::format(" at ", 3.0f + underAt * 27.0f, " m") : std::string()),
                                             ", ahead ", ahead, "): its collision check as the mod has it"));
          }

          s_clear = clear;
        }
      } else {
        s_clear = false;
      }

      if (s_clear)
        xreSetGlobal(XreSkipColCheck, 1.0f);

      // 05/12 C: the personal 12/13's own hull (XRE's damage and collision off while it flies)
      hullTick(flying, vrOptionsVertibirdModel(), heliForceModel(vrOptionsVertibirdModel()));

      // Each loss of its health, and what it was doing then
      float health = flying ? xreGlobal(XreHealth, -1.0f) : -1.0f;

      if (flying && s_health >= 0.0f && health >= 0.0f && health < s_health - 0.5f && s_healthLogs < 60) {
        s_healthLogs++;
        Logger::info(str::format("VR: Aircraft: its health ", s_health, " -> ", health, " (", s_health - health, " lost) at ", speed / u, " m/s, its floor ", vertibirdFloor() / u,
          " m, free flight ", m_free ? 1 : 0, ", collision check skipped ", s_clear ? 1 : 0, ", its collision ", xreGlobal(XreCollision, -1.0f), ", crashing ", vertibirdCrashing() ? 1 : 0));
      }

      // 05/12 B2 (d3d9.vrHeliSoftLandings; log 051757: 2500 -> 102 in touchdowns at 3-6.5 m/s, XRE's collision on): in the personal 12/13 a
      // loss of health near the floor (1.5 m) is a touchdown: down at up to 4 m/s and level (25 degrees) nothing is lost; faster, the loss
      // grows to the whole of it at 12 m/s; tilted over 25 degrees all of it
      const uint32_t heliModel = vrOptionsVertibirdModel();

      if (g_heliSoftLandings && flying && (heliModel == 12 || heliModel == 13) && s_health >= 0.0f && health >= 0.0f && health < s_health - 0.5f
       && vertibirdFloor() / u < 1.5f) {
        const float share = g_heliTiltRecent > 25.0f ? 1.0f : std::clamp((g_heliSinkRecent - 4.0f) / 8.0f, 0.0f, 1.0f);
        const float keep = s_health - (s_health - health) * share;

        if (keep > health + 0.5f) {
          xreSetGlobal(XreHealth, keep);
          static uint32_t softLogs = 0;

          if (softLogs < 40 && ++softLogs)
            Logger::info(str::format("VR: Heli flight: touchdown at ", g_heliSinkRecent, " m/s down, ", g_heliTiltRecent, " degrees tilted: health ", s_health,
              " -> ", keep, " (XRE took it to ", health, "; ", int(share * 100.0f), " % of the loss kept; d3d9.vrHeliSoftLandings)"));

          health = keep;
        }
      }

      s_health = health;
    }

    // Hovering while he walks: it stays where it is, no drift into anything
    if (g_xreInterior && xreGlobal(XreLanding, 0.0f) == 0.0f && !vertibirdCrashing() && xreFindVariables()) {
      *g_xreVars.velX = 0.0;
      *g_xreVars.velY = 0.0;
      *g_xreVars.velZ = 0.0;
    }

    if (g_xreInterior)
      xreSetGlobal(XreCollision, 0.0f);

    // On foot in it his view turns with the stick; the aircraft stays as it is
    if (g_xreInterior && g_xreWalkYaw != 0.0f) {
      float c = std::cos(g_xreWalkYaw), s = std::sin(g_xreWalkYaw);
      VrVector3 forward = m_pose.forward * c + m_pose.right * s;
      VrVector3 right   = m_pose.right * c - m_pose.forward * s;
      m_pose.forward = forward;
      m_pose.right   = right;
    }

    // 20/11 (user: "what tiny helicopter is this"; the options: VertibirdCabin=50): the Gazelle always at its own size
    xrePlaceParts(m_pose.position, vrOptionsVertibirdModel() >= 8 ? 1.0f : std::clamp(float(vrOptionsVertibirdCabin()) / 100.0f, 0.25f, 1.0f), turned ? &delta : nullptr);
    return true;
  }


  namespace {

    // 20/11: d3d9.vrAircraftStearman: our Stearman (or Maule: the VR menu's choice) hung on the P-51's roll node, its origin on the eyes
    // (P51Eyes), at its own size
    bool      g_stearman        = true;
    const char* g_stearmanPath  = nullptr;   // the model read (vrOptionsPlaneModel)
    void*     g_stearmanNode    = nullptr;
    bool      g_stearmanDressed = false;   // 21/11: placed on the P-51 this frame (sent to the other players)
    bool      g_stearmanFailed  = false;
    uintptr_t g_stearmanHidRoot = 0;
    float     g_stearmanHideWait = 0.0f;
    float     g_stearmanProp    = 0.0f;
    float     g_stickX = 0.0f, g_stickY = 0.0f;
    bool      g_stearmanLogged  = false;
    float     g_stearmanLiftWas = -100.0f;
    uintptr_t g_stearmanStickNode = 0, g_stearmanPropNode = 0;   // found once per model read

    // The P-51's geometry hidden or shown again, ours left alone; its nodes (and its collision) never touched
    void stearmanShowP51(uintptr_t object, bool show, uint32_t depth = 0) {
      if (!object || object == reinterpret_cast<uintptr_t>(g_stearmanNode))
        return;

      // 20/11: its effects stay (vapour trails, smoke, flares, the guns' flash and fire)
      if (const char* label = readField<const char*>(object, VrGame::ObjectName); label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1)) {
        for (const char* keep : { "Vapor", "Smoke", "Flare", "Flash", "Fire", "Trail", "Contrail" }) {
          if (std::strstr(label, keep))
            return;
        }
      }

      uintptr_t node = vrGameAsNode(object);

      if (!node) {
        xreSetFlag(object, !show);
        return;
      }

      uintptr_t children = readField<uintptr_t>(node, VrGame::NodeChildren);
      uint32_t  count = readField<uint16_t>(node, VrGame::NodeChildCount);

      if (depth >= 10 || !children || !count || !VrGameMemory::readable(children, count * sizeof(uintptr_t)))
        return;

      for (uint32_t i = 0; i < count; i++)
        stearmanShowP51(reinterpret_cast<const uintptr_t*>(children)[i], show, depth + 1);
    }

    void planeWeapons(uintptr_t root, uintptr_t model, uintptr_t roll, bool piloting, float dt);
  }

  void planeInstruments(uintptr_t roll, bool piloting, float dt);
  void planeNeedles(uintptr_t model, uintptr_t roll, bool piloting);

  namespace {

    void stearmanDress(uintptr_t root, uintptr_t roll, bool piloting, float dt) {
      const char* StearmanPath = vrOptionsPlaneModel();
      g_stearmanDressed = false;

      // Another model chosen: the one worn taken off, the new one read (a failed one tried again)
      if (StearmanPath != g_stearmanPath) {
        if (g_stearmanNode) {
          xreTakeOff(g_stearmanNode);
          vrNodeAssign(&g_stearmanNode, nullptr);
        }

        g_stearmanStickNode = g_stearmanPropNode = 0;   // (the weapons' markers found again by the new model's node)

        Logger::info(str::format("VR: Aircraft: the P-51 drawn as ", StearmanPath ? StearmanPath : "itself (P-51 original)"));
        g_stearmanPath   = StearmanPath;
        g_stearmanFailed = false;
        g_stearmanLogged = false;
      }

      if (!g_stearman || !root || !roll || !StearmanPath) {
        vrBodySetPlaneLift(0.0f);
        // Shown again only while the root it hid is still the one here (the option turned off)
        if (g_stearmanHidRoot && g_stearmanHidRoot == root)
          stearmanShowP51(root, true);

        g_stearmanHidRoot = 0;

        if (g_stearmanNode)
          xreTakeOff(g_stearmanNode);

        return;
      }

      if (!g_stearmanNode && !g_stearmanFailed) {
        void* copy = xreCloneModel(StearmanPath);

        if (!copy) {
          Logger::warn(str::format("VR: Aircraft: ", StearmanPath, " was not read: the P-51 drawn as itself"));
          g_stearmanFailed = true;
          return;
        }

        vrNodeAssign(&g_stearmanNode, copy);
        vrVisitGameObjects(reinterpret_cast<uintptr_t>(g_stearmanNode), ModelDepth, [] (uintptr_t node, uint32_t) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectCollision), &none, sizeof(none));
        });
        g_stearmanStickNode = vrFindGameObject(reinterpret_cast<uintptr_t>(g_stearmanNode), "StearmanStick", ModelDepth);
        g_stearmanPropNode  = vrFindGameObject(reinterpret_cast<uintptr_t>(g_stearmanNode), "StearmanProp", ModelDepth);
        Logger::info(str::format("VR: Aircraft: ", StearmanPath, " read and copied (stick ",
          vrFindGameObject(reinterpret_cast<uintptr_t>(g_stearmanNode), "StearmanStick", ModelDepth) ? "found" : "MISSING", ", propeller ",
          vrFindGameObject(reinterpret_cast<uintptr_t>(g_stearmanNode), "StearmanProp", ModelDepth) ? "found" : "MISSING", ")"));
      }

      if (!g_stearmanNode)
        return;

      auto node = reinterpret_cast<uintptr_t>(g_stearmanNode);

      if (readField<uintptr_t>(node, VrGame::ObjectParent) != roll) {
        xreTakeOff(g_stearmanNode);

        if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
        }

        vrCrashTrace("attach node", "vr_aircraft.cpp stearman");
        xreMethod<AttachFn>(reinterpret_cast<void*>(roll), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(roll), g_stearmanNode, 1);
        holdParent(g_stearmanNode, roll);

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != roll)
          return;

        g_stearmanLogged = false;
      }

      float scale = readField<float>(roll, VrGame::ObjectWorldScale);
      scale = scale > 1e-3f ? scale : 1.0f;

      // The roll node's axes are the model's: +X right, +Y forward, +Z up, as ours
      constexpr float Same[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), Same, sizeof(Same));
      xreSetFlag(node, false);

      // Its propeller turns about its own Y while piloted
      g_stearmanProp = piloting ? std::remainder(g_stearmanProp + 45.0f * dt, 6.2831853f) : 0.0f;

      if (uintptr_t prop = g_stearmanPropNode) {
        float c = std::cos(g_stearmanProp), s = std::sin(g_stearmanProp);
        const float turn[9] = { c, 0.0f, s, 0.0f, 1.0f, 0.0f, -s, 0.0f, c };
        std::memcpy(reinterpret_cast<void*>(prop + VrGame::ObjectLocalRotation), turn, sizeof(turn));
      }

      // Its stick: forward (nose down) tips its top forward (about -X), right tips it right (about +Y); 20 degrees at the end
      if (uintptr_t stick = g_stearmanStickNode) {
        const float travel = vrOptionsPlaneIndex() == 3 ? 0.10f : 0.35f;   // 21/11: the biplane's yoke would reach its panel
        float a = piloting ? -g_stickY * travel : 0.0f;
        float b = piloting ?  g_stickX * travel : 0.0f;
        float ca = std::cos(a), sa = std::sin(a), cb = std::cos(b), sb = std::sin(b);
        // Ry(b) * Rx(a)
        const float tip[9] = { cb,   sb * sa, sb * ca,
                               0.0f, ca,      -sa,
                               -sb,  cb * sa, cb * ca };
        std::memcpy(reinterpret_cast<void*>(stick + VrGame::ObjectLocalRotation), tip, sizeof(tip));
      }

      // 20/11: the model raised over the eyes by the VR menu's lift (game units through the roll node's scale); the body's seat with it
      float lift = vrOptionsPlaneLift();
      float size = std::clamp(vrOptionsPlaneSize(), 0.5f, 2.0f);
      float raise = lift + vrOptionsPlaneSeatDepth() * (size - 1.0f);
      vrBodySetPlaneLift(lift);
      VrVector3 eyes = vrAircraftModelEyes();
      // 04/12 (user: "the WHEELS coming out of the plane to land"; d3d9.vrPlaneGearAnim): its gear nodes folded as the mod's gear
      // position, before the model's update below (vr_plane_physics.cpp)
      vrPlaneGearPose(node, piloting);
      // 20/11: the gauge needles turned before the model's update below
      planeNeedles(node, roll, piloting);

      // 20/11: and moved back by its eye-forward (the Stearman's seat under the hips, not ahead of the eyes)
      xrePlace(node, eyes + VrVector3 { 0.0f, -vrOptionsPlaneEyeForward() * VrGameUnitsPerMetre / scale, raise * VrGameUnitsPerMetre / scale }, size / scale);
      g_stearmanDressed = piloting;   // 21/11: flown: sent to the other players

      planeWeapons(root, node, roll, piloting, dt);
      planeInstruments(roll, piloting, dt);

      if (!g_stearmanLogged || raise != g_stearmanLiftWas) {
        g_stearmanLogged  = true;
        g_stearmanLiftWas = raise;
        Logger::info(str::format("VR: Aircraft: the P-51 wears ", g_stearmanPath, ": on its roll node, at the eyes ", eyes.x, " ", eyes.y, " ", eyes.z, " (its wheels on the P-51's ground)",
                                 ", raised ", raise, " m, size ", size, " (VR menu: lift ", lift, " m, grown round its seat), the roll node's scale ", scale));
      }

      // The P-51's own geometry hidden (again now and then, if the game shows it again)
      g_stearmanHideWait -= dt;

      if (g_stearmanHidRoot != root || g_stearmanHideWait <= 0.0f) {
        if (g_stearmanHidRoot != root)
          Logger::info("VR: Aircraft: the P-51's own geometry hidden (its collision kept)");

        stearmanShowP51(root, false);
        g_stearmanHidRoot  = root;
        g_stearmanHideWait = 0.5f;
      }
    }

  }


  // 21/11 (co-op, user: "the airplanes too"): our airplane as drawn (our model on the P-51's roll node), for the other players
  bool vrAircraftPlaneFrame(VrVector3& at, VrVector3& right, VrVector3& forward, VrVector3& up, float& scale, uint32_t& model) {
    if (!g_stearmanNode || !g_stearmanDressed)
      return false;

    auto node = reinterpret_cast<uintptr_t>(g_stearmanNode);

    if (!readField<uintptr_t>(node, VrGame::ObjectParent))
      return false;

    float r[9];
    std::memcpy(r, reinterpret_cast<const void*>(node + VrGame::ObjectWorldRotation), sizeof(r));
    at      = readField<VrVector3>(node, VrGame::ObjectWorldTranslation);
    right   = { r[0], r[3], r[6] };
    forward = { r[1], r[4], r[7] };
    up      = { r[2], r[5], r[8] };
    scale   = readField<float>(node, VrGame::ObjectWorldScale);
    model   = vrOptionsPlaneIndex();
    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z) && std::isfinite(scale) && scale > 0.05f && scale < 20.0f
        && vrLength(forward) > 0.5f && vrLength(up) > 0.5f;
  }


  namespace {

    // 20/11 (user: "remove these menus in first person"): HUDMainMenu\P51HUD\Left and \Right (its HUD.gek sets only P51HUD\visible);
    // fB 1: player.SetActorAlpha 0 again (the body's seat put it at 1 in the cockpit; in the chase view the player stands at the camera)
    constexpr const char* P51CockpitScript =
      "ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
      "SetUIFloat \"HUDMainMenu\\P51HUD\\Left\\visible\" fA\nSetUIFloat \"HUDMainMenu\\P51HUD\\Right\\visible\" fA\n"
      "SetUIFloat \"HUDMainMenu\\P51HUD\\Flight\\visible\" fA\n"   // 20/11: its sights (user: "remove the old mod's sights")
      // 20/11 (the log: the Pip-Boy asked by X and by the wrist, the game staying in game): its Resume.gek's DisablePlayerControlsAltEx
      // 30591 holds the Pip-Boy (its bit 4); in the cockpit that one control given back (EnablePlayerControlsAltEx 4)
      "if fA == 0\nEnablePlayerControlsAltEx 4\nendif\n"
      "if fB == 1\nrWho.SetActorAlpha 0\nendif\nEnd\n";
    void*  g_p51CockpitScript = nullptr;
    bool   g_p51CockpitTried  = false;
    int    g_p51CockpitWas    = -1;   // -1 not piloting, 0 chase, 1 cockpit
    float  g_p51CockpitWait   = 0.0f;

    void*    g_p51Bounce = nullptr;
    bool     g_p51BounceTried = false;
    uint32_t g_p51Bounces = 0;

    void p51Bounce(uintptr_t player, bool piloting) {
      if (!piloting || !player)
        return;

      if (!g_p51BounceTried) {
        g_p51BounceTried = true;
        g_p51Bounce = vrNvseCompile(
          "ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\narray_var aS\nfloat fImp\nfloat fHull\nfloat fWas\nfloat fUp\nfloat fRet\n"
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
          "let aS[19] := 0\n"
          "let aS[15] := rWho.AuxVarGetFlt \"*_FNVVRBounceThr\"\n"
          // 21/11 later (user: "it must touch the ground and use its wheels, without losing speed or stopping by itself"): the
          // wheels' touch (impact 1: sinking fast, banked, nose down or the gear up) is a landing: on its wheels (the gear down),
          // its whole speed over the ground kept, no kick, the hull it lost all given back; only the hull's rays (10-16) bounce
          "if fImp == 1\n"
          "let aS[0] := rWho.AuxVarGetFlt \"*_FNVVRBounceVX\"\nlet aS[1] := rWho.AuxVarGetFlt \"*_FNVVRBounceVY\"\n"
          "let aS[2] := 0\nlet aS[18] := 1\nlet aS[16] := 1\nlet aS[17] := 1\n"
          "rWho.AuxVarSetFromArr \"_P51State\" aS\n"
          "let fWas := rWho.AuxVarGetFlt \"*_FNVVRBounceHull\"\n"
          "if fWas > fHull\nCall (CompileScript \"P51Flight/Health.gek\") 4 (fWas - fHull)\nendif\n"
          "SetFunctionValue 2\nreturn\nendif\n"
          "let aS[0] := 0.7 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVX\")\n"
          "let aS[1] := 0.7 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVY\")\n"
          "let fUp := 0 - 0.4 * (rWho.AuxVarGetFlt \"*_FNVVRBounceVZ\")\n"
          "if fUp < 6\nlet fUp := 6\nendif\n"
          "let aS[2] := fUp\n"
          "let aS[18] := 0\n"
          "rWho.AuxVarSetFromArr \"_P51State\" aS\n"
          "let fWas := rWho.AuxVarGetFlt \"*_FNVVRBounceHull\"\n"
          "if fWas > fHull\nCall (CompileScript \"P51Flight/Health.gek\") 4 (0.8 * (fWas - fHull))\nendif\n"
          "let fRet := 1 + fImp\n"
          "SetFunctionValue fRet\nEnd\n");
        Logger::info(g_p51Bounce ? "VR: Aircraft: the airplane's bounce on touching the ground ready (no crash under 200 knots, the engine kept, a kick up)"
                                 : "VR: Aircraft: the airplane's bounce script did NOT compile: the mod's own impacts");
      }

      double result = 0.0;

      if (g_p51Bounce && vrNvseNumberRefNumbers(g_p51Bounce, reinterpret_cast<void*>(player), 0.0f, 0.0f, 0.0f, 0.0f, result) && result > 0.5 && g_p51Bounces < 40) {
        g_p51Bounces++;
        Logger::info(result < 2.5 ? std::string("VR: Aircraft: the airplane's wheels touched the ground: a landing, rolling on its wheels at its speed (the gear down, the engine kept, no hull lost)")
                                  : str::format("VR: Aircraft: the airplane's hull hit something (the mod's impact ", int(result - 1.0), ": hull rays 10-16): bounced up, the engine "
                                                "kept, 80 % of the hull lost given back"));
      }
    }

    void p51CockpitExtras(uintptr_t player, bool piloting, bool cockpit, float dt) {
      int now = piloting ? (cockpit ? 1 : 0) : -1;
      g_p51CockpitWait -= dt;

      if (now == g_p51CockpitWas && (now < 0 || g_p51CockpitWait > 0.0f))
        return;

      if (!g_p51CockpitTried) {
        g_p51CockpitTried  = true;
        g_p51CockpitScript = vrNvseCompile(P51CockpitScript);

        if (!g_p51CockpitScript)
          Logger::warn("VR: Aircraft: the script hiding the P-51's HUD panels did not compile");
      }

      // 22/11 (d3d9.vrPlaneChaseBody): the body seated in the chase view too: its alpha left at 1 (vr_body puts it back each frame)
      bool chaseBody   = vrAircraftPlaneChaseBody();
      bool backToChase = g_p51CockpitWas == 1 && now == 0 && !chaseBody;

      if (now != g_p51CockpitWas)
        Logger::info(now == 1 ? "VR: Aircraft: P-51 cockpit view: its HUD panels hidden"
                   : now == 0 ? (backToChase ? "VR: Aircraft: P-51 chase view: its HUD panels hidden too, the player's alpha 0 again"
                                 : chaseBody ? "VR: Aircraft: P-51 chase view: its HUD panels hidden too, the player's alpha left at 1 (the body seated in the chase view, d3d9.vrPlaneChaseBody)"
                                             : "VR: Aircraft: P-51 chase view: its HUD panels hidden too (its data on our cockpit panel)")
                              : "VR: Aircraft: out of the P-51: its HUD panels shown again");

      g_p51CockpitWas  = now;
      g_p51CockpitWait = 0.5f;

      if (g_p51CockpitScript && player)
        vrNvseRunRefNumbers(g_p51CockpitScript, reinterpret_cast<void*>(player), now >= 0 ? 0.0f : 1.0f, backToChase ? 1.0f : 0.0f, 0.0f);
    }

  }


  namespace {
    bool g_tracers     = true;
    bool g_tracersDone = false;

    void p51Tracers() {
      if (!g_tracers || g_tracersDone)
        return;

      g_tracersDone = true;
      uintptr_t pc = player();
      void* script = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to GetModIndex \"P51FlightNV.esp\"\nSetFunctionValue iVal\nEnd\n");
      double index = 255.0;

      if (!script || !pc || !vrNvseNumber(script, reinterpret_cast<void*>(pc), index) || index < 0.0 || index >= 255.0) {
        Logger::warn("VR: Aircraft: tracers: P51FlightNV.esp's load index not found, its bullets left as they are");
        return;
      }

      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      uint32_t id = (uint32_t(index) << 24) | 0x821u;
      auto form = usable ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id)) : 0;

      if (!form || !VrGameMemory::readable(form, 0x200)) {
        Logger::warn(str::format("VR: Aircraft: tracers: the projectile form 0x", std::hex, id, " not found"));
        return;
      }

      // Its data: speed 45000 then range 30000, the flags (0x289) 8 bytes before the speed
      for (uint32_t at = 0x20; at + 0x14 <= 0x200; at += 4) {
        if (readField<float>(form, at) != 45000.0f || readField<float>(form, at + 4) != 30000.0f)
          continue;

        uint16_t flags = readField<uint16_t>(form, at - 8);
        float tracer = readField<float>(form, at + 0x10);

        if (flags != 0x289 || tracer != 0.0f) {
          Logger::warn(str::format("VR: Aircraft: tracers: the projectile's speed and range at +0x", std::hex, at, " but flags 0x", flags, std::dec, " tracer ", tracer,
                                   ": not the plugin's DATA as read, left alone"));
          return;
        }

        float one = 1.0f;
        std::memcpy(reinterpret_cast<void*>(form + at + 0x10), &one, sizeof(one));
        Logger::info(str::format("VR: Aircraft: tracers: P51Ballistic50MGProjectile (0x", std::hex, id, ") at 0x", form, ": its data at +0x", at - 8,
                                 " (flags 0x289, speed 45000, range 30000), tracer chance +0x", at + 0x10, std::dec, " 0 -> 1"));
        return;
      }

      Logger::warn(str::format("VR: Aircraft: tracers: the projectile 0x", std::hex, id, std::dec, " has no speed 45000 / range 30000 in its first 0x200 bytes: left alone"));
    }
  }


  namespace {
    float g_stickRate = 450.0f;
  }


  void vrAircraftSetStickRate(float rate) {
    g_stickRate = std::clamp(rate, 50.0f, 2000.0f);
    Logger::info(str::format("VR: Aircraft: d3d9.vrAircraftStickRate = ", g_stickRate, ": the stick at its end sends the aircraft's script that much mouse a second (900 before 20/11)"));
  }


  float vrAircraftStickRate() {
    return g_stickRate;
  }


  namespace {
    bool  g_directStick = true;
    void* g_steerScript = nullptr;
    bool  g_steerTried  = false;
    float g_steerLogTime = 0.0f;
    uint32_t g_steerLogs = 0;
  }


  void vrAircraftSetMissileSpeedScale(float scale) {
    g_missileSpeedScale = std::clamp(scale, 1.0f, 30.0f);
    Logger::info(str::format("VR: Aircraft: d3d9.vrMissileSpeedScale = ", g_missileSpeedScale, ": XRE Missiles.esp's missiles (their forms) and the P-51's missile ",
                             "(its own multiplier) that many times faster"));
  }


  void vrAircraftSetDirectStick(bool on) {
    g_directStick = on;
    Logger::info(str::format("VR: Aircraft: d3d9.vrAircraftDirectStick = ", on ? "on: the P-51's pitch and bank straight from the stick (as the Vertibird)"
                                                                                : "off: the stick sent as mouse"));
  }


  bool vrAircraftDirectStick() {
    return g_directStick;
  }


  // Its Input.gek: fPitch = stored x (1 - 4 dt) - mouse; the stored one written over its decay, so the stick at its end is 1
  bool vrAircraftSteer(float nose, float bank, float dt) {
    if (!g_steerTried) {
      g_steerTried = true;
      g_steerScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
                                    "rWho.AuxVarSetFlt \"*_P51MousePitch\" fA\nrWho.AuxVarSetFlt \"*_P51MouseBank\" fB\nEnd\n");
      Logger::info(g_steerScript ? "VR: Aircraft: the stick's own steering script ready (*_P51MousePitch / *_P51MouseBank)"
                                 : "VR: Aircraft: the stick's own steering script did NOT compile: the stick sent as mouse");
    }

    uintptr_t pc = player();

    if (!g_steerScript || !pc)
      return false;

    float keep = std::max(0.5f, 1.0f - 4.0f * std::clamp(dt, 0.0f, 0.1f));
    float pitch = std::clamp(nose, -1.0f, 1.0f) / keep, roll = std::clamp(bank, -1.0f, 1.0f) / keep;

    if (!vrNvseRunRefNumbers(g_steerScript, reinterpret_cast<void*>(pc), pitch, roll, 0.0f))
      return false;

    g_steerLogTime -= dt;

    if (g_steerLogTime <= 0.0f && g_steerLogs < 120 && (nose != 0.0f || bank != 0.0f)) {
      g_steerLogTime = 1.0f;
      g_steerLogs++;
      Logger::info(str::format("VR: Aircraft: stick straight to the P-51: nose up ", nose, ", bank right ", bank));
    }

    return true;
  }


  namespace {
    bool        g_ownHands = false;   // 20/11 later: the real arms (user)
    void*       g_handNodes[2] = { nullptr, nullptr };
    bool        g_handFailed[2] = { false, false };
    bool        g_handsLogged = false;
    constexpr const char* HandPaths[2] = { "Meshes\\FNVVR\\Aviao\\MaoVR_L.nif", "Meshes\\FNVVR\\Aviao\\MaoVR_R.nif" };

    void handHide(uint32_t i) {
      if (g_handNodes[i])
        xreSetFlag(reinterpret_cast<uintptr_t>(g_handNodes[i]), true);
    }
  }


  void vrAircraftSetOwnHands(bool on) {
    g_ownHands = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftOwnHands = True: in the cockpit our own gloved hands at the controllers (the right on the stick when held), the game's arms hidden"
                    : "VR: Aircraft: d3d9.vrAircraftOwnHands = False");
  }


  bool vrAircraftOwnHands() {
    return g_ownHands;
  }


  namespace {
    bool g_armsFade = true;
  }


  void vrAircraftSetArmsFade(bool on) {
    g_armsFade = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftArmsFade = True: in the cockpit view the first-person meshes' fade back to 1 (the real arms)"
                    : "VR: Aircraft: d3d9.vrAircraftArmsFade = False");
  }


  bool vrAircraftArmsFade() {
    return g_armsFade;
  }


  void vrAircraftPlaceHands(bool show, const VrGameCameraPose* left, const VrGameCameraPose* right, bool rightOnStick) {
    uintptr_t dress = reinterpret_cast<uintptr_t>(g_stearmanNode);

    if (!show || !g_ownHands || !dress || !readField<uintptr_t>(dress, VrGame::ObjectParent)) {
      handHide(0);
      handHide(1);
      return;
    }

    // The model's world frame (columns: right, forward, up), its translation; its scale is 1 (1/roll's under the roll node)
    float R[9];
    std::memcpy(R, reinterpret_cast<const void*>(dress + VrGame::ObjectWorldRotation), sizeof(R));
    VrVector3 T = readField<VrVector3>(dress, VrGame::ObjectWorldTranslation);
    float S = readField<float>(dress, VrGame::ObjectWorldScale);
    S = S > 1e-3f ? S : 1.0f;

    for (uint32_t i = 0; i < 2; i++) {
      const VrGameCameraPose* pose = i ? right : left;
      VrGameCameraPose onStick;

      // The right hand on the stick's grip (its top 7 units behind and 17.5 over its pivot, turned with it)
      if (i == 1 && rightOnStick) {
        uintptr_t stick = vrFindGameObject(dress, "StearmanStick", ModelDepth);

        if (stick) {
          float r[9];
          std::memcpy(r, reinterpret_cast<const void*>(stick + VrGame::ObjectWorldRotation), sizeof(r));
          VrVector3 t = readField<VrVector3>(stick, VrGame::ObjectWorldTranslation);
          float s = readField<float>(stick, VrGame::ObjectWorldScale);
          const VrVector3 grip = { 0.0f, -7.0f, 17.5f };
          onStick.right    = { r[0], r[3], r[6] };
          onStick.forward  = { r[1], r[4], r[7] };
          onStick.up       = { r[2], r[5], r[8] };
          onStick.position = t + (onStick.right * grip.x + onStick.forward * grip.y + onStick.up * grip.z) * s;
          pose = &onStick;
        }
      }

      if (!pose) {
        handHide(i);
        continue;
      }

      if (!g_handNodes[i] && !g_handFailed[i]) {
        void* copy = xreCloneModel(HandPaths[i]);

        if (!copy) {
          g_handFailed[i] = true;
          Logger::warn(str::format("VR: Aircraft: ", HandPaths[i], " was not read: that hand not drawn"));
          continue;
        }

        vrNodeAssign(&g_handNodes[i], copy);
        vrVisitGameObjects(reinterpret_cast<uintptr_t>(g_handNodes[i]), ModelDepth, [] (uintptr_t node, uint32_t) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectCollision), &none, sizeof(none));
        });
      }

      if (!g_handNodes[i])
        continue;

      auto node = reinterpret_cast<uintptr_t>(g_handNodes[i]);

      if (readField<uintptr_t>(node, VrGame::ObjectParent) != dress) {
        xreTakeOff(g_handNodes[i]);

        if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
        }

        vrCrashTrace("attach node", "vr_aircraft.cpp hand");
        xreMethod<AttachFn>(reinterpret_cast<void*>(dress), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(dress), g_handNodes[i], 1);
        holdParent(g_handNodes[i], dress);

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != dress)
          continue;
      }

      // Local = R^T (world): the hand's axes and place in the model's frame
      const VrVector3 axes[3] = { pose->right, pose->forward, pose->up };
      float local[9];

      for (uint32_t row = 0; row < 3; row++) {
        for (uint32_t col = 0; col < 3; col++)
          local[row * 3 + col] = R[0 * 3 + row] * (&axes[col].x)[0] + R[1 * 3 + row] * (&axes[col].x)[1] + R[2 * 3 + row] * (&axes[col].x)[2];
      }

      VrVector3 d = pose->position - T;
      VrVector3 at = { (R[0] * d.x + R[3] * d.y + R[6] * d.z) / S, (R[1] * d.x + R[4] * d.y + R[7] * d.z) / S, (R[2] * d.x + R[5] * d.y + R[8] * d.z) / S };
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), local, sizeof(local));
      xreSetFlag(node, false);
      xrePlace(node, at, 1.0f / S);
    }

    if (!g_handsLogged && (g_handNodes[0] || g_handNodes[1])) {
      g_handsLogged = true;
      Logger::info(str::format("VR: Aircraft: our own hands drawn in the cockpit (left ", g_handNodes[0] ? "read" : "MISSING", ", right ", g_handNodes[1] ? "read" : "MISSING", ")"));
    }
  }


  void vrAircraftSetTracers(bool on) {
    g_tracers = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftTracers = True: the P-51's bullets drawn as tracers (its projectile's tracer chance 1 in memory)"
                    : "VR: Aircraft: d3d9.vrAircraftTracers = False");
  }


  // 20/11 (the override's check: at P51Eyes the Maule's wheels stood 0.87 m over the P-51's; the user: "adjust it to land"):
  // the eyes where the model's wheels stand on the P-51's ground: z = -154 + its wheels' depth x size - its raise
  VrVector3 vrAircraftModelEyes() {
    if (!g_stearman)
      return P51Eyes;

    float size  = std::clamp(vrOptionsPlaneSize(), 0.5f, 2.0f);
    float raise = vrOptionsPlaneLift() + vrOptionsPlaneSeatDepth() * (size - 1.0f);
    return { P51Eyes.x, P51Eyes.y, -154.0f + vrOptionsPlaneWheelBelow() * size - raise * VrGameUnitsPerMetre };
  }


  namespace {

    // 20/11: the chosen model's markers (empty nodes in its NIF): its guns' muzzles and its rockets' noses
    uintptr_t g_markMuzzle[2] = { };
    uintptr_t g_markRocket[4] = { };
    uintptr_t g_markOf = 0;          // the model node they were found in
    uintptr_t g_p51Muzzles[6] = { };
    uintptr_t g_p51Flashes[6] = { };
    uintptr_t g_p51MuzzlesOf = 0;    // the P-51 root they were found in
    bool      g_gunsFiring = false;
    bool      g_missileAsked = false;
    float     g_tracerWait = 0.0f;
    uint32_t  g_tracerSide = 0;
    float     g_missileWait = 0.0f;
    uint32_t  g_nextRocket = 0;
    void*     g_missileAt = nullptr;
    void*     g_missileFire = nullptr;
    bool      g_missileTried = false;
    bool      g_weaponsLogged = false;

    struct PlaneTracer {
      void*     node = nullptr;
      VrVector3 from = { }, way = { };
      float     age = 1.0f, life = 0.0f;
    };

    // 21/11: the biplane's ring sight's point, and the P-51's round turned to it
    VrVector3 g_ringAim = { };
    bool      g_ringAimOn = false;
    void*     g_p51Round = nullptr;
    bool      g_p51RoundTried = false;

    // The guns' convergence point, as the P-51's Fire.gek asks it
    void*     g_reticleScript = nullptr;
    bool      g_reticleTried = false;
    float     g_reticleWait = 0.0f;
    VrVector3 g_aimPoint = { };
    bool      g_hasAimPoint = false;
    bool      g_aimLogged = false;

    PlaneTracer g_planeTracers[16];
    uint32_t    g_nextPlaneTracer = 0;
    constexpr float PlaneTracerSpeed = 600.0f * 70.0f;   // units a second, drawn
    constexpr float PlaneTracerLife  = 0.7f;

    VrVector3 worldOf(uintptr_t node) {
      return readField<VrVector3>(node, VrGame::ObjectWorldTranslation);
    }

    // A world point as the local translation of a child of parent
    VrVector3 localIn(uintptr_t parent, const VrVector3& world) {
      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(parent + VrGame::ObjectWorldRotation), sizeof(r));
      VrVector3 d = world - worldOf(parent);
      float s = readField<float>(parent, VrGame::ObjectWorldScale);
      s = s > 1e-3f ? s : 1.0f;
      return { (r[0] * d.x + r[3] * d.y + r[6] * d.z) / s, (r[1] * d.x + r[4] * d.y + r[7] * d.z) / s, (r[2] * d.x + r[5] * d.y + r[8] * d.z) / s };
    }

    void planeWeapons(uintptr_t root, uintptr_t model, uintptr_t roll, bool piloting, float dt) {
      if (g_markOf != model) {
        g_markOf = model;
        g_markMuzzle[0] = vrFindGameObject(model, "FNVVRMuzzleL", ModelDepth);
        g_markMuzzle[1] = vrFindGameObject(model, "FNVVRMuzzleR", ModelDepth);

        for (uint32_t i = 0; i < 4; i++)
          g_markRocket[i] = vrFindGameObject(model, str::format("FNVVRRocket", i).c_str(), ModelDepth);

        Logger::info(str::format("VR: Aircraft weapons: the model's muzzles ", g_markMuzzle[0] && g_markMuzzle[1] ? "found" : "MISSING", ", rockets ",
          (g_markRocket[0] ? 1 : 0) + (g_markRocket[1] ? 1 : 0) + (g_markRocket[2] ? 1 : 0) + (g_markRocket[3] ? 1 : 0), " of 4"));
      }

      if (g_p51MuzzlesOf != root) {
        g_p51MuzzlesOf = root;

        for (uint32_t i = 0; i < 6; i++) {
          g_p51Muzzles[i] = vrFindGameObject(root, str::format("P51Muzzle", i).c_str(), ModelDepth);
          g_p51Flashes[i] = vrFindGameObject(root, str::format("P51Flash", i).c_str(), ModelDepth);
        }
      }

      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(roll + VrGame::ObjectWorldRotation), sizeof(r));
      VrVector3 forward = { r[1], r[4], r[7] };
      float fl = vrLength(forward);
      forward = fl > 1e-4f ? forward * (1.0f / fl) : VrVector3 { 0.0f, 1.0f, 0.0f };

      // The guns' convergence point (Fire.gek: GetReticlePos 6 30000; nothing met: none), every 0.05 s while piloting
      g_reticleWait -= dt;

      if (!piloting) {
        g_hasAimPoint = false;
      } else if (g_reticleWait <= 0.0f) {
        g_reticleWait = 0.05f;

        if (!g_reticleTried) {
          g_reticleTried = true;
          g_reticleScript = vrNvseCompile(
            "ref rWho\nref rC\narray_var aR\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\n"
            // 20/11 (crash 0xC00000FD, a stack overflow in the game while these ran: the aircraft's collision toggled 60 times a second):
            // no toggling; a point met nearer than 20 m (the aircraft itself) is dropped below and the nose's line used
            "let aR := GetReticlePos 6 30000\nlet fV := -999999\nif eval (ar_Size aR) == 3\nlet fV := aR[fA]\nendif\nSetFunctionValue fV\nEnd\n");
        }

        uintptr_t pc = player();
        double v[3] = { -999999.0, -999999.0, -999999.0 };
        bool ok = g_reticleScript && pc;

        for (uint32_t k = 0; ok && k < 3; k++)
          ok = vrNvseNumberRefNumbers(g_reticleScript, reinterpret_cast<void*>(pc), float(k), 0.0f, 0.0f, 0.0f, v[k]) && v[k] > -999998.0;

        // nearer than 20 m: the aircraft itself (or its own parts), not a target
        VrVector3 met = { float(v[0]), float(v[1]), float(v[2]) };
        ok = ok && vrLength(met - worldOf(model)) > 20.0f * VrGameUnitsPerMetre;
        g_hasAimPoint = ok;

        if (ok)
          g_aimPoint = met;

        if (!g_aimLogged && ok) {
          g_aimLogged = true;
          Logger::info(str::format("VR: Aircraft weapons: the guns' convergence point read (GetReticlePos, as Fire.gek), ",
            vrLength(g_aimPoint - worldOf(model)) / VrGameUnitsPerMetre, " m ahead: the sight, the streaks and the missiles go to it"));
        }
      }

      // 21/11: the biplane: the point seen through its ring sight from the eyes
      g_ringAimOn = false;

      if (piloting && vrOptionsPlaneIndex() == 3) {
        float M[9];
        std::memcpy(M, reinterpret_cast<const void*>(model + VrGame::ObjectWorldRotation), sizeof(M));
        float s = readField<float>(model, VrGame::ObjectWorldScale);
        s = s > 1e-3f ? s : 1.0f;
        constexpr VrVector3 Ring = { 0.0f, 163.2f, 47.4f };
        VrVector3 origin = worldOf(model);
        VrVector3 ring = origin + VrVector3 { M[0] * Ring.x + M[1] * Ring.y + M[2] * Ring.z, M[3] * Ring.x + M[4] * Ring.y + M[5] * Ring.z,
                                              M[6] * Ring.x + M[7] * Ring.y + M[8] * Ring.z } * s;
        // 21/11: the eyes ahead of the model's origin by its eye-forward (the model drawn back round them)
        const float ahead = vrOptionsPlaneEyeForward() * VrGameUnitsPerMetre;
        VrVector3 eyes = origin + VrVector3 { M[1], M[4], M[7] } * ahead;
        VrVector3 look = ring - eyes;
        float ll = vrLength(look);

        if (ll > 1.0f) {
          float reach = g_hasAimPoint ? std::max(vrLength(g_aimPoint - eyes), 20.0f * VrGameUnitsPerMetre) : 250.0f * VrGameUnitsPerMetre;
          g_ringAim = eyes + look * (reach / ll);
          g_ringAimOn = true;
        }

        if (!g_p51RoundTried) {
          g_p51RoundTried = true;
          void* script = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to GetModIndex \"P51FlightNV.esp\"\nSetFunctionValue iVal\nEnd\n");
          double index = 255.0;
          uintptr_t pc = player();

          if (script && pc && vrNvseNumber(script, reinterpret_cast<void*>(pc), index) && index >= 0.0 && index < 255.0) {
            using FormByIdFn = void* (__cdecl*)(uint32_t id);
            static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
            g_p51Round = usable ? reinterpret_cast<FormByIdFn>(VrGame::FormById)((uint32_t(index) << 24) | 0x821u) : nullptr;
          }

          Logger::info(g_p51Round ? "VR: Aircraft: biplane: its rounds (P51Ballistic50MGProjectile) turned to its ring sight's line"
                                  : "VR: Aircraft: biplane: the P-51's round NOT found: its rounds as Fire.gek aims them");
        }
      }

      // Where the guns converge: that point, or far ahead along the nose (nothing met by the ray)
      auto aimFrom = [&] (const VrVector3& from) {
        VrVector3 to = g_ringAimOn ? g_ringAim : g_hasAimPoint ? g_aimPoint : from + forward * 30000.0f;
        VrVector3 d = to - from;
        float l = vrLength(d);
        return l > 1.0f ? d * (1.0f / l) : forward;
      };

      // The P-51's six muzzles (its Fire.gek fires from them, read in the world) put on the model's two guns, alternately
      if (g_markMuzzle[0] && g_markMuzzle[1]) {
        uint32_t moved = 0;

        for (uint32_t i = 0; i < 6; i++) {
          uintptr_t muzzle = g_p51Muzzles[i];
          uintptr_t parent = muzzle ? readField<uintptr_t>(muzzle, VrGame::ObjectParent) : 0;

          if (!parent)
            continue;

          VrVector3 at = localIn(parent, worldOf(g_markMuzzle[i & 1]));
          xrePlace(muzzle, at, readField<float>(muzzle, VrGame::ObjectLocalScale));
          moved++;

          // its flash at the same gun, half its size
          uintptr_t flash = g_p51Flashes[i];
          uintptr_t flashParent = flash ? readField<uintptr_t>(flash, VrGame::ObjectParent) : 0;

          // 20/11 (user: "the firing flash gets in my way"): none in the cockpit view, half size outside
          if (flashParent)
            xrePlace(flash, localIn(flashParent, worldOf(g_markMuzzle[i & 1])), vrAircraftCockpitView() ? 0.0f : 0.5f);
        }

        if (!g_weaponsLogged) {
          g_weaponsLogged = true;
          Logger::info(str::format("VR: Aircraft weapons: the P-51's ", moved, " muzzles put on the model's guns (its rounds fired from them)"));
        }
      }

      // 22/11 night (user: "the airplanes' machine-gun shots don't work"; log 21:56: 'the instruments read: ... 0 rounds' at boarding, then
      // 'the P-51's guns firing: 0 rounds made in 2 s' x7): its Fire.gek fires nothing while the player holds no .50 MG round (FalloutNV.esm
      // 0x8ECFF: 'if eval player.GetItemCount rAmmo < 1 / return'), each shot taking one, and its HUD's 'RDS' is hidden in VR. Now the
      // trigger held with none: 500 given (logged); and every 2 s of firing Fire.gek's gates said (rounds held, its shots counted, piloting,
      // its state [19], its emitter). Its round's form found for every model (it was only in the biplane), so the rounds made are counted
      if (piloting && !g_p51RoundTried) {
        g_p51RoundTried = true;
        void* script = vrNvseCompile("ref rWho\nint iVal\nBegin Function { rWho }\nset iVal to GetModIndex \"P51FlightNV.esp\"\nSetFunctionValue iVal\nEnd\n");
        double index = 255.0;
        uintptr_t pc = player();

        if (script && pc && vrNvseNumber(script, reinterpret_cast<void*>(pc), index) && index >= 0.0 && index < 255.0) {
          using FormByIdFn = void* (__cdecl*)(uint32_t id);
          static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
          g_p51Round = usable ? reinterpret_cast<FormByIdFn>(VrGame::FormById)((uint32_t(index) << 24) | 0x821u) : nullptr;
        }

        Logger::info(g_p51Round ? "VR: Aircraft weapons: the P-51's round (P51Ballistic50MGProjectile) found: the rounds its guns make are counted while firing"
                                : "VR: Aircraft weapons: the P-51's round NOT found (P51FlightNV.esp's index not read): its rounds not counted");
      }

      {
        static void*    gunsScript = nullptr;
        static bool     gunsTried = false;
        static float    gunsWait = 0.0f, gunsSayWait = 0.0f, gunsGiveWait = 0.0f;
        static double   shotsWas = -1.0;
        static uint32_t gunsLogs = 0, giveLogs = 0;
        gunsWait     -= dt;
        gunsSayWait  -= dt;
        gunsGiveWait -= dt;

        if (piloting && g_gunsFiring && gunsWait <= 0.0f) {
          gunsWait = 0.25f;

          if (!gunsTried) {
            gunsTried = true;
            // fA: 0 .50 MG rounds held, 1 its shots counted (*_P51Shots), 2 _P51Piloting, 3 its state [19] (Fire.gek: not 0 = no shot),
            // 4 its gun emitter (2 its 3D loaded, 1 not loaded, 0 none), 9 fB rounds given if none held (the count after)
            gunsScript = vrNvseCompile(
              "ref rWho\nref rAmmo\nref rEmitter\narray_var aS\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\n"
              "let fV := -1\nlet rAmmo := GetFormFromMod \"FalloutNV.esm\" \"8ECFF\"\n"
              "if fA == 0\nlet fV := player.GetItemCount rAmmo\n"
              "elseif fA == 1\nlet fV := player.AuxVarGetFlt \"*_P51Shots\"\n"
              "elseif fA == 2\nlet fV := player.AuxVarGetFlt \"_P51Piloting\"\n"
              "elseif fA == 3\nlet aS := player.AuxVarGetAsArr \"_P51State\"\nif eval (ar_Size aS) == 30\nlet fV := aS[19]\nendif\n"
              "elseif fA == 4\nlet fV := 0\nlet rEmitter := player.AuxVarGetRef \"_P51GunEmitter\"\nif eval IsFormValid rEmitter\nlet fV := 1\n"
              "if eval rEmitter.HasLoaded3D\nlet fV := 2\nendif\nendif\n"
              "elseif fA == 9\nif eval (player.GetItemCount rAmmo) < 1\nplayer.AddItem rAmmo fB 1\nendif\nlet fV := player.GetItemCount rAmmo\nendif\n"
              "SetFunctionValue fV\nEnd\n");
            Logger::info(str::format("VR: Aircraft weapons: the guns' check script (Fire.gek's gates, .50 MG rounds) ", gunsScript ? "compiled" : "NOT compiled"));
          }

          uintptr_t pc = player();
          double held = -1.0;

          if (gunsScript && pc && vrNvseNumberRefNumbers(gunsScript, reinterpret_cast<void*>(pc), 0.0f, 0.0f, 0.0f, 0.0f, held) && held < 1.0 && held > -0.5
              && gunsGiveWait <= 0.0f) {
            gunsGiveWait = 5.0f;
            double after = -1.0;
            vrNvseNumberRefNumbers(gunsScript, reinterpret_cast<void*>(pc), 9.0f, 500.0f, 0.0f, 0.0f, after);

            if (giveLogs < 20 && ++giveLogs)
              Logger::info(str::format("VR: Aircraft weapons: the trigger held with no .50 MG round (the P-51's Fire.gek fires none without one, its HUD's count "
                                       "hidden in VR): 500 given, ", after, " held now"));
          }

          if (gunsSayWait <= 0.0f && gunsLogs < 40 && gunsScript && pc) {
            gunsSayWait = 2.0f;
            gunsLogs++;
            double v[5] = { -1.0, -1.0, -1.0, -1.0, -1.0 };

            for (uint32_t k = 0; k < 5; k++)
              vrNvseNumberRefNumbers(gunsScript, reinterpret_cast<void*>(pc), float(k), 0.0f, 0.0f, 0.0f, v[k]);

            Logger::info(str::format("VR: Aircraft weapons: firing, Fire.gek's gates: .50 MG held ", v[0], " (needs 1), its shots counted ", v[1],
                                     shotsWas >= 0.0 ? str::format(" (+", v[1] - shotsWas, " since the last say)") : std::string(""), ", piloting ", v[2],
                                     ", its state [19] ", v[3], " (0 = may fire), its emitter ", v[4], " (2 loaded, 1 its 3D not loaded, 0 none)"));
            shotsWas = v[1];
          }
        }
      }

      // The rounds' streaks: from the guns, along the aircraft's nose, while the trigger is held
      g_tracerWait -= dt;

      if (piloting && g_gunsFiring && g_tracerWait <= 0.0f && g_markMuzzle[0] && g_markMuzzle[1]) {
        g_tracerWait = 0.06f;
        PlaneTracer& t = g_planeTracers[g_nextPlaneTracer++ % 16];

        if (!t.node) {
          if (void* copy = xreCloneModel("Meshes" "\\" "XRocket" "\\" "FNVVR" "\\" "vb_tracer.nif"))
            vrNodeAssign(&t.node, copy);
        }

        if (t.node) {
          t.from = worldOf(g_markMuzzle[g_tracerSide++ & 1]);
          t.way  = aimFrom(t.from);
          t.age  = 0.0f;
          t.life = PlaneTracerLife;
        }
      }

      float R[9];
      std::memcpy(R, reinterpret_cast<const void*>(model + VrGame::ObjectWorldRotation), sizeof(R));
      VrVector3 T = worldOf(model);
      float S = readField<float>(model, VrGame::ObjectWorldScale);
      S = S > 1e-3f ? S : 1.0f;

      for (PlaneTracer& t : g_planeTracers) {
        if (!t.node)
          continue;

        auto node = reinterpret_cast<uintptr_t>(t.node);
        t.age += dt;

        if (t.age > t.life) {
          xreSetFlag(node, true);
          continue;
        }

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != model) {
          xreTakeOff(t.node);

          if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
            uintptr_t none = 0;
            std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
          }

          vrCrashTrace("attach node", "vr_aircraft.cpp tracer");
          xreMethod<AttachFn>(reinterpret_cast<void*>(model), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(model), t.node, 1);
          holdParent(t.node, model);

          if (readField<uintptr_t>(node, VrGame::ObjectParent) != model)
            continue;
        }

        // Its axes in the world (Y along the round), then in the model's frame
        VrVector3 way = t.way;
        VrVector3 side = { way.y, -way.x, 0.0f };
        float sl = vrLength(side);
        side = sl > 1e-4f ? side * (1.0f / sl) : VrVector3 { 1.0f, 0.0f, 0.0f };
        VrVector3 lift = { side.y * way.z - side.z * way.y, side.z * way.x - side.x * way.z, side.x * way.y - side.y * way.x };
        const VrVector3 axes[3] = { side, way, lift };
        float local[9];

        for (uint32_t row = 0; row < 3; row++) {
          for (uint32_t col = 0; col < 3; col++)
            local[row * 3 + col] = R[0 * 3 + row] * (&axes[col].x)[0] + R[1 * 3 + row] * (&axes[col].x)[1] + R[2 * 3 + row] * (&axes[col].x)[2];
        }

        VrVector3 head = t.from + way * (PlaneTracerSpeed * t.age);
        VrVector3 d = head - T;
        VrVector3 at = { (R[0] * d.x + R[3] * d.y + R[6] * d.z) / S, (R[1] * d.x + R[4] * d.y + R[7] * d.z) / S, (R[2] * d.x + R[5] * d.y + R[8] * d.z) / S };
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), local, sizeof(local));
        xreSetFlag(node, false);
        xrePlace(node, at, 1.0f / S);
      }

      // A missile: the game's own missile launcher (FalloutNV.esm WeapMissileLauncher 0x4340) fired from the P-51 mod's gun
      // emitter put at the next rocket's nose, aimed along the nose, the aircraft's collision off a moment (as its Fire.gek)
      g_missileWait -= dt;

      if (piloting && g_missileAsked && g_missileWait <= 0.0f && g_markRocket[g_nextRocket % 4]) {
        g_missileWait = 0.8f;

        if (!g_missileTried) {
          g_missileTried = true;
          g_missileAt = vrNvseCompile(
            "ref rWho\nref rE\nref rC\nref rB\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nBegin Function { rWho, fA, fB, fC, fD }\n"
            "let rE := player.AuxVarGetRef \"_P51GunEmitter\"\nif eval IsFormValid rE == 0\n"
            "let rC := player.AuxVarGetRef \"_P51Craft\"\nif eval IsFormValid rC\nlet rB := GetFormFromMod \"P51FlightNV.esp\" \"801\"\n"
            "let rE := rC.PlaceAtMe rB 1\nrE.SetPersistent 1\nplayer.AuxVarSetRef \"_P51GunEmitter\" rE\nendif\nSetFunctionValue 0\nreturn\nendif\n"
            "if eval rE.HasLoaded3D == 0\nrE.MoveTo player\nSetFunctionValue 0\nreturn\nendif\n"
            "rE.SetPosEx fA fB fC\nSetFunctionValue 1\nEnd\n");
          g_missileFire = vrNvseCompile(
            "ref rWho\nref rE\nref rC\nref rWeapon\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
            "let rE := player.AuxVarGetRef \"_P51GunEmitter\"\nlet rC := player.AuxVarGetRef \"_P51Craft\"\n"
            "if eval IsFormValid rE == 0 || IsFormValid rC == 0\nreturn\nendif\n"
            "rE.SetAngleEx fA fB fC 4\nlet rWeapon := GetFormFromMod \"FalloutNV.esm\" \"4340\"\n"
            "rC.ToggleObjectCollision 0\nrE.FireWeapon rWeapon\nrC.ToggleObjectCollision 1\nEnd\n");
          Logger::info(str::format("VR: Aircraft weapons: the missile scripts ", g_missileAt && g_missileFire ? "compiled" : "NOT compiled"));
        }

        uintptr_t pc = player();
        uintptr_t rocket = g_markRocket[g_nextRocket % 4];
        // 20/11 (user: "the missiles don't work"; the log: fired): born 8 m ahead of the rocket, outside the P-51's own collision
        // (wider than our model, round its rockets) which it re-enables right after (as its Fire.gek) and they would hit at once
        VrVector3 way = aimFrom(worldOf(rocket));
        VrVector3 from = worldOf(rocket) + way * (8.0f * VrGameUnitsPerMetre);
        VrVector3 aim = from + way * 12000.0f;
        double placed = 0.0;
        void* script = g_missileAt;

        if (script && pc && vrNvseNumberRefNumbers(script, reinterpret_cast<void*>(pc), from.x, from.y, from.z, 0.0f, placed) && placed > 0.5) {
          // the game's missile projectile's data found once (its speed 1550 then range 10000, flags 0xA 8 bytes before)
          static uintptr_t missileData = 0;
          static bool missileLooked = false;

          if (!missileLooked) {
            missileLooked = true;
            using FormByIdFn = void* (__cdecl*)(uint32_t id);
            static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
            auto form = usable ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(0x00001BB6u)) : 0;

            for (uint32_t at = 0x20; form && VrGameMemory::readable(form, 0x200) && at + 0x14 <= 0x200; at += 4) {
              if (readField<float>(form, at) == 1550.0f && readField<float>(form, at + 4) == 10000.0f && readField<uint16_t>(form, at - 8) == 0xA) {
                missileData = form + at;
                break;
              }
            }

            Logger::info(missileData ? "VR: Aircraft weapons: the missile's data found (range 10000 -> 40000 for the aircraft's shot only; its speed by its own multiplier, d3d9.vrMissileSpeedScale)"
                                     : "VR: Aircraft weapons: the missile's speed NOT found: its own speed (22 m/s)");
          }

          float speed = 0.0f, range = 0.0f;

          if (missileData) {
            speed = readField<float>(missileData, 0);
            range = readField<float>(missileData, 4);
            const float fast[2] = { speed, 40000.0f };   // 22/11: the speed by the missile's own multiplier (vrAircraftShotMade)
            std::memcpy(reinterpret_cast<void*>(missileData), fast, sizeof(fast));
          }

          g_planeMissileFiring = true;
          g_planeMissileSeen = false;
          vrNvseRunRefNumbers(g_missileFire, reinterpret_cast<void*>(pc), aim.x, aim.y, aim.z);
          g_planeMissileFiring = false;

          if (!g_planeMissileSeen) {
            g_planeMissileUntil = missileClock() + 1.0;
            g_planeMissileFrom = from;
            static uint32_t unseen = 0;

            if (unseen < 3 && ++unseen)
              Logger::info("VR: Aircraft: missiles: the P-51's missile not made inside its shot's script call (FireWeapon makes it later): taken when made, within 1 s and 40 m of its rocket");
          }

          if (missileData) {
            const float back[2] = { speed, range };
            std::memcpy(reinterpret_cast<void*>(missileData), back, sizeof(back));
          }
          Logger::info(str::format("VR: Aircraft weapons: missile from rocket ", g_nextRocket % 4, " fired (the game's missile launcher)"));
          g_nextRocket++;
        } else {
          Logger::info("VR: Aircraft weapons: missile not fired yet (the gun emitter being made; press again)");
        }
      }

      g_missileAsked = false;
    }

  }


  namespace {
    VrPlaneInstruments g_instruments;
    void*     g_instrumentScript = nullptr;
    bool      g_instrumentTried = false;
    float     g_instrumentWait = 0.0f;
    VrVector3 g_lastCraftAt = { };
    bool      g_hasLastCraftAt = false;
    float     g_speedSmooth = 0.0f, g_climbSmooth = 0.0f;
  }


  // Each frame from the dress (main thread): the aircraft's motion, and its script's own numbers every 0.25 s
  void planeInstruments(uintptr_t roll, bool piloting, float dt) {
    if (!piloting || !roll) {
      g_instruments.known = false;
      g_hasLastCraftAt = false;
      return;
    }

    VrVector3 at = readField<VrVector3>(roll, VrGame::ObjectWorldTranslation);

    if (g_hasLastCraftAt && dt > 1e-4f) {
      VrVector3 v = (at - g_lastCraftAt) * (1.0f / dt);
      float k = std::clamp(dt * 4.0f, 0.0f, 1.0f);
      g_speedSmooth += (vrLength(v) / VrGameUnitsPerMetre * 1.94384f - g_speedSmooth) * k;
      g_climbSmooth += (v.z / VrGameUnitsPerMetre * 196.85f - g_climbSmooth) * k;
    }

    g_lastCraftAt = at;
    g_hasLastCraftAt = true;

    float r[9];
    std::memcpy(r, reinterpret_cast<const void*>(roll + VrGame::ObjectWorldRotation), sizeof(r));
    float heading = std::atan2(r[1], r[4]) * 57.29578f;
    g_instruments.heading  = heading < 0.0f ? heading + 360.0f : heading;
    g_instruments.knots    = g_speedSmooth;
    g_instruments.climbFpm = g_climbSmooth;

    g_instrumentWait -= dt;

    if (g_instrumentWait > 0.0f)
      return;

    g_instrumentWait = 0.25f;

    if (!g_instrumentTried) {
      g_instrumentTried = true;
      // fA: 0 the clearance (ft, as its HUD), 1 the hull (its Health.gek), 2 .50 MG rounds held, 3 throttle (0-1), 4 turbo left (s), 5 turbo wait (s)
      g_instrumentScript = vrNvseCompile(
        "ref rWho\narray_var aS\nref rA\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\nlet fV := 0\n"
        "if fA == 0\nlet fV := (player.AuxVarGetFlt \"*_P51Clearance\")/21.333333\n"
        "elseif fA == 1\nlet fV := Call (CompileScript \"P51Flight/Health.gek\") 0 0\n"
        "elseif fA == 2\nlet rA := GetFormFromMod \"FalloutNV.esm\" \"8ECFF\"\nlet fV := player.GetItemCount rA\n"
        "elseif fA == 3\nlet aS := player.AuxVarGetAsArr \"_P51State\"\nif eval (ar_Size aS) == 30\nlet fV := aS[15]\nendif\n"
        "elseif fA == 4\nlet fV := player.AuxVarGetFlt \"_P51BoostRemaining\"\n"
        "elseif fA == 5\nlet fV := player.AuxVarGetFlt \"_P51BoostCooldown\"\nendif\nSetFunctionValue fV\nEnd\n");
      Logger::info(str::format("VR: Aircraft: the instruments' script ", g_instrumentScript ? "compiled (our cockpit panel)" : "NOT compiled"));
    }

    uintptr_t pc = player();

    if (!g_instrumentScript || !pc)
      return;

    double v[6] = { };
    bool ok = true;

    for (uint32_t k = 0; ok && k < 6; k++)
      ok = vrNvseNumberRefNumbers(g_instrumentScript, reinterpret_cast<void*>(pc), float(k), 0.0f, 0.0f, 0.0f, v[k]);

    if (!ok)
      return;

    g_instruments.feet      = float(v[0]);
    g_instruments.hull      = float(v[1]);
    g_instruments.ammo      = float(v[2]);
    g_instruments.throttle  = float(v[3]);
    g_instruments.turboLeft = float(v[4]);
    g_instruments.turboWait = float(v[5]);

    if (!g_instruments.known)
      Logger::info(str::format("VR: Aircraft: the instruments read: ", g_instruments.knots, " kt, ", g_instruments.feet, " ft, hull ", g_instruments.hull,
                               " %, ", g_instruments.ammo, " rounds, throttle ", g_instruments.throttle));

    g_instruments.known = true;
  }


  namespace {

    // 20/11 (user: "the aircraft's real needles were meant to move, not a menu"): the Stearman's gauge needles (nodes split by the
    // model's tools, fnvvr-aviao ponteiros.json): each turned about its own +Y (into the panel: + = clockwise as the pilot sees),
    // from its rest rotation, by the dial's clock angle for the value less its rest angle
    struct Needle {
      const char* name;
      uintptr_t   node = 0;
      float       rest[9] = { };
    };

    Needle g_needles[] = {
      { "GaugeASI" }, { "GaugeALT" }, { "GaugeALT2" }, { "GaugeALT3" }, { "GaugeVSI" }, { "GaugeRPM" }, { "GaugeTurn" },
      { "GaugeMan" }, { "GaugeFuelFlow" }, { "GaugeOil" }, { "GaugeFuel" }, { "GaugeOilTemp" }, { "GaugeCompass" },
      { "GaugeAttitude" }, { "GaugeAttitudePitch" }, { "GaugeHeading" },   // 21/11: the SF.260's
    };
    VrVector3 g_attitudePitchRest = { };
    uintptr_t g_needlesOf = 0;
    float     g_needleSign = 1.0f;   // d3d9.vrPlaneNeedleSign: -1 if the game turns them the other way

    // A dial's clock angle for a value, from its marks (value, degrees), held at its ends
    float dialAngle(const float (*marks)[2], size_t count, float value) {
      if (value <= marks[0][0])
        return marks[0][1];

      for (size_t i = 1; i < count; i++) {
        if (value <= marks[i][0]) {
          float t = (value - marks[i - 1][0]) / (marks[i][0] - marks[i - 1][0]);
          return marks[i - 1][1] + (marks[i][1] - marks[i - 1][1]) * t;
        }
      }

      return marks[count - 1][1];
    }

    void turnNeedle(Needle& n, float degrees) {
      if (!n.node)
        return;

      float a = degrees * 0.0174533f * g_needleSign, c = std::cos(a), s = std::sin(a);
      const float y[9] = { c, 0.0f, s, 0.0f, 1.0f, 0.0f, -s, 0.0f, c };
      float m[9];

      for (uint32_t r = 0; r < 3; r++) {
        for (uint32_t k = 0; k < 3; k++)
          m[r * 3 + k] = n.rest[r * 3 + 0] * y[0 * 3 + k] + n.rest[r * 3 + 1] * y[1 * 3 + k] + n.rest[r * 3 + 2] * y[2 * 3 + k];
      }

      std::memcpy(reinterpret_cast<void*>(n.node + VrGame::ObjectLocalRotation), m, sizeof(m));
    }

  }


  void vrAircraftSetNeedleSign(float sign) {
    g_needleSign = sign < 0.0f ? -1.0f : 1.0f;
  }


  // Each frame with the model placed: its needles from the instruments (the model's node updated by the dress after)
  void planeNeedles(uintptr_t model, uintptr_t roll, bool piloting) {
    if (g_needlesOf != model) {
      g_needlesOf = model;
      uint32_t found = 0;

      for (Needle& n : g_needles) {
        n.node = vrFindGameObject(model, n.name, ModelDepth);

        if (n.node) {
          std::memcpy(n.rest, reinterpret_cast<const void*>(n.node + VrGame::ObjectLocalRotation), sizeof(n.rest));
          found++;

          if (&n == &g_needles[14])
            g_attitudePitchRest = readField<VrVector3>(n.node, VrGame::ObjectLocalTranslation);
        }
      }

      Logger::info(str::format("VR: Aircraft: the model's gauge needles: ", found, " of ", std::size(g_needles), " found (they turn with the flight)"));
    }

    const VrPlaneInstruments& in = g_instruments;
    bool live = piloting && in.known;
    float kmh = live ? in.knots * 1.852f : 0.0f;
    float metres = live ? in.feet * 0.3048f : 0.0f;
    float climb = live ? std::clamp(in.climbFpm, -2000.0f, 2000.0f) : 0.0f;
    float throttle = live ? std::clamp(in.throttle, 0.0f, 1.0f) : 0.0f;
    float rpm = live ? 900.0f + 1700.0f * throttle : 0.0f;

    // the bank of the aircraft for the turn coordinator's little aircraft
    float bank = 0.0f;

    if (live && roll) {
      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(roll + VrGame::ObjectWorldRotation), sizeof(r));
      bank = std::clamp(-std::atan2(r[6], r[8]) * 57.29578f, -30.0f, 30.0f);   // banked right: its right wing down (+ = right turn)
    }

    static const float Asi[][2] = { { 0, 180 }, { 60, 201 }, { 80, 218 }, { 100, 238 }, { 120, 259 }, { 140, 288 }, { 160, 316 }, { 180, 348 },
                                    { 200, 384 }, { 220, 429 }, { 240, 471 }, { 260, 515 } };
    static const float Man[][2] = { { 10, 283 }, { 15, 304 }, { 20, 325 }, { 25, 347 }, { 30, 379 }, { 35, 424 } };
    static const float Flow[][2] = { { 20, 104 }, { 30, 116 }, { 40, 132 }, { 50, 155 }, { 60, 182 }, { 70, 232 } };
    static const float Oil[][2] = { { 0, 180 }, { 50, 226 }, { 100, 270 }, { 150, 308 }, { 200, 341 } };
    static const float Fuel[][2] = { { 0, 180 }, { 5, 143 }, { 10, 104 }, { 15, 72 }, { 20, 32 }, { 25, -2 } };

    turnNeedle(g_needles[0], dialAngle(Asi, std::size(Asi), kmh) - 180.0f);
    turnNeedle(g_needles[1], std::fmod(metres * 0.36f, 360.0f));
    turnNeedle(g_needles[2], std::fmod(metres * 0.036f, 360.0f));
    turnNeedle(g_needles[3], std::fmod(metres * 0.0036f, 360.0f));
    turnNeedle(g_needles[4], climb / 100.0f * 8.0f);
    turnNeedle(g_needles[5], live ? (rpm - 2500.0f) * 0.1175f : (0.0f - 2500.0f) * 0.1175f);
    turnNeedle(g_needles[6], bank);
    turnNeedle(g_needles[7], dialAngle(Man, std::size(Man), live ? 12.0f + 18.0f * throttle : 10.0f) - 283.0f);
    turnNeedle(g_needles[8], dialAngle(Flow, std::size(Flow), live ? 20.0f + 45.0f * throttle : 20.0f) - 104.0f);
    turnNeedle(g_needles[9], dialAngle(Oil, std::size(Oil), live ? 60.0f + 30.0f * throttle : 0.0f) - 180.0f);
    turnNeedle(g_needles[10], dialAngle(Fuel, std::size(Fuel), live ? 5.0f : 0.0f) - 180.0f);
    turnNeedle(g_needles[11], (live ? 75.0f : 20.0f) * 1.705f);
    turnNeedle(g_needles[12], live ? in.heading : 0.0f);

    if (vrOptionsPlaneIndex() == 4) {
      static const float SfAsi[][2] = { { 0, 0 }, { 40, 41 }, { 50, 63.5f }, { 60, 90.2f }, { 70, 120.1f }, { 80, 148.3f }, { 90, 175.3f }, { 100, 196.8f },
                                        { 110, 215.8f }, { 120, 232 }, { 130, 249.3f }, { 140, 268.4f }, { 150, 287.9f }, { 160, 308.7f } };
      static const float SfVsi[][2] = { { -30, 90.4f }, { -20, 128.2f }, { -10, 187.7f }, { -5, 227.3f }, { 0, 269.6f }, { 5, 312.3f }, { 10, 352 },
                                        { 20, 412.6f }, { 30, 450.4f } };
      float feet = live ? in.feet : 0.0f;
      float attitudeBank = 0.0f, pitch = 0.0f;

      if (live && roll) {
        float r[9];
        std::memcpy(r, reinterpret_cast<const void*>(roll + VrGame::ObjectWorldRotation), sizeof(r));
        attitudeBank = -std::atan2(r[6], r[8]) * 57.29578f;
        pitch = std::asin(std::clamp(r[7], -1.0f, 1.0f)) * 57.29578f;
      }

      turnNeedle(g_needles[0], dialAngle(SfAsi, std::size(SfAsi), live ? in.knots : 0.0f));
      turnNeedle(g_needles[1], std::fmod(feet * 0.36f, 360.0f));
      turnNeedle(g_needles[4], dialAngle(SfVsi, std::size(SfVsi), live ? in.climbFpm / 196.85f : 0.0f) - 269.9f);
      turnNeedle(g_needles[5], live ? 239.3f + 0.0804f * rpm - 224.2f : 0.0f);
      turnNeedle(g_needles[13], -attitudeBank);
      turnNeedle(g_needles[15], live ? -in.heading : 0.0f);

      if (g_needles[14].node) {
        VrVector3 at = g_attitudePitchRest;
        at.z -= std::clamp(pitch, -20.0f, 20.0f) * 0.060f;
        std::memcpy(reinterpret_cast<void*>(g_needles[14].node + VrGame::ObjectLocalTranslation), &at, sizeof(at));
      }
    }

    // 22/11 (user: "one more airplane", junkers_f13.glb: helijah, CC BY): airplane model 5's needles (fnvvr-aviao junkers_ponteiros.json;
    // the marks measured on its dials): the airspeed in km/h (its scale runs anticlockwise from the stop at 12), the altimeter in km
    // (one turn = 4 km, 0 at 6), the rpm (x100, 200-1700), the fuel (0-1), the Stoffan temperature and the oil pressure (kg/cm2).
    // Each turned from its modelled rest (ASI 0, ALT 179.7, RPM 0.3, fuel 317.2, temperature 180.3, oil 318.4 degrees)
    if (vrOptionsPlaneIndex() == 5) {
      static const float JuAsi[][2] = { { 0, 360 }, { 40, 326.5f }, { 50, 318.1f }, { 60, 311 }, { 70, 302.6f }, { 80, 291.5f }, { 90, 281.9f },
                                        { 100, 270.4f }, { 110, 257.4f }, { 120, 244.3f }, { 130, 231.1f }, { 150, 200.6f }, { 160, 183.3f },
                                        { 170, 167.4f }, { 180, 150.8f }, { 190, 135.3f }, { 200, 117.9f }, { 210, 103.3f }, { 220, 88.5f },
                                        { 230, 73 }, { 240, 58.1f }, { 250, 43.8f } };
      static const float JuRpm[][2] = { { 0, 0 }, { 200, 13.6f }, { 1700, 343.9f } };
      static const float JuTemp[][2] = { { 30, 225.3f }, { 35, 232.5f }, { 40, 241.3f }, { 45, 251.1f }, { 50, 263.9f }, { 55, 277 }, { 60, 293 },
                                         { 65, 309.5f }, { 70, 329.3f }, { 75, 349.8f }, { 80, 372.8f }, { 85, 395.9f }, { 90, 423 },
                                         { 95, 454.6f }, { 100, 489.8f } };
      static const float JuFuel[][2] = { { 0, 319 }, { 0.5f, 360 }, { 1, 401 } };
      static const float JuOil[][2] = { { 0, 317.4f }, { 1, 344.4f }, { 2, 371.4f }, { 3, 399.9f } };
      float juRpm = live ? 700.0f + 800.0f * throttle : 0.0f;   // its engine: idle 700, full 1500 rpm

      turnNeedle(g_needles[0], dialAngle(JuAsi, std::size(JuAsi), kmh) - 360.0f);
      turnNeedle(g_needles[1], std::fmod(metres * 0.09f, 360.0f));
      turnNeedle(g_needles[5], dialAngle(JuRpm, std::size(JuRpm), juRpm) - 0.3f);
      turnNeedle(g_needles[9], live ? dialAngle(JuOil, std::size(JuOil), 1.8f + 0.8f * throttle) - 318.4f : 0.0f);
      turnNeedle(g_needles[10], dialAngle(JuFuel, std::size(JuFuel), 0.8f) - 317.2f);
      turnNeedle(g_needles[11], live ? dialAngle(JuTemp, std::size(JuTemp), 65.0f + 10.0f * throttle) - 180.3f : 0.0f);
    }

    if (vrOptionsPlaneIndex() == 3) {
      static const float BiAsi[][2] = { { 0, 0 }, { 100, 92.3f }, { 200, 179.3f }, { 300, 269.3f }, { 400, 360 } };
      static const float BiAlt[][2] = { { 0, -58 }, { 1000, 0 }, { 2000, 64 } };
      turnNeedle(g_needles[0], dialAngle(BiAsi, std::size(BiAsi), kmh) + 0.3f);
      turnNeedle(g_needles[1], dialAngle(BiAlt, std::size(BiAlt), metres) + 1.9f);
    }
  }


  VrPlaneInstruments vrAircraftInstruments() {
    return g_instruments;
  }


  namespace {
    struct XreGunVars {
      double* posX = nullptr; double* posY = nullptr; double* posZ = nullptr;
      double* vx = nullptr; double* vy = nullptr; double* vz = nullptr;
      double* arc = nullptr; double* barrel = nullptr; double* weapon = nullptr;
      bool tried = false;
    } g_gun;

    // the last real shot, in the aircraft's axes (right, nose, up) from the predicted muzzle, for its weapon
    struct XreShotSeen {
      bool      has = false;
      int32_t   weapon = 0;
      VrVector3 offset = { };     // the true muzzle less the predicted one
      VrVector3 way = { };        // the true way
    } g_gunSeen;

    double    g_gunLiveUntil = 0.0;   // the sight shown lately (the projectile hook only looks then)
    VrVector3 g_heliAim = { };       // where the helicopter's guns are aimed (the sight's point)
    VrVector3 g_heliBelly = { };     // where its rounds leave from
    VrVector3 g_heliRight = { 1.0f, 0.0f, 0.0f };
    bool      g_heliAimed = false;
    void*     g_heliReticle = nullptr;
    bool      g_heliReticleTried = false;
    float     g_heliReticleWait = 0.0f;
    bool      g_heliReticleHas = false;
    VrVector3 g_heliReticleAt = { };
    uint32_t  g_heliBarrel = 0;

    // 22/11 (user, the Shark: "its rounds from both miniguns, its missiles from its two pods"): model 11's minigun muzzles and missile
    // tubes in its exported frame (m: right, forward, up from its eye point; shark_bocas.py, the GLB at 4.5x), drawn as its cabin is
    // (xreModelShiftOf + xreModelSizeOf). The guns take turns; the tubes go left pod, right pod, through the four of each
    const VrVector3 SharkGuns[2]  = { { -1.3945f, -0.740f, -1.2175f }, { 2.0865f, -0.740f, -1.2115f } };
    const VrVector3 SharkTubes[8] = {
      { -1.2300f, -0.796f, -0.6985f }, { 1.9450f, -0.796f, -0.6985f }, { -1.4775f, -0.796f, -0.6985f }, { 2.1920f, -0.796f, -0.6985f },
      { -1.2300f, -0.796f, -0.4430f }, { 1.9450f, -0.796f, -0.4430f }, { -1.4775f, -0.796f, -0.4430f }, { 2.1920f, -0.796f, -0.4430f },
    };
    constexpr const char* SharkMissileModel = "Meshes" "\\" "Projectiles" "\\" "MLProjectile.NIF";   // XRE Missiles.esp's two missiles' model
    // 05/12: the personal helicopters' muzzles and tubes, the same frame (m from the exported eye; their prefabs' points / 69.99): the
    // Little Bird's two side miniguns (no pods: its missiles from the same two), the Apache's chin gun and its two rocket pods
    const VrVector3 LittleBirdGuns[2]  = { { -0.770f, 0.559f, -1.259f }, { 1.540f, 0.559f, -1.259f } };
    const VrVector3 LittleBirdTubes[8] = {
      { -0.770f, 0.559f, -1.209f }, { 1.540f, 0.559f, -1.209f }, { -0.770f, 0.559f, -1.309f }, { 1.540f, 0.559f, -1.309f },
      { -0.770f, 0.559f, -1.209f }, { 1.540f, 0.559f, -1.209f }, { -0.770f, 0.559f, -1.309f }, { 1.540f, 0.559f, -1.309f },
    };
    const VrVector3 ApacheGuns[2]  = { { 0.0f, 2.353f, -2.378f }, { 0.0f, 2.353f, -2.378f } };
    const VrVector3 ApacheTubes[8] = {
      { -2.32f, -0.481f, -1.33f }, { 2.32f, -0.481f, -1.33f }, { -2.49f, -0.481f, -1.33f }, { 2.49f, -0.481f, -1.33f },
      { -2.32f, -0.481f, -1.51f }, { 2.32f, -0.481f, -1.51f }, { -2.49f, -0.481f, -1.51f }, { 2.49f, -0.481f, -1.51f },
    };
    const VrVector3 ApacheTurret = { 0.0f, 1.099f, -1.859f };   // its 'fnvvr_gunmount' pivot
    VrVector3 g_heliGuns[2] = { };
    VrVector3 g_heliTubes[8] = { };
    bool      g_heliPointsOk = false;
    uint32_t  g_heliTube = 0;

    // A missile seen by the projectile hook before it is made, then made (vrAircraftShotMade): ours drawn from the tube onto its line
    struct HeliMissileAsk {
      bool      pending = false;
      void*     form = nullptr;
      VrVector3 tube = { }, start = { }, aim = { };
    } g_heliMissileAsk;

    struct HeliMissileShow {
      uint32_t  id = 0;
      void*     node = nullptr;
      VrVector3 tube = { }, start = { }, aim = { };
      float     age = 0.0f;
      bool      live = false;
      bool      hid = false;
    };
    HeliMissileShow g_heliMissiles[6];
    uint32_t  g_nextHeliMissile = 0;
    uint32_t  g_heliMissileLogs = 0;

    // 22/11: a drawn Shark missile done: ours hidden, the real one's model shown again if it is still there
    void heliMissileEnd(HeliMissileShow& m) {
      if (m.live && m.hid) {
        using FormByIdFn = void* (__cdecl*)(uint32_t id);
        static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
        uintptr_t round = usable && m.id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(m.id)) : 0;

        if (round && VrGameMemory::readable(round, 0x40)) {
          if (uintptr_t real3D = reference3D(round))
            xreSetFlag(real3D, false);
        }
      }

      if (m.node)
        xreSetFlag(reinterpret_cast<uintptr_t>(m.node), true);

      m.live = false;
      m.hid = false;
    }

    struct HeliShotWatch {
      bool      pending = false, watching = false;
      VrVector3 from = { }, way = { };
      int32_t   weapon = 0;
      uint32_t  id = 0;
      float     age = 0.0f;
      uintptr_t p = 0;          // 06/12: the round as made (its id may be reused: the same object required)
      uint8_t   type = 0;
    } g_heliWatch;
    uint32_t g_heliWatchFails[16] = { };   // 06/12: rounds gone before 0.45 s, per weapon (5: no more tries)

    float g_heliFall[16] = { };      // measured fall (units/s2) per weapon; < 0 = not yet
    float g_heliSpeed[16] = { };     // measured speed (units/s) per weapon
    bool  g_heliMeasured[16] = { };

    struct HeliTracer {
      void*     node = nullptr;
      VrVector3 from = { }, way = { };
      float     age = 1.0f, speed = 0.0f, fall = 0.0f;   // 05/12 guns: fall (units/s2) for our own rounds' streaks
      bool      fresh = false;
    };

    HeliTracer g_heliTracers[24];
    void gunRoundsTick(const VrVector3& eyes, float dt, bool firing);   // 05/12 guns (below)
    VrVector3 g_heliGunLine = { 0.0f, 1.0f, 0.0f };   // round 2: the gun's line (XRE's / the jet's nose)
    void gunCcip(VrVector3& point, const VrVector3& eyes, float dt);
    bool heliRocketShrinkOn();
    uint32_t   g_nextHeliTracer = 0;
    constexpr float HeliTracerLife = 0.6f;
    double    g_gunClock = 0.0;
    uint32_t  g_gunShotLogs = 0;

    struct XreGunFrame {
      VrVector3 muzzle, right, nose, up, way;
      int32_t   weapon;
    };

    // 22/11 night (log 21:56: 'its RPos stale: ... its last good place, 5.09902 m' x10 = the default, never measured; the rounds made
    // '-60.06 ahead, 66.5 up' of it every shot): the gun's last good place, on the aircraft's axes from the cockpit node, also learnt
    // from where XRE's gun made its rounds along its line (vrAircraftNoteShot); and that gun's shooter (its creature)
    VrVector3 g_gunGood = { 0.0f, 5.0f * 70.0f, -70.0f };   // right, nose, up from the cockpit node
    bool      g_gunGoodSeen = false;
    void*     g_gunShooter = nullptr;
    uint32_t  g_gunOffLine = 0, g_gunAlongLine = 0;

    bool xreGunFrame(XreGunFrame& g) {
      if (!g_gun.tried) {
        g_gun.tried = true;
        g_gun.posX = xreVariable(XreQuest, "RPosX");
        g_gun.posY = xreVariable(XreQuest, "RPosY");
        g_gun.posZ = xreVariable(XreQuest, "RPosZ");
        g_gun.vx = xreVariable(XreQuest, "WeapVX");
        g_gun.vy = xreVariable(XreQuest, "WeapVY");
        g_gun.vz = xreVariable(XreQuest, "WeapVZ");
        g_gun.arc = xreVariable(XreQuest, "WeapAimArc");
        g_gun.barrel = xreVariable(XreQuest, "WeaponBarrel");
        g_gun.weapon = xreVariable(XreQuest, "RWeapon");
        Logger::info(str::format("VR: Aircraft: helicopter sight: XRE's gun variables ", g_gun.posX && g_gun.posY && g_gun.posZ ? "RPos ok" : "RPos MISSING",
          g_gun.vx && g_gun.vy && g_gun.vz ? ", WeapV ok" : ", WeapV MISSING", g_gun.arc ? ", arc ok" : ", arc MISSING", g_gun.barrel ? ", barrel ok" : ", barrel MISSING",
          g_gun.weapon ? ", weapon ok" : ", weapon MISSING"));
      }

      if (!g_gun.posX || !g_gun.posY || !g_gun.posZ || !g_xreVars.tilt || !g_xreVars.heading)
        return false;

      constexpr float Rad = 3.14159265f / 180.0f;
      float h = float(*g_xreVars.heading) * Rad, t = float(*g_xreVars.tilt) * Rad;
      float sh = std::sin(h), ch = std::cos(h), st = std::sin(t), ct = std::cos(t);
      g.nose  = { -sh * st, ch * st, ct };
      g.right = { ch, sh, 0.0f };
      g.up    = { sh * ct, -ch * ct, st };
      float barrel = g_gun.barrel && *g_gun.barrel != 0.0 ? float(*g_gun.barrel) : 1.0f;
      VrVector3 centre = { float(*g_gun.posX), float(*g_gun.posY), float(*g_gun.posZ) + xreGlobal(XreEyeBias, 119.0f) };
      g.muzzle = centre - g.right * ((g_gun.vx ? float(*g_gun.vx) : 0.0f) * barrel) + g.nose * (g_gun.vy ? float(*g_gun.vy) : 0.0f)
               + g.up * (g_gun.vz ? float(*g_gun.vz) : 0.0f);

      // 22/11 (the log: "the muzzle 1305 m from the eyes (as read)", growing as he flew, all the models; the streaks out of sight and
      // the real rounds made there): XRE's RPos stays where the script last put it. Far from the cockpit, the muzzle is put at its last
      // good place on the aircraft's axes (or 5 m ahead and 1 m under the cockpit before one was seen)
      if (uintptr_t cockpitNode = reference3D(g_xreCockpit)) {
        VrVector3& good = g_gunGood;
        static uint32_t said = 0;
        VrVector3 at = worldTranslation(cockpitNode);
        VrVector3 off = g.muzzle - at;

        if (vrLength(off) < 30.0f * 70.0f) {
          good = VrVector3 { vrDot(off, g.right), vrDot(off, g.nose), vrDot(off, g.up) };
          g_gunGoodSeen = true;
        } else {
          if (said++ < 10)
            Logger::warn(str::format("VR: Aircraft: XRE's gun place read ", vrLength(off) / 70.0f, " m from the cockpit (its RPos stale): the muzzle put at its last good place, ",
                                     vrLength(good) / 70.0f, " m from it (", g_gunGoodSeen ? "measured: read or where its rounds were made" : "the default, not measured yet", ")"));
          g.muzzle = at + g.right * good.x + g.nose * good.y + g.up * good.z;
        }
      }
      float arc = (g_gun.arc ? float(*g_gun.arc) : 0.0f) * Rad;
      g.way = g.nose * std::cos(arc) + g.up * std::sin(arc);
      g.weapon = int32_t(xreGlobal(0x00B9F4, 0.0f) + 0.5f);   // RWeapon (a global)
      return true;
    }
  }


  namespace {
    struct HeliNeedle {
      const char* name;
      uintptr_t   node = 0;
      float       rest[9] = { };
      VrVector3   restAt = { };
    };

    HeliNeedle g_heliNeedles[] = {
      { "GaugeASI" }, { "GaugeALT" }, { "GaugeALT2" }, { "GaugeALT3" }, { "GaugeVSI" }, { "GaugeHeading" }, { "GaugeTorque" }, { "GaugeRPM" },
      { "GaugeRotorRPM" }, { "GaugeClockH" }, { "GaugeClockM" }, { "GaugeClockChrono" }, { "GaugeFuel" }, { "GaugeVolt" }, { "GaugeITT" },
      { "GaugeAttitude" }, { "GaugeAttitudePitch" },
    };
    uintptr_t g_heliNeedlesOf = 0;
    float     g_heliFlightClock = 0.0f;

    void heliTurn(HeliNeedle& n, float degrees) {
      if (!n.node)
        return;

      float a = degrees * 0.0174533f, c = std::cos(a), s = std::sin(a);
      const float y[9] = { c, 0.0f, s, 0.0f, 1.0f, 0.0f, -s, 0.0f, c };
      float m[9];

      for (uint32_t r = 0; r < 3; r++) {
        for (uint32_t k = 0; k < 3; k++)
          m[r * 3 + k] = n.rest[r * 3 + 0] * y[0 * 3 + k] + n.rest[r * 3 + 1] * y[1 * 3 + k] + n.rest[r * 3 + 2] * y[2 * 3 + k];
      }

      std::memcpy(reinterpret_cast<void*>(n.node + VrGame::ObjectLocalRotation), m, sizeof(m));
    }
  }


  void VrAircraft::heliNeedles(float dt) {
    uint32_t model = vrOptionsVertibirdModel();
    auto cabin = reinterpret_cast<uintptr_t>(g_xreShells[0].node);

    if ((model != 8 && model != 9 && model != 10 && model != 11) || !cabin)
      return;

    if (g_heliNeedlesOf != cabin) {
      g_heliNeedlesOf = cabin;
      g_heliFlightClock = 0.0f;
      uint32_t found = 0;

      for (HeliNeedle& n : g_heliNeedles) {
        n.node = vrFindGameObject(cabin, n.name, ModelDepth);

        if (n.node) {
          std::memcpy(n.rest, reinterpret_cast<const void*>(n.node + VrGame::ObjectLocalRotation), sizeof(n.rest));
          n.restAt = readField<VrVector3>(n.node, VrGame::ObjectLocalTranslation);
          found++;
        }
      }

      Logger::info(str::format("VR: Aircraft: the helicopter's gauge needles: ", found, " of ", std::size(g_heliNeedles), " found (they turn with the flight)"));
    }

    VrCabinView view;
    vertibirdPanel(view);
    bool on = g_xreRotorsOn;
    g_heliFlightClock += on ? dt : 0.0f;
    float kmh = std::max(0.0f, view.speed * 3.6f);
    float feet = std::max(0.0f, view.altitude * 3.2808f);
    float fpm = std::clamp(view.climb * 196.85f, -6000.0f, 6000.0f);
    float throttle = std::clamp(view.throttle, 0.0f, 1.0f);
    float heading = g_xreVars.heading ? float(*g_xreVars.heading) : 0.0f;
    VrVector3 eyes, right, forward, up;
    float bank = 0.0f, pitch = 0.0f;

    if (vertibirdFrame(eyes, right, forward, up)) {
      bank  = std::asin(std::clamp(-right.z, -1.0f, 1.0f)) * 57.2958f;
      pitch = std::asin(std::clamp(forward.z, -1.0f, 1.0f)) * 57.2958f;
    }

    std::time_t now = std::time(nullptr);
    std::tm local = { };
    localtime_s(&local, &now);
    float hours = float(local.tm_hour % 12) + float(local.tm_min) / 60.0f, minutes = float(local.tm_min) + float(local.tm_sec) / 60.0f;

    auto by = [] (std::initializer_list<std::array<float, 2>> marks, float value) {
      const auto* m = marks.begin();
      size_t count = marks.size();

      if (value <= m[0][0])
        return m[0][1];

      for (size_t i = 1; i < count; i++) {
        if (value <= m[i][0])
          return m[i - 1][1] + (m[i][1] - m[i - 1][1]) * (value - m[i - 1][0]) / (m[i][0] - m[i - 1][0]);
      }

      return m[count - 1][1];
    };

    HeliNeedle* g = g_heliNeedles;

    if (model == 9) {   // the Alouette II
      heliTurn(g[0], by({ { 0, 180 }, { 50, 216 }, { 100, 293 }, { 150, 376 }, { 200, 447 }, { 250, 506 } }, kmh) - 180.0f);
      heliTurn(g[4], by({ { -2500, 90 }, { -2000, 127 }, { -1000, 188 }, { -500, 226 }, { 0, 270 }, { 500, 312 }, { 1000, 351 }, { 2000, 410 }, { 2500, 450 } }, fpm) - 270.0f);
      heliTurn(g[6], by({ { 0, 208 }, { 110, 512 } }, on ? 30.0f + 60.0f * throttle : 0.0f) - 205.6f);
      float rpm = by({ { 0, 35 }, { 140, 358 } }, on ? 100.0f : 0.0f);
      heliTurn(g[7], rpm);
      heliTurn(g[8], rpm);
      heliTurn(g[11], std::fmod(g_heliFlightClock / 60.0f * 24.0f, 360.0f));
      heliTurn(g[12], by({ { 0, 270 }, { 100, 280 }, { 200, 325 }, { 300, 390 }, { 400, 415 }, { 500, 435 } }, 500.0f * std::clamp(view.fuel, 0.0f, 1.0f)) - 270.0f);
      heliTurn(g[13], by({ { 8, 0 }, { 10, 19 }, { 15, 64 }, { 20, 111 }, { 25, 156 }, { 30, 204 }, { 35, 248 } }, on ? 28.0f : 24.0f));
      heliTurn(g[14], by({ { 0, 309 }, { 200, 338 }, { 400, 367 }, { 600, 388 }, { 800, 407 } }, on ? 450.0f + 200.0f * throttle : 20.0f) - 308.6f);
      heliTurn(g[15], -std::clamp(bank, -90.0f, 90.0f));

      if (g[16].node) {
        VrVector3 at = g[16].restAt;
        at.z -= std::clamp(pitch, -20.0f, 20.0f) * 0.056f;
        std::memcpy(reinterpret_cast<void*>(g[16].node + VrGame::ObjectLocalTranslation), &at, sizeof(at));
      }
    } else if (model == 10) {   // the Trotter Fly
      heliTurn(g[0], by({ { 0, 0 }, { 250, 320 } }, kmh));
      heliTurn(g[4], by({ { -2000, 100 }, { 0, 270 }, { 2000, 440 } }, fpm) - 270.0f);
      heliTurn(g[6], by({ { 0, 210 }, { 120, 510 } }, on ? 30.0f + 60.0f * throttle : 0.0f) - 210.0f);
      heliTurn(g[7], by({ { 0, 210 }, { 3500, 510 } }, on ? 2200.0f : 0.0f) - 210.0f);
      heliTurn(g[8], by({ { 0, 210 }, { 350, 510 } }, on ? 220.0f : 0.0f) - 210.0f);
      heliTurn(g[12], by({ { 0, 240 }, { 1, 480 } }, std::clamp(view.fuel, 0.0f, 1.0f)) - 240.0f);
      heliTurn(g[15], -std::clamp(bank, -90.0f, 90.0f));

      if (g[16].node) {
        VrVector3 at = g[16].restAt;
        at.z -= std::clamp(pitch, -15.0f, 15.0f) * 0.070f;
        std::memcpy(reinterpret_cast<void*>(g[16].node + VrGame::ObjectLocalTranslation), &at, sizeof(at));
      }
    } else if (model == 11) {   // the Shark (22/11, heli_ponteiros.json "shark"): no torque, fuel, compass nor clock
      heliTurn(g[0], by({ { 0, 0 }, { 250, 320 } }, kmh));
      heliTurn(g[4], by({ { -2000, 100 }, { 0, 270 }, { 2000, 440 } }, fpm) - 270.0f);
      heliTurn(g[7], by({ { 0, 210 }, { 3500, 510 } }, on ? 2200.0f : 0.0f) - 210.0f);
      heliTurn(g[8], by({ { 0, 210 }, { 350, 510 } }, on ? 220.0f : 0.0f) - 210.0f);
      heliTurn(g[15], -std::clamp(bank, -90.0f, 90.0f));

      if (g[16].node) {   // its card r 69.7 mm behind a 52.7 mm window: 1 mm a degree, +-15
        VrVector3 at = g[16].restAt;
        at.z -= std::clamp(pitch, -15.0f, 15.0f) * 0.070f;
        std::memcpy(reinterpret_cast<void*>(g[16].node + VrGame::ObjectLocalTranslation), &at, sizeof(at));
      }
    } else if (model == 8) {   // the Gazelle (05/12: not the personal 12/13, their instruments are painted)
      heliTurn(g[0], by({ { 0, 0 }, { 40, 12 }, { 60, 39 }, { 80, 72 }, { 100, 109 }, { 120, 141 }, { 140, 174 }, { 160, 220 }, { 180, 259 }, { 200, 302 }, { 220, 338 } }, kmh));
      heliTurn(g[4], by({ { -6000, 90 }, { -4000, 145 }, { -2000, 194 }, { -1000, 222 }, { 0, 270 }, { 1000, 318 }, { 2000, 346 }, { 4000, 395 }, { 6000, 450 } }, fpm) - 270.0f);
    }

    heliTurn(g[1], std::fmod(feet * 0.36f, 360.0f));
    heliTurn(g[2], std::fmod(feet * 0.036f, 360.0f));
    heliTurn(g[3], std::fmod(feet * 0.0036f, 360.0f));
    heliTurn(g[5], -heading);
    heliTurn(g[9], hours * 30.0f);
    heliTurn(g[10], minutes * 6.0f);
  }


  // 05/12 jet build B (the user: "their JET, with all the physics"; the game's texts: "a minigun and a secondary missile weapon; lock onto
  // an enemy vehicle and the secondary fires guided missiles, no lock: rocket pods"): the personal jet's (model 14) weapons, on our own
  // rounds as the helicopters' (the heli arms' machinery): its gun from the NIF's 'fnvvr_pt_gun' along the nose, its two wing rails for
  // the missiles. Numbers READ from its WeaponData (Jet_Minigun_data: 1200 a minute, 60 a load, 2 s reload, 960 m/s; the missile
  // launchers: 120 a minute = 0.5 s apart, 2 a load, 7 s reload, 200 m/s; the lock's 20 / 500 m read as its cone and reach) ON FNV's
  // weapons (the .50 anti-materiel rifle's round for the gun, the missile launcher's for the rockets: their damage FNV's). A lock: an actor
  // inside 20 degrees of the nose within 600 m, held 1 s (CONTACT, then LOCK); with it the missiles are OURS (drawn, flown to it at
  // 200 m/s turning up to 90 deg/s) and end in FNV's MissileExplosion placed at it (5 m while ours fly); without it the rockets go straight
  namespace {

    const HeliGun JetGun      = { "CANHAO", 2, 1200.0f, 0.0f, 0.0f, 0.0f, 60, 2.0f, 1 };   // read: 1200 rpm, 60 a load, 2 s
    const HeliGun JetMissiles = { "MISSEIS", 1, 120.0f, 0.0f, 0.0f, 0.0f, 2, 7.0f, 2 };    // read: 120 rpm, 2 a load, 7 s
    constexpr float JetLockCone = 20.0f, JetLockReach = 600.0f, JetLockHold = 1.0f;       // degrees, m, s
    constexpr float JetMissileSpeed = 200.0f, JetMissileTurn = 90.0f, JetMissileLife = 8.0f;
    constexpr const char* JetMissileModel = "Meshes" "\\" "XRocket" "\\" "FNVVR" "\\" "MissilJatoVTOL.nif";

    struct JetLock {
      uint32_t  id = 0;          // the actor's form ID
      float     held = 0.0f;
      int       state = 0;       // 0 none, 1 contact (held), 2 locked
      VrVector3 at = { };        // its chest
      float     wait = 0.0f;
    } g_jetLock;

    struct JetMissile {
      bool      live = false;
      VrVector3 pos = { }, vel = { };   // units, units/s
      uint32_t  target = 0;
      VrVector3 lastAt = { };
      bool      hasLast = false;
      float     age = 0.0f;
      void*     node = nullptr;
    } g_jetMissiles[4];

    uint32_t g_jetMissileNext = 0, g_jetLogs = 0;
    VrVector3 g_jetNose = { 0.0f, 1.0f, 0.0f };   // its gun's line (the nose), for the HUD
    void*    g_jetBoom = nullptr;
    bool     g_jetBoomTried = false;

    const char* const JetSoundDir = "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\";

    // a stored actor still the game's (its form ID gives it back), alive, and its chest
    uintptr_t jetActor(uint32_t id, VrVector3* chest) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      uintptr_t a = usable && id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id)) : 0;

      if (!a || !VrGameMemory::readable(a + VrGame::ActorLifeState, 4))
        return 0;

      const uint8_t type = readField<uint8_t>(a, VrGame::FormType);
      const uint32_t life = readField<uint32_t>(a, VrGame::ActorLifeState);

      if ((type != 59 && type != 60) || (life != 0 && life != 3 && life != 5 && life != 6))
        return 0;

      if (chest)
        *chest = readField<VrVector3>(a, VrGame::RefLocation) + VrVector3 { 0.0f, 0.0f, 1.0f * VrGameUnitsPerMetre };

      return a;
    }

    // the jet's gun place and way (as XRE's gun frame for the helicopters): its NIF's gun point, along the nose
    bool jetGunFrame(const VrVector3& eyes, const VrVector3& r, const VrVector3& f, const VrVector3& up, XreGunFrame& g) {
      VrVector3 p;

      if (!vrJetPoint("fnvvr_pt_gun", p))
        return false;

      const VrVector3 o = xreModelShiftOf(VrJetModel) + p * xreModelSizeOf(VrJetModel);
      g.muzzle = eyes + r * o.x + f * o.y + up * o.z;
      g.right = r;
      g.nose = f;
      g.up = up;
      g.way = f;
      g.weapon = 2;
      g_jetNose = f;
      return true;
    }

    // the drawn points: the gun (both 'guns'), the rails alternating (the 8 'tubes'), the flares from its belly's point
    void jetPoints(const VrVector3& eyes, const VrVector3& r, const VrVector3& f, const VrVector3& up) {
      const VrVector3 shift = xreModelShiftOf(VrJetModel);
      const float size = xreModelSizeOf(VrJetModel);
      auto at = [&] (const char* name, VrVector3& out) {
        VrVector3 p;

        if (!vrJetPoint(name, p))
          return false;

        const VrVector3 o = shift + p * size;
        out = eyes + r * o.x + f * o.y + up * o.z;
        return true;
      };
      VrVector3 gun, railL, railR, flare;

      if (!at("fnvvr_pt_gun", gun) || !at("fnvvr_pt_rail_l", railL) || !at("fnvvr_pt_rail_r", railR)) {
        g_heliPointsOk = false;
        return;
      }

      g_heliGuns[0] = g_heliGuns[1] = gun;

      for (uint32_t i = 0; i < 8; i++)
        g_heliTubes[i] = (i & 1) ? railR : railL;

      g_heliBelly = at("fnvvr_pt_flare", flare) ? flare : eyes - up * (1.5f * VrGameUnitsPerMetre);
      g_heliRight = r;
      g_heliPointsOk = true;
    }

    // the lock: 10 times a second, with the missiles chosen; the actor nearest the nose inside its cone, held a second
    void jetLockTick(const VrVector3& eyes, const VrVector3& f, bool missiles, float dt) {
      const float u = VrGameUnitsPerMetre;
      const int was = g_jetLock.state;

      if (!missiles) {
        g_jetLock = JetLock { };
      } else {
        g_jetLock.wait -= dt;

        if (g_jetLock.wait <= 0.0f) {
          g_jetLock.wait = 0.1f;
          auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
          const uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
          const uintptr_t self = player();
          uint32_t best = 0;
          float bestCos = std::cos(JetLockCone * 0.0174533f);
          VrVector3 bestAt = { };

          for (uint32_t i = 0; actors && end <= 4096 && i < end; i++) {
            const uintptr_t a = actors[i];

            if (!a || a == self || !VrGameMemory::readable(a + 0x190, 4))
              continue;

            const uint8_t type = readField<uint8_t>(a, VrGame::FormType);
            const uint32_t life = readField<uint32_t>(a, VrGame::ActorLifeState);

            if ((type != 59 && type != 60) || (life != 0 && life != 3) || readField<uint8_t>(a, 0x18D) != 0)   // alive; not a teammate (+0x18D)
              continue;

            const VrVector3 at = readField<VrVector3>(a, VrGame::RefLocation) + VrVector3 { 0.0f, 0.0f, 1.0f * u };
            const VrVector3 d = at - eyes;
            const float dist = vrLength(d);

            if (dist < 5.0f * u || dist > JetLockReach * u)
              continue;

            const float c = vrDot(d * (1.0f / dist), f);

            if (c > bestCos) {
              bestCos = c;
              best = readField<uint32_t>(a, VrGame::FormId);
              bestAt = at;
            }
          }

          if (best && best == g_jetLock.id) {
            g_jetLock.held += 0.1f;
          } else {
            g_jetLock.id = best;
            g_jetLock.held = 0.0f;
          }

          g_jetLock.at = bestAt;
          g_jetLock.state = !best ? 0 : g_jetLock.held >= JetLockHold ? 2 : 1;
        }
      }

      // its sounds: the seeker's tone while it holds one, the lock's (and a bleep) when locked
      const bool tone = missiles && g_jetLock.state == 1, locked = missiles && g_jetLock.state == 2;
      vrAudioLoop(32, (std::string(JetSoundDir) + (locked ? "arma_stinger_lock_loopinwwise2.wav" : "arma_stinger_lock_loop1.wav")).c_str(), tone || locked, -8.0f, 1.0f);

      if (g_jetLock.state != was) {
        if (g_jetLock.state == 2)
          vrAudioOnce(33, (std::string(JetSoundDir) + "arma_stinger_lock_bleep.wav").c_str(), -4.0f, 1.0f);

        if (g_jetLogs < 60 && ++g_jetLogs)
          Logger::info(str::format("VR: Jet weapons: lock ", g_jetLock.state == 2 ? "LOCKED on " : g_jetLock.state == 1 ? "CONTACT " : "lost",
            g_jetLock.state ? str::format(std::hex, g_jetLock.id, std::dec, " at ", vrLength(g_jetLock.at - eyes) / u, " m") : std::string()));
      }
    }

    // a guided missile from a rail (the lock held): ours, drawn, flown to the target
    bool jetMissileLaunch(uint32_t index) {
      if (g_jetLock.state != 2 || !g_heliPointsOk)
        return false;

      JetMissile& m = g_jetMissiles[g_jetMissileNext++ % 4];

      if (m.node) {
        xreTakeOff(m.node);
        vrNodeAssign(&m.node, nullptr);
      }

      m = JetMissile { };
      m.live = true;
      m.pos = g_heliTubes[index & 1];
      m.vel = xreUnit(g_jetLock.at - m.pos, { 0.0f, 1.0f, 0.0f }) * (JetMissileSpeed * VrGameUnitsPerMetre);
      m.target = g_jetLock.id;

      if (g_jetLogs < 60 && ++g_jetLogs)
        Logger::info(str::format("VR: Jet weapons: guided missile from the ", (index & 1) ? "right" : "left", " rail at ", std::hex, m.target, std::dec, ", ",
          vrLength(g_jetLock.at - m.pos) / VrGameUnitsPerMetre, " m"));

      return true;
    }

    // its end: FNV's MissileExplosion placed at the target (5 m, our rockets' window), on the game's loop
    void jetMissileBoom(JetMissile& m, const char* why) {
      if (!g_jetBoomTried) {
        g_jetBoomTried = true;
        g_jetBoom = vrNvseCompile("ref rWho\nref rE\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
                                  "let rE := GetFormFromMod \"FalloutNV.esm\" \"5F9CD\"\nrWho.PlaceAtMe rE 1\nEnd\n");
        Logger::info(g_jetBoom ? "VR: Jet weapons: the missiles' explosion script ready (MissileExplosion placed at the target)"
                               : "VR: Jet weapons: the missiles' explosion script did NOT compile");
      }

      if (uintptr_t ex = heliRocketShrinkOn() ? heliMissileExplosion() : 0) {   // 05/12 guns: only with d3d9.vrHeliRocketBlast; the game's 5 m while ours fly (as the rockets', heliBlastTick puts it back)
        const float damage = readField<float>(ex, ExplosionDamage), radius = readField<float>(ex, ExplosionRadius);

        if (!g_heliBlastSet && damage == 200.0f && radius == 1000.0f) {
          g_heliBlastWas = radius;
          const float want = g_heliRocketRadius * VrGameUnitsPerMetre;
          std::memcpy(reinterpret_cast<void*>(ex + ExplosionRadius), &want, sizeof(want));
          g_heliBlastSet = true;
        }

        if (g_heliBlastSet)
          g_heliBlastUntil = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + 3.0;
      }

      const uint32_t id = m.target;
      void* script = g_jetBoom;

      if (script && jetActor(id, nullptr)) {
        vrNvseRunOnMainLoop([script, id] {
          if (uintptr_t a = jetActor(id, nullptr))
            vrNvseRunRefNumbers(script, reinterpret_cast<void*>(a), 0.0f, 0.0f, 0.0f);
        }, "the jet's missile");
      }

      if (g_jetLogs < 60 && ++g_jetLogs)
        Logger::info(str::format("VR: Jet weapons: guided missile ended (", why, ") after ", m.age, " s"));

      m.live = false;

      if (m.node)
        xreSetFlag(reinterpret_cast<uintptr_t>(m.node), true);
    }

    // each frame (with the tracers, hung on the cockpit's 3D): fly and draw our guided missiles
    void jetMissilesTick(uintptr_t parent, const float* R, const VrVector3& T, float S, float dt) {
      const float u = VrGameUnitsPerMetre;

      for (JetMissile& m : g_jetMissiles) {
        if (!m.live)
          continue;

        m.age += dt;
        VrVector3 at;

        if (!jetActor(m.target, &at)) {
          if (m.age > 1.0f) {
            jetMissileBoom(m, "target gone");
            continue;
          }

          at = m.pos + m.vel;
        }

        // its lead from the target's own speed, turned toward it at most this fast
        const VrVector3 tv = m.hasLast && dt > 1e-4f ? (at - m.lastAt) * (1.0f / dt) : VrVector3 { };
        m.lastAt = at;
        m.hasLast = true;
        const float speed = JetMissileSpeed * u;
        const float tgo = vrLength(at - m.pos) / speed;
        const VrVector3 want = xreUnit(at + tv * tgo - m.pos, m.vel);
        const VrVector3 now = xreUnit(m.vel, want);
        const float angle = std::acos(std::clamp(vrDot(now, want), -1.0f, 1.0f)), most = JetMissileTurn * 0.0174533f * dt;
        const VrVector3 axis = xreCross(now, want);
        const VrVector3 way = angle > 1e-4f && vrLength(axis) > 1e-6f ? xreRotate(now, axis, std::min(angle, most)) : now;
        const VrVector3 before = m.pos;
        m.vel = way * speed;
        m.pos = m.pos + m.vel * dt;
        const float dist = vrLength(at - m.pos);

        // the hit: within 3 m, or past its nearest
        if (dist < 3.0f * u || (vrDot(at - before, way) > 0.0f && vrDot(at - m.pos, way) < 0.0f && dist < 10.0f * u)) {
          jetMissileBoom(m, "hit");
          continue;
        }

        if (m.age > JetMissileLife) {
          jetMissileBoom(m, "out of fuel");
          continue;
        }

        if (!m.node) {
          if (void* copy = xreCloneModel(JetMissileModel))
            vrNodeAssign(&m.node, copy);
        }

        if (!m.node)
          continue;

        auto node = reinterpret_cast<uintptr_t>(m.node);

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != parent) {
          xreTakeOff(m.node);

          if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
            uintptr_t none = 0;
            std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
          }

          vrCrashTrace("attach node", "vr_aircraft.cpp jet missile");
          xreMethod<AttachFn>(reinterpret_cast<void*>(parent), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(parent), m.node, 1);
          holdParent(m.node, parent);

          if (readField<uintptr_t>(node, VrGame::ObjectParent) != parent)
            continue;
        }

        VrVector3 side = { way.y, -way.x, 0.0f };
        const float sl = vrLength(side);
        side = sl > 1e-4f ? side * (1.0f / sl) : VrVector3 { 1.0f, 0.0f, 0.0f };
        const VrVector3 lift = { side.y * way.z - side.z * way.y, side.z * way.x - side.x * way.z, side.x * way.y - side.y * way.x };
        const VrVector3 axes[3] = { side, way, lift };
        float local[9];

        for (uint32_t row = 0; row < 3; row++) {
          for (uint32_t col = 0; col < 3; col++)
            local[row * 3 + col] = R[0 * 3 + row] * (&axes[col].x)[0] + R[1 * 3 + row] * (&axes[col].x)[1] + R[2 * 3 + row] * (&axes[col].x)[2];
        }

        const VrVector3 d = m.pos - T;
        const VrVector3 p = { (R[0] * d.x + R[3] * d.y + R[6] * d.z) / S, (R[1] * d.x + R[4] * d.y + R[7] * d.z) / S, (R[2] * d.x + R[5] * d.y + R[8] * d.z) / S };
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), local, sizeof(local));
        xreSetFlag(node, false);
        xrePlace(node, p, 1.0f / S);
      }
    }
  }


  // 05/12 jet B: the engines' sounds of the personal aircraft (the game's banks, converted): the helicopters' rotor and engine, the jet's
  // idle / slow / fast blend by its speed and its hover's loop; XRE's blades silent while ours play (the renderer's voices 0/1)
  // 05/12 C (log 052225: the jet's three engine loops read in ONE frame, 9.6 + 8.6 + 10.4 ms = the 31.7 ms hitch at boarding; its weapons'
  // files 4-7 ms each at their first shot; user: "o jato ainda ta sem ... som do jato"): every sound of the aircraft read ahead, one file
  // every third frame on a silent voice (39) from boarding, the engines' loops started once theirs are read; the jet's mix louder and fuller
  // (idle, the hover's roar with the nozzles' pose, slow and fast flight by speed from 0 / 30 m/s, the afterburner's sweetener), its
  // start-up and shut-down
  namespace {
    const char* const JetWarm[] = {
      "veic_f35_idle_cockpit", "veic_interior_vtol_speed_loopvtol", "veic_f35_min_speed", "veic_f35_high_speed",
      "veic_startup_cockpit", "veic_shutdown_cockpit", "veic_vtl_engine_start000", "veic_vtl_engine_start001", "veic_sf_ds_machine_airlock_close_01",
      "veic_sf_ds_machine_airlock_close_01_01", "veic_sf_ds_machine_airlock_close_01_02", "arma_m61_vulcan_cockpit_start", "arma_m61_vulcan_cockpit_loop",
      "arma_m61_vulcan_cockpit_end", "arma_lightrocket_cpt_1", "arma_lightrocket_cpt_2", "arma_lightrocket_cpt_3", "arma_lightrocket_cpt_4",
      "arma_stinger_lock_loop1", "arma_stinger_lock_loopinwwise2", "arma_stinger_lock_bleep", "arma_mech_start_200ms_001", "arma_tankshell_end_300ms_001",
      "arma_vehmil_tank_mechanics_handling_noise_met", "veic_sub_sonic_sweetener_01", "veic_ejection_seat_000",
    };
    const char* const HeliWarm[] = {
      "lb_rotor", "lb_engine", "lb_rotor_back", "ah_rotor", "ah_engine", "ah_rotor_back", "lb_minigun_start", "lb_minigun_loop", "lb_minigun_stop",
      "ah_cannon_start", "ah_cannon_loop", "ah_cannon_stop", "ah_rocket_1", "ah_rocket_2", "ah_rocket_3", "ah_rocket_4", "ah_reload_start", "ah_reload_end",
      "flares_online", "alarm",
    };
    uint32_t g_warmModel = 0, g_warmNext = 0, g_warmFrame = 0;
    bool     g_engineWas = false, g_boostWas = false;
    double   g_warmStart = 0.0;

    // 05/12 HUD round (the performance agent's vrAudioPreload, 827cd6d0ddf3): the aircraft's whole sound set asked of the audio worker as
    // soon as it is chosen (read off the game's thread); the voices start when their files are in (the device's own rule). Was: one file
    // every third frame on a silent voice, read on the game's thread
    uint32_t g_preModel = 0;

    void soundsPreload(uint32_t model) {
      if (model == g_preModel)
        return;

      g_preModel = model;
      const bool jet = vrJetIs(model);
      const uint32_t count = jet ? uint32_t(std::size(JetWarm)) : uint32_t(std::size(HeliWarm));

      for (uint32_t i = 0; i < count; i++)
        vrAudioPreload((std::string(jet ? JetSoundDir : "Data\\Sound\\fx\\FNVVR\\HeliPessoal\\") + (jet ? JetWarm[i] : HeliWarm[i]) + ".wav").c_str());

      Logger::info(str::format("VR: Audio: model ", model, "'s ", count, " sounds asked of the audio worker ahead (vrAudioPreload)"));
    }

    bool soundsWarm(uint32_t model) {
      soundsPreload(model);
      (void) g_warmNext;
      (void) g_warmFrame;
      (void) g_warmStart;
      return true;
    }
  }

  bool vrAircraftEngineSound(bool on, float power, float dt) {
    (void) dt;
    const uint32_t model = vrOptionsVertibirdModel();
    const bool personal = on && g_heliSounds && (model == 12 || model == 13 || vrJetIs(model));
    static uint32_t said = 0;
    static uint32_t saidModel = 0;
    const std::string heli = "Data\\Sound\\fx\\FNVVR\\HeliPessoal\\", jet = JetSoundDir;
    power = std::clamp(power, 0.0f, 1.0f);

    if (!personal) {
      for (uint32_t v = 21; v <= 24; v++)
        vrAudioLoop(v, "", false, 0.0f, 1.0f);

      if (g_engineWas && vrJetIs(model) && g_heliSounds)
        vrAudioOnce(29, (jet + "veic_shutdown_cockpit.wav").c_str(), -2.0f, 1.0f);

      if (g_engineWas)
        Logger::info(str::format("VR: Audio: model ", model, "'s engines off"));

      g_engineWas = false;
      g_warmModel = 0;
      return false;
    }

    if (said < 6 && saidModel != model && ++said) {
      saidModel = model;
      Logger::info(str::format("VR: Audio: model ", model, "'s own engine sounds (the game's, converted) instead of XRE's blades"));
    }

    // the engines' loops once their files are read (a fraction of a second after boarding); XRE's blades kept silent meanwhile
    if (!soundsWarm(model))
      return true;

    if (!g_engineWas) {
      g_engineWas = true;
      Logger::info(str::format("VR: Audio: model ", model, "'s engines started"));

      if (vrJetIs(model))
        vrAudioOnce(29, (jet + "veic_startup_cockpit.wav").c_str(), -1.0f, 1.0f);
    }

    if (vrJetIs(model)) {
      const VrJetState s = vrJetState();
      const float hover = std::clamp(s.vtolShare, 0.0f, 1.0f);
      const float slow = std::clamp(s.speed / 40.0f, 0.0f, 1.0f), fast = std::clamp((s.speed - 30.0f) / 50.0f, 0.0f, 1.0f);
      const float spool = s.vtol ? 0.55f + 0.45f * power : s.throttle;   // the engine's own speed: the hover's thrust, or the throttle
      auto db = [] (float share) { return share > 0.02f ? 20.0f * std::log10(share) : -60.0f; };
      vrAudioLoop(21, (jet + "veic_f35_idle_cockpit.wav").c_str(), true, -3.0f, 0.85f + 0.3f * spool);
      vrAudioLoop(24, (jet + "veic_interior_vtol_speed_loopvtol.wav").c_str(), hover > 0.05f, db(hover) + 0.0f, 0.9f + 0.2f * spool);
      vrAudioLoop(22, (jet + "veic_f35_min_speed.wav").c_str(), slow > 0.05f || !s.vtol, db(std::max(slow, s.vtol ? 0.0f : 0.4f) * (1.0f - 0.5f * fast)), 0.9f + 0.15f * spool);
      vrAudioLoop(23, (jet + "veic_f35_high_speed.wav").c_str(), fast > 0.02f, db(fast) + 1.0f + (s.boost ? 3.0f : 0.0f), 0.95f + 0.1f * spool + (s.boost ? 0.08f : 0.0f));

      if (s.boost && !g_boostWas)
        vrAudioOnce(28, (jet + "veic_sub_sonic_sweetener_01.wav").c_str(), 0.0f, 1.0f);

      g_boostWas = s.boost;
      return true;
    }

    const bool ah = model == 13;
    vrAudioLoop(21, (heli + (ah ? "ah_rotor.wav" : "lb_rotor.wav")).c_str(), true, -6.0f + 4.0f * power, 0.94f + 0.12f * power);
    vrAudioLoop(22, (heli + (ah ? "ah_engine.wav" : "lb_engine.wav")).c_str(), true, -10.0f + 6.0f * power, 0.9f + 0.2f * power);
    vrAudioLoop(23, (heli + (ah ? "ah_rotor_back.wav" : "lb_rotor_back.wav")).c_str(), true, -12.0f + 4.0f * power, 0.95f + 0.1f * power);
    vrAudioLoop(24, "", false, 0.0f, 1.0f);
    return true;
  }


  bool VrAircraft::vertibirdGunPoint(VrVector3& point, float dt) {
    XreGunFrame g;
    g_gunClock += dt;

    // 05/12 jet B: the jet's gun is its own (the NIF's gun point along the nose), not XRE's
    const bool jetGun = vrJetIs(vrOptionsVertibirdModel());

    if (m_kind != Kind::Vertibird || !m_piloting || vrOptionsVertibirdModel() < 8 || (!g_xreVars.tilt && !xreFindVariables()) || (!jetGun && !xreGunFrame(g)))
      return false;

    if (jetGun) {
      VrVector3 je, jr, jf, ju;

      if (!vertibirdFrame(je, jr, jf, ju) || !jetGunFrame(je, jr, jf, ju, g))
        return false;
    }

    g_gunLiveUntil = jetGun ? 0.0 : g_gunClock + 1.0;   // 05/12 jet B: XRE's gun's rounds not looked for in the jet
    VrVector3 muzzle = g.muzzle, way = g.way;
    g_heliGunLine = way;   // 05/12 guns round 2

    // 05/12 C (the performance agent's ask: the cameras measured): every 5 s the eyes' view and the head against the drawn airframe
    {
      static double viewAt = 0.0;
      VrVector3 ae, ar, af, au;

      if (g_gunClock >= viewAt && vertibirdFrame(ae, ar, af, au)) {
        viewAt = g_gunClock + 5.0;
        auto angles = [&] (const VrVector3& f, const VrVector3& up, bool hasUp) {
          const float yaw = std::atan2(vrDot(f, ar), vrDot(f, af)) * 57.29578f, pitch = std::asin(std::clamp(vrDot(f, au), -1.0f, 1.0f)) * 57.29578f;
          float roll = 0.0f;

          if (hasUp) {
            const VrVector3 r0 = xreUnit(xreCross(f, au), ar), u0 = xreCross(r0, f);
            roll = std::atan2(vrDot(up, r0), vrDot(up, u0)) * 57.29578f;
          }

          return str::format("yaw ", int(yaw * 10.0f) / 10.0f, " pitch ", int(pitch * 10.0f) / 10.0f, hasUp ? str::format(" roll ", int(roll * 10.0f) / 10.0f) : std::string());
        };
        Logger::info(str::format("VR: Aircraft view (model ", vrOptionsVertibirdModel(), ", ", m_vertibirdChaseOn ? "third person" : "cockpit", "): the eyes' view against the airframe ",
          angles(m_pose.forward, m_pose.up, true), g_heliHeadFrames > 0 ? str::format("; the head ", angles(g_heliHeadFwd, au, false)) : std::string(),
          " (degrees: yaw + right, pitch + up, roll + its top to the right; the airframe's nose ", int(std::asin(std::clamp(af.z, -1.0f, 1.0f)) * 573.0f) / 10.0f,
          " up, its bank ", int(std::asin(std::clamp(-ar.z, -1.0f, 1.0f)) * 573.0f) / 10.0f, " right wing down; a MARK's body numbers are on level axes)"));
      }
    }
    g_heliXreMuzzle = muzzle;   // 05/12 B2: our own rounds leave from here (clear of XRE's unseen Vertibird)
    g_heliXreMuzzleKnown = true;
    heliNeedles(dt);
    gunRoundsTick(m_pose.position, dt, steadyNow() - g_heliOwnShotAt < 0.3);   // 05/12 guns: our own rounds flown and swept

    // the streaks, hung on the cockpit's 3D and placed in the world each frame
    if (uintptr_t parent = reference3D(g_xreCockpit)) {
      float R[9];
      std::memcpy(R, reinterpret_cast<const void*>(parent + VrGame::ObjectWorldRotation), sizeof(R));
      VrVector3 T = readField<VrVector3>(parent, VrGame::ObjectWorldTranslation);
      float S = readField<float>(parent, VrGame::ObjectWorldScale);
      S = S > 1e-3f ? S : 1.0f;

      for (HeliTracer& t : g_heliTracers) {
        if (t.fresh && !t.node) {
          if (void* copy = xreCloneModel("Meshes" "\\" "XRocket" "\\" "FNVVR" "\\" "vb_tracer.nif"))
            vrNodeAssign(&t.node, copy);
        }

        if (!t.node)
          continue;

        auto node = reinterpret_cast<uintptr_t>(t.node);

        if (!t.fresh)
          t.age += dt;

        t.fresh = false;

        if (t.age > HeliTracerLife) {
          xreSetFlag(node, true);
          continue;
        }

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != parent) {
          xreTakeOff(t.node);

          if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
            uintptr_t none = 0;
            std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
          }

          vrCrashTrace("attach node", "vr_aircraft.cpp heli tracer");
          xreMethod<AttachFn>(reinterpret_cast<void*>(parent), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(parent), t.node, 1);
          holdParent(t.node, parent);

          if (readField<uintptr_t>(node, VrGame::ObjectParent) != parent)
            continue;
        }

        VrVector3 w = t.way;
        VrVector3 side = { w.y, -w.x, 0.0f };
        float sl = vrLength(side);
        side = sl > 1e-4f ? side * (1.0f / sl) : VrVector3 { 1.0f, 0.0f, 0.0f };
        VrVector3 lift = { side.y * w.z - side.z * w.y, side.z * w.x - side.x * w.z, side.x * w.y - side.y * w.x };
        const VrVector3 axes[3] = { side, w, lift };
        float local[9];

        for (uint32_t row = 0; row < 3; row++) {
          for (uint32_t col = 0; col < 3; col++)
            local[row * 3 + col] = R[0 * 3 + row] * (&axes[col].x)[0] + R[1 * 3 + row] * (&axes[col].x)[1] + R[2 * 3 + row] * (&axes[col].x)[2];
        }

        VrVector3 head = t.from + w * (t.speed * t.age);
        head.z -= 0.5f * t.fall * t.age * t.age;   // 05/12 guns: on its fall
        VrVector3 d = head - T;
        VrVector3 at = { (R[0] * d.x + R[3] * d.y + R[6] * d.z) / S, (R[1] * d.x + R[4] * d.y + R[7] * d.z) / S, (R[2] * d.x + R[5] * d.y + R[8] * d.z) / S };
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), local, sizeof(local));
        xreSetFlag(node, false);
        xrePlace(node, at, 1.0f / S);
      }

      // 22/11: the Shark's missiles: ours from the tube onto the real one's line as it flies (all the tube's offset at its start, none
      // at the sight's point), the real one's model hidden until it is 97 % of the way there or gone
      for (HeliMissileShow& m : g_heliMissiles) {
        if (!m.live)
          continue;

        m.age += dt;
        using FormByIdFn = void* (__cdecl*)(uint32_t id);
        static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
        uintptr_t round = usable ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(m.id)) : 0;

        if (!round || !VrGameMemory::readable(round, 0x40) || m.age > 20.0f) {
          heliMissileEnd(m);
          continue;
        }

        VrVector3 real = readField<VrVector3>(round, VrGame::RefLocation);
        float total = std::max(vrLength(m.aim - m.start), 1.0f);
        float p = std::clamp(vrLength(real - m.start) / total, 0.0f, 1.0f);

        if (p >= 0.97f) {
          heliMissileEnd(m);
          continue;
        }

        if (uintptr_t real3D = reference3D(round)) {
          xreSetFlag(real3D, true);

          if (!m.hid && g_heliMissileLogs < 14 && ++g_heliMissileLogs)
            Logger::info("VR: Aircraft: the Shark's missile: the real one's model hidden while ours flies from the tube");

          m.hid = true;
        }

        if (!m.node) {
          if (void* copy = xreCloneModel(SharkMissileModel))
            vrNodeAssign(&m.node, copy);
        }

        if (!m.node)
          continue;

        auto node = reinterpret_cast<uintptr_t>(m.node);

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != parent) {
          xreTakeOff(m.node);

          if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
            uintptr_t none = 0;
            std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
          }

          vrCrashTrace("attach node", "vr_aircraft.cpp shark missile");
          xreMethod<AttachFn>(reinterpret_cast<void*>(parent), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(parent), m.node, 1);
          holdParent(m.node, parent);

          if (readField<uintptr_t>(node, VrGame::ObjectParent) != parent)
            continue;
        }

        VrVector3 w = m.aim - m.start;
        float wl = vrLength(w);
        w = wl > 1.0f ? w * (1.0f / wl) : VrVector3 { 0.0f, 1.0f, 0.0f };
        VrVector3 side = { w.y, -w.x, 0.0f };
        float sl = vrLength(side);
        side = sl > 1e-4f ? side * (1.0f / sl) : VrVector3 { 1.0f, 0.0f, 0.0f };
        VrVector3 lift = { side.y * w.z - side.z * w.y, side.z * w.x - side.x * w.z, side.x * w.y - side.y * w.x };
        const VrVector3 axes[3] = { side, w, lift };
        float local[9];

        for (uint32_t row = 0; row < 3; row++) {
          for (uint32_t col = 0; col < 3; col++)
            local[row * 3 + col] = R[0 * 3 + row] * (&axes[col].x)[0] + R[1 * 3 + row] * (&axes[col].x)[1] + R[2 * 3 + row] * (&axes[col].x)[2];
        }

        VrVector3 d = real + (m.tube - m.start) * (1.0f - p) - T;
        VrVector3 at = { (R[0] * d.x + R[3] * d.y + R[6] * d.z) / S, (R[1] * d.x + R[4] * d.y + R[7] * d.z) / S, (R[2] * d.x + R[5] * d.y + R[8] * d.z) / S };
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), local, sizeof(local));
        xreSetFlag(node, false);
        xrePlace(node, at, 1.0f / S);
      }

      jetMissilesTick(parent, R, T, S, dt);   // 05/12 jet B: our guided missiles
    }
    static double sayAt = 0.0;

    if (g_gunClock >= sayAt) {
      sayAt = g_gunClock + 5.0;
      VrVector3 eye = m_pose.position;
      VrVector3 to = muzzle + way * 1000.0f - eye;
      float length = vrLength(to);
      Logger::info(str::format("VR: Aircraft: helicopter sight up: weapon ", g.weapon, ", the gun's line ", int(std::acos(std::clamp(vrDot(to * (1.0f / std::max(length, 1.0f)), m_pose.forward), -1.0f, 1.0f)) * 57.3f),
                               " degrees from the look, the muzzle ", vrLength(muzzle - eye) / VrGameUnitsPerMetre, " m from the eyes", g_gunSeen.has ? " (as the last shot)" : " (as read)"));
      // 22/11 night: what the sight follows, against what is drawn
      VrVector3 de, dr, df, du;
      bool drawn = vertibirdFrame(de, dr, df, du);
      Logger::info(str::format("VR: Aircraft: helicopter sight diag: the gun's line ", drawn ? int(std::acos(std::clamp(vrDot(way, df), -1.0f, 1.0f)) * 57.3f) : -1,
                               " degrees from the DRAWN nose; XRE's tilt ", g_xreVars.tilt ? float(*g_xreVars.tilt) : -1.0f, ", heading ", g_xreVars.heading ? float(*g_xreVars.heading) : -1.0f,
                               ", arc ", g_gun.arc ? float(*g_gun.arc) : 0.0f, "; ", m_vertibirdChaseOn ? "third person" : "cockpit", ", free flight ", m_free ? 1 : 0,
                               "; its place ", g_gunGoodSeen ? "measured" : "the default", "; rounds along its line ", g_gunAlongLine, ", of its shooter off it (turned too) ", g_gunOffLine,
                               "; the sight's point ", g_heliReticleHas ? "where the ray met" : "300 m along the line"));
    }

    // the game's ray along XRE's gun line (the player's camera, which XRE turns to it), 20 times a second
    g_heliReticleWait -= dt;

    if (!jetGun && g_heliReticleWait <= 0.0f) {
      g_heliReticleWait = 0.0f;   // 21/11: every frame (was 0.05 s: the sight stepped)

      if (!g_heliReticleTried) {
        g_heliReticleTried = true;
        g_heliReticle = vrNvseCompile("ref rWho\nref rC\narray_var aR\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\n"
          "let aR := GetReticlePos 6 30000\nlet fV := -999999\nif eval (ar_Size aR) == 3\nlet fV := aR[fA]\nendif\nSetFunctionValue fV\nEnd\n");
        Logger::info(g_heliReticle ? "VR: Aircraft: helicopter sight: the reticle's ray script ready (GetReticlePos)" : "VR: Aircraft: helicopter sight: the reticle's ray script did NOT compile");
      }

      uintptr_t pc = player();
      double v[3] = { -999999.0, -999999.0, -999999.0 };
      bool ok = g_heliReticle && pc;

      for (uint32_t k = 0; ok && k < 3; k++)
        ok = vrNvseNumberRefNumbers(g_heliReticle, reinterpret_cast<void*>(pc), float(k), 0.0f, 0.0f, 0.0f, v[k]) && v[k] > -999998.0;

      VrVector3 met = { float(v[0]), float(v[1]), float(v[2]) };
      VrVector3 fromGun = met - muzzle;
      float along = vrLength(fromGun);
      ok = ok && along > 20.0f * VrGameUnitsPerMetre && vrDot(fromGun * (1.0f / along), way) > 0.9976f;   // 4 degrees
      static uint32_t reticleLogs = 0;

      if (ok != g_heliReticleHas && reticleLogs < 20 && ++reticleLogs)
        Logger::info(ok ? str::format("VR: Aircraft: helicopter sight: the guns converge where the ray meets something, ", along / VrGameUnitsPerMetre, " m")
                        : std::string("VR: Aircraft: helicopter sight: the ray meets nothing on the gun's line: 300 m ahead"));

      g_heliReticleHas = ok;
      g_heliReticleAt = met;
    }

    // 05/12 jet B: the jet's sight's point: our ray along its gun's line from 6 m out, up to 600 m (else 300 m along it)
    if (jetGun) {
      const float u6 = 6.0f * VrGameUnitsPerMetre;
      const VrVector3 from = muzzle + way * u6, to = muzzle + way * (600.0f * VrGameUnitsPerMetre);
      float share = 1.0f;
      g_heliReticleHas = vrNetRay(from, to, share) == 1;
      g_heliReticleAt = g_heliReticleHas ? from + (to - from) * share : muzzle + way * (300.0f * VrGameUnitsPerMetre);
    }

    // the round being measured: 0.45 s on, where it is against its straight way
    if (g_heliWatch.watching) {
      g_heliWatch.age += dt;
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      uintptr_t round = usable ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(g_heliWatch.id)) : 0;

      // 06/12 (log 060246: '-4.27628e+36 m/s', the id reused by another object within 0.45 s): the same object as made, of the same type
      if (!round || round != g_heliWatch.p || !VrGameMemory::readable(round, 0x40) || readField<uint8_t>(round, 0x04) != g_heliWatch.type || g_heliWatch.age > 1.5f) {
        const uint32_t fw = uint32_t(std::clamp(g_heliWatch.weapon, 0, 15));

        if (++g_heliWatchFails[fw] <= 5)
          Logger::info(str::format("VR: Aircraft: helicopter round (weapon ", g_heliWatch.weapon, ") gone before it was measured (", g_heliWatch.age, " s",
            round && round != g_heliWatch.p ? "; its id now another object's" : "", ")", g_heliWatchFails[fw] == 5 ? ": 5 such, no more tries for this weapon this session" : ""));

        g_heliWatch.watching = false;
      } else if (g_heliWatch.age >= 0.45f) {
        VrVector3 at = readField<VrVector3>(round, VrGame::RefLocation);
        VrVector3 moved = at - g_heliWatch.from;
        float t = g_heliWatch.age;
        float along = vrDot(moved, g_heliWatch.way);
        VrVector3 straight = g_heliWatch.from + g_heliWatch.way * along;
        float under = straight.z - at.z;
        uint32_t w = uint32_t(std::clamp(g_heliWatch.weapon, 0, 15));
        g_heliWatch.watching = false;
        // 06/12: a measurement that makes no physical sense is thrown away (and a correction already in place reset)
        const float speedMs = along / t / VrGameUnitsPerMetre, underM = under / VrGameUnitsPerMetre;
        const char* bad = !std::isfinite(along) || !std::isfinite(under) ? "not a number" : along <= 0.0f ? "it moved backwards"
                        : speedMs < 50.0f || speedMs > 3000.0f ? "its speed out of 50-3000 m/s" : underM < -5.0f || underM > 50.0f ? "its fall out of -5..50 m" : nullptr;

        if (bad) {
          g_heliMeasured[w] = false;
          g_heliSpeed[w] = 0.0f;
          g_heliFall[w] = 0.0f;
          Logger::info(str::format("VR: Aircraft: helicopter round (weapon ", g_heliWatch.weapon, ") measurement REJECTED (", bad, ": ", speedMs, " m/s, ", underM,
                                   " m under its way after ", t, " s): no aim correction from it (the default)"));
        } else {
        g_heliSpeed[w] = along / t;
        g_heliFall[w] = std::clamp(2.0f * under / (t * t), 0.0f, 3000.0f);
        g_heliMeasured[w] = g_heliSpeed[w] > 100.0f;
        Logger::info(str::format("VR: Aircraft: helicopter round (weapon ", g_heliWatch.weapon, ") measured: ", g_heliSpeed[w] / VrGameUnitsPerMetre, " m/s along its way, ",
                                 under / VrGameUnitsPerMetre, " m under it after ", t, " s: its fall ", g_heliFall[w], " units/s2 (the aim lifted by that from now)"));
        }
      }
    }

    VrVector3 eyes = m_pose.position;
    point = g_heliReticleHas ? g_heliReticleAt : eyes + way * (300.0f * VrGameUnitsPerMetre);
    gunCcip(point, eyes, dt);   // 05/12 guns: where a round lands when the ray met nothing (d3d9.vrHeliGunCcip)

    // 05/12 build B (d3d9.vrHeliCannonHeadAim; the game's Apache: its chin cannon turned to where the gunner looks): in the Apache with
    // XRE's 20 mm the sight's point is where the head looks, within the turret's reach (80 degrees to each side, 60 down, 10 up; the
    // game's turret 10 up / 90 down, read), met by our ray up to 140 m (else 300 m along it)
    g_heliCannonAiming = false;

    // 05/12 guns round 2 (log 052225: the jet's 62 rounds all aimed level 300 m out, 'nothing met', none reached the ground in 1.5 km: in
    // its hover the nose stays within 20 degrees of level and pushing it starts the way out): in the hover the jet's gun is aimed by the
    // head too (d3d9.vrHeliCannonHeadAim), its ray in pieces up to 560 m
    const bool jetHeadAim = jetGun && g_heliSlotNow == 0 && vrJetState().vtol;

    if (g_heliCannonHeadAim && g_heliWeaponsOn && (vrOptionsVertibirdModel() == 13 || jetHeadAim) && (g_heliOwnShots ? g_heliSlotNow == 0 : g.weapon == 2) && g_heliHeadFrames > 0) {
      g_heliHeadFrames--;
      VrVector3 he, hr, hf, hu;

      if (vertibirdFrame(he, hr, hf, hu)) {
        const float x = vrDot(g_heliHeadFwd, hr), y = vrDot(g_heliHeadFwd, hf), z = vrDot(g_heliHeadFwd, hu);
        const float yaw = std::clamp(std::atan2(x, y), -1.4f, 1.4f), pitch = std::clamp(std::atan2(z, std::hypot(x, y)), -1.05f, 0.17f);
        const VrVector3 d = hf * (std::cos(pitch) * std::cos(yaw)) + hr * (std::cos(pitch) * std::sin(yaw)) + hu * std::sin(pitch);
        const VrVector3 to = muzzle + d * (140.0f * VrGameUnitsPerMetre);
        float share = 1.0f;
        point = vrNetRay(muzzle, to, share) == 1 ? muzzle + (to - muzzle) * share : muzzle + d * (300.0f * VrGameUnitsPerMetre);

        for (int piece = 1; jetHeadAim && piece < 4 && share >= 1.0f; piece++) {
          const VrVector3 a = muzzle + d * (140.0f * piece * VrGameUnitsPerMetre), b = a + d * (140.0f * VrGameUnitsPerMetre);
          share = 1.0f;

          if (vrNetRay(a, b, share) == 1) {
            point = a + (b - a) * share;
            share = 0.0f;
          }
        }

        g_heliCannonAiming = true;
      }
    }

    // the belly: on the drawn helicopter's axes (its middle ~0.55 m left of the pilot's eyes)
    VrVector3 fe, fr, ff, fu;

    if (vertibirdFrame(fe, fr, ff, fu)) {
      constexpr float u = VrGameUnitsPerMetre;
      const uint32_t heliModel = vrOptionsVertibirdModel();
      const float middle = heliModel == 10 ? 0.44f : heliModel == 11 ? 0.44f : heliModel == 12 ? 0.385f : heliModel == 13 ? 0.0f : -0.55f;   // 05/12: 12 pilot left of its middle, 13 on it   // the Shark's 0.355 x 1.25   // 21/11: the Trotter's pilot sits left of its middle; 22/11: the Shark's too
      g_heliBelly = eyes + fr * (middle * u) + ff * (2.0f * u) - fu * (1.3f * u);
      g_heliRight = fr;
      g_heliPointsOk = heliModel >= 11 && heliModel <= 13;   // 05/12: + the personal 12/13

      if (jetGun) {
        jetPoints(eyes, fr, ff, fu);                  // 05/12 jet B: its gun, rails and flares from its NIF
        jetLockTick(eyes, ff, g_heliSlotNow == 1, dt);   // the lock while the missiles are chosen
      } else if (g_heliPointsOk) {
        const VrVector3 shift = xreModelShiftOf(heliModel);
        const float k = xreModelSizeOf(heliModel) * u;
        const VrVector3* guns = heliModel == 12 ? LittleBirdGuns : heliModel == 13 ? ApacheGuns : SharkGuns;
        const VrVector3* tubes = heliModel == 12 ? LittleBirdTubes : heliModel == 13 ? ApacheTubes : SharkTubes;
        auto drawn = [&] (const VrVector3& p) {
          VrVector3 o = shift + p * k;
          return eyes + fr * o.x + ff * o.y + fu * o.z;
        };

        for (uint32_t i = 0; i < 2; i++)
          g_heliGuns[i] = drawn(guns[i]);

        for (uint32_t i = 0; i < 8; i++)
          g_heliTubes[i] = drawn(tubes[i]);

        // 05/12: the Apache's turret turned to the sight (drawn only, d3d9.vrHeliStickAnim)
        if (heliModel == 13) {
          VrVector3 d = point - drawn(ApacheTurret);
          g_heliTurretAim = { vrDot(d, fr), vrDot(d, ff), vrDot(d, fu) };
          g_heliTurretAimFrames = 30;
        }
      }
    } else {
      g_heliBelly = eyes + way * (2.0f * VrGameUnitsPerMetre);
      g_heliPointsOk = false;
    }

    g_heliAim = point;
    g_heliAimed = true;
    return true;
  }


  // From the projectile hook: a shot not ours while the helicopter's sight is up, made near XRE's muzzle: its true muzzle and way
  namespace {
    // 22/11 (co-op: "his shots visible"): the streak of the helicopter round just noted, as drawn here (vrNetNoteShot takes it
    // for the other players: the Shark's two miniguns and its missile pods, under the belly)
    struct HeliNetStreak {
      bool      has = false;
      VrVector3 from = { }, way = { 0.0f, 1.0f, 0.0f };
    };

    HeliNetStreak g_heliNetStreak;
  }

  bool vrAircraftTakeHeliStreak(VrVector3& from, VrVector3& way) {
    if (!g_heliNetStreak.has)
      return false;

    g_heliNetStreak.has = false;
    from = g_heliNetStreak.from;
    way  = g_heliNetStreak.way;
    return true;
  }

  // 05/12 build B: the personal helicopters' weapons, a frame: XRE's weapon brought to the loadout's (its weapon key pressed until it
  // is), the trigger let through only when the gun is ready (heat, magazine, reload), the flares, the bursts' logs
  namespace {
    struct HeliArms {
      int      model = -1;
      int      slot = 0;
      float    heat = 0.0f, overheat = 0.0f;
      int      rounds[2] = { 0, 0 };
      float    reload[2] = { 0.0f, 0.0f };
      float    pulseClock = 0.0f;
      int      pulses = 0;
      bool     pulseOn = false, giveUpSaid = false;
      float    flareCool = 0.0f, flareClock = 0.0f;
      int      flaresLeft = 0;
      bool     ltWas = false;
      uint32_t madeSeen[16] = { };
      float    burstTime = 0.0f;
      uint32_t burstRounds = 0;
      bool     firingWas = false;
      float    burstHeat = 0.0f;
      float    shotClock = 0.0f;   // 05/12 B2: our own rounds' clock
      uint32_t shotIndex = 0;
      bool     soundFiring = false;
      float    rateClock = 0.0f;
      uint32_t rateRounds = 0;
    } g_heliArms;

    // 05/12 B2: the game's sounds (Sound\fx\FNVVR\HeliPessoal, made from its banks, personal), voices 6-23 of vr_audio_device
    const char* const HeliSoundDir = "Data\\Sound\\fx\\FNVVR\\HeliPessoal\\";
    std::string heliSound(const char* name) {
      // 05/12 jet B: in the jet its own (WPN_1P_JET's): the M61's start / loop / end, its rockets, its reload
      if (vrJetIs(vrOptionsVertibirdModel())) {
        const std::string n = name;
        const char* j = n == "ah_cannon_start" || n == "lb_minigun_start" ? "arma_m61_vulcan_cockpit_start"
          : n == "ah_cannon_loop" || n == "lb_minigun_loop" ? "arma_m61_vulcan_cockpit_loop"
          : n == "ah_cannon_stop" || n == "lb_minigun_stop" ? "arma_m61_vulcan_cockpit_end"
          : n == "ah_rocket_1" ? "arma_lightrocket_cpt_1" : n == "ah_rocket_2" ? "arma_lightrocket_cpt_2" : n == "ah_rocket_3" ? "arma_lightrocket_cpt_3"
          : n == "ah_rocket_4" ? "arma_lightrocket_cpt_4" : n == "ah_reload_start" ? "arma_mech_start_200ms_001" : n == "ah_reload_end" ? "arma_tankshell_end_300ms_001" : name;
        return std::string(JetSoundDir) + j + ".wav";
      }

      return std::string(HeliSoundDir) + name + ".wav";
    }

    // 05/12 guns (user: "impossible to hit the NPCs with the helicopter's machine guns, their physics is bad; see how it is in Forefront; and
    // the cannon's blast must be bigger to get the NPC"). Read from FalloutNV.esm (esm_proj.py): the rounds we asked of FireWeapon are the
    // game's MinigunTracerProjectile (HITSCAN, its form's range 10000 units = 143 m, 100 m/s) and the .50 rifle's (HITSCAN, 143 m): a hitscan
    // round is not a flying round, and our 600 m/s / 3 km written after it is made may never reach its hit test. So now (d3d9.vrHeliGunSim)
    // the guns' rounds are OURS: Forefront's ballistics (WeaponData, read: 600 m/s the Little Bird's minigun and the Apache's chain gun,
    // 960 the jet's; fall 9.81 / 0 / 9.81 m/s2), launched from the drawn gun toward the sight's point (lifted for their fall at that
    // distance: the sight true), a small cone (d3d9.vrHeliGunSpread, mrad), no velocity of the aircraft (the sight stays true flying);
    // each frame swept from where it was to where it is against the characters (a capsule each: feet + 0.25 .. 1.6 m, 0.35 m; creatures
    // 0.6 m) and the world (our Havok ray, XRE's own and the player passed through): a hit on a character (or a pass within the splash,
    // d3d9.vrHeliGunSplash: Forefront's full-damage radius 0.75 m, its column read, its meaning inferred) = the game's own round fired at
    // its torso from 1 m (its damage, blood, anger and the player's credit the game's; from that close the way the game keeps for its rounds - the tanks' proof, 4.4 degrees off - still meets the body); a hit on the world = the game's round fired at that
    // point from 1 m (its dust and marks; d3d9.vrHeliGunImpacts); the Apache's cannon also blasts there (vr_own_car's vrOwnCarBlast:
    // d3d9.vrHeliCannonBlastRadius / Damage). Every round measured in the log (where it was sent, where it ended, what it met, the nearest
    // character to its path)
    struct GunRound {
      bool      live = false;
      int       k = 0;                  // 0 the minigun, 1 the cannon / the jet's gun
      bool      blast = false;          // the Apache's cannon: a blast where it ends
      uint32_t  no = 0;
      VrVector3 pos = { }, vel = { }, from = { }, aim = { }, prev = { };
      float     age = 0.0f, fall = 0.0f, aimDist = 0.0f, lift = 0.0f, spread = 0.0f, craftSpeed = 0.0f;
      float     wayPitch = 0.0f, gunPitch = 0.0f, wayOff = 0.0f;   // round 2: degrees (the way sent, the gun's line, between them)
      bool      aimMet = false;
      float     nearest = 1e9f;         // m: the nearest character's axis to its path
      uint32_t  nearestId = 0;
    };
    GunRound g_gunRounds[64];
    uint32_t g_gunRoundNext = 0, g_gunRoundNo = 0, g_gunRoundLogs = 0;
    bool     g_heliGunSim = true;           // d3d9.vrHeliGunSim
    float    g_heliGunSpread = 3.0f;        // d3d9.vrHeliGunSpread (mrad: the cone's half angle at most)
    bool     g_heliGunDrop = true;          // d3d9.vrHeliGunDrop (the game's fall; off: flat)
    float    g_heliGunSplash = 0.75f;       // d3d9.vrHeliGunSplash (m)
    bool     g_heliGunImpacts = true;       // d3d9.vrHeliGunImpacts
    float    g_heliCannonBlastRadius = 3.0f, g_heliCannonBlastDamage = 40.0f;   // d3d9.vrHeliCannonBlastRadius / Damage
    bool     g_heliGunCcip = true;          // d3d9.vrHeliGunCcip
    // 06/12 (delays): a delay's least / mean / most, in ms
    struct DelayStat {
      float mn = 1e9f, mx = 0.0f, sum = 0.0f;
      uint32_t n = 0;
      void add(float seconds) { const float ms = seconds * 1000.0f; mn = std::min(mn, ms); mx = std::max(mx, ms); sum += ms; n++; }
      std::string text() const { return n ? str::format(int(mn), " / ", int(sum / float(n)), " / ", int(mx), " ms (", n, ")") : std::string("-"); }
    };
    struct GunBurstStats { uint32_t fired = 0, direct = 0, splash = 0, world = 0, out = 0, gameShots = 0; float nearSum = 0.0f; uint32_t nearN = 0;
                           DelayStat flight, made, resolve, death, zeroDying; double startAt = 0.0; float firstHit = -1.0f; uint32_t missedBeforeFirst = 0; } g_gunBurst;
    // the game's rounds of our hits followed until they are gone (their hit resolved); the characters we hit until they die
    struct ResolveWatch { uintptr_t p = 0; uint32_t id = 0; double at = 0.0; bool live = false; };
    ResolveWatch g_resolveWatch[16];
    uint32_t     g_resolveNext = 0;
    struct DeathWatch { uintptr_t a = 0; uint32_t id = 0; double at = 0.0; double zeroAt = 0.0; bool live = false; };   // 06/12: + its health seen at nought
    DeathWatch g_deathWatch[16];
    uint32_t   g_deathNext = 0;

    // 06/12 (user 03:37: "the shots are still late and buggy"; PROVEN in logs-0412 060335: the burst of L7112 put 10 of our rounds on
    // creature 0x172899 (round #100: HIT after 0.026 s, 14.4 m) and the game made its 20 rounds 6-8 ms after, yet 'Stats shots' of that
    // window (L7145) reads player_fired=20 player_hits=0; the holes (L7160-7173) and 'Event kill: target=1517721 (0x172899) damage=12' (L7171)
    // came in the next window, 'our hit -> the character dying 4943 / 5308 / 5639 ms' (L7323); the same at L7031 -> L7048: the game's own
    // rounds land seconds late, though made 1 m before the torso at 600 m/s (L6310 ff.: 0 degrees off, the speed set)): each round of a
    // character hit is handed to the game's own Actor::CombatHit (0x899CB0: shooter = the player, the character, power 0, OUR round), the
    // very call the round's own impact makes (fnv-decomp Projectile::ProcessImpacts 0x9C1B70 -> Projectile::CombatHit 0x9C30D0 ->
    // shooter->CombatHit(target, 0, round, 0): the damage the round's +0xDC, the limb from its impacts (none: the game's default), the
    // credit, the hit's reactions), on the game's loop a frame after it was made; then its +0x90 (m_bHasImpactData, set by
    // ProcessImpacts when it is done) set so its own late impact is never dealt again. One whose impact came first is left as it is.
    struct HitDelivery { uintptr_t p = 0, a = 0; uint32_t pid = 0, aid = 0; float before = -1.0f; double hitAt = 0.0, madeAt = 0.0; bool live = false; };
    HitDelivery g_hitDeliveries[16];
    uint32_t    g_hitDeliveryNext = 0;
    struct DeliveryCounts { std::atomic<uint32_t> forHits { 0 }, byThemselves { 0 }, delivered { 0 }, notDelivered { 0 }, healthTaken { 0 }, killed { 0 },
                            roundHigh { 0 }, roundOther { 0 }; std::atomic<int32_t> hpTenths { 0 }; } g_delivery;
    uint32_t    g_deliveryLogs = 0;

    float actorHealthNow(uintptr_t a) {
      using GetAvFn = float (__fastcall*)(uintptr_t, void*, uint32_t);

      if (!a || !VrGameMemory::readable(a + VrGame::ActorValueOwnerBase, 4))
        return -1.0f;

      const uintptr_t values = a + VrGame::ActorValueOwnerBase;
      const uintptr_t table = readField<uintptr_t>(values, 0);

      if (!table || !VrGameMemory::readable(table + VrGame::AvOwnerFloatSlot, 4))
        return -1.0f;

      return reinterpret_cast<GetAvFn>(readField<uintptr_t>(table, VrGame::AvOwnerFloatSlot))(values, nullptr, VrGame::AvHealth);
    }

    // a reference's process level (its process +0x68, the level +0x28: 0 high, 1 middle-high, 2 middle-low, 3 low); -1 none
    int processLevelOf(uintptr_t ref) {
      if (!ref || !VrGameMemory::readable(ref + VrGame::ActorProcess, 4))
        return -1;

      const uintptr_t process = readField<uintptr_t>(ref, VrGame::ActorProcess);
      return process && VrGameMemory::readable(process + 0x28, 4) ? int(readField<uint32_t>(process, 0x28)) : -1;
    }

    // on the game's loop
    void deliverHit(const HitDelivery& d) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      using CombatHitFn = void (__fastcall*)(void* attacker, void* unused, void* target, uint32_t power, void* projectile, uint32_t meleeEffect);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      static const bool canHit = VrGameMemory::matches(VrGame::CombatHit, VrGame::CombatHitPrologue, sizeof(VrGame::CombatHitPrologue));
      const double now = steadyNow();
      const uintptr_t self = player();
      const uintptr_t p = usable && d.pid ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(d.pid)) : 0;
      const uintptr_t a = usable && d.aid ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(d.aid)) : 0;
      const bool roundLive = p && p == d.p && VrGameMemory::readable(p + 0xE0, 4);
      const bool actorLive = a && a == d.a && VrGameMemory::readable(a + VrGame::ActorLifeState, 4);
      const uint32_t lifeBefore = actorLive ? readField<uint32_t>(a, VrGame::ActorLifeState) : 99u;
      const int roundLevel = roundLive ? processLevelOf(p) : -1, actorLevel = actorLive ? processLevelOf(a) : -1;
      const bool impactsWaiting = roundLive && readField<uintptr_t>(p, 0x88) != 0;
      const float damage = roundLive ? readField<float>(p, 0xDC) : -1.0f;
      const float healthNow = actorLive ? actorHealthNow(a) : -1.0f;
      const std::string where = str::format("; the round's process level ", roundLevel, " (0 high, 1 middle-high, 2 middle-low, 3 low), the character's ", actorLevel,
        ", impacts waiting on the round ", int(impactsWaiting), ", its damage ", damage, ", ", int((now - d.hitAt) * 1000.0), " ms after our hit (",
        int((now - d.madeAt) * 1000.0), " after it was made)");

      if (roundLevel == 0)
        g_delivery.roundHigh++;
      else if (roundLevel > 0)
        g_delivery.roundOther++;

      std::string line;

      if (!roundLive || !actorLive || !self || !canHit) {
        g_delivery.notDelivered++;
        line = str::format("NOT delivered (round ", roundLive ? "there" : "gone", ", character ", actorLive ? "there" : "gone", canHit ? "" : ", CombatHit not where it was", ")");
      } else if (readField<uint8_t>(p, ProjectileHasImpact) != 0) {
        g_delivery.byThemselves++;
        if (healthNow >= 0.0f && d.before >= 0.0f && healthNow < d.before - 0.01f) {
          g_delivery.healthTaken++;
          g_delivery.hpTenths += int32_t((d.before - healthNow) * 10.0f);
        }
        line = str::format("the game's round had hit by itself: health ", d.before, " -> ", healthNow);
      } else if (actorLevel < 0 || actorLevel > 1 || !reference3D(a)) {
        // the game's own impacts land only on a character with its 3D (and its collision): one without (a middle-low / low process)
        // is left to the game's round as before
        g_delivery.notDelivered++;
        line = str::format("left to the game's round (the character's process level ", actorLevel, ", its 3D ", reference3D(a) ? "there" : "NOT there", ")");
      } else if (lifeBefore == 1 || lifeBefore == 2) {
        g_delivery.notDelivered++;
        std::memset(reinterpret_cast<void*>(p + ProjectileHasImpact), 1, 1);
        line = str::format("not delivered: the character is already dying / dead (life state ", lifeBefore, "), its round stopped");
      } else {
        reinterpret_cast<CombatHitFn>(VrGame::CombatHit)(reinterpret_cast<void*>(self), nullptr, reinterpret_cast<void*>(a), 0u, reinterpret_cast<void*>(p), 0u);
        std::memset(reinterpret_cast<void*>(p + ProjectileHasImpact), 1, 1);
        const float after = actorHealthNow(a);
        const uint32_t lifeAfter = readField<uint32_t>(a, VrGame::ActorLifeState);
        g_delivery.delivered++;

        if (after >= 0.0f && healthNow >= 0.0f && after < healthNow - 0.01f) {
          g_delivery.healthTaken++;
          g_delivery.hpTenths += int32_t((healthNow - after) * 10.0f);
        }

        if (lifeAfter == 1 || lifeAfter == 2)
          g_delivery.killed++;

        // the death watch: its health at nought now
        if (after <= 0.0f) {
          std::lock_guard<std::mutex> lock(g_heliOwnLock);

          for (DeathWatch& w : g_deathWatch)
            if (w.live && w.id == d.aid && w.zeroAt <= 0.0)
              w.zeroAt = now;
        }

        line = str::format("DELIVERED by the game's Actor::CombatHit with our round: health ", d.before, " (made) / ", healthNow, " (before) -> ", after,
          ", life state ", lifeBefore, " -> ", lifeAfter);
      }

      if (g_deliveryLogs < 60 && ++g_deliveryLogs)
        Logger::info(str::format("VR: Heli guns: hit on 0x", std::hex, d.aid, std::dec, " (round 0x", std::hex, d.pid, std::dec, "): ", line, where));
    }

    // each frame (the guns' tick): the rounds made for our hits, handed to the game's loop
    void hitDeliveriesTick() {
      HitDelivery ready[16];
      uint32_t n = 0;
      {
        std::lock_guard<std::mutex> lock(g_heliOwnLock);

        for (HitDelivery& d : g_hitDeliveries) {
          if (d.live) {
            ready[n++] = d;
            d.live = false;
          }
        }
      }

      for (uint32_t i = 0; i < n; i++) {
        const HitDelivery d = ready[i];
        vrNvseRunOnMainLoop([d] { deliverHit(d); }, "a helicopter round's hit delivered");
      }
    }
    int32_t    g_heliGunSpeedKey = 0;   // d3d9.vrHeliGunSpeed: 0 Forefront's, 1 fast (x2.5), 2 instant
    VrVector3 g_heliCraftVel = { };       // the aircraft's velocity (units/s), measured from its eyes
    VrVector3 g_heliCraftLast = { };
    bool      g_heliCraftHas = false;
    VrVector3 g_ccipPoint = { };
    bool      g_ccipHas = false;
    float     g_ccipWait = 0.0f;

    // 05/12 (the tanks' proof, log 052153: a round made by player.FireWeapon and given its heading / pitch does NOT fly that way: it keeps
    // the game's own heading / pitch and its movement way +0x104 from the player's hidden weapon line, 4.4 degrees aside and 3.4 low): every
    // game round of ours logged a frame after it is made: the way we sent, its own heading / pitch (+0x2C / +0x24) and its +0x104
    struct MadeCheck { uintptr_t p = 0; uint32_t id = 0; VrVector3 sent = { }; double at = 0.0; bool live = false; };
    MadeCheck g_madeChecks[8];
    uint32_t  g_madeCheckNext = 0, g_madeCheckLogs = 0;
    VrVector3 g_heliLastSent = { };

    // 06/12 own fire: our rockets / missiles as the game made them (vrAircraftHeliOwnShotMade), followed each frame
    struct OwnRocket { uintptr_t p = 0; uint32_t id = 0; double at = 0.0, goneAt = -10.0; VrVector3 last = { }; bool live = false, gone = false; };
    OwnRocket g_ownRockets[8];
    uint32_t  g_ownRocketNext = 0;
    // the rounds other shooters made while we fly (vrAircraftNoteShot, before its own gates): who, its form, where, how far from us
    struct ForeignShot { double at = -10.0; uint32_t shooter = 0, base = 0, form = 0; float metres = 0.0f; };
    ForeignShot g_foreign[16];
    uint32_t    g_foreignNext = 0;

    void ownRocketsTick(const VrVector3& eyes) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      const double now = steadyNow();
      (void) eyes;

      for (OwnRocket& r : g_ownRockets) {
        if (!r.live)
          continue;

        const uintptr_t p = usable && r.id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(r.id)) : 0;

        if (p == r.p && VrGameMemory::readable(p + VrGame::RefLocation, sizeof(VrVector3)) && now - r.at < 30.0) {
          r.last = readField<VrVector3>(p, VrGame::RefLocation);
        } else {
          r.live = false;
          r.gone = true;
          r.goneAt = now;
        }
      }
    }

    bool hullOwnBlast(std::string& why) {
      const double now = steadyNow();
      const float u = VrGameUnitsPerMetre;

      if (!g_heliCraftHas)
        return false;

      for (const OwnRocket& r : g_ownRockets) {
        const float d = vrLength(r.last - g_heliCraftLast) / u;

        if (r.live && d < 25.0f) {
          why = str::format("our rocket 0x", std::hex, r.id, std::dec, " flying ", d, " m from us (", now - r.at, " s after its launch)");
          return true;
        }

        if (r.gone && now - r.goneAt < 1.0 && d < 25.0f) {
          why = str::format("our rocket 0x", std::hex, r.id, std::dec, " burst ", d, " m from us ", now - r.goneAt, " s ago (", r.goneAt - r.at, " s after its launch)");
          return true;
        }
      }

      return false;
    }

    std::string hullRecentShooters() {
      const double now = steadyNow();
      std::string list;
      uint32_t n = 0;

      for (uint32_t i = 0; i < 16; i++) {
        const ForeignShot& f = g_foreign[(g_foreignNext + 15 - i) % 16];   // the newest first

        if (now - f.at > 3.0 || n >= 3)
          continue;

        n++;
        list += str::format(list.empty() ? "" : "; ", "0x", std::hex, f.shooter, " (base 0x", f.base, ", round 0x", f.form, std::dec, ") made a round ", f.metres,
                            " m from us ", now - f.at, " s before");
      }

      uint32_t ours = 0;

      for (const OwnRocket& r : g_ownRockets)
        ours += r.live ? 1u : 0u;

      return (list.empty() ? std::string("no other shooter's round made near the gun's watch in 3 s") : list) + str::format("; our rockets flying ", ours);
    }

    void madeChecksTick() {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      const double now = steadyNow();
      MadeCheck ready[8];
      uint32_t n = 0;
      {
        std::lock_guard<std::mutex> lock(g_heliOwnLock);

        for (MadeCheck& c : g_madeChecks) {
          if (c.live && now - c.at > 0.01) {
            ready[n++] = c;
            c.live = false;
          }
        }
      }

      for (uint32_t i = 0; i < n; i++) {
        const MadeCheck& c = ready[i];
        const uintptr_t p = usable && c.id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(c.id)) : 0;

        if (g_madeCheckLogs >= 40)
          break;

        g_madeCheckLogs++;

        if (p != c.p || !VrGameMemory::readable(p + 0x110, 4)) {
          Logger::info(str::format("VR: Heli guns: a game round of ours (0x", std::hex, c.id, std::dec, ") gone ", now - c.at, " s after it was made (its hit done)"));
          continue;
        }

        const float heading = readField<float>(p, VrGame::RefHeading), pitch = readField<float>(p, 0x24);
        const VrVector3 mv = readField<VrVector3>(p, 0x104);
        const VrVector3 own = { std::sin(heading) * std::cos(pitch), std::cos(heading) * std::cos(pitch), -std::sin(pitch) };
        Logger::info(str::format("VR: Heli guns: a game round of ours at ", now - c.at, " s: sent way ", c.sent.x, " ", c.sent.y, " ", c.sent.z, " (heading ",
          std::atan2(c.sent.x, c.sent.y), " pitch ", -std::asin(std::clamp(c.sent.z, -1.0f, 1.0f)), "); its own heading ", heading, " pitch ", pitch, " (",
          int(std::acos(std::clamp(vrDot(own, c.sent), -1.0f, 1.0f)) * 57.3f * 10.0f) / 10.0f, " degrees off what we sent), +0x104 ", mv.x, " ", mv.y, " ", mv.z,
          vrLength(mv) > 1e-3f ? str::format(" (", int(std::acos(std::clamp(vrDot(xreUnit(mv, own), c.sent), -1.0f, 1.0f)) * 57.3f * 10.0f) / 10.0f, " degrees off)") : std::string(" (none: not that class)")));
      }
    }

    float heliGunOption(uint32_t which, float key, const float* table, uint32_t count) {
      const int32_t c = vrOptionsHeliChoice(which);
      return c >= 0 && uint32_t(c) < count ? table[c] : key;
    }
    constexpr float SpreadRows[] = { 0.0f, 1.0f, 2.0f, 3.0f, 5.0f, 8.0f, 12.5f };
    constexpr float SplashRows[] = { 0.0f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
    constexpr float CannonBlastRows[] = { 0.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f };
    bool  heliGunSimOn()      { const int32_t c = vrOptionsHeliChoice(7); return c >= 0 ? c == 1 : g_heliGunSim; }
    int32_t heliGunSpeedMode();
    float heliGunSpreadNow()  { return heliGunOption(8, g_heliGunSpread, SpreadRows, 7); }
    float heliGunSplashNow()  { return heliGunOption(9, g_heliGunSplash, SplashRows, 6); }
    float heliCannonBlastNow(){ return heliGunOption(10, g_heliCannonBlastRadius, CannonBlastRows, 6); }
    bool  heliRocketShrinkOn(){ const int32_t c = vrOptionsHeliChoice(11); return c >= 0 ? c == 1 : g_heliRocketBlast; }

    // per gun (Forefront's WeaponData, read): speed m/s and fall m/s2
    void gunBallistics(int k, uint32_t model, float& speed, float& fall) {
      if (vrJetIs(model)) { speed = 960.0f; fall = 9.81f; }
      else if (model == 13 && k == 1) { speed = 600.0f; fall = 0.0f; }
      else { speed = 600.0f; fall = 9.81f; }

      // 06/12 (delays): the rounds' speed chosen (d3d9.vrHeliGunSpeed / the VR menu): Forefront's, fast (x2.5), instant (no fall)
      const int32_t chosen = vrOptionsHeliChoice(12);
      const int32_t mode = chosen >= 0 ? std::min(chosen, 2) : std::clamp(g_heliGunSpeedKey, 0, 2);

      if (mode == 1)
        speed *= 2.5f;
      else if (mode == 2) {
        speed = 15000.0f;
        fall = 0.0f;
      }

      if (!g_heliGunDrop)
        fall = 0.0f;
    }

    // the game's own round of this gun fired from `from` along `way` (its pending place taken by the projectile hook)
    bool heliGameShot(int k, const VrVector3& from, const VrVector3& way, uintptr_t target = 0) {
      static void* scripts[2] = { };
      static bool  tried[2] = { };
      k = std::clamp(k, 0, 1);

      if (!tried[k]) {
        tried[k] = true;
        const std::string text = str::format("ref rWho\nref rWeapon\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n",
          "let rWeapon := GetFormFromMod \"FalloutNV.esm\" \"", std::hex, (g_heliOwnForm[k] & 0x00FFFFFFu), std::dec, "\"\nplayer.FireWeapon rWeapon\nEnd\n");
        scripts[k] = vrNvseCompile(text.c_str());
        Logger::info(str::format("VR: Heli guns: the game's round for our hits (FalloutNV.esm weapon ", std::hex, g_heliOwnForm[k], std::dec, ")",
          scripts[k] ? ": its script compiled" : ": its script did NOT compile"));
      }

      const uintptr_t self = player();

      if (!scripts[k] || !self)
        return false;

      {
        std::lock_guard<std::mutex> lock(g_heliOwnLock);
        HeliOwnShot& s = g_heliOwnPending[g_heliOwnCount % 8];
        s.form = g_heliOwnForm[k] & 0x00FFFFFFu;
        s.from = from;
        s.way  = way;
        s.at   = steadyNow();
        s.target = target;   // 06/12 (delivery)
        s.targetId = target && VrGameMemory::readable(target + VrGame::FormId, 4) ? readField<uint32_t>(target, VrGame::FormId) : 0u;
        g_heliOwnCount++;
      }

      g_heliOwnShotAt = steadyNow();
      g_gunBurst.gameShots++;
      return vrNvseRunRefNumbers(scripts[k], reinterpret_cast<void*>(self), 0.0f, 0.0f, 0.0f);
    }

    // round 2: the gun's line (XRE's / the jet's nose) for the rounds' lines; once a burst our world test straight down from the gun
    double    g_gunSelfTestAt = -10.0;

    void gunWorldSelfTest(const VrVector3& from) {
      const double now = steadyNow();

      if (now - g_gunSelfTestAt < 3.0)
        return;

      g_gunSelfTestAt = now;
      static uint32_t logs = 0;
      const float u = VrGameUnitsPerMetre;
      HullHit h;
      float m = 0.0f;
      const bool hit = hullRay(from, from - VrVector3 { 0.0f, 0.0f, 140.0f * u }, from, m, h);

      if (logs < 30 && ++logs)
        Logger::info(hit ? str::format("VR: Heli guns: our world test sees the ground ", m, " m under the gun (", hullHitText(h, m), ")")
                         : std::string("VR: Heli guns: our world test sees NOTHING within 140 m under the gun"));
    }

    // one of our rounds launched (heliOwnFire with the simulation on)
    bool gunRoundFire(const HeliGun& gun, uint32_t index) {
      const uint32_t model = vrOptionsVertibirdModel();
      const int k = std::clamp(gun.own, 0, 1);
      const float u = VrGameUnitsPerMetre;
      float speed = 600.0f, fall = 9.81f;
      gunBallistics(k, model, speed, fall);

      if (!g_heliAimed || (!g_heliPointsOk && !g_heliXreMuzzleKnown))
        return false;

      const VrVector3 start = g_heliPointsOk ? g_heliGuns[index & 1] : g_heliXreMuzzle;
      const VrVector3 toAim = g_heliAim - start;
      const float dist = vrLength(toAim);

      if (dist < 1.0f * u)
        return false;

      // lifted for its fall at the sight's distance (straight-line time, then once more with the lifted way)
      const float t = dist / (speed * u);
      const float lift = 0.5f * fall * t * t;   // m
      VrVector3 way = xreUnit(toAim + VrVector3 { 0.0f, 0.0f, lift * u }, { 0.0f, 1.0f, 0.0f });
      // the cone: a point in a disc of the half angle
      static uint32_t seed = 0x2468ACu;
      auto random = [] () { seed = seed * 1664525u + 1013904223u; return float((seed >> 8) & 0xFFFF) / 65535.0f; };
      const float cone = heliGunSpreadNow() * 0.001f * std::sqrt(random()), angle = random() * 6.2831853f;
      const VrVector3 side = xreUnit(xreCross(way, { 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f });
      const VrVector3 lift3 = xreCross(side, way);
      way = xreUnit(way + side * (std::cos(angle) * cone) + lift3 * (std::sin(angle) * cone), way);

      GunRound& r = g_gunRounds[g_gunRoundNext++ % std::size(g_gunRounds)];
      r = GunRound { };
      r.live = true;
      r.k = k;
      r.blast = model == 13 && k == 1;
      r.no = ++g_gunRoundNo;
      r.pos = r.prev = r.from = start;
      r.vel = way * (speed * u);
      r.aim = g_heliAim;
      r.fall = fall * u;
      r.aimDist = dist / u;
      r.aimMet = g_heliReticleHas;
      r.lift = lift;
      r.spread = cone * 1000.0f;
      r.craftSpeed = g_heliCraftHas ? vrLength(g_heliCraftVel) / u : -1.0f;
      r.wayPitch = std::asin(std::clamp(way.z, -1.0f, 1.0f)) * 57.29578f;
      r.gunPitch = std::asin(std::clamp(g_heliGunLine.z, -1.0f, 1.0f)) * 57.29578f;
      r.wayOff = std::acos(std::clamp(vrDot(way, g_heliGunLine), -1.0f, 1.0f)) * 57.29578f;
      gunWorldSelfTest(start);
      if (g_gunBurst.fired == 0)
        g_gunBurst.startAt = steadyNow();   // 06/12 (delays): the trigger's first round

      g_gunBurst.fired++;
      g_heliOwnShotAt = steadyNow();

      // its streak, on its own way and fall
      HeliTracer& tr = g_heliTracers[g_nextHeliTracer++ % std::size(g_heliTracers)];
      tr.from  = start;
      tr.way   = way;
      tr.age   = 0.0f;
      tr.speed = speed * u;
      tr.fall  = fall * u;
      tr.fresh = true;
      return true;
    }

    int32_t heliGunSpeedMode() { const int32_t c = vrOptionsHeliChoice(12); return c >= 0 ? std::min(c, 2) : std::clamp(g_heliGunSpeedKey, 0, 2); }

    // a character's capsule (game units): its axis from a to b, its radius
    struct GunTarget { uintptr_t a = 0; uint32_t id = 0; VrVector3 lo = { }, hi = { }; float radius = 0.0f; bool creature = false; };

    // the closest points of two segments p0-p1 and q0-q1: s along the first, t along the second (0..1); the distance
    float segmentDistance(const VrVector3& p0, const VrVector3& p1, const VrVector3& q0, const VrVector3& q1, float& s, float& t) {
      const VrVector3 d1 = p1 - p0, d2 = q1 - q0, r = p0 - q0;
      const float a = vrDot(d1, d1), e = vrDot(d2, d2), f = vrDot(d2, r);
      s = 0.0f;
      t = 0.0f;

      if (a < 1e-6f && e < 1e-6f)
        return vrLength(r);

      if (a < 1e-6f) {
        t = std::clamp(f / e, 0.0f, 1.0f);
      } else {
        const float c = vrDot(d1, r);

        if (e < 1e-6f) {
          s = std::clamp(-c / a, 0.0f, 1.0f);
        } else {
          const float b = vrDot(d1, d2), denom = a * e - b * b;
          s = denom > 1e-6f ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
          t = (b * s + f) / e;

          if (t < 0.0f) {
            t = 0.0f;
            s = std::clamp(-c / a, 0.0f, 1.0f);
          } else if (t > 1.0f) {
            t = 1.0f;
            s = std::clamp((b - c) / a, 0.0f, 1.0f);
          }
        }
      }

      return vrLength((p0 + d1 * s) - (q0 + d2 * t));
    }

    void gunRoundEnd(GunRound& r, const char* what, const VrVector3& at, const std::string& detail) {
      const float u = VrGameUnitsPerMetre;
      r.live = false;

      if (r.nearest < 1e8f) {
        g_gunBurst.nearSum += r.nearest;
        g_gunBurst.nearN++;
      }

      if (g_gunRoundLogs < 60 || (r.no % 25) == 0) {
        g_gunRoundLogs++;
        Logger::info(str::format("VR: Heli gun round #", r.no, " (", r.k == 0 ? "minigun" : r.blast ? "cannon" : "gun", "): sent to the sight's point ", r.aimDist, " m away (",
          r.aimMet ? "the sight's ray met something there" : "nothing met: 300 m out", "), lifted ", r.lift, " m for its fall, ", r.spread, " mrad off by the cone, the aircraft at ",
          r.craftSpeed, " m/s; ", what, " after ", r.age, " s, ", vrLength(at - r.from) / u, " m: ", detail, "; ", vrLength(at - r.aim) / u, " m from the aimed point",
          r.nearestId ? str::format("; the nearest character to its path 0x", std::hex, r.nearestId, std::dec, " at ", r.nearest, " m off its capsule") : std::string("; no character near its path"),
          str::format("; its way ", r.wayPitch, " degrees up (the gun's line ", r.gunPitch, ", ", r.wayOff, " degrees between them)")));
      }
    }

    // 06/12 (logs-0412 060259: our cannon's blasts L13484-13985 on 0xd0126fe / 0xd01271c, base 0xd00ed4f = XRE's
    // XRocketVPlatformRepairBot 'XRE Service Bot' of the platform 0xd012703 / 0xd012718; then 0xd0126fe's BeamLaserProjectile
    // 0x14b0f on our hull L13734-14038, DESTROYED L14041): a character of XRE's own (its reference or its base from XRocket.esp)
    bool xreOwnActor(uintptr_t a) {
      if (!a || g_xreIndex < 0 || !VrGameMemory::readable(a + RefBaseForm, 4) || !VrGameMemory::readable(a + VrGame::FormId, 4))
        return false;

      const uint32_t refId = readField<uint32_t>(a, VrGame::FormId);
      const uintptr_t base = readField<uintptr_t>(a, RefBaseForm);
      const uint32_t baseId = base && VrGameMemory::readable(base + VrGame::FormId, 4) ? readField<uint32_t>(base, VrGame::FormId) : 0u;
      return (refId >> 24) == uint32_t(g_xreIndex) || (baseId >> 24) == uint32_t(g_xreIndex);
    }

    // the first of XRE's characters (as above) whose torso is within `metres` of `at`; 0 = none
    uint32_t xreOwnActorNear(const VrVector3& at, float metres) {
      const float u = VrGameUnitsPerMetre;

      if (g_xreIndex < 0 || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, 3 * sizeof(uint32_t)))
        return 0;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      const uint32_t high = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      const uint32_t lower = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd + 8);
      const uint32_t end = lower >= high && lower <= 4096 ? lower : high;

      if (!actors || end > 4096 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t)))
        return 0;

      for (uint32_t i = 0; i < end; i++) {
        const uintptr_t a = actors[i];

        if (!a || !VrGameMemory::readable(a + VrGame::RefLocation, sizeof(VrVector3)))
          continue;

        const VrVector3 torso = readField<VrVector3>(a, VrGame::RefLocation) + VrVector3 { 0.0f, 0.0f, 0.9f * u };

        if (vrLength(torso - at) <= metres * u && xreOwnActor(a))
          return readField<uint32_t>(a, VrGame::FormId);
      }

      return 0;
    }

    // a blast of the Apache's cannon (the shared helper, on the game's loop); never next to our own aircraft
    void gunRoundBlast(const VrVector3& at, uint32_t no, const VrVector3& eyes) {
      const float radius = heliCannonBlastNow();

      if (radius <= 0.0f || g_heliCannonBlastDamage <= 0.0f)
        return;

      // 06/12: never on XRE's own characters (its platform's Service Bots answer a hurt with their lasers at the aircraft)
      if (const uint32_t bot = xreOwnActorNear(at, radius + 1.0f)) {
        static uint32_t botLogs = 0;

        if (botLogs < 20 && ++botLogs)
          Logger::info(str::format("VR: Heli guns: the cannon's round #", no, ": no blast, XRE's own character 0x", std::hex, bot, std::dec,
            " (its platform's Service Bot) within ", radius + 1.0f, " m of it (they shoot back)"));
        return;
      }

      if (vrLength(at - eyes) < (radius + 6.0f) * VrGameUnitsPerMetre) {
        static uint32_t nearLogs = 0;

        if (nearLogs < 10 && ++nearLogs)
          Logger::info(str::format("VR: Heli guns: the cannon's round #", no, " ended ", vrLength(at - eyes) / VrGameUnitsPerMetre, " m from our eyes: no blast (never on our own aircraft or its riders)"));
        return;
      }

      const float damage = g_heliCannonBlastDamage;
      vrNvseRunOnMainLoop([at, radius, damage, no] { vrOwnCarBlast(at, radius, damage, 20.0f, 0.5f, "the Apache's cannon", no); }, "the Apache's cannon's blast");
    }

    // each frame: our rounds flown and swept; the aircraft's velocity; the burst's summary
    void gunRoundsTick(const VrVector3& eyes, float dt, bool firing) {
      const float u = VrGameUnitsPerMetre;
      madeChecksTick();
      hitDeliveriesTick();    // 06/12 (delivery)
      ownRocketsTick(eyes);   // 06/12 own fire
      dt = std::clamp(dt, 0.0f, 0.1f);

      if (g_heliCraftHas && dt > 1e-4f)
        g_heliCraftVel = g_heliCraftVel * 0.7f + (eyes - g_heliCraftLast) * (0.3f / dt);

      g_heliCraftLast = eyes;
      g_heliCraftHas = true;
      bool any = false;

      for (const GunRound& r : g_gunRounds)
        any = any || r.live;

      if (any) {
        // the characters near: their capsules, once a frame
        GunTarget targets[96];
        uint32_t count = 0;
        const uintptr_t self = player();

        // 05/12 guns round 2 (log 052225: 0 of 62 rounds met anyone; the list was the HIGH process only, the actors near the player): every
        // loaded level (high, middle-high, middle-low: their ends at +0x20 + level * 4), so the far ones are targets too
        if (VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) && VrGameMemory::readable(VrGame::ProcessHighEnd, 3 * sizeof(uint32_t))) {
          auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
          const uint32_t high = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
          const uint32_t lower = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd + 8);
          const uint32_t end = lower >= high && lower <= 4096 ? lower : high;

          if (actors && end <= 4096 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t))) {
            for (uint32_t i = 0; i < end && count < std::size(targets); i++) {
              const uintptr_t a = actors[i];

              if (!a || a == self || !VrGameMemory::readable(a + 0x190, 4) || !VrGameMemory::readable(a + VrGame::RefLocation, sizeof(VrVector3)))
                continue;

              const uint8_t type = readField<uint8_t>(a, VrGame::FormType);
              const uint32_t life = readField<uint32_t>(a, VrGame::ActorLifeState);

              if ((type != 59 && type != 60) || (life != 0 && life != 3) || readField<uint8_t>(a, 0x18D) != 0 || vrNetIsPeerCharacter(a))   // alive, not a teammate / peer
                continue;

              // 06/12 (logs-0412 060259, see xreOwnActor): XRE's own characters (its platforms' Service Bots) are never our rounds' targets
              if (xreOwnActor(a)) {
                static uint32_t s_xreSkipLogs = 0;

                if (s_xreSkipLogs < 10 && ++s_xreSkipLogs)
                  Logger::info(str::format("VR: Heli guns: XRE's own character 0x", std::hex, readField<uint32_t>(a, VrGame::FormId), std::dec,
                    " (its platform's Service Bot or the like) is not a target: our rounds pass it"));
                continue;
              }

              const VrVector3 feet = readField<VrVector3>(a, VrGame::RefLocation);

              if (vrLength(feet - eyes) > 1600.0f * u || vrLength(feet - eyes) < 8.0f * u)   // round 2: riders (within 8 m) never targets
                continue;

              GunTarget& t = targets[count++];
              t.a = a;
              t.id = readField<uint32_t>(a, VrGame::FormId);
              t.creature = type == 60;
              t.lo = feet + VrVector3 { 0.0f, 0.0f, (t.creature ? 0.3f : 0.25f) * u };
              t.hi = feet + VrVector3 { 0.0f, 0.0f, (t.creature ? 1.3f : 1.6f) * u };
              t.radius = t.creature ? 0.6f : 0.35f;
            }
          }
        }

        const float splash = heliGunSplashNow();

        for (GunRound& r : g_gunRounds) {
          // 06/12 (delays): pieces of at most 120 m (our ray refuses over 150 m: the fast / instant rounds)
          const uint32_t pieces = r.live ? uint32_t(std::clamp(std::ceil(vrLength(r.vel) * dt / (120.0f * u)), 1.0f, 16.0f)) : 0u;
          const float sdt = pieces ? dt / float(pieces) : 0.0f;

          for (uint32_t piece = 0; piece < pieces && r.live; piece++) {
          r.prev = r.pos;
          r.vel.z -= r.fall * sdt;
          r.pos = r.pos + r.vel * sdt;
          r.age += sdt;
          const VrVector3 seg = r.pos - r.prev;
          const float segLen = vrLength(seg);

          // the world along this frame's piece
          float worldM = 1e9f;
          HullHit met;

          if (segLen > 1e-3f && !hullRay(r.prev, r.pos, eyes, worldM, met))
            worldM = 1e9f;

          // the characters: the first whose capsule (with the splash) this piece passes, before the world
          float bestS = worldM < 1e8f ? worldM * u / std::max(segLen, 1e-3f) : 2.0f;
          const GunTarget* hit = nullptr;
          float hitDist = 0.0f, hitT = 0.0f;

          for (uint32_t i = 0; i < count; i++) {
            const GunTarget& t = targets[i];
            float s = 0.0f, tt = 0.0f;
            const float d = segmentDistance(r.prev, r.pos, t.lo, t.hi, s, tt) / u;
            const float clear = d - t.radius;

            if (clear < r.nearest) {
              r.nearest = std::max(0.0f, clear);
              r.nearestId = t.id;
            }

            if (clear <= splash && s < bestS) {
              bestS = s;
              hit = &t;
              hitDist = clear;
              hitT = tt;
            }
          }

          if (hit) {
            const VrVector3 at = r.prev + seg * bestS;
            const VrVector3 torso = hit->lo + (hit->hi - hit->lo) * std::clamp(hitT, 0.35f, 0.75f);
            const VrVector3 way = xreUnit(torso - at + xreUnit(seg, { 0.0f, 1.0f, 0.0f }) * (0.5f * u), xreUnit(seg, { 0.0f, 1.0f, 0.0f }));
            const bool direct = hitDist <= 0.0f;
            if (direct)
              g_gunBurst.direct++;
            else
              g_gunBurst.splash++;

            const bool shot = heliGameShot(r.k, torso - way * (1.0f * u), way, hit->a);   // 06/12: + the character (its hit delivered)
            // 06/12 (delays): the round's flight; the trigger's first hit; the character watched until it dies
            g_gunBurst.flight.add(r.age);

            if (g_gunBurst.firstHit < 0.0f) {
              g_gunBurst.firstHit = float(steadyNow() - g_gunBurst.startAt);
              g_gunBurst.missedBeforeFirst = g_gunBurst.world + g_gunBurst.out;   // 06/12: the rounds that ended elsewhere before it
            }

            {
              DeathWatch& w = g_deathWatch[g_deathNext++ % std::size(g_deathWatch)];
              w.a = hit->a;
              w.id = hit->id;
              w.at = steadyNow();
              w.zeroAt = 0.0;   // 06/12
              w.live = true;
            }

            gunRoundEnd(r, direct ? "HIT a character" : "passed a character within the splash", at,
              str::format(hit->creature ? "creature 0x" : "NPC 0x", std::hex, hit->id, std::dec, direct ? " (inside its capsule)" : str::format(" (", hitDist, " m off its capsule)"),
                shot ? ": the game's round fired at its torso from 1 m" : ": the game's round could NOT be fired"));

            if (r.blast)
              gunRoundBlast(at, r.no, eyes);
            continue;
          }

          if (worldM < 1e8f) {
            const VrVector3 dir = xreUnit(seg, { 0.0f, 1.0f, 0.0f });
            const VrVector3 at = r.prev + dir * (worldM * u);
            g_gunBurst.world++;
            const bool shot = g_heliGunImpacts && heliGameShot(r.k, at - dir * (1.0f * u), dir);
            gunRoundEnd(r, "met the world", at, str::format(hullHitText(met, worldM), shot ? "; the game's round fired at it from 1 m (its marks)" : ""));

            if (r.blast)
              gunRoundBlast(at, r.no, eyes);
            continue;
          }

          if (r.age > 4.0f || vrLength(r.pos - r.from) > 1500.0f * u) {
            g_gunBurst.out++;
            HullHit under;
            float down = 0.0f;
            const bool ground = hullRay(r.pos, r.pos - VrVector3 { 0.0f, 0.0f, 140.0f * u }, eyes, down, under);
            gunRoundEnd(r, "out of range", r.pos, ground ? str::format("nothing met; the ground ", down, " m under where it ended") : std::string("nothing met; no ground within 140 m under where it ended"));
          }
          }
        }
      }

      // 06/12 (delays): the game's rounds of our hits gone (resolved); the characters we hit dying
      {
        using FormByIdFn = void* (__cdecl*)(uint32_t id);
        static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
        const double now = steadyNow();

        for (ResolveWatch& w : g_resolveWatch) {
          if (!w.live)
            continue;

          const uintptr_t p = usable && w.id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(w.id)) : 0;

          if (p != w.p) {
            g_gunBurst.resolve.add(float(now - w.at));
            w.live = false;
          } else if (now - w.at > 2.0) {
            w.live = false;
          }
        }

        for (DeathWatch& w : g_deathWatch) {
          if (!w.live)
            continue;

          const uintptr_t p = usable && w.id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(w.id)) : 0;

          if (p != w.a || !VrGameMemory::readable(p + VrGame::ActorLifeState, 4) || now - w.at > 10.0) {   // 06/12: 10 s (was 6)
            w.live = false;
            continue;
          }

          const uint32_t life = readField<uint32_t>(p, VrGame::ActorLifeState);

          if (life == 1 || life == 2) {   // dying / dead
            g_gunBurst.death.add(float(now - w.at));
            double zeroAt = 0.0;
            {
              std::lock_guard<std::mutex> lock(g_heliOwnLock);
              zeroAt = w.zeroAt;
            }

            if (zeroAt > 0.0)   // 06/12: its health at nought (our delivered hit) -> the game's life state dying
              g_gunBurst.zeroDying.add(float(now - zeroAt));

            w.live = false;
          }
        }
      }

      // the burst's summary once it has stopped and its rounds are done
      if (!firing && !any && g_gunBurst.fired > 0) {
        static uint32_t burstLogs = 0;

        if (burstLogs < 80 && ++burstLogs)
          Logger::info(str::format("VR: Heli guns: burst summary: ", g_gunBurst.fired, " rounds; ", g_gunBurst.direct, " hit a character, ", g_gunBurst.splash,
            " passed one within the splash (", heliGunSplashNow(), " m), ", g_gunBurst.world, " met the world, ", g_gunBurst.out, " went out of range; the game's rounds fired for them ",
            g_gunBurst.gameShots, "; the nearest character to a path on average ", g_gunBurst.nearN ? g_gunBurst.nearSum / g_gunBurst.nearN : -1.0f, " m (cone ", heliGunSpreadNow(), " mrad)"));

        if (burstLogs < 80 && (g_gunBurst.flight.n || g_gunBurst.made.n))
          Logger::info(str::format("VR: Heli guns: delays (least / mean / most): the first round (on the trigger's frame) to the first hit ", g_gunBurst.firstHit >= 0.0f ? str::format(int(g_gunBurst.firstHit * 1000.0f), " ms (",
            g_gunBurst.missedBeforeFirst, " rounds ended in the world before it)") : std::string("-"),
            "; our round's flight to a character ", g_gunBurst.flight.text(), "; our hit -> the game's round made ", g_gunBurst.made.text(), "; made -> gone (every game round of ours, the world's impact rounds too) ",
            g_gunBurst.resolve.text(), "; our hit -> the character dying ", g_gunBurst.death.text(), " (speed: ", heliGunSpeedMode() == 0 ? "Forefront's" : heliGunSpeedMode() == 1 ? "fast" : "instant", ")"));

        // 06/12 (delivery): what became of the rounds of our character hits
        if (burstLogs < 80 && (g_gunBurst.direct + g_gunBurst.splash > 0 || g_delivery.forHits.load() || g_delivery.delivered.load() || g_delivery.byThemselves.load()))
          Logger::info(str::format("VR: Heli guns: hits delivered: our character hits ", g_gunBurst.direct + g_gunBurst.splash, "; the game's rounds made for them ",
            g_delivery.forHits.load(), "; landed by themselves before ours ", g_delivery.byThemselves.load(), "; delivered by us (the game's Actor::CombatHit) ",
            g_delivery.delivered.load(), "; not delivered ", g_delivery.notDelivered.load(), "; health taken in ", g_delivery.healthTaken.load(), " (",
            float(g_delivery.hpTenths.load()) / 10.0f, " HP); killed by them ", g_delivery.killed.load(), "; the rounds' process level high ", g_delivery.roundHigh.load(),
            ", other ", g_delivery.roundOther.load(), "; health at nought -> dying ", g_gunBurst.zeroDying.text()));

        else if (burstLogs < 80)
          Logger::info("VR: Heli guns: hits delivered: no character hit in this burst (nothing to deliver; its rounds met the world or went out of range)");

        g_delivery.forHits = 0;
        g_delivery.byThemselves = 0;
        g_delivery.delivered = 0;
        g_delivery.notDelivered = 0;
        g_delivery.healthTaken = 0;
        g_delivery.killed = 0;
        g_delivery.roundHigh = 0;
        g_delivery.roundOther = 0;
        g_delivery.hpTenths = 0;
        g_gunBurst = GunBurstStats { };
      }
    }

    // the sight's point as where a round fired now lands (with its fall), when the sight's ray met nothing (10 times a second)
    void gunCcip(VrVector3& point, const VrVector3& eyes, float dt) {
      const uint32_t model = vrOptionsVertibirdModel();
      const float u = VrGameUnitsPerMetre;
      float speed = 600.0f, fall = 9.81f;
      gunBallistics(std::clamp(g_heliSlotNow, 0, 1), model, speed, fall);

      if (!g_heliGunCcip || !heliGunSimOn() || g_heliReticleHas || fall <= 0.0f) {
        g_ccipHas = false;
        return;
      }

      g_ccipWait -= dt;

      if (g_ccipWait <= 0.0f) {
        g_ccipWait = 0.1f;
        g_ccipHas = false;
        const VrVector3 start = g_heliPointsOk ? g_heliGuns[0] : g_heliXreMuzzle;
        const VrVector3 toAim = point - start;
        const float dist = vrLength(toAim), t0 = dist / (speed * u);
        VrVector3 vel = xreUnit(toAim + VrVector3 { 0.0f, 0.0f, 0.5f * fall * t0 * t0 * u }, { 0.0f, 1.0f, 0.0f }) * (speed * u);
        VrVector3 pos = start;

        for (int i = 0; i < 30 && vrLength(pos - start) < 1500.0f * u; i++) {
          const VrVector3 prev = pos;
          vel.z -= fall * u * 0.1f;
          pos = pos + vel * 0.1f;
          float m = 0.0f;
          HullHit met;

          if (hullRay(prev, pos, eyes, m, met)) {
            g_ccipPoint = prev + xreUnit(pos - prev, { 0.0f, 1.0f, 0.0f }) * (m * u);
            g_ccipHas = true;
            break;
          }
        }
      }

      if (g_ccipHas)
        point = g_ccipPoint;
    }

    // One of our own rounds: asked of the player's FireWeapon, moved by vrAircraftHeliOwnShot to XRE's gun place along the sight's way
    // within the gun's spread; its streak drawn from the drawn gun (its pod's tube for a rocket)
    bool heliOwnFire(const HeliGun& gun, uint32_t index) {
      // 05/12 guns: the guns' rounds our own (d3d9.vrHeliGunSim); the rockets still the game's
      if (gun.own != 2 && heliGunSimOn())
        return gunRoundFire(gun, index);

      static void* scripts[3] = { };
      static bool  tried[3] = { };
      const int k = std::clamp(gun.own, 0, 2);

      if (!tried[k]) {
        tried[k] = true;
        const std::string text = str::format("ref rWho\nref rWeapon\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n",
          "let rWeapon := GetFormFromMod \"FalloutNV.esm\" \"", std::hex, (g_heliOwnForm[k] & 0x00FFFFFFu), std::dec, "\"\nplayer.FireWeapon rWeapon\nEnd\n");
        scripts[k] = vrNvseCompile(text.c_str());
        Logger::info(str::format("VR: Heli weapons: our own rounds of the ", gun.name, ": FalloutNV.esm weapon ", std::hex, g_heliOwnForm[k], std::dec,
          scripts[k] ? " (its FireWeapon script compiled)" : " - its FireWeapon script did NOT compile: it cannot fire"));
      }

      uintptr_t self = player();

      if (!scripts[k] || !self || !g_heliXreMuzzleKnown || !g_heliAimed)
        return false;

      VrVector3 from = g_heliXreMuzzle;
      VrVector3 way = xreUnit(g_heliAim - from, { 0.0f, 1.0f, 0.0f });
      // 05/12 C: started this far along their way, clear of XRE's unseen collider (a 4.3 x 5.3 x 6.5 m box round the player whose OnHit
      // took our own rounds for hits: 33 a stage); never past 60 % of the way to the sight's point; their streak still from the drawn gun
      from = from + way * (std::min(g_heliShotClear * VrGameUnitsPerMetre, 0.6f * vrLength(g_heliAim - from)));
      g_heliOwnShotAt = steadyNow();
      // the spread: a point in a cone of the gun's width
      static uint32_t seed = 0x12345u;
      auto random = [] () { seed = seed * 1664525u + 1013904223u; return float((seed >> 8) & 0xFFFF) / 65535.0f; };
      const float angle = random() * 6.2831853f, cone = 0.5f * HeliSpread[k] * std::sqrt(random());
      const VrVector3 side = xreUnit(xreCross(way, { 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f });
      const VrVector3 lift = xreCross(side, way);
      way = xreUnit(way + side * (std::cos(angle) * cone) + lift * (std::sin(angle) * cone), way);

      {
        std::lock_guard<std::mutex> lock(g_heliOwnLock);
        HeliOwnShot& s = g_heliOwnPending[g_heliOwnCount % 8];
        s.form = g_heliOwnForm[k] & 0x00FFFFFFu;
        s.from = from;
        s.way  = way;
        s.at   = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        s.target = 0;   // 06/12 (delivery): no character
        s.targetId = 0;
        g_heliOwnCount++;
      }

      if (!vrNvseRunRefNumbers(scripts[k], reinterpret_cast<void*>(self), 0.0f, 0.0f, 0.0f))
        return false;

      g_heliOwnAsked++;

      // its streak, from the drawn gun / tube toward the same point
      if (g_heliPointsOk) {
        const VrVector3 start = k == 2 ? g_heliTubes[index % 8] : g_heliGuns[index & 1];
        HeliTracer& t = g_heliTracers[g_nextHeliTracer++ % std::size(g_heliTracers)];
        t.from  = start;
        t.way   = xreUnit(g_heliAim - start, way);
        t.age   = 0.0f;
        t.speed = HeliRoundSpeed * VrGameUnitsPerMetre;
        t.fall  = 0.0f;
        t.fresh = true;
      }

      return true;
    }

    const HeliGun* heliGunOf(uint32_t model, int slot) {
      if (vrJetIs(model))
        return slot == 0 ? &JetGun : &JetMissiles;   // 05/12 jet B

      if (model == 12)
        return slot == 0 ? &LittleBirdMinigun : nullptr;

      return model == 13 ? (slot == 0 ? &ApacheCannon : &ApacheRockets) : nullptr;
    }

    void heliFlareDrop() {
      // two hot streaks (our tracer) thrown down and back from the belly, left and right
      const VrVector3 up = { 0.0f, 0.0f, 1.0f };
      const VrVector3 forward = xreUnit(xreCross(up, g_heliRight), { 0.0f, 1.0f, 0.0f });

      for (int side = -1; side <= 1; side += 2) {
        HeliTracer& t = g_heliTracers[g_nextHeliTracer++ % std::size(g_heliTracers)];
        t.from  = g_heliBelly;
        t.way   = xreUnit(forward * -0.5f + g_heliRight * (0.6f * float(side)) - up * 0.62f, { 0.0f, 0.0f, -1.0f });
        t.age   = 0.0f;
        t.speed = 1750.0f;
        t.fall  = 0.0f;
        t.fresh = true;
      }
    }
  }


  bool vrAircraftHeliArms(const VrHeliArmsIn& in, float dt, VrHeliArmsOut& out) {
    out = VrHeliArmsOut { };
    heliBlastTick();   // 05/12 B3
    const uint32_t model = vrOptionsVertibirdModel();

    if (!g_heliWeaponsOn || (model != 12 && model != 13 && !vrJetIs(model))) {
      g_heliArms.model = -1;
      return false;
    }

    HeliArms& a = g_heliArms;

    if (a.model != int32_t(model)) {
      a = HeliArms { };
      a.model = int32_t(model);

      for (int s = 0; s < 2; s++)
        if (const HeliGun* gun = heliGunOf(model, s))
          a.rounds[s] = gun->magazine;

      for (uint32_t w = 0; w < 16; w++)
        a.madeSeen[w] = g_heliRoundsMade[w];

      Logger::info(str::format("VR: Heli weapons: ", vrJetIs(model) ? "the jet: the gun (1200 rpm, 60 a load, 2 s; the .50 round), the missiles (2 a load, 7 s; guided with a lock, rockets without)"
        : model == 12 ? "the Little Bird: the minigun (XRE's 20 mm; 750 rpm, heat 0.07 a shot, cooling 0.5/s, 2 s overheated)"
        : "the Apache: the chin cannon (XRE's 20 mm, aimed by the head; 600 rpm, 30 a magazine, 2 s reload) and the rockets (XRE's 70 mm; 8 a load, 8 s reload)",
        "; flares 5 every 25 s (the left trigger, with the force flight); RT fires, A switches (d3d9.vrHeliWeapons)"));
    }

    const HeliGun* second = heliGunOf(model, 1);

    if (in.weaponPress && second) {
      a.slot ^= 1;
      a.pulses = 0;
      a.giveUpSaid = false;
      out.haptic[1] = 0.3f;
      Logger::info(str::format("VR: Heli weapons: A: the ", heliGunOf(model, a.slot)->name, " chosen"));

      if (vrJetIs(model) && g_heliSounds)   // 05/12 jet B: the game's weapon switch
        vrAudioOnce(34, "Data\\Sound\\fx\\FNVVR\\JatoVTOL\\arma_vehmil_tank_mechanics_handling_noise_met.wav", -6.0f, 1.0f);
    }

    const HeliGun& gun = *heliGunOf(model, a.slot);
    const int current = int32_t(xreGlobal(XreWeapon, 0.0f) + 0.5f);
    const bool own = g_heliOwnShots;
    g_heliSlotNow = a.slot;
    g_heliModelArmed = int32_t(model);
    a.pulseClock -= dt;

    if (!own && current != gun.xreWeapon && a.pulses < 10) {
      if (a.pulseClock <= 0.0f) {
        a.pulseOn = !a.pulseOn;
        a.pulseClock = a.pulseOn ? 0.1f : 0.25f;
        a.pulses += a.pulseOn ? 1 : 0;
      }

      out.weaponPulse = a.pulseOn;
    } else {
      if (!own && current != gun.xreWeapon && !a.giveUpSaid) {
        a.giveUpSaid = true;
        Logger::warn(str::format("VR: Heli weapons: XRE's weapon never became ", gun.xreWeapon, " (", gun.name, ") after 10 presses: it has ", current, "; firing it as it is"));
      }

      a.pulseOn = false;
    }

    // rounds made since the last frame, per XRE weapon: the magazines and the rockets
    for (int s = 0; s < 2; s++) {
      const HeliGun* g = heliGunOf(model, s);

      if (!g)
        continue;

      uint32_t w = uint32_t(std::clamp(g->xreWeapon, 0, 15));
      uint32_t made = g_heliRoundsMade[w] - a.madeSeen[w];
      a.madeSeen[w] = g_heliRoundsMade[w];

      if (s == a.slot)
        a.burstRounds += made;

      if (g->magazine > 0 && made > 0 && !own) {
        a.rounds[s] = std::max(0, a.rounds[s] - int32_t(made));

        if (a.rounds[s] == 0 && a.reload[s] <= 0.0f) {
          a.reload[s] = g->reload;
          out.haptic[1] = std::max(out.haptic[1], 0.25f);
          Logger::info(str::format("VR: Heli weapons: the ", g->name, " empty (", g->magazine, " made): reloading ", g->reload, " s"));
        }
      }

      if (a.reload[s] > 0.0f) {
        a.reload[s] -= dt;

        if (a.reload[s] <= 0.0f) {
          a.reload[s] = 0.0f;
          a.rounds[s] = g->magazine;
          Logger::info(str::format("VR: Heli weapons: the ", g->name, " reloaded (", g->magazine, ")"));

          if (g->own == 2 && g_heliSounds)
            vrAudioOnce(17, heliSound("ah_reload_end").c_str(), -6.0f, 1.0f);
        }
      }
    }

    // heat: added while it fires (heat a shot x its rounds a second), cooled always; at 1 overheated for its seconds
    if (a.overheat > 0.0f) {
      a.overheat -= dt;
      a.heat = gun.overheatSeconds > 0.0f ? std::max(0.0f, a.overheat / gun.overheatSeconds) : 0.0f;

      if (a.overheat <= 0.0f) {
        a.overheat = 0.0f;
        a.heat = 0.0f;
        Logger::info(str::format("VR: Heli weapons: the ", gun.name, " cooled: it fires again"));
      }
    } else {
      a.heat = std::max(0.0f, a.heat - gun.coolPerSec * dt);
    }

    const bool ready = (own || current == gun.xreWeapon) && a.overheat <= 0.0f && (gun.magazine == 0 || (a.rounds[a.slot] > 0 && a.reload[a.slot] <= 0.0f));
    const bool firing = in.fire && ready;
    out.fire = firing && !own;   // 05/12 B2: with our own rounds XRE's fire key is never pressed

    // 05/12 B2: our own rounds at the game's rate (the first at once), the magazines counted here
    if (own && firing) {
      if (!a.firingWas)
        a.shotClock = 1.0f;

      a.shotClock += gun.rpm / 60.0f * dt;
      int made = 0;

      while (a.shotClock >= 1.0f && made < 4 && (gun.magazine == 0 || a.rounds[a.slot] > 0)) {
        a.shotClock -= 1.0f;
        made++;

        // 05/12 jet B: the jet's missiles with a lock are ours (guided), without one its rockets
        const bool guided = vrJetIs(model) && a.slot == 1 && g_jetLock.state == 2;

        if (!(guided ? jetMissileLaunch(a.shotIndex++) : heliOwnFire(gun, a.shotIndex++)))
          continue;

        a.burstRounds++;
        a.rateRounds++;

        if (gun.own == 2 && g_heliSounds)
          vrAudioOnce(12 + (a.shotIndex & 3), heliSound(((a.shotIndex & 3) == 0 ? "ah_rocket_1" : (a.shotIndex & 3) == 1 ? "ah_rocket_2" : (a.shotIndex & 3) == 2 ? "ah_rocket_3" : "ah_rocket_4")).c_str(), -4.0f, 1.0f);

        if (gun.magazine > 0 && --a.rounds[a.slot] == 0) {
          a.reload[a.slot] = gun.reload;
          out.haptic[1] = std::max(out.haptic[1], 0.25f);
          Logger::info(str::format("VR: Heli weapons: the ", gun.name, " empty (", gun.magazine, " of our rounds): reloading ", gun.reload, " s"));

          if (gun.own == 2 && g_heliSounds)
            vrAudioOnce(16, heliSound("ah_reload_start").c_str(), -6.0f, 1.0f);
        }
      }
    }

    // 05/12 B2: the guns' sounds (start, loop while firing, stop), the rocket reload's end
    if (g_heliSounds && gun.own != 2) {
      const bool lb = gun.own == 0;

      if (firing && !a.soundFiring)
        vrAudioOnce(lb ? 7 : 10, heliSound(lb ? "lb_minigun_start" : "ah_cannon_start").c_str(), -3.0f, 1.0f);

      if (!firing && a.soundFiring)
        vrAudioOnce(lb ? 8 : 11, heliSound(lb ? "lb_minigun_stop" : "ah_cannon_stop").c_str(), -3.0f, 1.0f);

      vrAudioLoop(6, heliSound("lb_minigun_loop").c_str(), firing && lb, -3.0f, 1.0f);
      vrAudioLoop(9, heliSound("ah_cannon_loop").c_str(), firing && !lb, -3.0f, 1.0f);
      a.soundFiring = firing;
    } else {
      vrAudioLoop(6, heliSound("lb_minigun_loop").c_str(), false, -3.0f, 1.0f);
      vrAudioLoop(9, heliSound("ah_cannon_loop").c_str(), false, -3.0f, 1.0f);
      a.soundFiring = false;
    }

    // our rounds a minute, every 2 s of fire
    a.rateClock += firing ? dt : 0.0f;

    if (own && a.rateClock >= 2.0f) {
      static uint32_t rateLogs = 0;

      if (rateLogs < 40 && ++rateLogs)
        Logger::info(str::format("VR: Heli weapons: our ", gun.name, ": ", int(a.rateRounds / a.rateClock * 60.0f), " rounds a minute (the game's ", int(gun.rpm),
          "); asked ", g_heliOwnAsked, ", made ", g_heliOwnMade, " so far"));

      a.rateClock = 0.0f;
      a.rateRounds = 0;
    }

    if (firing && gun.heatPerShot > 0.0f) {
      a.heat += gun.heatPerShot * gun.rpm / 60.0f * dt;

      if (a.heat >= 1.0f) {
        a.heat = 1.0f;
        a.overheat = gun.overheatSeconds;
        out.haptic[1] = 0.6f;
        Logger::info(str::format("VR: Heli weapons: the ", gun.name, " OVERHEATED after ", a.burstTime, " s of fire (", a.burstRounds, " rounds): ", gun.overheatSeconds, " s"));
      }
    }

    // a burst's log: rounds, time, the rate against the game's
    if (firing) {
      if (!a.firingWas) {
        a.burstTime = 0.0f;
        a.burstRounds = 0;
      }

      a.burstTime += dt;
      a.burstHeat = a.heat;
    } else if (a.firingWas) {
      static uint32_t burstLogs = 0;
      // 05/12 round 11 (perf-0512): 'VR: Stats weapons' heli_bursts / heli_rounds, 'VR: Event vehicle_shot_summary'
      {
        const bool jet = vrOptionsVertibirdModel() == 14;   // 06/12 round 12: the VTOL jet apart
        vrStatsAdd(jet ? VrStatK::JetRounds : VrStatK::HeliRounds, double(a.burstRounds));

        if (!jet)
          vrStatsAdd(VrStatK::HeliBursts);

        vrStatsEvent("vehicle_shot_summary", str::format("vehicle=", jet ? "jet" : "heli", " rounds=", a.burstRounds, " seconds=", a.burstTime, " heat=", a.burstHeat));
      }

      if (burstLogs < 60 && ++burstLogs)
        Logger::info(str::format("VR: Heli weapons: burst of the ", gun.name, ": ", a.burstRounds, " rounds in ", a.burstTime, " s (",
          a.burstTime > 0.05f ? int(a.burstRounds / a.burstTime * 60.0f) : 0, " a minute; the game's ", int(gun.rpm), "), heat ", a.burstHeat,
          gun.magazine ? str::format(", ", a.rounds[a.slot], " of ", gun.magazine, " left") : std::string()));
    }

    a.firingWas = firing;

    // the flares: the left trigger (with the force flight), 5 a fifth of a second apart, then 25 s to recharge
    const bool cooling = a.flareCool > 0.0f;
    a.flareCool = std::max(0.0f, a.flareCool - dt);

    if (cooling && a.flareCool <= 0.0f) {
      out.haptic[0] = 0.35f;
      Logger::info("VR: Heli weapons: flares ready again");

      if (g_heliSounds)   // 05/12 jet B: the game's 'flares back online'
        vrAudioOnce(27, "Data\\Sound\\fx\\FNVVR\\HeliPessoal\\flares_online.wav", -4.0f, 1.0f);
    }

    if (in.flares && !a.ltWas && a.flaresLeft == 0) {
      if (a.flareCool <= 0.0f) {
        a.flaresLeft = HeliFlareCount;
        a.flareClock = 0.0f;
        Logger::info("VR: Heli weapons: FLARES");

        if (g_heliSounds)   // 05/12 jet B: the game's flares' release
          vrAudioOnce(26, "Data\\Sound\\fx\\FNVVR\\HeliPessoal\\flares_release.wav", -3.0f, 1.0f);
      } else {
        out.haptic[0] = 0.08f;
      }
    }

    a.ltWas = in.flares;

    if (a.flaresLeft > 0) {
      a.flareClock -= dt;

      if (a.flareClock <= 0.0f) {
        heliFlareDrop();
        a.flareClock = HeliFlareGap;
        a.flaresLeft--;
        out.haptic[0] = std::max(out.haptic[0], 0.2f);

        if (a.flaresLeft == 0)
          a.flareCool = HeliFlareCooldown;
      }
    }

    out.flaresUsed = true;
    return true;
  }


  bool vrAircraftHeliHud(VrHeliHud& out) {
    out = VrHeliHud { };
    const uint32_t model = vrOptionsVertibirdModel();
    const HeliArms& a = g_heliArms;

    if (!g_heliWeaponHudOn || !g_heliWeaponsOn || (model != 12 && model != 13 && !vrJetIs(model)) || a.model != int32_t(model))
      return false;

    // 05/12 jet B: what the jet's HUD and sight show
    if (vrJetIs(model)) {
      const VrJetState s = vrJetState();
      out.jet = true;
      out.jetHud = vrJetHudOn();
      out.vtol = s.vtol;
      out.going = s.going;
      out.boost = s.boost;
      out.stall = s.stall;
      out.arcade = s.arcade;
      out.speed = s.speed;
      out.climb = s.climb;
      out.throttle = s.throttle;
      out.lock = a.slot == 1 ? g_jetLock.state : 0;
      out.lockHeld = g_jetLock.held;
      out.gunRounds = a.rounds[0];
      out.missiles = a.rounds[1];
      out.gunReload = a.reload[0];
      out.missileReload = a.reload[1];
      out.nose = g_jetNose;
      out.velocity = g_xreVars.velX ? VrVector3 { float(*g_xreVars.velX), float(*g_xreVars.velY), float(*g_xreVars.velZ) } : g_jetNose;
      out.target = g_jetLock.at;
    }

    const HeliGun& gun = *heliGunOf(model, a.slot);
    out.bar = gun.heatPerShot > 0.0f ? a.heat : gun.magazine > 0 ? float(a.rounds[a.slot]) / float(gun.magazine) : 1.0f;
    out.barHot = gun.heatPerShot > 0.0f;
    out.lines[0] = a.overheat > 0.0f ? str::format(gun.name, "  SUPERAQUECIDA") : a.reload[a.slot] > 0.0f
      ? str::format(gun.name, "  RECARGA ", int(a.reload[a.slot] + 0.99f), " s") : std::string(gun.name);
    out.colour[0] = a.overheat > 0.0f || a.reload[a.slot] > 0.0f ? 2 : 0;
    out.lines[1] = gun.heatPerShot > 0.0f ? std::string("CALOR") : str::format("MUNICAO ", a.rounds[a.slot], "/", gun.magazine);

    if (const HeliGun* other = heliGunOf(model, a.slot ^ 1)) {
      out.lines[2] = a.reload[a.slot ^ 1] > 0.0f ? str::format(other->name, " recarga ", int(a.reload[a.slot ^ 1] + 0.99f), " s")
                                                 : str::format(other->name, " ", a.rounds[a.slot ^ 1], "/", other->magazine, "  (A)");
      out.colour[2] = 0;
    }

    out.lines[3] = a.flaresLeft > 0 ? std::string("FLARES soltando") : a.flareCool > 0.0f ? str::format("FLARES ", int(a.flareCool + 0.99f), " s") : std::string("FLARES prontos (LT)");
    out.colour[3] = a.flareCool > 0.0f ? 1 : 0;
    const float base = xreGlobal(XreHealthBase, 0.0f), health = xreGlobal(XreHealth, 0.0f);
    const float hull = base > 1.0f ? std::clamp(health / base * 100.0f, 0.0f, 100.0f) : -1.0f;
    out.lines[4] = hull >= 0.0f ? str::format("CASCO ", int(hull + 0.5f), "%") : std::string("CASCO --");
    out.colour[4] = hull > 60.0f || hull < 0.0f ? 0 : hull > 25.0f ? 1 : 2;
    // 05/12 B2: the game's HUD: the numbers its sprites show
    out.model = model;
    out.slot = a.slot;
    out.heading = g_heliHudHeading;
    out.pitch = g_heliHudPitch;
    out.bank = g_heliHudBank;
    out.altitude = g_heliHudAlt;
    out.collective = g_heliStickNow[3];
    out.stickPitch = g_heliStickNow[0];
    out.stickYaw = g_heliStickNow[1];
    out.stickRoll = g_heliStickNow[2];
    out.hull = hull < 0.0f ? 1.0f : hull / 100.0f;
    out.heat = gun.heatPerShot > 0.0f ? a.heat : 0.0f;
    out.overheated = a.overheat > 0.0f;
    out.flaresReady = a.flareCool <= 0.0f && a.flaresLeft == 0;
    out.flareWait = a.flareCool;
    const int rocketSlot = model == 13 ? 1 : -1;
    out.rockets = rocketSlot >= 0 ? float(a.rounds[rocketSlot]) / float(ApacheRockets.magazine) : 0.0f;
    out.rocketReload = rocketSlot >= 0 ? a.reload[rocketSlot] : 0.0f;
    out.cannonRounds = model == 13 ? a.rounds[0] : 0;
    out.cannonReload = model == 13 ? a.reload[0] : 0.0f;
    return true;
  }


  // 05/12 B2: one of our own rounds just being made by the game (the projectile hook, the player's shot): its place and way ours
  bool vrAircraftHeliOwnShot(void* weapon, float& x, float& y, float& z, float& heading, float& pitch) {
    if (!weapon || !g_heliOwnShots || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon) + VrGame::FormId, 4))
      return false;

    const uint32_t id = readField<uint32_t>(reinterpret_cast<uintptr_t>(weapon), VrGame::FormId) & 0x00FFFFFFu;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::lock_guard<std::mutex> lock(g_heliOwnLock);

    for (uint32_t i = 0; i < 8; i++) {
      HeliOwnShot& s = g_heliOwnPending[(g_heliOwnCount + i) % 8];   // the oldest first

      if (s.form != id || now - s.at > 0.5)
        continue;

      g_gunBurst.made.add(float(now - s.at));   // 06/12 (delays): our ask -> the game's round made
      x = s.from.x;
      y = s.from.y;
      z = s.from.z;
      heading = std::atan2(s.way.x, s.way.y);
      g_heliLastSent = s.way;   // 05/12 guns: for the made round's check
      pitch = -std::asin(std::clamp(s.way.z, -1.0f, 1.0f));
      s.form = 0;
      g_heliOwnMade++;
      g_heliShotStash = HeliShotStash { s.target, s.targetId, s.at, true };   // 06/12 (delivery): for the made hook right after
      return true;
    }

    return false;
  }


  // ... and made: the game's speed (600 m/s, a missile's kept under the setting its update checks) and 3 km of reach
  void vrAircraftHeliOwnShotMade(void* form, void* made) {
    auto p = reinterpret_cast<uintptr_t>(made);
    auto f = reinterpret_cast<uintptr_t>(form);

    if (!p || !f || !VrGameMemory::readable(p + ProjectileRange, 4) || !VrGameMemory::readable(f + ProjectileFormSpeed, 4))
      return;

    const float mult = readField<float>(p, ProjectileSpeedMult), speed = readField<float>(f, ProjectileFormSpeed);
    static uint32_t logs = 0;

    if (mult > 0.25f && mult < 4.0f && speed > 1.0f) {
      float target = HeliRoundSpeed * VrGameUnitsPerMetre;
      const bool missile = (readField<uint32_t>(f, VrGame::FormId) & 0x00FFFFFFu) == 0x00001BB6u;
      const float cap = missile ? missileSpeedCap() : 0.0f;

      if (cap > 0.0f && target > cap)
        target = std::max(speed, cap);

      const float want = mult * target / speed;
      std::memcpy(reinterpret_cast<void*>(p + ProjectileSpeedMult), &want, sizeof(want));

      if (logs < 8 && ++logs)
        Logger::info(str::format("VR: Heli weapons: our round made: form speed ", speed / VrGameUnitsPerMetre, " m/s -> ", speed * want / VrGameUnitsPerMetre,
          " m/s (the game's ", HeliRoundSpeed, missile && cap > 0.0f ? ", a missile kept under its update's setting" : "", ")"));
    }

    const float reach = MissileReach;
    vrCrashProjectileWrite("helicopter round made (+0xD0 speed, +0xD4 reach)", p, readField<uint32_t>(p, VrGame::FormId));   // 06/12 crash 0x9D80E5 diag
    std::memcpy(reinterpret_cast<void*>(p + ProjectileRange), &reach, sizeof(reach));

    // 06/12 (delays): the game's round followed until its hit is resolved (it is gone)
    if (VrGameMemory::readable(p + VrGame::FormId, 4)) {
      ResolveWatch& w = g_resolveWatch[g_resolveNext++ % std::size(g_resolveWatch)];
      w.p = p;
      w.id = readField<uint32_t>(p, VrGame::FormId);
      w.at = steadyNow();
      w.live = w.id != 0;
    }

    // 06/12 (delivery): the round of a character hit of ours, handed to the game's loop by the guns' tick (deliverHit)
    {
      HeliShotStash stash;
      {
        std::lock_guard<std::mutex> lock(g_heliOwnLock);
        stash = g_heliShotStash;
        g_heliShotStash = HeliShotStash { };
      }

      if (stash.set && stash.target && stash.targetId && VrGameMemory::readable(p + VrGame::FormId, 4)) {
        HitDelivery d;
        d.p = p;
        d.pid = readField<uint32_t>(p, VrGame::FormId);
        d.a = stash.target;
        d.aid = stash.targetId;
        d.before = VrGameMemory::readable(stash.target + VrGame::ActorLifeState, 4) ? actorHealthNow(stash.target) : -1.0f;
        d.hitAt = stash.hitAt;
        d.madeAt = steadyNow();
        d.live = d.pid != 0;
        g_delivery.forHits++;
        std::lock_guard<std::mutex> lock(g_heliOwnLock);
        g_hitDeliveries[g_hitDeliveryNext++ % std::size(g_hitDeliveries)] = d;
      }
    }

    // 06/12 own fire: our rocket / missile followed until it bursts
    if ((readField<uint32_t>(f, VrGame::FormId) & 0x00FFFFFFu) == 0x00001BB6u) {
      OwnRocket& r = g_ownRockets[g_ownRocketNext++ % std::size(g_ownRockets)];
      r = OwnRocket { };
      r.p = p;
      r.id = VrGameMemory::readable(p + VrGame::FormId, 4) ? readField<uint32_t>(p, VrGame::FormId) : 0u;
      r.at = steadyNow();
      r.last = VrGameMemory::readable(p + VrGame::RefLocation, sizeof(VrVector3)) ? readField<VrVector3>(p, VrGame::RefLocation) : g_heliCraftLast;
      r.live = r.id != 0;
    }

    // 05/12 guns: checked a frame later (the way we sent / its own heading and pitch / its +0x104)
    {
      std::lock_guard<std::mutex> lock(g_heliOwnLock);
      MadeCheck& c = g_madeChecks[g_madeCheckNext++ % std::size(g_madeChecks)];
      c.p = p;
      c.id = VrGameMemory::readable(p + VrGame::FormId, 4) ? readField<uint32_t>(p, VrGame::FormId) : 0u;
      c.sent = g_heliLastSent;
      c.at = steadyNow();
      c.live = c.id != 0;
    }

    // 05/12 B3: a rocket of ours: the explosion's radius the game's (5 m) for the next 5 s (checked: the form's numbers are the .esm's)
    if (heliRocketShrinkOn() && (readField<uint32_t>(f, VrGame::FormId) & 0x00FFFFFFu) == 0x00001BB6u) {   // 05/12 guns: off by default (the game's 14.3 m)
      if (uintptr_t ex = heliMissileExplosion()) {
        const float damage = readField<float>(ex, ExplosionDamage), radius = readField<float>(ex, ExplosionRadius);
        const float want = g_heliRocketRadius * VrGameUnitsPerMetre;

        if (!g_heliBlastSet && damage == 200.0f && radius == 1000.0f) {
          g_heliBlastWas = radius;
          std::memcpy(reinterpret_cast<void*>(ex + ExplosionRadius), &want, sizeof(want));
          g_heliBlastSet = true;
          Logger::info(str::format("VR: Heli weapons: the missile explosion's radius ", radius / VrGameUnitsPerMetre, " -> ", g_heliRocketRadius,
            " m while our rockets fly (its damage ", damage, " = the game's 200)"));
        } else if (!g_heliBlastSet) {
          static bool said = false;

          if (!said) {
            said = true;
            Logger::warn(str::format("VR: Heli weapons: MissileExplosion reads damage ", damage, ", radius ", radius, " (not the .esm's 200 / 1000): its radius left alone"));
          }
        }

        if (g_heliBlastSet)
          g_heliBlastUntil = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + 5.0;
      }
    }
  }


  bool vrAircraftHeliForceModel() {
    // 05/12 jet B: the jet's own flight too (its flares on the left trigger, XRE's power unused)
    return heliForceModel(vrOptionsVertibirdModel()) || (vrJetIs(vrOptionsVertibirdModel()) && vrJetFlightOn());
  }


  void vrAircraftHeliHeadLook(const VrVector3& at, const VrVector3& forward) {
    g_heliHeadAt = at;
    g_heliHeadFwd = forward;
    g_heliHeadFrames = 3;
  }


  void vrAircraftSetHeliShots(bool own, uint32_t minigun, uint32_t cannon, uint32_t rockets, bool sounds, bool softLandings) {
    g_heliOwnShots = own;
    g_heliOwnForm[0] = minigun;
    g_heliOwnForm[1] = cannon;
    g_heliOwnForm[2] = rockets;
    g_heliSounds = sounds;
    g_heliSoftLandings = softLandings;
    Logger::info(str::format("VR: Heli weapons (05/12 B2): d3d9.vrHeliOwnShots ", own ? "on (our own rounds at the game's 750 / 600 / 350 a minute, 600 m/s, "
      "its spread; FalloutNV.esm weapons " : "off (XRE's guns fire", own ? str::format(std::hex, minigun, " / ", cannon, " / ", rockets, std::dec, ")") : std::string(")"),
      ", d3d9.vrHeliSounds ", sounds ? "on" : "off", ", d3d9.vrHeliSoftLandings ", softLandings ? "on (touchdowns up to 4 m/s, level: no loss)" : "off"));
  }


  void vrAircraftSetHeliWeapons(bool weapons, bool cannonHeadAim, bool hud) {
    g_heliWeaponsOn = weapons;
    g_heliCannonHeadAim = cannonHeadAim;
    g_heliWeaponHudOn = hud;
    Logger::info(str::format("VR: Heli weapons (05/12 build B): d3d9.vrHeliWeapons ", weapons ? "on (the game's loadouts: Little Bird minigun with heat; Apache chin cannon "
      "with a magazine + rockets 8 a load; flares 5 / 25 s)" : "off (XRE's weapons as before)", ", d3d9.vrHeliCannonHeadAim ", cannonHeadAim ? "on" : "off",
      ", d3d9.vrHeliWeaponHud ", hud ? "on" : "off"));
  }


  void vrAircraftNoteShot(void* shooter, void* form, float& x, float& y, float& z, float& heading, float& pitch) {
    g_heliMissileAsk.pending = false;
    g_heliNetStreak.has = false;

    // 06/12 own fire: every other shooter's round while we fly: who, its form, how far from us (the collider hits' log)
    if (g_piloting && shooter && shooter != reinterpret_cast<void*>(player()) && g_heliCraftHas) {
      ForeignShot& f = g_foreign[g_foreignNext++ % 16];
      const uintptr_t sh = reinterpret_cast<uintptr_t>(shooter), fm = reinterpret_cast<uintptr_t>(form);
      const uintptr_t base = VrGameMemory::readable(sh + RefBaseForm, 4) ? readField<uintptr_t>(sh, RefBaseForm) : 0;
      f.at = steadyNow();
      f.shooter = VrGameMemory::readable(sh + VrGame::FormId, 4) ? readField<uint32_t>(sh, VrGame::FormId) : 0u;
      f.base = base && VrGameMemory::readable(base + VrGame::FormId, 4) ? readField<uint32_t>(base, VrGame::FormId) : 0u;
      f.form = fm && VrGameMemory::readable(fm + VrGame::FormId, 4) ? readField<uint32_t>(fm, VrGame::FormId) : 0u;
      f.metres = vrLength(VrVector3 { x, y, z } - g_heliCraftLast) / VrGameUnitsPerMetre;
    }

    // 05/12 C (the 18:40:35 crash): only while piloting ours (the window closed on leaving: its clock stops there)
    if (!g_piloting || !g_xreCockpit) {
      g_gunLiveUntil = 0.0;
      return;
    }

    if (!shooter || g_gunClock > g_gunLiveUntil)
      return;

    XreGunFrame g;

    if (!xreGunFrame(g))
      return;

    VrVector3 at = { x, y, z };
    VrVector3 off = at - g.muzzle;

    // 22/11: an XRE Missiles.esp missile in the Shark: only what is DRAWN leaves from its pod's tube; the real one stays where XRE made it
    // (clear of XRE's own unseen Vertibird: rounds made under our belly hit it, 21/11), hidden while ours flies from the tube onto its line
    const bool sharkMissile = g_heliPointsOk && xreMissileForm(form) && vrLength(at - g_heliBelly) < 25.0f * VrGameUnitsPerMetre;

    if (sharkMissile) {
      VrVector3 w0 = { std::sin(heading) * std::cos(pitch), std::cos(heading) * std::cos(pitch), -std::sin(pitch) };
      g_heliMissileAsk.pending = true;
      g_heliMissileAsk.form  = form;
      g_heliMissileAsk.tube  = g_heliTubes[g_heliTube++ % 8];
      g_heliMissileAsk.start = at;
      g_heliMissileAsk.aim   = g_heliAimed ? g_heliAim : at + w0 * (300.0f * VrGameUnitsPerMetre);

      // 22/11 (co-op): the other players draw it from the same pod's tube, toward the same point
      VrVector3 toAim = g_heliMissileAsk.aim - g_heliMissileAsk.tube;
      float aimLength = vrLength(toAim);
      g_heliNetStreak.has  = true;
      g_heliNetStreak.from = g_heliMissileAsk.tube;
      g_heliNetStreak.way  = aimLength > 1.0f ? toAim * (1.0f / aimLength) : w0;
    }

    if (vrLength(off) > 10.0f * VrGameUnitsPerMetre)
      return;

    VrVector3 way = { std::sin(heading) * std::cos(pitch), std::cos(heading) * std::cos(pitch), -std::sin(pitch) };
    auto dot = [] (const VrVector3& a, const VrVector3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    static uint32_t notGun = 0;
    // 22/11 night (log 21:56, weapon 2: '51 / 151 / 201 things made near the gun not along its line (132 / 69 / 18 degrees off, from 1.28 m)';
    // 1.28 m = exactly where its rounds along the line were made): XRE's own rounds, left on XRE's way with no streak while the sight
    // showed the gun's line. A round of the same shooter as the rounds along the line is the gun's: turned to the sight's point too
    const bool alongLine = dot(way, g.way) >= 0.99f;
    const bool sameGun = !alongLine && g_gunShooter && shooter == g_gunShooter;

    if (!alongLine && !sameGun) {
      // 05/12 guns: who it is (a passenger, XRE's gunner?): its shooter, base and teammate flag; the collider's hits next to it not counted
      const uintptr_t sh = reinterpret_cast<uintptr_t>(shooter);
      g_heliCrewShotAt = steadyNow();
      g_heliCrewShooter = VrGameMemory::readable(sh + VrGame::FormId, 4) ? readField<uint32_t>(sh, VrGame::FormId) : 0u;

      if ((notGun % 50) == 0) {
        const uintptr_t base = VrGameMemory::readable(sh + RefBaseForm, 4) ? readField<uintptr_t>(sh, RefBaseForm) : 0;
        Logger::info(str::format("VR: Heli guns: a round made near our gun by another shooter: 0x", std::hex, g_heliCrewShooter, " (base 0x",
          base && VrGameMemory::readable(base + VrGame::FormId, 4) ? readField<uint32_t>(base, VrGame::FormId) : 0u, std::dec, ", form type ",
          VrGameMemory::readable(sh + 0x04, 1) ? int(readField<uint8_t>(sh, 0x04)) : -1, ", teammate ", VrGameMemory::readable(sh + 0x18D, 1) ? int(readField<uint8_t>(sh, 0x18D)) : -1,
          ", ", VrGameMemory::readable(sh + VrGame::RefLocation, 12) ? vrLength(readField<VrVector3>(sh, VrGame::RefLocation) - g_heliXreMuzzle) / VrGameUnitsPerMetre : -1.0f, " m from our gun)"));
      }

      if ((++notGun % 50) == 1)
        Logger::info(str::format("VR: Aircraft: helicopter sight: ", notGun, " things made near the gun not along its line (not taken; the last ", int(std::acos(std::clamp(dot(way, g.way), -1.0f, 1.0f)) * 57.3f),
                                 " degrees off, from ", vrLength(off) / VrGameUnitsPerMetre, " m; ", g_gunShooter ? "another shooter than the gun's" : "the gun's shooter not known yet", ")"));
      return;
    }

    if (alongLine) {
      if (shooter != g_gunShooter)
        Logger::info(str::format("VR: Aircraft: helicopter sight: weapon ", g.weapon, ": the gun's shooter (its creature) 0x", std::hex,
                                 VrGameMemory::readable(reinterpret_cast<uintptr_t>(shooter) + VrGame::FormId, 4) ? readField<uint32_t>(reinterpret_cast<uintptr_t>(shooter), VrGame::FormId) : 0u,
                                 std::dec, " learnt from a round along its line: its rounds off the line are turned to the sight too"));

      g_gunShooter = shooter;
      g_gunAlongLine++;

      // where it really made it: the gun's last good place (XRE's RPos is often stale)
      if (uintptr_t cockpitNode = reference3D(g_xreCockpit)) {
        VrVector3 fromCockpit = at - worldTranslation(cockpitNode);

        if (vrLength(fromCockpit) < 30.0f * VrGameUnitsPerMetre) {
          if (!g_gunGoodSeen || vrLength(VrVector3 { dot(fromCockpit, g.right), dot(fromCockpit, g.nose), dot(fromCockpit, g.up) } - g_gunGood) > 0.3f * VrGameUnitsPerMetre) {
            static uint32_t placeLogs = 0;

            if (placeLogs < 10 && ++placeLogs)
              Logger::info(str::format("VR: Aircraft: helicopter sight: weapon ", g.weapon, ": the gun's place learnt from where its round was made: ",
                                       dot(fromCockpit, g.right) / VrGameUnitsPerMetre, " m right, ", dot(fromCockpit, g.nose) / VrGameUnitsPerMetre, " m ahead, ",
                                       dot(fromCockpit, g.up) / VrGameUnitsPerMetre, " m up of the cockpit (was ", vrLength(off) / VrGameUnitsPerMetre, " m from the muzzle used)"));
          }

          g_gunGood = { dot(fromCockpit, g.right), dot(fromCockpit, g.nose), dot(fromCockpit, g.up) };
          g_gunGoodSeen = true;
        }
      }
    } else if ((++g_gunOffLine % 50) == 1) {
      Logger::info(str::format("VR: Aircraft: helicopter sight: weapon ", g.weapon, ": ", g_gunOffLine, " rounds of the gun's own shooter made off its line (the last ",
                               int(std::acos(std::clamp(dot(way, g.way), -1.0f, 1.0f)) * 57.3f), " degrees off, ", vrLength(off) / VrGameUnitsPerMetre,
                               " m from the muzzle used): turned to the sight's point as the others (", g_gunAlongLine, " along it so far)"));
    }

    // 05/12 build B: our gun's round counted (the personal helicopters' magazines, rockets and the bursts' log)
    g_heliRoundsMade[uint32_t(std::clamp(g.weapon, 0, 15))]++;

    // moved under the belly and turned to the sight's point (lifted by its fall)
    float speed = g.weapon == 1 ? 8000.0f : g.weapon == 2 ? 28000.0f : 15000.0f;
    bool falls = g.weapon == 1 || g.weapon == 2;

    // 21/11 (user: "shooting, I shot myself; that must never happen"; the log: the 70 mm round made under the belly gone in 0.05 s,
    // the aircraft 732 health down): under the belly is inside XRE's own (unseen) Vertibird's collision. The round itself now leaves
    // from XRE's muzzle (clear of it), turned to the sight's point; only its streak starts under the belly
    // 22/11: the Shark's from its two miniguns' muzzles in turn, a shot each
    VrVector3 streakFrom = g_heliPointsOk && !sharkMissile ? g_heliGuns[g_heliBarrel++ & 1]
                         : g_heliBelly + g_heliRight * ((g.weapon == 1 ? ((g_heliBarrel++ & 1) ? 0.35f : -0.35f) : 0.0f) * VrGameUnitsPerMetre);

    if (g_heliAimed) {
      VrVector3 from = at;
      VrVector3 to = g_heliAim;
      float distance = vrLength(to - from);

      uint32_t w = uint32_t(std::clamp(g.weapon, 0, 15));

      if (g_heliMeasured[w] && g_heliSpeed[w] > 100.0f && distance > 1.0f) {
        float time = distance / g_heliSpeed[w];
        to.z += 0.5f * g_heliFall[w] * time * time;
      }

      (void) falls;

      VrVector3 d = to - from;
      float length = vrLength(d);

      // never turned more than 10 degrees off XRE's own line (its round leaves clear of its collision along it); 22/11 night: a round of
      // the gun's made off its line, against the gun's line (the sight's), from where it was made
      // 05/12 build B: the Apache's chin cannon aimed by the head turns its rounds anywhere in the turret's reach
      if (length > 1.0f && !(g_heliCannonAiming && g.weapon == 2) && vrDot(d * (1.0f / length), sameGun ? g.way : way) < 0.985f) {
        static uint32_t keptLogs = 0;

        if (sameGun && keptLogs < 10 && ++keptLogs)
          Logger::info(str::format("VR: Aircraft: helicopter sight: weapon ", g.weapon, ": a round of the gun's made off its line NOT turned: the sight's point ",
                                   int(std::acos(std::clamp(vrDot(d * (1.0f / length), g.way), -1.0f, 1.0f)) * 57.3f), " degrees off the gun's line from where it was made"));

        length = 0.0f;
      }

      if (length > 1.0f) {
        d = d * (1.0f / length);
        static uint32_t movedLogs = 0;

        if (movedLogs < 8 && ++movedLogs)
          Logger::info(str::format("VR: Aircraft: helicopter round (weapon ", g.weapon, ") left from XRE's muzzle, turned ", int(std::acos(std::clamp(vrDot(d, way), -1.0f, 1.0f)) * 57.3f),
                                   " degrees to the sight's point ", distance / VrGameUnitsPerMetre, " m away (its streak from under the belly)"));

        if (!g_heliWatch.watching && !g_heliMeasured[w] && g_heliWatchFails[w] < 5) {   // 06/12: 5 gone before measured: no more tries
          g_heliWatch.pending = true;
          g_heliWatch.from = from;
          g_heliWatch.way = d;
          g_heliWatch.weapon = g.weapon;
        }

        x = from.x;
        y = from.y;
        z = from.z;
        heading = std::atan2(d.x, d.y);
        pitch = -std::asin(std::clamp(d.z, -1.0f, 1.0f));
        at = from;
        way = d;
      }
    }

    // its streak (none for the Shark's missile: drawn as itself)
    if (!sharkMissile) {
      HeliTracer& t = g_heliTracers[g_nextHeliTracer++ % std::size(g_heliTracers)];
      VrVector3 toward = g_heliAimed ? g_heliAim - streakFrom : way;
      float tl = vrLength(toward);
      t.from  = g_heliAimed ? streakFrom : at;
      t.way   = tl > 1.0f ? toward * (1.0f / tl) : way;
      t.age   = 0.0f;
      t.speed = speed;
      t.fall  = 0.0f;
      t.fresh = true;

      // 22/11 (co-op): the other players draw this round's streak from where ours starts
      g_heliNetStreak.has  = true;
      g_heliNetStreak.from = t.from;
      g_heliNetStreak.way  = t.way;
    }

    g_gunSeen.has = true;
    g_gunSeen.weapon = g.weapon;
    g_gunSeen.offset = { dot(off, g.right), dot(off, g.nose), dot(off, g.up) };
    g_gunSeen.way = { dot(way, g.right), dot(way, g.nose), dot(way, g.up) };

    if (g_gunShotLogs < 16 && ++g_gunShotLogs)
      Logger::info(str::format("VR: Aircraft: helicopter sight: weapon ", g.weapon, " shot from ", g_gunSeen.offset.x, " right, ", g_gunSeen.offset.y, " ahead, ",
        g_gunSeen.offset.z, " up (units) of XRE's muzzle as read; its way ", g_gunSeen.way.x, " right, ", g_gunSeen.way.y, " nose, ", g_gunSeen.way.z,
        " up (read: ", dot(g.way, g.right), ", ", dot(g.way, g.nose), ", ", dot(g.way, g.up), "); the sight follows the shot now"));
  }


  // 21/11: from the projectile hook: the biplane's rounds turned to the point seen through its ring sight
  void vrAircraftPlaneShot(void* projectile, float x, float y, float z, float& heading, float& pitch) {
    if (!g_ringAimOn || !projectile || projectile != g_p51Round)
      return;

    VrVector3 d = g_ringAim - VrVector3 { x, y, z };
    float l = vrLength(d);

    if (l < 1.0f)
      return;

    d = d * (1.0f / l);
    static uint32_t logs = 0;

    if (logs < 6 && ++logs)
      Logger::info(str::format("VR: Aircraft: biplane round turned to its ring sight's point, ", l / VrGameUnitsPerMetre, " m away"));

    heading = std::atan2(d.x, d.y);
    pitch = -std::asin(std::clamp(d.z, -1.0f, 1.0f));
  }


  namespace {
    // 22/11 (user: "the missiles sometimes don't explode; very high they don't reach the ground"): each missile of ours watched to its end
    struct MissileWatch {
      uint32_t    id = 0;
      VrVector3   start = { }, last = { };
      float       speed = 0.0f, range = 0.0f, age = 0.0f;
      bool        live = false, hit = false;
      const char* what = "";
    };
    MissileWatch g_missileWatch[8];
    uint32_t     g_nextMissileWatch = 0;
    uint32_t     g_missileEndLogs = 0;
    uint32_t     g_p51RoundsMade = 0;

    void missileFarther(void* made, const char* what) {
      auto p = reinterpret_cast<uintptr_t>(made);
      static uint32_t logs = 0;

      if (!VrGameMemory::readable(p + ProjectileRange, 4))
        return;

      float range = readField<float>(p, ProjectileRange);

      if (!(range > 0.0f && range < 1.0e7f) || range >= MissileReach) {
        if (logs < 8 && ++logs)
          Logger::info(str::format("VR: Aircraft: missiles: ", what, ": its range +0xD4 ", range, ", left as it is"));
        return;
      }

      std::memcpy(reinterpret_cast<void*>(p + ProjectileRange), &MissileReach, sizeof(MissileReach));

      if (logs < 8 && ++logs)
        Logger::info(str::format("VR: Aircraft: missiles: ", what, ": its range ", range / VrGameUnitsPerMetre, " -> ", MissileReach / VrGameUnitsPerMetre, " m"));
    }

    void missileWatch(void* made, void* form, const VrVector3& at, const char* what) {
      auto p = reinterpret_cast<uintptr_t>(made);

      if (!VrGameMemory::readable(p, 0x130) || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(form) + ProjectileFormSpeed, 4))
        return;

      MissileWatch& w = g_missileWatch[g_nextMissileWatch++ % std::size(g_missileWatch)];
      w.id    = readField<uint32_t>(p, VrGame::FormId);
      w.start = at;
      w.last  = at;
      w.speed = readField<float>(reinterpret_cast<uintptr_t>(form), ProjectileFormSpeed) * readField<float>(p, ProjectileSpeedMult);
      w.range = readField<float>(p, ProjectileRange);
      w.age   = 0.0f;
      w.hit   = false;
      w.what  = what;
      w.live  = w.id != 0;
    }

    // BSAudioManager (fnv-decomp units.json: its getter 0x00AD9060, 'mov eax, the manager; ret'); its playing list (SoundList, an NiTMap at
    // +0x54: hash size +0x58, count +0x60, fnv-decomp BSAudioManager.h) read for the diagnostic only
    uintptr_t audioManager() {
      static uintptr_t at = 1;

      if (at != 1)
        return at;

      at = 0;
      constexpr uintptr_t Get = 0x00AD9060;

      if (VrGameMemory::readable(Get, 6) && readField<uint8_t>(Get, 0) == 0xB8 && readField<uint8_t>(Get, 5) == 0xC3)
        at = readField<uint32_t>(Get, 1);

      Logger::info(str::format("VR: Aircraft: sounds: the game's audio manager ", at ? str::format("at 0x", std::hex, at) : std::string("NOT found (its getter not 'mov eax; ret')")));
      return at;
    }

    void missileWatchTick(float dt) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      for (MissileWatch& w : g_missileWatch) {
        if (!w.live)
          continue;

        w.age += dt;
        uintptr_t round = usable ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(w.id)) : 0;

        if (round && VrGameMemory::readable(round, 0x130) && w.age < 120.0f) {
          w.last = readField<VrVector3>(round, VrGame::RefLocation);
          w.hit = w.hit || readField<uint8_t>(round, ProjectileHasImpact) != 0;
          continue;
        }

        w.live = false;
        float went = vrLength(w.last - w.start);

        if (g_missileEndLogs < 40 && ++g_missileEndLogs)
          Logger::info(str::format("VR: Aircraft: missiles: ", w.what, " ended after ", w.age, " s: launched at height ", w.start.z / VrGameUnitsPerMetre, " m (world), ",
                                   w.speed / VrGameUnitsPerMetre, " m/s, range ", w.range / VrGameUnitsPerMetre, " m; went ", went / VrGameUnitsPerMetre, " m, last at ",
                                   w.last.x, " ", w.last.y, " ", w.last.z, " (", (w.last.z - w.start.z) / VrGameUnitsPerMetre, " m up); ",
                                   w.hit ? "it had hit something (impact data)" : went > 0.95f * w.range ? "at its RANGE END (no impact seen)" : "before its range, no impact seen (gone or exploded in the air)"));
      }

      // 22/11 (user: "sometimes the volume of the guns' shots on the airplane disappears"): while the P-51's guns fire, every 2 s: its rounds
      // made and the game's playing sounds
      static double sayAt = 0.0;
      static uint32_t roundsWas = 0, soundLogs = 0;
      double now = missileClock();

      if (g_gunsFiring && g_p51Round && now >= sayAt && soundLogs < 60) {
        sayAt = now + 2.0;
        uintptr_t manager = audioManager();
        bool readable = manager && VrGameMemory::readable(manager + 0x64, 4);
        uint32_t hash = readable ? readField<uint32_t>(manager, 0x58) : 0, count = readable ? readField<uint32_t>(manager, 0x60) : 0;
        soundLogs++;
        Logger::info(str::format("VR: Aircraft: sounds: the P-51's guns firing: ", g_p51RoundsMade - roundsWas, " rounds made in 2 s; the game's playing sounds ",
                                 readable ? str::format(count, " (its list's hash size ", hash, ")") : std::string("not read")));
        roundsWas = g_p51RoundsMade;
      }
    }
  }


  // From the projectile hook, right after the game made a round we moved: kept by its id to be measured
  void vrAircraftHeliTick() {
    heliBlastTick();   // 05/12 B3: the rockets' blast radius back in time, flying or not
    // 05/12 HUD round: the chosen personal aircraft's sounds asked ahead (called or not yet)
    const uint32_t chosen = vrOptionsVertibirdModel();

    if (chosen == 12 || chosen == 13 || vrJetIs(chosen))
      soundsPreload(chosen);
  }


  void vrAircraftSetHeliBlast(bool on, float radius) {
    g_heliRocketBlast = on;
    g_heliRocketRadius = std::clamp(radius, 1.0f, 20.0f);
    Logger::info(str::format("VR: Heli weapons (05/12 B3): d3d9.vrHeliRocketBlast ", on ? "on" : "off", ", d3d9.vrHeliRocketRadius ", g_heliRocketRadius,
      " m (the game's 5; FNV's missile 14.3 m; damage 200 in both)"));
  }


  // 05/12 guns: our own rounds' keys (the VR menu's rows win when chosen)
  void vrAircraftSetHeliGunSim(bool sim, float spreadMrad, bool drop, float splash, bool impacts, float cannonRadius, float cannonDamage, bool ccip, bool crewSafe) {
    g_heliGunSim = sim;
    g_heliGunSpread = std::clamp(spreadMrad, 0.0f, 30.0f);
    g_heliGunDrop = drop;
    g_heliGunSplash = std::clamp(splash, 0.0f, 3.0f);
    g_heliGunImpacts = impacts;
    g_heliCannonBlastRadius = std::clamp(cannonRadius, 0.0f, 15.0f);
    g_heliCannonBlastDamage = std::clamp(cannonDamage, 0.0f, 500.0f);
    g_heliGunCcip = ccip;
    g_heliCrewSafe = crewSafe;
    Logger::info(str::format("VR: Heli guns (05/12): d3d9.vrHeliGunSim ", sim ? "on (our own rounds: Forefront's speed and fall, swept against characters and the world each frame; a hit = the game's round fired at it from 1 m)"
      : "off (the game's rounds as before)", ", d3d9.vrHeliGunSpread ", g_heliGunSpread, " mrad, d3d9.vrHeliGunDrop ", drop ? "on" : "off", ", d3d9.vrHeliGunSplash ", g_heliGunSplash,
      " m, d3d9.vrHeliGunImpacts ", impacts ? "on" : "off", ", d3d9.vrHeliCannonBlastRadius ", g_heliCannonBlastRadius, " m / Damage ", g_heliCannonBlastDamage,
      " (vrOwnCarBlast), d3d9.vrHeliGunCcip ", ccip ? "on" : "off", ", d3d9.vrHeliCrewFireSafe ", crewSafe ? "on" : "off", "; the rockets' explosion ",
      g_heliRocketBlast ? str::format("shrunk to ", g_heliRocketRadius, " m while ours fly (d3d9.vrHeliRocketBlast)") : std::string("the game's own (MissileExplosion 14.3 m, 200; d3d9.vrHeliRocketBlast off)")));
  }

  bool  vrAircraftHeliGunSimKey()      { return g_heliGunSim; }
  int32_t vrAircraftHeliGunSpeedKey()  { return g_heliGunSpeedKey; }

  void vrAircraftSetHeliGunSpeed(int32_t mode) {
    g_heliGunSpeedKey = std::clamp(mode, 0, 2);
    Logger::info(str::format("VR: Heli guns (06/12): d3d9.vrHeliGunSpeed ", g_heliGunSpeedKey, g_heliGunSpeedKey == 0 ? " (Forefront's: 600 m/s, 960 the jet's, with their fall)"
      : g_heliGunSpeedKey == 1 ? " (fast: x2.5, with the fall)" : " (instant: 15 km/s, no fall)", "; the VR menu's row wins when chosen"));
  }
  float vrAircraftHeliGunSpreadKey()   { return g_heliGunSpread; }
  float vrAircraftHeliGunSplashKey()   { return g_heliGunSplash; }
  float vrAircraftHeliCannonBlastKey() { return g_heliCannonBlastRadius; }
  bool  vrAircraftHeliRocketShrinkKey(){ return g_heliRocketBlast; }


  void vrAircraftShotMade(void* form, void* made) {
    heliBlastTick();   // 05/12 B3
    // 22/11 (user: "the missiles too slow"): the P-51's missile, made by our shot's script (the game's MissileProjectile 0x1BB6, its
    // speed read from the form each frame: our raise of the form for the shot was undone before it ever moved), faster by its own
    // multiplier; XRE Missiles.esp's when their forms could not be raised (xreGiveMissiles)
    if (made && form && VrGameMemory::readable(reinterpret_cast<uintptr_t>(form) + VrGame::FormId, 4) && VrGameMemory::readable(reinterpret_cast<uintptr_t>(made), 0x40)) {
      uint32_t formId = readField<uint32_t>(reinterpret_cast<uintptr_t>(form), VrGame::FormId);
      VrVector3 madeAt = readField<VrVector3>(reinterpret_cast<uintptr_t>(made), VrGame::RefLocation);
      bool planeMissile = formId == 0x00001BB6u
        && (g_planeMissileFiring || (missileClock() <= g_planeMissileUntil && vrLength(madeAt - g_planeMissileFrom) < 40.0f * VrGameUnitsPerMetre));
      // 22/11 later: only while the helicopter's sight is up (its clock was 0 <= 0 from the start: every NPC's missile was taken)
      bool heliMissile = !planeMissile && g_gunLiveUntil > 0.0 && g_gunClock <= g_gunLiveUntil && xreMissileForm(form);

      if (planeMissile) {
        g_planeMissileSeen = true;
        g_planeMissileUntil = 0.0;
        projectileFaster(form, made, "the P-51's missile");
        missileFarther(made, "the P-51's missile");
        missileWatch(made, form, madeAt, "the P-51's missile");
      } else if (heliMissile) {
        if (readField<float>(reinterpret_cast<uintptr_t>(form), ProjectileFormSpeed) < 6000.0f)
          projectileFaster(form, made, "an XRE missile (its form not raised)");

        missileFarther(made, "an XRE missile");
        missileWatch(made, form, madeAt, "an XRE missile");
      }

      if (g_p51Round && form == g_p51Round)
        g_p51RoundsMade++;
    }

    // 22/11: the Shark's missile just made: ours from the tube
    if (g_heliMissileAsk.pending && made && form == g_heliMissileAsk.form && VrGameMemory::readable(reinterpret_cast<uintptr_t>(made), 0x40)) {
      g_heliMissileAsk.pending = false;
      HeliMissileShow& m = g_heliMissiles[g_nextHeliMissile++ % std::size(g_heliMissiles)];
      heliMissileEnd(m);
      m.id    = readField<uint32_t>(reinterpret_cast<uintptr_t>(made), VrGame::FormId);
      m.tube  = g_heliMissileAsk.tube;
      m.start = g_heliMissileAsk.start;
      m.aim   = g_heliMissileAsk.aim;
      m.age   = 0.0f;
      m.live  = m.id != 0;

      if (g_heliMissileLogs < 10 && ++g_heliMissileLogs)
        Logger::info(str::format("VR: Aircraft: the Shark's missile ", std::hex, m.id, std::dec, " made by XRE ", vrLength(m.start - g_heliBelly) / VrGameUnitsPerMetre,
                                 " m from the belly's point; drawn from its pod's tube ", (g_heliTube + 7) % 8, " (", vrLength(m.tube - m.start) / VrGameUnitsPerMetre,
                                 " m from the real one) onto its line to the sight's point ", vrLength(m.aim - m.start) / VrGameUnitsPerMetre, " m away, the real one hidden till then"));
    }

    if (!g_heliWatch.pending || !made)
      return;

    g_heliWatch.pending = false;

    if (!VrGameMemory::readable(reinterpret_cast<uintptr_t>(made), 0x40))
      return;

    g_heliWatch.id = readField<uint32_t>(reinterpret_cast<uintptr_t>(made), VrGame::FormId);
    g_heliWatch.p = reinterpret_cast<uintptr_t>(made);   // 06/12: the same object required while measured
    g_heliWatch.type = readField<uint8_t>(reinterpret_cast<uintptr_t>(made), 0x04);
    g_heliWatch.watching = g_heliWatch.id != 0;
    g_heliWatch.age = 0.0f;
  }


  bool vrAircraftAimPoint(VrVector3& point) {
    if (!g_hasAimPoint)
      return false;

    point = g_aimPoint;
    return true;
  }


  void vrAircraftSetGuns(bool firing, bool missile) {
    g_gunsFiring = firing;
    g_missileAsked = g_missileAsked || missile;
  }


  void vrAircraftSetStearman(bool on) {
    g_stearman = on;
    Logger::info(on ? "VR: Aircraft: d3d9.vrAircraftStearman = True: the P-51 drawn as our Stearman (Meshes\\FNVVR\\Aviao\\StearmanVR.nif)"
                    : "VR: Aircraft: d3d9.vrAircraftStearman = False: the P-51 drawn as itself");
  }


  void vrAircraftSetStickDeflection(float x, float y) {
    g_stickX = std::clamp(x, -1.0f, 1.0f);
    g_stickY = std::clamp(y, -1.0f, 1.0f);
  }


  bool VrAircraft::find() {
    uintptr_t object = player();

    if (!object)
      return false;

    uintptr_t cell = readField<uintptr_t>(object, RefParentCell);

    if (!cell || !VrGameMemory::readable(cell, CellObjectList + 8) || readField<uint8_t>(cell, FormTypeAt) != TypeCell)
      return false;

    uintptr_t node = cell + CellObjectList;
    uint32_t count = 0;

    for (uint32_t i = 0; node && i < MaxReferences && VrGameMemory::readable(node, 8); i++) {
      count++;
      uintptr_t reference = readField<uintptr_t>(node, 0);
      node = readField<uintptr_t>(node, 4);

      if (!reference || !VrGameMemory::readable(reference, 0x50))
        continue;

      uintptr_t base = readField<uintptr_t>(reference, RefBaseForm);

      if (!base || !VrGameMemory::readable(base, 0x10) || readField<uint8_t>(base, FormTypeAt) != TypeActivator
       || (readField<uint32_t>(base, VrGame::FormId) & 0x00FFFFFFu) != AircraftBaseId)
        continue;

      if (readNodes(reference)) {
        Logger::info(str::format("VR: Aircraft: the ", m_kind == Kind::P51 ? "P-51" : "Bronco", " found (0x", std::hex,
          readField<uint32_t>(reference, VrGame::FormId), std::dec, "), its pilot camera ", m_pilotNode ? "found" : "missing",
          ", chase camera ", m_chaseNode ? "found" : "missing", ", roll ", m_rollNode ? "found" : "missing"));
        return true;
      }
    }

    // Now and then, what the search went through
    if (g_scanLogs < 4 && cell != g_lastScannedCell) {
      g_scanLogs++;
      g_lastScannedCell = cell;
      Logger::info(str::format("VR: Aircraft: none among the ", count, " references of the player's cell"));
    }

    return false;
  }


  bool VrAircraft::valid() const {
    if (!m_craft || !VrGameMemory::readable(m_craft, 0x50))
      return false;

    uintptr_t base = readField<uintptr_t>(m_craft, RefBaseForm);

    if (!base || !VrGameMemory::readable(base, 0x10)
     || (readField<uint32_t>(base, VrGame::FormId) & 0x00FFFFFFu) != AircraftBaseId)
      return false;

    // Its model still the one the nodes were found in (it is made again when it loads)
    return reference3D(m_craft) == m_root;
  }


  void VrAircraft::forget() {
    if (m_piloting)
      Logger::info("VR: Aircraft: a game is loaded, the aircraft is let go");

    m_craft = m_root = m_pilotNode = m_chaseNode = m_rollNode = 0;
    m_kind     = Kind::None;
    m_vertibirdCabin = false;
    m_vertibirdBlades = false;
    g_xreRotorsOn = m_vertibirdBlades;
    g_xrePlaced = false;
    g_xreLeaving = false;
    g_xreShellsToHide = false;
    g_xreNoWall = nullptr;
    g_xreNoStutter = nullptr;
    g_xreJumping = false;
    g_xreEject = false;
    g_xreEjectDone = false;
    g_xreCrashWas = false;
    g_xreRiders.clear();
    g_xreRidersJump = false;
    g_xreJumpersReady = false;
    g_xreJumpers.clear();
    g_xreInterior = false;
    g_xreLying = false;
    g_xreSleepQueued = false;
    g_xreCollisionOff = false;
    g_xreItemsCleaned = false;
    g_xreSeatLeft = false;
    g_xreWalk = { };
    g_xreWalkYaw = 0.0f;
    g_xreMissilesDone = false;
    g_xreItemQueued = -1;
    g_xreRadioOn = false;
    g_xreEntry.stage = nullptr;
    g_xreEntry.delay = nullptr;
    g_xreEntry.wait  = 0;
    g_xreEntry.lifts = 0;
    g_xreHold = XreHold::Off;
    g_xreHoldStage = -1;
    g_xreParts.clear();
    g_xreCockpit = 0;
    g_xreHudCulled.clear();
    g_xreTurned = false;
    g_xreVars = XreVariables();
    m_free = false;
    m_freeBlending = false;
    m_assistLevel = false;
    m_assistDown = false;
    m_hasLastNodes = false;
    m_piloting = false;
    m_cockpit  = false;
    m_hasPose  = false;
    g_piloting = false;
  }


  void VrAircraft::update(const VrGameCameraPose& gameCamera, float dt) {
    missileWatchTick(dt);   // 22/11: our missiles to their end, the P-51 guns' sounds (logs only)
    auto began = std::chrono::steady_clock::now();
    bool vertibird = updateVertibird(gameCamera, dt);
    g_xreClock.sums[2] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    g_xreClock.names[2] = "Vertibird in all";
    g_xreClock.frame("Aircraft");

    if (vertibird)
      return;

    if (m_craft && !valid()) {
      m_craft = m_root = m_pilotNode = m_chaseNode = m_rollNode = 0;
      m_kind = Kind::None;
    }

    m_scanWait -= dt;

    if (!m_craft && m_scanWait <= 0.0f) {
      m_scanWait = ScanEvery;
      find();
    }

    uintptr_t object = player();
    bool cockpit = false;
    bool chase   = false;

    if (m_craft && object) {
      VrVector3 feet  = readField<VrVector3>(object, VrGame::RefLocation);
      VrVector3 pilot = m_pilotNode ? worldTranslation(m_pilotNode) : VrVector3 { };
      VrVector3 back  = m_chaseNode ? worldTranslation(m_chaseNode) : VrVector3 { };
      float moved = m_hasLastNodes ? std::max(vrLength(pilot - m_lastPilot), vrLength(back - m_lastChase)) : 0.0f;
      float reach = OnNode + OnNodeMoved * moved;
      cockpit = m_pilotNode && vrLength(feet - pilot) < reach;
      chase   = !cockpit && m_chaseNode && vrLength(feet - back) < reach;
      m_lastPilot    = pilot;
      m_lastChase    = back;
      m_hasLastNodes = true;

      // The eyes' height over the feet, as the game puts its camera
      if (cockpit)
        m_eyeHeight = std::clamp(gameCamera.position.z - feet.z, 0.0f, 200.0f);
    }

    // 22/11 (the log: in the chase view at speed the mod's player stood 1.1 m off its chase node, "out of the aircraft" while the
    // mod itself said piloting 1, and the camera was let go): when its nodes don't say, the P-51 mod's own _P51Piloting decides
    bool heldByMod = false;

    if (!cockpit && !chase && m_piloting && m_kind == Kind::P51 && object) {
      static void* pilotingScript = nullptr;
      static bool  pilotingTried = false, pilotingLast = false;
      static float pilotingWait = 0.0f;
      static uint32_t pilotingSaid = 0;

      if (!pilotingTried) {
        pilotingTried = true;
        pilotingScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\n"
                                       "let fV := rWho.AuxVarGetFlt \"_P51Piloting\"\nSetFunctionValue fV\nEnd\n");
      }

      pilotingWait -= dt;

      if (pilotingScript && pilotingWait <= 0.0f) {
        pilotingWait = 0.25f;
        double v = 0.0;
        pilotingLast = vrNvseNumberRefNumbers(pilotingScript, reinterpret_cast<void*>(object), 0.0f, 0.0f, 0.0f, 0.0f, v) && v > 0.5;

        if (pilotingLast && pilotingSaid++ < 20)
          Logger::info("VR: Aircraft: the player is off the P-51's nodes but the mod says it is still piloted: kept (its view as it was)");
      }

      heldByMod = pilotingLast;
    }

    static void* crashScript = nullptr;
    static bool  crashTried = false;
    static float crashWait = 0.0f;
    static double crashLast = 0.0, crashUntil = 0.0;

    if (m_piloting && m_kind == Kind::P51 && object) {
      if (!crashTried) {
        crashTried = true;
        crashScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\nlet fV := 0\n"
                                    "if eval rWho.AuxVarGetFlt \"_P51Crashed\"\nlet fV := 1\nelseif eval rWho.AuxVarGetFlt \"*_P51CrashPending\"\nlet fV := 2\n"
                                    "elseif rWho.GetDead\nlet fV := 3\nelseif eval (rWho.GetAV Health) <= 0\nlet fV := 4\nendif\nSetFunctionValue fV\nEnd\n");
        Logger::info(str::format("VR: Aircraft: the P-51's crash check (its crash, his death: the seat and the eyes let go at once) ", crashScript ? "compiled" : "NOT compiled"));
      }

      crashWait -= dt;

      if (crashScript && crashWait <= 0.0f) {
        crashWait = 0.1f;
        double v = 0.0;
        crashLast = vrNvseNumberRefNumbers(crashScript, reinterpret_cast<void*>(object), 0.0f, 0.0f, 0.0f, 0.0f, v) ? v : 0.0;

        if (crashLast > 0.5) {
          static uint32_t crashLogs = 0;

          if (crashLogs < 10 && ++crashLogs)
            Logger::info(str::format("VR: Aircraft: the P-51 ", crashLast < 1.5 ? "crashed (_P51Crashed)" : crashLast < 2.5 ? "crashing (*_P51CrashPending)" : "pilot dead",
                                     ": its seat and the cockpit's eyes let go at once (the body the game's)"));
        }
      }

      if (crashLast > 0.5)
        crashUntil = missileClock() + 3.0;   // held 3 s: his feet may still be within the wreck's reach
    } else {
      crashLast = 0.0;
      crashWait = 0.0f;
    }

    const bool crashed = missileClock() < crashUntil;
    bool on = !crashed && (cockpit || chase || heldByMod);
    g_offFrames = on ? 0 : g_offFrames + 1;
    g_onFrames  = on ? g_onFrames + 1 : 0;
    bool piloting = !crashed && ((on && (m_piloting || g_onFrames >= OnFrames)) || (m_piloting && g_offFrames < OffFrames));

    if (piloting != m_piloting || (on && !heldByMod && cockpit != m_cockpit)) {
      Logger::info(piloting
        ? str::format("VR: Aircraft: piloting the ", m_kind == Kind::P51 ? "P-51" : "Bronco", cockpit ? ", cockpit view (the eyes in it, turned with it)" : ", chase view")
        : std::string("VR: Aircraft: out of the aircraft"));

      // 22/11 DIAG: let go of the P-51: where the player is from its nodes, and what the mod says of itself
      if (!piloting && m_kind == Kind::P51 && object) {
        static void* state = nullptr;
        static bool tried = false;

        if (!tried) {
          tried = true;
          state = vrNvseCompile(
            "ref rWho\nfloat fA\nfloat fB\nfloat fC\nfloat fD\nfloat fV\nBegin Function { rWho, fA, fB, fC, fD }\nlet fV := -1\n"
            "if fA == 0\nlet fV := rWho.AuxVarGetFlt \"_P51Piloting\"\nelseif fA == 1\nlet fV := rWho.AuxVarGetFlt \"_P51Crashed\"\n"
            "elseif fA == 2\nlet fV := rWho.AuxVarGetFlt \"*_P51CrashPending\"\nelseif fA == 3\nlet fV := rWho.AuxVarGetFlt \"_P51HullHealth\"\n"
            "elseif fA == 4\nlet fV := rWho.AuxVarGetFlt \"*_P51Impact\"\nendif\nSetFunctionValue fV\nEnd\n");
        }

        double v[5] = { -9, -9, -9, -9, -9 };

        for (int i = 0; state && i < 5; i++)
          vrNvseNumberRefNumbers(state, reinterpret_cast<void*>(object), float(i), 0.0f, 0.0f, 0.0f, v[i]);

        VrVector3 feet  = readField<VrVector3>(object, VrGame::RefLocation);
        float fromPilot = m_pilotNode ? vrLength(feet - worldTranslation(m_pilotNode)) / VrGameUnitsPerMetre : -1.0f;
        float fromChase = m_chaseNode ? vrLength(feet - worldTranslation(m_chaseNode)) / VrGameUnitsPerMetre : -1.0f;
        Logger::info(str::format("VR: Aircraft DIAG: let go of the P-51: the player's feet ", fromPilot, " m from its pilot node, ", fromChase,
                                 " m from its chase node (on within ", OnNode / VrGameUnitsPerMetre, " m); the mod says piloting ", v[0], ", crashed ", v[1],
                                 ", crash pending ", v[2], ", hull ", v[3], ", impact ", v[4], state ? "" : " (its script did NOT compile)"));
      }
    }

    m_piloting = piloting;
    g_kindNow = uint32_t(m_kind);   // 06/12 round 12 (perf-0512)
    g_piloting = piloting;

    if (on && !heldByMod)
      m_cockpit = cockpit;

    // The eyes in the cockpit: the aircraft's attitude (its roll node, under its pitch, under its heading)
    m_hasPose  = false;
    m_hasChase = false;

    if (!m_piloting)
      m_hasChaseYaw = false;

    if (m_piloting && !m_cockpit && m_root) {
      uintptr_t attitude = m_rollNode ? m_rollNode : m_root;
      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(attitude + VrGame::ObjectWorldRotation), sizeof(r));
      VrVector3 forward = { r[1], r[4], r[7] };
      float length = vrLength(forward);

      if (length > 0.5f) {
        forward = forward * (1.0f / length);
        float yaw = std::atan2(forward.x, forward.y);
        bool level = std::hypot(forward.x, forward.y) > 0.25f;   // not straight up / down: its heading means something

        if (!m_hasChaseYaw) {
          m_chaseYaw    = yaw;
          m_hasChaseYaw = true;
          m_chaseAt     = worldTranslation(m_root);
        }

        float k = 1.0f - std::exp(-std::max(dt, 0.0f) / ChaseEase);

        if (level)
          m_chaseYaw = std::remainder(m_chaseYaw + std::remainder(yaw - m_chaseYaw, 6.2831853f) * k, 6.2831853f);

        float s = std::sin(m_chaseYaw);
        float c = std::cos(m_chaseYaw);
        const VrVector3 flat = { s, c, 0.0f };
        m_chaseAt = worldTranslation(m_root);   // 21/11 later: rigid to it (eased, its uneven steps shook it in the picture)
        VrVector3 place = m_chaseAt - flat * ChaseBack + VrVector3 { 0.0f, 0.0f, ChaseUp };
        VrVector3 look = (m_chaseAt + VrVector3 { 0.0f, 0.0f, ChaseUp * 0.3f }) - place;
        float ll = vrLength(look);
        look = ll > 1.0f ? look * (1.0f / ll) : flat;
        m_chase.forward  = look;
        m_chase.right    = { c, -s, 0.0f };
        m_chase.up       = { m_chase.right.y * look.z - m_chase.right.z * look.y, m_chase.right.z * look.x - m_chase.right.x * look.z,
                             m_chase.right.x * look.y - m_chase.right.y * look.x };
        m_chase.position = place;
        m_hasChase = true;
      }
    }

    if (m_piloting && m_cockpit && m_pilotNode) {
      uintptr_t attitude = m_rollNode ? m_rollNode : m_pilotNode;
      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(attitude + VrGame::ObjectWorldRotation), sizeof(r));

      // The model's +X right, +Y forward, +Z up: the matrix's columns
      VrVector3 right   = { r[0], r[3], r[6] };
      VrVector3 forward = { r[1], r[4], r[7] };
      VrVector3 up      = { r[2], r[5], r[8] };

      if (vrLength(forward) > 0.5f && vrLength(up) > 0.5f) {
        forward = forward * (1.0f / vrLength(forward));
        up      = up * (1.0f / vrLength(up));
        right   = right * (1.0f / std::max(vrLength(right), 1e-4f));

        m_pose.forward  = forward;
        m_pose.up       = up;
        m_pose.right    = right;
        m_pose.position = worldTranslation(m_pilotNode) + up * m_eyeHeight;

        // The P-51: in its canopy, the model's scale with it
        if (m_kind == Kind::P51 && m_rollNode) {
          float scale = readField<float>(m_rollNode, VrGame::ObjectWorldScale);
          scale = scale > 1e-3f ? scale : 1.0f;
          const VrVector3 modelEyes = vrAircraftModelEyes();
          m_pose.position = worldTranslation(m_rollNode)
            + (right * modelEyes.x + forward * modelEyes.y + up * modelEyes.z) * scale;
        }
        m_hasPose = true;
      }
    }

    // 22/11 (user: "in the airplanes' third-person view my character doesn't appear like in the helicopters"; d3d9.vrPlaneChaseBody):
    // the pilot seat's pose (the cockpit view's eyes) in the chase view too, from the roll node's world frame this very frame with the
    // cockpit's own math (vrAircraftModelEyes x its scale), so the body seated there turns and moves with the airplane, no lag
    m_hasSeat = false;

    if (m_hasPose) {
      m_seat    = m_pose;
      m_hasSeat = true;
    } else if (m_piloting && !m_cockpit && m_kind == Kind::P51 && m_rollNode) {
      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(m_rollNode + VrGame::ObjectWorldRotation), sizeof(r));
      VrVector3 right   = { r[0], r[3], r[6] };
      VrVector3 forward = { r[1], r[4], r[7] };
      VrVector3 up      = { r[2], r[5], r[8] };

      if (vrLength(forward) > 0.5f && vrLength(up) > 0.5f) {
        forward = forward * (1.0f / vrLength(forward));
        up      = up * (1.0f / vrLength(up));
        right   = right * (1.0f / std::max(vrLength(right), 1e-4f));
        float scale = readField<float>(m_rollNode, VrGame::ObjectWorldScale);
        scale = scale > 1e-3f ? scale : 1.0f;
        const VrVector3 modelEyes = vrAircraftModelEyes();
        m_seat.forward  = forward;
        m_seat.up       = up;
        m_seat.right    = right;
        m_seat.position = worldTranslation(m_rollNode) + (right * modelEyes.x + forward * modelEyes.y + up * modelEyes.z) * scale;
        m_hasSeat = std::isfinite(m_seat.position.x) && std::isfinite(m_seat.position.y) && std::isfinite(m_seat.position.z);
      }
    }

    stearmanDress(m_kind == Kind::P51 ? m_root : 0, m_kind == Kind::P51 ? m_rollNode : 0, m_piloting, dt);
    p51CockpitExtras(player(), m_kind == Kind::P51 && m_piloting, m_cockpit, dt);
    // 04/12 (user: "pull some physics into OUR planes copying from New Vegas Drivables: COLLISION, LANDING the plane, the WHEELS"):
    // d3d9.vrPlaneLandingRules: soft / hard / belly landings and crashes judged (vr_plane_physics.cpp) instead of 21/11's bounce that
    // forgave every touch; the look ahead, the gear's state and the warnings there too
    if (!vrPlaneLandingRules())
      p51Bounce(player(), m_kind == Kind::P51 && m_piloting);   // 21/11: a touch of the ground bounces, no crash

    {
      uintptr_t planeModel = g_stearmanNode && m_kind == Kind::P51 && m_rollNode
        && readField<uintptr_t>(reinterpret_cast<uintptr_t>(g_stearmanNode), VrGame::ObjectParent) == m_rollNode ? reinterpret_cast<uintptr_t>(g_stearmanNode) : 0;
      vrPlanePhysicsFrame(player(), m_kind == Kind::P51 ? m_rollNode : 0, planeModel, m_kind == Kind::P51 && m_piloting, dt);
    }
    g_cockpitView = m_piloting && m_cockpit && (m_kind == Kind::P51 || m_kind == Kind::Bronco);

    if (m_kind == Kind::P51)
      p51Tracers();
  }


  bool VrAircraft::chasePose(VrGameCameraPose& pose) const {
    if (!m_hasChase)
      return false;

    pose = m_chase;
    return true;
  }


  bool VrAircraft::seatPose(VrGameCameraPose& pose) const {
    if (!m_hasSeat)
      return false;

    pose = m_seat;
    return true;
  }


  bool VrAircraft::cockpitPose(VrGameCameraPose& pose) const {
    if (!m_hasPose)
      return false;

    pose = m_pose;
    return true;
  }


  void* vrAircraftParkedTarget(const VrVector3& origin, const VrVector3& direction, float reach, float& along) {
    if (g_xreIndex < 0)
      return nullptr;

    uintptr_t knob = xreForm(0x013E91);
    uintptr_t grounded = xreForm(XreGrounded);

    if (!knob || !grounded || (readField<uint32_t>(knob, VrGame::FormFlags) & XreFormDisabled) || (readField<uint32_t>(grounded, VrGame::FormFlags) & XreFormDisabled))
      return nullptr;

    uintptr_t root = reference3D(grounded);

    if (!root || !reference3D(knob))
      return nullptr;

    float r[9];
    std::memcpy(r, reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(r));
    VrVector3 t = readField<VrVector3>(root, VrGame::ObjectWorldTranslation);
    VrVector3 g = origin - t;
    const float o[3] = { r[0] * g.x + r[3] * g.y + r[6] * g.z, r[1] * g.x + r[4] * g.y + r[7] * g.z, r[2] * g.x + r[5] * g.y + r[8] * g.z };
    const float d[3] = { r[0] * direction.x + r[3] * direction.y + r[6] * direction.z, r[1] * direction.x + r[4] * direction.y + r[7] * direction.z,
                         r[2] * direction.x + r[5] * direction.y + r[8] * direction.z };
    // The body (nose to tail) and the wing with its pods, in the reference's frame: its nose at +Y, its floor at 0
    struct Box { float low[3], high[3]; };
    static const Box boxes[] = { { { -240.0f, -820.0f, 0.0f }, { 240.0f, 300.0f, 440.0f } }, { { -620.0f, -480.0f, 160.0f }, { 620.0f, 120.0f, 560.0f } } };
    bool found = false;
    float best = reach;

    for (const Box& box : boxes) {
      float enter = 0.0f, leave = reach;
      bool miss = false;

      for (int a = 0; a < 3 && !miss; a++) {
        if (std::fabs(d[a]) < 1e-6f) {
          miss = o[a] < box.low[a] || o[a] > box.high[a];
          continue;
        }

        float t0 = (box.low[a] - o[a]) / d[a], t1 = (box.high[a] - o[a]) / d[a];

        if (t0 > t1)
          std::swap(t0, t1);

        enter = std::max(enter, t0);
        leave = std::min(leave, t1);
        miss = enter > leave;
      }

      if (!miss && enter <= best) {
        best = enter;
        found = true;
      }
    }

    if (!found)
      return nullptr;

    along = best;
    return reinterpret_cast<void*>(knob);
  }

}
