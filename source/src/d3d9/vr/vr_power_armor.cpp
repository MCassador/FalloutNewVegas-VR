#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_drivables.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_climb.h"
#include "vr_game_space.h"
#include "vr_nvcoop_bridge.h"
#include "vr_body.h"
#include "vr_game_images.h"
#include "vr_match_mode.h"
#include "vr_math.h"
#include "vr_net.h"
#include "vr_nvse.h"
#include "vr_own_car.h"
#include "vr_paint.h"
#include "vr_paint_panel.h"
#include "vr_pa_helmet.h"
#include "vr_power_armor.h"
#include "vr_stats.h"
#include "vr_warthog_diag.h"

namespace dxvk {

  namespace {

    using Get3DFn     = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    using CloneFn     = void* (__thiscall*)(void* object, void* process);
    using CloneInitFn = void  (__thiscall*)(void* process, float scale);
    using CloneFreeFn = void  (__thiscall*)(void* process);
    using AttachFn    = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn    = void  (__thiscall*)(void* node, void* child);
    using UpdateFn    = void  (__fastcall*)(void* object, void* unused, void* updateData);
    using LoadFn      = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade,
      uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using FormByIdFn  = void* (__cdecl*)(uint32_t id);

    // TESObjectARMO: its TESBipedModelForm at +0x70 (fnv-decomp TESBipedModelForm.h: partMask +0x04, bipedFlags +0x08, bit 0x20
    // IsPowerArmor 0x00480D10); the biped model's path VrGame::ArmorBipedModelPath(Female)
    constexpr uintptr_t ArmorPartMask    = 0x74;
    constexpr uintptr_t ArmorBipedFlags  = 0x78;
    constexpr uint8_t   BipedPowerArmor  = 0x20;
    // PlayerCharacter +0x7C7: the Power Armor Training (SetPCCanUsePowerArmor 0x005DC710; Actor::EquipObject 0x0088C830 refuses without it)
    constexpr uintptr_t PlayerPowerArmorTraining = 0x7C7;
    // MiddleHighProcess +0x128 bPowerArmorWorn (ArmorProcess::UpdatePowerArmorState 0x0092BAA0)
    constexpr uintptr_t ProcessPowerArmorWorn    = 0x128;
    // TESObjectREFR: rotation (radians) +0x24, position +0x30
    constexpr uintptr_t RefRotationZ = 0x2C;
    constexpr uintptr_t RefPosition  = 0x30;
    constexpr uint32_t  FormDeleted  = 0x20;
    constexpr uint32_t  FormDisabled = 0x800;
    constexpr uint32_t  RefCountOffset = 0x04;
    constexpr uint32_t  MaxDepth = 12;
    constexpr uint32_t  MostParked = 8;
    // The chest of the standing armour over its feet (the biped models' bind pose: Spine2 90, clavicles 105 units)
    constexpr float     ChestHeight = 100.0f;
    // A helmet belongs to the body piece parked within this (units)
    constexpr float     HelmetPairRange = 60.0f;
    const char* const   AuxName = "FNVVRPowerArmor";

    struct Vec { float x = 0, y = 0, z = 0; };

    struct Parked {
      uintptr_t ref    = 0;
      uint32_t  refId  = 0;
      uintptr_t base   = 0;
      int       kind   = 0;      // 1 body, 2 helmet
      Vec       spot   = { };    // the feet
      float     yaw    = 0.0f;   // radians, the game's heading
      bool      spotKnown = false;
      // The standing copy hung on the item's 3D
      void*     copy   = nullptr;
      uintptr_t root   = 0;
      bool      failed = false;
      uint32_t  dressLogs = 0;
      // 18/11 stage 2b: the back on its hinge (the cut models Meshes\fnvvr\pa\<name>_f.nif / _b.nif)
      void*     back   = nullptr;   // child of copy
      bool      split  = false;
      Vec       hinge  = { };       // its own hinge in the model's space (the back model's root translation)
      float     open   = 0.0f;      // 0 closed .. 1 open
      float     target = 0.0f;
      bool      entering   = false; // walked in: closing, then worn
      float     insideTime = 0.0f;
      float     awayTime   = 0.0f;
      ULONGLONG walkInAfter = 0;
      // 06/12 (user: "things floating around" the armours): when the standing copy was hung, and its shapes listed once in the log
      ULONGLONG drawnAt    = 0;
      bool      shapesLogged = false;
      // 18/11 stage 2c: arms and legs (la ra ll rl) on their own pivots, the shown amount (eased, with the overshoot and the slam's bounce)
      void*     limb[4]    = { };
      Vec       limbPivot[4] = { };
      float     shown      = 0.0f;
      float     slamT      = -1.0f;
      bool      glideIn    = false;
      // 18/11 stage 2d: the limbs' back halves (children of limb[i]): their hinge (model space) and axis (opening is a positive turn)
      void*     limbBack[4] = { };
      Vec       limbHinge[4] = { };
      Vec       limbAxis[4]  = { };
    };

    struct Spot {
      uint32_t refId = 0;
      uintptr_t ref  = 0;
      Vec      chest = { };
      Vec      feet  = { };
      float    yaw   = 0.0f;
      bool     split = false;
    };

    std::mutex          g_mutex;
    bool                g_on       = true;
    float               g_reach    = 0.7f * VrGameUnitsPerMetre;
    float               g_hold     = 1.0f;
    float               g_behind   = 1.0f * VrGameUnitsPerMetre;
    std::vector<Parked> g_parked;
    std::vector<Spot>   g_spots;     // for the renderer's frame
    VrPowerArmorInput   g_in;
    ULONGLONG           g_inAt     = 0;
    ULONGLONG           g_liveAt   = 0;

    // Asked from the menu / the hands
    bool                g_exitAsked = false;
    const char*         g_exitFrom  = "";
    ULONGLONG           g_exitAt    = 0;
    uint32_t            g_enterAsked = 0;
    ULONGLONG           g_enterAt   = 0;

    // The hands
    uint32_t            g_nearId    = 0;
    float               g_holdTime  = 0.0f;
    bool                g_owning    = false;
    bool                g_prompted  = false;
    bool                g_wornNow   = false;
    bool                g_busy      = false;

    // 18/11 stage 2b: opening
    bool                g_openOn     = true;
    float               g_openDeg    = 155.0f;
    float               g_openSec    = 0.6f;
    float               g_closeSec   = 0.4f;
    bool                g_walkIn     = true;
    float               g_walkInSec  = 0.5f;
    bool                g_twoHand    = true;
    float               g_closeAway  = 3.0f;
    uint32_t            g_toggleAsked = 0;
    const char*         g_toggleWhy   = "";
    bool                g_prevGrip[2] = { };
    bool                g_prevTrig[2] = { };
    bool                g_prevA       = false;
    bool                g_ownGrip[2]  = { };
    bool                g_ownTrig[2]  = { };
    bool                g_ownA        = false;
    bool                g_gripDiag[2] = { };
    uint32_t            g_gripDiagLogs = 0;
    ULONGLONG           g_loopAt      = 0;
    // 18/11 stage 2c: A gets in and out, the player glides in / out, arms and legs, sounds
    bool                g_aButton     = true;
    float               g_exitHoldSec = 1.0f;
    float               g_glideSec    = 0.6f;
    float               g_exitPush    = 1.0f * VrGameUnitsPerMetre;
    float               g_armsDeg     = 12.0f;
    float               g_legsDeg     = 6.0f;
    float               g_helmetLift  = 0.0f;
    bool                g_sounds      = true;
    float               g_gazeRange   = 1.5f * VrGameUnitsPerMetre;
    uint32_t            g_aAsked      = 0;
    const char*         g_aWhy        = "";
    float               g_exitHoldT   = 0.0f;
    bool                g_exitHoldDone = false;
    bool                g_exitHoldWhyLogged = false;

    struct Glide {
      bool      on    = false;
      Vec       from  = { };
      Vec       to    = { };
      float     t     = 0.0f;
      float     delay = 0.0f;
      float     dur   = 0.6f;
      uint32_t  enter = 0;     // the armour got into at the end (0: getting out)
    };
    Glide               g_glide;

    // 18/11 (user: "walk in third person in the power armour, as with BT"): a short A tap wearing it, with nothing to activate or aim at,
    // switches the first and the third person (A held 1 s still gets out); the renderer applies it (vrPowerArmorThirdWanted)
    bool                g_thirdKey    = true;
    float               g_thirdBack   = 2.4f;
    float               g_thirdUp     = 1.9f;
    bool                g_thirdWanted = false;
    bool                g_thirdActive = false;
    float               g_aPressT     = 0.0f;
    bool                g_aTapOk      = false;
    bool                g_prevAWasDown = false;
    float               g_thirdSlack  = 45.0f * 0.0174533f;
    float               g_thirdRate   = 60.0f * 0.0174533f;
    bool                g_thirdAimKey = true;
    bool                g_thirdReticleKey = true;
    bool                g_thirdFaceAim = true;
    bool                g_aimKnown    = false;
    bool                g_aimWeapon   = false;
    VrVector3           g_aimAt       = { };
    ULONGLONG           g_aimAtTick   = 0;
    uint32_t            g_aimLogs     = 0;
    void*               g_reticle     = nullptr;
    void*               g_reticlePrim = nullptr;
    float               g_reticleMade = 0.0f;
    bool                g_reticleFailed = false;
    bool                g_thirdNoSpread = true;
    bool                g_thirdHolsters = true;
    bool                g_thirdGameReload = true;
    bool                g_thirdStickMove = true;
    float               g_thirdShoulder = 0.35f;
    bool                g_moveYawOn = false;
    bool                g_thirdSteady = false;
    float               g_limbOpenDeg = 65.0f;
    bool                g_thirdWalk   = true;
    bool                g_fadeOn      = true;
    bool                g_scopeHold   = false;
    bool                g_thirdUnarmored = false;   // the third person kept after getting out, near the parked armour
    void*               g_fadeScript  = nullptr;
    bool                g_fadeTried   = false;

    struct Auto {
      int       phase = 0;
      uint32_t  refId = 0;
      Vec       approach = { };
      Vec       spot  = { };
      Vec       start = { };
      float     yaw   = 0.0f;
      float     way   = 0.0f;
      float     t     = 0.0f;
    };
    Auto                g_auto;
    float               g_floorStep   = 0.6f;
    float               g_floorSpeed  = 0.8f;
    bool                g_thirdLie    = true;
    float               g_lieBelow    = 0.6f;
    bool                g_lyingWanted = false;
    bool                g_lyingShown  = false;
    void*               g_lieScript   = nullptr;
    bool                g_lieTried    = false;
    float               g_moveYaw   = 0.0f;

    // EquipItem done; worn is seen a frame or more later (18/11 test: GetEquipped 0 right after, the body census then showed it worn)
    struct Confirm {
      uintptr_t base   = 0;
      float     slot   = 2.0f;
      float     health = -1.0f;
      ULONGLONG at     = 0;
      bool      body   = true;
    };
    std::vector<Confirm> g_confirm;

    std::string         g_message;
    float               g_pulse = 0.0f;
    uint32_t            g_logs  = 0;
    ULONGLONG           g_scanAt = 0;

    void log(const std::string& text) {
      if (g_logs++ < 500)
        Logger::info(str::format("VR: PowerArmor: ", text));
    }

    bool english() {
      return PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_PORTUGUESE;
    }

    void notice(const char* pt, const char* en, float pulse) {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_message = english() ? en : pt;
      g_pulse = std::max(g_pulse, pulse);
    }

    template<typename T>
    T read(uintptr_t base, uintptr_t offset) {
      return *reinterpret_cast<const T*>(base + offset);
    }

    template<typename T>
    T& field(void* base, uintptr_t offset) {
      return *reinterpret_cast<T*>(reinterpret_cast<uint8_t*>(base) + offset);
    }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    std::string hex(uint32_t v) {
      return str::format(std::hex, v);
    }

    // 18/11 (test of 3ac6): the third-person model's root (Actor +0x64 its 3D state, +0x14 the root) and a node's world place / Y axis
    // 18/11 (PvP test of 8faa, the T-45d: "it walks sideways and shoots sideways"; the log: the gun measured 10-52 deg left of the body,
    // the heading turned that much right, and the game's own shot line then 20-32 deg right of the aim = the gun really within ~5 deg
    // of the body: the ProjectileNode's axis read here is not the game's fire line for every gun): off by default, the heading is the
    // aim's (lying, the generated poses hold the gun ahead); the measure stays in the logs
    bool g_thirdGunFace = false;

    uintptr_t thirdRoot(uintptr_t self) {
      uintptr_t state3D = self && VrGameMemory::readable(self + 0x64, 4) ? read<uintptr_t>(self, 0x64) : 0;
      return state3D && VrGameMemory::readable(state3D + 0x14, 4) ? read<uintptr_t>(state3D, 0x14) : 0;
    }

    bool nodeAt(uintptr_t node, Vec& at) {
      if (!node || !VrGameMemory::readable(node + VrGame::ObjectWorldTranslation, 12))
        return false;
      at = { read<float>(node, VrGame::ObjectWorldTranslation), read<float>(node, VrGame::ObjectWorldTranslation + 4), read<float>(node, VrGame::ObjectWorldTranslation + 8) };
      return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
    }

    // The gun's line as the game fires it in the third person (TESObjectWEAP::Fire 0x00523150: the ProjectileNode's world rotation, ZXY Euler
    // = its Y axis), read only
    bool thirdGunBarrel(uintptr_t self, Vec& dir, Vec& at) {
      uintptr_t root = thirdRoot(self);

      if (!root)
        return false;

      // the gun in the hand hangs on the skeleton's "Weapon" bone (a holstered copy elsewhere on the body is not it)
      uintptr_t hand = vrFindGameObject(root, "Weapon", 48);

      if (!hand)
        return false;

      uintptr_t tip = vrFindGameObject(hand, VrGame::ProjectileNodeName, 16);

      if (!tip)
        tip = vrFindGameObject(hand, VrGame::ProjectileNodeAltName, 16);

      if (!tip || !nodeAt(tip, at) || !VrGameMemory::readable(tip + VrGame::ObjectWorldRotation, 36))
        return false;

      // NiMatrix3 row-major: the Y axis is the second column
      dir = { read<float>(tip, VrGame::ObjectWorldRotation + 4), read<float>(tip, VrGame::ObjectWorldRotation + 16), read<float>(tip, VrGame::ObjectWorldRotation + 28) };
      float l = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);

      if (!(l > 0.5f && l < 2.0f))
        return false;

      dir = { dir.x / l, dir.y / l, dir.z / l };
      return true;
    }

    // ---- The scripts (xNVSE through FNVVR_Bridge; AuxVar from JIP LN NVSE) -------------------------------------------------------------
    bool  g_compiled = false, g_ready = false;
    void *sEqBody {}, *sEqHead {}, *sHealthEq {}, *sDrop {}, *sHealthSetRef {}, *sMark {}, *sMarkZ {};
    void *sScan {}, *sRead {}, *sHealthRef {}, *sTake {}, *sHealthSetEq {};
    void *sGlide {}, *sSound {}, *sEquipped {};

    bool compile() {
      if (g_compiled)
        return g_ready;

      if (!vrNvseAvailable())
        return false;

      g_compiled = true;
      sEqBody = vrNvseCompile("ref fvpaWho\nbegin function {fvpaWho}\nSetFunctionValue (player.GetEquippedObject 2)\nend\n");
      sEqHead = vrNvseCompile("ref fvpaWho\nbegin function {fvpaWho}\nSetFunctionValue (player.GetEquippedObject 0)\nend\n");
      // The item worn taken off and put at the spot (its heading in degrees)
      sDrop = vrNvseCompile(
        "ref fvpaItem\nfloat fvpaX\nfloat fvpaY\nfloat fvpaZ\nfloat fvpaA\nref fvpaDrop\n"
        "begin function {fvpaItem, fvpaX, fvpaY, fvpaZ, fvpaA}\n"
        "if player.GetItemCount fvpaItem < 1\nreturn\nendif\n"
        "player.UnequipItem fvpaItem 0 1\n"
        "set fvpaDrop to player.PlaceAtMe fvpaItem 1\n"
        "player.RemoveItem fvpaItem 1 1\n"
        "fvpaDrop.SetAngle X 0\nfvpaDrop.SetAngle Y 0\nfvpaDrop.SetAngle Z fvpaA\n"
        "fvpaDrop.SetPos X fvpaX\nfvpaDrop.SetPos Y fvpaY\nfvpaDrop.SetPos Z fvpaZ\n"
        "SetFunctionValue fvpaDrop\nend\n");
      // The parked item's mark (kind, heading in degrees, spot): JIP's AuxVar, saved with the game
      sMark = vrNvseCompile(
        "ref fvpaRef\nfloat fvpaKind\nfloat fvpaYaw\nfloat fvpaX\nfloat fvpaY\n"
        "begin function {fvpaRef, fvpaKind, fvpaYaw, fvpaX, fvpaY}\n"
        "fvpaRef.AuxVarSetFlt \"FNVVRPowerArmor\" fvpaKind 0\nfvpaRef.AuxVarSetFlt \"FNVVRPowerArmor\" fvpaYaw 1\n"
        "fvpaRef.AuxVarSetFlt \"FNVVRPowerArmor\" fvpaX 2\nfvpaRef.AuxVarSetFlt \"FNVVRPowerArmor\" fvpaY 3\n"
        "SetFunctionValue (fvpaRef.AuxVarGetFlt \"FNVVRPowerArmor\" 0)\nend\n");
      sMarkZ = vrNvseCompile(
        "ref fvpaRef\nfloat fvpaZ\nfloat fvpaB\nfloat fvpaC\nbegin function {fvpaRef, fvpaZ, fvpaB, fvpaC}\n"
        "fvpaRef.AuxVarSetFlt \"FNVVRPowerArmor\" fvpaZ 4\nend\n");
      // The index-th marked armour in the loaded cells (GetFirstRef 24 = armour)
      sScan = vrNvseCompile(
        "ref fvpaWho\nfloat fvpaIdx\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nref fvpaRef\nfloat fvpaN\n"
        "begin function {fvpaWho, fvpaIdx, fvpaB, fvpaC, fvpaD}\n"
        "let fvpaN := 0\n"
        "let fvpaRef := GetFirstRef 24 1\n"
        "while fvpaRef\n"
        "if fvpaRef.AuxVarGetFlt \"FNVVRPowerArmor\" 0 > 0\n"
        "if fvpaN == fvpaIdx\nSetFunctionValue fvpaRef\nreturn\nendif\n"
        "let fvpaN := fvpaN + 1\n"
        "endif\n"
        "let fvpaRef := GetNextRef\n"
        "loop\nend\n");
      sRead = vrNvseCompile(
        "ref fvpaRef\nfloat fvpaIdx\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\n"
        "begin function {fvpaRef, fvpaIdx, fvpaB, fvpaC, fvpaD}\n"
        "if fvpaRef.AuxVarSize \"FNVVRPowerArmor\" > fvpaIdx\nSetFunctionValue (fvpaRef.AuxVarGetFlt \"FNVVRPowerArmor\" fvpaIdx)\n"
        "else\nSetFunctionValue -99999\nendif\nend\n");
      // Taken back and worn: 1 when worn
      sTake = vrNvseCompile(
        "ref fvpaRef\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nref fvpaBase\n"
        "begin function {fvpaRef, fvpaA, fvpaB, fvpaC, fvpaD}\n"
        "set fvpaBase to fvpaRef.GetBaseObject\n"
        "fvpaRef.AuxVarErase \"FNVVRPowerArmor\"\n"
        "player.AddItem fvpaBase 1 1\n"
        "fvpaRef.Disable\nfvpaRef.MarkForDelete\n"
        "player.EquipItem fvpaBase 0 1\n"
        "SetFunctionValue (player.GetEquipped fvpaBase)\nend\n");
      // Its condition kept (optional: without them the armour comes back at full condition)
      sHealthEq     = vrNvseCompile("ref fvpaWho\nfloat fvpaSlot\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nbegin function {fvpaWho, fvpaSlot, fvpaB, fvpaC, fvpaD}\n"
                                    "SetFunctionValue (player.GetEquippedCurrentHealth fvpaSlot)\nend\n");
      sHealthSetRef = vrNvseCompile("ref fvpaRef\nfloat fvpaH\nfloat fvpaB\nfloat fvpaC\nbegin function {fvpaRef, fvpaH, fvpaB, fvpaC}\nfvpaRef.SetCurrentHealth fvpaH\nend\n");
      sHealthRef    = vrNvseCompile("ref fvpaRef\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nbegin function {fvpaRef, fvpaA, fvpaB, fvpaC, fvpaD}\n"
                                    "SetFunctionValue (fvpaRef.GetCurrentHealth)\nend\n");
      sHealthSetEq  = vrNvseCompile("ref fvpaWho\nfloat fvpaH\nfloat fvpaSlot\nfloat fvpaC\nbegin function {fvpaWho, fvpaH, fvpaSlot, fvpaC}\n"
                                    "player.SetEquippedCurrentHealth fvpaH fvpaSlot\nend\n");

      // 18/11 stage 2c: the player slid (X and Y only: the ground keeps its Z), a sound of the game at a reference, worn yet
      sGlide    = vrNvseCompile("float fvpaX\nfloat fvpaY\nfloat fvpaZ\nbegin function {fvpaX, fvpaY, fvpaZ}\nplayer.SetPos X fvpaX\nplayer.SetPos Y fvpaY\nend\n");
      sSound    = vrNvseCompile("ref fvpaRef\nref fvpaSnd\nfloat fvpaN\nbegin function {fvpaRef, fvpaSnd, fvpaN}\nfvpaRef.PlaySound3D fvpaSnd\nend\n");
      sEquipped = vrNvseCompile("ref fvpaBase\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nbegin function {fvpaBase, fvpaA, fvpaB, fvpaC, fvpaD}\n"
                                "SetFunctionValue (player.GetEquipped fvpaBase)\nend\n");
      log(str::format("glide ", sGlide ? "ok" : "NO (the player is not moved in / out)", ", sounds ", sSound ? "ok" : "NO", ", worn check ", sEquipped ? "ok" : "NO"));

      g_ready = sEqBody && sEqHead && sDrop && sMark && sMarkZ && sScan && sRead && sTake;
      log(str::format(g_ready ? "scripts compiled" : "a script did not compile: getting in and out is OFF",
        " (worn ", sEqBody && sEqHead ? "ok" : "NO", ", drop ", sDrop ? "ok" : "NO", ", mark ", sMark && sMarkZ ? "ok" : "NO (JIP AuxVar?)",
        ", scan ", sScan ? "ok" : "NO (GetFirstRef/AuxVar?)", ", read ", sRead ? "ok" : "NO", ", take ", sTake ? "ok" : "NO",
        ", condition ", sHealthEq && sHealthSetRef && sHealthRef && sHealthSetEq ? "kept" : "NOT kept (Get/SetCurrentHealth?)", ")"));
      return g_ready;
    }

    double number(void* script, void* ref, float a = 0, float b = 0, float c = 0, float d = 0) {
      double v = -99999.0;
      return script && vrNvseNumberRefNumbers(script, ref, a, b, c, d, v) ? v : -99999.0;
    }

    // ---- Forms ---------------------------------------------------------------------------------------------------------------------
    bool isArmor(uintptr_t form) {
      return form && VrGameMemory::readable(form, VrGame::ArmorBipedModelPathFemale + 4)
        && read<uint8_t>(form, VrGame::FormType) == VrGame::FormTypeArmor;
    }

    bool isPowerArmor(uintptr_t form) {
      return isArmor(form) && (read<uint8_t>(form, ArmorBipedFlags) & BipedPowerArmor);
    }

    // As ArmorProcess::UpdatePowerArmorState: a power armour filling the head or hair slot is the helmet
    bool isHelmet(uintptr_t form) {
      return isArmor(form) && (read<uint32_t>(form, ArmorPartMask) & 0x3);
    }

    std::string formText(uintptr_t form) {
      if (!form || !VrGameMemory::readable(form, 0x10))
        return "none";

      std::string text = hex(read<uint32_t>(form, VrGame::FormId));

      if (isArmor(form))
        text += str::format(" (armour, flags 0x", hex(read<uint8_t>(form, ArmorBipedFlags)), ", slots 0x", hex(read<uint32_t>(form, ArmorPartMask)), ")");

      return text;
    }

    std::string modelPath(uintptr_t armor) {
      for (uintptr_t at : { VrGame::ArmorBipedModelPath, VrGame::ArmorBipedModelPathFemale }) {
        const char* path = read<const char*>(armor, at);

        if (path && VrGameMemory::readable(reinterpret_cast<uintptr_t>(path), 4) && path[0])
          return path;
      }

      return std::string();
    }

    bool training() {
      uintptr_t pc = player();
      return pc && VrGameMemory::readable(pc + PlayerPowerArmorTraining, 1) && read<uint8_t>(pc, PlayerPowerArmorTraining) != 0;
    }

    bool wornByProcess() {
      uintptr_t pc = player();

      if (!pc || !VrGameMemory::readable(pc + VrGame::ActorProcess, 4))
        return false;

      uintptr_t process = read<uintptr_t>(pc, VrGame::ActorProcess);
      return process && VrGameMemory::readable(process + ProcessPowerArmorWorn, 1) && read<uint8_t>(process, ProcessPowerArmorWorn) != 0;
    }

    bool alive(const Parked& p) {
      static int found = -1;

      if (found < 0)
        found = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      if (!p.ref || found <= 0)
        return false;

      uintptr_t named = reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(p.refId));

      if (named ? named != p.ref : (p.refId >> 24) != 0xFF)
        return false;

      if (!VrGameMemory::readableNow(p.ref, 0x48) || read<uint32_t>(p.ref, VrGame::FormId) != p.refId)
        return false;

      if (read<uint32_t>(p.ref, VrGame::FormFlags) & (FormDeleted | FormDisabled))
        return false;

      if (read<uintptr_t>(p.ref, VrGame::RefBaseForm) != p.base)
        return false;

