#include <algorithm>
#include <cmath>
#include <cstring>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_climb.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_knife_stuck.h"
#include "vr_npc_touch.h"
#include "vr_nvse.h"
#include "vr_nvcoop_bridge.h"
#include "vr_net.h"
#include "vr_weapon_hand.h"

namespace dxvk {

  namespace {

    template<typename T>
    T read(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    template<typename T>
    void write(uintptr_t base, uintptr_t offset, const T& value) {
      std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(T));
    }

    using Get3DFn  = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    using IsDeadFn = uint32_t (__fastcall*)(uintptr_t actor, void* unused, uint32_t unknown);
    using ActivateFn = void (__fastcall*)(uintptr_t body, void* unused);

    // Havok body: its origin and its velocities (hkVector4, Havok units)
    constexpr uintptr_t BodyPosition        = 0x120;
    constexpr uintptr_t BodyLinearVelocity  = 0x1B0;
    constexpr uintptr_t BodyAngularVelocity = 0x1C0;

    // Driven to its place at most this fast (m/s); bleeding this often (s)
    constexpr float FastestDrive = 25.0f;
    constexpr float BleedEvery   = 1.0f;
    // 28/10: thrown: gravity (m/s2), the longest flight (s), how far it goes into a body (m); called back, this fast
    // (m/s), taken within this of the hand (m); a fall's place held this long for its body to get there (s)
    constexpr float Gravity      = 1.5f;   // 28/10 (user: it must always fly straight): was 9.8
    constexpr float LongestFlight = 4.0f;
    constexpr float SinksIn      = 0.06f;
    constexpr float ComesBack    = 25.0f;  // 28/10 (user: back faster): was 9
    // The world not met in its first this much of flight (m): the player's own collision
    constexpr float ClearOfPlayer = 0.3f;
    constexpr float CaughtWithin = 0.03f;   // 29/10: at its place in the hand (was 12 cm short of the hand)
    constexpr float FallSettles  = 0.3f;

    // 29/10: Handing: the weapon given back, the knife out of the hand drawn in it until the weapon is in its place
    enum class Stage { None, Leaving, Flying, Stuck, Fallen, Returning, Taking, Handing };

    struct Knife {
      Stage           stage   = Stage::None;
      // Its reference (once the main loop placed it), wanted for this stage
      uintptr_t       ref     = 0;
      uint32_t        refId   = 0;
      bool            placing = false;
      const void*     form    = nullptr;
      float           scale   = 1.0f;
      // Where its root is (flying, fallen, coming back), its tip and blade in the root's frame
      VrGameTransform world;
      VrVector3       tipLocal   = { };
      VrVector3       bladeLocal = { 0.0f, 1.0f, 0.0f };
      VrVector3       velocity   = { };
      float           flown   = 0.0f;
      float           travelled = 0.0f;
      // 28/10 (user: it does not hit where aimed): flying, its tip's place, on the line aimed (the root drawn from it)
      VrVector3       tip     = { };
      // 28/10: the throw's charge (the grip held longer): more damage, more chance to blow a part up
      float           charge  = 0.0f;
      float           settle  = 0.0f;
      // Stuck: him, his bone, the root against the bone; the blow to deal him from the main loop
      uintptr_t       actor   = 0;
      uint32_t        actorId = 0;
      char            bone[48] = { };
      VrGameTransform inBone;
      uintptr_t       blowAt  = 0;
      float           blow    = 0.0f;
      float           bleed   = 0.0f;
      bool            logged  = false;
      // 29/10: its root in the hand's frame as it was held when it left the hand
      VrGameTransform inHand;
      bool            hasInHand = false;
      // 29/10: handing over: for how long, and the knife out of the hand to be deleted (from the main loop)
      float           handing   = 0.0f;
      bool            remove    = false;
      // 29/10: taken where it was: its root in the hand's frame then, and how far it has settled into the hold (0-1)
      VrGameTransform grabbedIn;
      bool            hasGrabbed = false;
      float           settled   = 1.0f;
    };

    // The hand's axes as a rotation (right, forward, up)
    VrGameRotation handAxes(const VrGameCameraPose& p) {
      VrGameRotation r;
      r.m[0][0] = p.right.x; r.m[0][1] = p.forward.x; r.m[0][2] = p.up.x;
      r.m[1][0] = p.right.y; r.m[1][1] = p.forward.y; r.m[1][2] = p.up.y;
      r.m[2][0] = p.right.z; r.m[2][1] = p.forward.z; r.m[2][2] = p.up.z;
      return r;
    }

