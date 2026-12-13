#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_door_gun.h"
#include "vr_crash_log.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_game_sound.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  // 04/12 (user: "the door minigun of New Vegas Drivables' Vertibird, on ours, usable in VR"). What it is made of (fnv-re\tmp-drivables\minigun-termica:
  // esm_weap_dump.py, esm_lookup.py over FalloutNV.esm, bsa.py, nif_nodes): the mod's WEAP DrvVertibirdDoorGun is the vanilla
  // WeapMinigun's model (Weapons\2HandHandle\Minigun.NIF), 1st-person model (1stPersonMinigun), sounds (WPNMinigunSpinLPM the firing loop,
  // WPNMinigunEquip / Unequip, WPNPistol10mmFireDry) and impact set (BallisticImpactDataSet); its projectile DrvVertibirdDoorTracer copies
  // MinigunTracerProjectile (762mmProjectile.NIF, MinigunMuzzleFlash01.NIF, FXBulletWhiz, MuzzleFlashOrange352). All vanilla: this uses the
  // vanilla forms and files themselves, nothing of the mod. Its door seat hands the gun to the seated player and the game fires it (its DLL's
  // PlayerSeat::HandGun / FireHook); here a gun of ours on a pivot, fired by FireWeapon, its shots moved to its muzzle
  namespace {

    using ObjectUpdateFn = void  (__fastcall*)(uintptr_t object, void* unused, void* updateData);
    using LoadFn   = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn  = void* (__thiscall*)(void* object, void* process);
    using InitFn   = void  (__thiscall*)(void* process, float scale);
    using FreeFn   = void  (__thiscall*)(void* process);
    using AttachFn = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn = void  (__thiscall*)(void* node, void* child);

    constexpr uint32_t Depth = 8;
    constexpr const char* ModelPath = "Meshes\\Weapons\\2HandHandle\\Minigun.NIF";   // vanilla (Fallout - Meshes.bsa); the mod's door gun's MODL
    constexpr uint32_t WeapMinigunId = 0x0000433F;   // FalloutNV.esm WeapMinigun: fire rate 20, projectile MinigunTracerProjectile 0x00031DE8
    constexpr float    FireRate = 20.0f;             // its DNAM fire rate (the mod's door gun: 20 shots a second too)
    constexpr const char* FireSound = "WPNMinigunSpinLPM";   // WeapMinigun's NAM7 (its loop while firing; the .wav has a 'smpl' loop)

    // Our cabin's frame (the right seat's eyes; X right, Y forward, Z up; units). The jump door ('Porta de salto', vr_aircraft.cpp XreItems:
    // -169 -58 -12; build_cabin.py's plate J_Y -69.5..-47.5, J_Z -60..34) on the back's left wall; the walkable back from X -151 (the walls,
    // vrVertibirdCabinWalls); the floor at -86. The pivot just inside the door, 64 units (91 cm) over the floor
    const VrVector3 Pivot = { -152.0f, -58.0f, -22.0f };

    // The model's frame (Minigun.NIF, nif_nodes / nif_bounds: +X the barrel, ProjectileNode 79.7 -11.8 0, the barrel's line at Y -14.6, the
    // ammo box under it at Y -31, the body X -18.9..33.2, Z -20.1..12.0; its origin the top handle, where the game puts the right hand)
    const VrVector3 ModelPivot  = { 12.0f, -14.6f, 0.0f };
    const VrVector3 ModelMuzzle = { 79.7f, -11.8f, 0.0f };
    // The hands at the body's rear corners on the barrel's line (spade grips; +Z the gunner's right, see aimRotation)
    const VrVector3 ModelHandle[2] = { { -14.0f, -14.6f, -10.0f }, { -14.0f, -14.6f, 10.0f } };

    // The arc (the mod's door seat: 'fPassenger2LookArc=75' each side of straight out of the door)
    constexpr float YawMost = 75.0f, PitchDown = 60.0f, PitchUp = 30.0f;
    constexpr float ReachCm = 35.0f, LetGoCm = 45.0f;
    constexpr float ToDeg = 57.2957795f, ToRad = 1.0f / 57.2957795f;

    bool      g_enabled = true;          // d3d9.vrVertibirdDoorGun
    bool      g_near = false;            // last frame: a free hand within reach of the handles
    bool      g_pivotKnown = false;      // this frame's pivot in the world (the frame check's log)
    VrVector3 g_pivotWorld = { };
    void*     g_node = nullptr;           // our copy of Minigun.NIF (held)
    void*     g_parentHeld = nullptr;     // the cabin it hangs on (held until ours is off it)
    bool      g_failed = false;
    uintptr_t g_muzzleNode = 0;
    bool      g_sawCabin = false;

    // the gun's aim in the cabin's frame (degrees): yaw 0 straight out of the door (-X), + towards the nose; pitch + up
    float g_yaw = 0.0f, g_pitch = -10.0f;          // drawn (eased)
    float g_wantYaw = 0.0f, g_wantPitch = -10.0f;  // asked by the hands
    float g_kick = 0.0f;                           // degrees, the drawn barrel's recoil (up), back down by itself
    // taken: the aim then and the hands' line then
    float g_takeYaw = 0.0f, g_takePitch = 0.0f, g_takeHandsYaw = 0.0f, g_takeHandsPitch = 0.0f;
    int   g_takeHands = 0;

    bool      g_held[2] = { false, false };
    bool      g_gripWas[2] = { false, false };
    VrVector3 g_takeFrom[2];                      // the hand from its handle when taken (world)
    float     g_takeT[2] = { 1.0f, 1.0f };
    VrVector3 g_pinAt[2];
    bool      g_pinOn[2] = { false, false };

    // firing
    void*   g_fireScript = nullptr;
    bool    g_fireTried = false;
    float   g_fireWait = 0.0f;
    bool    g_firing = false;
    int32_t g_soundId = -1;
    uint32_t g_askedSecond = 0;
    float   g_saidIn = 0.0f;

    // the shot's start and way, read by the projectile hook (maybe on another thread)
    std::mutex g_shotLock;
    VrVector3  g_shotFrom = { };
    VrVector3  g_shotWay = { 0.0f, 1.0f, 0.0f };
    uint32_t   g_pending = 0;
    std::chrono::steady_clock::time_point g_askedAt = std::chrono::steady_clock::now();
    uint32_t   g_madeSecond = 0, g_madeLogs = 0, g_askedTotal = 0, g_madeTotal = 0;

    template<typename T>
    T readField(uintptr_t base, uintptr_t offset) {
      T value = { };
      if (base && VrGameMemory::readable(base + offset, sizeof(T)))
        std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    template<typename Fn>
    Fn method(void* object, uintptr_t slot) {
      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(vtable + slot));
    }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? readField<uintptr_t>(VrGame::Player, 0) : 0;
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-5f ? v * (1.0f / l) : fallback;
    }

    // 3 x 3, row-major as the game's NiMatrix33 (its columns the child's axes in the parent: v_parent = R v_child)
    VrVector3 mul(const float* r, const VrVector3& v) {
      return { r[0] * v.x + r[1] * v.y + r[2] * v.z, r[3] * v.x + r[4] * v.y + r[5] * v.z, r[6] * v.x + r[7] * v.y + r[8] * v.z };
    }

    VrVector3 mulT(const float* r, const VrVector3& v) {
      return { r[0] * v.x + r[3] * v.y + r[6] * v.z, r[1] * v.x + r[4] * v.y + r[7] * v.z, r[2] * v.x + r[5] * v.y + r[8] * v.z };
    }

    // the gun's way in the cabin's frame from its yaw / pitch (degrees)
    VrVector3 aimWay(float yaw, float pitch) {
      float y = yaw * ToRad, p = pitch * ToRad;
      return { -std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), std::sin(p) };
    }

    void wayAngles(const VrVector3& d, float& yaw, float& pitch) {
      yaw   = std::atan2(d.y, -d.x) * ToDeg;
      pitch = std::atan2(d.z, std::hypot(d.x, d.y)) * ToDeg;
    }

    // The model's +X along the way, +Y up (square to it), +Z = X x Y: out of the left door (-X) that is +Y, the nose's side, the gunner's right
    void aimRotation(const VrVector3& way, float* r) {
      VrVector3 up = unit(VrVector3 { 0.0f, 0.0f, 1.0f } - way * way.z, VrVector3 { 0.0f, 0.0f, 1.0f });
      VrVector3 side = cross(way, up);
      const float m[9] = { way.x, up.x, side.x, way.y, up.y, side.y, way.z, up.z, side.z };
      std::memcpy(r, m, sizeof(m));
    }

    struct CabinFrame {
      VrVector3 at;
      float     rot[9];
      float     scale;

      VrVector3 toWorld(const VrVector3& local) const { return at + mul(rot, local * scale); }
      VrVector3 toLocal(const VrVector3& world) const { return mulT(rot, world - at) * (1.0f / scale); }
      VrVector3 wayToWorld(const VrVector3& way) const { return mul(rot, way); }
    };

    bool cabinFrame(uintptr_t cabin, CabinFrame& f) {
      if (!cabin)
        return false;

      f.at = readField<VrVector3>(cabin, VrGame::ObjectWorldTranslation);
      std::memcpy(f.rot, reinterpret_cast<const void*>(cabin + VrGame::ObjectWorldRotation), sizeof(f.rot));
      f.scale = readField<float>(cabin, VrGame::ObjectWorldScale);
      f.scale = f.scale > 1e-3f ? f.scale : 1.0f;
      return true;
    }

    void update(uintptr_t node) {
      uint8_t data[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, data);
    }

    void setCulled(uintptr_t object, bool culled) {
      uint32_t flags = readField<uint32_t>(object, VrGame::ObjectFlags);
      flags = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);
      std::memcpy(reinterpret_cast<void*>(object + VrGame::ObjectFlags), &flags, sizeof(flags));
    }

    void stopSound() {
      if (g_soundId >= 0)
        vrStopGameSound(g_soundId);

      g_soundId = -1;
    }

    void letGo(const char* why) {
      if (g_held[0] || g_held[1])
        Logger::info(str::format("VR: Door gun: let go (", why, ")"));

      g_held[0] = g_held[1] = false;
      g_pinOn[0] = g_pinOn[1] = false;
      g_takeHands = 0;

      if (g_firing) {
        g_firing = false;
        stopSound();
      }
    }

    // Ours off the cabin (if it still hangs there), the cabin let go
    void takeOff(const char* why) {
      if (g_node && g_parentHeld) {
        auto node = reinterpret_cast<uintptr_t>(g_node);

        if (readField<uintptr_t>(node, VrGame::ObjectParent) == reinterpret_cast<uintptr_t>(g_parentHeld)) {
          vrCrashTrace("detach node", "vr_door_gun.cpp");
          method<DetachFn>(g_parentHeld, VrGame::NodeDetachChildSlot)(g_parentHeld, g_node);
        }

        Logger::info(str::format("VR: Door gun: taken off the cabin (", why, ")"));
      }

      vrNodeAssign(&g_parentHeld, nullptr);
    }

    void* cloneModel() {
      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      vrCrashTrace("load model", ModelPath);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, ModelPath, 0, 1, 0, 0, 0) : nullptr;

      if (!cached)
        return nullptr;

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
      reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    // Read, copied, hung on the cabin. False when there is no gun to use
    bool hang(uintptr_t cabin) {
      if (!g_node && !g_failed) {
        void* copy = cloneModel();

        if (!copy) {
          g_failed = true;
          Logger::warn(str::format("VR: Door gun: ", ModelPath, " was NOT read: no door gun"));
          return false;
        }

        vrNodeAssign(&g_node, copy);
        auto node = reinterpret_cast<uintptr_t>(g_node);

        // A picture only: nothing of it in the physics
        vrVisitGameObjects(node, Depth, [] (uintptr_t object, uint32_t) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(object + VrGame::ObjectCollision), &none, sizeof(none));
        });

        // its carrying backpack (the model's own 'Backpack' node) not on a mounted gun
        uintptr_t backpack = vrFindGameObject(node, "Backpack", Depth);

        if (backpack)
          setCulled(backpack, true);

        g_muzzleNode = vrFindGameObject(node, "ProjectileNode", Depth);
        Logger::info(str::format("VR: Door gun: ", ModelPath, " read and copied (the vanilla minigun); its ProjectileNode ", g_muzzleNode ? "found" : "MISSING (the muzzle from the model's numbers)",
          ", its Backpack ", backpack ? "hidden" : "not found"));
      }

      if (!g_node)
        return false;

      auto node = reinterpret_cast<uintptr_t>(g_node);

      if (readField<uintptr_t>(node, VrGame::ObjectParent) != cabin) {
        takeOff("moved to our current cabin");

        if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
          uintptr_t none = 0;
          std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
        }

        vrCrashTrace("attach node", "vr_door_gun.cpp");
        method<AttachFn>(reinterpret_cast<void*>(cabin), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(cabin), g_node, 1);
        vrNodeAssign(&g_parentHeld, reinterpret_cast<void*>(cabin));

        if (readField<uintptr_t>(node, VrGame::ObjectParent) != cabin) {
          Logger::warn("VR: Door gun: the attach to our cabin did NOT take: no door gun this session");
          vrNodeAssign(&g_parentHeld, nullptr);
          g_failed = true;
          vrNodeAssign(&g_node, nullptr);
          return false;
        }

        Logger::info(str::format("VR: Door gun: hung on our cabin at the jump door (pivot ", Pivot.x, " ", Pivot.y, " ", Pivot.z,
          " units from the right seat's eyes), cabin world scale ", readField<float>(cabin, VrGame::ObjectWorldScale)));
      }

      return true;
    }

    // The model placed for this yaw / pitch (degrees, in the cabin's frame), its world brought up to date
    void place(float yaw, float pitch) {
      auto node = reinterpret_cast<uintptr_t>(g_node);
      float r[9];
      aimRotation(aimWay(yaw, pitch), r);
      VrVector3 t = Pivot - mul(r, ModelPivot);
      const float one = 1.0f;
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), r, sizeof(r));
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalTranslation), &t, sizeof(t));
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalScale), &one, sizeof(one));
      setCulled(node, false);
      update(node);
    }

    // A point of the model (its frame) in the cabin's frame for this yaw / pitch
    VrVector3 modelPoint(const VrVector3& m, float yaw, float pitch) {
      float r[9];
      aimRotation(aimWay(yaw, pitch), r);
      return Pivot - mul(r, ModelPivot) + mul(r, m);
    }

    void askShot() {
      if (!g_fireTried) {
        g_fireTried = true;
        g_fireScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\nplayer.FireWeapon WeapMinigun\nEnd\n");
        Logger::info(g_fireScript ? "VR: Door gun: its shot script compiled (player.FireWeapon WeapMinigun)" : "VR: Door gun: its shot script did NOT compile: the gun cannot fire");
      }

      uintptr_t self = player();

      if (!g_fireScript || !self)
        return;

      // counted before the call: the projectile may be made inside it or later
      {
        std::lock_guard<std::mutex> lock(g_shotLock);
        g_pending = std::min<uint32_t>(g_pending + 1, 4);
        g_askedAt = std::chrono::steady_clock::now();
      }

      if (vrNvseRunRefNumbers(g_fireScript, reinterpret_cast<void*>(self), 0.0f, 0.0f, 0.0f)) {
        g_askedSecond++;
        g_askedTotal++;
      } else {
        std::lock_guard<std::mutex> lock(g_shotLock);
        g_pending = g_pending ? g_pending - 1 : 0;
      }
    }

  }


  void vrDoorGunConfigure(bool enabled) {
    g_enabled = enabled;
    Logger::info(enabled ? "VR: Door gun: d3d9.vrVertibirdDoorGun on: the vanilla minigun at our Vertibird's jump door (walk in the back, a grip on its handles, the right trigger fires)"
                         : "VR: Door gun: d3d9.vrVertibirdDoorGun off");
  }


  void vrDoorGunFrame(uintptr_t cabin, bool inside, const VrDoorGunHands& in, float dt, VrDoorGunFeedback& out) {
    out = VrDoorGunFeedback { };
    g_near = false;
    g_pivotKnown = false;
    dt = std::clamp(dt, 0.0f, 0.1f);

    if (!g_enabled || !cabin) {
      letGo(g_enabled ? "out of our Vertibird" : "d3d9.vrVertibirdDoorGun off");

      if (g_parentHeld)
        takeOff(g_enabled ? "out of our Vertibird, or its cabin has no back" : "d3d9.vrVertibirdDoorGun off");

      if (g_node && !g_enabled)
        setCulled(reinterpret_cast<uintptr_t>(g_node), true);

      if (!cabin && g_sawCabin)
        g_sawCabin = false;

      return;
    }

    if (!g_sawCabin) {
      g_sawCabin = true;
      Logger::info("VR: Door gun: our cabin with its back is here: the gun goes on its jump door");
    }

    if (!hang(cabin))
      return;

    CabinFrame frame;

    if (!cabinFrame(cabin, frame))
      return;

    g_pivotWorld = frame.toWorld(Pivot);
    g_pivotKnown = true;

    // (1) the hands on the handles: a grip closed with a handle within ReachCm takes it from where the hand is; let go when the grip opens or
    // the hand moves LetGoCm from where it took it (the Warthog turret's rule)
    const float u = VrGameUnitsPerMetre;   // the hands and handles in the world's units
    VrVector3 handle[2] = { frame.toWorld(modelPoint(ModelHandle[0], g_yaw, g_pitch + g_kick)), frame.toWorld(modelPoint(ModelHandle[1], g_yaw, g_pitch + g_kick)) };

    for (int h = 0; h < 2; h++) {
      bool usable = inside && in.tracked[h];
      bool pressed = usable && in.grip[h] && !g_gripWas[h];
      g_gripWas[h] = usable && in.grip[h];
      bool was = g_held[h];
      float nearest = usable ? std::min(vrLength(in.hand[h] - handle[0]), vrLength(in.hand[h] - handle[1])) : 1e9f;
      float drift = was ? vrLength((in.hand[h] - handle[h]) - g_takeFrom[h]) : 0.0f;

      if (!was)
        g_held[h] = pressed && nearest < ReachCm * 0.01f * u;
      else
        g_held[h] = usable && in.grip[h] && drift < LetGoCm * 0.01f * u;

      if (pressed && !was)
        Logger::info(str::format("VR: Door gun: the ", h ? "right" : "left", " grip closed, the nearest handle ", nearest / u * 100.0f, " cm away: ",
          g_held[h] ? "TAKEN" : str::format("refused (over ", ReachCm, " cm)")));

      if (g_held[h] && !was) {
        g_takeFrom[h] = in.hand[h] - handle[h];
        g_takeT[h] = 0.0f;
      }

      if (was && !g_held[h])
        Logger::info(str::format("VR: Door gun: the ", h ? "right" : "left", " hand let go (",
          !inside ? "out of the interior" : !in.tracked[h] ? "not tracked" : !in.grip[h] ? "its grip opened" : str::format("moved ", drift / u * 100.0f, " cm from where it took the handle"), ")"));

      if (!g_held[h] && usable && nearest < ReachCm * 1.3f * 0.01f * u)
        out.nearHandles = true;
    }

    int hands = int(g_held[0]) + int(g_held[1]);
    g_near = out.nearHandles && hands == 0;

    // (2) the aim: the hands' line through the pivot, turned from where it was when taken (no jump), its change put on the gun
    if (hands > 0) {
      VrVector3 m = { 0.0f, 0.0f, 0.0f };

      for (int h = 0; h < 2; h++)
        if (g_held[h])
          m = m + frame.toLocal(in.hand[h]);

      m = m * (1.0f / float(hands));
      float handsYaw, handsPitch;
      wayAngles(unit(Pivot - m, VrVector3 { -1.0f, 0.0f, 0.0f }), handsYaw, handsPitch);

      if (hands != g_takeHands) {
        g_takeHands = hands;
        g_takeYaw = g_wantYaw;
        g_takePitch = g_wantPitch;
        g_takeHandsYaw = handsYaw;
        g_takeHandsPitch = handsPitch;
        Logger::info(str::format("VR: Door gun: held by ", hands, " hand(s): the gun points from the hands through its pivot (yaw ", g_wantYaw, ", pitch ", g_wantPitch, ")"));
      }

      float dy = std::remainder(handsYaw - g_takeHandsYaw, 360.0f);
      g_wantYaw   = std::clamp(g_takeYaw + dy, -YawMost, YawMost);
      g_wantPitch = std::clamp(g_takePitch + (handsPitch - g_takeHandsPitch), -PitchDown, PitchUp);
    } else {
      g_takeHands = 0;
    }

    float ease = 1.0f - std::exp(-dt * 30.0f);
    g_yaw   += (g_wantYaw - g_yaw) * ease;
    g_pitch += (g_wantPitch - g_pitch) * ease;
    g_kick   = std::max(0.0f, g_kick - dt * 12.0f);
    place(g_yaw, g_pitch + g_kick);

    // the hands drawn on the handles (eased on in 0.1 s)
    for (int h = 0; h < 2; h++) {
      g_pinOn[h] = g_held[h];

      if (g_held[h]) {
        VrVector3 at = frame.toWorld(modelPoint(ModelHandle[h], g_yaw, g_pitch + g_kick));
        g_takeT[h] = std::min(1.0f, g_takeT[h] + dt / 0.1f);
        float s = g_takeT[h] * g_takeT[h] * (3.0f - 2.0f * g_takeT[h]);
        g_pinAt[h] = at + g_takeFrom[h] * (1.0f - s);
      }
    }

    // (3) the muzzle and the way, for the shots (the undrawn aim: no recoil in them)
    VrVector3 way = unit(frame.wayToWorld(aimWay(g_yaw, g_pitch)), VrVector3 { 0.0f, 1.0f, 0.0f });
    VrVector3 muzzle = g_muzzleNode ? readField<VrVector3>(g_muzzleNode, VrGame::ObjectWorldTranslation)
                                    : frame.toWorld(modelPoint(ModelMuzzle, g_yaw, g_pitch + g_kick));
    {
      std::lock_guard<std::mutex> lock(g_shotLock);
      g_shotFrom = muzzle + way * (0.25f * VrGameUnitsPerMetre);
      g_shotWay  = way;

      // asked shots never made within 0.3 s are forgotten
      if (g_pending && std::chrono::duration<float>(std::chrono::steady_clock::now() - g_askedAt).count() > 0.3f)
        g_pending = 0;
    }

    // (4) the right trigger fires while it is held, 20 a second
    bool fire = hands > 0 && in.trigger && inside;

    if (fire) {
      if (!g_firing) {
        g_firing = true;
        g_fireWait = 0.0f;
        const uint8_t* sound = vrFindGameSound(FireSound);
        g_soundId = sound ? vrPlayGameSound(sound, VrGame::SoundFlag2D, muzzle, 0.9f, 1.0f) : -1;
        Logger::info(str::format("VR: Door gun: firing (the right trigger); its sound ", FireSound, sound ? (vrGameSoundLoops(sound) ? " (a loop)" : " (NOT a loop)") : " NOT found",
          g_soundId >= 0 ? ", playing" : ", not played"));
      }

      g_fireWait -= dt;
      int shots = 0;

      while (g_fireWait <= 0.0f && shots < 2) {
        askShot();
        g_fireWait += 1.0f / FireRate;
        g_kick = std::min(g_kick + 0.5f, 2.0f);
        shots++;
      }

      if (shots) {
        for (int h = 0; h < 2; h++)
          out.haptic[h] = g_held[h] ? 0.45f : 0.0f;
      }
    } else if (g_firing) {
      g_firing = false;
      stopSound();
      Logger::info("VR: Door gun: firing stopped");
    }

    // (5) once a second while held: the aim, the shots asked and made
    g_saidIn -= dt;

    if (hands > 0 && g_saidIn <= 0.0f) {
      g_saidIn = 1.0f;
      uint32_t made;
      {
        std::lock_guard<std::mutex> lock(g_shotLock);
        made = g_madeSecond;
        g_madeSecond = 0;
      }
      Logger::info(str::format("VR: Door gun: aim yaw ", g_yaw, " pitch ", g_pitch, " (the hands ask ", g_wantYaw, " / ", g_wantPitch,
        "), muzzle at ", muzzle.x, " ", muzzle.y, " ", muzzle.z, ", shots asked ", g_askedSecond, " made ", made, " in the last second",
        g_askedSecond >= 10 && made == 0 ? ": FireWeapon made NO projectile" : ""));
      g_askedSecond = 0;
    }
  }


  bool vrDoorGunHeld() {
    return g_held[0] || g_held[1];
  }


  bool vrDoorGunPivotWorld(VrVector3& at) {
    at = g_pivotWorld;
    return g_pivotKnown;
  }


  const char* vrDoorGunPrompt() {
    if (g_held[0] || g_held[1])
      return "Gatilho) Atirar   Solte o grip) Largar";

    return g_near ? "Grip) Metralhadora da porta" : "";
  }


  bool vrDoorGunHandPin(uint32_t hand, VrVector3& at) {
    if (hand > 1 || !g_pinOn[hand])
      return false;

    at = g_pinAt[hand];
    return true;
  }


  bool vrDoorGunShot(void* weapon, float& x, float& y, float& z, float& heading, float& pitch) {
    if (!weapon || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon) + VrGame::FormId, 4)
     || readField<uint32_t>(reinterpret_cast<uintptr_t>(weapon), VrGame::FormId) != WeapMinigunId)
      return false;

    VrVector3 from, way;
    {
      std::lock_guard<std::mutex> lock(g_shotLock);

      if (!g_pending || std::chrono::duration<float>(std::chrono::steady_clock::now() - g_askedAt).count() > 0.3f)
        return false;

      g_pending--;
      from = g_shotFrom;
      way  = g_shotWay;
      g_madeSecond++;
      g_madeTotal++;
    }

    VrHeadAngles aim = vrComputeAimAngles(way);

    if (g_madeLogs < 20) {
      g_madeLogs++;
      Logger::info(str::format("VR: Door gun: shot ", g_madeTotal, " moved to the muzzle: from ", x, " ", y, " ", z, " to ", from.x, " ", from.y, " ", from.z,
        ", heading ", heading, " -> ", aim.yaw, ", pitch ", pitch, " -> ", aim.pitch, " (radians)"));
    }

    x = from.x;
    y = from.y;
    z = from.z;
    heading = aim.yaw;
    pitch   = aim.pitch;
    return true;
  }

}