      uintptr_t vtable = read<uintptr_t>(p.ref, 0);
      return vtable >= 0x00400000 && VrGameMemory::readable(vtable, VrGame::RefGet3DSlot + sizeof(uintptr_t));
    }

    // ---- The standing copy -----------------------------------------------------------------------------------------------------------
    // As split_pa.py names them: the model's path in lower case, without "meshes\", '\' '/' '.' as '_'
    std::string splitName(const std::string& model) {
      std::string s = model;
      std::transform(s.begin(), s.end(), s.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

      if (s.rfind("meshes\\", 0) == 0 || s.rfind("meshes/", 0) == 0)
        s = s.substr(7);

      for (char& c : s) {
        if (c == '\\' || c == '/' || c == '.')
          c = '_';
      }

      return s;
    }

    // A loose file under Data (MO2's virtual Data too), asked once
    bool dataFileExists(const std::string& relative) {
      static std::unordered_map<std::string, bool> s_known;
      auto found = s_known.find(relative);

      if (found != s_known.end())
        return found->second;

      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string dir = exe;
      size_t slash = dir.find_last_of("\\/");
      dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
      DWORD at = GetFileAttributesA((dir + "Data\\" + relative).c_str());
      bool ok = at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
      s_known.emplace(relative, ok);
      return ok;
    }

    // NPCSecuritronMetalOpen / Close (FalloutNV.esm): the Securitron's armour plates opening and shutting
    constexpr uint32_t SoundOpen  = 0x0014DFAD;
    constexpr uint32_t SoundClose = 0x0014DFAE;

    void playSound(uintptr_t ref, uint32_t soundId, const char* what) {
      if (!g_sounds || !sSound || !ref)
        return;

      void* sound = reinterpret_cast<FormByIdFn>(VrGame::FormById)(soundId);

      if (!sound) {
        log(str::format("the sound ", hex(soundId), " (", what, ") is not in the game"));
        return;
      }

      vrNvseRunRefRefNumber(sSound, reinterpret_cast<void*>(ref), sound, 0.0f);
    }

    // The cut models are loose files (Data\Meshes\fnvvr\pa, MO2's virtual Data too): asked once per name
    bool splitExists(const std::string& name) {
      static std::unordered_map<std::string, bool> s_known;
      auto found = s_known.find(name);

      if (found != s_known.end())
        return found->second;

      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string dir = exe;
      size_t slash = dir.find_last_of("\\/");
      dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
      bool ok = true;

      for (const char* part : { "_f.nif", "_b.nif" }) {
        std::string path = dir + "Data\\Meshes\\fnvvr\\pa\\" + name + part;
        DWORD at = GetFileAttributesA(path.c_str());
        ok = ok && at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
      }

      log(str::format("the cut models 'Meshes\\fnvvr\\pa\\", name, "_f.nif / _b.nif' ", ok ? "found: it opens" : "NOT found: drawn whole, no opening (split_pa.py makes them)"));
      s_known.emplace(name, ok);
      return ok;
    }

    void* cloneObject(void* object) {
      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<CloneInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(object, process);
      reinterpret_cast<CloneFreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    void* loadModel(const std::string& model) {
      static std::unordered_map<std::string, void*> s_models;
      auto found = s_models.find(model);

      if (found != s_models.end())
        return found->second;

      std::string path = model;
      std::string lower = path;
      std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

      if (lower.rfind("meshes\\", 0) != 0)
        path = "Meshes\\" + path;

      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      void* loaded = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, path.c_str(), 0, 1, 0, 0, 0) : nullptr;

      if (loaded)
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(reinterpret_cast<uint8_t*>(loaded) + RefCountOffset));

      log(str::format("the standing model '", path, "': ", loaded ? "read" : "NOT FOUND"));
      s_models.emplace(model, loaded);
      return loaded;
    }

    std::string nameOf(uintptr_t object) {
      const char* name = read<const char*>(object, VrGame::ObjectName);
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) ? std::string(name) : std::string();
    }

    void cullItem(uintptr_t root, void* copy) {
      vrVisitGameObjects(root, MaxDepth, [copy] (uintptr_t object, uint32_t) {
        for (uintptr_t at = object; at; at = read<uintptr_t>(at, VrGame::ObjectParent)) {
          if (at == reinterpret_cast<uintptr_t>(copy))
            return;
        }

        if (!vrGameAsNode(object))
          field<uint32_t>(reinterpret_cast<void*>(object), VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;
      });
    }

    void release(Parked& p, bool detach) {
      if (!p.copy)
        return;

      void* parent = read<void*>(reinterpret_cast<uintptr_t>(p.copy), VrGame::ObjectParent);

      if (detach && parent && reinterpret_cast<uintptr_t>(parent) == p.root)
        reinterpret_cast<DetachFn>(field<void**>(parent, 0)[VrGame::NodeDetachChildSlot / sizeof(void*)])(parent, p.copy);

      vrNodeAssign(&p.copy, nullptr);
      vrNodeAssign(&p.back, nullptr);

      for (void*& l : p.limb)
        vrNodeAssign(&l, nullptr);

      for (void*& l : p.limbBack)
        vrNodeAssign(&l, nullptr);

      p.root = 0;
    }

    // Upright at the spot whatever the item's lying 3D does: the copy's local transform from its parent's world; the back (a child of the
    // copy, in the model's space) turned by angle (radians, up and back) about the X axis through hingeAt
    void place(Parked& p, float angle, const Vec& hingeAt, float limbs, float lift) {
      uintptr_t root = p.root;
      const float* rp = reinterpret_cast<const float*>(root + VrGame::ObjectWorldRotation);
      const float* tp = reinterpret_cast<const float*>(root + VrGame::ObjectWorldTranslation);
      float sp = read<float>(root, VrGame::ObjectWorldScale);

      if (!(std::abs(sp) > 1e-4f))
        sp = 1.0f;

      float c = std::cos(p.yaw), s = std::sin(p.yaw);
      // world = R p (row-major); the model's +Y (its front) to (sin, cos), +X to (cos, -sin). Gamebryo: world rotation = parent R x local R,
      // world scale = parent s x local s, world translation = parent t + parent s x parent R x local t
      const float rd[9] = { c, s, 0, -s, c, 0, 0, 0, 1 };
      float local[9];

      for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++)
          local[r * 3 + k] = rp[0 * 3 + r] * rd[0 * 3 + k] + rp[1 * 3 + r] * rd[1 * 3 + k] + rp[2 * 3 + r] * rd[2 * 3 + k];

      float d[3] = { p.spot.x - tp[0], p.spot.y - tp[1], p.spot.z + lift - tp[2] };
      float t[3];

      for (int r = 0; r < 3; r++)
        t[r] = (rp[0 * 3 + r] * d[0] + rp[1 * 3 + r] * d[1] + rp[2 * 3 + r] * d[2]) / sp;

      std::memcpy(&field<float>(p.copy, VrGame::ObjectLocalRotation), local, sizeof(local));
      std::memcpy(&field<float>(p.copy, VrGame::ObjectLocalTranslation), t, sizeof(t));
      field<float>(p.copy, VrGame::ObjectLocalScale) = 1.0f / sp;
      field<uint32_t>(p.copy, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;

      if (p.back) {
        // R about X by -angle (the back's bottom goes back, then up): y' = c y - s z, z' = s y + c z with the sign that lifts it behind
        float ca = std::cos(-angle), sa = std::sin(-angle);
        const float rx[9] = { 1, 0, 0, 0, ca, -sa, 0, sa, ca };
        // Its own hinge h (the model's origin there) about hingeAt H: T = H + R (h - H)
        float hy = p.hinge.y - hingeAt.y, hz = p.hinge.z - hingeAt.z;
        float tb[3] = { p.hinge.x, hingeAt.y + ca * hy - sa * hz, hingeAt.z + sa * hy + ca * hz };
        std::memcpy(&field<float>(p.back, VrGame::ObjectLocalRotation), rx, sizeof(rx));
        std::memcpy(&field<float>(p.back, VrGame::ObjectLocalTranslation), tb, sizeof(tb));
        field<float>(p.back, VrGame::ObjectLocalScale) = 1.0f;
        field<uint32_t>(p.back, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
      }

      // 18/11 stage 2c: arms and legs a little outwards about the forward axis through their pivot (left +, right -)
      for (uint32_t i = 0; i < 4; i++) {
        if (!p.limb[i])
          continue;

        float a = (i < 2 ? g_armsDeg : g_legsDeg) * 0.0174533f * limbs * ((i % 2) == 0 ? 1.0f : -1.0f);
        float ca = std::cos(a), sa = std::sin(a);
        const float ry[9] = { ca, 0, sa, 0, 1, 0, -sa, 0, ca };
        float tl[3] = { p.limbPivot[i].x, p.limbPivot[i].y, p.limbPivot[i].z };
        std::memcpy(&field<float>(p.limb[i], VrGame::ObjectLocalRotation), ry, sizeof(ry));
        std::memcpy(&field<float>(p.limb[i], VrGame::ObjectLocalTranslation), tl, sizeof(tl));
        field<float>(p.limb[i], VrGame::ObjectLocalScale) = 1.0f;
        field<uint32_t>(p.limb[i], VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;

        // 18/11 stage 2d: its back half about its hinge's axis (Rodrigues, world = R p): R = c I + s [k]x + (1 - c) k k^T; in the limb's frame
        // its place is the hinge less the limb's pivot
        if (p.limbBack[i]) {
          float b = g_limbOpenDeg * 0.0174533f * limbs;
          float cb = std::cos(b), sb = std::sin(b), vb = 1.0f - cb;
          const Vec& k = p.limbAxis[i];
          const float rb[9] = {
            cb + k.x * k.x * vb,       k.x * k.y * vb - k.z * sb, k.x * k.z * vb + k.y * sb,
            k.y * k.x * vb + k.z * sb, cb + k.y * k.y * vb,       k.y * k.z * vb - k.x * sb,
            k.z * k.x * vb - k.y * sb, k.z * k.y * vb + k.x * sb, cb + k.z * k.z * vb };
          float tb2[3] = { p.limbHinge[i].x - p.limbPivot[i].x, p.limbHinge[i].y - p.limbPivot[i].y, p.limbHinge[i].z - p.limbPivot[i].z };
          std::memcpy(&field<float>(p.limbBack[i], VrGame::ObjectLocalRotation), rb, sizeof(rb));
          std::memcpy(&field<float>(p.limbBack[i], VrGame::ObjectLocalTranslation), tb2, sizeof(tb2));
          field<float>(p.limbBack[i], VrGame::ObjectLocalScale) = 1.0f;
          field<uint32_t>(p.limbBack[i], VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
        }
      }
      uint8_t update[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(p.copy, nullptr, update);
    }

    // 06/12 (user's picture 61, the Remnants Tesla armour parked at night: orange dashes and cyan quads floating around it, an orange ring over
    // the head): the cut models are rigid (split_pa.py drops the skin and bakes the bind pose), but split_pa.py cleared the "skinned" shader
    // flag only on BSShaderPPLightingProperty; the effect shapes (the Tesla's buttons TeslaEkArmorBut.dds emissive 2.5 orange, the shock
    // glows FXShockParticles01.dds emissive 0.30/1.00/0.78 cyan, FXPartTinyGlowy.dds; the Remnants' lights; the helmet's) use
    // BSShaderNoLightingProperty and kept it: BSShaderNoLighting::SelectVertexDeclaration (@fnv 0x00BC7720) picks the SKINNED vertex
    // declaration from ulFlags[0] bit 0x2, and without a skin those vertices are drawn at garbage places (48 shapes in 12 of the 92 files,
    // armadura\check_skinned_flags.py). Here, on every rigid shape of our copies (no skin instance at +0xBC), the shade property's
    // ulFlags[0] (+0x20: fAlpha +0x28, fFadeAlpha +0x2C as vr_body reads them) loses that bit; its z-buffer-test bit 0x80000000 checked first
    uint32_t    g_rigidFixed = 0;
    std::string g_rigidFixedNames;

    void rigidShaderFix(uintptr_t object, const std::string& name) {
      static const bool canProperty = VrGameMemory::matches(VrGame::ObjectGetProperty, VrGame::ObjectGetPropertyPrologue, sizeof(VrGame::ObjectGetPropertyPrologue));

      if (!canProperty || !VrGameMemory::readable(object + VrGame::GeometrySkinInstance, 4) || read<uintptr_t>(object, VrGame::GeometrySkinInstance))
        return;

      uintptr_t property = reinterpret_cast<uintptr_t (__thiscall*)(uintptr_t, uint32_t)>(VrGame::ObjectGetProperty)(object, VrGame::ShadePropertyType);

      if (!property || !VrGameMemory::readable(property + 0x20, 4))
        return;

      uint32_t& flags = *reinterpret_cast<uint32_t*>(property + 0x20);

      if ((flags & 0x2) && (flags & 0x80000000u)) {
        flags &= ~0x2u;
        g_rigidFixed++;

        if (g_rigidFixedNames.size() < 600)
          g_rigidFixedNames += (g_rigidFixedNames.empty() ? "'" : ", '") + name + "'";
      }
    }

    void hideParts(void* copy, uint32_t& hidden) {
      // Drawn only: no collision of its own; no meat caps, no Pip-Boy on the arm (its "PipBoyOff" arm stays)
      vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 24, [&hidden] (uintptr_t object, uint32_t) {
        *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;

        if (vrGameAsNode(object))
          return;

        std::string name = nameOf(object);
        rigidShaderFix(object, name);
        std::transform(name.begin(), name.end(), name.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

        // 06/12 (log of c10e12fbf923, the shapes line: the Enclave armours' 'limbcap' / 'bodycap' (16 each) and the helmet's 'helmetmeatcap'
        // drawn on the standing copy: the dismemberment's flesh caps the game shows only on a cut limb): any "meat" in the name, and the caps
        if (name.find("meat") != std::string::npos || name.rfind("pipboyon", 0) == 0 || name.rfind("limbcap", 0) == 0 || name.rfind("bodycap", 0) == 0
         || name.rfind("headcap", 0) == 0 || name.rfind("neckcap", 0) == 0) {
          field<uint32_t>(reinterpret_cast<void*>(object), VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;
          hidden++;
        }
      });
    }

    // 06/12 (user, test of f5544b36d55f: "the armours have something buggy, textures, things floating around"; no picture yet): once per armour
    // form a session, 1.5 s after its standing copy was hung, every shape under the item's 3D: ours (the copy and its pieces) and the item's
    // own, by name, culled or not, its world bound's centre from the spot (cm ahead / right / up, the armour's own frame) and radius; FAR =
    // drawn and its centre over 1.6 m across or outside -0.4..3.3 m up (a floating piece). Read only
    void logShapes(Parked& p, uintptr_t root) {
      static std::vector<uintptr_t> s_bases;

      if (p.shapesLogged || !p.copy || !p.drawnAt || GetTickCount64() - p.drawnAt < 1500)
        return;

      p.shapesLogged = true;

      if (std::find(s_bases.begin(), s_bases.end(), p.base) != s_bases.end() || s_bases.size() >= 16)
        return;

      s_bases.push_back(p.base);
      float s = std::sin(p.yaw), c = std::cos(p.yaw);
      std::string ours, items;
      uint32_t oursCount = 0, oursCulled = 0, oursFar = 0, itemsCount = 0, itemsDrawn = 0, oursGlow = 0, oursMisdrawn = 0;
      static const bool canProperty = VrGameMemory::matches(VrGame::ObjectGetProperty, VrGame::ObjectGetPropertyPrologue, sizeof(VrGame::ObjectGetPropertyPrologue));
      uintptr_t copy = reinterpret_cast<uintptr_t>(p.copy);

      vrVisitGameObjects(root, MaxDepth + 4, [&] (uintptr_t object, uint32_t) {
        if (vrGameAsNode(object))
          return;

        bool underCopy = false, culled = false;

        for (uintptr_t at = object; at; at = read<uintptr_t>(at, VrGame::ObjectParent)) {
          if (!VrGameMemory::readable(at, VrGame::ObjectFlags + 4))
            break;

          culled = culled || (read<uint32_t>(at, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled);

          if (at == copy)
            underCopy = true;

          if (at == root)
            break;
        }

        uintptr_t bound = VrGameMemory::readable(object + VrGame::ObjectWorldBound, 4) ? read<uintptr_t>(object, VrGame::ObjectWorldBound) : 0;
        std::string where = "no bound";
        bool floating = false;

        if (bound && VrGameMemory::readable(bound, VrGame::BoundSize)) {
          float dx = read<float>(bound, 0) - p.spot.x, dy = read<float>(bound, 4) - p.spot.y, dz = read<float>(bound, 8) - p.spot.z;
          float ahead = dx * s + dy * c, right = dx * c - dy * s;
          floating = !culled && (std::sqrt(ahead * ahead + right * right) > 1.6f * VrGameUnitsPerMetre || dz < -0.4f * VrGameUnitsPerMetre || dz > 3.3f * VrGameUnitsPerMetre);
          where = str::format(int(ahead / VrGameUnitsPerMetre * 100.0f), "/", int(right / VrGameUnitsPerMetre * 100.0f), "/", int(dz / VrGameUnitsPerMetre * 100.0f),
            " r", int(read<float>(bound, 12) / VrGameUnitsPerMetre * 100.0f));
        }

        // 06/12 (picture 61): a glow (an alpha property and a vertex-alpha effect shader) and a rigid shape whose shader still says skinned
        // (drawn misplaced: the glows floating around the Tesla armour)
        uintptr_t shade = canProperty ? reinterpret_cast<uintptr_t (__thiscall*)(uintptr_t, uint32_t)>(VrGame::ObjectGetProperty)(object, VrGame::ShadePropertyType) : 0;
        uintptr_t alpha = canProperty ? reinterpret_cast<uintptr_t (__thiscall*)(uintptr_t, uint32_t)>(VrGame::ObjectGetProperty)(object, 0) : 0;
        uint32_t shaderFlags = shade && VrGameMemory::readable(shade + 0x20, 4) ? read<uint32_t>(shade, 0x20) : 0;
        bool skinless = VrGameMemory::readable(object + VrGame::GeometrySkinInstance, 4) && !read<uintptr_t>(object, VrGame::GeometrySkinInstance);
        bool glow = alpha && (shaderFlags & 0x8);
        bool misdrawn = skinless && (shaderFlags & 0x2) && (shaderFlags & 0x80000000u);
        std::string entry = str::format("'", nameOf(object), "'", culled ? " culled" : "", " ", where, floating ? " FAR" : "", glow ? " GLOW" : "",
          misdrawn ? " SKINNED-FLAG(drawn misplaced)" : "");

        if (underCopy) {
          oursCount++;
          oursCulled += culled ? 1 : 0;
          oursFar += floating ? 1 : 0;
          oursGlow += glow && !culled ? 1 : 0;
          oursMisdrawn += misdrawn && !culled ? 1 : 0;

          if (ours.size() < 3600)
            ours += (ours.empty() ? "" : "; ") + entry;
        } else {
          itemsCount++;
          itemsDrawn += culled ? 0 : 1;

          if (items.size() < 1200)
            items += (items.empty() ? "" : "; ") + entry;
        }
      });

      log(str::format("shapes of the parked ", p.kind == 1 ? "armour" : "helmet", " ", hex(p.refId), " (base ", formText(p.base), "), cm ahead/right/up of its spot and radius: ",
        "OUR standing copy ", oursCount, " shape(s), ", oursCulled, " culled, ", oursFar, " FAR (floating), ", oursGlow, " GLOW, ", oursMisdrawn,
        " SKINNED-FLAG (a rigid shape drawn with the skinned shader: misplaced; must be 0) [", ours, "] | the ITEM's own 3D ", itemsCount, " shape(s), ",
        itemsDrawn, " still drawn [", items, "]"));
    }

    void dress(Parked& p, float angle, const Vec& hingeAt, float limbs, float lift) {
      if (p.failed)
        return;

      auto get3D = reinterpret_cast<Get3DFn>(read<uintptr_t>(read<uintptr_t>(p.ref, 0), VrGame::RefGet3DSlot));
      uintptr_t root = get3D(p.ref, nullptr);

      if (!root || !vrGameAsNode(root) || !VrGameMemory::readable(root, 0x9C))
        return;

      if (root != p.root || !p.copy || read<uintptr_t>(reinterpret_cast<uintptr_t>(p.copy), VrGame::ObjectParent) != root) {
        // Its 3D came (again): the old copy went with the old 3D
        if (p.copy)
          vrNodeAssign(&p.copy, nullptr);

        if (p.back)
          vrNodeAssign(&p.back, nullptr);

        for (void*& l : p.limb)
          vrNodeAssign(&l, nullptr);

        for (void*& l : p.limbBack)
          vrNodeAssign(&l, nullptr);

        std::string model = modelPath(p.base);
        std::string cut = model.empty() ? std::string() : splitName(model);
        void* backCopy = nullptr;
        void* loaded = nullptr;
        p.split = false;

        // 18/11 stage 2b: the cut models (front + back on its hinge) when they are there
        if (g_openOn && !cut.empty() && splitExists(cut)) {
          void* front = loadModel("fnvvr\\pa\\" + cut + "_f.nif");
          void* backModel = loadModel("fnvvr\\pa\\" + cut + "_b.nif");

          if (front && backModel && VrGameMemory::readable(reinterpret_cast<uintptr_t>(backModel), 0x70)) {
            const float* h = &field<float>(backModel, VrGame::ObjectLocalTranslation);
            p.hinge = { h[0], h[1], h[2] };
            backCopy = cloneObject(backModel);
            loaded = backCopy ? front : nullptr;
          }

          if (!loaded)
            log(str::format("the cut models of '", model, "' did not load: drawn whole"));
        }

        if (!loaded)
          loaded = model.empty() ? nullptr : loadModel(model);

        void* copy = loaded ? cloneObject(loaded) : nullptr;

        if (!copy) {
          p.failed = true;
          log(str::format("the parked ", p.kind == 1 ? "armour" : "helmet", " ", hex(p.refId), " (base ", formText(p.base), ") is NOT drawn standing: its model '",
            model, "' was not read (it lies on the ground as an item; A picks it up)"));
          return;
        }

        uint32_t hidden = 0;
        g_rigidFixed = 0;
        g_rigidFixedNames.clear();
        hideParts(copy, hidden);
        vrNodeAssign(&p.copy, copy);

        if (backCopy) {
          hideParts(backCopy, hidden);
          vrNodeAssign(&p.back, backCopy);
          reinterpret_cast<AttachFn>(field<void**>(copy, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(copy, backCopy, 1);
          p.split = read<uintptr_t>(reinterpret_cast<uintptr_t>(backCopy), VrGame::ObjectParent) == reinterpret_cast<uintptr_t>(copy);

          if (!p.split)
            vrNodeAssign(&p.back, nullptr);
        }

        // 18/11 stage 2c: arms and legs of a cut body (optional files)
        uint32_t limbs = 0;

        if (p.split) {
          static const char* const Suffix[4] = { "_la.nif", "_ra.nif", "_ll.nif", "_rl.nif" };

          for (uint32_t i = 0; i < 4; i++) {
            std::string file = "fnvvr\\pa\\" + cut + Suffix[i];

            if (!dataFileExists("Meshes\\" + file))
              continue;

            void* model = loadModel(file);
            void* piece = model ? cloneObject(model) : nullptr;

            if (!piece)
              continue;

            const float* pv = &field<float>(model, VrGame::ObjectLocalTranslation);
            p.limbPivot[i] = { pv[0], pv[1], pv[2] };
            hideParts(piece, hidden);
            vrNodeAssign(&p.limb[i], piece);
            reinterpret_cast<AttachFn>(field<void**>(copy, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(copy, piece, 1);

            if (read<uintptr_t>(reinterpret_cast<uintptr_t>(piece), VrGame::ObjectParent) == reinterpret_cast<uintptr_t>(copy))
              limbs++;
            else {
              vrNodeAssign(&p.limb[i], nullptr);
              continue;
            }

            // 18/11 stage 2d: its back half, a clamshell on its own hinge (the file's root: translation = the hinge, the rotation's first
            // three floats = the axis)
            static const char* const BackSuffix[4] = { "_lab.nif", "_rab.nif", "_llb.nif", "_rlb.nif" };
            std::string backFile = "fnvvr\\pa\\" + cut + BackSuffix[i];

            if (!dataFileExists("Meshes\\" + backFile))
              continue;

            void* backModel = loadModel(backFile);
            void* backPiece = backModel ? cloneObject(backModel) : nullptr;

            if (!backPiece)
              continue;

            const float* bh = &field<float>(backModel, VrGame::ObjectLocalTranslation);
            const float* ba = &field<float>(backModel, VrGame::ObjectLocalRotation);
            float al = std::sqrt(ba[0] * ba[0] + ba[1] * ba[1] + ba[2] * ba[2]);
            p.limbHinge[i] = { bh[0], bh[1], bh[2] };
            p.limbAxis[i] = al > 1e-4f ? Vec { ba[0] / al, ba[1] / al, ba[2] / al } : Vec { 0.0f, 0.0f, 1.0f };
            hideParts(backPiece, hidden);
            vrNodeAssign(&p.limbBack[i], backPiece);
            reinterpret_cast<AttachFn>(field<void**>(piece, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(piece, backPiece, 1);

            if (read<uintptr_t>(reinterpret_cast<uintptr_t>(backPiece), VrGame::ObjectParent) == reinterpret_cast<uintptr_t>(piece))
              limbs++;
            else
              vrNodeAssign(&p.limbBack[i], nullptr);
          }
        }

        reinterpret_cast<AttachFn>(field<void**>(reinterpret_cast<void*>(root), 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(reinterpret_cast<void*>(root), copy, 1);

        if (read<uintptr_t>(reinterpret_cast<uintptr_t>(copy), VrGame::ObjectParent) != root) {
          vrNodeAssign(&p.copy, nullptr);
          p.failed = true;
          log(str::format("the parked ", hex(p.refId), ": its standing copy could not be hung on its 3D"));
          return;
        }

        p.root = root;
        p.drawnAt = GetTickCount64();
        p.shapesLogged = false;

        if (p.dressLogs++ < 4)
          log(str::format("the parked ", p.kind == 1 ? "armour" : "helmet", " ", hex(p.refId), " (base ", formText(p.base), ") drawn STANDING from '", model,
            "' at ", p.spot.x, " ", p.spot.y, " ", p.spot.z, ", heading ", p.yaw * 57.2958f, " deg", p.spotKnown ? "" : " (spot not marked: the item's own place)",
            ", ", hidden, " part(s) hidden (meat caps, Pip-Boy), ", g_rigidFixed, " effect shape(s) with the skinned shader flag cleared (rigid now: drawn in place)",
            g_rigidFixed ? str::format(" [", g_rigidFixedNames, "]") : std::string(), p.split ? str::format("; its back opens on the hinge at ", p.hinge.y, " ", p.hinge.z,
            " (model units: back, up), ", limbs, " arm/leg piece(s)") : std::string("; drawn whole (no opening)")));
      }

      cullItem(root, p.copy);
      place(p, angle, hingeAt, limbs, lift);
      logShapes(p, root);
    }

    // ---- The parked ones -------------------------------------------------------------------------------------------------------------
    void refreshSpots() {
      std::vector<Spot> spots;

      for (const Parked& p : g_parked) {
        if (p.kind == 1)
          spots.push_back({ p.refId, p.ref, { p.spot.x, p.spot.y, p.spot.z + ChestHeight }, p.spot, p.yaw, p.split });
      }

      std::lock_guard<std::mutex> lock(g_mutex);
      g_spots = std::move(spots);
    }

    void readSpot(Parked& p) {
      double yaw = number(sRead, reinterpret_cast<void*>(p.ref), 1);
      double x = number(sRead, reinterpret_cast<void*>(p.ref), 2);
      double y = number(sRead, reinterpret_cast<void*>(p.ref), 3);
      double z = number(sRead, reinterpret_cast<void*>(p.ref), 4);
      p.spotKnown = yaw > -99990.0 && x > -99990.0 && y > -99990.0 && z > -99990.0;

      if (p.spotKnown) {
        p.spot = { float(x), float(y), float(z) };
        p.yaw = float(yaw) * 0.0174533f;
      } else {
        p.spot = { read<float>(p.ref, RefPosition), read<float>(p.ref, RefPosition + 4), read<float>(p.ref, RefPosition + 8) };
        p.yaw = read<float>(p.ref, RefRotationZ);
      }
    }

    void scan() {
      std::vector<Parked> found;
      uintptr_t pc = player();

      for (uint32_t i = 0; i < MostParked && pc; i++) {
        void* ref = nullptr;

        if (!vrNvseFormRefNumbers(sScan, reinterpret_cast<void*>(pc), float(i), 0, 0, 0, ref) || !ref)
          break;

        Parked p;
        p.ref   = reinterpret_cast<uintptr_t>(ref);

        if (!VrGameMemory::readableNow(p.ref, 0x48))
          continue;

        p.refId = read<uint32_t>(p.ref, VrGame::FormId);
        p.base  = read<uintptr_t>(p.ref, VrGame::RefBaseForm);
        p.kind  = int(number(sRead, ref, 0));

        if (!alive(p) || !isArmor(p.base))
          continue;

        // Already known: its copy and spot kept
        auto known = std::find_if(g_parked.begin(), g_parked.end(), [&p] (const Parked& q) { return q.ref == p.ref && q.refId == p.refId; });

        if (known != g_parked.end()) {
          found.push_back(*known);
          known->copy = nullptr;  // moved
          known->back = nullptr;

          for (void*& l : known->limb)
            l = nullptr;

          for (void*& l : known->limbBack)
            l = nullptr;
          continue;
        }

        readSpot(p);
        log(str::format("found the parked ", p.kind == 1 ? "armour" : p.kind == 2 ? "helmet" : "piece", " ", hex(p.refId), " (base ", formText(p.base), ") at ",
          p.spot.x, " ", p.spot.y, " ", p.spot.z, p.spotKnown ? "" : " (no spot marked: where the item is)"));
        vrNvcoopIgnoreRef(p.refId, true, "a parked power armour");
        found.push_back(p);
      }

      // The ones not found again: picked up, deleted, or their cell gone
      for (Parked& p : g_parked) {
        if (!p.copy)
          continue;

        bool live = alive(p);
        log(str::format("the parked ", hex(p.refId), " is gone from the loaded cells (", live ? "still there, not marked" : "picked up, deleted or unloaded", ")"));
        release(p, live);
      }

      g_parked = std::move(found);
      refreshSpots();
    }

    // 18/11 stage 2d: the first person's short dark fade (the game's own image space: FadeToBlack2sISFX 0xE815D, FadeInFromBlack2sISFX 0xE815E)
    void fade(uint32_t imodId, bool on, const char* why) {
      if (!g_fadeOn || g_thirdActive)
        return;

      if (!g_fadeTried) {
        g_fadeTried = true;
        g_fadeScript = vrNvseCompile("ref fvpaImod\nfloat fvpaOn\nfloat fvpaB\nfloat fvpaC\nbegin function {fvpaImod, fvpaOn, fvpaB, fvpaC}\n"
          "if fvpaOn\nApplyImageSpaceModifier fvpaImod\nelse\nRemoveImageSpaceModifier fvpaImod\nendif\nend\n");
        log(g_fadeScript ? "the fade's script compiled (the game's image space modifiers)" : "the fade's script did NOT compile: no fade");
      }

      void* imod = reinterpret_cast<FormByIdFn>(VrGame::FormById)(imodId);

      if (!g_fadeScript || !imod)
        return;

      vrNvseRunRefNumbers(g_fadeScript, imod, on ? 1.0f : 0.0f, 0.0f, 0.0f);
      log(str::format("fade: ", hex(imodId), on ? " on (" : " off (", why, ")"));
    }

    constexpr uint32_t ImodFadeToBlack = 0x000E815D;
    constexpr uint32_t ImodFadeInFromBlack = 0x000E815E;

    // ---- Getting out -----------------------------------------------------------------------------------------------------------------
    // 06/12: \p place (the vehicle menu's delivery) puts a NEW one from the player without his inventory (a script as sDrop with neither
    // UnequipItem nor RemoveItem); \p how the log's words
    bool parkOne(uintptr_t form, int kind, float health, const Vec& spot, float yaw, float itemAhead = 1.0f, void* place = nullptr,
        const char* how = nullptr) {
      void* ref = nullptr;
      float yawDeg = yaw * 57.2958f;
      // 18/11 (test of 7d01: "sometimes I get hurt getting in or out"): the item (a havok body of 20 kg, lying) was put on the very spot
      // the player stands on getting out and slid into getting in: pushed by the player's capsule it can be thrown into him. It lies
      // 1 m AHEAD of the standing armour now (the player comes and goes by its back; the standing copy is drawn at the spot, marked
      // apart in the AuxVar)
      Vec itemAt = { spot.x + std::sin(yaw) * itemAhead * VrGameUnitsPerMetre, spot.y + std::cos(yaw) * itemAhead * VrGameUnitsPerMetre, spot.z + 10.0f };

      if (!vrNvseFormRefNumbers(place ? place : sDrop, reinterpret_cast<void*>(form), itemAt.x, itemAt.y, itemAt.z, yawDeg, ref) || !ref) {
        log(str::format("the ", kind == 1 ? "armour" : "helmet", " ", formText(form), " was NOT put down (the drop script returned nothing: not in the inventory?)"));
        return false;
      }

      if (health > 0.0f && sHealthSetRef)
        vrNvseRunRefNumbers(sHealthSetRef, ref, health, 0, 0);

      double marked = number(sMark, ref, float(kind), yawDeg, spot.x, spot.y);
      vrNvseRunRefNumbers(sMarkZ, ref, spot.z, 0, 0);

      Parked p;
      p.ref   = reinterpret_cast<uintptr_t>(ref);
      p.refId = read<uint32_t>(p.ref, VrGame::FormId);
      p.base  = form;
      p.kind  = kind;
      p.spot  = spot;
      p.yaw   = yaw;
      p.spotKnown = true;
      // 18/11 stage 2b: left open behind; it closes once you walk away (not walked into again for 2.5 s)
      p.open = g_openOn ? 1.0f : 0.0f;
      p.target = p.open;
      p.walkInAfter = GetTickCount64() + 2500;
      vrNvcoopIgnoreRef(p.refId, true, "a parked power armour");
      log(str::format("the ", kind == 1 ? "armour" : "helmet", " ", formText(form), how ? how : " taken off and put down standing", " as ", hex(p.refId),
        " at ", spot.x, " ", spot.y, " ", spot.z, how ? std::string() : str::format(" (", g_behind / VrGameUnitsPerMetre, " m behind)"), ", heading ", yawDeg, " deg, condition ",
        health > 0.0f ? str::format(health) : std::string("not read"), marked == double(kind) ? ", marked" : ", NOT MARKED (JIP AuxVar?): not found again after a load"));

      if (g_parked.size() < MostParked)
        g_parked.push_back(p);

      return true;
    }

    void getOut() {
      uintptr_t pc = player();
      void* body = nullptr;
      void* head = nullptr;
      vrNvseForm(sEqBody, reinterpret_cast<void*>(pc), body);
      vrNvseForm(sEqHead, reinterpret_cast<void*>(pc), head);
      uintptr_t b = reinterpret_cast<uintptr_t>(body), h = reinterpret_cast<uintptr_t>(head);

      if (!isPowerArmor(b) || isHelmet(b)) {
        log(str::format("get out asked (", g_exitFrom, "): NOT done, the body piece worn is ", formText(b), " (no power armour flag 0x20); process says worn ",
          wornByProcess() ? 1 : 0));
        notice("Nenhuma armadura atomica vestida", "No power armor worn", 0.2f);
        return;
      }

      bool helmet = isPowerArmor(h) && isHelmet(h);

      // 18/11 stage 2d: in the third person (d3d9.vrPowerArmorThirdWalk) the view stays while you walk out and near the parked armour
      bool thirdWalkOut = g_thirdWanted && g_thirdActive && g_thirdWalk;

      if (g_thirdWanted && !thirdWalkOut) {
        g_thirdWanted = false;
        log("third person off: getting out");
      }

      float yaw = read<float>(pc, RefRotationZ);
      Vec at = { read<float>(pc, RefPosition), read<float>(pc, RefPosition + 4), read<float>(pc, RefPosition + 8) };
      // 18/11 stage 2c: with the cut models it stays where you stand, opens, and you are slid out of its back
      bool glideOut = g_openOn && sGlide;
      Vec spot = glideOut ? at : Vec { at.x - std::sin(yaw) * g_behind, at.y - std::cos(yaw) * g_behind, at.z };
      float hb = sHealthEq ? float(number(sHealthEq, reinterpret_cast<void*>(pc), 2)) : -1.0f;
      float hh = helmet && sHealthEq ? float(number(sHealthEq, reinterpret_cast<void*>(pc), 0)) : -1.0f;

      log(str::format("get out asked (", g_exitFrom, "): body ", formText(b), helmet ? str::format(", helmet ", formText(h)) : std::string(", no power helmet worn"),
        "; the player at ", at.x, " ", at.y, " ", at.z, " heading ", yaw * 57.2958f, " deg"));

      if (!parkOne(b, 1, hb, spot, yaw)) {
        notice("Nao deu para sair da armadura (veja o log)", "Could not get out of the armor (see the log)", 0.2f);
        return;
      }

      if (helmet)
        parkOne(h, 2, hh, spot, yaw);

      if (glideOut) {
        // Opens from shut (you are in it), you are slid back out through its back, the ray of the world shortening the way
        Vec to = { at.x - std::sin(yaw) * g_exitPush, at.y - std::cos(yaw) * g_exitPush, at.z };
        VrVector3 a3 = { at.x, at.y, at.z + 100.0f }, b3 = { to.x, to.y, to.z + 100.0f };
        float fraction = 1.0f;
        float way = g_exitPush;

        if (vrClimbWorldBetween(a3, b3, &fraction))
          way = std::max(0.0f, fraction * g_exitPush - 25.0f);

        to = { at.x - std::sin(yaw) * way, at.y - std::cos(yaw) * way, at.z };

        for (Parked& q : g_parked) {
          if (q.spot.x == spot.x && q.spot.y == spot.y && q.spot.z == spot.z) {
            q.open = 0.0f;
            q.target = 1.0f;
            q.walkInAfter = GetTickCount64() + 3500;

            if (q.kind == 1)
              playSound(q.ref, SoundOpen, "open");
          }
        }

        if (thirdWalkOut) {
          // Walking out backwards (the renderer pushes the stick back), the third person kept near the parked armour
          g_auto = { };
          g_auto.phase = 4;
          g_auto.start = at;
          g_auto.way = way;
          g_auto.yaw = yaw;
          g_thirdUnarmored = true;
          log(str::format("getting out in the third person: it opens and you walk ", way / VrGameUnitsPerMetre, " m out backwards; the third person stays near it"));
        } else {
          g_glide = { };
          g_glide.on = true;
          g_glide.from = at;
          g_glide.to = to;
          g_glide.delay = 0.35f;
          g_glide.dur = std::max(0.3f, g_glideSec * 1.3f);
          g_glide.enter = 0;
          fade(ImodFadeInFromBlack, true, "getting out");
          log(str::format("getting out: it opens where you stand and you slide ", way / VrGameUnitsPerMetre, " m out of its back",
            way + 1.0f < g_exitPush ? " (the world was nearer behind you)" : ""));
        }
      }

      refreshSpots();
      g_scanAt = GetTickCount64() + 1500;
      notice(glideOut ? "Saiu da armadura atomica" : "Saiu da armadura atomica: ela ficou em pe atras de voce",
        glideOut ? "Out of the power armor" : "Out of the power armor: it stands behind you", 0.6f);
    }

    // ---- Getting in ------------------------------------------------------------------------------------------------------------------
    bool wearOne(Parked& p, float slot) {
      float health = sHealthRef ? float(number(sHealthRef, reinterpret_cast<void*>(p.ref))) : -1.0f;
      uintptr_t base = p.base;
      release(p, true);
      double worn = number(sTake, reinterpret_cast<void*>(p.ref));
      vrNvcoopIgnoreRef(p.refId, false, "a parked power armour, worn");
      // 18/11 (test of 7b29: "NOT worn" logged, the body census right after showed it worn): EquipItem lands a frame or more later;
      // worn and its condition are seen to on the next main loops (g_confirm)
      Confirm c;
      c.base = base;
      c.slot = slot;
      c.health = health;
      c.at = GetTickCount64();
      c.body = p.kind == 1;
      g_confirm.push_back(c);
      log(str::format("the ", p.kind == 1 ? "armour" : "helmet", " ", hex(p.refId), " (base ", formText(base), ") taken back, EquipItem asked (worn at once: ",
        worn > 0.5 ? 1 : 0, "), condition ", health > 0.0f ? str::format(health) : std::string("not read")));
      p.ref = 0;
      return true;
    }

    void getIn(uint32_t refId) {
      auto it = std::find_if(g_parked.begin(), g_parked.end(), [refId] (const Parked& p) { return p.refId == refId && p.kind == 1; });

      if (it == g_parked.end() || !alive(*it)) {
        log(str::format("get in asked at ", hex(refId), ": NOT done, it is no longer there"));
        return;
      }

      if (!training()) {
        log(str::format("get in asked at ", hex(refId), ": NOT done, no Power Armor Training (PlayerCharacter +0x7C7 is 0: the game would refuse it)"));
        notice("Voce nao tem treinamento para armadura atomica", "You don't have Power Armor Training", 0.3f);
        return;
      }

      void* body = nullptr;
      vrNvseForm(sEqBody, reinterpret_cast<void*>(player()), body);

      if (isPowerArmor(reinterpret_cast<uintptr_t>(body)) || wornByProcess()) {
        log(str::format("get in asked at ", hex(refId), ": NOT done, a power armour is worn already (", formText(reinterpret_cast<uintptr_t>(body)), ")"));
        notice("Saia da armadura atual primeiro (menu VR > Corpo)", "Get out of the armor you wear first (VR menu > Body)", 0.3f);
        return;
      }

      Vec spot = it->spot;
      bool ok = wearOne(*it, 2.0f);

      // Its helmet, parked with it
      for (Parked& p : g_parked) {
        if (p.kind != 2 || !p.ref || !alive(p))
          continue;

        float dx = p.spot.x - spot.x, dy = p.spot.y - spot.y, dz = p.spot.z - spot.z;

        if (dx * dx + dy * dy + dz * dz < HelmetPairRange * HelmetPairRange)
          wearOne(p, 0.0f);
      }

      g_parked.erase(std::remove_if(g_parked.begin(), g_parked.end(), [] (const Parked& p) { return !p.ref; }), g_parked.end());
      refreshSpots();

      (void) ok;
    }

  }


  // ---- 06/12 (user: "Titans of The New West 2.0, remember the suit that opens?"; study C:\src\fnv-re\titans-tnw2-analise.md): the armour's
  // weight. Its behaviour only (the mod is CC BY-NC-SA: none of its files, sounds or code), with the game's own fields and sounds, and only
  // while a power armour body piece is worn (the game's process +0x128):
  //  - no fall damage (d3d9.vrPowerArmorNoFallDamage): once the game's own fall (the character controller's fall start +0x544 over the
  //    player) passes NoFallFrom, the fall's start is kept at the player each main loop (+0x544 = z, the fall time +0x548 = 0), as vr_climb's
  //    noFall and JIP's ResetFallTime do: Actor::Move (@fnv 0x008A62B0) then finds no fall distance over fJumpFallHeightMin (600 units in
  //    FalloutNV.esm) when it lands. The mod's own way (TNWJumpTracker: ResetFallTime every frame while in the air)
  //  - the landing's impact (d3d9.vrPowerArmorImpact, the mod's "Titan Impact"): a landing (the controller's state +0x3F0, vr_climb.cpp:
  //    1 jumping / 2 in the air -> 0 on the ground) after a drop of vrPowerArmorImpactMinDrop m or more: our blast (vr_own_car's vrOwnCarBlast:
  //    the characters within the radius with a clear line, damage and PushActorAway by distance; never the player, a co-op peer; a teammate
  //    only pushed), the game's FSTLandHardHeavy at the player, the game's DisplacerImpactExplosion as the dust if asked (ImpactBurst)
  //  - the weight in the hands (d3d9.vrPowerArmorStepRumble; the mod shakes the camera at each step and landing, a shaking view sickens in
  //    VR): a short pulse on both controllers at each stride on the ground (its length from the speed) and on a landing (harder the higher)
  // Nothing is kept to put back on taking it off: the fall's start is the game's own field, written only while falling in it.
  namespace {

    constexpr uintptr_t ProcessLevel        = 0x28;    // <= 1: high (the controller is there)
    constexpr uintptr_t ProcessController   = 0x138;
    constexpr uintptr_t ControllerState     = 0x3F0;   // 0 on the ground, 1 jumping, 2 in the air (vr_climb.cpp, bhkCharacterController::Move)
    constexpr uintptr_t ControllerFallStart = 0x544;
    constexpr uintptr_t ControllerFallTime  = 0x548;
    // FalloutNV.esm: FSTLandHardHeavy (the game's own hard landing, Actor::Move plays it on a damaging fall), DisplacerImpactExplosion (damage 0,
    // force 50, radius 100 units)
    constexpr uint32_t  SoundLandHeavy      = 0x0005A725;
    constexpr uint32_t  ExplosionDust       = 0x00164BE1;
    constexpr float     NoFallFrom          = 1.5f;    // m of the game's own fall before its start is kept at the player
    constexpr float     U                   = VrGameUnitsPerMetre;

    bool                 g_noFallKey   = true;
    bool                 g_impactKey   = true;
    bool                 g_stepsKey    = true;
    std::atomic<int32_t> g_noFallMenu  { -1 };
    std::atomic<int32_t> g_impactMenu  { -1 };
    std::atomic<int32_t> g_stepsMenu   { -1 };
    float                g_impactMinDrop = 5.0f;
    float                g_impactRadius  = 5.0f;
    float                g_impactDamage  = 65.0f;
    float                g_impactForce   = 16.0f;
    bool                 g_impactBurst   = false;
    void*                g_burstScript   = nullptr;
    bool                 g_burstTried    = false;
    uint32_t             g_weightLogs    = 0;
    uint32_t             g_impacts       = 0;

    bool noFallOn() { int32_t m = g_noFallMenu.load(); return m >= 0 ? m != 0 : g_noFallKey; }
    bool impactOn() { int32_t m = g_impactMenu.load(); return m >= 0 ? m != 0 : g_impactKey; }
    bool stepsOn()  { int32_t m = g_stepsMenu.load();  return m >= 0 ? m != 0 : g_stepsKey; }

    void weightLog(const std::string& text) {
      // its own count: the module's log() stops at 500 lines
      if (g_weightLogs++ < 400)
        Logger::info(str::format("VR: PowerArmor: weight: ", text));
    }

    // Both controllers, 120 ms (the renderer's vrPowerArmorTakeMessage), the strongest asked since the last frame
    void rumble(float amount) {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_pulse = std::max(g_pulse, std::clamp(amount, 0.0f, 1.0f));
    }

    struct Weight {
      bool      worn      = false;
      bool      settings[3] = { };
      bool      said      = false;
      // the fall
      bool      air       = false;
      bool      forgot    = false;   // part of it outside the game on foot (a menu, a vehicle, a load): no impact
      int32_t   fromState = -1;
      float     top       = 0.0f;    // the fall's start (units): the game's own, or another system's (a climb's hold, a ride, a parachute)
      float     high      = 0.0f;    // our own highest point this time in the air (for the log)
      bool      wrote     = false;   // the fall's start written by us on the last main loop
      float     written   = 0.0f;
      uint32_t  kept      = 0;
      bool      keptSaid  = false;
      float     airT      = 0.0f;
      ULONGLONG notLiveSince = 0;
      // the strides
      Vec       last      = { };
      bool      lastKnown = false;
      float     speed     = 0.0f;    // m/s across, filtered 0.2 s
      float     walked    = 0.0f;    // m since the last pulse
      float     sumWalked = 0.0f;
      float     sumT      = 0.0f;
      uint32_t  pulses    = 0;
      std::chrono::steady_clock::time_point at = { };
      bool      atKnown   = false;
    };

    Weight g_weight;

    uintptr_t weightController(uintptr_t pc) {
      uintptr_t process = VrGameMemory::readable(pc + VrGame::ActorProcess, 4) ? read<uintptr_t>(pc, VrGame::ActorProcess) : 0;

      if (!process || !VrGameMemory::readable(process + ProcessController, 4) || !VrGameMemory::readable(process + ProcessLevel, 1)
       || read<uint8_t>(process, ProcessLevel) > 1)
        return 0;

      uintptr_t control = read<uintptr_t>(process, ProcessController);
      return control && VrGameMemory::readable(control + ControllerState, 4) && VrGameMemory::readable(control + ControllerFallStart, 8) ? control : 0;
    }

    void forgetFall(Weight& W) {
      W.air = false;
      W.wrote = false;
      W.forgot = false;
    }

    // The landing: the drop from the fall's start, the rumble, the impact
    void landed(Weight& W, uintptr_t pc, const Vec& p, int32_t state, bool live, bool impact, bool steps) {
      float drop = (W.top - p.z) / U;
      float highest = (W.high - p.z) / U;
      bool ground = state == 0;

      if (drop >= 1.0f || W.kept)
        weightLog(str::format("landed ", ground ? "on the ground" : str::format("in another state (", state, ": water?)"), " after a drop of ", drop,
          " m (the fall's start; our highest point ", highest, " m over), ", W.airT, " s in the air (state ", W.fromState, " -> ", state, "), its start kept at the player on ",
          W.kept, " main loop(s): ", W.kept ? "no fall damage" : "the game's own fall (under 1.5 m or d3d9.vrPowerArmorNoFallDamage off)"));

      if (!ground)
        return;

      if (steps && drop >= 1.0f) {
        float amount = drop >= 7.0f ? 1.0f : drop >= 3.5f ? 0.65f : 0.35f;
        rumble(amount);
        weightLog(str::format("landing rumble ", amount, " (", drop, " m; d3d9.vrPowerArmorStepRumble)"));
      }

      if (!impact || drop < g_impactMinDrop)
        return;

      if (!live || W.forgot) {
        weightLog(str::format("impact NOT made: the ", drop, " m fall was ", !live ? "landed" : "partly", " outside the game on foot (a menu, a vehicle, a load)"));
        return;
      }

      // Stronger with the height: from the least drop to 3 times it
      float k = std::clamp((drop - g_impactMinDrop) / (2.0f * g_impactMinDrop), 0.0f, 1.0f);
      float radius = g_impactRadius + 2.0f * k;
      float damage = g_impactDamage + 110.0f * k;
      float force  = g_impactForce + 8.0f * k;
      uint32_t shot = ++g_impacts;
      weightLog(str::format("IMPACT #", shot, ": landed from ", drop, " m (>= ", g_impactMinDrop, " m, d3d9.vrPowerArmorImpact): shockwave at the feet ", p.x, " ", p.y, " ", p.z,
        ", radius ", radius, " m, damage ", damage, ", push ", force, " (the 'VR: Blast (power armour landing #", shot, ")' and 'Own car hit' lines next), sound ",
        g_sounds ? "FSTLandHardHeavy" : "off (d3d9.vrPowerArmorSounds)", ", dust ", g_impactBurst ? "the game's displacer explosion" : "off (d3d9.vrPowerArmorImpactBurst)"));
      rumble(1.0f);
      playSound(pc, SoundLandHeavy, "the heavy landing");
      vrOwnCarBlast(VrVector3 { p.x, p.y, p.z }, radius, damage, force, 0.0f, "power armour landing", shot);

      if (g_impactBurst) {
        if (!g_burstTried) {
          g_burstTried = true;
          g_burstScript = vrNvseCompile("ref fvpaRef\nref fvpaExp\nfloat fvpaN\nbegin function {fvpaRef, fvpaExp, fvpaN}\nfvpaRef.PlaceAtMe fvpaExp 1\nend\n");
          weightLog(g_burstScript ? "the dust's script compiled (PlaceAtMe)" : "the dust's script did NOT compile: no dust");
        }

        void* dust = reinterpret_cast<FormByIdFn>(VrGame::FormById)(ExplosionDust);

        if (g_burstScript && dust)
          vrNvseRunRefRefNumber(g_burstScript, reinterpret_cast<void*>(pc), dust, 0.0f);
        else if (!dust)
          weightLog("the dust explosion 164be1 is not in the game");
      }
    }

    // The game's main loop (before the frame's update), after the scripts compiled
    void weightTick(bool live) {
      // the renderer's "live" leaves out the Titan, the aircraft and the creatures; our cars / tanks, the Drivables' rides and the Warthog's
      // seat (a car's jump lands too) are left out here: no impact, no strides (the fall's start is still kept)
      live = live && !vrOwnCarSeated() && !vrOwnCarJustLeft() && !vrDrivablesBlocksArmorTap() && !vrWarthogSeatActive();
      Weight& W = g_weight;
      auto now = std::chrono::steady_clock::now();
      float dt = W.atKnown ? std::clamp(std::chrono::duration<float>(now - W.at).count(), 0.0f, 0.25f) : 0.0f;
      W.at = now;
      W.atKnown = true;

      uintptr_t pc = player();
      bool worn = pc && wornByProcess();
      bool noFall = noFallOn(), impact = impactOn(), steps = stepsOn();

      if (worn != W.worn || (worn && (noFall != W.settings[0] || impact != W.settings[1] || steps != W.settings[2]))) {
        if (worn)
          weightLog(str::format("a power armour is worn: no fall damage ", noFall ? "ON" : "off", ", landing impact ",
            impact ? str::format("ON (from ", g_impactMinDrop, " m: radius ", g_impactRadius, "-", g_impactRadius + 2.0f, " m, damage ", g_impactDamage, "-", g_impactDamage + 110.0f,
              ", push ", g_impactForce, "-", g_impactForce + 8.0f, ")") : std::string("off"), ", step rumble ", steps ? "ON" : "off"));
        else
          weightLog(str::format("no power armour worn now: falls, landings and steps are the game's again; nothing to put back (the fall's start was "
            "only kept while falling in it", W.air ? "; this fall left to the game" : "", ")"));

        W.worn = worn;
        W.settings[0] = noFall;
        W.settings[1] = impact;
        W.settings[2] = steps;
        forgetFall(W);
        W.lastKnown = false;
        W.walked = 0.0f;
      }

      if (!worn || !(noFall || impact || steps))
        return;

      uintptr_t control = weightController(pc);
      Vec p = { read<float>(pc, RefPosition), read<float>(pc, RefPosition + 4), read<float>(pc, RefPosition + 8) };

      if (!control || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
        forgetFall(W);
        W.lastKnown = false;
        return;
      }

      int32_t state = int32_t(read<uint32_t>(control, ControllerState));
      float fallStart = read<float>(control, ControllerFallStart);
      bool airborne = state == 1 || state == 2;

      // Out of the game on foot (a menu, V.A.T.S., a vehicle, a load) over 0.5 s: no impact for this fall (the fall's start still kept)
      if (!live) {
        if (!W.notLiveSince)
          W.notLiveSince = GetTickCount64();
        else if (W.air && !W.forgot && GetTickCount64() - W.notLiveSince > 500) {
          W.forgot = true;
          weightLog("a fall outside the game on foot for 0.5 s (a menu, a vehicle, a load): no impact at its landing");
        }
      } else {
        W.notLiveSince = 0;
      }

      // Moved at once (a door, a load, another system's SetPos): the fall and the stride start again
      if (W.lastKnown) {
        float jx = p.x - W.last.x, jy = p.y - W.last.y, jz = p.z - W.last.z;

        if (jx * jx + jy * jy + jz * jz > (10.0f * U) * (10.0f * U)) {
          if (W.air)
            weightLog(str::format("the fall forgotten: the player was moved ", std::sqrt(jx * jx + jy * jy + jz * jz) / U, " m at once"));

          forgetFall(W);
          W.lastKnown = false;
          W.walked = 0.0f;
        }
      }

      // ---- the fall
      if (airborne) {
        if (!W.air) {
          W.air = true;
          W.forgot = !live;
          W.fromState = state;
          W.top = std::isfinite(fallStart) ? fallStart : p.z;
          W.high = p.z;
          W.airT = 0.0f;
          W.kept = 0;
          W.keptSaid = false;
          W.wrote = false;
        } else if (!W.wrote || !std::isfinite(fallStart) || std::abs(fallStart - W.written) > 2.0f) {
          // not ours: the game's own fall start, or another system's (a climb's hold, a parachute, a ride)
          W.top = std::isfinite(fallStart) ? fallStart : p.z;
        }

        W.high = std::max(W.high, p.z);
        W.airT += dt;

        if (noFall && W.top - p.z > NoFallFrom * U) {
          *reinterpret_cast<float*>(control + ControllerFallStart) = p.z;
          *reinterpret_cast<float*>(control + ControllerFallTime)  = 0.0f;
          W.written = p.z;
          W.wrote = true;
          W.kept++;

          if (!W.keptSaid) {
            W.keptSaid = true;
            weightLog(str::format("no fall damage: falling ", (W.top - p.z) / U, " m so far (the game's fall start ", W.top, ", the player at ", p.z,
              ", state ", state, "): its start kept at the player from here on (d3d9.vrPowerArmorNoFallDamage)"));
          }
        } else {
          W.wrote = false;
        }
      } else if (W.air) {
        landed(W, pc, p, state, live, impact, steps);
        forgetFall(W);
      }

      // ---- the strides (on the ground, walking, in game on foot; not while slid in / out of a parked one)
      if (W.lastKnown && dt > 0.0f) {
        float dx = p.x - W.last.x, dy = p.y - W.last.y;
        float d = std::sqrt(dx * dx + dy * dy) / U;

        if (d < 0.5f) {
          W.speed += (d / dt - W.speed) * (1.0f - std::exp(-dt / 0.2f));

          if (steps && live && state == 0 && !g_glide.on && W.speed > 0.4f) {
            W.walked += d;
            W.sumWalked += d;
            // about 0.7 m a step walking (1.4 m/s), 1.35 m running (4 m/s)
            float stride = std::clamp(0.35f + 0.25f * W.speed, 0.6f, 1.5f);

            if (W.walked >= stride) {
              W.walked -= stride;
              W.pulses++;
              rumble(std::clamp(0.12f + 0.04f * W.speed, 0.12f, 0.3f));
            }
          } else if (W.speed < 0.2f) {
            W.walked = 0.0f;
          }
        }
      }

      W.last = p;
      W.lastKnown = true;
      W.sumT += dt;

      if (W.sumT >= 10.0f) {
        if (W.pulses)
          weightLog(str::format("step rumble: ", W.pulses, " pulse(s) in the last ", W.sumT, " s over ", W.sumWalked, " m walked (d3d9.vrPowerArmorStepRumble)"));

        W.sumT = 0.0f;
        W.sumWalked = 0.0f;
        W.pulses = 0;
      }
    }

  }


  void vrPowerArmorWeightConfigure(bool noFallDamage, bool impact, bool stepRumble, float impactMinDropMetres, float impactRadiusMetres,
      float impactDamage, float impactForce, bool impactBurst) {
    g_noFallKey     = noFallDamage;
    g_impactKey     = impact;
    g_stepsKey      = stepRumble;
    g_impactMinDrop = std::clamp(impactMinDropMetres, 1.5f, 50.0f);
    g_impactRadius  = std::clamp(impactRadiusMetres, 0.5f, 20.0f);
    g_impactDamage  = std::clamp(impactDamage, 0.0f, 1000.0f);
    g_impactForce   = std::clamp(impactForce, 0.0f, 60.0f);
    g_impactBurst   = impactBurst;
    Logger::info(str::format("VR: PowerArmor: weight (only with a power armour worn; the Titans of the New West's ideas, our code): no fall damage ",
      noFallDamage ? "ON" : "OFF", " (d3d9.vrPowerArmorNoFallDamage); landing impact ", impact ? "ON" : "OFF", " (d3d9.vrPowerArmorImpact) from ", g_impactMinDrop,
      " m (ImpactMinDrop), radius ", g_impactRadius, " m +2 (ImpactRadius), damage ", g_impactDamage, " +110 (ImpactDamage), push ", g_impactForce, " +8 (ImpactForce), dust ",
      impactBurst ? "on" : "off", " (ImpactBurst); step rumble ", stepRumble ? "ON" : "OFF", " (d3d9.vrPowerArmorStepRumble); the VR menu's rows (vr_options.ini) win once chosen"));
  }


  void vrPowerArmorWeightMenu(int32_t noFall, int32_t impact, int32_t steps) {
    int32_t was[3] = { g_noFallMenu.exchange(noFall < 0 ? -1 : int32_t(noFall != 0)), g_impactMenu.exchange(impact < 0 ? -1 : int32_t(impact != 0)),
                       g_stepsMenu.exchange(steps < 0 ? -1 : int32_t(steps != 0)) };

    if (was[0] != g_noFallMenu.load() || was[1] != g_impactMenu.load() || was[2] != g_stepsMenu.load())
      Logger::info(str::format("VR: PowerArmor: weight from vr_options.ini / the VR menu: no fall damage ", noFallOn() ? "ON" : "off", g_noFallMenu.load() < 0 ? " (the key)" : "",
        ", landing impact ", impactOn() ? "ON" : "off", g_impactMenu.load() < 0 ? " (the key)" : "", ", step rumble ", stepsOn() ? "ON" : "off", g_stepsMenu.load() < 0 ? " (the key)" : ""));
  }


  bool vrPowerArmorNoFallDamageOn() { return noFallOn(); }
  bool vrPowerArmorImpactOn() { return impactOn(); }
  bool vrPowerArmorStepRumbleOn() { return stepsOn(); }


  void vrPowerArmorConfigure(bool on, float reachMetres, float holdSeconds, float behindMetres) {
    g_on     = on;
    g_reach  = std::clamp(reachMetres, 0.2f, 2.0f) * VrGameUnitsPerMetre;
    g_hold   = std::clamp(holdSeconds, 0.1f, 5.0f);
    g_behind = std::clamp(behindMetres, 0.3f, 3.0f) * VrGameUnitsPerMetre;
    Logger::info(str::format("VR: PowerArmor: getting into the game's power armour left standing ", on ? "ON" : "OFF", " (d3d9.vrPowerArmorEnter); both hands within ",
      reachMetres, " m of its chest (d3d9.vrPowerArmorReach) and both grips held ", g_hold, " s (d3d9.vrPowerArmorHoldSeconds); getting out (VR menu > Corpo) puts it ",
      behindMetres, " m behind (d3d9.vrPowerArmorExitBehind)"));
  }


  void vrPowerArmorOpenConfigure(bool open, float degrees, float openSeconds, float closeSeconds, bool walkIn, float walkInSeconds,
      bool twoHand, float closeAwaySeconds) {
    g_openOn    = open;
    g_openDeg   = std::clamp(degrees, 10.0f, 170.0f);
    g_openSec   = std::clamp(openSeconds, 0.05f, 5.0f);
    g_closeSec  = std::clamp(closeSeconds, 0.05f, 5.0f);
    g_walkIn    = walkIn;
    g_walkInSec = std::clamp(walkInSeconds, 0.1f, 5.0f);
    g_twoHand   = twoHand;
    g_closeAway = std::clamp(closeAwaySeconds, 0.5f, 60.0f);
    Logger::info(str::format("VR: PowerArmor: opening ", open ? "ON" : "OFF", " (d3d9.vrPowerArmorOpen): the back lifts ", g_openDeg, " deg in ", g_openSec,
      " s, closes in ", g_closeSec, " s (OpenDegrees/OpenSeconds/CloseSeconds); a hand at its back or shoulders + grip or trigger, or the right hand pointing + A, opens / closes it; ",
      walkIn ? str::format("walking in (the head inside ", g_walkInSec, " s) closes it and wears it") : std::string("walking in OFF"),
      " (d3d9.vrPowerArmorWalkIn / WalkInSeconds); away 1.2 m for ", g_closeAway, " s it closes (CloseAwaySeconds); the two-hand gesture ",
      twoHand ? "also" : "OFF", " (d3d9.vrPowerArmorTwoHandEnter)"));
  }


  void vrPowerArmorMoveConfigure(bool aButton, float exitHoldSeconds, float glideSeconds, float exitPushMetres, float armsDegrees,
      float legsDegrees, float helmetLiftMetres, bool sounds, float gazeMetres) {
    g_aButton     = aButton;
    g_exitHoldSec = std::clamp(exitHoldSeconds, 0.3f, 5.0f);
    g_glideSec    = std::clamp(glideSeconds, 0.1f, 3.0f);
    g_exitPush    = std::clamp(exitPushMetres, 0.0f, 3.0f) * VrGameUnitsPerMetre;
    g_armsDeg     = std::clamp(armsDegrees, 0.0f, 60.0f);
    g_legsDeg     = std::clamp(legsDegrees, 0.0f, 45.0f);
    g_helmetLift  = std::clamp(helmetLiftMetres, 0.0f, 0.5f) * VrGameUnitsPerMetre;
    g_sounds      = sounds;
    g_gazeRange   = std::clamp(gazeMetres, 0.3f, 5.0f) * VrGameUnitsPerMetre;
    Logger::info(str::format("VR: PowerArmor: A ", aButton ? "ON" : "OFF", " (d3d9.vrPowerArmorAButton): looking (", gazeMetres,
      " m, d3d9.vrPowerArmorGazeRange) or pointing at a parked one, A opens it, A again slides you in (", g_glideSec, " s, d3d9.vrPowerArmorGlideSeconds); wearing one, ",
      "A held ", g_exitHoldSec, " s with the right hand empty and nothing to activate gets out (d3d9.vrPowerArmorExitHoldSeconds), slid ", exitPushMetres,
      " m out of its back (d3d9.vrPowerArmorExitPush); arms ", g_armsDeg, " / legs ", g_legsDeg, " deg out (ArmsDegrees / LegsDegrees), helmet up ",
      helmetLiftMetres, " m (HelmetLift), sounds ", sounds ? "on" : "off", " (d3d9.vrPowerArmorSounds)"));
  }


  VrPowerArmorOutput vrPowerArmorInput(const VrPowerArmorInput& in) {
    VrPowerArmorOutput out;

    if (!g_on)
      return out;

    std::lock_guard<std::mutex> lock(g_mutex);
    g_in   = in;
    g_inAt = GetTickCount64();

    if (in.live)
      g_liveAt = g_inAt;

    // New presses (a press already held when it came near is not one)
    bool gripNew[2], trigNew[2];

    for (uint32_t h = 0; h < 2; h++) {
      gripNew[h] = in.grip[h] && !g_prevGrip[h];
      trigNew[h] = in.trigger[h] && !g_prevTrig[h];
      g_prevGrip[h] = in.grip[h];
      g_prevTrig[h] = in.trigger[h];

      if (!in.grip[h])
        g_ownGrip[h] = false;

      if (!in.trigger[h])
        g_ownTrig[h] = false;
    }

    bool aNew = in.a && !g_prevA;
    g_prevA = in.a;

    if (!in.a)
      g_ownA = false;

    // 18/11 stage 2b: a hand at its back or shoulders with a new grip / trigger, or the right hand pointing at it with a new A: open / close
    if (g_openOn && in.live && !g_busy && !g_toggleAsked) {
      for (const Spot& sp : g_spots) {
        if (!sp.split)
          continue;

        float c = std::cos(sp.yaw), sn = std::sin(sp.yaw);
        auto local = [&] (const VrVector3& w) {
          float dx = w.x - sp.feet.x, dy = w.y - sp.feet.y;
          return Vec { dx * c - dy * sn, dx * sn + dy * c, w.z - sp.feet.z };
        };
        const Vec Points[3] = { { 0.0f, -16.0f, 95.0f }, { -18.0f, -4.0f, 110.0f }, { 18.0f, -4.0f, 110.0f } };
        const float Reach = 0.35f * VrGameUnitsPerMetre;

        for (uint32_t h = 0; h < 2 && !g_toggleAsked; h++) {
          if (!in.tracked[h] || !(gripNew[h] || trigNew[h]))
            continue;

          Vec l = local(in.hand[h]);
          float best = 1e9f;

          for (const Vec& q : Points)
            best = std::min(best, std::sqrt((l.x - q.x) * (l.x - q.x) + (l.y - q.y) * (l.y - q.y) + (l.z - q.z) * (l.z - q.z)));

          if (best <= Reach) {
            g_toggleAsked = sp.refId;
            g_toggleWhy = h ? (gripNew[h] ? "the right hand at its back, grip" : "the right hand at its back, trigger")
                            : (gripNew[h] ? "the left hand at its back, grip" : "the left hand at its back, trigger");

            if (gripNew[h])
              g_ownGrip[h] = true;
            else
              g_ownTrig[h] = true;
          }
        }

        if (g_toggleAsked)
          break;
      }
    }

    // 18/11 stage 2c: A. The parked armour A is for: its item under the game's activation (A would pick it up), pointed at with the right
    // hand (3 m), or looked at from near (d3d9.vrPowerArmorGazeRange) with nothing else to activate
    uint32_t aimed = 0;
    const char* aimedWhy = "";

    if (g_aButton && in.live && !g_busy) {
      for (const Spot& sp : g_spots) {
        if (in.activateRef && in.activateRef == sp.ref) {
          aimed = sp.refId;
          aimedWhy = "its item under the activation";
          break;
        }
      }

      for (const Spot& sp : g_spots) {
        if (aimed || !in.tracked[1])
          break;

        VrVector3 f = in.aim[1];
        float fl = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);

        if (fl > 1e-4f) {
          float dx = sp.chest.x - in.hand[1].x, dy = sp.chest.y - in.hand[1].y, dz = sp.chest.z - in.hand[1].z;
          float t = (dx * f.x + dy * f.y + dz * f.z) / fl;
          float d2 = dx * dx + dy * dy + dz * dz - t * t;
          const float Range = 3.0f * VrGameUnitsPerMetre, Aim = 0.45f * VrGameUnitsPerMetre;

          if (t > 0.0f && t < Range && d2 < Aim * Aim) {
            aimed = sp.refId;
            aimedWhy = "pointed at with the right hand";
          }
        }
      }

      for (const Spot& sp : g_spots) {
        if (aimed || !in.headKnown || in.activateRef)
          break;

        float dx = sp.chest.x - in.head.x, dy = sp.chest.y - in.head.y, dz = sp.chest.z - in.head.z;
        float flat = std::sqrt((sp.feet.x - in.head.x) * (sp.feet.x - in.head.x) + (sp.feet.y - in.head.y) * (sp.feet.y - in.head.y));
        float l = std::sqrt(dx * dx + dy * dy + dz * dz);
        float fl = std::sqrt(in.headFwd.x * in.headFwd.x + in.headFwd.y * in.headFwd.y + in.headFwd.z * in.headFwd.z);

        if (flat < g_gazeRange && l > 1.0f && fl > 1e-4f && (dx * in.headFwd.x + dy * in.headFwd.y + dz * in.headFwd.z) / (l * fl) > 0.82f) {
          aimed = sp.refId;
          aimedWhy = "looked at from near";
        }
      }
    }

    // 02/12 c (the d910 log: 'LEFT the ride' then at once 'PowerArmor: third person ASKED (A tapped ...)': New Vegas Drivables' A (Activate)
    // gets in and out of its rides, and its tap switched our third person: the game's camera behind, the body hidden on getting out):
    // no tap in a ride nor for 2 s after (d3d9.vrDrivablesNoArmorTap); a third person asked when boarding is let go
    if (vrDrivablesBlocksArmorTap()) {
      g_aTapOk = false;

      if (g_thirdWanted) {
        g_thirdWanted = false;
        Logger::info("VR: PowerArmor: third person off: in a New Vegas Drivables ride (its A gets in and out; d3d9.vrDrivablesNoArmorTap)");
      }
    }

    // A tap (third person): from its press, while nothing is aimed at nor to be activated, let go within 0.35 s, wearing one
    if (aNew) {
      g_aPressT = 0.0f;
      g_aTapOk = g_thirdKey && in.live && (g_wornNow || g_thirdUnarmored) && !aimed && !in.activateRef && !vrDrivablesBlocksArmorTap();
    } else if (in.a) {
      g_aPressT += in.dt;

      if (aimed || in.activateRef)
        g_aTapOk = false;
    } else if (g_prevAWasDown) {
      if (g_aTapOk && g_aPressT < 0.35f && !g_exitHoldDone) {
        g_thirdWanted = !g_thirdWanted;
        g_pulse = std::max(g_pulse, 0.3f);

        if (g_logs < 500) {
          g_logs++;
          Logger::info(str::format("VR: PowerArmor: third person ", g_thirdWanted ? "ASKED" : "off", " (A tapped ", g_aPressT, " s wearing it; tap again to switch, hold 1 s to get out)"));
        }
      }

      g_aTapOk = false;
    }

    g_prevAWasDown = in.a;

    if (aNew && aimed && !g_aAsked) {
      g_aAsked = aimed;
      g_aWhy = aimedWhy;
      g_ownA = true;
    } else if (aimed && in.a) {
      g_ownA = g_ownA || in.activateRef != 0;
    }

    // Wearing one: A held with the right hand empty, nothing to activate and no parked armour aimed at gets out (the press goes on to the
    // game, where with nothing to activate it does nothing)
    if (g_aButton && in.a && !g_ownA && in.live && g_wornNow && !aimed) {
      const char* why = in.rightBusy ? "the right hand holds something" : in.activateRef ? "there is something to activate" : nullptr;

      if (why) {
        if (!g_exitHoldWhyLogged && g_logs < 500) {
          g_logs++;
          g_exitHoldWhyLogged = true;
          Logger::info(str::format("VR: PowerArmor: A held while wearing it: not getting out, ", why));
        }

        g_exitHoldT = 0.0f;
      } else if (!g_exitHoldDone) {
        g_exitHoldT += in.dt;

        if (g_exitHoldT >= g_exitHoldSec && !g_exitAsked) {
          g_exitHoldDone = true;
          g_exitAsked = true;
          g_exitFrom = "A held";
          g_exitAt = g_inAt;
          g_pulse = std::max(g_pulse, 0.5f);

          if (g_logs < 500) {
            g_logs++;
            Logger::info(str::format("VR: PowerArmor: A held ", g_exitHoldT, " s wearing it (right hand empty, nothing to activate): getting out"));
          }
        }
      }
    } else if (!in.a) {
      if (g_exitHoldT > 0.3f && !g_exitHoldDone && g_logs < 500) {
        g_logs++;
        Logger::info(str::format("VR: PowerArmor: A let go after ", g_exitHoldT, " s (hold it ", g_exitHoldSec, " s to get out)"));
      }

      g_exitHoldT = 0.0f;
      g_exitHoldDone = false;
      g_exitHoldWhyLogged = false;
    }

    // The old gesture (d3d9.vrPowerArmorTwoHandEnter): the nearest parked armour with both hands at its chest, both grips held
    uint32_t atArmor = 0;

    if (g_twoHand && in.live && in.tracked[0] && in.tracked[1] && !g_busy) {
      float best = g_reach * g_reach * 2.0f;

      for (const Spot& sp : g_spots) {
        float worst = 0.0f;

        for (uint32_t h = 0; h < 2; h++) {
          float dx = in.hand[h].x - sp.chest.x, dy = in.hand[h].y - sp.chest.y, dz = in.hand[h].z - sp.chest.z;
          worst = std::max(worst, dx * dx + dy * dy + dz * dz);
        }

        if (worst <= g_reach * g_reach && worst < best) {
          best = worst;
          atArmor = sp.refId;
        }
      }
    }

    bool both = in.grip[0] && in.grip[1];

    if (atArmor != g_nearId) {
      if (atArmor && g_logs < 500) {
        g_logs++;
        Logger::info(str::format("VR: PowerArmor: both hands at the parked armour ", hex(atArmor), "'s chest: hold both grips ", g_hold,
          " s to get in (grips now L ", in.grip[0] ? 1 : 0, " R ", in.grip[1] ? 1 : 0, ")"));
      } else if (!atArmor && g_nearId && g_holdTime > 0.0f && g_logs < 500) {
        g_logs++;
        Logger::info(str::format("VR: PowerArmor: the hands left the armour ", hex(g_nearId), " after ", g_holdTime, " s of grips (not in)"));
      }

      g_nearId = atArmor;
      g_holdTime = 0.0f;
      g_prompted = false;
      g_gripDiag[0] = in.grip[0];
      g_gripDiag[1] = in.grip[1];
    }

    // 18/11 (log of the first test: hands at the chest four times, never both grips counted): each grip change while there, logged
    if (atArmor && (in.grip[0] != g_gripDiag[0] || in.grip[1] != g_gripDiag[1])) {
      g_gripDiag[0] = in.grip[0];
      g_gripDiag[1] = in.grip[1];

      if (g_gripDiagLogs < 60) {
        g_gripDiagLogs++;
        Logger::info(str::format("VR: PowerArmor: grips at the armour's chest now L ", in.grip[0] ? 1 : 0, " R ", in.grip[1] ? 1 : 0));
      }
    }

    if (atArmor && !g_prompted && !both && !g_openOn) {
      g_prompted = true;
      g_message = english() ? "Hold both grips: get into the power armor" : "Segure os dois grips: entrar na armadura atomica";
      g_pulse = std::max(g_pulse, 0.25f);
    }

    if (atArmor && both && !g_enterAsked) {
      g_holdTime += in.dt;

      if (g_holdTime >= g_hold) {
        g_enterAsked = atArmor;
        g_enterAt = g_inAt;
        g_holdTime = 0.0f;
        g_pulse = std::max(g_pulse, 0.6f);
        if (g_logs < 500) {
          g_logs++;
          Logger::info(str::format("VR: PowerArmor: both grips held ", g_hold, " s at ", hex(atArmor), ": getting in (next main loop)"));
        }
      }
    } else if (!both) {
      g_holdTime = 0.0f;
    }

    // The grips are the armour's while both hands are at it and a grip is down, and until both are let go
    if (atArmor && (in.grip[0] || in.grip[1]))
      g_owning = true;
    else if (!in.grip[0] && !in.grip[1])
      g_owning = false;

    for (uint32_t h = 0; h < 2; h++) {
      out.grip[h]    = g_owning || g_ownGrip[h];
      out.trigger[h] = g_ownTrig[h];
    }

    out.a = g_ownA;
    return out;
  }


  namespace {
    void dashTick();   // 06/12: the dashboard's data (defined with the dashboard, at the end)
  }

  void vrPowerArmorOnMainLoop() {
    if (!g_on || !player())
      return;

    // The parked ones are drawn whatever the menus do; acting only in game
    ULONGLONG now = GetTickCount64();
    bool live, exitAsked;
    uint32_t enterAsked;

    {
      std::lock_guard<std::mutex> lock(g_mutex);
      live = g_in.live && now - g_inAt < 500;
      exitAsked = g_exitAsked;
      enterAsked = g_enterAsked;
    }

    if (!compile()) {
      if (exitAsked || enterAsked) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_exitAsked = false;
        g_enterAsked = 0;
      }
      return;
    }

    // 06/12: the armour's weight (no fall damage, the landing's impact, the steps' rumble), only with one worn
    weightTick(live);
    // 06/12: the dashboard's data (health, action points, the armour's condition), twice a second while worn
    dashTick();
    // 06/12: the power armour helmet's inside (vr_pa_helmet.cpp): the helmet worn and its gauges' data
    vrPaHelmetMainLoop();

    if (exitAsked) {
      if (live && !vrInventoryMenuOpen()) {
        {
          std::lock_guard<std::mutex> lock(g_mutex);
          g_exitAsked = false;
          g_busy = true;
        }
        getOut();
        std::lock_guard<std::mutex> lock(g_mutex);
        g_busy = false;
      } else if (now - g_exitAt > 15000) {
        log(str::format("get out asked (", g_exitFrom, ") but the game was not on foot without a menu for 15 s: dropped"));
        std::lock_guard<std::mutex> lock(g_mutex);
        g_exitAsked = false;
      }
    }

    if (enterAsked) {
      if (live && !vrInventoryMenuOpen()) {
        {
          std::lock_guard<std::mutex> lock(g_mutex);
          g_enterAsked = 0;
          g_busy = true;
        }
        getIn(enterAsked);
        std::lock_guard<std::mutex> lock(g_mutex);
        g_busy = false;
      } else if (now - g_enterAt > 5000) {
        log(str::format("get in at ", hex(enterAsked), " asked but not in game for 5 s: dropped"));
        std::lock_guard<std::mutex> lock(g_mutex);
        g_enterAsked = 0;
      }
    }

    // Found again (after a load, a cell change) every 2 s in game
    if (live && now >= g_scanAt) {
      g_scanAt = now + 2000;
      scan();
    }

    // Worn now (the menu's row)
    g_wornNow = wornByProcess();

    // 18/11 (test of 1b85: lie down in the third person as in the first): the real player lying, the character on the floor (the game's
    // floor-sleep idle through kNVSE, as the parachute's poses); stood up (or the view gone), the pose off
    {
      bool want;

      {
        std::lock_guard<std::mutex> lock(g_mutex);
        want = g_lyingWanted && g_thirdActive && g_thirdLie;
      }

      if (want != g_lyingShown && player()) {
        // 18/11 (test of d20c: "lying it still has the old animations"; user: "crawl and shoot lying on the back"): the pose on the back
        // (meshes\fnvvr\pa\lieback.kf) AND the same pose as the walking groups, plain and in power armour (meshes\fnvvr\pa\lie\*.kf,
        // make_lie_kf.py: Idle, Forward, Backward, Left, Right and their fast ones): kNVSE's ActivateAnim of a group replaces the game's own,
        // so the character stays on its back while the stick crawls it (the first person's crawl speed); each file its own script
        static std::vector<std::string> paths;
        static std::vector<void*> scripts;

        if (!g_lieTried) {
          g_lieTried = true;
          static const char* const Groups[] = { "mtidle", "mtforward", "mtbackward", "mtleft", "mtright", "mtfastforward", "mtfastbackward", "mtfastleft", "mtfastright" };

          if (dataFileExists("Meshes\\fnvvr\\pa\\lieback.kf"))
            paths.push_back("meshes\\fnvvr\\pa\\lieback.kf");

          // 18/11 (test of c818: lying "on its side, crooked, the legs bent aside, the rifle up"; the low diag: the legs uneven, the gun
          // 75 deg aside): with a gun out the game's aim / attack groups (full body) were over the lying pose. Every file in the folder
          // (make_lie_front_kf.py: the walking groups and sneak<type>aim* / attack*, the lying pose under the game's arms) is activated
          {
            char exe[MAX_PATH] = { };
            GetModuleFileNameA(nullptr, exe, MAX_PATH);
            std::string dir = exe;
            size_t slash = dir.find_last_of("\\/");
            dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
            WIN32_FIND_DATAA found = { };
            HANDLE list = FindFirstFileA((dir + "Data\\Meshes\\fnvvr\\pa\\lie\\*.kf").c_str(), &found);

            if (list != INVALID_HANDLE_VALUE) {
              do {
                if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                  paths.push_back(std::string("meshes\\fnvvr\\pa\\lie\\") + found.cFileName);
              } while (FindNextFileA(list, &found));

              FindClose(list);
            }
          }

          if (paths.size() <= 1) {
            for (const char* g : Groups) {
              // 18/11 (test of 3ac6): lying by the stick the game sneaks and plays its sneakmt* groups, not mt*: the same pose in them too
              for (const char* prefix : { "", "pa", "sneak" }) {
                std::string file = std::string("fnvvr\\pa\\lie\\") + prefix + g + ".kf";

                if (dataFileExists("Meshes\\" + file))
                  paths.push_back("meshes\\" + file);
              }
            }
          }

          if (paths.empty())
            paths.push_back("meshes\\characters\\_male\\idleanims\\floorsleepdynamicidle.kf");

          uint32_t made = 0;

          for (const std::string& path : paths) {
            std::string text = "ref fvpaWho\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nint fvpaOk\nbegin function {fvpaWho, fvpaA, fvpaB, fvpaC, fvpaD}\n"
              "if fvpaA == 1\nlet fvpaOk := fvpaWho.ActivateAnim \"" + path + "\" 0 10 1 1 0.3\n"
              "else\nlet fvpaOk := fvpaWho.DeactivateAnim \"" + path + "\" 0.3\nendif\nSetFunctionValue fvpaOk\nend\n";
            void* script = vrNvseCompile(text.c_str());
            scripts.push_back(script);
            made += script ? 1 : 0;
          }

          log(str::format("third person: the lying pose's scripts: ", made, " of ", paths.size(), " compiled (kNVSE ActivateAnim; ",
            paths.size() > 1 ? "lieback.kf, the walking groups and the armed ones (sneak<type>aim/attack) lying facing ahead" : "only one file: the walking groups missing", ")"));
        }

        uint32_t ok = 0;

        for (void* script : scripts) {
          if (script && number(script, reinterpret_cast<void*>(player()), want ? 1.0f : 0.0f) > 0.5)
            ok++;
        }

        g_lyingShown = want;
        log(str::format(want ? "third person: lying on the back: " : "third person: up again: ", ok, " of ", scripts.size(), " animation(s) ",
          want ? "activated (the character lies and crawls on its back)" : "deactivated"));
      }
    }

    // 18/11: third person, a weapon out: the character turned to the right controller's aim point (smoothly, 360 deg/s at most); vr_head_look
    // takes a turn made since its last write into the body's heading
    {
      static ULONGLONG faceAt = 0;
      VrVector3 aimAt;
      bool weaponOut, known;

      {
        std::lock_guard<std::mutex> lock(g_mutex);
        aimAt = g_aimAt;
        weaponOut = g_aimWeapon;
        known = g_aimKnown && now - g_aimAtTick < 200;
      }

      float step = faceAt ? std::clamp(float(now - faceAt) * 0.001f, 0.0f, 0.1f) : 0.0f;
      faceAt = now;
      uintptr_t self = player();

      bool moveOn;
      float moveYaw;

      {
        std::lock_guard<std::mutex> lock(g_mutex);
        moveOn = g_moveYawOn;
        moveYaw = g_moveYaw;
      }

      // 18/11 (ThirdStickMove): no weapon out, the left stick's heading (from the head), turned at 540 deg/s at most
      if (g_thirdActive && moveOn && (g_auto.phase || (g_thirdStickMove && !(g_thirdFaceAim && weaponOut && known))) && self) {
        float heading = read<float>(self, 0x2C);
        float diff = std::remainder(moveYaw - heading, 6.2831853f);
        float turn = std::clamp(diff * std::min(1.0f, step * 10.0f), -9.42f * step, 9.42f * step);

        if (std::abs(turn) > 1e-4f) {
          using SetAngleFn = void (__fastcall*)(uintptr_t object, void* unused, float angle);
          reinterpret_cast<SetAngleFn>(read<uintptr_t>(read<uintptr_t>(self, 0), VrGame::SetHeadingSlot))(self, nullptr, heading + turn);
        }
      }

      // 18/11 (test of 3ac6: "crouched it is still wrong when it shoots: it stays sideways, not facing"; the log: crouched or lying the game's
      // own shot line -78 to -84 deg aside and 27-45 deg up of ours, standing 0-3): the game fires a third person's shot along its gun's
      // ProjectileNode (TESObjectWEAP::Fire 0x00523150), and the crouched / lying poses hold the gun turned off the body's heading. The gun's
      // own line is read each frame (the third-person model, read only) and the heading turned by its offset, so the gun (not the hips) faces
      // the aim point (d3d9.vrPowerArmorThirdGunFace; under 8 deg nothing, full past 15); logged with the angle gun x aim
      static float gunOff = 0.0f, gunAimDeg = -1.0f, gunUpDeg = 0.0f;
      static bool gunHas = false;
      static Vec gunAt = { };
      float gunComp = 0.0f;

      if (g_thirdActive && weaponOut && known && self) {
        Vec dir;

        if (thirdGunBarrel(self, dir, gunAt)) {
          float flat = std::sqrt(dir.x * dir.x + dir.y * dir.y);
          float heading = read<float>(self, 0x2C);

          if (flat > 0.3f) {
            float raw = std::remainder(std::atan2(dir.x, dir.y) - heading, 6.2831853f);
            gunOff = gunHas ? gunOff + std::remainder(raw - gunOff, 6.2831853f) * std::min(1.0f, step / 0.3f) : raw;
            gunHas = true;
          }

          Vec to = { aimAt.x - gunAt.x, aimAt.y - gunAt.y, aimAt.z - gunAt.z };
          float lt = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);

          if (lt > 1.0f) {
            float c = (dir.x * to.x + dir.y * to.y + dir.z * to.z) / lt;
            gunAimDeg = std::acos(std::clamp(c, -1.0f, 1.0f)) * 57.29578f;
            gunUpDeg = (std::asin(std::clamp(dir.z, -1.0f, 1.0f)) - std::asin(std::clamp(to.z / lt, -1.0f, 1.0f))) * 57.29578f;
          }
        } else {
          gunHas = false;
        }
      } else {
        gunHas = false;
      }

      // 18/11 (test of c818: lying, the body turned 75 deg aside for the gun): lying, the pose holds the gun ahead of the body
      // (make_lie_front_kf.py): the whole body faces the aim, never turned aside for the gun
      if (g_thirdGunFace && gunHas && !g_lyingShown) {
        float k = std::clamp((std::abs(gunOff) - 0.14f) / 0.12f, 0.0f, 1.0f);
        gunComp = gunOff * k;
      }

      // Every 2 s in the third person, crouched (the game's sneak) or lying: where the body is against the ground (the drawn bones over the
      // character's feet, cm) and the gun against the aim
      {
        static ULONGLONG lowLog = 0;
        static uint32_t lowLogs = 0;
        bool sneaking = self && (reinterpret_cast<uint32_t (__thiscall*)(uintptr_t)>(VrGame::ActorIsSneaking)(self) & 0xFF) != 0;

        if (g_thirdActive && self && (sneaking || g_lyingShown) && now - lowLog > 2000 && lowLogs < 80) {
          lowLog = now;
          lowLogs++;
          uintptr_t root = thirdRoot(self);
          float feetZ = read<float>(self, RefPosition + 8);
          std::string bones;
          const char* lowName = "-";
          float lowZ = 1e9f;
          static const char* const Names[] = { "Bip01 Head", "Bip01 Pelvis", "Bip01 L Thigh", "Bip01 L Calf", "Bip01 R Calf", "Bip01 L Foot", "Bip01 R Foot", "Bip01 L Toe0", "Bip01 R Toe0" };

          for (const char* n : Names) {
            Vec at;
            uintptr_t node = root ? vrFindGameObject(root, n, 48) : 0;

            if (node && nodeAt(node, at)) {
              float up = (at.z - feetZ) / VrGameUnitsPerMetre * 100.0f;
              bones += str::format(" ", n + 6, " ", int(std::lround(up)));

              if (up < lowZ) {
                lowZ = up;
                lowName = n;
              }
            }
          }

          Vec rootAt;
          float rootUp = root && nodeAt(root, rootAt) ? (rootAt.z - feetZ) / VrGameUnitsPerMetre * 100.0f : 0.0f;
          log(str::format("third person low diag: ", sneaking ? "crouched (the game's sneak)" : "standing", g_lyingShown ? ", the lying pose on" : "",
            "; cm over the character's feet: the drawn root ", int(std::lround(rootUp)), ",", bones, "; the lowest ", lowName, " ", lowZ < 1e8f ? int(std::lround(lowZ)) : 0,
            lowZ < -5.0f ? " (UNDER the ground)" : "", " | the gun: ", weaponOut ? (gunHas ? str::format(gunAimDeg, " deg off the aim, ", gunOff * 57.29578f, " deg aside of the body's heading, ",
              gunUpDeg, " deg up of the aim, the heading turned ", gunComp * 57.29578f, " deg for it") : std::string("its ProjectileNode not found")) : std::string("none out")));
        }
      }

      if (g_thirdActive && g_thirdFaceAim && weaponOut && known && self && !g_auto.phase) {
        float heading = read<float>(self, 0x2C);
        float want = std::atan2(aimAt.x - read<float>(self, RefPosition), aimAt.y - read<float>(self, RefPosition + 4)) - gunComp;
        float diff = std::remainder(want - heading, 6.2831853f);
        float turn = std::clamp(diff * std::min(1.0f, step * 12.0f), -6.2831853f * step, 6.2831853f * step);

        if (std::abs(turn) > 1e-4f) {
          using SetAngleFn = void (__fastcall*)(uintptr_t object, void* unused, float angle);
          reinterpret_cast<SetAngleFn>(read<uintptr_t>(read<uintptr_t>(self, 0), VrGame::SetHeadingSlot))(self, nullptr, heading + turn);
        }

        static ULONGLONG faceLog = 0;

        if (now - faceLog > 5000 && g_aimLogs < 60) {
          faceLog = now;
          g_aimLogs++;
          log(str::format("third person aim: the character turned toward the aim point (", diff * 57.29578f, " deg off before this turn; the gun ",
            gunHas ? str::format(gunOff * 57.29578f, " deg aside of the body, its line ", gunAimDeg, " deg off the aim, the heading turned ", gunComp * 57.29578f, " deg for it")
                   : std::string("not measured"), ")"));
        }
      }
    }

    // 18/11 stage 2b: the backs open and close; walked into, it closes and is worn
    float dt = g_loopAt ? std::clamp(float(now - g_loopAt) * 0.001f, 0.0f, 0.1f) : 0.0f;
    g_loopAt = now;
    uint32_t toggle = 0;
    const char* toggleWhy = "";
    uint32_t aAsked = 0;
    const char* aWhy = "";
    VrPowerArmorInput in;

    {
      std::lock_guard<std::mutex> lock(g_mutex);
      toggle = g_toggleAsked;
      toggleWhy = g_toggleWhy;
      g_toggleAsked = 0;
      aAsked = g_aAsked;
      aWhy = g_aWhy;
      g_aAsked = 0;
      in = g_in;
    }

    uint32_t wear = 0;
    uintptr_t pc = player();
    Vec playerAt = { read<float>(pc, RefPosition), read<float>(pc, RefPosition + 4), read<float>(pc, RefPosition + 8) };

    // Worn after EquipItem: seen, its condition put back; or not after 1.5 s
    for (auto it = g_confirm.begin(); it != g_confirm.end();) {
      double worn = sEquipped ? number(sEquipped, reinterpret_cast<void*>(it->base)) : (it->body && wornByProcess() ? 1.0 : 0.0);

      if (worn > 0.5) {
        if (it->health > 0.0f && sHealthSetEq)
          vrNvseRunRefNumbers(sHealthSetEq, reinterpret_cast<void*>(pc), it->health, it->slot, 0);

        log(str::format("WORN: ", formText(it->base), " (seen ", now - it->at, " ms after EquipItem), condition ",
          it->health > 0.0f ? str::format(it->health, " put back") : std::string("not read")));

        if (it->body) {
          fade(ImodFadeToBlack, false, "in");
          fade(ImodFadeInFromBlack, true, "in");
          g_thirdUnarmored = false;
        }

        if (it->body)
          notice("Dentro da armadura atomica", "In the power armor", 0.3f);

        it = g_confirm.erase(it);
      } else if (now - it->at > 1500) {
        log(str::format("NOT worn 1.5 s after EquipItem: ", formText(it->base), " (it is in the inventory; training? ", training() ? 1 : 0, "; its form's health ",
          VrGameMemory::readable(it->base + 0x6C, 4) ? read<int32_t>(it->base, 0x6C) : -1, ", the item's ", it->health,
          ": the game refuses to wear an armour at condition 0, Actor::EquipObject 0x0088C830)"));

        if (it->body)
          notice("A armadura nao foi vestida (esta no inventario)", "The armor was not worn (it is in the inventory)", 0.3f);

        it = g_confirm.erase(it);
      } else {
        ++it;
      }
    }

    // A at a parked armour: shut, it opens; open (or with no cut model), you are slid into it, it shuts and is worn
    if (aAsked) {
      auto it = std::find_if(g_parked.begin(), g_parked.end(), [aAsked] (const Parked& q) { return q.refId == aAsked && q.kind == 1 && q.ref; });

      if (it == g_parked.end()) {
        log(str::format("A at ", hex(aAsked), " (", aWhy, "): it is no longer there"));
      } else if (it->entering || it->glideIn || g_glide.on) {
        log(str::format("A at ", hex(aAsked), " (", aWhy, "): already moving"));
      } else if (it->split && it->target < 0.5f) {
        it->target = 1.0f;
        it->awayTime = 0.0f;
        playSound(it->ref, SoundOpen, "open");
        log(str::format("the parked armour ", hex(aAsked), " OPENS (A, ", aWhy, ")"));
        notice("", "", 0.35f);
      } else if (!training()) {
        log(str::format("A at ", hex(aAsked), " (", aWhy, "): NOT getting in, no Power Armor Training (PlayerCharacter +0x7C7 is 0)"));
        notice("Voce nao tem treinamento para armadura atomica", "You don't have Power Armor Training", 0.3f);
      } else if (wornByProcess()) {
        log(str::format("A at ", hex(aAsked), " (", aWhy, "): NOT getting in, a power armour is worn already"));
        notice("Saia da armadura atual primeiro (segure A)", "Get out of the armor you wear first (hold A)", 0.3f);
      } else if (!sGlide) {
        it->entering = it->split;
        it->target = 0.0f;
        if (!it->split)
          wear = it->refId;
        log(str::format("A at ", hex(aAsked), " (", aWhy, "): getting in without the glide (its script did not compile)"));
      } else if (g_thirdActive && g_thirdWalk && it->split) {
        // 18/11 stage 2d: the third person: walk to behind it, turn as it faces, step in
        g_auto = { };
        g_auto.phase = 1;
        g_auto.refId = it->refId;
        g_auto.spot = it->spot;
        g_auto.yaw = it->yaw;
        g_auto.approach = { it->spot.x - std::sin(it->yaw) * 0.8f * VrGameUnitsPerMetre, it->spot.y - std::cos(it->yaw) * 0.8f * VrGameUnitsPerMetre, it->spot.z };
        it->glideIn = true;
        log(str::format("A at ", hex(aAsked), " (", aWhy, "): the third person: walking to behind it, then turning and stepping in"));
      } else {
        float dx = it->spot.x - playerAt.x, dy = it->spot.y - playerAt.y;
        fade(ImodFadeToBlack, true, "getting in");
        g_glide = { };
        g_glide.on = true;
        g_glide.from = playerAt;
        g_glide.to = it->spot;
        g_glide.dur = g_glideSec * std::clamp(std::sqrt(dx * dx + dy * dy) / VrGameUnitsPerMetre, 0.5f, 2.0f);
        g_glide.enter = it->refId;
        it->glideIn = true;
        log(str::format("A at ", hex(aAsked), " (", aWhy, "): sliding you in, ", std::sqrt(dx * dx + dy * dy) / VrGameUnitsPerMetre, " m in ", g_glide.dur, " s"));
      }
    }

    // 18/11 stage 2d: the third person's walk in / out
    if (g_auto.phase && live) {
      g_auto.t += dt;
      float u = VrGameUnitsPerMetre;
      auto flat = [&] (const Vec& a) { return std::sqrt((playerAt.x - a.x) * (playerAt.x - a.x) + (playerAt.y - a.y) * (playerAt.y - a.y)); };
      float heading = read<float>(pc, RefRotationZ);

      if (g_auto.phase == 1 && (flat(g_auto.approach) < 0.25f * u || g_auto.t > 6.0f)) {
        log(str::format("third person walk in: behind it (", flat(g_auto.approach) / u, " m off, ", g_auto.t, " s): turning"));
        g_auto.phase = 2;
        g_auto.t = 0.0f;
      } else if (g_auto.phase == 2 && (std::abs(std::remainder(g_auto.yaw - heading, 6.2831853f)) < 0.15f || g_auto.t > 1.5f)) {
        log("third person walk in: turned as it faces: stepping in");
        g_auto.phase = 3;
        g_auto.t = 0.0f;
      } else if (g_auto.phase == 3 && (flat(g_auto.spot) < 0.15f * u || g_auto.t > 2.5f)) {
        if (sGlide)
          vrNvseRunNumbers(sGlide, g_auto.spot.x, g_auto.spot.y, 0.0f);

        for (Parked& q : g_parked) {
          if (q.refId == g_auto.refId && q.kind == 1) {
            q.glideIn = false;
            q.entering = true;
            q.target = 0.0f;
          }
        }

        log(str::format("third person walk in: inside ", hex(g_auto.refId), " (", g_auto.t, " s): its back shuts, then it is worn"));
        g_auto = { };
      } else if (g_auto.phase == 4 && (flat(g_auto.start) >= g_auto.way || g_auto.t > 2.5f)) {
        log(str::format("third person walk out: ", flat(g_auto.start) / u, " m out in ", g_auto.t, " s"));
        g_auto = { };
      }
    }

    // The unarmoured third person ends away from every parked armour (6 m)
    if (g_thirdUnarmored && !g_wornNow && !g_auto.phase) {
      bool nearAny = false;

      for (const Parked& q : g_parked) {
        float dx = q.spot.x - playerAt.x, dy = q.spot.y - playerAt.y;
        nearAny = nearAny || (q.kind == 1 && dx * dx + dy * dy < 36.0f * VrGameUnitsPerMetre * VrGameUnitsPerMetre);
      }

      if (!nearAny) {
        g_thirdUnarmored = false;
        g_thirdWanted = false;
        log("third person off: away from the parked armour (6 m)");
      }
    }

    // The player slid in or out (X and Y; smooth start and stop)
    if (g_glide.on && live) {
      if (g_glide.delay > 0.0f) {
        g_glide.delay -= dt;
      } else {
        g_glide.t += dt;
        float u = std::clamp(g_glide.t / g_glide.dur, 0.0f, 1.0f);
        float k = u * u * (3.0f - 2.0f * u);
        vrNvseRunNumbers(sGlide, g_glide.from.x + (g_glide.to.x - g_glide.from.x) * k, g_glide.from.y + (g_glide.to.y - g_glide.from.y) * k, 0.0f);

        if (u >= 1.0f) {
          g_glide.on = false;

          if (g_glide.enter) {
            for (Parked& q : g_parked) {
              if (q.refId == g_glide.enter && q.kind == 1) {
                q.glideIn = false;

                if (q.split) {
                  q.entering = true;
                  q.target = 0.0f;
                } else {
                  wear = q.refId;
                }
              }
            }

            log(str::format("inside ", hex(g_glide.enter), ": its back shuts, then it is worn"));
          } else {
            log("slid out of it");
          }
        }
      }
    }

    for (Parked& p : g_parked) {
      if (p.kind != 1 || !p.ref)
        continue;

      if (toggle == p.refId) {
        if (!p.split)
          log(str::format("the parked armour ", hex(p.refId), " asked to open (", toggleWhy, ") but it has no cut model: it does not open"));
        else if (!p.entering) {
          p.target = p.target > 0.5f ? 0.0f : 1.0f;
          p.awayTime = 0.0f;
          p.insideTime = 0.0f;

          if (p.target > 0.5f)
            playSound(p.ref, SoundOpen, "open");
          log(str::format("the parked armour ", hex(p.refId), p.target > 0.5f ? " OPENS" : " CLOSES", " (", toggleWhy, ")"));
          notice("", "", 0.35f);
        }
      }

      if (p.split && live && in.headKnown && !p.entering && !p.glideIn && !g_glide.on && p.target > 0.5f) {
        float c = std::cos(p.yaw), sn = std::sin(p.yaw);
        float dx = in.head.x - p.spot.x, dy = in.head.y - p.spot.y;
        float lx = dx * c - dy * sn, ly = dx * sn + dy * c, lz = in.head.z - p.spot.z;
        bool inside = std::abs(lx) < 22.0f && ly > -26.0f && ly < 20.0f && lz > 60.0f && lz < 230.0f;
        float flat = std::sqrt(dx * dx + dy * dy);

        if (g_walkIn && p.open >= 0.95f && inside && now >= p.walkInAfter) {
          p.insideTime += dt;

          if (p.insideTime >= g_walkInSec) {
            p.insideTime = 0.0f;

            if (!training()) {
              p.walkInAfter = now + 4000;
              log(str::format("walked into ", hex(p.refId), ": NOT worn, no Power Armor Training (PlayerCharacter +0x7C7 is 0)"));
              notice("Voce nao tem treinamento para armadura atomica", "You don't have Power Armor Training", 0.3f);
            } else if (wornByProcess()) {
              p.walkInAfter = now + 4000;
              log(str::format("walked into ", hex(p.refId), ": NOT worn, a power armour is worn already"));
              notice("Saia da armadura atual primeiro (menu VR > Corpo)", "Get out of the armor you wear first (VR menu > Body)", 0.3f);
            } else {
              p.entering = true;
              p.target = 0.0f;
              log(str::format("walked into ", hex(p.refId), " (the head ", lx, " ", ly, " ", lz, " in its frame for ", g_walkInSec, " s): its back closes, then it is worn"));
              notice("", "", 0.6f);
            }
          }
        } else if (!inside) {
          p.insideTime = 0.0f;
        }

        if (flat > 1.2f * VrGameUnitsPerMetre && !inside) {
          p.awayTime += dt;

          if (p.awayTime >= g_closeAway) {
            p.target = 0.0f;
            p.awayTime = 0.0f;
            log(str::format("the parked armour ", hex(p.refId), " CLOSES: you were away ", g_closeAway, " s (", flat / VrGameUnitsPerMetre, " m)"));
          }
        } else {
          p.awayTime = 0.0f;
        }
      }

      bool wasOpen = p.open > 0.0f;
      bool opening = p.target > p.open;
      float rate = dt / (opening ? g_openSec : g_closeSec);
      p.open = opening ? std::min(p.target, p.open + rate) : std::max(p.target, p.open - rate);

      // Shown: opening starts slowly and ends past the mark coming back (a light overshoot); shutting speeds up and slams with a little bounce
      float u = p.open;

      if (opening || (p.target > 0.5f && u >= 1.0f)) {
        float x = std::pow(u, 1.5f) - 1.0f;
        p.shown = 1.0f + 2.0f * x * x * x + x * x;
      } else {
        p.shown = 1.0f - (1.0f - u) * (1.0f - u);
      }

      if (wasOpen && p.open <= 0.0f && p.target < 0.5f) {
        p.slamT = 0.0f;
        playSound(p.ref, SoundClose, "close");
        notice("", "", 0.8f);
      }

      if (p.slamT >= 0.0f) {
        p.shown += 0.05f * std::exp(-p.slamT * 10.0f) * std::abs(std::sin(p.slamT * 25.0f));
        p.slamT += dt;

        if (p.slamT > 0.4f)
          p.slamT = -1.0f;
      }

      if (p.entering && p.open <= 0.0f) {
        p.entering = false;
        wear = p.refId;
      }
    }

    refreshSpots();

    // Drawn: a helmet opens with the armour it is parked with; both turn on the helmet's hinge when there is one (the top of the head)
    auto paired = [] (const Parked& p, int kind) -> Parked* {
      for (Parked& q : g_parked) {
        float dx = q.spot.x - p.spot.x, dy = q.spot.y - p.spot.y, dz = q.spot.z - p.spot.z;

        if (q.kind == kind && q.ref && dx * dx + dy * dy + dz * dz < HelmetPairRange * HelmetPairRange)
          return &q;
      }

      return nullptr;
    };

    for (Parked& p : g_parked) {
      if (!p.ref || !alive(p))
        continue;

      Parked* body = p.kind == 1 ? &p : paired(p, 1);
      Parked* helm = p.kind == 2 ? &p : paired(p, 2);
      float shown = std::max(0.0f, body ? body->shown : p.shown);
      float raw = std::clamp(body ? body->open : p.open, 0.0f, 1.0f);
      float limbs = raw * raw * (3.0f - 2.0f * raw);
      Vec hingeAt = helm && helm->split ? helm->hinge : body && body->split ? body->hinge : p.hinge;
      dress(p, shown * g_openDeg * 0.0174533f, hingeAt, limbs, p.kind == 2 ? g_helmetLift * limbs : 0.0f);
    }

    if (wear) {
      {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_busy = true;
      }
      log(str::format("the back of ", hex(wear), " closed: wearing it"));
      getIn(wear);
      std::lock_guard<std::mutex> lock(g_mutex);
      g_busy = false;
    }
  }


  void vrPowerArmorRequestExit(const char* from) {
    if (!g_on) {
      Logger::info("VR: PowerArmor: get out asked but d3d9.vrPowerArmorEnter is False");
      return;
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    g_exitAsked = true;
    g_exitFrom  = from ? from : "";
    g_exitAt    = GetTickCount64();
    Logger::info(str::format("VR: PowerArmor: get out asked from ", g_exitFrom, " (done once in game, no menu)"));
  }


  void vrPowerArmorThirdConfigure(bool on, float backMetres, float upMetres) {
    g_thirdKey  = on;
    g_thirdBack = std::clamp(backMetres, 0.5f, 10.0f);
    g_thirdUp   = std::clamp(upMetres, 0.0f, 6.0f);
    Logger::info(str::format("VR: PowerArmor: third person ", on ? "ON" : "OFF", " (d3d9.vrPowerArmorThirdPerson): wearing it, a short A tap (under 0.35 s, nothing to activate) switches; ",
      "the camera ", g_thirdBack, " m behind and ", g_thirdUp, " m over the feet (d3d9.vrPowerArmorThirdBack / ThirdUp)"));
  }


  void vrPowerArmorThirdTuning(float yawSlackDeg, float yawRateDeg, bool aim, bool reticle, bool faceAim) {
    g_thirdSlack = std::clamp(yawSlackDeg, 0.0f, 180.0f) * 0.0174533f;
    g_thirdRate  = std::clamp(yawRateDeg, 5.0f, 720.0f) * 0.0174533f;
    g_thirdAimKey = aim;
    g_thirdReticleKey = reticle;
    g_thirdFaceAim = faceAim;
    Logger::info(str::format("VR: PowerArmor: third person: the camera turns after the body only past ", yawSlackDeg, " deg, at most ", yawRateDeg,
      " deg/s (d3d9.vrPowerArmorThirdYawSlack / ThirdYawRate), on the character's place this frame, its height eased; aiming by the right controller ",
      aim ? "ON" : "OFF", " (ThirdAim), its dot ", reticle ? "ON" : "OFF", " (ThirdReticle), the character turned to the aim with a weapon out ", faceAim ? "ON" : "OFF", " (ThirdFaceAim)"));
  }


  void vrPowerArmorThirdYaw(float& slackRadians, float& rateRadians) {
    slackRadians = g_thirdSlack;
    rateRadians = g_thirdRate;
  }


  void vrPowerArmorThirdSetAim(bool known, const VrVector3& at, bool weaponOut) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_aimKnown = known;
    g_aimWeapon = weaponOut;

    if (known) {
      g_aimAt = at;
      g_aimAtTick = GetTickCount64();
    }
  }


  bool vrPowerArmorThirdAim(VrVector3& at) {
    std::lock_guard<std::mutex> lock(g_mutex);

    if (!g_thirdActive || !g_thirdAimKey || !g_aimKnown || GetTickCount64() - g_aimAtTick > 200)
      return false;

    at = g_aimAt;
    return true;
  }


  namespace {
    VrVector3 g_aimFrom = { };
    bool g_aimFromKnown = false;
  }


  void vrPowerArmorThirdSetAimFrom(const VrVector3& from) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_aimFrom = from;
    g_aimFromKnown = true;
  }


  bool vrPowerArmorThirdAimFrom(VrVector3& from) {
    std::lock_guard<std::mutex> lock(g_mutex);
    from = g_aimFrom;
    return g_aimFromKnown && g_thirdActive;
  }


  bool vrPowerArmorThirdAimOn() {
    return g_thirdAimKey;
  }


  bool vrPowerArmorThirdReticleOn() {
    return g_thirdReticleKey;
  }


  void vrPowerArmorThirdReticle(bool show, const VrVector3& at, float radius) {
    // The game's primitive sphere (BGSPrimitive: 0x004A5100 makes it, 0x004A72D0 builds it), as vr_weapon_hand's purple balls
    constexpr uintptr_t CreateSphere  = 0x004A5100;
    constexpr uintptr_t BuildSphere   = 0x004A72D0;
    constexpr uintptr_t SphereVtable  = 0x0101EA64;
    constexpr uintptr_t PrimitiveNode = 0x2C;
    constexpr uint32_t  BallFlags     = 0x200001;
    static const uint8_t CreateBytes[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x3B, 0x8C, 0xEF, 0x00 };
    static const uint8_t BuildBytes[]  = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xB3, 0x00, 0xEF, 0x00 };
    alignas(16) static const float Colour[4] = { 1.0f, 0.15f, 0.1f, 0.85f };

    if (!show || g_reticleFailed) {
      if (g_reticle)
        field<uint32_t>(g_reticle, VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;
      return;
    }

    uint8_t* graph = VrGameMemory::readable(VrGame::WorldSceneGraph, sizeof(uintptr_t)) ? *reinterpret_cast<uint8_t* const*>(VrGame::WorldSceneGraph) : nullptr;

    if (!graph)
      return;

    if (!g_reticle) {
      bool ok = VrGameMemory::matches(CreateSphere, CreateBytes, sizeof(CreateBytes)) && VrGameMemory::matches(BuildSphere, BuildBytes, sizeof(BuildBytes))
        && VrGameMemory::readable(SphereVtable + 4, 4) && *reinterpret_cast<const uintptr_t*>(SphereVtable + 4) == BuildSphere;

      if (!ok) {
        g_reticleFailed = true;
        log("third person: the game's primitive sphere does not verify: no aim dot");
        return;
      }

      using CreateFn = void* (__cdecl*)(float radius, const float* colour);
      using BuildFn  = void  (__thiscall*)(void* primitive);
      float made = std::max(radius, 1.0f);
      void* primitive = reinterpret_cast<CreateFn>(CreateSphere)(made, Colour);

      if (!primitive || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(primitive), 0x34) || *reinterpret_cast<const uintptr_t*>(primitive) != SphereVtable) {
        g_reticleFailed = true;
        log("third person: the aim dot could not be made");
        return;
      }

      reinterpret_cast<BuildFn>(BuildSphere)(primitive);
      void* node = field<void*>(primitive, PrimitiveNode);

      if (!node || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(node), 0xAC)) {
        g_reticleFailed = true;
        log("third person: the aim dot has no node");
        return;
      }

      field<uint32_t>(node, VrGame::ObjectFlags) |= BallFlags;
      g_reticlePrim = primitive;
      g_reticle = node;
      g_reticleMade = made;
      log(str::format("third person: the aim dot made (", made / VrGameUnitsPerMetre * 100.0f, " cm round at first)"));
    }

    if (read<uintptr_t>(reinterpret_cast<uintptr_t>(g_reticle), VrGame::ObjectParent) != reinterpret_cast<uintptr_t>(graph))
      reinterpret_cast<AttachFn>(field<void**>(graph, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(graph, g_reticle, 1);

    if (read<uintptr_t>(reinterpret_cast<uintptr_t>(g_reticle), VrGame::ObjectParent) != reinterpret_cast<uintptr_t>(graph))
      return;

    // In the graph's frame: R^T (at - t) / s
    const float* rp = reinterpret_cast<const float*>(graph + VrGame::ObjectWorldRotation);
    const float* tp = reinterpret_cast<const float*>(graph + VrGame::ObjectWorldTranslation);
    float sp = read<float>(reinterpret_cast<uintptr_t>(graph), VrGame::ObjectWorldScale);

    if (!(std::abs(sp) > 1e-4f))
      sp = 1.0f;

    float d[3] = { at.x - tp[0], at.y - tp[1], at.z - tp[2] };
    float t[3], rt[9];

    for (int r = 0; r < 3; r++) {
      t[r] = (rp[0 * 3 + r] * d[0] + rp[1 * 3 + r] * d[1] + rp[2 * 3 + r] * d[2]) / sp;

      for (int k = 0; k < 3; k++)
        rt[r * 3 + k] = rp[k * 3 + r];
    }

    std::memcpy(&field<float>(g_reticle, VrGame::ObjectLocalRotation), rt, sizeof(rt));
    std::memcpy(&field<float>(g_reticle, VrGame::ObjectLocalTranslation), t, sizeof(t));
    field<float>(g_reticle, VrGame::ObjectLocalScale) = radius / g_reticleMade / sp;
    field<uint32_t>(g_reticle, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
    uint8_t update[VrGame::UpdateDataSize + 12] = { };
    reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(g_reticle, nullptr, update);
  }


  void vrPowerArmorThirdControls(bool noSpread, bool holsters, bool gameReload, bool stickMove, float shoulderMetres) {
    g_thirdNoSpread = noSpread;
    g_thirdHolsters = holsters;
    g_thirdGameReload = gameReload;
    g_thirdStickMove = stickMove;
    g_thirdShoulder = std::clamp(shoulderMetres, 0.0f, 1.0f);
    Logger::info(str::format("VR: PowerArmor: third person controls: shots without spread ", noSpread ? "ON" : "OFF", " (d3d9.vrPowerArmorThirdNoSpread), holsters ",
      holsters ? "ON, no spheres" : "OFF", " (ThirdHolsters), the game's reload ", gameReload ? "ON (empty clip / X)" : "OFF", " (ThirdGameReload), the left stick walks and turns ",
      stickMove ? "ON (right stick: camera snap 30 deg)" : "OFF", " (ThirdStickMove), over the shoulder ", g_thirdShoulder, " m with a weapon out (ThirdShoulder)"));
  }


  void vrPowerArmorThirdCameraRules(bool steady, float floorStepMetres, float floorSpeed, bool lie, float lieBelowMetres) {
    g_thirdSteady = steady;
    g_floorStep = std::clamp(floorStepMetres, 0.1f, 5.0f);
    g_floorSpeed = std::clamp(floorSpeed, 0.1f, 10.0f);
    g_thirdLie = lie;
    g_lieBelow = std::clamp(lieBelowMetres, 0.2f, 1.2f);
    Logger::info(str::format("VR: PowerArmor: third person camera ", steady ? "STEADY" : "as before", " (d3d9.vrPowerArmorThirdSteadyCamera): its height on a floor level that moves only after 2 s on another one more than ",
      g_floorStep, " m off (ThirdFloorStep), at ", g_floorSpeed, " m/s (ThirdFloorSpeed); across the character's filtered velocity (no bumps); lying down ", lie ? "ON" : "OFF",
      " (the head under ", g_lieBelow, " m: the floor-sleep pose; ThirdLie / ThirdLieBelow)"));
  }


  bool vrPowerArmorThirdSteady(float& floorStep, float& floorSpeed) {
    floorStep = g_floorStep;
    floorSpeed = g_floorSpeed;
    return g_thirdSteady;
  }


  bool vrPowerArmorThirdLieOn(float& below) {
    below = g_lieBelow;
    return g_thirdActive && g_thirdLie;
  }


  void vrPowerArmorThirdLying(bool lying) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lyingWanted = lying;
  }


  void vrPowerArmorExtraConfigure(float limbOpenDegrees, bool thirdWalk, bool fadeOn, bool scopeHold) {
    g_limbOpenDeg = std::clamp(limbOpenDegrees, 0.0f, 150.0f);
    g_thirdWalk = thirdWalk;
    g_fadeOn = fadeOn;
    g_scopeHold = scopeHold;
    Logger::info(str::format("VR: PowerArmor: the limbs' back halves open ", g_limbOpenDeg, " deg (d3d9.vrPowerArmorLimbOpenDegrees; files _lab _rab _llb _rlb); the third person's walk in / out ",
      thirdWalk ? "ON" : "OFF", " (ThirdWalk); the first person's dark fade ", fadeOn ? "ON" : "OFF", " (Fade); the left trigger's scope view in the third person ",
      scopeHold ? "ON" : "OFF", " (ThirdScopeHold)"));
  }


  int vrPowerArmorThirdAuto(VrVector3& target, float& yaw) {
    if (!g_auto.phase)
      return 0;

    const Vec& t = g_auto.phase == 1 ? g_auto.approach : g_auto.spot;
    target = { t.x, t.y, t.z };
    yaw = g_auto.yaw;
    return g_auto.phase;
  }


  bool vrPowerArmorThirdScopeHoldOn() {
    return g_scopeHold;
  }


  namespace {
    bool  g_scopePanel = true;
    float g_scopeDistance = 1.6f;
    float g_scopeHalf = 24.0f;
  }


  void vrPowerArmorThirdScopeConfigure(bool on, float distanceMetres, float halfDegrees) {
    g_scopePanel = on;
    g_scopeDistance = std::clamp(distanceMetres, 0.3f, 5.0f);
    g_scopeHalf = std::clamp(halfDegrees, 5.0f, 40.0f);
    Logger::info(str::format("VR: PowerArmor: third person scope ", on ? "ON" : "OFF", " (d3d9.vrPowerArmorThirdScope): a scoped gun out, the left trigger held: its glass ",
      g_scopeDistance, " m in front of the eyes, ", g_scopeHalf, " deg each way (ThirdScopeDistance / ThirdScopeDegrees), black around, the view from past the character along the right hand's aim"));
  }


  void vrPowerArmorThirdGunConfigure(bool gunFace) {
    g_thirdGunFace = gunFace;
    Logger::info(str::format("VR: PowerArmor: third person gun facing ", gunFace ? "ON" : "OFF", " (d3d9.vrPowerArmorThirdGunFace): ", gunFace
      ? "a gun out, the heading turned by how far the gun's ProjectileNode axis is off the body's (nothing under 8 deg)"
      : "a gun out, the body's heading is the aim's (the gun's axis only logged); the left stick's forward is the aim's"));
  }


  bool vrPowerArmorThirdScopeOn(float& distanceMetres, float& halfDegrees) {
    distanceMetres = g_scopeDistance;
    halfDegrees = g_scopeHalf;
    return g_thirdActive && g_scopePanel;
  }


  bool vrPowerArmorThirdNoSpread() { return g_thirdActive && g_thirdNoSpread; }
  bool vrPowerArmorThirdHolsters() { return g_thirdActive && g_thirdHolsters; }
  bool vrPowerArmorThirdGameReload() { return g_thirdActive && g_thirdGameReload; }
  bool vrPowerArmorThirdStickMove() { return g_thirdActive && g_thirdStickMove; }
  float vrPowerArmorThirdShoulder() { return g_thirdShoulder; }


  bool vrPowerArmorThirdAimWeapon() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_aimWeapon && g_aimKnown && GetTickCount64() - g_aimAtTick < 200;
  }


  void vrPowerArmorThirdMoveYaw(bool on, float yaw) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_moveYawOn = on;
    g_moveYaw = yaw;
  }


  void vrPowerArmorThirdVehicle(const char* why) {
    if (!g_thirdWanted && !g_thirdUnarmored && !g_auto.phase)
      return;

    g_thirdWanted = false;
    g_thirdUnarmored = false;
    g_auto = { };
    log(str::format("third person dropped: ", why, " (no third person of the power armour in a vehicle; not back on by itself)"));
  }


  bool vrPowerArmorThirdWanted() {
    return g_on && g_thirdKey && g_thirdWanted && (g_wornNow || g_thirdUnarmored || g_auto.phase == 4);
  }


  void vrPowerArmorThirdSetActive(bool on, const char* why) {
    if (on == g_thirdActive)
      return;

    g_thirdActive = on;
    Logger::info(str::format("VR: PowerArmor: third person ", on ? "ON: the game's third-person view, the camera behind and over you (the game draws you walking)"
      : "OFF", why && *why ? str::format(" (", why, ")") : std::string()));
  }


  bool vrPowerArmorThirdActive() {
    return g_thirdActive;
  }


  void vrPowerArmorThirdCamera(float& backMetres, float& upMetres) {
    backMetres = g_thirdBack;
    upMetres = g_thirdUp;
  }


  uint32_t vrPowerArmorMenuState() {
    if (!g_on)
      return 3;

    if (g_exitAsked)
      return 2;

    return g_wornNow ? 0 : 1;
  }


  // 18/11 (the PvP special): see vr_power_armor.h
  namespace {
    bool    g_pvpTrainingSaved = false;
    uint8_t g_pvpTrainingWas   = 0;
  }

  bool vrPowerArmorWornNow() {
    return g_wornNow;
  }

  void vrPowerArmorPvpGrant(uint32_t bodyId, uint32_t helmetId, float metres) {
    vrNvseRunOnMainLoop([bodyId, helmetId, metres] {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      uintptr_t pc = player();
      uintptr_t body = reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(bodyId));
      uintptr_t helmet = helmetId ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(helmetId)) : 0;

      if (!pc || !compile() || !isPowerArmor(body)) {
        log(str::format("PvP special: NOT given (player ", pc ? "ok" : "none", ", scripts ", g_ready ? "ok" : "NO", ", body ", formText(body), ")"));
        return;
      }

      // The training (the game refuses the armour without it): only for the match, the old value kept
      if (VrGameMemory::readable(pc + PlayerPowerArmorTraining, 1)) {
        if (!g_pvpTrainingSaved) {
          g_pvpTrainingSaved = true;
          g_pvpTrainingWas = read<uint8_t>(pc, PlayerPowerArmorTraining);
        }

        *reinterpret_cast<uint8_t*>(pc + PlayerPowerArmorTraining) = 1;
      }

      static void* add = vrNvseCompile("ref fvpaItem\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nbegin function {fvpaItem, fvpaA, fvpaB, fvpaC}\n"
                                       "player.AddItem fvpaItem 1 1\nend\n");

      if (!add) {
        log("PvP special: the AddItem script did not compile: NOT given");
        return;
      }

      vrNvseRunRefNumbers(add, reinterpret_cast<void*>(body), 0, 0, 0);

      if (isPowerArmor(helmet))
        vrNvseRunRefNumbers(add, reinterpret_cast<void*>(helmet), 0, 0, 0);

      // In front of him, facing him (A at it opens it and slides him in, as at one he got out of)
      float yaw = read<float>(pc, RefRotationZ);
      Vec at = { read<float>(pc, RefPosition), read<float>(pc, RefPosition + 4), read<float>(pc, RefPosition + 8) };
      float u = VrGameUnitsPerMetre;
      Vec spot = { at.x + std::sin(yaw) * metres * u, at.y + std::cos(yaw) * metres * u, at.z };
      float facing = yaw + 3.14159265f;
      // the lying item 1 m behind the standing armour (away from him)
      bool okBody = parkOne(body, 1, -1.0f, spot, facing, -1.0f);
      bool okHelmet = isPowerArmor(helmet) && parkOne(helmet, 2, -1.0f, spot, facing, -1.0f);

      for (Parked& p : g_parked) {
        if (p.spot.x == spot.x && p.spot.y == spot.y) {
          p.open = g_openOn ? 1.0f : 0.0f;
          p.target = p.open;
          p.walkInAfter = GetTickCount64();
        }
      }

      refreshSpots();
      g_scanAt = GetTickCount64() + 1500;
      log(str::format("PvP special: the armour ", formText(body), okBody ? " put down" : " NOT put down", ", helmet ", formText(helmet), okHelmet ? " put down" : " NOT put down",
        ", ", metres, " m in front of the player, facing him, ", g_openOn ? "open" : "shut (no cut models)", "; training ",
        g_pvpTrainingWas ? "he had it" : "given for the match"));
      notice("Armadura atomica na sua frente: aperte A nela para entrar", "Power armor in front of you: press A at it to get in", 0.6f);
    }, "PvP: power armour special");
  }

  void vrPowerArmorPvpRemove(uint32_t bodyId, uint32_t helmetId, const char* why) {
    std::string reason = why ? why : "";

    vrNvseRunOnMainLoop([bodyId, helmetId, reason] {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      uintptr_t pc = player();
      uintptr_t body = reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(bodyId));
      uintptr_t helmet = helmetId ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(helmetId)) : 0;
      static void* take = vrNvseCompile("ref fvpaItem\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nbegin function {fvpaItem, fvpaA, fvpaB, fvpaC}\n"
                                        "player.UnequipItem fvpaItem 0 1\nplayer.RemoveItem fvpaItem 99 1\nend\n");
      static void* gone = vrNvseCompile("ref fvpaRef\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nbegin function {fvpaRef, fvpaA, fvpaB, fvpaC}\n"
                                        "fvpaRef.AuxVarErase \"FNVVRPowerArmor\"\nfvpaRef.Disable\nfvpaRef.MarkForDelete\nend\n");
      bool wasWorn = g_wornNow;

      if (g_thirdWanted) {
        g_thirdWanted = false;
        log("third person off: the PvP special is over");
      }

      if (pc && take) {
        if (body)
          vrNvseRunRefNumbers(take, reinterpret_cast<void*>(body), 0, 0, 0);

        if (helmet)
          vrNvseRunRefNumbers(take, reinterpret_cast<void*>(helmet), 0, 0, 0);
      }

      uint32_t removed = 0;

      for (Parked& p : g_parked) {
        if (!p.ref || (p.base != body && p.base != helmet))
          continue;

        release(p, true);

        if (gone && alive(p))
          vrNvseRunRefNumbers(gone, reinterpret_cast<void*>(p.ref), 0, 0, 0);

        vrNvcoopIgnoreRef(p.refId, false, "a parked power armour");
        p.ref = 0;
        removed++;
      }

      g_parked.erase(std::remove_if(g_parked.begin(), g_parked.end(), [] (const Parked& p) { return !p.ref; }), g_parked.end());
      refreshSpots();

      if (g_pvpTrainingSaved && pc && VrGameMemory::readable(pc + PlayerPowerArmorTraining, 1)) {
        *reinterpret_cast<uint8_t*>(pc + PlayerPowerArmorTraining) = g_pvpTrainingWas;
        g_pvpTrainingSaved = false;
      }

      log(str::format("PvP special over (", reason, "): ", wasWorn ? "the worn armour taken off and away" : "none worn", ", ", removed,
        " parked piece(s) taken away, training back to ", uint32_t(g_pvpTrainingWas)));
    }, "PvP: power armour special over");
  }


  bool vrPowerArmorTakeMessage(std::string& text, float& pulse) {
    std::lock_guard<std::mutex> lock(g_mutex);

    if (g_message.empty() && g_pulse <= 0.0f)
      return false;

    text = std::move(g_message);
    pulse = g_pulse;
    g_message.clear();
    g_pulse = 0.0f;
    return true;
  }


  // ---- 06/12 (user: "e o Titans 2.0 e, coloque a roupa tudo certinho para usar no menu Y+A, no menu onde tem os carros, o BT"): the vehicle
  // menu's ARMADURA tab (vr_vehicle_menu.cpp); see vr_power_armor.h. The delivery is the parking we already have (parkOne: the item, its
  // AuxVar mark, the standing copy, open), from a NEW item placed by the player (PlaceAtMe) instead of one taken off: his inventory and what
  // he wears are never touched. The parked ones in the loaded cells go back to the inventory first (the game's own pickup: Activate by the
  // player, their condition kept), so there is never a half state of two parked suits or a lost one
  namespace {

    // TESObjectARMO: TESFullName at +0x30 (after TESBoundObject), its BSString's text at +0x34 (as VrGame::WeaponFullName); BMDT's
    // general flags (+0x78) 0x40 = non-playable (FalloutNV.esm: DamWar*, RavenRockCorpseArmorEnclave, ArmorPowerUnplayable have it)
    constexpr uintptr_t ArmorFullName    = 0x34;
    constexpr uint8_t   BipedNotPlayable = 0x40;
    constexpr float     DeliverAhead     = 1.6f;   // m in front of the player
    // 06/12: TESHealthForm's health (TESObjectARMO: TESHealthForm at +0x68 right before TESBipedModelForm +0x70; its value +0x6C)
    constexpr uintptr_t ArmorBaseHealth  = 0x6C;

    std::mutex                      g_choiceMutex;
    std::vector<VrPowerArmorChoice> g_choices;
    bool                            g_choicesBuilt = false;
    uint32_t                        g_choiceTries  = 0;
    void*                           g_placeScript  = nullptr;
    void*                           g_storeScript  = nullptr;
    bool                            g_menuScriptsTried = false;
    uint32_t                        g_menuLogs     = 0;

    void menuLog(const std::string& text) {
      if (g_menuLogs++ < 300)
        Logger::info(str::format("VR: PowerArmor: menu: ", text));
    }

    std::string lowerText(std::string s) {
      std::transform(s.begin(), s.end(), s.begin(), [] (unsigned char c) { return char(std::tolower(c)); });
      return s;
    }

    std::string formName(uintptr_t form) {
      if (!VrGameMemory::readable(form + ArmorFullName, 4))
        return std::string();

      const char* text = read<const char*>(form, ArmorFullName);

      if (!text || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(text), 1))
        return std::string();

      std::string name;

      for (uint32_t i = 0; i < 96 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(text + i), 1) && text[i]; i++)
        name += text[i];

      return name;
    }

    std::string folderOf(const std::string& model) {
      std::string s = lowerText(model);
      size_t slash = s.find_last_of("\\/");
      return slash == std::string::npos ? std::string() : s.substr(0, slash);
    }

    bool inPvpMatch() {
      VrMatchSnapshot snapshot;
      return vrNetMatchSnapshot(snapshot) && snapshot.phase != VrMatchPhase::None;
    }

    // Read from the game's object list (as vr_developer_mode's): its bound objects, linked at +0x20
    void buildChoices() {
      if (!VrGameMemory::readable(VrGame::DataHandler, 4))
        return;

      uintptr_t data = *reinterpret_cast<const uintptr_t*>(VrGame::DataHandler);
      uintptr_t objects = data && VrGameMemory::readable(data + VrGame::DataHandlerObjectList, 4) ? read<uintptr_t>(data, VrGame::DataHandlerObjectList) : 0;

      if (!objects || !VrGameMemory::readable(objects + VrGame::ObjectListRoot, 4))
        return;

      struct Piece { uintptr_t form; std::string name, low, folder; };
      std::vector<Piece> bodies, helmets;
      uint32_t walked = 0, armours = 0, unplayable = 0, broken = 0;
      std::string brokenNames;

      for (uintptr_t o = read<uintptr_t>(objects, VrGame::ObjectListRoot); o && walked < 400000; walked++) {
        if (!VrGameMemory::readable(o, 0x40) || !VrGameMemory::readable(o + VrGame::ObjectNext, 4))
          break;

        uintptr_t next = read<uintptr_t>(o, VrGame::ObjectNext);

        if (read<uint8_t>(o, VrGame::FormType) == VrGame::FormTypeArmor && !(read<uint32_t>(o, VrGame::FormFlags) & FormDeleted) && isPowerArmor(o)) {
          armours++;

          if (read<uint8_t>(o, ArmorBipedFlags) & BipedNotPlayable) {
            unplayable++;
          } else if (VrGameMemory::readable(o + ArmorBaseHealth, 4) && read<int32_t>(o, ArmorBaseHealth) <= 0) {
            // 06/12 (log 060208: 'Broken Power Armor' d777b "NOT worn 1.5 s after EquipItem"): its health is 0 (FalloutNV.esm DATA), and
            // Actor::EquipObject (@fnv 0x0088C830, the armour case) refuses an item whose health (ExtraHealth, else the form's) is <= 0
            broken++;
            brokenNames += str::format(brokenNames.empty() ? "" : ", ", "'", formName(o), "' ", hex(read<uint32_t>(o, VrGame::FormId)));
          } else {
            std::string name = formName(o);

            if (!name.empty()) {
              Piece piece = { o, name, lowerText(name), folderOf(modelPath(o)) };

              if (isHelmet(o))
                helmets.push_back(piece);
              else if (read<uint32_t>(o, ArmorPartMask) & 0x4)
                bodies.push_back(piece);
            }
          }
        }

        o = next;
      }

      std::vector<VrPowerArmorChoice> made;
      std::string said;

      for (const Piece& b : bodies) {
        const Piece* helmet = nullptr;
        const char* rule = "none";
        size_t at = b.low.rfind("armor");
        size_t length = 5;

        if (at == std::string::npos) {
          at = b.low.rfind("armour");
          length = 6;
        }

        if (at != std::string::npos) {
          std::string want = b.low.substr(0, at) + "helmet" + b.low.substr(at + length);

          for (const Piece& h : helmets) {
            if (h.low == want) {
              helmet = &h;
              rule = "its name";
            }
          }

          // "Brotherhood T-45d Power Armor": no "Brotherhood T-45d Power Helmet", the "T-45d Power Helmet" ends that name
          for (const Piece& h : helmets) {
            if (!helmet && want.size() > h.low.size() && want.compare(want.size() - h.low.size(), std::string::npos, h.low) == 0) {
              helmet = &h;
              rule = "the end of its name";
            }
          }
        }

        // "Prototype Medic Power Armor": a helmet of the same model folder (a broken one only for a broken body)
        if (!helmet) {
          bool broken = b.low.find("broken") != std::string::npos;

          for (const Piece& h : helmets) {
            if (!helmet && !b.folder.empty() && h.folder == b.folder && (h.low.find("broken") != std::string::npos) == broken) {
              helmet = &h;
              rule = "the same model folder";
            }
          }
        }

        VrPowerArmorChoice c;
        c.body = read<uint32_t>(b.form, VrGame::FormId);
        c.helmet = helmet ? read<uint32_t>(helmet->form, VrGame::FormId) : 0;
        c.name = b.name;
        c.helmetName = helmet ? helmet->name : std::string();
        // (asked here on the menu's frame thread: not splitExists' cache, which the main loop uses)
        {
          char exe[MAX_PATH] = { };
          GetModuleFileNameA(nullptr, exe, MAX_PATH);
          std::string dir = exe;
          size_t slash = dir.find_last_of("\\/");
          dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
          std::string base = dir + "Data\\Meshes\\fnvvr\\pa\\" + splitName(modelPath(b.form));
          DWORD f = GetFileAttributesA((base + "_f.nif").c_str()), k = GetFileAttributesA((base + "_b.nif").c_str());
          c.cut = f != INVALID_FILE_ATTRIBUTES && !(f & FILE_ATTRIBUTE_DIRECTORY) && k != INVALID_FILE_ATTRIBUTES && !(k & FILE_ATTRIBUTE_DIRECTORY);
        }
        made.push_back(c);
        said += str::format(said.empty() ? "" : "; ", "'", b.name, "' ", hex(c.body), " (condition ", read<int32_t>(b.form, ArmorBaseHealth), ") + ", helmet ? str::format("'", helmet->name, "' ", hex(c.helmet), " (", rule, ")")
          : std::string("no power helmet"), c.cut ? ", opens (cut models)" : ", drawn whole (no cut models)");
      }

      // The same name twice (two plugins): told apart by the form
      for (VrPowerArmorChoice& c : made) {
        uint32_t same = 0;

        for (const VrPowerArmorChoice& d : made)
          same += lowerText(d.name) == lowerText(c.name) ? 1 : 0;

        if (same > 1)
          c.name += str::format(" (", hex(c.body), ")");
      }

      std::sort(made.begin(), made.end(), [] (const VrPowerArmorChoice& a, const VrPowerArmorChoice& b) { return lowerText(a.name) < lowerText(b.name); });

      if (made.empty()) {
        if (g_choiceTries++ < 3)
          menuLog(str::format("no playable power armour body piece in the game's object list yet (", walked, " objects walked, ", armours, " power armour forms, ",
            unplayable, " non-playable): asked again later"));
        return;
      }

      g_choices = std::move(made);
      g_choicesBuilt = true;
      menuLog(str::format(g_choices.size(), " power armour(s) to choose (", walked, " objects walked, ", armours, " power armour forms, ", unplayable,
        " non-playable left out, ", broken, " with condition 0 left out (the game refuses to wear them", brokenNames.empty() ? std::string() : ": " + brokenNames, "), ",
        helmets.size(), " playable power helmets): ", said));
    }

    bool menuScripts() {
      if (!g_menuScriptsTried && compile()) {
        g_menuScriptsTried = true;
        // A new one put down by the player (sDrop without his inventory: no UnequipItem, no RemoveItem)
        g_placeScript = vrNvseCompile(
          "ref fvpaItem\nfloat fvpaX\nfloat fvpaY\nfloat fvpaZ\nfloat fvpaA\nref fvpaDrop\n"
          "begin function {fvpaItem, fvpaX, fvpaY, fvpaZ, fvpaA}\n"
          "set fvpaDrop to player.PlaceAtMe fvpaItem 1\n"
          "fvpaDrop.SetAngle X 0\nfvpaDrop.SetAngle Y 0\nfvpaDrop.SetAngle Z fvpaA\n"
          "fvpaDrop.SetPos X fvpaX\nfvpaDrop.SetPos Y fvpaY\nfvpaDrop.SetPos Z fvpaZ\n"
          "SetFunctionValue fvpaDrop\nend\n");
        // A parked one back to the inventory: its mark erased, picked up by the player (the game's pickup keeps its condition); how many more
        g_storeScript = vrNvseCompile(
          "ref fvpaRef\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nref fvpaBase\nfloat fvpaN\n"
          "begin function {fvpaRef, fvpaA, fvpaB, fvpaC, fvpaD}\n"
          "set fvpaBase to fvpaRef.GetBaseObject\n"
          "let fvpaN := player.GetItemCount fvpaBase\n"
          "fvpaRef.AuxVarErase \"FNVVRPowerArmor\"\n"
          "fvpaRef.Activate player\n"
          "SetFunctionValue ((player.GetItemCount fvpaBase) - fvpaN)\nend\n");
        menuLog(str::format("scripts: put down a new one ", g_placeScript ? "compiled" : "did NOT compile", ", back to the inventory ",
          g_storeScript ? "compiled" : "did NOT compile"));
      }

      return g_placeScript && g_storeScript;
    }

    // The parked ones in the loaded cells back to the inventory (main loop); how many pieces
    uint32_t storeParked(const std::string& by) {
      uint32_t stored = 0;

      for (Parked& p : g_parked) {
        if (!p.ref || !alive(p))
          continue;

        release(p, true);
        double got = number(g_storeScript, reinterpret_cast<void*>(p.ref));
        vrNvcoopIgnoreRef(p.refId, false, "a parked power armour, back in the inventory");
        menuLog(str::format("the parked ", p.kind == 1 ? "armour" : "helmet", " ", hex(p.refId), " (base ", formText(p.base), ") back to the inventory (", by, "): ",
          got >= 0.5 ? str::format("+", got, " in it (the game's pickup, its condition kept)") : str::format("NOT in the inventory (", got,
          "): it lies there as a plain item, A picks it up")));
        p.ref = 0;
        stored++;
      }

      g_parked.erase(std::remove_if(g_parked.begin(), g_parked.end(), [] (const Parked& p) { return !p.ref; }), g_parked.end());
      refreshSpots();
      return stored;
    }

    void refuse(const std::string& why, const char* pt, const char* en) {
      menuLog(str::format("NOT delivered: ", why));
      notice(pt, en, 0.3f);
    }

    void deliverNow(const VrPowerArmorChoice& c, const std::string& by) {
      uintptr_t pc = player();
      using FormById = void* (__cdecl*)(uint32_t id);
      uintptr_t body = reinterpret_cast<uintptr_t>(reinterpret_cast<FormById>(VrGame::FormById)(c.body));
      uintptr_t helmet = c.helmet ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormById>(VrGame::FormById)(c.helmet)) : 0;

      if (!g_on)
        return refuse("the power armour is off (d3d9.vrPowerArmorEnter False)", "Armadura atomica desligada", "Power armor is off");

      if (!pc || !compile() || !menuScripts())
        return refuse(str::format("no player or the scripts did not compile (", g_ready ? "parking ok" : "parking NO", ")"),
          "Armadura atomica indisponivel (veja o log)", "Power armor unavailable (see the log)");

      if (!isPowerArmor(body))
        return refuse(str::format("'", c.name, "' ", hex(c.body), " is no power armour now (", formText(body), ")"), "Armadura indisponivel", "Armor unavailable");

      if (inPvpMatch())
        return refuse("in a PvP match (the special ARMADURA ATOMICA is bought there)", "Na partida PvP: compre o especial Armadura atomica",
          "In a PvP match: buy the Power armor special");

      if (wornByProcess())
        return refuse("a power armour is worn (get out first: hold A, or the VR menu's Corpo tab)", "Saia da armadura que esta vestindo primeiro",
          "Get out of the armor you wear first");

      // 06/12 (user: "sim pode dar o treinamento automatico"): no training is no refusal outside PvP: it is given below, once the delivery is
      // otherwise accepted (the game's way: AddPerk PowerArmorTraining)
      bool needTraining = !training();

      // Where: 1.6 m in front, its lying item 1 m further (the chest-high ray of the world shortens it; under 0.9 m: no room)
      float yaw = read<float>(pc, RefRotationZ);
      Vec at = { read<float>(pc, RefPosition), read<float>(pc, RefPosition + 4), read<float>(pc, RefPosition + 8) };
      float s = std::sin(yaw), co = std::cos(yaw);
      float want = DeliverAhead * U, reach = (DeliverAhead + 1.1f) * U, ahead = want, fraction = 1.0f;
      VrVector3 a3 = { at.x, at.y, at.z + 100.0f }, b3 = { at.x + s * reach, at.y + co * reach, at.z + 100.0f };
      bool wall = vrClimbWorldBetween(a3, b3, &fraction);

      if (wall)
        ahead = std::min(want, fraction * reach - 1.1f * U);

      if (ahead < 0.9f * U)
        return refuse(str::format("no room in front (the world ", fraction * reach / U, " m ahead at chest height)"),
          "Sem espaco na sua frente: vire para um lugar aberto", "No room in front of you: face an open spot");

      Vec spot = { at.x + s * ahead, at.y + co * ahead, at.z };
      VrVector3 g0 = { spot.x, spot.y, at.z + 120.0f }, g1 = { spot.x, spot.y, at.z - 200.0f };
      float gf = 1.0f;
      bool ground = vrClimbWorldBetween(g0, g1, &gf);
      float groundZ = g0.z + (g1.z - g0.z) * gf;
      bool groundUsed = ground && std::abs(groundZ - at.z) < 100.0f;

      if (groundUsed)
        spot.z = groundZ;

      // A helmet he wears now of that same form stays on his head (the drop of a parked one would take it off)
      void* head = nullptr;
      vrNvseForm(sEqHead, reinterpret_cast<void*>(pc), head);
      bool helmetWorn = helmet && reinterpret_cast<uintptr_t>(head) == helmet;
      bool withHelmet = helmet && isPowerArmor(helmet) && isHelmet(helmet) && !helmetWorn;

      // 06/12: the Power Armor Training, the game's way: FalloutNV.esm's perk PowerArmorTraining (0x00058FDF; the DLC merge's dialogue adds the same one)
      // whose only effect (PRKE type 0) is the quest Generic (0x38B2) stage 80, whose result script is SetPCCanUsePowerArmor 1 = PlayerCharacter
      // +0x7C7, the byte Actor::EquipObject reads (both kept by the save). Had the perk but not the byte: SetPCCanUsePowerArmor 1 alone
      bool trainingGiven = false;

      if (needTraining) {
        static void* teach = vrNvseCompile("ref fvpaPerk\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\n"
          "begin function {fvpaPerk, fvpaA, fvpaB, fvpaC, fvpaD}\n"
          "if player.HasPerk fvpaPerk == 0\nplayer.AddPerk fvpaPerk\nSetFunctionValue 1\n"
          "else\nSetPCCanUsePowerArmor 1\nSetFunctionValue 2\nendif\nend\n");
        void* perk = reinterpret_cast<FormById>(VrGame::FormById)(0x00058FDF);

        if (!teach || !perk)
          return refuse(str::format("no Power Armor Training and it could not be given (", !perk ? "perk 58fdf not in the game" : "its script did not compile", ")"),
            "Voce nao tem treinamento para armadura atomica", "You don't have Power Armor Training");

        double r = number(teach, perk);
        trainingGiven = r > 0.5;
        menuLog(r > 1.5 ? str::format("Power Armor Training: he had the perk 58fdf but not the game's flag: SetPCCanUsePowerArmor 1 (flag now ", training() ? 1 : 0, "; outside PvP)")
          : r > 0.5 ? str::format("Power Armor Training given (perk 58fdf; he did not have it; outside PvP; the game's flag now ", training() ? 1 : 0,
                      ", set by its quest stage if 0 here)")
          : std::string("Power Armor Training: the script did not run"));
      }

      uint32_t stored = storeParked("a new one asked from the vehicle menu");
      float facing = yaw + 3.14159265f;
      bool okBody = parkOne(body, 1, -1.0f, spot, facing, -1.0f, g_placeScript, " NEW from the vehicle menu, put down standing");
      bool okHelmet = okBody && withHelmet && parkOne(helmet, 2, -1.0f, spot, facing, -1.5f, g_placeScript, " NEW from the vehicle menu, put down standing");

      if (!okBody)
        return refuse(str::format("'", c.name, "': the new item was not put down (PlaceAtMe gave nothing)"), "Nao deu para trazer a armadura (veja o log)",
          "Could not bring the armor (see the log)");

      bool opened = false;

      for (Parked& p : g_parked) {
        if (p.spot.x == spot.x && p.spot.y == spot.y && p.spot.z == spot.z) {
          p.open = g_openOn ? 1.0f : 0.0f;
          p.target = p.open;
          p.walkInAfter = GetTickCount64();
          opened = opened || (p.kind == 1 && p.open > 0.5f);
        }
      }

      refreshSpots();
      g_scanAt = GetTickCount64() + 1500;
      menuLog(str::format("DELIVERED (", by, "): '", c.name, "' body ", formText(body), " + ", okHelmet ? str::format("helmet '", c.helmetName, "' ", formText(helmet))
        : helmetWorn ? std::string("no helmet (he wears that helmet: it stays on his head)") : c.helmet ? std::string("its helmet NOT put down")
        : std::string("no helmet (none matches)"), ", standing ", opened ? "OPEN (cut models: A at it slides you in, its back shuts, worn)"
        : g_openOn ? "WHOLE (no cut models: A at it still slides you in)" : "shut (d3d9.vrPowerArmorOpen False: A slides you in)", " at ", spot.x, " ", spot.y, " ", spot.z, ", ",
        ahead / U, " m in front", wall ? " (a wall: shortened)" : "", ", its feet on ", groundUsed ? "the ground's ray" : "the player's height", ", facing him (heading ",
        facing * 57.2958f, " deg); ", stored, " parked piece(s) of the loaded cells back to the inventory first"));
      if (trainingGiven)
        notice("Treinamento de armadura atomica recebido. Ela esta aberta na sua frente: A nela para entrar",
          "Power Armor Training received. It stands open in front of you: A at it to get in", 0.6f);
      else
        notice("Armadura atomica aberta na sua frente: aperte A nela para entrar", "Power armor open in front of you: press A at it to get in", 0.6f);
    }

  }


  const std::vector<VrPowerArmorChoice>& vrPowerArmorChoices() {
    std::lock_guard<std::mutex> lock(g_choiceMutex);

    if (!g_choicesBuilt && player())
      buildChoices();

    return g_choices;
  }


  int vrPowerArmorMenuStatus(uint32_t index, float& metres) {
    metres = -1.0f;

    if (!g_on)
      return -1;

    if (index >= vrPowerArmorChoices().size())
      return -6;

    if (!player() || (g_compiled && !g_ready))
      return -5;

    if (inPvpMatch())
      return -2;

    if (g_wornNow || wornByProcess())
      return -3;

    // 06/12: no training is no refusal any more (given on delivery outside PvP)
    return vrPowerArmorMenuParked(metres) == 1 ? 1 : 0;
  }


  int vrPowerArmorMenuParked(float& metres) {
    metres = -1.0f;

    if (!g_on)
      return -1;

    uintptr_t pc = player();

    if (!pc)
      return 0;

    Vec at = { read<float>(pc, RefPosition), read<float>(pc, RefPosition + 4), read<float>(pc, RefPosition + 8) };
    std::lock_guard<std::mutex> lock(g_mutex);

    for (const Spot& s : g_spots) {
      float dx = s.feet.x - at.x, dy = s.feet.y - at.y, dz = s.feet.z - at.z;
      float d = std::sqrt(dx * dx + dy * dy + dz * dz) / VrGameUnitsPerMetre;

      if (metres < 0.0f || d < metres)
        metres = d;
    }

    return metres >= 0.0f ? 1 : 0;
  }


  void vrPowerArmorMenuDeliver(uint32_t index, const char* from) {
    std::string by = from ? from : "?";
    const std::vector<VrPowerArmorChoice>& list = vrPowerArmorChoices();

    if (index >= list.size()) {
      menuLog(str::format("choice ", index, " asked (", by, ") but there are ", list.size(), ": nothing done"));
      return;
    }

    VrPowerArmorChoice c = list[index];
    menuLog(str::format("'", c.name, "' asked (", by, "): body ", hex(c.body), ", helmet ", c.helmet ? hex(c.helmet) : std::string("none"),
      "; delivered on the game's main loop"));
    vrNvseRunOnMainLoop([c, by] { deliverNow(c, by); }, "the vehicle menu's power armour");
  }


  void vrPowerArmorMenuSendAway(const char* from) {
    std::string by = from ? from : "?";
    vrNvseRunOnMainLoop([by] {
      if (!g_on || !player() || !compile() || !menuScripts()) {
        menuLog(str::format("send away (", by, "): NOT done, the power armour is off or its scripts did not compile"));
        return;
      }

      uint32_t stored = storeParked("sent away from the vehicle menu");

      if (!stored) {
        menuLog(str::format("send away (", by, "): NOT done, no parked one in the loaded cells"));
        notice("Nenhuma armadura atomica parada por perto", "No parked power armor nearby", 0.2f);
        return;
      }

      menuLog(str::format("SENT AWAY (", by, "): ", stored, " parked piece(s) back to the inventory"));
      notice("Armadura atomica guardada no inventario", "Power armor stored in the inventory", 0.4f);
    }, "the vehicle menu's power armour, sent away");
  }


  // ---- 06/12 (user, two frames of a video: "why doesn't this show in the first person, as in the print?"): the power armour's dashboard,
  // see vr_power_armor.h. Ours from scratch (no third-party file): drawn by our painter on a runtime panel (as the aircraft instruments,
  // VrPanelId::PowerArmorDash) with the game's own art only (the Pip-Boy STATS Vault Boy, Fallout - Textures2.bsa interface\stats\*.dds);
  // the data read on the game's main loop twice a second, the picture made again only when what it shows changed.
  // 06/12 round 2 (log of c10e12fbf923: never SHOWN, "hidden: the body not drawn (no shoulders this frame)" each time in the armour): the
  // frame called it right after updateAircraftView, BEFORE m_body.update poses the body (the shoulders are set there) and after the last
  // frame's m_body.restore() had cleared them (VrPlayerBody::restore: g_hasShoulders = false): it could never see them. The renderer now calls
  // it after the body's update; and with no drawn shoulders it is placed from the eyes and the character's heading (never the head's yaw)
  namespace {

    struct DashData {
      bool  known = false;
      float health = 0.0f, healthMax = 0.0f, points = 0.0f, pointsMax = 0.0f;
      float body = -1.0f, bodyMax = 0.0f, helmet = -1.0f, helmetMax = 0.0f;
      // the limbs' condition (0-100: head, torso, left arm, right arm, left leg, right leg), the Pip-Boy's STATS figure
      float limb[6] = { 100.0f, 100.0f, 100.0f, 100.0f, 100.0f, 100.0f };
    };

    bool                 g_dashKey     = true;
    std::atomic<int32_t> g_dashMenu    { -1 };
    std::atomic<uint32_t> g_dashHeight { 2 };
    std::atomic<uint32_t> g_dashSize   { 2 };
    float                g_dashAhead   = 0.50f;
    float                g_dashBelow   = 0.20f;
    float                g_dashWidth   = 0.95f;
    DashData             g_dash;               // under g_mutex
    ULONGLONG            g_dashReadAt  = 0;
    void*                g_dashScript  = nullptr;
    bool                 g_dashTried   = false;
    bool                 g_dashPermanent = false;
    uint32_t             g_dashLogs    = 0;
    // 0.25 m: the shoulders' line under the eyes when there are no drawn shoulders
    constexpr float      DashChestUnderEyes = 0.25f;

    bool dashOn() {
      int32_t m = g_dashMenu.load();
      return m >= 0 ? m != 0 : g_dashKey;
    }

    float dashSizeScale() {
      return 0.8f + 0.1f * float(std::min(g_dashSize.load(), 4u));
    }

    void dashLog(const std::string& text) {
      if (g_dashLogs++ < 300)
        Logger::info(str::format("VR: PowerArmor: dash: ", text));
    }

    // The main loop (after the scripts compiled): the data, while one is worn and the dashboard on
    void dashTick() {
      ULONGLONG now = GetTickCount64();

      if (!dashOn() || !g_wornNow || now < g_dashReadAt)
        return;

      g_dashReadAt = now + 500;
      uintptr_t pc = player();

      if (!pc)
        return;

      if (!g_dashTried) {
        g_dashTried = true;
        // a = 0 health, 1 its most, 2 action points, 3 their most (the permanent value: base and lasting bonuses, as the HUD's bars),
        // 4..9 the limbs' condition (the Pip-Boy's STATS: head, torso, arms, legs)
        const char* const head = "ref fvpaWho\nfloat fvpaA\nfloat fvpaB\nfloat fvpaC\nfloat fvpaD\nbegin function {fvpaWho, fvpaA, fvpaB, fvpaC, fvpaD}\n";
        const char* const limbs =
          "elseif fvpaA == 4\nSetFunctionValue (player.GetAV PerceptionCondition)\nelseif fvpaA == 5\nSetFunctionValue (player.GetAV EnduranceCondition)\n"
          "elseif fvpaA == 6\nSetFunctionValue (player.GetAV LeftAttackCondition)\nelseif fvpaA == 7\nSetFunctionValue (player.GetAV RightAttackCondition)\n"
          "elseif fvpaA == 8\nSetFunctionValue (player.GetAV LeftMobilityCondition)\nelseif fvpaA == 9\nSetFunctionValue (player.GetAV RightMobilityCondition)\n";
        std::string permanent = std::string(head) +
          "if fvpaA == 0\nSetFunctionValue (player.GetAV Health)\nelseif fvpaA == 1\nSetFunctionValue (player.GetPermanentActorValue Health)\n"
          "elseif fvpaA == 2\nSetFunctionValue (player.GetAV ActionPoints)\nelseif fvpaA == 3\nSetFunctionValue (player.GetPermanentActorValue ActionPoints)\n" + limbs +
          "endif\nend\n";
        g_dashScript = vrNvseCompile(permanent.c_str());
        g_dashPermanent = g_dashScript != nullptr;

        if (!g_dashScript) {
          std::string base = std::string(head) +
            "if fvpaA == 0\nSetFunctionValue (player.GetAV Health)\nelseif fvpaA == 1\nSetFunctionValue (player.GetBaseAV Health)\n"
            "elseif fvpaA == 2\nSetFunctionValue (player.GetAV ActionPoints)\nelseif fvpaA == 3\nSetFunctionValue (player.GetBaseAV ActionPoints)\n" + limbs +
            "endif\nend\n";
          g_dashScript = vrNvseCompile(base.c_str());
        }

        dashLog(str::format("its data's script ", g_dashScript ? "compiled" : "did NOT compile (no gauges)", g_dashPermanent ? " (GetPermanentActorValue for the most)"
          : g_dashScript ? " (GetBaseAV for the most)" : ""));
      }

      DashData d;
      d.health    = float(number(g_dashScript, reinterpret_cast<void*>(pc), 0));
      d.healthMax = float(number(g_dashScript, reinterpret_cast<void*>(pc), 1));
      d.points    = float(number(g_dashScript, reinterpret_cast<void*>(pc), 2));
      d.pointsMax = float(number(g_dashScript, reinterpret_cast<void*>(pc), 3));

      for (uint32_t i = 0; i < 6; i++) {
        double v = number(g_dashScript, reinterpret_cast<void*>(pc), float(4 + i));
        d.limb[i] = v > -99990.0 ? float(v) : 100.0f;
      }

      // The armour's condition: the worn items' health over their forms' (TESHealthForm +0x6C)
      void* body = nullptr;
      void* helmet = nullptr;
      vrNvseForm(sEqBody, reinterpret_cast<void*>(pc), body);
      vrNvseForm(sEqHead, reinterpret_cast<void*>(pc), helmet);
      uintptr_t b = reinterpret_cast<uintptr_t>(body), h = reinterpret_cast<uintptr_t>(helmet);

      if (isPowerArmor(b) && VrGameMemory::readable(b + 0x6C, 4) && sHealthEq) {
        d.bodyMax = float(read<int32_t>(b, 0x6C));
        d.body = float(number(sHealthEq, reinterpret_cast<void*>(pc), 2));
      }

      if (isPowerArmor(h) && isHelmet(h) && VrGameMemory::readable(h + 0x6C, 4) && sHealthEq) {
        d.helmetMax = float(read<int32_t>(h, 0x6C));
        d.helmet = float(number(sHealthEq, reinterpret_cast<void*>(pc), 0));
      }

      d.known = d.healthMax > 0.0f || d.bodyMax > 0.0f;
      bool first;

      {
        std::lock_guard<std::mutex> lock(g_mutex);
        first = !g_dash.known && d.known;
        g_dash = d;
      }

      if (first)
        dashLog(str::format("data: health ", d.health, " of ", d.healthMax, ", action points ", d.points, " of ", d.pointsMax, ", the armour ", d.body, " of ", d.bodyMax,
          ", the helmet ", d.helmet >= 0.0f ? str::format(d.helmet, " of ", d.helmetMax) : std::string("none worn"), ", limbs (head torso arms legs) ", d.limb[0], " ",
          d.limb[1], " ", d.limb[2], " ", d.limb[3], " ", d.limb[4], " ", d.limb[5], " (read twice a second while worn)"));
    }

    // ---- the drawing (the game's thread, the renderer's frame, after the body's pose)
    std::unique_ptr<VrPaintPanel> g_dashPanel;
    bool        g_dashFailed  = false;
    bool        g_dashShown   = false;
    std::string g_dashDrawn;
    const char* g_dashWhy     = "";
    const char* g_dashAnchor  = "";
    double      g_dashCpuUs   = 0.0;
    uint32_t    g_dashFrames  = 0, g_dashPaints = 0;
    ULONGLONG   g_dashSumAt   = 0;
    ULONGLONG   g_dashHiddenSince = 0, g_dashHiddenSaidAt = 0;
    bool        g_dashArtSaid = false;

    // The picture: a wide console, 1024 x 400 px (its width d3d9.vrPowerArmorDashWidth m x the size row)
    constexpr float DashW = 1024.0f, DashH = 400.0f;

    const VrColour DashShell  = { 0.075f, 0.085f, 0.095f, 0.97f };
    const VrColour DashShell2 = { 0.115f, 0.13f, 0.145f, 0.98f };
    const VrColour DashEdge   = { 0.22f, 0.25f, 0.28f, 1.0f };
    const VrColour DashScreen = { 0.005f, 0.03f, 0.012f, 0.98f };
    const VrColour DashGreen  = { 0.50f, 0.96f, 0.56f, 1.0f };
    const VrColour DashDim    = { 0.28f, 0.60f, 0.34f, 1.0f };
    const VrColour DashAmber  = { 0.95f, 0.76f, 0.38f, 1.0f };
    const VrColour DashRed    = { 0.95f, 0.36f, 0.30f, 1.0f };
    const VrColour DashWhite  = { 0.90f, 0.93f, 0.90f, 1.0f };
    const VrColour DashDial   = { 0.86f, 0.88f, 0.84f, 1.0f };

    const VrColour& levelColour(float share) {
      return share > 0.5f ? DashGreen : share > 0.25f ? DashAmber : DashRed;
    }

    void centredText(VrPaintList& list, const VrPaintFont& font, const std::string& text, float cx, float baseline, float scale, const VrColour& colour) {
      list.drawText(font, text, cx - 0.5f * VrPaintList::measureText(font, text, scale), baseline, scale, colour);
    }

    // A round instrument (as the picture's): a dark bezel, a lit dial face, ticks over 240 degrees, the needle at the share, its label and value
    void gauge(VrPaintList& list, const VrPaintFont* font, float cx, float cy, float r, float value, float most, const char* label) {
      constexpr float Start = -2.0944f, Span = 4.18879f;   // -120 .. +120 degrees from up
      float share = most > 0.0f ? std::clamp(value / most, 0.0f, 1.0f) : 0.0f;
      list.fillSector(cx, cy, 0.0f, r + 12.0f, 0.0f, 6.2832f, DashEdge);
      list.fillSector(cx, cy, 0.0f, r + 7.0f, 0.0f, 6.2832f, DashShell2);
      list.fillSector(cx, cy, 0.0f, r, 0.0f, 6.2832f, VrColour { 0.03f, 0.035f, 0.03f, 1.0f });
      list.fillGlow(cx, cy, r * 0.55f, r, VrColour { 0.05f, 0.09f, 0.06f, 0.0f }, VrColour { 0.10f, 0.20f, 0.12f, 0.8f });
      // the red band at the low end
      list.fillSector(cx, cy, r - 13.0f, r - 5.0f, Start, Start + Span * 0.2f, VrColour { 0.80f, 0.22f, 0.17f, 0.95f });

      for (uint32_t i = 0; i <= 40; i++) {
        float a = Start + Span * float(i) / 40.0f;
        bool big = i % 5 == 0;
        list.fillSector(cx, cy, r - (big ? 22.0f : 13.0f), r - 4.0f, a - (big ? 0.016f : 0.008f), a + (big ? 0.016f : 0.008f), DashDial);
      }

      float a = Start + Span * share;
      list.fillSector(cx, cy, 0.0f, r - 8.0f, a - 0.028f, a + 0.028f, most > 0.0f ? levelColour(share) : DashDim);
      list.fillSector(cx, cy, 0.0f, 11.0f, 0.0f, 6.2832f, DashEdge);

      if (font) {
        centredText(list, *font, label, cx, cy + r * 0.45f, 1.0f, DashDim);
        centredText(list, *font, most > 0.0f ? str::format(int(value + 0.5f)) : std::string("--"), cx, cy + r * 0.72f, 1.25f, DashWhite);
      }
    }

    // The game's own Pip-Boy STATS figure (its pieces at our layout, 300 x 330 px), each piece tinted by its limb's condition
    // (green, amber under 50, red under 25; the piece's "_broken" art at 0)
    bool vaultBoy(VrPaintList& list, VrGameImages& images, float left, float top, float scale, const DashData& d) {
      struct Piece { const char* name; float x, y; int limb; };
      static const Piece Pieces[] = {
        { "right_leg", 88.0f, 186.0f, 5 }, { "left_leg", 150.0f, 186.0f, 4 }, { "torso", 101.0f, 100.0f, 1 },
        { "right_arm", 8.0f, 104.0f, 3 }, { "left_arm", 196.0f, 104.0f, 2 }, { "head", 108.0f, 14.0f, 0 }, { "face_00", 126.0f, 36.0f, 0 } };
      uint32_t drawn = 0;

      for (const Piece& p : Pieces) {
        float c = d.limb[p.limb];
        bool broken = c <= 0.0f && std::strcmp(p.name, "face_00");
        const VrImage* art = images.picture(str::format("interface\\stats\\", p.name, broken ? "_broken" : "", ".dds"));

        if (!art)
          art = images.picture(str::format("interface\\stats\\", p.name, ".dds"));

        if (!art)
          continue;

        float w = float(art->width) * scale, h = float(art->height) * scale;
        float x = left + p.x * scale, y = top + p.y * scale;
        list.drawImage(*art, VrPaintImageUse::Shape, x, y, x + w, y + h, 0.0f, 0.0f, 1.0f, 1.0f, levelColour(c / 100.0f));
        drawn++;
      }

      return drawn > 0;
    }

    void paintDash(VrPaintList& list, const VrPaintFont* font, VrGameImages& images, float heading, const DashData& d) {
      // ---- the shell: the armour's inside rim across the whole bottom, the two pauldrons in the lower corners, a raised centre console
      list.fillRoundedRect(0.0f, 210.0f, DashW, DashH + 60.0f, 70.0f, DashShell);
      list.fillRoundedRect(-80.0f, 270.0f, 250.0f, DashH + 80.0f, 110.0f, DashShell2);            // left pauldron
      list.fillRoundedRect(DashW - 250.0f, 270.0f, DashW + 80.0f, DashH + 80.0f, 110.0f, DashShell2);
      list.fillRoundedRect(262.0f, 0.0f, DashW - 262.0f, DashH + 40.0f, 60.0f, DashEdge);         // the console
      list.fillRoundedRect(268.0f, 6.0f, DashW - 268.0f, DashH + 40.0f, 56.0f, DashShell);
      // the console's shoulders sloping into the rim
      list.fillTriangle(150.0f, 210.0f, 268.0f, 60.0f, 268.0f, 210.0f, DashShell);
      list.fillTriangle(DashW - 150.0f, 210.0f, DashW - 268.0f, 60.0f, DashW - 268.0f, 210.0f, DashShell);

      // ---- the compass: a strip on an arc (its middle highest), N NE E SE S SW W NW and ticks every 5 degrees, the chest's heading in the middle
      float l = 300.0f, r = DashW - 300.0f, mid = 0.5f * (l + r), half = 0.5f * (r - l);
      float top = 22.0f, bottom = 118.0f, bow = 22.0f;   // the strip's edges drop bow px at its ends
      auto arcY = [&] (float x, float y) { float t = (x - mid) / half; return y + bow * t * t; };

      for (float x = l; x < r; x += 8.0f) {
        float x2 = std::min(x + 8.0f, r);
        float y0 = arcY(x, top), y1 = arcY(x2, top), b0 = arcY(x, bottom), b1 = arcY(x2, bottom);
        list.fillTriangle(x, y0, x2, y1, x2, b1, DashScreen);
        list.fillTriangle(x, y0, x2, b1, x, b0, DashScreen);
      }

      float perDegree = (r - l - 40.0f) / 100.0f;   // 100 degrees across
      static const char* const Points[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };

      for (int deg = int(std::floor((heading - 50.0f) / 5.0f)) * 5; deg <= int(heading + 50.0f); deg += 5) {
        float x = mid + (float(deg) - heading) * perDegree;

        if (x < l + 10.0f || x > r - 10.0f)
          continue;

        int at = ((deg % 360) + 360) % 360;
        float y = arcY(x, top);

        if (at % 45 == 0) {
          list.fillRect(x - 2.0f, y + 6.0f, x + 2.0f, y + 26.0f, DashGreen);

          if (font)
            centredText(list, *font, Points[at / 45], x, arcY(x, top) + 64.0f, at % 90 == 0 ? 1.7f : 1.25f, at == 0 ? DashAmber : DashGreen);
        } else if (at % 15 == 0) {
          list.fillRect(x - 1.5f, y + 6.0f, x + 1.5f, y + 20.0f, DashGreen);
        } else {
          list.fillRect(x - 1.0f, y + 8.0f, x + 1.0f, y + 16.0f, DashDim);
        }
      }

      // the middle mark and the heading in degrees under the strip
      list.fillTriangle(mid - 9.0f, top - 4.0f, mid + 9.0f, top - 4.0f, mid, top + 12.0f, DashAmber);

      if (font)
        centredText(list, *font, str::format(int(std::fmod(heading + 360.0f, 360.0f) + 0.5f) % 360, "\xB0"), mid, bottom + 34.0f, 1.1f, DashGreen);

      // ---- the centre screen under it: the Vault Boy of the Pip-Boy (the game's art, tinted by the limbs), the armour's and helmet's bars beside
      float sl = 392.0f, sr = DashW - 392.0f, st = 162.0f, sb = DashH - 8.0f;
      list.fillRoundedRect(sl - 6.0f, st - 6.0f, sr + 6.0f, sb + 6.0f, 14.0f, DashEdge);
      list.fillRoundedRect(sl, st, sr, sb, 10.0f, DashScreen);
      float figure = (sb - st - 16.0f) / 330.0f;
      bool art = vaultBoy(list, images, 0.5f * (sl + sr) - 150.0f * figure, st + 8.0f, figure, d);

      if (!art && !g_dashArtSaid) {
        g_dashArtSaid = true;
        dashLog("the Vault Boy art (Textures2.bsa interface\\stats\\*.dds) was not read: the screen shows the bars only");
      }

      auto bar = [&] (float x, const char* label, float value, float most) {
        bool known = value >= 0.0f && most > 0.0f;
        float share = known ? std::clamp(value / most, 0.0f, 1.0f) : 0.0f;
        float y0 = st + 30.0f, y1 = sb - 34.0f;
        list.fillRect(x - 7.0f, y0, x + 7.0f, y1, VrColour { 0.08f, 0.15f, 0.10f, 1.0f });

        if (known)
          list.fillRect(x - 7.0f, y1 - (y1 - y0) * share, x + 7.0f, y1, levelColour(share));

        if (font) {
          centredText(list, *font, label, x, st + 22.0f, 0.7f, DashDim);
          centredText(list, *font, known ? str::format(int(share * 100.0f + 0.5f), "%") : std::string("--"), x, sb - 10.0f, 0.75f, known ? levelColour(share) : DashDim);
        }
      };

      bar(sl + 24.0f, "ARM", d.body, d.bodyMax);
      bar(sr - 24.0f, "CAP", d.helmet, d.helmetMax);

      // ---- the instruments either side of the console, cut by the bottom edge as in the picture
      gauge(list, font, 160.0f, 318.0f, 104.0f, d.health, d.healthMax, "VIDA");
      gauge(list, font, DashW - 160.0f, 318.0f, 104.0f, d.points, d.pointsMax, "PA");
    }

  }


  void vrPowerArmorDashConfigure(bool on, float aheadMetres, float belowMetres, float widthMetres) {
    g_dashKey   = on;
    g_dashAhead = std::clamp(aheadMetres, 0.15f, 1.2f);
    g_dashBelow = std::clamp(belowMetres, -0.3f, 0.8f);
    g_dashWidth = std::clamp(widthMetres, 0.2f, 2.0f);
    Logger::info(str::format("VR: PowerArmor: dash ", on ? "ON" : "OFF", " (d3d9.vrPowerArmorDash): our dashboard (the armour's inside rim with a centre console: ",
      "compass of the chest's heading, the Pip-Boy's Vault Boy by the limbs' condition with the armour's and helmet's bars, round gauges of health and ",
      "action points), ", g_dashAhead, " m ahead of the drawn shoulders and ", g_dashBelow, " m under them (DashAhead / DashBelow; with no drawn shoulders: ",
      DashChestUnderEyes, " m under the eyes on the character's heading), ", g_dashWidth, " m wide (DashWidth), facing the eyes; only in the first person with a ",
      "power armour worn; the VR menu's rows win once chosen"));
  }


  void vrPowerArmorDashMenu(int32_t on, uint32_t heightStep) {
    int32_t was = g_dashMenu.exchange(on < 0 ? -1 : int32_t(on != 0));
    uint32_t wasHeight = g_dashHeight.exchange(std::min(heightStep, 4u));

    if (was != g_dashMenu.load() || wasHeight != g_dashHeight.load())
      Logger::info(str::format("VR: PowerArmor: dash from vr_options.ini / the VR menu: ", dashOn() ? "ON" : "off", g_dashMenu.load() < 0 ? " (the key)" : "",
        ", height ", int(g_dashHeight.load()) * 5 - 10, " cm"));
  }


  void vrPowerArmorDashSize(uint32_t sizeStep) {
    uint32_t was = g_dashSize.exchange(std::min(sizeStep, 4u));

    if (was != g_dashSize.load())
      Logger::info(str::format("VR: PowerArmor: dash size ", int(dashSizeScale() * 100.0f + 0.5f), " % (vr_options.ini / the VR menu)"));
  }


  bool vrPowerArmorDashOn() {
    return dashOn();
  }


  void vrPowerArmorDashFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, bool allowed, const VrPose& head, bool headKnown,
      const VrPose& reference, bool referenceKnown, const VrGameCameraPose& gameCamera) {
    auto started = std::chrono::steady_clock::now();
    DashData d;
    bool live;

    {
      std::lock_guard<std::mutex> lock(g_mutex);
      d = g_dash;
      live = g_in.live && GetTickCount64() - g_inAt < 500;
    }

    VrVector3 shoulder[2];
    bool shoulders = vrBodyShoulder(0, shoulder[0]) && vrBodyShoulder(1, shoulder[1]);
    bool riding = vrOwnCarSeated() || vrDrivablesBlocksArmorTap() || vrWarthogSeatActive();
    uintptr_t pc = player();
    const char* why = !g_on ? "the power armour off" : !dashOn() ? "the dashboard off" : !g_wornNow ? "no power armour worn" : g_thirdActive ? "the third person"
      : !allowed ? "a menu or the Pip-Boy" : !live ? "not in the game on foot" : riding ? "in a vehicle" : !headKnown || !referenceKnown ? "no head pose"
      : !pc ? "no player" : !d.known ? "its data not read yet" : "";
    bool show = !*why && !g_dashFailed;
    ULONGLONG now = GetTickCount64();

    if (!show) {
      if (g_dashShown && g_dashPanel)
        g_dashPanel->hide();

      if (g_dashShown || std::strcmp(why, g_dashWhy)) {
        if (g_dashShown || (g_wornNow && dashOn()))
          dashLog(str::format("hidden: ", g_dashFailed ? "it could not be drawn" : why));
      }

      // 06/12 round 2: in the first person with one worn, still hidden after 2 s: why, every 10 s
      if (g_wornNow && dashOn() && !g_thirdActive) {
        if (!g_dashHiddenSince)
          g_dashHiddenSince = now;
        else if (now - g_dashHiddenSince > 2000 && now - g_dashHiddenSaidAt > 10000) {
          g_dashHiddenSaidAt = now;
          dashLog(str::format("still hidden after ", (now - g_dashHiddenSince) / 1000.0, " s in the first person with a power armour worn: ",
            g_dashFailed ? "it could not be drawn" : why));
        }
      } else {
        g_dashHiddenSince = 0;
      }

      g_dashShown = false;
      g_dashWhy = why;
      return;
    }

    g_dashHiddenSince = 0;

    // Its place: the drawn chest's frame (the shoulders' middle, their line across, forward level), low in front of it; with no drawn shoulders
    // the eyes (the head in the room) and the character's heading (the game's, which the body follows: never the head's yaw)
    const float u = VrGameUnitsPerMetre;
    float below = g_dashBelow - (float(g_dashHeight.load()) * 5.0f - 10.0f) / 100.0f;
    float heading = 0.0f;
    VrVector3 at;
    const char* anchor;
    VrVector3 across = shoulders ? VrVector3 { shoulder[1].x - shoulder[0].x, shoulder[1].y - shoulder[0].y, 0.0f } : VrVector3 { };
    float al = vrLength(across);

    if (shoulders && al > 1e-3f) {
      across = across * (1.0f / al);
      VrVector3 forward = { -across.y, across.x, 0.0f };
      VrVector3 mid = (shoulder[0] + shoulder[1]) * 0.5f;
      VrVector3 point = mid + forward * (g_dashAhead * u) - VrVector3 { 0.0f, 0.0f, below * u };
      heading = std::atan2(forward.x, forward.y) * 57.29578f;
      at = vrTransformPoint(reference, vrComputeGamePointInReference(gameCamera, point, u));
      anchor = "the drawn shoulders";
    } else {
      float yaw = read<float>(pc, RefRotationZ);
      VrVector3 forward = { std::sin(yaw), std::cos(yaw), 0.0f };
      // the game's heading as a direction in the room: two points of the game through the reference
      VrVector3 a0 = vrTransformPoint(reference, vrComputeGamePointInReference(gameCamera, gameCamera.position, u));
      VrVector3 a1 = vrTransformPoint(reference, vrComputeGamePointInReference(gameCamera, gameCamera.position + forward * u, u));
      VrVector3 way = { a1.x - a0.x, 0.0f, a1.z - a0.z };
      float wl = vrLength(way);
      way = wl > 1e-4f ? way * (1.0f / wl) : VrVector3 { 0.0f, 0.0f, -1.0f };
      at = head.position + way * g_dashAhead - VrVector3 { 0.0f, DashChestUnderEyes + below, 0.0f };
      heading = yaw * 57.29578f;
      anchor = "the eyes and the character's heading (no drawn shoulders)";
    }

    heading = std::fmod(heading + 720.0f, 360.0f);
    float distance = vrLength(at - head.position);
    VrPose pose = vrComputePanelPoseTowards(head, at, std::max(distance, 0.05f), 1.55f);

    if (!g_dashPanel)
      g_dashPanel = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::PowerArmorDash);

    // The picture again when what it shows changed (the heading by the degree)
    std::string key = str::format(int(heading + 0.5f), "|", int(d.health), "|", int(d.healthMax), "|", int(d.points), "|", int(d.pointsMax), "|", int(d.body), "|",
      int(d.bodyMax), "|", int(d.helmet), "|", int(d.helmetMax), "|", images.font() ? 1 : 0);

    for (float limb : d.limb)
      key += str::format("|", int(limb / 5.0f));

    if (key != g_dashDrawn) {
      g_dashDrawn = key;
      VrPaintList list { uint32_t(DashW), uint32_t(DashH) };
      paintDash(list, images.font(), images, heading, d);
      g_dashPaints++;

      if (!g_dashPanel->paint(list)) {
        g_dashFailed = true;
        g_dashPanel->hide();
        g_dashShown = false;
        dashLog("its picture could not be drawn: off for this session");
        return;
      }
    }

    float width = g_dashWidth * dashSizeScale();
    g_dashPanel->show(pose, width);

    if (!g_dashShown || anchor != g_dashAnchor)
      dashLog(str::format("SHOWN, anchor: ", anchor, "; ", g_dashAhead, " m ahead, ", below, " m under (height step ", int(g_dashHeight.load()) * 5 - 10,
        " cm), ", width, " m wide (size ", int(dashSizeScale() * 100.0f + 0.5f), " %), ", distance, " m from the eyes; heading ", heading, " deg; health ", d.health, "/",
        d.healthMax, ", action points ", d.points, "/", d.pointsMax, ", armour ", d.body, "/", d.bodyMax, ", helmet ", d.helmet, "/", d.helmetMax));

    g_dashShown = true;
    g_dashWhy = "";
    g_dashAnchor = anchor;

    // Its cost: the 5 s Stats key pa_dash_us, and a line every 30 s while shown
    double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
    vrStatsAdd(VrStatK::PaDashUs, us);
    g_dashCpuUs += us;
    g_dashFrames++;

    if (!g_dashSumAt)
      g_dashSumAt = now;
    else if (now - g_dashSumAt >= 30000) {
      dashLog(str::format("shown ", g_dashFrames, " frames in ", (now - g_dashSumAt) / 1000.0, " s, ", g_dashPaints, " picture(s) made, CPU ", g_dashCpuUs / std::max(1u, g_dashFrames),
        " us a frame on average (anchor: ", anchor, ")"));
      g_dashSumAt = now;
      g_dashCpuUs = 0.0;
      g_dashFrames = 0;
      g_dashPaints = 0;
    }
  }

}