    // Where it is in the hand now, held as it was
    VrGameTransform inTheHand(const VrGameCameraPose& hand, const VrGameTransform& inHand) {
      VrGameRotation axes = handAxes(hand);
      VrGameTransform world;
      world.rotate    = axes * inHand.rotate;
      world.translate = hand.position + axes * inHand.translate;
      return world;
    }

    Knife g_knife;

    void* g_leaveScript = nullptr;
    void* g_takeScript  = nullptr;
    void* g_bleedScript = nullptr;
    void* g_blowScript  = nullptr;
    // 31/10: the bone of the part the throw was aimed at
    uintptr_t g_knifeTarget = 0;
    void* g_backScript  = nullptr;
    void* g_removeScript = nullptr;
    bool  g_compiled    = false;

    uintptr_t get3D(uintptr_t reference) {
      if (!reference || !VrGameMemory::readableNow(reference, 0x40))
        return 0;

      uintptr_t vtable = read<uintptr_t>(reference, 0);
      return vtable ? reinterpret_cast<Get3DFn>(read<uintptr_t>(vtable, VrGame::RefGet3DSlot))(reference, nullptr) : 0;
    }

    // The reference still the one it was (not unloaded and replaced)
    // 28/10 (a crash: the knife's reference freed, its vtable nought, its id still there): its vtable too
    // 07/11 (a crash at this read, d3d9.dll+0x120FEC: its page gone, readable() still remembering it): asked now
    bool same(uintptr_t reference, uint32_t id) {
      if (!reference || !VrGameMemory::readableNow(reference, 0x40) || read<uint32_t>(reference, VrGame::FormId) != id)
        return false;

      uintptr_t vtable = read<uintptr_t>(reference, 0);
      return vtable >= 0x00400000 && VrGameMemory::readable(vtable, VrGame::RefGet3DSlot + sizeof(uintptr_t));
    }

    bool hasRef() {
      return same(g_knife.ref, g_knife.refId);
    }

    bool compile() {
      if (g_compiled)
        return g_leaveScript && g_takeScript;

      g_compiled = true;
      // 22/11 (the log: a 42 ms hitch at the first throw, around this compile): timed
      LARGE_INTEGER compileFrom = { }, compileTo = { }, compileRate = { };
      QueryPerformanceCounter(&compileFrom);
      g_leaveScript = vrNvseCompile("ref rBase\nref rKnife\nBegin Function { rBase }\n"
        "set rKnife to player.PlaceAtMe rBase 1\nplayer.RemoveItem rBase 1 1\nSetFunctionValue rKnife\nEnd\n");
      g_takeScript  = vrNvseCompile("ref rKnife\nref rBase\nBegin Function { rKnife }\n"
        "set rBase to rKnife.GetBaseObject\nplayer.AddItem rBase 1 1\nplayer.EquipItem rBase 0 1\nEnd\n");
      // 29/10: the knife out of the hand, once the weapon is in its place
      g_removeScript = vrNvseCompile("ref rKnife\nBegin Function { rKnife }\nrKnife.Disable\nrKnife.MarkForDelete\nEnd\n");
      g_bleedScript = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.DamageActorValue Health 3\nEnd\n");
      // 28/10: its reference gone (the game freed it), the weapon back in the inventory unless one is there
      g_backScript  = vrNvseCompile("ref rBase\nBegin Function { rBase }\n"
        "if player.GetItemCount rBase == 0\nplayer.AddItem rBase 1 1\nendif\nEnd\n");
      g_blowScript  = vrNvseCompile("ref rWho\nfloat fDamage\nfloat fB\nfloat fC\nBegin Function { rWho, fDamage, fB, fC }\n"
        "rWho.DamageActorValue Health fDamage\nif rWho.GetDead == 0\nrWho.StartCombat player\nendif\nEnd\n");

      QueryPerformanceCounter(&compileTo);
      QueryPerformanceFrequency(&compileRate);
      double compileMs = compileRate.QuadPart ? double(compileTo.QuadPart - compileFrom.QuadPart) * 1000.0 / double(compileRate.QuadPart) : 0.0;
      Logger::info(str::format(g_leaveScript && g_takeScript ? "VR: A knife can be left stuck in someone or thrown (its scripts compiled"
                                                             : "VR: The stuck knife's scripts did not compile (no xNVSE bridge?", "; ", compileMs, " ms)"));
      return g_leaveScript && g_takeScript;
    }

