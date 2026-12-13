#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_npc_jiggle.h"
#include "vr_npc_touch.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  namespace {

    using Get3DFn        = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    using IsActorFn      = uint32_t  (__fastcall*)(uintptr_t reference, void* unused);
    using GetScaleFn     = float     (__fastcall*)(uintptr_t reference, void* unused);
    using ObjectUpdateFn = void      (__fastcall*)(uintptr_t object, void* unused, void* updateData);

    struct ZeroUpdateData {
      uint8_t bytes[24] = { };
    };

    // MODWVR's table (0x108E14F0): the bone, breast 0 or butt 1
    struct SoftBone {
      const char* name;
      uint32_t    kind;
    };

    constexpr SoftBone SoftBones[] = {
      { "Bip01 L Breast", 0 }, { "Bip01 R Breast", 0 }, { "Bip01 Breasts", 0 },
      { "Bip01 L Butt",   1 }, { "Bip01 R Butt",   1 }, { "Bip01 Butt",    1 },
    };

    // §3.3 per kind: frequency (Hz), damping, how far into the body (m); the standing weight and the way out of the
    // body in the bone's axes (from MODWVR's quaternions (0.064811, -0.70413, -0.064812, 0.70413) and (0, -0.707106, 0,
    // 0.707107))
    constexpr float     Frequency[2] = { 3.0f, 3.6f };
    constexpr float     Damping[2]   = { 0.30f, 0.36f };
    constexpr float     Sink[2]      = { 0.004f, 0.005f };
    constexpr VrVector3 RestWeight[2] = { { -9.6452f, -1.7907f, 0.0f }, { -9.81f, 0.0f, 0.0f } };
    constexpr VrVector3 OutOfBody[2]  = { { -0.1825f, 0.9832f, 0.0f }, { 0.0f, -1.0f, 0.0f } };
    // §3.5 a holding hand counts within this of the bone (game units)
    constexpr float     HoldRadius[2] = { 7.0f, 9.0f };

    constexpr float    Cap         = 0.03f;
    constexpr float    HeldCap     = 0.045f;
    constexpr float    MaxAccel    = 400.0f;
    constexpr float    AccelEase   = 0.03f;
    constexpr float    Jump        = 60.0f;     // units in a frame: the acceleration's history forgotten
    constexpr float    SubStep     = 0.002f;
    constexpr uint32_t SkinEvery   = 180;       // frames
    constexpr uint32_t ScanEvery   = 8;         // frames
    constexpr float    Near        = 260.0f;    // units, the bound's surface from the player
    constexpr uint32_t MostPeople  = 8;
    constexpr uint32_t MaxListed   = 4096;
    constexpr float    AdultPelvis = 0.78f;     // m over the feet, at a scale over 0.85

    constexpr uintptr_t ImageFirst = 0x00400000, ImageEnd = 0x01400000, CodeFirst = 0x00401000, CodeEnd = 0x00FE0000;
    constexpr uintptr_t GetScale   = 0x00567400;

    struct Slot {
      uintptr_t      bone = 0;
      uint32_t       kind = 0;
      bool           active = false;
      VrVector3      x, v;              // m, the bone's axes
      VrVector3      prevVel, acc;      // m/s, m/s^2, world
      bool           histValid = false;
      VrVector3      prevRest;          // u, world
      bool           hasPrev = false;
      VrVector3      target;            // m, the bone's axes
      float          w = 0.0f;
      float          pressDepth = 0.0f; // m
      VrVector3      pressN;            // the bone's axes
      int32_t        holdHand = -1;
      VrVector3      holdLocal;         // the held point in the bone's frame (u)
    };

    // ---- 07/11 (user: "the logic of touching the NPCs, MODWVR's"): its touch (fnv-re/modwvr-exato-npc-toque-balanco-
    // feridas.md §1.1 to §1.3, 0x1021FBD0, 0x102215D0, 0x1021EE00): 14 bones, 9 capsules (no legs), 10 segments each a
    // spring about its pivot, kicked by the hands that come into the body; the person never moved nor knocked down
    constexpr const char* SwingBoneNames[14] = {
      "Bip01 Pelvis", "Bip01 Spine", "Bip01 Spine1", "Bip01 Spine2", "Bip01 Neck", "Bip01 Head",
      "Bip01 L UpperArm", "Bip01 L Forearm", "Bip01 L Hand", "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 R Hand",
      "Bip01 L Clavicle", "Bip01 R Clavicle",
    };

    enum SwingBone : uint32_t { BPelvis, BSpine, BSpine1, BSpine2, BNeck, BHead, BLUpper, BLFore, BLHand, BRUpper, BRFore, BRHand,
      BLClav, BRClav, SwingBoneCount };

    // MODWVR's table 0x108E1260: parent, mass share, limit (degrees), Hz, damping, pivot, bone A (weight), bone B (weight)
    struct SwingSegment {
      int32_t  parent;
      float    share, limit, hz, zeta;
      uint32_t pivot;
      uint32_t a;
      float    wa;
      int32_t  b;
      float    wb;
    };

    constexpr SwingSegment Segments[10] = {
      { -1, 0.55f, 28.0f, 1.6f, 0.45f, BSpine,  BSpine,  0.55f, BSpine1, 0.45f },   // torso
      {  0, 0.08f, 35.0f, 2.2f, 0.40f, BHead,   BHead,   0.70f, BNeck,   0.30f },   // head
      {  0, 0.03f, 45.0f, 2.0f, 0.40f, BLUpper, BLUpper, 1.0f,  -1, 0.0f },        // L upper arm
      {  2, 0.02f, 50.0f, 2.4f, 0.40f, BLFore,  BLFore,  1.0f,  -1, 0.0f },        // L forearm
      {  3, 0.01f, 50.0f, 3.0f, 0.35f, BLHand,  BLHand,  1.0f,  -1, 0.0f },        // L hand
      {  0, 0.03f, 45.0f, 2.0f, 0.40f, BRUpper, BRUpper, 1.0f,  -1, 0.0f },        // R upper arm
      {  5, 0.02f, 50.0f, 2.4f, 0.40f, BRFore,  BRFore,  1.0f,  -1, 0.0f },        // R forearm
      {  6, 0.01f, 50.0f, 3.0f, 0.35f, BRHand,  BRHand,  1.0f,  -1, 0.0f },        // R hand
      {  0, 0.03f, 20.0f, 2.4f, 0.45f, BLClav,  BLClav,  1.0f,  -1, 0.0f },        // L shoulder
      {  0, 0.03f, 20.0f, 2.4f, 0.45f, BRClav,  BRClav,  1.0f,  -1, 0.0f },        // R shoulder
    };

    // MODWVR's capsules 0x108E1418: segment, from, to (or along a bone's way, this long), radius (units, times the scale)
    struct SwingCapsule {
      uint32_t segment;
      uint32_t from, to;
      bool     extend;    // from + way(from - to) * length
      float    length;
      float    radius;
    };

    constexpr SwingCapsule Capsules[9] = {
      { 0, BPelvis, BSpine, false, 0.0f, 10.0f },
      { 0, BSpine,  BNeck,  false, 0.0f, 11.0f },
      { 1, BHead,   BNeck,  true, 16.0f,  7.5f },
      { 2, BLUpper, BLFore, false, 0.0f,  4.0f },
      { 3, BLFore,  BLHand, false, 0.0f,  3.3f },
      { 4, BLHand,  BLFore, true,  9.0f,  3.0f },
      { 5, BRUpper, BRFore, false, 0.0f,  4.0f },
      { 6, BRFore,  BRHand, false, 0.0f,  3.3f },
      { 7, BRHand,  BRFore, true,  9.0f,  3.0f },
    };

    // [ArmPhysics] fMass (kg), fRestitution; the impulse's floor and ceiling (m/s); the kick's reach (u) and fall
    constexpr float HandMass = 4.0f, GunMass = 2.0f, Restitution = 0.2f;
    constexpr float KickFloor = 1.3f, KickCeiling = 4.3f, KickMinR2 = 36.0f, KickFall = 0.45f, SwingMax = 12.0f;
    constexpr float SwingStep = 0.008f;

    struct Person {
      uintptr_t         actor = 0;
      uint32_t          formId = 0;
      uintptr_t         root = 0;
      std::vector<Slot> slots;
      uintptr_t         spine2 = 0, pelvis = 0;
      uint32_t          nextSkin = 0;
      bool              anySkinned = false;
      bool              adult = false;
      bool              seen = false;
      // the touch's swing
      bool              bonesOk = false;
      uintptr_t         bones[SwingBoneCount] = { };
      float             mass = 80.0f;
      VrVector3         ang[10], vel[10];
      VrVector3         prevSeg[10];
      bool              hasPrevSeg = false;
    };

    // A bone moved for the eyes: its own place as the game had it
    struct Moved {
      uintptr_t      bone;
      VrVector3      local;
      bool           turned = false;
      VrGameRotation rotate;
      // 10/11 (a crash in the game's heap: something given back into a node freed meanwhile): what we wrote, given
      // back only while it is still there
      VrGameRotation wroteTurn;
      VrVector3      wroteAt;
    };

    bool                g_enabled = true;
    // 07/11: MODWVR's touch swing on (the touch module's own slaps, pushes and hand stops off then)
    // 10/11 (user: his face turns before the hand gets there): MODWVR's touch swing off, the player's own touch instead
    bool                g_swing   = false;
    std::vector<Person> g_people;
    std::vector<Moved>  g_moved;
    uint32_t            g_frame = 0;
    bool                g_gripWas[2] = { };
    uint32_t            g_logs = 0;

    template<typename T>
    T read(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    template<typename T>
    void write(uintptr_t base, uintptr_t offset, const T& value) {
      std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(value));
    }

    VrVector3 position(uintptr_t node) { return read<VrVector3>(node, VrGame::ObjectWorldTranslation); }
    VrGameRotation rotation(uintptr_t node) { return read<VrGameRotation>(node, VrGame::ObjectWorldRotation); }

    bool finite(const VrVector3& v) {
      return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    void refresh(uintptr_t node) {
      ZeroUpdateData data;
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, &data);
    }

    // 07/11 (a crash calling through a process list entry that was no reference): a method is called only when the
    // object's table is in the game's image and the entry there is the game's code
    bool callable(uintptr_t object, uintptr_t offset) {
      if (!object || !VrGameMemory::readable(object, 4))
        return false;

      uintptr_t table = read<uintptr_t>(object, 0);

      if (table < ImageFirst || table >= ImageEnd || !VrGameMemory::readable(table + offset, 4))
        return false;

      uintptr_t fn = read<uintptr_t>(table, offset);
      return fn >= CodeFirst && fn < CodeEnd;
    }

    template<typename Fn>
    Fn method(uintptr_t object, uintptr_t offset) {
      return reinterpret_cast<Fn>(read<uintptr_t>(read<uintptr_t>(object, 0), offset));
    }

    bool isActor(uintptr_t ref) {
      return callable(ref, VrGame::RefIsActorSlot) && (method<IsActorFn>(ref, VrGame::RefIsActorSlot)(ref, nullptr) & 0xFF) != 0;
    }

    uintptr_t root3D(uintptr_t actor) {
      if (!callable(actor, VrGame::RefGet3DSlot))
        return 0;

      uintptr_t root = method<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
      return root && VrGameMemory::readable(root, VrGame::ObjectWorldScale + 4) ? vrGameAsNode(root) : 0;
    }

    uintptr_t playerRef() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
    }

    // §3.7: every 8 frames, the people (high process) within 260 units, the 8 nearest
    std::vector<uintptr_t> scan(const VrVector3& from) {
      std::vector<std::pair<float, uintptr_t>> found;

      if (!VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return { };

      auto actors = read<const uintptr_t*>(VrGame::ProcessActors, 0);
      auto end    = read<uint32_t>(VrGame::ProcessHighEnd, 0);

      if (!actors || end > MaxListed || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t)))
        return { };

      for (uint32_t i = 0; i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || !VrGameMemory::readable(actor, VrGame::RefLocation + sizeof(VrVector3)) || !isActor(actor))
          continue;

        float d = vrLength(read<VrVector3>(actor, VrGame::RefLocation) - from);

        if (std::isfinite(d) && d < Near + 60.0f)
          found.push_back({ d, actor });
      }

      std::sort(found.begin(), found.end(), [] (const auto& a, const auto& b) { return a.first < b.first; });
      std::vector<uintptr_t> result;

      for (size_t i = 0; i < found.size() && result.size() < MostPeople; i++)
        result.push_back(found[i].second);

      return result;
    }

    // §3.3 the slots, when the person is first seen or its 3D made again
    void makeSlots(Person& p) {
      p.slots.clear();
      p.spine2 = vrFindGameObject(p.root, "Bip01 Spine2", 64);
      p.pelvis = vrFindGameObject(p.root, "Bip01 Pelvis", 64);
      p.nextSkin = 0;
      p.anySkinned = false;
      p.adult = false;

      if (!p.spine2 || !p.pelvis)
        return;

      for (const SoftBone& b : SoftBones) {
        uintptr_t bone = vrFindGameObject(p.root, b.name, 64);

        if (!bone || !read<uintptr_t>(bone, VrGame::ObjectParent))
          continue;

        Slot s;
        s.bone = bone;
        s.kind = b.kind;
        p.slots.push_back(s);
      }

      if (!p.slots.empty() && g_logs < 30) {
        g_logs++;
        Logger::info(str::format("VR: Soft bodies: ", p.slots.size(), " soft bones on 0x", std::hex, p.actor, std::dec));
      }
    }

    // §3.4 the worn meshes skinned to a slot's bone (MODWVR: their triangles within 30 units of Spine2 or the pelvis)
    void skinTest(Person& p) {
      for (Slot& s : p.slots)
        s.active = false;

      p.anySkinned = false;

      vrVisitGameObjects(p.root, 40, [&] (uintptr_t node, uint32_t) {
        uintptr_t table = read<uintptr_t>(node, 0);
        uintptr_t asGeometry = table && VrGameMemory::readable(table + VrGame::ObjectGetAsGeometrySlot, 4)
          ? read<uintptr_t>(table, VrGame::ObjectGetAsGeometrySlot) : 0;

        if (asGeometry < CodeFirst || asGeometry >= CodeEnd)
          return;

        uintptr_t geometry = reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(asGeometry)(node, nullptr);

        if (!geometry || !VrGameMemory::readable(geometry, VrGame::GeometrySkinInstance + 4))
          return;

        uintptr_t skin = read<uintptr_t>(geometry, VrGame::GeometrySkinInstance);

        if (!skin || !VrGameMemory::readable(skin, VrGame::SkinInstanceBones + 4))
          return;

        uintptr_t data  = read<uintptr_t>(skin, VrGame::SkinInstanceData);
        uintptr_t bones = read<uintptr_t>(skin, VrGame::SkinInstanceBones);

        if (!data || !bones || !VrGameMemory::readable(data, VrGame::SkinDataBoneCount + 4))
          return;

        uint32_t count = std::min(read<uint32_t>(data, VrGame::SkinDataBoneCount), 256u);

        if (!VrGameMemory::readable(bones, count * 4))
          return;

        for (uint32_t i = 0; i < count; i++) {
          uintptr_t bone = read<uintptr_t>(bones, 4 * i);

          for (Slot& s : p.slots) {
            if (s.bone == bone) {
              s.active = true;
              p.anySkinned = true;
            }
          }
        }
      });
    }

    // §3.6 the integrator (0x1021A270), metres, the bone's axes
    void integrate(Slot& s, const VrGameRotation& Rw, const VrVector3& vel, float dt) {
      float h = std::clamp(dt, 0.0025f, 0.04f);
      VrVector3 a = s.histValid ? (vel - s.prevVel) * (1.0f / h) : VrVector3 { };
      float al = vrLength(a);

      if (al > MaxAccel)
        a = a * (MaxAccel / al);

      s.prevVel   = vel;
      s.histValid = true;
      s.acc = s.acc + (a - s.acc) * (h / (h + AccelEase));

      float om = 2.0f * 3.14159265f * Frequency[s.kind];
      float zeta = Damping[s.kind];
      float lim = s.pressDepth > 0.0f ? std::max(-Sink[s.kind], vrDot(s.pressN, s.x) - s.pressDepth) : 1e9f;
      uint32_t n = std::max(1u, uint32_t(std::ceil(h / SubStep)));
      float step = h / float(n);
      VrGameRotation RwT = vrTranspose(Rw);
      VrVector3 felt = RwT * (VrVector3 { 0.0f, 0.0f, -9.81f } - s.acc) - RestWeight[s.kind];
      VrVector3 out = OutOfBody[s.kind];

      for (uint32_t k = 0; k < n; k++) {
        VrVector3 F = felt - s.x * (om * om) - s.v * (2.0f * zeta * om);

        if (s.w > 0.0f) {
          float kk = 44.0f * s.w;
          F = F + (s.target - s.x) * (kk * kk) - s.v * (1.4f * kk);
        }

        s.v = s.v + F * step;
        s.x = s.x + s.v * step;

        // 1) the hand's plane
        float p = vrDot(s.pressN, s.x) - lim;

        if (s.pressDepth > 0.0f && p > 0.0f) {
          s.x = s.x - s.pressN * p;
          float vn = vrDot(s.v, s.pressN);

          if (vn > 0.0f)
            s.v = s.v - s.pressN * vn;
        }

        // 2) its length, bouncing back at -0.6
        float cap = s.w > 0.0f ? std::max(HeldCap, Cap) : Cap;
        float r = vrLength(s.x);

        if (r > cap) {
          VrVector3 u = s.x * (1.0f / r);
          s.x = u * cap;
          float vr = vrDot(u, s.v);

          if (vr > 0.0f)
            s.v = s.v - u * (1.6f * vr);
        }

        // 3) not into the body
        float d = -vrDot(out, s.x);

        if (d > Sink[s.kind]) {
          s.x = s.x + out * (d - Sink[s.kind]);
          float vd = -vrDot(out, s.v);

          if (vd > 0.0f)
            s.v = s.v + out * vd;
        }
      }

      s.pressDepth = 0.0f;
      s.w = 0.0f;

      if (!finite(s.x) || !finite(s.v)) {
        s.x = s.v = VrVector3 { };
        s.histValid = false;
      }
    }

    // ---- the touch's swing (MODWVR §1)

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 closestOn(const VrVector3& a, const VrVector3& b, const VrVector3& p) {
      VrVector3 ab = b - a;
      float l2 = std::max(vrDot(ab, ab), 1e-4f);
      float t = std::clamp(vrDot(p - a, ab) / l2, 0.0f, 1.0f);
      return a + ab * t;
    }

    VrGameRotation axisAngle(const VrVector3& r) {
      float angle = vrLength(r);
      VrGameRotation m;
      m.m[0][0] = 1.0f; m.m[0][1] = 0.0f; m.m[0][2] = 0.0f;
      m.m[1][0] = 0.0f; m.m[1][1] = 1.0f; m.m[1][2] = 0.0f;
      m.m[2][0] = 0.0f; m.m[2][1] = 0.0f; m.m[2][2] = 1.0f;

      if (angle < 1e-6f)
        return m;

      VrVector3 k = r * (1.0f / angle);
      float c = std::cos(angle), s = std::sin(angle), t = 1.0f - c;
      m.m[0][0] = c + t * k.x * k.x;        m.m[0][1] = t * k.x * k.y - s * k.z;  m.m[0][2] = t * k.x * k.z + s * k.y;
      m.m[1][0] = t * k.x * k.y + s * k.z;  m.m[1][1] = c + t * k.y * k.y;        m.m[1][2] = t * k.y * k.z - s * k.x;
      m.m[2][0] = t * k.x * k.z - s * k.y;  m.m[2][1] = t * k.y * k.z + s * k.x;  m.m[2][2] = c + t * k.z * k.z;
      return m;
    }

    // §1.1 the bones, all twelve first with a parent (MODWVR's 0x102199F0), the mass 80 s^3
    void findSwingBones(Person& p) {
      p.bonesOk = true;

      for (uint32_t i = 0; i < SwingBoneCount; i++) {
        p.bones[i] = vrFindGameObject(p.root, SwingBoneNames[i], 64);

        if (i < 12 && (!p.bones[i] || !read<uintptr_t>(p.bones[i], VrGame::ObjectParent)))
          p.bonesOk = false;
      }

      for (uint32_t s = 0; s < 10; s++)
        p.ang[s] = p.vel[s] = VrVector3 { };

      p.hasPrevSeg = false;

      if (p.bonesOk) {
        float rs = read<float>(p.root, VrGame::ObjectWorldScale);
        rs = rs > 0.3f && rs < 3.0f ? rs : 1.0f;
        float s = std::clamp(vrLength(position(p.bones[BNeck]) - position(p.bones[BPelvis])) / rs / 39.0f, 0.6f, 1.8f);
        p.mass = 80.0f * s * s * s;
      }
    }

    // §1.3 0x1021EE00: the touch into the bones, up four levels, each 0.45 of the last, in the pivot's parent's frame
    void kick(Person& p, int32_t seg, const VrVector3& at, const VrVector3& v) {
      float w = 1.0f;

      for (uint32_t level = 0; seg >= 0 && level < 4; level++) {
        const SwingSegment& S = Segments[seg];
        VrVector3 r = at - position(p.bones[S.pivot]);
        VrVector3 om = cross(r, v) * (w / std::max(KickMinR2, vrDot(r, r)));
        uintptr_t parent = read<uintptr_t>(p.bones[S.a], VrGame::ObjectParent);

        if (parent)
          om = vrTranspose(rotation(parent)) * om;

        p.vel[seg] = p.vel[seg] + om;
        float l = vrLength(p.vel[seg]);

        if (l > SwingMax)
          p.vel[seg] = p.vel[seg] * (SwingMax / l);

        w *= KickFall;
        seg = S.parent;
      }
    }

    struct HandSphere {
      VrVector3 p, vel;
      float     r;
      uint32_t  type;   // 0 left hand, 1 right hand, 2 the weapon
    };

    // §1.3 0x102215D0 the touch on one living person, then its springs (8 ms steps) and their turns on the bones
    void swing(Person& p, const std::vector<HandSphere>& spheres, const bool skip[3], float dt) {
      const float U = VrGameUnitsPerMetre;
      float rs = read<float>(p.root, VrGame::ObjectWorldScale);
      rs = rs > 0.3f && rs < 3.0f ? rs : 1.0f;

      VrVector3 A[9], B[9];
      float R[9];

      for (uint32_t c = 0; c < 9; c++) {
        const SwingCapsule& C = Capsules[c];
        A[c] = position(p.bones[C.from]);

        if (C.extend) {
          VrVector3 d = A[c] - position(p.bones[C.to]);
          float l = vrLength(d);
          d = l > 1e-3f ? d * (1.0f / l) : VrVector3 { 0.0f, 0.0f, 1.0f };
          B[c] = A[c] + d * (C.length * rs);
        } else {
          B[c] = position(p.bones[C.to]);
        }

        R[c] = C.radius * rs;
      }

      VrVector3 segPos[10], segVel[10];

      for (uint32_t s = 0; s < 10; s++) {
        segPos[s] = position(p.bones[Segments[s].pivot]);
        segVel[s] = p.hasPrevSeg ? (segPos[s] - p.prevSeg[s]) * (1.0f / dt) : VrVector3 { };
      }

      VrVector3 spine1 = position(p.bones[BSpine1]);

      struct Best { float v = 0.0f; VrVector3 at, n; };
      Best best[10][3];

      for (const HandSphere& h : spheres) {
        if (skip[h.type] || vrDot(h.p - spine1, h.p - spine1) > 12100.0f)
          continue;

        // the deepest capsule (MODWVR: the skin's triangles; here its capsule's surface)
        float depth = 0.0f;
        int32_t hit = -1;
        VrVector3 n, at;

        for (uint32_t c = 0; c < 9; c++) {
          VrVector3 q = closestOn(A[c], B[c], h.p);
          VrVector3 d = h.p - q;
          float dist = vrLength(d);
          float into = h.r + R[c] - dist;

          if (into > depth && dist > 0.001f) {
            depth = into;
            hit = int32_t(c);
            n = d * (1.0f / dist);
            at = q + n * R[c];
          }
        }

        if (hit < 0)
          continue;

        uint32_t seg = Capsules[hit].segment;
        float vin = std::max(-vrDot(h.vel - segVel[seg], n), 0.0f);
        float m = HandMass + (h.type == 2 ? GunMass : 0.0f);
        float M = p.mass * Segments[seg].share;
        float v = (1.0f + Restitution) * m / (m + M) * vin;
        v = std::max(v, std::min(KickFloor * U, 0.25f * depth / dt));
        v = std::min(v, KickCeiling * U);
        Best& b = best[seg][h.type];

        if (v > b.v) {
          b.v  = v;
          b.at = at;
          b.n  = n;
        }
      }

      for (uint32_t s = 0; s < 10; s++)
        for (uint32_t t = 0; t < 3; t++)
          if (best[s][t].v > 0.0f)
            kick(p, int32_t(s), best[s][t].at, best[s][t].n * -best[s][t].v);

      for (uint32_t s = 0; s < 10; s++)
        p.prevSeg[s] = segPos[s];

      p.hasPrevSeg = true;

      // The springs
      uint32_t nsub = std::max(1u, uint32_t(std::ceil(dt / SwingStep)));
      float h = dt / float(nsub);
      VrVector3 rot[SwingBoneCount];
      bool any = false;

      for (uint32_t s = 0; s < 10; s++) {
        const SwingSegment& S = Segments[s];
        float w0 = 6.28319f * S.hz, c = 2.0f * S.zeta * w0, cap = S.limit * 0.0174533f;

        for (uint32_t k = 0; k < nsub; k++) {
          p.vel[s] = p.vel[s] + (p.ang[s] * (-w0 * w0) - p.vel[s] * c) * h;
          p.ang[s] = p.ang[s] + p.vel[s] * h;
          float a = vrLength(p.ang[s]);

          if (a > cap) {
            p.ang[s] = p.ang[s] * (cap / a);
            VrVector3 d = p.ang[s] * (1.0f / cap);
            float out = vrDot(p.vel[s], d);

            if (out > 0.0f)
              p.vel[s] = p.vel[s] - d * out;
          }
        }

        if (vrLength(p.ang[s]) < 0.0008f && vrLength(p.vel[s]) < 0.02f) {
          p.ang[s] = p.vel[s] = VrVector3 { };
          continue;
        }

        any = true;
        rot[S.a] = rot[S.a] + p.ang[s] * S.wa;

        if (S.b >= 0)
          rot[S.b] = rot[S.b] + p.ang[s] * S.wb;
      }

      if (!any)
        return;

      // The turns on the bones for the eyes (each in its parent's space), put back at the frame's end; the spine's
      // subtree updated once
      for (uint32_t b = 1; b < SwingBoneCount; b++) {
        if (vrLength(rot[b]) < 1e-5f || !p.bones[b])
          continue;

        VrGameRotation local = read<VrGameRotation>(p.bones[b], VrGame::ObjectLocalRotation);
        Moved m;
        m.bone   = p.bones[b];
        m.local  = read<VrVector3>(p.bones[b], VrGame::ObjectLocalTranslation);
        m.turned = true;
        m.rotate = local;
        write(p.bones[b], VrGame::ObjectLocalRotation, axisAngle(rot[b]) * local);
        m.wroteTurn = read<VrGameRotation>(p.bones[b], VrGame::ObjectLocalRotation);
        g_moved.push_back(m);
      }

      refresh(p.bones[BSpine]);
    }

    // §3.4 / §3.5 one person this frame
    void update(Person& p, const VrNpcTouchHand hands[2], const bool gripRise[2], float dt) {
      const float U = VrGameUnitsPerMetre;

      if (g_frame >= p.nextSkin) {
        p.nextSkin = g_frame + SkinEvery;
        skinTest(p);
      }

      if (!p.adult) {
        float rs = read<float>(p.root, VrGame::ObjectWorldScale);

        if (!(rs > 0.3f && rs < 3.0f))
          rs = 1.0f;

        float h = (position(p.pelvis).z - read<VrVector3>(p.actor, VrGame::RefLocation).z) / U / rs;

        if (h > AdultPelvis && rs > 0.85f)
          p.adult = true;
        else if (rs > 0.85f && callable(p.actor, 0) ) {
          static const uint8_t Prologue[] = { 0x55, 0x8B, 0xEC };
          static const bool scaleCallable = VrGameMemory::matches(GetScale, Prologue, sizeof(Prologue));
          float sc = scaleCallable ? reinterpret_cast<GetScaleFn>(GetScale)(p.actor, nullptr) : 0.0f;
          // (MODWVR: dead or down only; standing, the pelvis decides)
          if (h <= 0.5f && sc > 0.85f && sc < 20.0f)
            p.adult = true;
        }
      }

      bool enabled = p.anySkinned && p.adult;

      for (Slot& s : p.slots) {
        if (!enabled || !s.active) {
          s.hasPrev = false;
          s.x = s.v = VrVector3 { };
          continue;
        }

        uintptr_t P = read<uintptr_t>(s.bone, VrGame::ObjectParent);

        if (!P)
          continue;

        VrGameRotation Rp = rotation(P);
        VrVector3 Pp = position(P);
        float sp = read<float>(P, VrGame::ObjectWorldScale);
        sp = sp > 0.05f ? sp : 1.0f;
        VrGameRotation Rl = read<VrGameRotation>(s.bone, VrGame::ObjectLocalRotation);
        VrVector3 tl = read<VrVector3>(s.bone, VrGame::ObjectLocalTranslation);
        VrVector3 rest = Pp + Rp * (tl * sp);
        VrGameRotation Rw = Rp * Rl;

        if (!finite(rest))
          continue;

        VrVector3 vel;

        if (s.hasPrev) {
          VrVector3 d = rest - s.prevRest;

          if (vrLength(d) < Jump)
            vel = d * (1.0f / (std::max(dt, 1e-4f) * U));
          else
            s.histValid = false;
        } else {
          s.histValid = false;
        }

        s.prevRest = rest;
        s.hasPrev  = true;

        // A pressing hand (MODWVR's contact solver: the skin's depth there and the contact's normal): the palm within the
        // bone's reach, its depth in metres, the normal from the body to the hand
        VrGameRotation RwT = vrTranspose(Rw);
        VrVector3 swung = rest + Rw * (s.x * U);

        for (uint32_t h = 0; h < 2; h++) {
          if (!hands[h].tracked || s.holdHand == int32_t(h))
            continue;

          VrVector3 away = swung - hands[h].palm;
          float dist = vrLength(away);
          float depth = (HoldRadius[s.kind] - dist) / U;

          if (dist > 1e-3f && depth > s.pressDepth) {
            s.pressDepth = depth;
            s.pressN = RwT * (away * (-1.0f / dist));
          }
        }

        // A holding hand: its grip closed near the bone takes it; the best of the two each frame
        float best = 0.0f;

        for (uint32_t h = 0; h < 2; h++) {
          if (!hands[h].tracked || !hands[h].grip) {
            if (s.holdHand == int32_t(h))
              s.holdHand = -1;
            continue;
          }

          if (s.holdHand < 0 && gripRise[h] && vrLength(hands[h].palm - rest) < HoldRadius[s.kind] * 1.5f) {
            s.holdHand  = int32_t(h);
            s.holdLocal = RwT * (hands[h].palm - rest);
          }

          if (s.holdHand != int32_t(h))
            continue;

          VrVector3 gw = rest + Rw * s.holdLocal;
          float w = std::clamp(1.2f * (1.0f - vrLength(gw - rest) / HoldRadius[s.kind]), 0.0f, 1.0f);

          if (w <= best)
            continue;

          best = w;
          VrVector3 t = RwT * ((hands[h].palm - gw) * (1.0f / (std::max(0.35f, w) * U)));
          float tl2 = vrLength(t);

          if (tl2 > HeldCap)
            t = t * (HeldCap / tl2);

          s.target = t;
          s.w = w;
        }

        integrate(s, Rw, vel, dt);

        // The offset: a translation in the parent's space (units), added for the eyes, put back at the frame's end
        VrVector3 off = (Rl * s.x) * (U / sp);

        if (vrLength(off) < 1e-4f)
          continue;

        write(s.bone, VrGame::ObjectLocalTranslation, tl + off);
        Moved m;
        m.bone    = s.bone;
        m.local   = tl;
        m.wroteAt = read<VrVector3>(s.bone, VrGame::ObjectLocalTranslation);
        g_moved.push_back(m);
        refresh(s.bone);
      }
    }

  }


  void vrNpcJiggleConfigure(bool enabled) {
    if (enabled != g_enabled)
      Logger::info(enabled ? "VR: Soft bodies: the people's soft parts swing" : "VR: Soft bodies: off");

    if (!enabled) {
      vrNpcJiggleRestore();
      g_people.clear();
    }

    g_enabled = enabled;
  }


  void vrNpcJiggleRestore() {
    for (auto it = g_moved.rbegin(); it != g_moved.rend(); ++it) {
      if (!VrGameMemory::readable(it->bone, VrGame::ObjectLocalTranslation + sizeof(VrVector3)))
        continue;

      if (it->turned) {
        VrGameRotation now = read<VrGameRotation>(it->bone, VrGame::ObjectLocalRotation);

        if (std::memcmp(&now, &it->wroteTurn, sizeof(now)) == 0)
          write(it->bone, VrGame::ObjectLocalRotation, it->rotate);
      } else {
        VrVector3 now = read<VrVector3>(it->bone, VrGame::ObjectLocalTranslation);

        if (std::memcmp(&now, &it->wroteAt, sizeof(now)) == 0)
          write(it->bone, VrGame::ObjectLocalTranslation, it->local);
      }
    }

    g_moved.clear();
  }


  void vrNpcJiggleUpdate(const VrNpcTouchHand hands[2], float dt) {
    // 08/12 (crash d3d9+0x25DECE reading 0x4D0B270C = an actor's FormId, twice, each right after loading a second save 2133 m away):
    // the people kept from before the load were read on the first frames in game; their memory freed by the load while
    // VrGameMemory::readable still had their region as readable (kept 120+ frames, the load only ~1 frame). Called only on foot in
    // game: a pause in these calls (a load, a menu, a vehicle) forgets the people and the moved bones without touching them
    {
      static std::chrono::steady_clock::time_point lastCall;
      auto now = std::chrono::steady_clock::now();
      bool away = lastCall != std::chrono::steady_clock::time_point() && now - lastCall > std::chrono::milliseconds(200);
      lastCall = now;

      if (away && (!g_people.empty() || !g_moved.empty())) {
        static uint32_t forgetLogs = 0;

        if (forgetLogs < 40) {
          forgetLogs++;
          Logger::info(str::format("VR: Soft bodies: ", g_people.size(), " people and ", g_moved.size(),
            " moved bones forgotten after a pause in the updates (a load, a menu, a vehicle); the people scanned again"));
        }

        g_people.clear();
        g_moved.clear();
      }
    }

    // (put back first, if the frame's end was missed)
    vrNpcJiggleRestore();

    if (!g_enabled)
      return;

    uintptr_t player = playerRef();

    if (!player || !VrGameMemory::readable(player, VrGame::RefLocation + sizeof(VrVector3)))
      return;

    g_frame++;
    dt = std::clamp(dt, 0.004f, 0.05f);

    bool gripRise[2];

    for (uint32_t h = 0; h < 2; h++) {
      bool grip = hands[h].tracked && hands[h].grip;
      gripRise[h] = grip && !g_gripWas[h];
      g_gripWas[h] = grip;
    }

    // §1.2 the spheres that touch: each hand's palm, middle and fingers (MODWVR: 23 on the hand, 3 on the forearm, 1.2 to
    // 2.8 units), the weapon in the right hand along its blade (2 kg more); their speeds from the last frame
    static std::vector<HandSphere> lastSpheres;
    std::vector<HandSphere> spheres;

    for (uint32_t h = 0; h < 2; h++) {
      if (!hands[h].tracked)
        continue;

      VrVector3 mid = (hands[h].palm + hands[h].fingers) * 0.5f;
      spheres.push_back({ hands[h].palm,    { }, 2.8f, h });
      spheres.push_back({ mid,              { }, 2.4f, h });
      spheres.push_back({ hands[h].fingers, { }, 2.0f, h });
    }

    if (hands[1].tracked && hands[1].armed) {
      VrVector3 along = hands[1].bladeTip - hands[1].bladeBase;
      uint32_t count = std::clamp(uint32_t(vrLength(along) / 6.0f), 1u, 12u);

      for (uint32_t i = 0; i <= count; i++)
        spheres.push_back({ hands[1].bladeBase + along * (float(i) / float(count)), { }, 1.5f, 2u });
    }

    bool sameSpheres = lastSpheres.size() == spheres.size();

    for (size_t i = 0; i < spheres.size(); i++)
      spheres[i].vel = sameSpheres ? (spheres[i].p - lastSpheres[i].p) * (1.0f / dt) : VrVector3 { };

    lastSpheres = spheres;

    // §3.7 the people: scanned every 8 frames; between, those known are kept while their 3D stays
    if (g_frame % ScanEvery == 1 || g_people.empty()) {
      for (Person& p : g_people)
        p.seen = false;

      for (uintptr_t actor : scan(read<VrVector3>(player, VrGame::RefLocation))) {
        uint32_t formId = read<uint32_t>(actor, VrGame::FormId);
        auto it = std::find_if(g_people.begin(), g_people.end(), [&] (const Person& p) { return p.actor == actor && p.formId == formId; });

        if (it == g_people.end()) {
          g_people.push_back(Person { });
          it = g_people.end() - 1;
          it->actor  = actor;
          it->formId = formId;
        }

        it->seen = true;
      }

      g_people.erase(std::remove_if(g_people.begin(), g_people.end(), [] (const Person& p) { return !p.seen; }), g_people.end());
    }

    for (Person& p : g_people) {
      if (!VrGameMemory::readable(p.actor, 0x40) || read<uint32_t>(p.actor, VrGame::FormId) != p.formId)
        continue;

      uintptr_t root = root3D(p.actor);

      if (!root)
        continue;

      // Its 3D made again: the old bones may be gone, never touched
      if (root != p.root) {
        p.root = root;
        makeSlots(p);
        findSwingBones(p);
      }

      // §1.3 the touch's swing on the living (the dead are the touch module's), not by a hand that holds him
      // (one held is the hold's to bend: item 3, segurar; not swung meanwhile)
      if (p.bonesOk && g_swing && !vrNpcTouchIsDead(p.actor) && !vrNpcTouchHoldsActor(p.actor)) {
        bool skip[3] = { false, false, false };
        swing(p, spheres, skip, dt);
      }

      if (!p.slots.empty())
        update(p, hands, gripRise, dt);
    }
  }

}
