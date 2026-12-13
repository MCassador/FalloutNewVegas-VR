#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_ammo.h"
#include "vr_manual_reload.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_havok_fire_lock.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_offhand.h"
#include "vr_body.h"
#include "vr_body_slots.h"
#include "vr_magazine_drop.h"
#include "vr_weapon_parts.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  // 16/11: MODWVR 1.1.6's second gun; see the header and fnv-re/modwvr-exato-duas-armas.md

  bool vrFirstPersonDrawShift(VrVector3& shift);   // vr_weapon_hand.cpp
  // 22/11: the right hand's approved MODWVR hold of that melee weapon (or his constants), \p source says which
  bool vrLeftMeleeFrames(const uint8_t* form, uint8_t type, const char* modelName, VrGameTransform& leftHandInController, VrGameTransform& weaponInRightHand,
    std::string& source);   // vr_weapon_hand.cpp (19/11)
  bool vrWeaponIsTitanMarkerOrFlare(const uint8_t* form);   // vr_weapon_hand.cpp
  bool vrKeptGripFor(uint32_t formId, VrGameTransform& handInWeapon);   // vr_weapon_hand.cpp: the game's right-hand hold of that gun (fnvvr\\draw_grips.txt)
  bool vrPlayerDeadNow();                          // vr_weapon_hand.cpp
  bool vrNetOwnDowned();                           // vr_net.cpp

  namespace {

    bool g_on = true;

    // MODWVR's numbers (0x10342390 ~0x103427c9, 0x10345b80): a gun is a weapon of type 3 to 9; a shot every clamp(1000 / rate, 60, 1000) ms, 150
    // without a rate (0.5 to 30 shots a second); the spread of both x1.5 (0x108e18dc)
    constexpr uint8_t  TypeFirst     = 3;
    constexpr uint8_t  TypeLast      = 9;
    constexpr uintptr_t WeaponRate   = 0x134;
    constexpr uint64_t DefaultMs     = 150;
    constexpr uint64_t LeastMs       = 60;
    constexpr uint64_t MostMs        = 1000;
    constexpr float    DualSpread    = 1.5f;
    constexpr float    MuzzleAhead   = 0.25f;

    template<class T> T& field(void* p, size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(p) + offset); }
    bool readable(const void* p, size_t n) { return p && VrGameMemory::readable(reinterpret_cast<uintptr_t>(p), n); }

    struct Transform { float r[3][3]; VrVector3 p; float scale; };

    Transform worldOf(void* node) { return field<Transform>(node, VrGame::ObjectWorldRotation); }

    using GetInventoryChangesFn = uint8_t* (__cdecl*)(uint8_t* reference);
    using ObjectCountFn         = int32_t  (__fastcall*)(uint8_t* changes, void* unused, uint8_t* object);
    using GetAmmoFn             = uint8_t* (__fastcall*)(uint8_t* ammoForm, void* unused);
    using WeaponFireFn          = void     (__fastcall*)(uint8_t* weapon, void* unused, uint8_t* actor);
    using LoadFn    = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn   = void* (__thiscall*)(void* object, void* process);
    using InitFn    = void  (__thiscall*)(void* process, float scale);
    using FreeFn    = void  (__thiscall*)(void* process);
    using AttachFn  = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn  = void  (__thiscall*)(void* node, void* child);
    using UpdateFn  = void  (__fastcall*)(void* object, void* unused, void* updateData);

    // 19/11 (user, a MODWVR print: a blade in EACH hand; MODWVR 1.1.6 0x103422c0 takes weapon types 1 to 9, a melee one "strikes at contact"):
    // d3d9.vrDualMelee: a melee weapon (types 1 and 2) drawn into the LEFT hand from a numbered holster while a weapon is out in the right is a second
    // weapon too: its model in the hand, its blade cutting, stabbing and sticking in as the right hand's (vr_melee_swing / vr_npc_touch)
    bool g_dualMelee = true;
    constexpr uint8_t MeleeFirst = 1, MeleeLast = 2;

    struct Gun {
      bool        active     = false;
      // 19/11: a melee weapon (no shots): its blade in the model's frame (from its origin, the grip, to its farthest point), and the way it points in
      // the hand (forward, up, right of the hand: the right hand's blade mirrored, else 30 degrees up from where the hand points)
      bool        melee      = false;
      uint8_t     type       = 0;
      bool        bladeKnown = false;
      VrVector3   bladeBase  = { };
      VrVector3   bladeTip   = { };
      bool        dirFromRight = false;
      VrVector3   dirInHand  = { 0.866f, 0.5f, 0.0f };
      // 19/11: the model's own root place in its NIF (the game draws it under the Weapon bone with it), kept before ours is written; logged once
      bool        fileKnown  = false;
      VrGameRotation fileRot;
      VrVector3   fileAt     = { };
      bool        holdLogged = false;
      // 22/11: the left hand bone's world scale (the hold is in the hand's units) and the model root's name (MODWVR's editor id when 'Weapon <id> (...)');
      // the fallback (no hold for the left) logged once
      float       handScale  = 1.0f;
      std::string modelName;
      bool        fallbackLogged = false;
      // 22/11 (d3d9.vrSecondGunReload): its magazine and rack parts in its model, found once its world is made: their centres in the model's frame
      // (units), the way the magazine comes out (from the barrel's line to its centre), its centre in its own node, their own local places
      bool        partsTried = false;
      uint8_t*    magNode    = nullptr;
      VrVector3   magCentre  = { };
      VrVector3   magAxis    = { 0.0f, 0.0f, -1.0f };
      VrVector3   magInNode  = { };
      float       magRadius  = 0.0f;
      Transform   magLocal   = { };
      uint8_t*    rackNode   = nullptr;
      VrVector3   rackCentre = { };
      float       rackRadius = 0.0f;
      Transform   rackLocal  = { };
      // 19/11: taken from the wheel: stays with the grip open until put back at a holster
      bool        sticky     = false;
      // 19/11: when the main weapon went away (ms, 0 out), for the swap's grace
      uint64_t    mainGoneAt = 0;
      uint32_t    hand       = 0;
      int32_t     slot       = -1;
      const uint8_t* form    = nullptr;
      uint32_t    formId     = 0;
      uint8_t*    ammo       = nullptr;
      std::string name;
      int32_t     rounds     = 0;
      int32_t     clip       = 0;
      bool        automatic  = false;
      uint64_t    intervalMs = DefaultMs;
      uint64_t    lastShot   = 0;
      uint64_t    beganAt    = 0;
      uint32_t    frames     = 0;
      bool        triggerWas = false;
      bool        clickLogged = false;
      // The drawn model
      void*       node       = nullptr;
      bool        failed     = false;
      bool        hungLogged = false;
      // Where the grip is in the model's own frame (game units): estimated from the mesh, or the player's fnvvr/offhand_grip.txt
      bool        gripKnown  = false;
      VrVector3   grip       = { };   // (right, forward, up) coordinates in the model's own basis below
      VrVector3   mr         = { 1.0f, 0.0f, 0.0f };
      VrVector3   mf         = { 0.0f, 1.0f, 0.0f };
      VrVector3   mu         = { 0.0f, 0.0f, 1.0f };
      void*       muzzleNode = nullptr;
      bool        muzzleKnown = false;
      VrVector3   muzzle     = { };
      // The hand's last pose (game world), for the aim
      VrGameCameraPose pose  = { };
      bool        poseKnown  = false;
      // 17/11: the game's own hold of this gun (the right hand's in the weapon's frame) and the hand's wrist target, when known
      bool            kTried     = false;
      bool            keptKnown  = false;
      VrGameTransform kept;
      bool            wristKnown = false;
      VrGameTransform wrist;
      // 17/11: the RIGHT hand's controller and wrist (the left hand's hold is the right's mirrored across the controller's lateral axis)
      bool             otherKnown = false;
      VrGameCameraPose otherPose  = { };
      VrGameTransform  otherWrist;
      bool             tLogged    = false;
      // 17/11 (user: the left gun floats beside the hand): the DRAWN hand bone of this frame (world, after the arms were reached), what the gun is held on
      bool             boneKnown  = false;
      VrGameRotation   boneR;
      VrVector3        boneAt     = { };
    };

    // 17/11 (log pistola-esq3: the mirror never ran, it needed the right hand's live wrist): each hand's wrist target in its own controller's frame, kept from the last frame both were known
    // (constant: the hand is drawn at its controller). The left hold is made from the RIGHT's, whatever the right hand holds now
    struct WristRel {
      bool           known = false;
      VrGameRotation rot;
      VrVector3      at    = { };
    };
    WristRel g_wristRel[2];

    // d3d9.vrOffhandLeftRot / vrOffhandLeftOffset
    VrVector3 g_leftTuneRot    = { };
    VrVector3 g_leftTuneOffset = { };

    Gun       g_gun;
    // The shot asked of the game now (consumed by the projectile hook)
    bool      g_shotPending  = false;
    bool      g_shotMade     = false;
    const uint8_t* g_shotWeapon = nullptr;
    uint32_t  g_shots        = 0;
    std::chrono::steady_clock::time_point g_lastShotAt;
    bool      g_everShot     = false;
    uint32_t  g_logs         = 0;
    void*     g_removeScript = nullptr;
    bool      g_removeTried  = false;

    uint8_t* player() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<uint8_t* const*>(VrGame::Player) : nullptr;
    }

    void freeNode() {
      if (!g_gun.node)
        return;

      if (void* p = field<void*>(g_gun.node, 0x18)) {
        void** vt = field<void**>(p, 0);

        if (readable(vt, sizeof(void*) * 64))
          reinterpret_cast<DetachFn>(vt[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, g_gun.node);
      }

      vrNodeAssign(&g_gun.node, nullptr);
      g_gun.muzzleNode  = nullptr;
      g_gun.muzzleKnown = false;
      g_gun.hungLogged  = false;
    }

    int32_t carried(const uint8_t* ammo) {
      uint8_t* actor = player();

      if (!actor || !ammo)
        return 0;

      uint8_t* changes = reinterpret_cast<GetInventoryChangesFn>(VrGame::GetInventoryChanges)(actor);
      return changes ? reinterpret_cast<ObjectCountFn>(VrGame::InventoryObjectCount)(changes, nullptr, const_cast<uint8_t*>(ammo)) : 0;
    }

    // 16/11 (user: the left-hand gun lay across the palm; "fix it our way"): the weapon's grip point in the model's frame. MODWVR has none (its replica sits at
    // the hand frame, the model's origin in the palm); FNVVR estimates it from the mesh: the middle of the low part of the rear of the weapon (the pistol grip,
    // under the receiver, behind the magazine and in front of the stock), and puts that point in the controller's palm, the barrel along its aim. The player's
    // own fnvvr/offhand_grip.txt ("weapon name|x y z", game units in the model's frame) wins
    void say(const std::string& line);

    bool collectPoints(void* node, void* rootNode, std::vector<VrVector3>& out, int depth = 0);
    VrVector3 cross3(const VrVector3& a, const VrVector3& b);
    float dot3(const VrVector3& a, const VrVector3& b);
    void meleeWorld(const VrGameCameraPose& p, VrGameRotation& rot, VrVector3& at);

    // 19/11: a melee weapon's NIF has its origin at the grip (the game hangs it on the hand's Weapon bone there): the blade is from it to its farthest
    // point; the blade's width (the mesh's widest spread across it) is its up, its flat the right
    void findBlade() {
      g_gun.gripKnown  = true;
      g_gun.bladeKnown = true;
      g_gun.grip       = { };
      const float u = VrGameUnitsPerMetre;
      std::vector<VrVector3> points;
      collectPoints(g_gun.node, g_gun.node, points);

      VrVector3 farthest = { 0.0f, 0.3f * u, 0.0f };
      float reach = 0.0f;

      for (const VrVector3& p : points) {
        float d = vrLength(p);

        if (std::isfinite(d) && d > reach) {
          reach = d;
          farthest = p;
        }
      }

      bool unread = points.size() < 20 || reach < 0.05f * u;

      if (unread) {
        farthest = { 0.0f, 0.3f * u, 0.0f };
        reach = 0.3f * u;
      }

      VrVector3 mf = farthest * (1.0f / vrLength(farthest));
      // The widest spread across the blade (its part past 30% of the reach): a few power steps on the across-covariance
      float c[3][3] = { };

      for (const VrVector3& p : points) {
        float along = dot3(p, mf);

        if (along < 0.3f * reach)
          continue;

        VrVector3 q = p - mf * along;
        const float v[3] = { q.x, q.y, q.z };

        for (int i = 0; i < 3; i++)
          for (int j = 0; j < 3; j++)
            c[i][j] += v[i] * v[j];
      }

      VrVector3 mu = std::fabs(mf.z) < 0.9f ? VrVector3 { 0.0f, 0.0f, 1.0f } : VrVector3 { 1.0f, 0.0f, 0.0f };
      mu = mu - mf * dot3(mu, mf);
      mu = mu * (1.0f / std::max(vrLength(mu), 1e-6f));

      for (int k = 0; k < 12; k++) {
        VrVector3 n = { c[0][0] * mu.x + c[0][1] * mu.y + c[0][2] * mu.z, c[1][0] * mu.x + c[1][1] * mu.y + c[1][2] * mu.z,
                        c[2][0] * mu.x + c[2][1] * mu.y + c[2][2] * mu.z };
        n = n - mf * dot3(n, mf);
        float l = vrLength(n);

        if (!(l > 1e-6f) || !std::isfinite(l))
          break;

        mu = n * (1.0f / l);
      }

      g_gun.mf = mf;
      g_gun.mu = mu;
      g_gun.mr = cross3(mf, mu);
      g_gun.bladeTip  = mf * reach;
      g_gun.bladeBase = mf * (reach > 0.12f * u ? 0.25f * reach : 0.0f);
      say(str::format("VR: Dual melee: '", g_gun.name, "' measured: its blade ", reach / u * 100.0f, " cm from the grip (", points.size(), " mesh points",
        unread ? ": the mesh was not read, 30 cm along its Y" : "", "), cutting from ", vrLength(g_gun.bladeBase) / u * 100.0f, " cm"));
    }

    bool collectPoints(void* node, void* rootNode, std::vector<VrVector3>& out, int depth) {
      if (!readable(node, 0xBC) || depth > 48)
        return false;

      using TestFn = void* (__thiscall*)(void* object);
      auto test = [] (void* object, uint32_t slot) {
        void** vt = field<void**>(object, 0);
        return readable(vt, (slot + 1) * sizeof(void*)) && reinterpret_cast<TestFn>(vt[slot])(object) != nullptr;
      };

      if (test(node, 6)) {
        void* data = field<void*>(node, 0xB8);

        if (readable(data, 0x24)) {
          unsigned count = field<unsigned short>(data, 8);
          VrVector3* vertices = field<VrVector3*>(data, 0x20);

          if (count && readable(vertices, count * sizeof(VrVector3))) {
            Transform g = worldOf(node), r = worldOf(rootNode);
            float rs = std::fabs(r.scale) > 1e-4f ? r.scale : 1.0f;

            for (unsigned i = 0; i < count; i += (count > 6000 ? 3 : 1)) {
              VrVector3 v = vertices[i] * g.scale;
              VrVector3 w = { g.r[0][0] * v.x + g.r[0][1] * v.y + g.r[0][2] * v.z + g.p.x - r.p.x, g.r[1][0] * v.x + g.r[1][1] * v.y + g.r[1][2] * v.z + g.p.y - r.p.y,
                              g.r[2][0] * v.x + g.r[2][1] * v.y + g.r[2][2] * v.z + g.p.z - r.p.z };
              out.push_back({ (r.r[0][0] * w.x + r.r[1][0] * w.y + r.r[2][0] * w.z) / rs, (r.r[0][1] * w.x + r.r[1][1] * w.y + r.r[2][1] * w.z) / rs,
                              (r.r[0][2] * w.x + r.r[1][2] * w.y + r.r[2][2] * w.z) / rs });
            }
          }
        }
      }

      if (!test(node, 3))
        return true;

      unsigned n = field<unsigned short>(node, 0xA6);
      void** children = field<void**>(node, 0xA0);

      if (!children || n > 4096 || !readable(children, n * sizeof(void*)))
        return true;

      for (unsigned i = 0; i < n; i++)
        collectPoints(children[i], rootNode, out, depth + 1);

      return true;
    }

    bool gripOverride(const std::string& name, VrVector3& grip) {
      FILE* file = std::fopen("fnvvr\\offhand_grip.txt", "r");

      if (!file)
        return false;

      char line[256];
      bool found = false;

      while (std::fgets(line, sizeof(line), file)) {
        char* bar = std::strchr(line, '|');

        if (!bar)
          continue;

        *bar = 0;

        if (name == line && std::sscanf(bar + 1, "%f %f %f", &grip.x, &grip.y, &grip.z) == 3)
          found = true;
      }

      std::fclose(file);
      return found;
    }

    VrVector3 cross3(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    float dot3(const VrVector3& a, const VrVector3& b) {
      return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    // The weapon NIFs are not all authored the same way (the 9mm's barrel is along its Y but its height is along its X, lying on its side): the frame is found from
    // the model: the barrel = from its origin to its ProjectileNode (else its longest side); up = the other axis along which it is tallest, the side the muzzle is
    // on; right = forward x up (as the game's own: X east, Y north, Z up). The model's (right, forward, up) are then put on the hand's, whichever hand
    void findGrip() {
      g_gun.gripKnown = true;
      g_gun.grip      = { };
      g_gun.mr        = { 1.0f, 0.0f, 0.0f };
      g_gun.mf        = { 0.0f, 1.0f, 0.0f };
      g_gun.mu        = { 0.0f, 0.0f, 1.0f };

      std::vector<VrVector3> points;
      collectPoints(g_gun.node, g_gun.node, points);

      if (points.size() < 20) {
        say(str::format("VR: [offhand] grip for '", g_gun.name, "': the model's mesh was not read (", points.size(), " points): its own axes, its origin in the palm"));
        return;
      }

      // The barrel's direction: the muzzle node's place in the model's frame
      VrVector3 muzzleAt = { };
      bool hasMuzzle = false;

      if (void* node = reinterpret_cast<void*>(vrFindGameObject(reinterpret_cast<uintptr_t>(g_gun.node), "ProjectileNode", 12))) {
        Transform m = worldOf(node), r = worldOf(g_gun.node);
        float rs = std::fabs(r.scale) > 1e-4f ? r.scale : 1.0f;
        VrVector3 w = m.p - r.p;
        muzzleAt = { (r.r[0][0] * w.x + r.r[1][0] * w.y + r.r[2][0] * w.z) / rs, (r.r[0][1] * w.x + r.r[1][1] * w.y + r.r[2][1] * w.z) / rs,
                     (r.r[0][2] * w.x + r.r[1][2] * w.y + r.r[2][2] * w.z) / rs };
        hasMuzzle = vrLength(muzzleAt) > 3.0f;
      }

      const VrVector3 axis[3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
      float extent[3];

      for (int i = 0; i < 3; i++) {
        float lo = 1e9f, hi = -1e9f;

        for (const VrVector3& p : points) {
          float d = dot3(p, axis[i]);
          lo = std::min(lo, d);
          hi = std::max(hi, d);
        }

        extent[i] = hi - lo;
      }

      // Forward: the axis the muzzle lies along (the longest component of its place), else the longest side; signed to point at the muzzle
      int f = 1;

      if (hasMuzzle) {
        float ax = std::fabs(muzzleAt.x), ay = std::fabs(muzzleAt.y), az = std::fabs(muzzleAt.z);
        f = ax >= ay && ax >= az ? 0 : (ay >= az ? 1 : 2);
      } else {
        f = extent[0] > extent[1] ? (extent[0] > extent[2] ? 0 : 2) : (extent[1] > extent[2] ? 1 : 2);
      }

      float fSign = hasMuzzle && dot3(muzzleAt, axis[f]) < 0.0f ? -1.0f : 1.0f;
      VrVector3 fm = axis[f] * fSign;

      // Up: of the other two, the taller one; signed to the muzzle's side of the model's middle (the barrel is on top)
      int a1 = (f + 1) % 3, a2 = (f + 2) % 3;
      int u = extent[a1] >= extent[a2] ? a1 : a2;
      float lo = 1e9f, hi = -1e9f;

      for (const VrVector3& p : points) {
        float d = dot3(p, axis[u]);
        lo = std::min(lo, d);
        hi = std::max(hi, d);
      }

      float uSign = 1.0f;

      if (hasMuzzle)
        uSign = dot3(muzzleAt, axis[u]) >= 0.5f * (lo + hi) ? 1.0f : -1.0f;
      else if (hi > -lo)
        uSign = -1.0f;

      VrVector3 um = axis[u] * uSign;
      VrVector3 rm = cross3(fm, um);
      g_gun.mr = rm;
      g_gun.mf = fm;
      g_gun.mu = um;

      // The grip, in (right, forward, up) of the model: the low part of the rear slice (behind the magazine, in front of the stock)
      float fLo = 1e9f, fHi = -1e9f, uLo = 1e9f, uHi = -1e9f, rLo = 1e9f, rHi = -1e9f;

      for (const VrVector3& p : points) {
        float pf = dot3(p, fm), pu = dot3(p, um), pr = dot3(p, rm);
        fLo = std::min(fLo, pf); fHi = std::max(fHi, pf);
        uLo = std::min(uLo, pu); uHi = std::max(uHi, pu);
        rLo = std::min(rLo, pr); rHi = std::max(rHi, pr);
      }

      float length = fHi - fLo, height = uHi - uLo;

      if (!(length > 1.0f) || !(height > 0.5f)) {
        say(str::format("VR: [offhand] grip for '", g_gun.name, "': the model has no size to measure: its origin is in the palm"));
        return;
      }

      float y0 = fLo + 0.25f * length, y1 = fLo + 0.62f * length, zlo = 1e9f;

      for (const VrVector3& p : points) {
        float pf = dot3(p, fm);

        if (pf >= y0 && pf <= y1)
          zlo = std::min(zlo, dot3(p, um));
      }

      float sumF = 0.0f, sumU = 0.0f;
      uint32_t used = 0;

      for (const VrVector3& p : points) {
        float pf = dot3(p, fm), pu = dot3(p, um);

        if (pf >= y0 && pf <= y1 && pu <= zlo + 0.40f * height) {
          sumF += pf;
          sumU += pu;
          used++;
        }
      }

      if (!used)
        return;

      // (right, forward, up) coordinates of the grip in the model's basis
      g_gun.grip = { 0.5f * (rLo + rHi), sumF / float(used), sumU / float(used) };
      VrVector3 over = { };

      if (gripOverride(g_gun.name, over)) {
        g_gun.grip = { dot3(over, rm), dot3(over, fm), dot3(over, um) };
        say(str::format("VR: [offhand] grip for '", g_gun.name, "': from the player's fnvvr/offhand_grip.txt"));
      }

      auto cm = [] (float v) { return v / VrGameUnitsPerMetre * 100.0f; };
      say(str::format("VR: [offhand] grip for '", g_gun.name, "': forward = model axis ", f, fSign < 0.0f ? "-" : "+", " (", hasMuzzle ? "toward its muzzle node" : "its longest side", "), up = axis ", u,
        uSign < 0.0f ? "-" : "+", ", right = forward x up; the grip ", cm(g_gun.grip.x), " right ", cm(g_gun.grip.y), " forward ", cm(g_gun.grip.z), " up of its origin (", used, " of ",
        points.size(), " mesh points; ", cm(length), " cm long, ", cm(height), " cm high): in the palm, the barrel along the aim, the same in either hand"));
    }

    void say(const std::string& line) {
      if (g_logs++ < 160)
        Logger::info(line);
    }

    // 22/11 (user approved: the wheel's gun in the LEFT hand reloaded by the RIGHT hand): d3d9.vrSecondGunReload, the main reload's gestures on the second gun
    bool g_secondReload = true;
    // How far its rack part goes back (m): no reload animation is read for the second gun (the main gun's measured ones: 9mm SMG '##Bar' 5.4 cm)
    constexpr float RackTravel = 0.05f;

    struct SecondReload {
      VrMagazineHand   mag;
      VrRackHand       rack;
      VrMagazineRounds rounds;
      // Pushed into an empty chamber: racked before it fires (its rounds then)
      bool             needsRack  = false;
      int32_t          pending    = 0;
      // The right trigger's: the zone of the last frame, a press begun in it kept until let go
      bool             zone       = false;
      bool             latch      = false;
      bool             trigWas    = false;
      // The magazine in the right hand: its turn in the controller's frame (taken as it left the well or the pouch)
      bool             relKnown   = false;
      VrGameRotation   relRot;
      bool             handKnown  = false;
      VrGameCameraPose hand       = { };
      bool             hasLast    = false;
      VrVector3        lastHand   = { };
      bool             magCulled  = false;
      bool             rackActive = false;
      bool             unsupportedLogged = false;
      // 22/11 (user: "the magazine to put in did not appear"): the magazine left the well (taken out and pulled clear, or a new one): let go of at the well
      // it is pushed in; drawn in the hand logged once a take; the spare drawn at the pouch while the gun's is out and rounds are left (as the main gun's
      // spare, VrWeaponHand::placeSpare); the presses logged while one is wanted
      bool             leftWell     = false;
      bool             drawnLogged  = false;
      bool             spareShown   = false;
      bool             spareLogged  = false;
      bool             pouchKnown   = false;
      VrVector3        pouch        = { };
      VrVector3        pouchForward = { };
      bool             diagTrigWas  = false;
      bool             diagGripWas  = false;
      uint32_t         diagLogs     = 0;
      // 22/11 (d3d9.vrEjectMagazineButton): X asked the eject (vrOffhandEjectRequest), done in the next update
      bool             ejectAsked   = false;
    };

    SecondReload g_reload;
    uint32_t     g_reloadLogs = 0;

    void sayReload(const std::string& line) {
      if (g_reloadLogs++ < 300)
        Logger::info(line);
    }

    void drop(const char* why) {
      if (!g_gun.active)
        return;

      // 22/11 (log 0208: say()'s 160 lines ran out at L12592 with the shots; the SMG put away at ~L12614 left no line): always logged
      Logger::info(str::format("VR: [offhand] the second gun ('", g_gun.name, "') ", why));

      // 22/11: a reload under way ends with it: a magazine in the right hand was never taken from the inventory (the rounds are counted there until fired)
      if (g_reload.mag.state() == VrMagazineState::InHand || g_reload.mag.state() == VrMagazineState::Seating || g_reload.needsRack)
        sayReload(str::format("VR: Second-gun reload: '", g_gun.name, "' put away during its reload: the magazine in the hand (or not racked) goes with it, its rounds stay in the inventory"));

      g_reload = SecondReload();
      freeNode();
      g_gun = Gun();
    }

  }


  void vrOffhandLeftTune(const VrVector3& rotDegrees, const VrVector3& offsetCm) {
    g_leftTuneRot    = rotDegrees;
    g_leftTuneOffset = offsetCm;
    Logger::info(str::format("VR: [offhand] left-hand nudge (d3d9.vrOffhandLeftRot / vrOffhandLeftOffset, in the controller's axes right/forward/up): turn ", rotDegrees.x, " ", rotDegrees.y, " ",
      rotDegrees.z, " deg, move ", offsetCm.x, " ", offsetCm.y, " ", offsetCm.z, " cm"));
  }


  namespace {
    bool g_leftMirror = true;
  }


  void vrLeftGunMirrorConfigure(bool on) {
    g_leftMirror = on;
    Logger::info(str::format("VR: [offhand] a gun in the left hand held as the right hand holds it, mirrored (d3d9.vrLeftGunMirror): ", on ? "on" : "off"));
  }


  bool vrLeftGunMirror() {
    return g_leftMirror;
  }


  namespace {
    bool g_leftMirrorPose  = true;
    bool g_leftReloadSwap  = true;
    // 19/11 (user: "o espelhamento EXATAMENTE igual ao MODWVR", the left guns still crooked): d3d9.vrLeftHandModwvrExact
    bool g_leftExact       = true;
  }


  void vrLeftGunPoseConfigure(bool mirrorPose, bool swapReload) {
    g_leftMirrorPose = mirrorPose;
    g_leftReloadSwap = swapReload;
    Logger::info(str::format("VR: [offhand] main gun in the left hand: its place ", mirrorPose ? "the right hand's mirrored about the controller (d3d9.vrLeftGunMirrorPose)"
      : "the right hand's copied unmirrored (d3d9.vrLeftGunMirrorPose = False)", "; reload ", swapReload ? "by the hands with the roles swapped, the RIGHT hand takes the magazine (d3d9.vrLeftGunReload)"
      : "the game's own (X) (d3d9.vrLeftGunReload = False)"));
  }


  bool vrLeftGunMirrorPose() {
    // 19/11: MODWVR's exact left hand: the gun is NOT mirrored (the same place relative to the controller as in the right hand, 0x1032C2D0)
    return g_leftMirrorPose && !g_leftExact;
  }


  void vrLeftHandExactConfigure(bool on) {
    g_leftExact = on;
    Logger::info(str::format("VR: Left hand exact (MODWVR 1.1.6 0x101E5742..0x101E5C51): ", on
      ? "a gun in the left hand sits at the controller as in the right hand (not mirrored); the left hand is the right's hold reflected across the CONTROLLER's side plane (d3d9.vrLeftHandModwvrExact)"
      : "off: the 17/11 way (the gun mirrored with d3d9.vrLeftGunMirrorPose, the hand reflected across the gun's own Z) (d3d9.vrLeftHandModwvrExact = False)"));
  }


  bool vrLeftHandExact() {
    return g_leftExact;
  }


  void vrLeftHandReflect(const VrGameRotation& gunR, const VrGameCameraPose& controller, const VrGameTransform& hold, VrGameRotation& rot, VrVector3& at, VrVector3& normal) {
    // MODWVR: n = the controller's right axis (its pose's column 0, 0x111D41B4/C0/CC) in the weapon node's frame (F0^T g0, normalised by 0x10014E61);
    // Refl = I - 2 n n^T (0x101E58F7..0x101E5A1B); hand rot = F0 Refl M Sz (0x10017EEA x3, Sz = diag(1,1,-1) 0x101C5800, orthonormalised 0x1000EF2F);
    // hand place = F0 (Refl p) (0x101E5AE8..0x101E5C51); M, p = the right hand's hold of the weapon in its frame (the marker +0xE34 / +0xE28, else Mw / pW)
    VrVector3 n = vrTranspose(gunR) * controller.right;
    float l = vrLength(n);
    n = l > 1e-5f ? n * (1.0f / l) : VrVector3 { 0.0f, 0.0f, 1.0f };
    normal = n;
    VrGameRotation refl;
    const float v[3] = { n.x, n.y, n.z };

    for (int i = 0; i < 3; i++)
      for (int j = 0; j < 3; j++)
        refl.m[i][j] = (i == j ? 1.0f : 0.0f) - 2.0f * v[i] * v[j];

    VrGameRotation sz;
    sz.m[2][2] = -1.0f;
    rot = gunR * (refl * hold.rotate * sz);
    at  = gunR * (refl * hold.translate);
  }


  bool vrLeftGunReloadSwap() {
    return g_leftReloadSwap;
  }


  namespace {
    bool g_reloadLeftHandGun = true;
  }

  void vrReloadLeftHandGunConfigure(bool on) {
    g_reloadLeftHandGun = on;
    Logger::info(on ? "VR: Left-gun reload: the RIGHT hand near the magazine well of the gun in the LEFT hand is reserved for the magazine: it takes no support on the gun "
                      "(MODWVR 0x101F5680 / 0x103BC300, flag 0x119D92D9) (d3d9.vrReloadLeftHandGun)"
                    : "VR: Left-gun reload: the right hand's support on the gun as before (d3d9.vrReloadLeftHandGun = False)");
  }

  bool vrReloadLeftHandGun() {
    return g_reloadLeftHandGun;
  }


  void vrOffhandNudgeWorld(const VrGameCameraPose& controller, VrGameRotation& rot, VrVector3& at) {
    const float d2r = 3.14159265f / 180.0f;
    const float cp = std::cos(g_leftTuneRot.x * d2r), sp = std::sin(g_leftTuneRot.x * d2r);
    const float cy = std::cos(g_leftTuneRot.y * d2r), sy = std::sin(g_leftTuneRot.y * d2r);
    const float cr = std::cos(g_leftTuneRot.z * d2r), sr = std::sin(g_leftTuneRot.z * d2r);
    VrGameRotation rx, ry, rz, fc;
    rx.m[1][1] = cp;  rx.m[1][2] = -sp; rx.m[2][1] = sp;  rx.m[2][2] = cp;
    ry.m[0][0] = cr;  ry.m[0][2] = sr;  ry.m[2][0] = -sr; ry.m[2][2] = cr;
    rz.m[0][0] = cy;  rz.m[0][1] = -sy; rz.m[1][0] = sy;  rz.m[1][1] = cy;
    const VrVector3 axes[3] = { controller.right, controller.forward, controller.up };

    for (int c = 0; c < 3; c++) {
      fc.m[0][c] = (&axes[c].x)[0];
      fc.m[1][c] = (&axes[c].x)[1];
      fc.m[2][c] = (&axes[c].x)[2];
    }

    VrGameRotation turn = fc * (rz * rx * ry) * vrTranspose(fc);
    rot = turn * rot;
    at  = at + fc * (VrVector3 { g_leftTuneOffset.x, g_leftTuneOffset.y, g_leftTuneOffset.z } * (VrGameUnitsPerMetre / 100.0f));
  }


  void vrOffhandMirrorHold(const VrGameRotation& rIn, const VrVector3& tIn, VrGameRotation& rOut, VrVector3& tOut) {
    // the gun's lateral axis: the one of its own axes most along the controller's lateral axis (x of the frame)
    uint32_t lat = 0;

    for (uint32_t k = 1; k < 3; k++) {
      if (std::fabs(rIn.m[0][k]) > std::fabs(rIn.m[0][lat]))
        lat = k;
    }

    VrGameRotation mc, mg;
    mc.m[0][0] = -1.0f;
    mg.m[lat][lat] = -1.0f;
    VrGameRotation tl = mc * rIn * mg;
    VrVector3 tlt = mc * tIn;

    // the nudge: a turn about the gun's origin in the controller's axes (pitch about right, yaw about up, roll about forward), then a move in them
    const float d2r = 3.14159265f / 180.0f;
    const float cp = std::cos(g_leftTuneRot.x * d2r), sp = std::sin(g_leftTuneRot.x * d2r);
    const float cy = std::cos(g_leftTuneRot.y * d2r), sy = std::sin(g_leftTuneRot.y * d2r);
    const float cr = std::cos(g_leftTuneRot.z * d2r), sr = std::sin(g_leftTuneRot.z * d2r);
    VrGameRotation rx, ry, rz;
    rx.m[1][1] = cp;  rx.m[1][2] = -sp; rx.m[2][1] = sp;  rx.m[2][2] = cp;
    ry.m[0][0] = cr;  ry.m[0][2] = sr;  ry.m[2][0] = -sr; ry.m[2][2] = cr;
    rz.m[0][0] = cy;  rz.m[0][1] = -sy; rz.m[1][0] = sy;  rz.m[1][1] = cy;
    rOut = rz * rx * ry * tl;
    tOut = tlt + VrVector3 { g_leftTuneOffset.x, g_leftTuneOffset.y, g_leftTuneOffset.z } * (VrGameUnitsPerMetre / 100.0f);
  }


  void vrOffhandConfigure(bool on) {
    g_on = on;
    Logger::info(str::format("VR: [offhand] MODWVR 1.1.6's dual wield (a second gun from a numbered holster) ", on ? "on" : "off (d3d9.vrDualWield = False)"));
  }


  bool vrDualWieldEnabled() {
    return g_on;
  }


  bool vrOffhandHolds(uint32_t hand) {
    return g_on && g_gun.active && g_gun.hand == hand;
  }


  bool vrOffhandDual() {
    return g_on && g_gun.active && !g_gun.melee;
  }


  void vrDualMeleeConfigure(bool on) {
    g_dualMelee = on;
    Logger::info(str::format("VR: Dual melee: a melee weapon from a numbered holster into the left hand while a weapon is out (MODWVR 1.1.6) ", on ? "on" : "off (d3d9.vrDualMelee = False)"));
  }


  bool vrOffhandMeleeBladeAt(const VrGameCameraPose& hand, VrSegment& world, const uint8_t*& form, int32_t& type) {
    if (!g_on || !g_gun.active || !g_gun.melee || !g_gun.bladeKnown)
      return false;

    VrGameRotation rot;
    VrVector3 at;
    meleeWorld(hand, rot, at);
    world.a = at + rot * g_gun.bladeBase;
    world.b = at + rot * g_gun.bladeTip;
    form = g_gun.form;
    type = g_gun.type;
    return true;
  }


  bool vrOffhandMeleeActive() {
    return g_on && g_gun.active && g_gun.melee;
  }


  void vrOffhandSetRightBlade(const VrVector3& baseInHand, const VrVector3& tipInHand) {
    if (!g_on || !g_gun.active || !g_gun.melee || g_gun.dirFromRight)
      return;

    // (forward, up, right) of the right hand: the lateral one turned over for the left hand
    VrVector3 d = tipInHand - baseInHand;
    float l = vrLength(d);

    if (!(l > 1.0f) || !std::isfinite(l))
      return;

    g_gun.dirInHand    = { d.x / l, d.y / l, -d.z / l };
    g_gun.dirFromRight = true;
    say(str::format("VR: Dual melee: '", g_gun.name, "' held as the right hand holds its blade, mirrored (", g_gun.dirInHand.x, " forward, ", g_gun.dirInHand.y, " up, ",
      g_gun.dirInHand.z, " right of the hand)"));
  }


  uint32_t vrOffhandShots() {
    return g_shots;
  }


  void vrOffhandDrop(const char* why) {
    drop(why);
  }


  bool vrOffhandNet(uint32_t& hand, uint32_t& formId, int32_t& rounds) {
    if (!g_on || !g_gun.active)
      return false;

    hand    = g_gun.hand;
    formId  = g_gun.formId;
    rounds  = g_gun.rounds;
    return true;
  }


  namespace {

    // 17/11 (user: "the pistol is held right alone and wrong as the second gun in the left hand: the hand closes round the slide"): the model's place in the world.
    // With the game's own hold of this gun known (fnvvr\\draw_grips.txt: the right hand's wrist in the weapon's frame, as the main gun is held) the gun sits in the hand's wrist
    // frame as the game holds it: the model's turn is the hold's inverse, its place the hold's inverse; the LEFT hand is the mirror of that (the wrist frames of the two hands
    // mirror as a bone pair does, R_left = S R_right D: the hold's turn, taken through the wrist's local Z flip D and the gun's own mirror about its lateral plane, its place through D).
    // Else the mesh-measured grip at the controller as before
    void keptInit() {
      if (g_gun.kTried)
        return;

      g_gun.kTried     = true;
      g_gun.keptKnown  = vrKeptGripFor(g_gun.formId, g_gun.kept);
      say(str::format("VR: [offhand] '", g_gun.name, "' in the ", g_gun.hand ? "right" : "left", " hand: ",
        g_gun.keptKnown ? "held as the game holds it (draw_grips.txt), the left hand's grip mirrored from the right's" : "no game hold known: the mesh's grip at the controller"));
    }

    // 19/11: a melee weapon's place in the hand: its grip (the model's origin) at the controller, its blade along the hand's way for it, its width up
    void meleeWorld(const VrGameCameraPose& p, VrGameRotation& rot, VrVector3& at) {
      // 19/11 (user, print 325: "a faca na mao esquerda ficou do lado errado, a pegada ainda nao esta certa"): held as the game holds a weapon in the RIGHT hand
      // (the skeleton's Weapon bone in 'Bip01 R Hand', the model's own root place under it), mirrored onto the left hand where it is drawn (its free pose at the
      // controller): the hand bones' left/right rule D = diag(1,1,-1) (as the fingers'), and the knife's own thin axis flipped so it stays a proper turn: its
      // handle in the palm, its blade and edge as the right's mirror image
      VrGameTransform handC, weaponR;
      std::string source;

      // 22/11 (user: "the melee weapons in the LEFT hand are all wrong"): the right hand's approved MODWVR hold (vr_weapon_hand), no longer the Weapon bone
      // read once from whatever the first-person model was animating then
      if (g_gun.fileKnown && vrLeftMeleeFrames(g_gun.form, g_gun.type, g_gun.modelName.c_str(), handC, weaponR, source)) {
        VrGameRotation d;
        d.m[2][2] = -1.0f;
        VrGameRotation flip;
        const float v[3] = { g_gun.mr.x, g_gun.mr.y, g_gun.mr.z };

        for (int i = 0; i < 3; i++)
          for (int j = 0; j < 3; j++)
            flip.m[i][j] = (i == j ? 1.0f : 0.0f) - 2.0f * v[i] * v[j];

        VrGameRotation rootR = weaponR.rotate * g_gun.fileRot;
        VrVector3 rootT      = weaponR.translate + weaponR.rotate * g_gun.fileAt;
        VrGameRotation leftR = d * rootR * flip;
        // 22/11: the hold is in the hand bone's units: its world scale
        VrVector3 leftT      = (d * rootT) * g_gun.handScale;
        VrGameRotation frame = vrCameraRotation(p);
        rot = frame * (handC.rotate * leftR);
        at  = p.position + frame * (handC.translate + handC.rotate * leftT);

        // 22/11 (diagnostic): logged once the blade is measured (its tip was 0 0 0 before, L2601): where the hold came from and what was used
        if (!g_gun.holdLogged && g_gun.bladeKnown) {
          g_gun.holdLogged = true;
          VrQuaternion hq = vrQuaternionFromGameRotation(weaponR.rotate);
          Logger::info(str::format("VR: Dual melee hold: '", g_gun.name, "' (type ", int(g_gun.type), ", model root '", g_gun.modelName, "'): from ", source, "; the Weapon node in the right hand (",
            weaponR.translate.x, ", ", weaponR.translate.y, ", ", weaponR.translate.z, ") u q(", hq.x, ", ", hq.y, ", ", hq.z, ", ", hq.w, "), the model's own root (", g_gun.fileAt.x, ", ",
            g_gun.fileAt.y, ", ", g_gun.fileAt.z, ") u; mirrored: yes (the hand bones' D = diag(1,1,-1), the blade's thin axis (", g_gun.mr.x, " ", g_gun.mr.y, " ", g_gun.mr.z,
            ") flipped); the left hand at its free pose, its world scale ", g_gun.handScale));
          VrVector3 tip = vrTranspose(frame) * (rot * g_gun.bladeTip);
          VrVector3 grip = vrTranspose(frame) * (at - p.position);
          say(str::format("VR: Dual melee: '", g_gun.name, "' held as the game holds it in the right hand, mirrored onto the left: its grip ", grip.x / VrGameUnitsPerMetre * 100.0f, " ",
            grip.y / VrGameUnitsPerMetre * 100.0f, " ", grip.z / VrGameUnitsPerMetre * 100.0f, " cm (forward up right of the controller), its tip ", tip.x / VrGameUnitsPerMetre * 100.0f, " ",
            tip.y / VrGameUnitsPerMetre * 100.0f, " ", tip.z / VrGameUnitsPerMetre * 100.0f, " cm from the grip; the Weapon bone ", rootT.x, " ", rootT.y, " ", rootT.z,
            " units in the right hand"));
        }

        return;
      }

      // 22/11 (diagnostic): the model is in the hand but no hold was found for it: held by the blade's way only, its grip at the controller's centre
      if (g_gun.fileKnown && !g_gun.fallbackLogged) {
        g_gun.fallbackLogged = true;
        Logger::info(str::format("VR: Dual melee hold: '", g_gun.name, "' has NO hold for the left hand (d3d9.vrMeleeGripModwvr off and the Weapon bone not read): its grip at the controller's centre, "
          "the blade along ", g_gun.dirInHand.x, " forward ", g_gun.dirInHand.y, " up ", g_gun.dirInHand.z, " right (", g_gun.dirFromRight ? "the right hand's blade mirrored" : "30 degrees up",
          "), not mirrored from the right hand's hold"));
      }

      const VrVector3& d = g_gun.dirInHand;
      VrVector3 f = p.forward * d.x + p.up * d.y + p.right * d.z;
      f = f * (1.0f / std::max(vrLength(f), 1e-6f));
      VrVector3 w = p.up - f * dot3(p.up, f);

      if (vrLength(w) < 0.2f)
        w = p.forward - f * dot3(p.forward, f);

      w = w * (1.0f / std::max(vrLength(w), 1e-6f));
      VrVector3 s = cross3(f, w);
      const float mf[3] = { g_gun.mf.x, g_gun.mf.y, g_gun.mf.z };
      const float mu[3] = { g_gun.mu.x, g_gun.mu.y, g_gun.mu.z };
      const float mr[3] = { g_gun.mr.x, g_gun.mr.y, g_gun.mr.z };

      for (int c = 0; c < 3; c++) {
        VrVector3 col = f * mf[c] + w * mu[c] + s * mr[c];
        rot.m[0][c] = col.x;
        rot.m[1][c] = col.y;
        rot.m[2][c] = col.z;
      }

      at = p.position;
    }

    void modelWorld(VrGameRotation& rot, VrVector3& at) {
      const VrGameCameraPose& pose = g_gun.pose;

      if (g_gun.melee) {
        meleeWorld(pose, rot, at);
        return;
      }

      keptInit();

      if (g_gun.keptKnown && g_gun.hand == 0 && g_leftMirror) {
        // 17/11 (user: "do EXACTLY what MODWVR does"; MODWVR 1.1.6 fn 0x1032C2D0 / 0x100D95E0, modwvr-INDICE.md): a gun in the LEFT hand is at the left controller with the SAME pose relative to it as in
        // the right hand (barrel along the controller's forward, up along its up, its origin at the controller; nothing mirrored), the same frame, no bone read. The HAND is what is mirrored: it is
        // put on the gun (vrOffhandLeftHandTarget)
        const VrGameCameraPose& p = g_gun.pose;
        const VrVector3 axes[3] = {
          p.right * g_gun.mr.x + p.forward * g_gun.mf.x + p.up * g_gun.mu.x,
          p.right * g_gun.mr.y + p.forward * g_gun.mf.y + p.up * g_gun.mu.y,
          p.right * g_gun.mr.z + p.forward * g_gun.mf.z + p.up * g_gun.mu.z };

        for (int c = 0; c < 3; c++) {
          rot.m[0][c] = axes[c].x;
          rot.m[1][c] = axes[c].y;
          rot.m[2][c] = axes[c].z;
        }

        at = p.position;
        return;
      }

      if (g_gun.hand == 0 && !g_gun.tLogged) {
        g_gun.tLogged = true;
        say(str::format("VR: [offhand] left-hand gun NOT placed as MODWVR does for '", g_gun.name, "': ", !g_leftMirror ? "d3d9.vrLeftGunMirror = False" : "no game hold known for this gun (draw_grips.txt has none)", "; falling back to ", g_gun.keptKnown && g_gun.wristKnown ? "the wrist-target hold with the bone-pair mirror" : "the mesh's grip at the controller"));
      }

      if (g_gun.keptKnown && g_gun.wristKnown) {
        VrGameRotation relR = vrTranspose(g_gun.kept.rotate);
        VrVector3 relT = (relR * g_gun.kept.translate) * -1.0f;

        if (g_gun.hand == 0) {
          const float lateral[3] = { g_gun.mr.x, g_gun.mr.y, g_gun.mr.z };
          VrGameRotation mirror, flip;

          for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++)
              mirror.m[i][j] = (i == j ? 1.0f : 0.0f) - 2.0f * lateral[i] * lateral[j];
          }

          flip.m[2][2] = -1.0f;
          relR = flip * relR * mirror;
          relT = flip * relT;
        }

        rot = g_gun.wrist.rotate * relR;
        at  = g_gun.wrist.translate + g_gun.wrist.rotate * relT;
        return;
      }

      VrVector3 gripAt = pose.right * g_gun.grip.x + pose.forward * g_gun.grip.y + pose.up * g_gun.grip.z;
      const VrVector3 axes[3] = {
        pose.right * g_gun.mr.x + pose.forward * g_gun.mf.x + pose.up * g_gun.mu.x,
        pose.right * g_gun.mr.y + pose.forward * g_gun.mf.y + pose.up * g_gun.mu.y,
        pose.right * g_gun.mr.z + pose.forward * g_gun.mf.z + pose.up * g_gun.mu.z };

      for (int c = 0; c < 3; c++) {
        rot.m[0][c] = axes[c].x;
        rot.m[1][c] = axes[c].y;
        rot.m[2][c] = axes[c].z;
      }

      at = pose.position - gripAt;
    }

  }


  bool vrOffhandLeftHandTarget(VrGameTransform& target) {
    if (!g_on || !g_gun.active || !g_gun.poseKnown || g_gun.hand != 0 || !g_leftMirror)
      return false;

    keptInit();

    if (!g_gun.keptKnown)
      return false;

    VrGameRotation gunR;
    VrVector3 gunAt;
    modelWorld(gunR, gunAt);

    // the game's right hand bone in the weapon's frame (the kept hold), mirrored across the weapon's lateral plane (z of its standard frame: x barrel, y up, z right) and the bone's local Z flip:
    // R_left = Z R_right Z, t_left = Z t_right (the pair FreeHandPose / vrMirrorHandPose is made as)
    VrGameRotation z;
    z.m[2][2] = -1.0f;
    VrGameRotation handR = z * g_gun.kept.rotate * z;
    VrVector3 handT = { g_gun.kept.translate.x, g_gun.kept.translate.y, -g_gun.kept.translate.z };
    target.rotate    = gunR * handR;
    target.translate = gunAt + gunR * handT;

    // 19/11: MODWVR's exact rule: reflected across the CONTROLLER's side plane (not the gun's own Z: the meshes are not all made with Z to the side)
    if (g_leftExact) {
      VrVector3 n, at;
      VrGameRotation rot;
      vrLeftHandReflect(gunR, g_gun.pose, g_gun.kept, rot, at, n);
      static uint32_t exactLogged = 0;

      if (exactLogged != g_gun.formId) {
        exactLogged = g_gun.formId;
        say(str::format("VR: Left hand exact: second gun '", g_gun.name, "': the controller's side axis in the gun's frame (", n.x, " ", n.y, " ", n.z, "); the hand ",
          vrRotationAngle(target.rotate, rot) * 57.29578f, " degrees and ", vrLength(gunAt + at - target.translate) / VrGameUnitsPerMetre * 100.0f, " cm from the 17/11 hand; hold ",
          g_gun.kept.translate.x / VrGameUnitsPerMetre * 100.0f, " ", g_gun.kept.translate.y / VrGameUnitsPerMetre * 100.0f, " ", g_gun.kept.translate.z / VrGameUnitsPerMetre * 100.0f, " cm"));
      }

      handT = vrTranspose(gunR) * at;
      target.rotate    = rot;
      target.translate = gunAt + at;
    }
    vrOffhandNudgeWorld(g_gun.pose, target.rotate, target.translate);

    static bool said = false;

    if (!said) {
      said = true;
      auto cm = [] (float v) { return int32_t(v / VrGameUnitsPerMetre * 100.0f); };
      say(str::format("VR: [offhand] the left hand put on the second gun as MODWVR puts it (the gun at the controller as in the right hand, the hand mirrored onto it): the right hand's hold in the gun's frame ",
        cm(g_gun.kept.translate.x), " ", cm(g_gun.kept.translate.y), " ", cm(g_gun.kept.translate.z), " cm, the left's ", cm(handT.x), " ", cm(handT.y), " ", cm(handT.z), " cm (forward up right of the gun's node)"));
    }

    return true;
  }


  bool vrOffhandShare(uint32_t& hand, uint32_t& formId, int32_t& rounds, VrGameRotation& rot, VrVector3& at) {
    if (!g_on || !g_gun.active || !g_gun.poseKnown || !g_gun.node || !g_gun.gripKnown)
      return false;

    modelWorld(rot, at);
    hand    = g_gun.hand;
    formId  = g_gun.formId;
    rounds  = g_gun.rounds;
    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
  }


  namespace {

    // The other players' second guns: one model copy each, in the world's scene graph
    struct RemoteGun {
      uintptr_t actor  = 0;
      uint32_t  slotId = 0;
      uint32_t  form   = 0;
      void*     node   = nullptr;
      bool      failed = false;
      bool      shown  = false;
      uint32_t  frames = 0;
    };

    RemoteGun g_remote[12];

    RemoteGun* remoteSlot(uintptr_t actor, uint32_t slotId) {
      for (RemoteGun& g : g_remote) {
        if (g.actor == actor && g.slotId == slotId)
          return &g;
      }

      for (RemoteGun& g : g_remote) {
        if (!g.actor) {
          g.actor  = actor;
          g.slotId = slotId;
          return &g;
        }
      }

      return nullptr;
    }

    void remoteFree(RemoteGun& g) {
      if (g.node) {
        if (void* p = field<void*>(g.node, 0x18)) {
          void** vt = field<void**>(p, 0);

          if (readable(vt, sizeof(void*) * 64))
            reinterpret_cast<DetachFn>(vt[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, g.node);
        }

        vrNodeAssign(&g.node, nullptr);
      }

      g.shown = false;
    }

  }


  namespace {

    // A model copy in the world's scene graph put where \p rot / \p at say, for the other players' characters: slot 0 his second gun (the model of the weapon
    // form \p formId), the others the props of his hands (\p explicitPath: the model's path; \p formId then a key that tells one model from another)
    void remotePlaceImpl(uintptr_t actor, uint32_t slotId, uint32_t formId, const char* explicitPath, uint32_t part, uint32_t hand, const VrGameRotation& rot, const VrVector3& at,
        const char* label) {
    RemoteGun* slot = actor ? remoteSlot(actor, slotId) : nullptr;

    if (!g_on || !slot || !formId)
      return;

    RemoteGun& g = *slot;

    if (g.form != formId) {
      remoteFree(g);
      g.form   = formId;
      g.failed = false;
    }

    if (g.failed)
      return;

    auto* graph = *reinterpret_cast<uint8_t* const*>(VrGame::WorldSceneGraph);

    if (!graph)
      return;

    if (!g.node) {
      const char* modelPath = explicitPath;

      if (!modelPath) {
        static const bool lookup = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
        auto* weapon = lookup ? static_cast<uint8_t*>(reinterpret_cast<void* (__cdecl*)(uint32_t)>(VrGame::FormById)(formId)) : nullptr;

        if (!weapon || !readable(weapon, VrGame::WeaponModelPath + sizeof(void*)) || field<uint8_t>(weapon, VrGame::FormType) != VrGame::FormTypeWeapon) {
          g.failed = true;
          Logger::info(str::format("VR: [offhand] his second gun (form ", std::hex, formId, std::dec, ") is not a weapon here: not drawn (is his plugin list ours?)"));
          return;
        }

        modelPath = field<const char*>(weapon, VrGame::WeaponModelPath);
      }

      if (!modelPath || !readable(modelPath, 4)) {
        g.failed = true;
        return;
      }

      std::string path = modelPath;
      std::string lower = path;
      std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

      if (lower.rfind("meshes\\", 0) != 0)
        path = "Meshes\\" + path;

      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, path.c_str(), 0, 1, 0, 0, 0) : nullptr;
      void* copy = nullptr;

      // A part of the model only (a magazine): the node of the model whose name's hash (16 bits) is \p part
      void* source = cached;

      if (cached && part) {
        void* found = nullptr;

        vrVisitGameObjects(reinterpret_cast<uintptr_t>(cached), 24, [&found, part] (uintptr_t object, uint32_t depth) {
          if (found || !depth)
            return;

          const char* name = field<const char*>(reinterpret_cast<void*>(object), VrGame::ObjectName);

          if (name && readable(name, 2) && (vrBoneNameHash(name) & 0xFFFFu) == part)
            found = reinterpret_cast<void*>(object);
        });

        if (found)
          source = found;
        else
          Logger::info(str::format("VR: [offhand] ", label, ": no part of '", path, "' has the name hash ", std::hex, part, std::dec, ": the whole model is drawn"));
      }

      if (source) {
        alignas(4) uint8_t process[VrGame::CloningProcessSize];
        reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
        copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(source, process);
        reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      }

      if (!copy) {
        g.failed = true;
        Logger::info(str::format("VR: [offhand] ", label, "'s model (", path, ") could not be made: not drawn"));
        return;
      }

      vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 24, [] (uintptr_t object, uint32_t) {
        *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;
      });

      vrNodeAssign(&g.node, copy);
      Logger::info(str::format("VR: [offhand] ", label, " (key ", std::hex, formId, std::dec, ", '", path, "') drawn on his ", hand ? "right" : "left", " hand (a copy of the model in the world)"));
    }

    if (field<void*>(g.node, 0x18) != graph) {
      if (void* p = field<void*>(g.node, 0x18)) {
        void** vt = field<void**>(p, 0);

        if (readable(vt, sizeof(void*) * 64))
          reinterpret_cast<DetachFn>(vt[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, g.node);
      }

      reinterpret_cast<AttachFn>(field<void**>(graph, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(graph, g.node, 1);

      if (field<void*>(g.node, 0x18) != graph)
        return;
    }

    // In the graph's own frame (the world's), through its parent's world transform
    Transform gw = worldOf(graph);
    float gs = std::fabs(gw.scale) > 1e-4f ? gw.scale : 1.0f;
    VrVector3 d = at - gw.p;
    Transform t;

    for (int r = 0; r < 3; r++) {
      for (int c = 0; c < 3; c++)
        t.r[r][c] = gw.r[0][r] * rot.m[0][c] + gw.r[1][r] * rot.m[1][c] + gw.r[2][r] * rot.m[2][c];
    }

    t.p     = { (gw.r[0][0] * d.x + gw.r[1][0] * d.y + gw.r[2][0] * d.z) / gs, (gw.r[0][1] * d.x + gw.r[1][1] * d.y + gw.r[2][1] * d.z) / gs,
                (gw.r[0][2] * d.x + gw.r[1][2] * d.y + gw.r[2][2] * d.z) / gs };
    t.scale = 1.0f / gs;
    field<Transform>(g.node, VrGame::ObjectLocalRotation) = t;
    field<uint32_t>(g.node, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
    uint8_t update[VrGame::UpdateDataSize + 12] = { };
    reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(g.node, nullptr, update);
    g.shown = true;
    g.frames++;

    if (g.frames == 1 || g.frames % 900 == 0)
      Logger::info(str::format("VR: [offhand] ", label, " drawn ", g.frames, " frame(s) so far (his ", hand ? "right" : "left", " hand's frame)"));
    }

  }


  void vrOffhandRemotePlace(uintptr_t actor, uint32_t formId, uint32_t hand, const VrGameRotation& rot, const VrVector3& at) {
    if (formId)
      remotePlaceImpl(actor, 0, formId, nullptr, 0, hand, rot, at, "his second gun");
  }


  void vrPropRemotePlace(uintptr_t actor, uint32_t kind, const char* path, uint32_t part, uint32_t hand, const VrGameRotation& rot, const VrVector3& at, const char* label) {
    if (kind && path && path[0])
      remotePlaceImpl(actor, 1 + kind, uint32_t((std::hash<std::string>()(path) & 0x7FFFFFFFu) | 1u) ^ part, path, part, hand, rot, at, label);
  }


  void vrOffhandRemoteHide() {
    for (RemoteGun& g : g_remote) {
      if (g.node && g.shown) {
        if (readable(g.node, VrGame::ObjectFlags + 4))
          field<uint32_t>(g.node, VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;

        g.shown = false;
      }
    }
  }


  bool vrOffhandSticky() {
    return g_on && g_gun.active && g_gun.sticky;
  }


  bool vrOffhandBegin(uint32_t hand, int32_t slot, const uint8_t* form, uint32_t count, const std::string& name, bool mainOut, int32_t mainHolder,
      const uint8_t* mainForm, std::string& why, bool sticky) {
    // 19/11 (the wheel's weapon in each hand): a sticky one needs no weapon out in the other hand, only not the main one in this hand
    if (sticky && g_on && !g_gun.active && hand <= 1 && form && !(mainOut && mainHolder >= 0 && uint32_t(mainHolder) == hand)) {
      bool began = vrOffhandBegin(hand, slot, form, count, name, true, hand ? 0 : 1, mainOut ? mainForm : nullptr, why, false);

      if (began) {
        g_gun.sticky = true;
        say(str::format("VR: Wheel: '", name, "' stays in the ", hand ? "right" : "left", " hand with the grip open (sticky); squeeze the grip at a holster to put it back"));
      }

      return began;
    }

    if (!g_on) {
      why = "dual wield is off";
      return false;
    }

    if (g_gun.active) {
      why = "a second gun is out already";
      return false;
    }

    // MODWVR 0x103422c0: the main weapon out in the OTHER hand
    if (hand > 1 || !form || !mainOut || mainHolder < 0 || uint32_t(mainHolder) == hand) {
      why = "no weapon is out in the other hand";
      return false;
    }

    uint8_t type = field<uint8_t>(const_cast<uint8_t*>(form), VrGame::WeaponAnimationType);

    // 19/11: a melee weapon in the left hand (d3d9.vrDualMelee)
    if (type >= MeleeFirst && type <= MeleeLast && g_dualMelee && hand == 0) {
      if (form == mainForm && count < 2) {
        why = "it is the weapon in the other hand and the inventory holds only one";
        return false;
      }

      const char* model = field<const char*>(const_cast<uint8_t*>(form), VrGame::WeaponModelPath);

      if (!readable(model, 4) || !model[0]) {
        why = "the weapon has no model to hold";
        return false;
      }

      Gun gun;
      gun.active    = true;
      gun.melee     = true;
      gun.type      = type;
      gun.hand      = hand;
      gun.slot      = slot;
      gun.form      = form;
      gun.formId    = field<uint32_t>(const_cast<uint8_t*>(form), VrGame::FormId);
      gun.name      = name;
      gun.kTried    = true;
      gun.keptKnown = false;
      g_gun = gun;
      g_gun.beganAt = GetTickCount64();
      Logger::info(str::format("VR: Dual melee: the left hand draws '", name, "' (type ", int(type), type == 1 ? ", one-handed" : ", two-handed", ") from holster ", slot + 1,
        " - it strikes at contact (MODWVR 1.1.6), cuts, stabs and sticks in as the right hand's; its damage ", field<uint16_t>(const_cast<uint8_t*>(form), 0xA0)));
      return true;
    }

    if (type < TypeFirst || type > TypeLast) {
      why = type == 1 || type == 2 ? (!g_dualMelee ? "a melee weapon as the second weapon is off (d3d9.vrDualMelee = False)" : "a melee weapon is a second weapon only in the LEFT hand")
        : "only guns (types 3 to 9) and melee weapons (1, 2) are second weapons";
      return false;
    }

    // The same weapon twice needs two of it
    if (form == mainForm && count < 2) {
      why = "it is the weapon in the other hand and the inventory holds only one";
      return false;
    }

    // 16/11 (review A7): the Titan Drop Marker and the Vertibird flare are shot to call something (their shot is the call): never a second gun
    if (vrWeaponIsTitanMarkerOrFlare(form)) {
      why = "the Titan marker and the Vertibird flare are not second guns (their shot calls BT / the Vertibird)";
      return false;
    }

    const char* model = field<const char*>(const_cast<uint8_t*>(form), VrGame::WeaponModelPath);

    if (!readable(model, 4) || !model[0]) {
      why = "the weapon has no model to hold";
      return false;
    }

    uint8_t* ammo = reinterpret_cast<GetAmmoFn>(VrGame::AmmoFormGetAmmo)(const_cast<uint8_t*>(form) + VrGame::WeaponAmmoForm, nullptr);

    if (ammo && field<uint8_t>(ammo, VrGame::FormType) != VrGame::FormTypeAmmo)
      ammo = nullptr;

    Gun gun;
    gun.active    = true;
    gun.hand      = hand;
    gun.slot      = slot;
    gun.form      = form;
    gun.formId    = field<uint32_t>(const_cast<uint8_t*>(form), VrGame::FormId);
    gun.ammo      = ammo;
    gun.name      = name;
    gun.clip      = std::max<int32_t>(field<uint8_t>(const_cast<uint8_t*>(form), VrGame::WeaponClipRounds), 1);
    int32_t held  = ammo ? carried(ammo) : 0;

    // 16/11 (review S4): the same ammunition as the main gun: what its clip holds is carried too (the clip is a view on the inventory) and is not for this one
    int32_t shared = 0;

    if (ammo && VrGameAmmo::available() && VrGameAmmo::current() == ammo) {
      shared = std::max(vrPlayerClipRounds(), 0);
      held   = std::max(held - shared, 0);
    }
    gun.rounds    = std::min(gun.clip, held);
    gun.automatic = (field<uint8_t>(const_cast<uint8_t*>(form), VrGame::WeaponFlags) & VrGame::WeaponFlagAutomatic) != 0;

    float rate = field<float>(const_cast<uint8_t*>(form), WeaponRate);

    if (rate > 0.5f && rate < 30.0f)
      gun.intervalMs = uint64_t(std::clamp(1000.0f / rate, float(LeastMs), float(MostMs)));
    else
      gun.intervalMs = DefaultMs;

    g_gun = gun;
    g_gun.beganAt = GetTickCount64();
    Logger::info(str::format("VR: [offhand] the ", hand ? "right" : "left", " hand draws a SECOND gun: '", name, "' (type ", int(type), ", ", gun.automatic ? "automatic" : "semi-automatic",
      ") from holster ", slot + 1, " - ", gun.rounds, " of ", gun.clip, " rounds (", held, " carried", shared ? str::format(", ", shared, " more are in the main gun's clip: same ammunition") : std::string(), "), a shot every ", gun.intervalMs, " ms at most; the spread of both x",
      DualSpread));
    return true;
  }


  VrOffhandOutput vrOffhandUpdate(const VrOffhandInput& in) {
    VrOffhandOutput out;

    // 17/11: each hand's wrist target in its controller's frame, kept every frame the two are known
    for (uint32_t k = 0; k < 2; k++) {
      if (!in.tracked[k] || !in.wristKnown[k])
        continue;

      const VrGameCameraPose& c = in.hand[k];
      VrGameRotation f;

      for (int r = 0; r < 3; r++) {
        const float a[3] = { c.right.x, c.forward.x, c.up.x };
        const float b[3] = { c.right.y, c.forward.y, c.up.y };
        const float d[3] = { c.right.z, c.forward.z, c.up.z };
        f.m[0][r] = a[r]; f.m[1][r] = b[r]; f.m[2][r] = d[r];
      }

      VrGameRotation fT = vrTranspose(f);
      g_wristRel[k].rot   = fT * in.wrist[k].rotate;
      g_wristRel[k].at    = fT * (in.wrist[k].translate - c.position);
      g_wristRel[k].known = true;
    }

    if (!g_on || !g_gun.active)
      return out;

    uint32_t h = g_gun.hand;

    if (!in.active || in.menu) {
      drop(in.menu ? "put away (a menu came up)" : "let go (not in the world)");
      return out;
    }

    if (!player()) {
      drop("let go (no player)");
      return out;
    }

    // 16/11 (review S2): the game's Fire does not look at the player's state: a downed (co-op) or dying / dead player holds no second gun
    if (vrPlayerDeadNow() || vrNetOwnDowned()) {
      drop("goes back on its holster (the player is down or dead)");
      return out;
    }

    g_gun.frames++;

    // 19/11: sticky (the wheel's): put back only by the grip squeezed at a holster; the main weapon's coming and going does not matter (but never in this hand)
    if (g_gun.sticky) {
      if (in.putAway[h]) {
        drop("put back in its holster (sticky: the grip squeezed at a holster)");
        return out;
      }

      if (in.mainOut && in.mainHolder >= 0 && uint32_t(in.mainHolder) == h) {
        drop("goes back on its holster (the main weapon is in this hand now)");
        return out;
      }
    }

    // MODWVR 0x10343f40: the hand's grip value under 0.3 (the pad's [+0x18 + 4 * hand]) sends the gun back; NO latch (the main weapon needs its grip too)
    if (!g_gun.sticky && (!in.tracked[h] || !in.grip[h])) {
      say(str::format("VR: [offhand] the ", h ? "right" : "left", " hand's grip is ", in.tracked[h] ? "open" : "not tracked", " ", g_gun.frames, " frame(s) / ",
        GetTickCount64() - g_gun.beganAt, " ms after the draw (MODWVR holds it only while the grip is closed: under 0.3 it goes back)"));
      drop("goes back on its holster (its grip let go)");
      return out;
    }

    // The main weapon gone (let go, put away): MODWVR hands the main role over; here the second gun goes back with it
    // 19/11 (user: "choosing on the RIGHT wheel with a second weapon in the left, keep the left"): a weapon swap in the right takes the main one away a
    // moment (put away, the new one drawn): the second weapon waits 2.5 s for one to be out again before it goes back
    if (!g_gun.sticky && (!in.mainOut || in.mainHolder < 0 || uint32_t(in.mainHolder) == h)) {
      if (uint32_t(in.mainHolder) != h && (g_gun.mainGoneAt == 0 || in.now - g_gun.mainGoneAt < 2500)) {
        if (g_gun.mainGoneAt == 0) {
          g_gun.mainGoneAt = in.now;
          say("VR: Wheel: the right hand's weapon is away (a swap?): the second weapon waits 2.5 s for one to be out again");
        }
      } else {
        drop("goes back on its holster (the other hand's weapon is not out any more)");
        return out;
      }
    } else if (g_gun.mainGoneAt && !g_gun.sticky) {
      say(str::format("VR: Wheel: a weapon is out in the right hand again after ", in.now - g_gun.mainGoneAt, " ms: the left hand keeps its second weapon"));
      g_gun.mainGoneAt = 0;
    }

    g_gun.pose       = in.hand[h];
    g_gun.poseKnown  = true;
    g_gun.wristKnown = in.wristKnown[h];
    g_gun.wrist      = in.wrist[h];
    g_gun.otherKnown = in.tracked[1 - h] && in.wristKnown[1 - h];
    g_gun.otherPose  = in.hand[1 - h];
    g_gun.otherWrist = in.wrist[1 - h];

    // 19/11: a melee weapon has no shots (its blade hits at contact)
    if (g_gun.melee)
      return out;

    bool pulled = in.trigger[h];
    bool rise   = pulled && !g_gun.triggerWas;
    g_gun.triggerWas = pulled;

    if (!pulled)
      g_gun.clickLogged = false;

    bool want = g_gun.automatic ? pulled : rise;

    if (!want)
      return out;

    if (g_gun.rounds <= 0) {
      if (rise) {
        out.pulse[h]    = 0.2f;
        out.pulseSec[h] = 0.02f;

        if (!g_gun.clickLogged) {
          g_gun.clickLogged = true;
          say("VR: [offhand] the second gun is empty: click (put it back and draw it again to reload)");
        }
      }

      return out;
    }

    if (in.now - g_gun.lastShot < g_gun.intervalMs)
      return out;

    // The game fires the weapon: TESObjectWEAP::Fire(player), the projectile hook puts it at the muzzle
    uint8_t* actor = player();
    g_shotPending = true;
    g_shotMade    = false;
    g_shotWeapon  = g_gun.form;
    {
      // 08/12 (crash0812b): Fire adds Havok bodies (shell casing, projectile); never while the AI thread steps Havok
      VrHavokFireLock havokLock("the second gun");
      reinterpret_cast<WeaponFireFn>(VrGame::WeaponFire)(const_cast<uint8_t*>(g_gun.form), nullptr, actor);
    }
    g_shotPending = false;

    if (!g_shotMade) {
      say("VR: [offhand] the game did not fire the second gun");
      return out;
    }

    g_gun.lastShot = in.now;
    g_gun.rounds--;
    g_shots++;

    // One round of the ammunition is taken from the inventory (MODWVR: player.removeitem <ammo> 1 1)
    if (g_gun.ammo) {
      if (!g_removeTried) {
        g_removeTried = true;
        g_removeScript = vrNvseCompile("ref rAmmo\nBegin Function { rAmmo }\nPlayer.RemoveItem rAmmo 1 1\nEnd\n");

        if (!g_removeScript)
          Logger::warn("VR: [offhand] the script that takes one round did not compile: the second gun's rounds stay in the inventory");
      }

      if (g_removeScript)
        vrNvseRun(g_removeScript, g_gun.ammo);
    }

    out.pulse[h]    = 0.55f;
    out.pulseSec[h] = 0.03f;
    say(str::format("VR: [offhand] the second gun fired ('", g_gun.name, "'): ", g_gun.rounds, " of ", g_gun.clip, " rounds left"));
    return out;
  }


  bool vrOffhandConsumeShot(const void* weapon, float& x, float& y, float& z, float& heading, float& pitch, float& spreadHeading, float& spreadPitch) {
    if (!g_on || !g_gun.active || !g_shotPending || weapon != g_shotWeapon || !g_gun.poseKnown)
      return false;

    VrVector3 from = g_gun.muzzleKnown ? g_gun.muzzle : g_gun.pose.position + g_gun.pose.forward * (MuzzleAhead * VrGameUnitsPerMetre);

    // The barrel's way: the model's forward axis as it is placed (the hold of the game's may tilt it from the controller's forward)
    VrVector3 way = g_gun.pose.forward;

    if (g_gun.node && g_gun.gripKnown) {
      VrGameRotation worldR;
      VrVector3 worldAt;
      modelWorld(worldR, worldAt);
      VrVector3 f = worldR * VrVector3 { g_gun.mf.x, g_gun.mf.y, g_gun.mf.z };
      float length = vrLength(f);

      if (std::isfinite(length) && length > 0.5f)
        way = f * (1.0f / length);
    }

    VrHeadAngles aim = vrComputeAimAngles(way);

    x = from.x;
    y = from.y;
    z = from.z;
    heading = aim.yaw;
    pitch   = aim.pitch;
    spreadHeading *= DualSpread;
    spreadPitch   *= DualSpread;
    g_shotMade   = true;
    g_everShot   = true;
    g_lastShotAt = std::chrono::steady_clock::now();
    return true;
  }


  uint8_t* vrOffhandMuzzleNode() {
    return g_on && g_gun.active && g_gun.muzzleNode ? static_cast<uint8_t*>(g_gun.muzzleNode) : nullptr;
  }


  bool vrOffhandMuzzleKnown() {
    return g_on && g_gun.active && g_gun.muzzleKnown;
  }


  float vrOffhandSinceShot() {
    return g_everShot ? std::chrono::duration<float>(std::chrono::steady_clock::now() - g_lastShotAt).count() : 1e9f;
  }


  void vrSecondGunReloadConfigure(bool on) {
    g_secondReload = on;
    Logger::info(on ? "VR: Second-gun reload: the wheel's gun in the LEFT hand is reloaded by the RIGHT hand as the main gun in the left (its trigger at the well takes the magazine out, "
                      "at the pouch a new one, pushed into the well; an empty chamber racked by its rack part) (d3d9.vrSecondGunReload)"
                    : "VR: Second-gun reload: off: the second gun is refilled only by putting it back and drawing it again (d3d9.vrSecondGunReload = False)");
  }


  bool vrSecondGunReloadEnabled() {
    return g_secondReload;
  }


  namespace {

    VrGameRotation rotationOf(const Transform& t) {
      VrGameRotation r;

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          r.m[i][j] = t.r[i][j];

      return r;
    }

    // The main gun's clip, when it takes the same ammunition (its rounds are not this gun's), as vrOffhandBegin counts it
    int32_t sharedMain(const uint8_t* ammo) {
      return ammo && VrGameAmmo::available() && VrGameAmmo::current() == ammo ? std::max(vrPlayerClipRounds(), 0) : 0;
    }

    // A magazine let go of with no fallen one to make: its rounds taken out of the inventory (VrManualReload::loseRounds's script)
    void* g_loseScript = nullptr;
    bool  g_loseTried  = false;

    bool loseRounds(const uint8_t* ammo, int32_t rounds) {
      if (!ammo || rounds <= 0)
        return true;

      if (!g_loseTried) {
        g_loseTried  = true;
        g_loseScript = vrNvseCompile("ref rAmmo\nfloat fCount\nfloat fB\nfloat fC\nshort iCount\n"
          "Begin Function { rAmmo, fCount, fB, fC }\nset iCount to fCount\nplayer.RemoveItem rAmmo iCount 1\nEnd\n");
      }

      return g_loseScript && vrNvseRunRefNumbers(g_loseScript, const_cast<uint8_t*>(ammo), float(rounds), 0.0f, 0.0f);
    }

    // 22/11: the second gun's magazine and rack parts (as the main gun's: vrFindWeaponPart), measured once its model's world and bounds are made
    void findReloadParts() {
      g_gun.partsTried = true;
      auto* model = static_cast<uint8_t*>(g_gun.node);
      g_gun.magNode  = vrFindWeaponPart(model, VrWeaponPartKind::Magazine);
      g_gun.rackNode = vrFindWeaponPart(model, VrWeaponPartKind::Rack);

      Transform r = worldOf(g_gun.node);
      float rs = std::fabs(r.scale) > 1e-4f ? r.scale : 1.0f;
      auto inFrame = [] (const Transform& f, float scale, const VrVector3& w) {
        VrVector3 d = w - f.p;
        return VrVector3 { (f.r[0][0] * d.x + f.r[1][0] * d.y + f.r[2][0] * d.z) / scale, (f.r[0][1] * d.x + f.r[1][1] * d.y + f.r[2][1] * d.z) / scale,
                           (f.r[0][2] * d.x + f.r[1][2] * d.y + f.r[2][2] * d.z) / scale };
      };
      auto boundOf = [] (void* node, VrVector3& centre, float& radius) {
        const float* b = field<const float*>(node, VrGame::ObjectWorldBound);

        if (!readable(b, 16) || !(b[3] > 0.0f))
          return false;

        centre = { b[0], b[1], b[2] };
        radius = b[3];
        return true;
      };

      VrVector3 c = { };
      float radius = 0.0f;

      if (g_gun.magNode && !boundOf(g_gun.magNode, c, radius))
        g_gun.magNode = nullptr;

      const char* how = "";

      if (g_gun.magNode) {
        g_gun.magCentre = inFrame(r, rs, c);
        g_gun.magRadius = radius / rs / VrGameUnitsPerMetre;
        Transform n = worldOf(g_gun.magNode);
        g_gun.magInNode = inFrame(n, std::fabs(n.scale) > 1e-4f ? n.scale : 1.0f, c);
        g_gun.magLocal  = field<Transform>(g_gun.magNode, VrGame::ObjectLocalRotation);

        // The way out: from the barrel's line (the muzzle node along the model's forward) to the magazine's centre; else the model's down
        VrVector3 muzzle = g_gun.muzzleNode ? inFrame(r, rs, worldOf(g_gun.muzzleNode).p) : VrVector3 { };
        VrVector3 off = g_gun.magCentre - muzzle;
        VrVector3 across = off - g_gun.mf * dot3(off, g_gun.mf);
        float l = vrLength(across);

        if (l > 1.0f && std::isfinite(l)) {
          g_gun.magAxis = across * (1.0f / l);
          how = "from the barrel's line to its centre";
        } else {
          g_gun.magAxis = g_gun.mu * -1.0f;
          how = "the model's down (its centre on the barrel's line)";
        }
      }

      if (g_gun.rackNode && boundOf(g_gun.rackNode, c, radius)) {
        g_gun.rackCentre = inFrame(r, rs, c);
        g_gun.rackRadius = radius / rs / VrGameUnitsPerMetre;
        g_gun.rackLocal  = field<Transform>(g_gun.rackNode, VrGame::ObjectLocalRotation);
      } else {
        g_gun.rackNode = nullptr;
      }

      auto nameOf = [] (void* node) {
        const char* name = node ? field<const char*>(node, VrGame::ObjectName) : nullptr;
        return name && readable(name, 2) ? std::string(name, strnlen(name, 64)) : std::string("none");
      };
      constexpr float Cm = 100.0f / VrGameUnitsPerMetre;
      sayReload(str::format("VR: Second-gun reload: '", g_gun.name, "' parts: magazine '", nameOf(g_gun.magNode), "'",
        g_gun.magNode ? str::format(" (centre ", g_gun.magCentre.x * Cm, " ", g_gun.magCentre.y * Cm, " ", g_gun.magCentre.z * Cm, " cm in the model, ", g_gun.magRadius * 100.0f,
          " cm round, out along ", g_gun.magAxis.x, " ", g_gun.magAxis.y, " ", g_gun.magAxis.z, ": ", how, ")") : std::string(": not reloaded by hand"),
        ", rack part '", nameOf(g_gun.rackNode), "'", g_gun.rackNode ? str::format(" (", RackTravel * 100.0f, " cm back along the barrel; one stays chambered)") : std::string(" (no chamber kept)"),
        ", clip ", g_gun.clip, ", ", g_gun.rounds, " loaded"));
    }

    // 22/11: the parts moved as the reload has them, after the model's update (their own places were put back before it): the magazine sliding in its
    // well, centred on the right controller, or hidden (out); the rack part back by its pull
    void placeReloadParts(void* updateData, const VrVector3& shift) {
      if (!g_secondReload)
        return;

      SecondReload& s = g_reload;
      const float u = VrGameUnitsPerMetre;

      auto putWorld = [updateData] (void* node, const VrGameRotation& rotation, const VrVector3& at) {
        void* parent = field<void*>(node, VrGame::ObjectParent);

        if (!readable(parent, VrGame::ObjectWorldScale + 4))
          return;

        Transform pw = worldOf(parent);
        VrGameRotation pr = rotationOf(pw);
        float ps = std::fabs(pw.scale) > 1e-4f ? pw.scale : 1.0f;
        Transform& local = field<Transform>(node, VrGame::ObjectLocalRotation);
        VrGameRotation lr = vrTranspose(pr) * rotation;
        VrVector3 lp = (vrTranspose(pr) * (at - pw.p)) * (1.0f / ps);

        for (int i = 0; i < 3; i++)
          for (int j = 0; j < 3; j++)
            local.r[i][j] = lr.m[i][j];

        local.p = lp;
        reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(node, nullptr, updateData);
      };

      VrGameRotation modelR = rotationOf(worldOf(g_gun.node));

      if (g_gun.magNode) {
        uint32_t& flags = field<uint32_t>(g_gun.magNode, VrGame::ObjectFlags);
        VrMagazineState st = s.mag.state();
        // 22/11: out, it waits at the pouch as the spare while rounds are left (hidden only when none are)
        bool out = st == VrMagazineState::Out && !(s.spareShown && s.pouchKnown);

        if (out)
          flags |= VrGame::ObjectFlagAppCulled;
        else if (s.magCulled)
          flags &= ~VrGame::ObjectFlagAppCulled;

        s.magCulled = out;
        Transform w = worldOf(g_gun.magNode);

        if (st == VrMagazineState::Seating) {
          putWorld(g_gun.magNode, rotationOf(w), w.p + (modelR * g_gun.magAxis) * (s.mag.seat() * u));
        } else if (st == VrMagazineState::InHand && s.handKnown) {
          VrGameRotation rotation = s.relKnown ? vrCameraRotation(s.hand) * s.relRot : rotationOf(w);
          float ws = std::fabs(w.scale) > 1e-4f ? w.scale : 1.0f;
          putWorld(g_gun.magNode, rotation, (s.hand.position - shift) - rotation * (g_gun.magInNode * ws));

          // 22/11 (user: "the magazine did not appear"): once a take, that it is drawn: shown, where its centre is from the controller
          if (!s.drawnLogged) {
            s.drawnLogged = true;
            const float* b = field<const float*>(g_gun.magNode, VrGame::ObjectWorldBound);
            float cm = readable(b, 16) ? vrLength(VrVector3 { b[0], b[1], b[2] } - (s.hand.position - shift)) / u * 100.0f : -1.0f;
            sayReload(str::format("VR: Second-gun reload: the magazine drawn in the RIGHT hand (its own node '", field<const char*>(g_gun.magNode, VrGame::ObjectName) ? field<const char*>(g_gun.magNode, VrGame::ObjectName) : "",
              "' of the second gun's model, hidden ", (flags & VrGame::ObjectFlagAppCulled) ? 1 : 0, "), its centre ", cm, " cm from the controller"));
          }
        } else if (st == VrMagazineState::Out && s.spareShown && s.pouchKnown) {
          // As the main gun's spare (VrWeaponHand::placeSpare): upright, its X along the heading, its middle at the pouch
          VrVector3 f = s.pouchForward;
          float fl = vrLength(f);
          f = fl > 1e-3f ? f * (1.0f / fl) : VrVector3 { 0.0f, 1.0f, 0.0f };
          VrVector3 up = { 0.0f, 0.0f, 1.0f };
          VrVector3 side = { f.y, -f.x, 0.0f };
          VrGameRotation want;

          for (int i = 0; i < 3; i++) {
            want.m[i][0] = (&f.x)[i];
            want.m[i][1] = (&up.x)[i];
            want.m[i][2] = (&side.x)[i];
          }

          float ws = std::fabs(w.scale) > 1e-4f ? w.scale : 1.0f;
          putWorld(g_gun.magNode, want, (s.pouch - shift) - want * (g_gun.magInNode * ws));

          if (!s.spareLogged) {
            s.spareLogged = true;
            sayReload(str::format("VR: Second-gun reload: the spare of '", g_gun.name, "' drawn at the pouch (", s.pouch.x, " ", s.pouch.y, " ", s.pouch.z,
              "): the RIGHT trigger there takes it"));
          }
        }
      }

      if (g_gun.rackNode && s.rackActive) {
        float back = s.rack.shown();

        if (back > 1e-3f) {
          Transform w = worldOf(g_gun.rackNode);
          putWorld(g_gun.rackNode, rotationOf(w), w.p + (modelR * (g_gun.mf * -1.0f)) * (back * u));
        }
      }
    }

  }


  bool vrOffhandReloadTakesRightTrigger(bool trigger) {
    SecondReload& s = g_reload;

    if (!g_secondReload || !g_on || !g_gun.active || g_gun.melee) {
      s.latch   = false;
      s.trigWas = trigger;
      return false;
    }

    if (trigger && !s.trigWas)
      s.latch = s.zone;
    else if (!trigger)
      s.latch = false;

    s.trigWas = trigger;
    return s.latch;
  }


  bool vrOffhandEjectRequest(std::string& why) {
    SecondReload& s = g_reload;

    if (!g_secondReload)
      why = "the second gun's reload is off (d3d9.vrSecondGunReload = False)";
    else if (!g_on || !g_gun.active || g_gun.melee || g_gun.hand != 0)
      why = "no second gun in the left hand";
    else if (!g_gun.partsTried || !g_gun.magNode || !g_gun.ammo)
      why = "the second gun has no detachable magazine part (or takes no ammunition)";
    else if (s.mag.state() != VrMagazineState::InWeapon)
      why = "its magazine is not in it";
    else if (s.rack.held())
      why = "its rack part is held";
    else {
      s.ejectAsked = true;
      return true;
    }

    return false;
  }


  VrOffhandReloadOutput vrOffhandReloadUpdate(const VrOffhandReloadInput& in) {
    VrOffhandReloadOutput out;
    SecondReload& s = g_reload;
    s.zone       = false;
    s.rackActive = false;

    // Not tracked or out of play (a menu drops the gun itself, vrOffhandUpdate): the reload waits as it is
    if (!g_secondReload || !g_on || !g_gun.active || g_gun.melee || !g_gun.poseKnown || !g_gun.node || !g_gun.partsTried || !in.active)
      return out;

    if (!g_gun.magNode || !g_gun.ammo) {
      if (!s.unsupportedLogged) {
        s.unsupportedLogged = true;
        sayReload(str::format("VR: Second-gun reload: '", g_gun.name, "' is not reloaded by hand: ", !g_gun.magNode ? "its model has no detachable magazine part" : "it takes no ammunition",
          " (put it back and draw it again)"));
      }

      return out;
    }

    const float u = VrGameUnitsPerMetre;
    VrGameRotation rot;
    VrVector3 at;
    modelWorld(rot, at);
    VrVector3 well = at + rot * g_gun.magCentre;
    VrVector3 axis = rot * g_gun.magAxis;
    VrVector3 velocity = { };

    if (s.hasLast && in.dt > 1e-4f)
      velocity = (in.hand.position - s.lastHand) * (1.0f / in.dt);

    s.hasLast   = true;
    s.lastHand  = in.hand.position;
    s.hand      = in.hand;
    s.handKnown = true;
    s.pouchKnown   = in.hasPouch;
    s.pouch        = in.pouch;
    s.pouchForward = { in.head.forward.x, in.head.forward.y, 0.0f };

    // The rounds this gun may hold: the inventory's, less the main gun's clip of the same ammunition; beyond those loaded in it
    int32_t held   = carried(g_gun.ammo);
    int32_t avail  = std::max(held - sharedMain(g_gun.ammo), 0);
    int32_t spare  = std::max(avail - g_gun.rounds, 0);
    VrMagazineState was = s.mag.state();

    VrMagazineInput mi;
    mi.active     = true;
    mi.grip       = in.trigger;
    mi.hand       = in.hand.position;
    // As the main gun in the left: the magazine centred on the right controller
    mi.held       = in.hand.position;
    mi.well       = well;
    mi.wellRadius = g_gun.magRadius;
    mi.axis       = axis;
    mi.head       = in.head;
    mi.roundsHeld = was != VrMagazineState::Out || spare > 0;
    mi.hasPouch   = in.hasPouch;
    mi.pouch      = in.pouch;

    VrRackInput ri;
    bool handEmpty = was == VrMagazineState::InWeapon || was == VrMagazineState::Out;
    ri.active = g_gun.rackNode && s.needsRack && handEmpty;
    ri.grip   = in.trigger;
    ri.rest   = s.needsRack ? RackTravel : 0.0f;
    ri.dt     = in.dt;

    if (ri.active) {
      ri.hand   = in.hand.position;
      ri.rack   = at + rot * g_gun.rackCentre;
      ri.axis   = rot * (g_gun.mf * -1.0f);
      ri.travel = RackTravel;
      ri.radius = g_gun.rackRadius;
    }

    // A press takes the nearer of the magazine and the rack part (as the main reload)
    float toEject = was == VrMagazineState::InWeapon ? s.mag.ejectDistance(mi) : 1e9f;
    float toRack  = ri.active ? s.rack.grabDistance(ri) : 1e9f;
    bool rackNearer = toRack < toEject;
    mi.blocked   = rackNearer;
    ri.blocked   = !rackNearer;
    s.rackActive = ri.active;

    VrRackEvent rackEvent = s.rack.update(ri);

    if (s.rack.held() || rackEvent != VrRackEvent::None)
      mi.active = false;

    VrMagazineEvent event = s.mag.update(mi);
    out.magazine = event;

    // 22/11 (user: "eject the magazines by pressing A"; X for the gun in the LEFT hand): the eject X asked: taken out as the hand's Ejected (one chambered
    // with a rack part) and let go of at once at the well: the Dropped below, starting at the well (vrMagazineDropFrom)
    if (s.ejectAsked) {
      s.ejectAsked = false;

      if (event == VrMagazineEvent::None && !s.rack.held() && s.mag.ejectOut()) {
        int32_t inGun   = s.needsRack ? s.pending : g_gun.rounds;
        int32_t chamber = s.rounds.eject(inGun, g_gun.rackNode && !s.needsRack);
        s.needsRack  = false;
        s.pending    = 0;
        g_gun.rounds = chamber;
        s.relKnown   = false;
        s.leftWell   = false;
        vrMagazineDropFrom(well, VrVector3 { });
        event        = VrMagazineEvent::Dropped;
        out.magazine = event;
        sayReload(str::format("VR: Second-gun reload: the magazine of '", g_gun.name, "' ejected by X with ", inGun - chamber, " round(s)", chamber ? ", one stays chambered" : "",
          "; it falls from the well; ", held, " in the inventory"));
      } else {
        sayReload(str::format("VR: Second-gun reload: X's eject of '", g_gun.name, "' not done this frame (the hand's reload took it, or the magazine was not in the gun)"));
      }
    }

    // 22/11 (user: let go of by accident at the gun): a magazine that had left the well (pulled clear, or a new one) let go of within 15 cm of the well's
    // centre is pushed in, not dropped (the state back in the weapon, then counted as an insert)
    if (event == VrMagazineEvent::Dropped && s.leftWell) {
      float cm = vrLength(in.hand.position - well) / u * 100.0f;

      if (cm <= 15.0f) {
        s.mag.reset();
        event        = VrMagazineEvent::Inserted;
        out.magazine = event;
        sayReload(str::format("VR: Second-gun reload: the magazine of '", g_gun.name, "' let go of ", cm, " cm from the well: pushed in, not dropped"));
      }
    }

    auto magRotation = [] () { return rotationOf(worldOf(g_gun.magNode)); };
    const char* gun = g_gun.name.c_str();

    switch (event) {
      case VrMagazineEvent::Ejected: {
        int32_t inGun = s.needsRack ? s.pending : g_gun.rounds;
        int32_t chamber = s.rounds.eject(inGun, g_gun.rackNode && !s.needsRack);
        s.needsRack  = false;
        s.pending    = 0;
        g_gun.rounds = chamber;
        s.relKnown   = false;
        s.leftWell   = false;
        sayReload(str::format("VR: Second-gun reload: the magazine of '", gun, "' (LEFT hand) taken out by the RIGHT hand with ", inGun - chamber,
          " round(s) (they stay in the inventory)", chamber ? ", one stays chambered" : "", "; the gun holds ", g_gun.rounds, "; ", held, " in the inventory"));
      } break;

      case VrMagazineEvent::Cleared:
        s.leftWell    = true;
        s.drawnLogged = false;
        s.relRot   = vrTranspose(vrCameraRotation(in.hand)) * magRotation();
        s.relKnown = true;
        sayReload(str::format("VR: Second-gun reload: the magazine of '", gun, "' is out of its well, in the RIGHT hand"));
        break;

      case VrMagazineEvent::Engaged:
        sayReload(str::format("VR: Second-gun reload: a magazine enters the well of '", gun, "'"));
        break;

      case VrMagazineEvent::Taken:
        s.leftWell    = true;
        s.drawnLogged = false;
        s.rounds.take();
        s.relRot   = vrTranspose(vrCameraRotation(in.hand)) * magRotation();
        s.relKnown = true;
        sayReload(str::format("VR: Second-gun reload: a new magazine for '", gun, "' (", g_gun.clip, " rounds, at most ", avail, ") taken from the pouch by the RIGHT hand; ",
          held, " in the inventory (", spare, " beyond those in the gun, ", held - avail, " in the main gun's clip)"));
        break;

      case VrMagazineEvent::NoRounds:
        sayReload(str::format("VR: Second-gun reload: no rounds left for '", gun, "' beyond the ", g_gun.rounds, " in it (", held, " in the inventory, ", held - avail,
          " in the main gun's clip): no magazine taken"));
        break;

      case VrMagazineEvent::Inserted: {
        s.leftWell = false;
        int32_t before = g_gun.rounds;
        bool chamberedBefore = g_gun.rackNode && before > 0;
        s.rounds.insert(chamberedBefore);
        int32_t loaded = s.rounds.loaded(g_gun.clip, avail);

        if (g_gun.rackNode && !chamberedBefore && loaded > 0) {
          s.needsRack  = true;
          s.pending    = loaded;
          g_gun.rounds = 0;
        } else {
          g_gun.rounds = loaded;
        }

        sayReload(str::format("VR: Second-gun reload: a magazine pushed into '", gun, "': ", s.needsRack
            ? str::format(loaded, " round(s) in it, nothing chambered: rack it (the RIGHT trigger on its rack part, pulled back)")
            : str::format("rounds now ", g_gun.rounds, " of ", g_gun.clip), " (", before, " before); ", held,
          " in the inventory, unchanged (counted there until fired), ", avail, " for this gun"));
      } break;

      case VrMagazineEvent::Dropped: {
        // As the main magazine (vr_manual_reload.cpp, Dropped): it falls with its rounds (at most those not in the gun), else they are lost
        int32_t lost = s.rounds.drop(g_gun.clip);
        int32_t left = std::max(avail - g_gun.rounds, 0);
        int32_t gone = std::min(lost, left);
        bool falls = vrMagazineDropAvailable() && (lost > 0 ? left > 0 : left >= 1);

        if (falls) {
          vrMagazineDropRounds(g_gun.ammo, gone);
          vrMagazineDropAt(g_gun.magNode, in.hand.position, velocity);
        }

        bool removed = falls || loseRounds(g_gun.ammo, gone);
        sayReload(str::format("VR: Second-gun reload: the magazine of '", gun, "' let go of by the RIGHT hand with ", gone, " round(s): ", falls
            ? "it falls (picked up, they come back)" : (removed ? "they are lost" : "they could not be taken out (no xNVSE bridge), they stay in the inventory"),
          "; ", held, " in the inventory before, the gun holds ", g_gun.rounds));
      } break;

      case VrMagazineEvent::Stowed: {
        int32_t kept = s.rounds.stow();
        sayReload(str::format("VR: Second-gun reload: the magazine of '", gun, "' put back in the pouch", kept > 0 ? str::format(", its ", kept, " round(s) kept") : std::string(),
          "; ", held, " in the inventory, the gun holds ", g_gun.rounds));
      } break;

      case VrMagazineEvent::None:
        break;
    }

    if (rackEvent == VrRackEvent::Racked && s.needsRack) {
      g_gun.rounds = std::min(s.pending, avail);
      s.needsRack  = false;
      s.pending    = 0;
      out.racked   = true;
      sayReload(str::format("VR: Second-gun reload: '", gun, "' racked by the RIGHT hand: rounds now ", g_gun.rounds, " of ", g_gun.clip, "; ", held, " in the inventory"));
    } else if (rackEvent == VrRackEvent::Grabbed) {
      sayReload(str::format("VR: Second-gun reload: the rack part of '", gun, "' taken by the RIGHT hand"));
    }

    // 22/11 (user: "the magazine to put in did not appear"; log 0208 L12661: dropped, then no take): each right trigger / grip press while the gun's
    // magazine is out or it needs racking (30 lines): where the hand is from the pouch the take uses, and why it was not taken
    {
      bool trigPress = in.trigger && !s.diagTrigWas;
      bool gripPress = in.grip && !s.diagGripWas;
      s.diagTrigWas = in.trigger;
      s.diagGripWas = in.grip;

      if ((trigPress || gripPress) && (was == VrMagazineState::Out || s.needsRack) && s.diagLogs < 30) {
        s.diagLogs++;
        static const char* const States[] = { "in the gun", "seating", "in the hand", "out" };
        uint32_t ws = uint32_t(was);
        float reach   = vrBodySlotReach(VrBodySlot::Pouch, VrSpareReach);
        float toPouch = in.hasPouch ? vrLength(in.hand.position - in.pouch) / u : -1.0f;
        float toWell  = vrLength(in.hand.position - well) / u;
        const char* why = event == VrMagazineEvent::Taken ? "TAKEN"
          : event == VrMagazineEvent::NoRounds ? "refused: no rounds beyond those in the gun"
          : !trigPress ? "the GRIP was pressed: a magazine is taken by the right TRIGGER (the grip there is the holsters')"
          : rackEvent != VrRackEvent::None || s.rack.held() ? "the rack part took the press"
          : was != VrMagazineState::Out ? "the gun's magazine is not out"
          : !in.hasPouch ? "no pouch this frame"
          : toPouch >= reach ? "the hand outside the pouch's reach"
          : "not taken (none of the reasons known)";
        sayReload(str::format("VR: Second-gun reload diag: the RIGHT ", trigPress ? "trigger" : "grip", " pressed, the magazine ", ws < 4 ? States[ws] : "?",
          s.needsRack ? " (the gun needs racking)" : "", ": ", toPouch * 100.0f, " cm from the pouch's centre, its reach ", reach * 100.0f,
          " cm (the ammunition pouch of the main reload: on its bone when bound ([FnvvrBodySlots], the MU sphere), else FNVVR's chest place + body_slots.ini; "
          "its purple sphere is drawn at this point), the pouch at ", in.pouch.x, " ", in.pouch.y, " ", in.pouch.z, ", the hand at ", in.hand.position.x, " ",
          in.hand.position.y, " ", in.hand.position.z, ", ", toWell * 100.0f, " cm from the well; ", g_gun.rounds, " in the gun, ", spare, " beyond; ", why));
      }
    }

    // 22/11: its spare at the pouch (placeReloadParts) while the gun's magazine is out and rounds are left
    s.spareShown = s.mag.state() == VrMagazineState::Out && in.hasPouch && std::max(avail - g_gun.rounds, 0) > 0;

    if (!s.spareShown)
      s.spareLogged = false;

    // The right trigger's zone (vrOffhandReloadTakesRightTrigger): within 6 cm more than the reaches (the hand moves between frames)
    VrMagazineState st = s.mag.state();
    bool atPouch = in.hasPouch && vrLength(in.hand.position - in.pouch) / u < vrBodySlotReach(VrBodySlot::Pouch, VrSpareReach) + 0.06f;
    s.zone = st == VrMagazineState::Seating || st == VrMagazineState::InHand || s.rack.held() || (was == VrMagazineState::InWeapon && toEject <= 0.18f)
          || (st == VrMagazineState::Out && atPouch) || (ri.active && toRack <= 0.16f);
    return out;
  }


  bool vrOffhandSelfieModel(void*& node, uint32_t& formId, VrGameRotation& rot, VrVector3& at, uint32_t& hand) {
    if (!g_on || !g_gun.active || !g_gun.poseKnown || !g_gun.node || g_gun.failed)
      return false;

    node   = g_gun.node;
    formId = g_gun.formId;
    hand   = g_gun.hand;
    modelWorld(rot, at);
    return true;
  }


  void vrOffhandPlaceModel(uint8_t* root, void* updateData) {
    if (!g_on || !g_gun.active || !root || !g_gun.poseKnown) {
      if (g_gun.node)
        field<uint32_t>(g_gun.node, VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;

      return;
    }

    VrVector3 shift;

    if (!vrFirstPersonDrawShift(shift))
      return;

    if (!g_gun.node) {
      if (g_gun.failed)
        return;

      std::string path = field<const char*>(const_cast<uint8_t*>(g_gun.form), VrGame::WeaponModelPath);
      std::string lower = path;
      std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

      if (lower.rfind("meshes\\", 0) != 0)
        path = "Meshes\\" + path;

      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, path.c_str(), 0, 1, 0, 0, 0) : nullptr;
      void* copy = nullptr;

      if (cached) {
        alignas(4) uint8_t process[VrGame::CloningProcessSize];
        reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
        copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
        reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      }

      if (!copy) {
        g_gun.failed = true;
        say(str::format("VR: [offhand] '", g_gun.name, "' (meshes\\", path, ") could not be made: not drawn (it still fires from the hand)"));
        return;
      }

      // Drawn only
      vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 24, [] (uintptr_t object, uint32_t) {
        *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;
      });

      vrNodeAssign(&g_gun.node, copy);

      // 19/11: its own root place in the NIF (drawn under the Weapon bone with it)
      if (g_gun.melee && g_gun.node) {
        Transform own = field<Transform>(g_gun.node, VrGame::ObjectLocalRotation);

        for (int r = 0; r < 3; r++)
          for (int c = 0; c < 3; c++)
            g_gun.fileRot.m[r][c] = own.r[r][c];

        g_gun.fileAt    = own.p;
        g_gun.fileKnown = true;

        // 22/11: the model root's name (MODWVR's editor id when the game named it so) and the left hand bone's world scale (the hold is in its units)
        const char* rootName = field<const char*>(g_gun.node, VrGame::ObjectName);

        if (rootName && readable(rootName, 2))
          g_gun.modelName = std::string(rootName, strnlen(rootName, 128));

        if (void* leftHand = reinterpret_cast<void*>(vrFindGameObject(reinterpret_cast<uintptr_t>(root), "Bip01 L Hand", 48))) {
          float s = worldOf(leftHand).scale;

          if (std::isfinite(s) && s > 0.2f && s < 5.0f)
            g_gun.handScale = s;
        }
      }
    }

    void* rootNode = root;

    if (field<void*>(g_gun.node, 0x18) != rootNode) {
      if (void* p = field<void*>(g_gun.node, 0x18)) {
        void** vt = field<void**>(p, 0);

        if (readable(vt, sizeof(void*) * 64))
          reinterpret_cast<DetachFn>(vt[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, g_gun.node);
      }

      reinterpret_cast<AttachFn>(field<void**>(rootNode, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(rootNode, g_gun.node, 1);

      if (field<void*>(g_gun.node, 0x18) != rootNode)
        return;
    }

    // Where the model is drawn: the hand's pose with the game's draw shift taken off, in the root's own frame; the weapon's grip point (its own frame,
    // measured once the model has stood) in the controller's palm
    const VrGameCameraPose& pose = g_gun.pose;
    (void)pose;

    VrGameRotation worldR;
    VrVector3 worldAt;
    modelWorld(worldR, worldAt);
    VrVector3 drawn = worldAt - shift;
    Transform rw = worldOf(rootNode);
    float rs = std::fabs(rw.scale) > 1e-4f ? rw.scale : 1.0f;

    // Its axes (X right, Y along the barrel, Z up) in the world, then in the root's frame (the root's rotation's transpose)
    const VrVector3 axes[3] = {
      { worldR.m[0][0], worldR.m[1][0], worldR.m[2][0] },
      { worldR.m[0][1], worldR.m[1][1], worldR.m[2][1] },
      { worldR.m[0][2], worldR.m[1][2], worldR.m[2][2] } };
    VrVector3 d = drawn - rw.p;
    float local[3][3];

    for (int c = 0; c < 3; c++) {
      for (int r = 0; r < 3; r++)
        local[r][c] = rw.r[0][r] * axes[c].x + rw.r[1][r] * axes[c].y + rw.r[2][r] * axes[c].z;
    }

    Transform t;

    for (int r = 0; r < 3; r++) {
      for (int c = 0; c < 3; c++)
        t.r[r][c] = local[r][c];
    }

    t.p     = { (rw.r[0][0] * d.x + rw.r[1][0] * d.y + rw.r[2][0] * d.z) / rs, (rw.r[0][1] * d.x + rw.r[1][1] * d.y + rw.r[2][1] * d.z) / rs,
                (rw.r[0][2] * d.x + rw.r[1][2] * d.y + rw.r[2][2] * d.z) / rs };
    t.scale = 1.0f / rs;
    // 22/11 (d3d9.vrSecondGunReload): the reload parts' own places back before the model is updated (placeReloadParts moves them after it)
    if (g_gun.magNode)
      field<Transform>(g_gun.magNode, VrGame::ObjectLocalRotation) = g_gun.magLocal;

    if (g_gun.rackNode)
      field<Transform>(g_gun.rackNode, VrGame::ObjectLocalRotation) = g_gun.rackLocal;

    field<Transform>(g_gun.node, VrGame::ObjectLocalRotation) = t;
    field<uint32_t>(g_gun.node, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
    reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(g_gun.node, nullptr, updateData);

    // Once, with the model's world transforms made by that first update: where its grip is; placed again with it next frame
    if (!g_gun.gripKnown) {
      if (g_gun.melee)
        findBlade();
      else
        findGrip();
    }

    if (!g_gun.muzzleNode)
      g_gun.muzzleNode = reinterpret_cast<void*>(vrFindGameObject(reinterpret_cast<uintptr_t>(g_gun.node), "ProjectileNode", 12));

    if (g_gun.muzzleNode) {
      Transform m = worldOf(g_gun.muzzleNode);
      g_gun.muzzle      = m.p + shift;
      g_gun.muzzleKnown = true;
    }

    // 22/11 (d3d9.vrSecondGunReload): its magazine and rack parts, once its world (and their bounds) are made; then placed as the reload has them
    if (!g_gun.melee && g_gun.gripKnown && !g_gun.partsTried)
      findReloadParts();

    placeReloadParts(updateData, shift);

    if (!g_gun.hungLogged) {
      g_gun.hungLogged = true;
      say(str::format("VR: [offhand] '", g_gun.name, "' drawn on the ", g_gun.hand ? "right" : "left", " hand (", g_gun.muzzleNode ? "its muzzle node found" : "no muzzle node: shots leave 25 cm ahead of the hand", ")"));
    }
  }

}