    uintptr_t boneNode() {
      if (!same(g_knife.actor, g_knife.actorId))
        return 0;

      uintptr_t root = get3D(g_knife.actor);
      uintptr_t node = root ? vrGameAsNode(root) : 0;
      return node ? vrFindGameObject(node, g_knife.bone, 64) : 0;
    }

    // Stuck: where its root is wanted now, against his bone
    bool inWound(VrGameTransform& world) {
      uintptr_t bone = boneNode();

      if (!bone)
        return false;

      VrGameRotation r = read<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
      VrVector3 p = read<VrVector3>(bone, VrGame::ObjectWorldTranslation);
      world.rotate    = r * g_knife.inBone.rotate;
      world.translate = p + r * g_knife.inBone.translate;
      return true;
    }

    // Where its root is now, whatever the stage
    bool placed(VrGameTransform& world) {
      if (g_knife.stage == Stage::Stuck)
        return inWound(world);

      world = g_knife.world;
      return g_knife.stage != Stage::None;
    }

    // Its children's world transforms from their parents'
    void refreshBelow(uintptr_t node, uint32_t depth) {
      uintptr_t asNode = depth < 40 ? vrGameAsNode(node) : 0;

      if (!asNode)
        return;

      VrGameRotation r = read<VrGameRotation>(node, VrGame::ObjectWorldRotation);
      VrVector3 p = read<VrVector3>(node, VrGame::ObjectWorldTranslation);
      float s = read<float>(node, VrGame::ObjectWorldScale);
      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++) {
        uintptr_t child = children[i];

        if (!child)
          continue;

        write(child, VrGame::ObjectWorldRotation, r * read<VrGameRotation>(child, VrGame::ObjectLocalRotation));
        write(child, VrGame::ObjectWorldTranslation, p + (r * read<VrVector3>(child, VrGame::ObjectLocalTranslation)) * s);
        write(child, VrGame::ObjectWorldScale, s * read<float>(child, VrGame::ObjectLocalScale));
        refreshBelow(child, depth + 1);
      }
    }

    void forget(const char* why) {
      if (g_knife.stage != Stage::None)
        Logger::info(str::format("VR: The knife out of the hand is left to the game (", why, ")"));

      g_knife = Knife();
    }

    // The smallest turn taking a direction onto another
    VrGameRotation turnBetween(const VrVector3& from, const VrVector3& to) {
      VrVector3 a = from * (1.0f / std::max(vrLength(from), 1e-6f));
      VrVector3 b = to * (1.0f / std::max(vrLength(to), 1e-6f));
      VrVector3 axis = { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
      float s = vrLength(axis), c = std::clamp(vrDot(a, b), -1.0f, 1.0f);
      VrGameRotation r;
      r.m[0][0] = r.m[1][1] = r.m[2][2] = 1.0f;

      if (s < 1e-6f)
        return r;

      axis = axis * (1.0f / s);
      float t = 1.0f - c;
      r.m[0][0] = c + axis.x * axis.x * t;
      r.m[0][1] = axis.x * axis.y * t - axis.z * s;
      r.m[0][2] = axis.x * axis.z * t + axis.y * s;
      r.m[1][0] = axis.y * axis.x * t + axis.z * s;
      r.m[1][1] = c + axis.y * axis.y * t;
      r.m[1][2] = axis.y * axis.z * t - axis.x * s;
      r.m[2][0] = axis.z * axis.x * t - axis.y * s;
      r.m[2][1] = axis.z * axis.y * t + axis.x * s;
      r.m[2][2] = c + axis.z * axis.z * t;
      return r;
    }

    // Stuck in him at this bone: the root against it
    bool stickInto(uintptr_t actor, uintptr_t bone, const VrGameTransform& world) {
      const char* name = bone ? read<const char*>(bone, VrGame::ObjectName) : nullptr;

      if (!actor || !name)
        return false;

      VrGameRotation r = read<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
      VrVector3 p = read<VrVector3>(bone, VrGame::ObjectWorldTranslation);
      g_knife.actor   = actor;
      g_knife.actorId = read<uint32_t>(actor, VrGame::FormId);
      std::strncpy(g_knife.bone, name, sizeof(g_knife.bone) - 1);
      g_knife.inBone.rotate    = vrTranspose(r) * world.rotate;
      g_knife.inBone.translate = vrTranspose(r) * (world.translate - p);

      // 28/10 (the log: 139 m from the bone): farther than a metre is a wrong place
      // 22/11 (the log: a thrown 'Bumper Sword', its tip 1.45 m from the grip, refused 3 times at 1.25-1.37 m and fell): the
      // root is the grip, the tip is in him: a metre past the blade's length (thrown; none known when left in a wound)
      float farthest = 1.0f * VrGameUnitsPerMetre + vrLength(g_knife.tipLocal);

      if (vrLength(g_knife.inBone.translate) > farthest) {
        Logger::warn(str::format("VR: The knife's place in the wound is wrong (", vrLength(g_knife.inBone.translate) / VrGameUnitsPerMetre,
          " m from the bone, at most ", farthest / VrGameUnitsPerMetre, "), not kept there"));
        return false;
      }

      g_knife.stage = Stage::Stuck;
      Logger::info(str::format("VR: The knife is in him at '", name, "' (", vrLength(g_knife.inBone.translate) / VrGameUnitsPerMetre,
        " m from the bone)"));
      return true;
    }

    // Its Havok body driven to a place, not turning
    void drive(const VrVector3& to, float dt) {
      if (!hasRef() || !VrGameMemory::readable(VrGame::HavokScale, sizeof(float)))
        return;

      float toHavok = *reinterpret_cast<const float*>(VrGame::HavokScale);
      void* bodies[2] = { };

      if (!vrNpcTouchRagdollBodies(reinterpret_cast<void*>(g_knife.ref), bodies, 2) || !bodies[0])
        return;

      uintptr_t body = reinterpret_cast<uintptr_t>(bodies[0]);
      alignas(16) float at[4];
      std::memcpy(at, reinterpret_cast<void*>(body + BodyPosition), sizeof(at));
      VrVector3 now = VrVector3 { at[0], at[1], at[2] } * (1.0f / toHavok);
      float step = std::max(dt, 1.0f / 120.0f);
      VrVector3 velocity = (to - now) * (1.0f / step);
      float speed = vrLength(velocity) / VrGameUnitsPerMetre;

      if (speed > FastestDrive)
        velocity = velocity * (FastestDrive / speed);

      alignas(16) float value[4] = { velocity.x * toHavok, velocity.y * toHavok, velocity.z * toHavok, 0.0f };
      std::memcpy(reinterpret_cast<void*>(body + BodyLinearVelocity), value, sizeof(value));
      alignas(16) float still[4] = { };
      std::memcpy(reinterpret_cast<void*>(body + BodyAngularVelocity), still, sizeof(still));
      reinterpret_cast<ActivateFn>(VrGame::EntityActivate)(body, nullptr);
    }

    void fly(float dt) {
      const float u = VrGameUnitsPerMetre;
      Knife& k = g_knife;
      VrVector3 tipBefore = k.tip;

      k.velocity.z -= Gravity * u * dt;
      k.flown += dt;

      // 28/10 (user: it does not hit where aimed; the log: past the body marked): its tip on the line aimed, turned
      // point first about the tip (turned about its root, the tip went off the line by the blade's length)
      VrVector3 blade = k.world.rotate * k.bladeLocal;
      k.world.rotate = turnBetween(blade, k.velocity) * k.world.rotate;
      k.tip = k.tip + k.velocity * dt;
      k.world.translate = k.tip - k.world.rotate * k.tipLocal;
      VrVector3 tipAfter = k.tip;
      VrVector3 way = k.velocity * (1.0f / std::max(vrLength(k.velocity), 1e-3f));

      // Into the first body on its way
      uintptr_t actor = 0, bone = 0;
      VrVector3 at;

      // 11/11: another player's character is passed through (his game decides what a knife does to him)
      bool hit = vrNpcTouchSegmentHit(tipBefore, tipAfter + way * (0.03f * u), actor, bone, at, g_knifeTarget);

      if (hit && vrNetIsPeerCharacter(actor)) {
        static uint32_t logs = 0;

        if (logs++ < 10)
          Logger::info("VR: The thrown knife passes through another player's character (not stuck, not cut: his game's)");
      } else if (hit) {
        VrGameTransform in = k.world;
        in.translate = in.translate + (at + way * (SinksIn * u) - tipAfter);
        k.tip = at + way * (SinksIn * u);
        float speed = vrLength(k.velocity) / u;

        if (stickInto(actor, bone, in)) {
          k.blowAt = actor;
          k.blow   = (15.0f + 2.0f * speed) * (1.0f + k.charge);
          vrNpcTouchKick(actor, at, way, 0.25f);

          // 28/10 (user: small chances to blow up the head or a foot): the head 12 %, a leg or a foot 10 %, charged
          // (the grip held longer) up to 50 % and 40 %
          static uint32_t seed = 0x9E3779B9u;
          seed = seed * 1664525u + 1013904223u;
          float roll = float(seed >> 8) / float(1u << 24);
          int32_t limb = vrNpcTouchCutLimbAt(actor, at);
          bool head = limb == 1 || limb == 2;
          bool leg  = limb >= 7 && limb <= 12;

          if ((head && roll < 0.12f + 0.38f * k.charge) || (leg && roll < 0.10f + 0.30f * k.charge)) {
            vrNpcTouchBlowUp(actor, head ? 1 : limb, at);
            k.blowAt = 0;
          }
          Logger::info(str::format("VR: The thrown knife hits someone at ", speed, " m/s after ", k.flown, " s"));
          return;
        }
      }

      // The world: it falls there
      float fraction = 1.0f;

      k.travelled += vrLength(tipAfter - tipBefore) / u;

      if ((k.travelled > ClearOfPlayer && vrClimbWorldBetween(tipBefore, tipAfter, &fraction)) || k.flown > LongestFlight) {
        k.world.translate = k.world.translate - (tipAfter - tipBefore) * (1.0f - std::clamp(fraction, 0.0f, 1.0f));
        k.stage  = Stage::Fallen;
        k.settle = FallSettles;
        Logger::info(str::format("VR: The thrown knife ", k.flown > LongestFlight ? "flew too long" : "meets the world",
          " after ", k.flown, " s, it falls there"));
      }
    }

  }


  void vrKnifeStuckLeave(uintptr_t actor, uintptr_t bone, const VrGameTransform& weaponWorld, float weaponScale,
      const void* weaponForm) {
    if (g_knife.stage != Stage::None || !actor || !bone || !weaponForm || !compile())
      return;

    g_knife = Knife();
    g_knife.form    = weaponForm;
    g_knife.scale   = weaponScale > 0.01f ? weaponScale : 1.0f;
    g_knife.world   = weaponWorld;
    g_knife.placing = true;

    if (!stickInto(actor, bone, weaponWorld)) {
      g_knife = Knife();
      return;
    }

    Logger::info("VR: The knife is let go of in the wound");
  }


  void vrKnifeThrow(const VrGameTransform& weaponWorld, float weaponScale, const void* weaponForm,
      const VrVector3& bladeBase, const VrVector3& bladeTip, const VrVector3& velocity, float charge) {
    if (g_knife.stage != Stage::None || !weaponForm || !compile())
      return;

    VrVector3 blade = bladeTip - bladeBase;

    if (vrLength(blade) < 1.0f)
      return;

    g_knife = Knife();
    g_knife.form       = weaponForm;
    g_knife.scale      = weaponScale > 0.01f ? weaponScale : 1.0f;
    g_knife.world      = weaponWorld;
    g_knife.tipLocal   = vrTranspose(weaponWorld.rotate) * (bladeTip - weaponWorld.translate);
    g_knife.bladeLocal = vrTranspose(weaponWorld.rotate) * blade;
    g_knife.velocity   = velocity;
    g_knife.tip        = bladeTip;
    g_knife.charge     = std::clamp(charge, 0.0f, 1.0f);
    g_knife.stage      = Stage::Flying;
    g_knife.placing    = true;

    Logger::info(str::format("VR: The knife is thrown at ", vrLength(velocity) / VrGameUnitsPerMetre, " m/s, charged ",
      int(g_knife.charge * 100.0f), " %"));
  }


  bool vrKnifeStuck() {
    return g_knife.stage != Stage::None;
  }


  bool vrKnifeStuckAt(VrVector3& at) {
    VrGameTransform world;

    if (!hasRef() || g_knife.stage == Stage::Taking || g_knife.stage == Stage::Handing || !placed(world))
      return false;

    // Fallen, its body is where the game has it
    if (g_knife.stage == Stage::Fallen && g_knife.settle <= 0.0f) {
      uintptr_t root = get3D(g_knife.ref);

      if (!root)
        return false;

      at = read<VrVector3>(root, VrGame::ObjectWorldTranslation);
      return true;
    }

    at = world.translate;
    return true;
  }


  void vrKnifeStuckTake(const VrGameCameraPose& hand) {
    if (!hasRef() || g_knife.stage == Stage::Taking || g_knife.stage == Stage::Handing)
      return;

    // 29/10: from where it is now (the wound's place, or where it lies)
    VrGameTransform world;
    uintptr_t root = get3D(g_knife.ref);

    if (g_knife.stage == Stage::Stuck && inWound(world)) {
      g_knife.world = world;
    } else if (g_knife.stage == Stage::Fallen && g_knife.settle <= 0.0f && root) {
      g_knife.world.rotate    = read<VrGameRotation>(root, VrGame::ObjectWorldRotation);
      g_knife.world.translate = read<VrVector3>(root, VrGame::ObjectWorldTranslation);
    }

    // 29/10 (user: taken with the hand, without any effect): the hand closes on it where it is
    if (vrLength(hand.forward) > 0.5f) {
      VrGameRotation back = vrTranspose(handAxes(hand));
      g_knife.grabbedIn.rotate    = back * g_knife.world.rotate;
      g_knife.grabbedIn.translate = back * (g_knife.world.translate - hand.position);
      g_knife.hasGrabbed = true;
      g_knife.settled    = 0.0f;
    }

    g_knife.stage = Stage::Taking;
  }


  void vrKnifeHeldAs(const VrGameCameraPose& hand, const VrGameTransform& weaponWorld) {
    if (vrLength(hand.forward) < 0.5f)
      return;

    VrGameRotation back = vrTranspose(handAxes(hand));
    g_knife.inHand.rotate    = back * weaponWorld.rotate;
    g_knife.inHand.translate = back * (weaponWorld.translate - hand.position);
    g_knife.hasInHand = true;
  }


  void vrKnifeCallBack(const VrVector3& hand) {
    if (!hasRef() || (g_knife.stage != Stage::Stuck && g_knife.stage != Stage::Fallen))
      return;

    VrGameTransform world;

    if (g_knife.stage == Stage::Fallen) {
      uintptr_t root = get3D(g_knife.ref);

      if (!root)
        return;

      world.rotate    = read<VrGameRotation>(root, VrGame::ObjectWorldRotation);
      world.translate = read<VrVector3>(root, VrGame::ObjectWorldTranslation);
    } else if (!inWound(world)) {
      return;
    }

    g_knife.world  = world;
    g_knife.actor  = 0;
    g_knife.stage  = Stage::Returning;
    Logger::info(str::format("VR: The knife is called back, ", vrLength(hand - world.translate) / VrGameUnitsPerMetre, " m away"));
  }


  void vrKnifeSetTarget(uintptr_t bone) {
    g_knifeTarget = bone;
  }


  void vrKnifeStuckOnMainLoop() {
    Knife& k = g_knife;

    // 31/10 (user: throwing the cleaver or the knives hurts him): the knife out of the hand is a body of the game's
    // flying at up to 35 m/s, put at the player and called back to him, and the game's physics hurts whatever such a
    // body strikes past fPhysicsDamageSpeedMin (150 units/s, 2 m/s): no physics damage while it is out of the hand
    // and a second after
    {
      constexpr uintptr_t SpeedMin     = 0x011CE75C;   // fPhysicsDamageSpeedMin's GameSetting
      constexpr uintptr_t SpeedMinName = 0x010553A4;
      static float     kept  = 0.0f;
      static bool      off   = false;
      static ULONGLONG since = 0;
      bool named = VrGameMemory::readable(SpeedMin, 12) && *reinterpret_cast<const uintptr_t*>(SpeedMin + 8) == SpeedMinName;
      ULONGLONG now = GetTickCount64();

      if (k.stage != Stage::None)
        since = now;

      bool want = k.stage != Stage::None || now - since < 1000;

      if (named && want && !off) {
        kept = *reinterpret_cast<float*>(SpeedMin + 4);
        *reinterpret_cast<float*>(SpeedMin + 4) = 1.0e7f;
        off = true;
        Logger::info(str::format("VR: The knife out of the hand: the game's physics damage off (fPhysicsDamageSpeedMin ", kept, ")"));
      } else if (named && !want && off) {
        *reinterpret_cast<float*>(SpeedMin + 4) = kept;
        off = false;
      }
    }

    if (k.stage == Stage::None)
      return;

    // Out of the player's hands as a reference of its own
    if (k.placing) {
      k.placing = false;
      void* knife = nullptr;

      if (!vrNvseForm(g_leaveScript, const_cast<void*>(k.form), knife) || !knife) {
        forget("it could not be placed");
        return;
      }

      k.ref   = reinterpret_cast<uintptr_t>(knife);
      k.refId = read<uint32_t>(k.ref, VrGame::FormId);
      Logger::info(str::format("VR: The knife out of the hand is its own reference (", std::hex, k.refId, ")"));
      vrNvcoopIgnoreRef(k.refId, true, "a knife out of the hand");  // 11/11 (passo 3)
    }

    if (!hasRef()) {
      // 28/10 (a crash: the game had freed it): not lost, back in the inventory
      if (g_backScript && k.form)
        vrNvseRun(g_backScript, const_cast<void*>(k.form));

      forget("it left the world, back in the inventory");
      return;
    }

    // The thrown knife's blow
    if (k.blowAt && g_blowScript) {
      vrNvseRunRefNumbers(g_blowScript, reinterpret_cast<void*>(k.blowAt), k.blow, 0.0f, 0.0f);
      // 10/11 (co-op): the host's NPC hurt too
      vrNetNoteNpcAct(VrNetNpcAct::Damage, k.blowAt, 0.0f, VrVector3 { }, VrVector3 { }, k.blow);
      Logger::info(str::format("VR: The thrown knife deals ", k.blow, " damage"));
      k.blowAt = 0;
    }

    if (k.stage == Stage::Taking) {
      // 29/10 (user: taken back by hand, without the animation): the weapon given back and equipped; the knife out of
      // the hand stays drawn in it until the weapon is in its place
      vrWeaponHandDrawInstantly(k.form);
      vrNvseRun(g_takeScript, reinterpret_cast<void*>(k.ref));
      Logger::info("VR: The knife is taken back into the hand");
      k.stage   = Stage::Handing;
      k.handing = 0.0f;
      return;
    }

    if (k.stage == Stage::Handing && k.remove) {
      if (g_removeScript)
        vrNvseRun(g_removeScript, reinterpret_cast<void*>(k.ref));

      vrNvcoopIgnoreRef(k.refId, false, "a knife out of the hand, deleted");
      Logger::info(str::format("VR: The weapon is in the hand after ", k.handing, " s, the knife out of the hand is deleted"));
      k = Knife();
      return;
    }

    // He bleeds while alive
    if (k.stage == Stage::Stuck && g_bleedScript && same(k.actor, k.actorId)) {
      bool alive = !(reinterpret_cast<IsDeadFn>(read<uintptr_t>(read<uintptr_t>(k.actor, 0), VrGame::ActorIsDeadSlot))(
        k.actor, nullptr, 0) & 0xFF);

      if (alive && (k.bleed += 1.0f / 60.0f) >= BleedEvery) {
        k.bleed = 0.0f;

        if (vrNvseRun(g_bleedScript, reinterpret_cast<void*>(k.actor)))
          vrNetNoteNpcAct(VrNetNpcAct::Damage, k.actor, 0.0f, VrVector3 { }, VrVector3 { }, 3.0f);
      }
    }
  }


  void vrKnifeStuckUpdate(float dt, const VrGameCameraPose* hand) {
    Knife& k = g_knife;
    const float u = VrGameUnitsPerMetre;
    bool tracked = hand && vrLength(hand->forward) > 0.5f;

    // 29/10: where it goes back to: in the hand as it was held (else the hand's centre, as before)
    VrGameTransform held = k.world;

    if (tracked && k.hasInHand)
      held = inTheHand(*hand, k.inHand);
    else if (tracked)
      held.translate = hand->position;

    switch (k.stage) {
      case Stage::None:
      case Stage::Leaving:
        return;

      // 29/10 (user: taken back, it stays away from the hand): in the hand at once, until the weapon is in its place
      case Stage::Taking:
      case Stage::Handing: {
        // 29/10 (user: taken with the hand, without any effect): held where the hand closed on it, settling into the
        // hold over this long (s)
        constexpr float SettleIntoHand = 0.3f;
        k.settled = std::min(k.settled + dt / SettleIntoHand, 1.0f);

        if (tracked && k.hasGrabbed && k.settled < 1.0f) {
          VrGameTransform grabbed = inTheHand(*hand, k.grabbedIn);
          float s = k.settled * k.settled * (3.0f - 2.0f * k.settled);
          k.world.translate = grabbed.translate + (held.translate - grabbed.translate) * s;
          k.world.rotate = vrGameRotationFromQuaternion(vrSlerp(vrQuaternionFromGameRotation(grabbed.rotate),
            vrQuaternionFromGameRotation(held.rotate), s));
          drive(k.world.translate, dt);
        } else if (tracked) {
          k.world = held;
          drive(k.world.translate, dt);
        }

        // The weapon takes its place once it is settled in the hold
        if (k.stage == Stage::Handing) {
          k.handing += dt;
          k.remove = k.remove || (k.settled >= 1.0f && vrWeaponHandSettled(k.form)) || k.handing > 3.0f;
        }
        return;
      }

      case Stage::Flying:
        fly(dt);
        drive(k.world.translate, dt);
        return;

      case Stage::Stuck: {
        VrGameTransform world;

        if (!inWound(world)) {
          // He is gone (unloaded): it falls where it is
          k.stage  = Stage::Fallen;
          k.settle = 0.0f;
          Logger::info("VR: The one the knife was in is gone, it falls");
          return;
        }

        drive(world.translate, dt);

        if (!k.logged) {
          k.logged = true;
          Logger::info("VR: The stuck knife is kept in the wound, drawn there and its body driven there");
        }

        return;
      }

      case Stage::Fallen:
        // Its body brought to where it fell, then left to the game
        if (k.settle > 0.0f) {
          k.settle -= dt;
          drive(k.world.translate, dt);
        }

        return;

      case Stage::Returning: {
        if (!tracked)
          return;

        VrVector3 to = held.translate - k.world.translate;
        float distance = vrLength(to);

        // 29/10 (user: coming back, as pulling it out of a wound: right into the hand, no animation, the arm not
        // turned): caught 12 cm from its place, the hand closes on it where it is, and it settles into the hold as a
        // knife taken from a wound does
        constexpr float CaughtNear = 0.12f;

        if (distance < CaughtNear * u) {
          VrGameRotation back = vrTranspose(handAxes(*hand));
          k.grabbedIn.rotate    = back * k.world.rotate;
          k.grabbedIn.translate = back * (k.world.translate - hand->position);
          k.hasGrabbed = true;
          k.settled    = 0.0f;
          k.stage      = Stage::Taking;
          return;
        }

        // 29/10 (user: back exactly as it is held): the same share of the way and of the turn each frame
        float share = std::min(ComesBack * u * dt, distance) / std::max(distance, 1e-3f);
        k.world.translate = k.world.translate + to * share;
        k.world.rotate = vrGameRotationFromQuaternion(vrSlerp(vrQuaternionFromGameRotation(k.world.rotate),
          vrQuaternionFromGameRotation(held.rotate), share));
        drive(k.world.translate, dt);
        return;
      }
    }
  }


  // 10/11 (user: "the knife stuck, only for whoever stuck it"): ours stuck in a body, for the other player's game: the
  // body's id and kind, where it was, the bone, the knife's root in the bone's frame, the knife's kind
  bool vrKnifeStuckShare(uint32_t& actorId, uint32_t& actorBase, VrVector3& actorAt, char* bone, size_t boneSize,
                         VrGameTransform& inBone, uint32_t& knifeBase) {
    const Knife& k = g_knife;

    if (k.stage != Stage::Stuck || !k.actor || !k.form || !VrGameMemory::readable(k.actor, VrGame::RefLocation + sizeof(VrVector3)))
      return false;

    actorId = k.actorId;
    uintptr_t base = read<uintptr_t>(k.actor, VrGame::RefBaseForm);
    actorBase = base && VrGameMemory::readable(base, VrGame::FormId + 4) ? read<uint32_t>(base, VrGame::FormId) : 0;
    actorAt = read<VrVector3>(k.actor, VrGame::RefLocation);
    std::strncpy(bone, k.bone, boneSize - 1);
    bone[boneSize - 1] = 0;
    inBone = k.inBone;
    knifeBase = read<uint32_t>(reinterpret_cast<uintptr_t>(k.form), VrGame::FormId);
    return true;
  }


  void vrKnifeStuckPose() {
    Knife& k = g_knife;

    // 29/10: taken, drawn in the hand until the weapon is equipped
    if (!hasRef() || (k.stage == Stage::Fallen && k.settle <= 0.0f))
      return;

    VrGameTransform world;
    uintptr_t root = get3D(k.ref);

    if (!root || !placed(world))
      return;

    write(root, VrGame::ObjectWorldRotation, world.rotate);
    write(root, VrGame::ObjectWorldTranslation, world.translate);
    write(root, VrGame::ObjectWorldScale, k.scale);
    refreshBelow(root, 0);
  }

}
