/*
 * Portions of this file are ported from Filthy Casual TTR
 * (https://github.com/nikamigaming-create/filthy-casual-ttr), by nikamigaming-create / Nikami contributors,
 * used under the MIT License (sticky_food.hpp, empty_bottles.hpp, bottle_impact.hpp, bottle_impact_adapter.hpp,
 * glass_decal_adapter.hpp, scene_adapter.hpp and plugin.cpp's eatStickyFood / leaveEmptyBottle / tickBottleImpacts / glassAt):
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
 */
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_filthy_snacks.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_sound.h"
#include "vr_math.h"
#include "vr_npc_touch.h"
#include "vr_nvse.h"
#include "vr_options_menu.h"

namespace dxvk {

  bool vrFirstPersonDrawShift(VrVector3& shift);   // vr_weapon_hand.cpp

  namespace {

    bool g_modelOn   = true;
    bool g_mouthOn   = true;
    bool g_stimOn    = true;
    bool g_emptiesOn = true;
    bool g_smashOn   = true;

    constexpr uint32_t StimpakId = 0x15169;
    constexpr uint8_t  FormTypeIngestible = 0x2F;
    uint32_t g_logs = 0;

    bool logOk() {
      return g_logs++ < 400;
    }

    // ---- FC scene_adapter.hpp (FalloutNV 1.4.0.525 layouts) ----------------------------------------------------------------------

    struct Vec { float x = 0, y = 0, z = 0; };
    inline Vec operator+(Vec a, Vec b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    inline Vec operator-(Vec a, Vec b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    inline Vec operator*(Vec a, float s) { return { a.x * s, a.y * s, a.z * s }; }
    inline Vec cross(Vec a, Vec b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
    inline float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    inline float length(Vec a) { return std::sqrt(dot(a, a)); }
    inline float distance(Vec a, Vec b) { return length(a - b); }
    inline Vec toVec(const VrVector3& v) { return { v.x, v.y, v.z }; }

    struct Transform { float r[3][3]; Vec p; float scale; };
    static_assert(sizeof(Transform) == 0x34);

    template<class T> inline T& field(void* p, size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(p) + offset); }
    inline bool readable(const void* p, size_t n) { return p && VrGameMemory::readable(reinterpret_cast<uintptr_t>(p), n); }

    inline Vec rotate(const Transform& t, Vec v) {
      return { t.r[0][0] * v.x + t.r[0][1] * v.y + t.r[0][2] * v.z, t.r[1][0] * v.x + t.r[1][1] * v.y + t.r[1][2] * v.z,
               t.r[2][0] * v.x + t.r[2][1] * v.y + t.r[2][2] * v.z };
    }
    inline Vec inverseRotate(const Transform& t, Vec v) {
      return { t.r[0][0] * v.x + t.r[1][0] * v.y + t.r[2][0] * v.z, t.r[0][1] * v.x + t.r[1][1] * v.y + t.r[2][1] * v.z,
               t.r[0][2] * v.x + t.r[1][2] * v.y + t.r[2][2] * v.z };
    }
    inline void* refRoot(void* ref) {
      if (!readable(ref, 0x68))
        return nullptr;
      void* state = field<void*>(ref, 0x64);
      return readable(state, 0x18) ? field<void*>(state, 0x14) : nullptr;
    }
    inline void* parent(void* node) { return node ? field<void*>(node, 0x18) : nullptr; }
    inline Transform world(void* node) { return field<Transform>(node, 0x68); }
    inline const char* name(void* node) { const char* n = node ? field<const char*>(node, 8) : nullptr; return n ? n : ""; }

    using VirtualTestFn = void* (__thiscall*)(void* object);
    inline bool virtualTest(void* node, uint32_t slot) {
      void** vt = field<void**>(node, 0);
      return readable(vt, (slot + 1) * sizeof(void*)) && reinterpret_cast<VirtualTestFn>(vt[slot])(node) != nullptr;
    }
    inline bool isNode(void* node) { return virtualTest(node, 3); }

    // NiGeometry::geometryData B8; NiGeometryData vertices 20 / count 08: the authored rigid mesh bounds, hit-tested in each mesh's frame
    struct Box { void* node; Vec lo, hi; };
    void boxes(void* node, std::vector<Box>& out, int depth = 0) {
      if (!readable(node, 0xBC) || depth > 48)
        return;

      if (virtualTest(node, 6)) {
        void* data = field<void*>(node, 0xB8);

        if (readable(data, 0x24)) {
          unsigned count = field<unsigned short>(data, 8);
          Vec* vertices = field<Vec*>(data, 0x20);

          if (count && readable(vertices, count * sizeof(Vec))) {
            Box b { node, vertices[0], vertices[0] };

            for (unsigned i = 1; i < count; i++) {
              Vec v = vertices[i];
              b.lo = { std::min(b.lo.x, v.x), std::min(b.lo.y, v.y), std::min(b.lo.z, v.z) };
              b.hi = { std::max(b.hi.x, v.x), std::max(b.hi.y, v.y), std::max(b.hi.z, v.z) };
            }

            out.push_back(b);
          }
        }
      }

      if (!isNode(node))
        return;

      unsigned n = field<unsigned short>(node, 0xA6);
      void** children = field<void**>(node, 0xA0);

      if (!children || n > 4096 || !readable(children, n * sizeof(void*)))
        return;

      for (unsigned i = 0; i < n; i++)
        boxes(children[i], out, depth + 1);
    }

    float touchDistance(const std::vector<Box>& mesh, Vec point) {
      float nearest = 1e20f;

      for (const Box& b : mesh) {
        Transform t = world(b.node);

        if (std::abs(t.scale) < .001f)
          continue;

        Vec p = inverseRotate(t, point - t.p) * (1 / t.scale);
        Vec on { std::clamp(p.x, b.lo.x, b.hi.x), std::clamp(p.y, b.lo.y, b.hi.y), std::clamp(p.z, b.lo.z, b.hi.z) };
        nearest = std::min(nearest, distance(p, on) * std::abs(t.scale));
      }

      return nearest;
    }

    // ---- FC sticky_food.hpp ------------------------------------------------------------------------------------------------------
    // World distances in Fallout units (70 units/metre). Require a deliberate outside-to-mouth approach, not food materializing
    // beside the face.
    struct MouthGate {
      bool armed = false; uint64_t since = 0;
      void reset() { armed = false; since = 0; }
      bool update(bool eligible, float d, uint64_t now) {
        if (!eligible || !std::isfinite(d)) { reset(); return false; }
        if (d >= 17.5f) { armed = true; since = 0; return false; }
        if (!armed) return false;
        // Enter within 16cm; tolerate small natural movement to 19cm during dwell.
        if (d > (since ? 13.3f : 11.2f)) { since = 0; return false; }
        if (!since) { since = now; return false; }
        if (now - since < 650) return false;
        reset(); return true;
      }
    };

    // ---- FC empty_bottles.hpp: matched to FalloutNV.esm ALCH/MISC models; unknown shapes stay native --------------------------------
    uint32_t emptyBaseForModel(std::string model) {
      std::transform(model.begin(), model.end(), model.begin(), [] (unsigned char c) { return char(std::tolower(c)); });
      std::replace(model.begin(), model.end(), '/', '\\');

      if (model.rfind("meshes\\", 0) == 0)
        model = model.substr(7);

      if (model == "clutter\\liquorbottles\\whiskeybottle01.nif") return 0x5B6CE;
      if (model == "clutter\\liquorbottles\\whiskeybottle02.nif") return 0x5B6CD;
      if (model == "clutter\\junk\\sodabottleclosed01.nif" || model == "clutter\\junk\\nv\\nvnukacolaquartz.nif"
       || model == "clutter\\junk\\nv\\nvnukacolavictory.nif" || model == "clutter\\questitems\\ms05quantumnukacola.nif") return 0x22103;
      if (model == "clutter\\junk\\ssbottle01.nif") return 0x103B1B;
      return 0;
    }

    bool emptyBottleBase(uint32_t id) {
      return id == 0x5B6CE || id == 0x5B6CD || id == 0x22103 || id == 0x103B1B;
    }

    // ---- forms and references ----------------------------------------------------------------------------------------------------

    void* formById(uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static int found = -1;

      if (found < 0)
        found = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      return found > 0 && id ? reinterpret_cast<FormByIdFn>(VrGame::FormById)(id) : nullptr;
    }

    // A live, enabled reference of that id (and that base, if given): its memory asked of the system now
    void* liveRef(uint32_t id, uint32_t base = 0) {
      void* ref = formById(id);

      if (!ref || !VrGameMemory::readableNow(reinterpret_cast<uintptr_t>(ref), 0x70) || field<uint32_t>(ref, VrGame::FormId) != id)
        return nullptr;

      if (field<uint32_t>(ref, VrGame::FormFlags) & 0x820)
        return nullptr;

      uintptr_t vtable = field<uintptr_t>(ref, 0);

      if (vtable < 0x00400000 || vtable >= 0x01400000)
        return nullptr;

      if (base) {
        void* b = field<void*>(ref, VrGame::RefBaseForm);

        if (!readable(b, 0x10) || field<uint32_t>(b, VrGame::FormId) != base)
          return nullptr;
      }

      return ref;
    }

    uint32_t baseOf(void* ref) {
      void* b = ref ? field<void*>(ref, VrGame::RefBaseForm) : nullptr;
      return readable(b, 0x10) ? field<uint32_t>(b, VrGame::FormId) : 0;
    }

    // ---- FC bottle_impact.hpp -----------------------------------------------------------------------------------------------------

    struct Sample { bool valid = false, held = false, contact = false; uintptr_t body = 0; double seconds = 0; Vec velocity { }, surfaceVelocity { }; };
    struct Verdict { bool smash = false; float closingSpeed = 0, velocityChange = 0; };

    // Native Havok velocities converted to metres/second. A fast airborne object never qualifies. A soft/glancing contact with
    // little normal velocity change also survives. Invalid/stale/reacquired samples reset history.
    Verdict judge(const Sample& before, const Sample& now) {
      Verdict v;
      double dt = now.seconds - before.seconds;

      if (!before.valid || !now.valid || before.held || now.held || !now.contact || !now.body || now.body != before.body || dt <= 0 || dt > .1)
        return v;

      Vec relative = before.velocity - now.surfaceVelocity, change = before.velocity - now.velocity;
      v.velocityChange = length(change);

      if (!std::isfinite(v.velocityChange) || v.velocityChange < 1.25f)
        return v;

      v.closingSpeed = dot(relative, change) / v.velocityChange;
      v.smash = std::isfinite(v.closingSpeed) && v.closingSpeed >= 2.5f;
      return v;
    }

    // ---- FC bottle_impact_adapter.hpp: FNV 1.4.0.525 Havok layouts/vtables (JIP LN havok.h, class_vtbls.h), on the game thread -----

    void* havokBody(void* node, int depth = 0) {
      if (!readable(node, 0x9C) || depth > 24)
        return nullptr;

      void* c = field<void*>(node, 0x1C);
      void* wrapper = readable(c, 0x14) ? field<void*>(c, 0x10) : nullptr;
      void* b = readable(wrapper, 0xC) ? field<void*>(wrapper, 8) : nullptr;

      if (readable(b, 0x220) && field<unsigned char>(b, 0x28) == 1)
        return b;

      if (!isNode(node) || !readable(node, 0xAC))
        return nullptr;

      unsigned count = field<unsigned short>(node, 0xA6);
      void** children = field<void**>(node, 0xA0);

      if (count > 256 || !readable(children, count * sizeof(void*)))
        return nullptr;

      for (unsigned i = 0; i < count; i++) {
        if (void* found = havokBody(children[i], depth + 1))
          return found;
      }

      return nullptr;
    }

    bool contactOf(void* instance, void* other, void*& surface) {
      if (!readable(instance, 0x1C) || !readable(other, 0x220))
        return false;

      void* data = field<void*>(instance, 0xC);

      if (!readable(data, 4) || field<uintptr_t>(data, 0) != 0x10CC934)
        return false;

      surface = other;
      return true;
    }

    Vec bodyVelocity(void* b) {
      Vec v = field<Vec>(b, 0x1B0);
      return { v.x * .1f, v.y * .1f, v.z * .1f };
    }

    Sample sampleOf(void* root, bool held, double seconds, void** contactBody) {
      Sample s;
      void* b = havokBody(root);

      if (!b || !field<void*>(b, 8))
        return s;

      s.valid = true;
      s.held = held;
      s.body = reinterpret_cast<uintptr_t>(b);
      s.seconds = seconds;
      s.velocity = bodyVelocity(b);

      if (!std::isfinite(length(s.velocity))) {
        s.valid = false;
        return s;
      }

      void* surface = nullptr;
      auto entries = field<unsigned char*>(b, 0xAC);
      unsigned count = field<unsigned short>(b, 0xB0);

      if (count <= 128 && readable(entries, count * 0x30)) {
        for (unsigned i = 0; i < count && !surface; i++) {
          unsigned char* p = entries + i * 0x30;
          void* other = field<void*>(p, 8);

          if (other == b)
            other = field<void*>(p, 4);
          if (other != b)
            contactOf(field<void*>(p, 0), other, surface);
        }
      }

      void** constraints = field<void**>(b, 0xB4);
      unsigned n = field<unsigned>(b, 0xB8);

      if (n <= 128 && readable(constraints, n * sizeof(void*))) {
        for (unsigned i = 0; i < n && !surface; i++) {
          void* p = constraints[i];

          if (readable(p, 0x1C)) {
            void* other = field<void*>(p, 0x14);

            if (other == b)
              other = field<void*>(p, 0x18);
            if (other != b)
              contactOf(p, other, surface);
          }
        }
      }

      if (contactBody)
        *contactBody = surface;

      s.contact = surface != nullptr;

      if (surface)
        s.surfaceVelocity = bodyVelocity(surface);

      return s;
    }

    // ---- FC glass_decal_adapter.hpp (FNV 1.4.0.525, cross-checked with JIP LN GameProcess.h) --------------------------------------

    struct Decal {
      Vec position, normal, point18; void* actor; void* node; unsigned unk2C; void* textureSet; int index;
      float width, height, depth, rng44; void* cell; float parallaxScale; void* skinned; float specular, epsilon, radius;
      Vec color; unsigned hitFlags; unsigned char quadrant, byte71, byte72, parallax, alphaTest, alphaBlend, passes, modelSpace, forceFade, twoSided, pad[2];
    };
    static_assert(sizeof(Decal) == 0x7C);
    static_assert(offsetof(Decal, textureSet) == 0x30);

    bool decalsSupported() {
      static int ok = -1;

      if (ok < 0) {
        static const uint8_t ctor[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D, 0xF0 };
        static const uint8_t add[]  = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x03, 0xFC, 0xEE, 0x00 };
        ok = VrGameMemory::matches(0x4A37B0, ctor, sizeof(ctor)) && VrGameMemory::matches(0x4A10D0, add, sizeof(add));
      }

      return ok > 0;
    }

    void* decalManager() { return decalsSupported() ? *reinterpret_cast<void**>(0x11C57F8) : nullptr; }
    unsigned decalCount() { void* m = decalManager(); return m ? field<unsigned>(m, 0x10) : 0; }

    void* parentNode(void* body) {
      if (!readable(body, 0x80))
        return nullptr;

      auto entries = field<unsigned char*>(body, 0x78);
      unsigned count = field<unsigned>(body, 0x7C);

      if (count > 128 || !readable(entries, count * 0x10))
        return nullptr;

      for (unsigned i = 0; i < count; i++) {
        unsigned char* e = entries + i * 0x10;
        unsigned tag = field<unsigned>(e, 0);
        void* node = nullptr;

        if (tag == 0x1267B70) {
          void* c = field<void*>(e, 8);
          if (readable(c, 0xC))
            node = field<void*>(c, 8);
        } else if (tag == 0x11F4280) {
          node = field<void*>(e, 8);
        }

        if (readable(node, 0x9C))
          return node;
      }

      return nullptr;
    }

    // Native TES ray projection, as used by JIP GetRayCastObject. Skip only the breaking bottle's render subtree with bounded rays.
    void* raySurface(Vec& point, Vec& normal, void* bottle) {
      static const uint8_t signature[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x89, 0x4D, 0xF8 };

      if (!VrGameMemory::matches(0x458440, signature, sizeof(signature)))
        return nullptr;

      void* tes = *reinterpret_cast<void**>(0x11DEA10);

      if (!tes)
        return nullptr;

      using PickFn = void* (__thiscall*)(void* tes, void* ray, bool);
      Vec start = point + normal * 8, end = point - normal * 40;

      for (int attempt = 0; attempt < 12; attempt++) {
        alignas(16) unsigned char ray[0xB0] { };
        field<Vec>(ray, 0)    = start * 0.14287498593330383f;
        field<Vec>(ray, 0x10) = end * 0.14287498593330383f;
        field<unsigned>(ray, 0x24) = 6;
        field<float>(ray, 0x40) = 1;
        field<int>(ray, 0x44) = field<int>(ray, 0x50) = -1;
        void* node = reinterpret_cast<PickFn>(0x458440)(tes, ray, true);

        if (!node)
          return nullptr;

        float fraction = field<float>(ray, 0x40);
        Vec rayStart = field<Vec>(ray, 0), rayEnd = field<Vec>(ray, 0x10);
        Vec hit = (rayStart + (rayEnd - rayStart) * fraction) * 6.9991254806518555f;
        bool own = false;

        for (void* p = node; p; p = parent(p)) {
          if (p == bottle) {
            own = true;
            break;
          }
        }

        if (!own) {
          point = hit;
          Vec n = field<Vec>(ray, 0x30);
          float len = length(n);

          if (len > .5f && len < 1.5f)
            normal = n * (1.f / len);

          return node;
        }

        start = hit - normal * .5f;

        if (distance(start, end) < 1)
          return nullptr;
      }

      return nullptr;
    }

    // Native bullet-impact particle factory (cdecl, 12 stack words), used by Projectile impact at 88F245
    bool puff(Vec point, Vec normal, void* cell) {
      static const uint8_t signature[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xFF, 0x11, 0xF0, 0x00 };

      if (!cell || !VrGameMemory::matches(0x6890B0, signature, sizeof(signature)))
        return false;

      using SpawnFn = void* (__cdecl*)(void* cell, float lifetime, const char* model, float rx, float ry, float rz,
        float px, float py, float pz, float scale, unsigned flags, void* parent);
      return reinterpret_cast<SpawnFn>(0x6890B0)(cell, .45f, "Effects\\ImpactBallisticGlass01.NIF", normal.x, normal.y, normal.z,
        point.x, point.y, point.z, .4f, 0, nullptr) != nullptr;
    }

    // FC's positional glass sound (FXMeleeGenericGlass, SOUN 0xAFA74, flags 0x102), through FNVVR's own sound player
    bool smashSound(Vec point) {
      const uint8_t* sound = static_cast<const uint8_t*>(formById(0xAFA74));

      if (!sound)
        sound = vrFindGameSound("FXMeleeGenericGlass");

      return sound && vrPlayGameSound(sound, VrGame::SoundFlag3D | VrGame::SoundFlagOneShot, VrVector3 { point.x, point.y, point.z }, 1.0f, 1.0f) >= 0;
    }

    // Only renderable triangles intersected by the impact projection are eligible
    bool triangleHit(Vec origin, Vec delta, Vec a, Vec b, Vec c) {
      Vec e = b - a, f = c - a, h = cross(delta, f);
      float det = dot(e, h);

      if (std::abs(det) < 1e-7f)
        return false;

      Vec q = origin - a;
      float u = dot(q, h) / det;

      if (u < -.001f || u > 1.001f)
        return false;

      Vec k = cross(q, e);
      float v = dot(delta, k) / det;

      if (v < -.001f || u + v > 1.001f)
        return false;

      float t = dot(f, k) / det;
      return t >= 0 && t <= 1;
    }

    bool projectedSurface(void* node, Vec point, Vec normal) {
      if (!virtualTest(node, 7))
        return false;

      void* data = field<void*>(node, 0xB8);

      if (!readable(data, 0x50))
        return false;

      unsigned count = field<unsigned short>(data, 8);
      Vec* vertices = field<Vec*>(data, 0x20);

      if (!count || !readable(vertices, count * sizeof(Vec)))
        return false;

      Transform w = world(node);

      if (!std::isfinite(w.scale) || std::abs(w.scale) < .001f)
        return false;

      Vec o = inverseRotate(w, point + normal * 16 - w.p) * (1 / w.scale);
      Vec d = inverseRotate(w, normal * -32) * (1 / w.scale);
      auto hit = [&] (unsigned a, unsigned b, unsigned c) {
        return a < count && b < count && c < count && triangleHit(o, d, vertices[a], vertices[b], vertices[c]);
      };

      if (virtualTest(node, 9)) {
        unsigned n = field<unsigned short>(data, 0x40);
        auto ix = field<unsigned short*>(data, 0x48);

        if (!readable(ix, n * 6))
          return false;

        for (unsigned i = 0; i < n; i++) {
          if (hit(ix[i * 3], ix[i * 3 + 1], ix[i * 3 + 2]))
            return true;
        }
      } else if (virtualTest(node, 8)) {
        unsigned n = field<unsigned short>(data, 0x44);
        auto lengths = field<unsigned short*>(data, 0x48);
        auto ix = field<unsigned short*>(data, 0x4C);

        if (n > 4096 || !readable(lengths, n * 2))
          return false;

        unsigned offset = 0;

        for (unsigned j = 0; j < n; j++) {
          unsigned size = lengths[j];

          if (offset + size > 200000 || !readable(ix + offset, size * 2))
            return false;

          for (unsigned i = 2; i < size; i++) {
            if (hit(ix[offset + i - 2], ix[offset + i - 1], ix[offset + i]))
              return true;
          }

          offset += size;
        }
      }

      return false;
    }

    void nearby(void* node, Vec point, Vec normal, std::vector<Box>& result, unsigned& budget, int depth = 0) {
      if (!budget || depth > 48 || !readable(node, 0x9C))
        return;

      --budget;

      if (virtualTest(node, 6)) {
        std::vector<Box> one;
        boxes(node, one);

        if (!one.empty() && touchDistance(one, point) < 32 && projectedSurface(node, point, normal))
          result.push_back(one.front());

        return;
      }

      if (!isNode(node) || !readable(node, 0xAC))
        return;

      unsigned count = field<unsigned short>(node, 0xA6);
      void** children = field<void**>(node, 0xA0);

      if (count > 4096 || !readable(children, count * 4))
        return;

      for (unsigned i = 0; i < count; i++)
        nearby(children[i], point, normal, result, budget, depth + 1);
    }

    void* impactCell(Vec point) {
      static const uint8_t signature[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D, 0xF0 };

      if (!VrGameMemory::matches(0x4519D0, signature, sizeof(signature)))
        return nullptr;

      using CellFn = void* (__thiscall*)(void* tes, float x, float y, float z);
      void* tes = *reinterpret_cast<void**>(0x11DEA10);
      return tes ? reinterpret_cast<CellFn>(0x4519D0)(tes, point.x, point.y, point.z) : nullptr;
    }

    void* cellRoot(void* cell) {
      void* data = readable(cell, 0xC8) ? field<void*>(cell, 0xC4) : nullptr;
      return readable(data, 4) ? field<void*>(data, 0) : nullptr;
    }

    bool addDecal(Vec position, Vec normal, void* node, void* cell, void* texture, void* bottle) {
      void* m = decalManager();

      if (!m || !node || !cell || !texture)
        return false;

      using CtorFn = void (__thiscall*)(Decal* decal);
      using AddFn  = void (__thiscall*)(void* manager, Decal* decal, unsigned count, bool skinned);

      Decal d;
      reinterpret_cast<CtorFn>(0x4A37B0)(&d);
      d.position = position; d.normal = normal; d.node = node; d.cell = cell; d.textureSet = texture;
      d.width = d.height = 28; d.depth = 16; d.alphaBlend = 1; d.alphaTest = 1; d.forceFade = 1; d.byte71 = 0; d.byte72 = 1; d.epsilon = 20; d.radius = 16;
      d.quadrant = 4; d.twoSided = 0; d.color = { .65f, .8f, .65f }; d.specular = 0;

      std::vector<Box> targets;
      unsigned budget = 12000;
      nearby(node, position, normal, targets, budget);

      if (targets.empty())
        nearby(cellRoot(cell), position, normal, targets, budget);

      // LAND collision proxies and their visible render chunks need not share a cell subtree
      if (targets.empty()) {
        void* top = node;

        for (unsigned i = 0; top && parent(top) && i < 48; i++)
          top = parent(top);

        nearby(top, position, normal, targets, budget);
      }

      targets.erase(std::remove_if(targets.begin(), targets.end(), [&] (const Box& b) {
        for (void* n = b.node; n; n = parent(n)) {
          if (n == bottle)
            return true;
        }
        return false;
      }), targets.end());

      std::sort(targets.begin(), targets.end(), [&] (const Box& a, const Box& b) {
        return touchDistance({ a }, position) < touchDistance({ b }, position);
      });

      unsigned before = decalCount();

      for (unsigned i = 0; i < targets.size() && i < 4; i++) {
        d.node = targets[i].node;
        reinterpret_cast<AddFn>(0x4A10D0)(m, &d, 1, false);
      }

      return decalCount() > before;
    }

    // ---- state ---------------------------------------------------------------------------------------------------------------------

    // A pose in the controller's frame (right, up, forward; game units), for the empty bottle to take the full one's place
    struct Rel {
      Vec   p { };
      float r[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    };

    Rel toRel(const VrGameCameraPose& hand, const Transform& w) {
      Vec b[3] = { toVec(hand.right), toVec(hand.up), toVec(hand.forward) };
      Rel rel;
      Vec d = w.p - toVec(hand.position);
      rel.p = { dot(d, b[0]), dot(d, b[1]), dot(d, b[2]) };

      // R_rel = B^T R_w (B's columns: right, up, forward)
      for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
          Vec column { w.r[0][j], w.r[1][j], w.r[2][j] };
          rel.r[i][j] = dot(b[i], column);
        }
      }

      return rel;
    }

    Transform fromRel(const VrGameCameraPose& hand, const Rel& rel) {
      Vec b[3] = { toVec(hand.right), toVec(hand.up), toVec(hand.forward) };
      Transform t { };
      t.scale = 1;
      t.p = toVec(hand.position) + b[0] * rel.p.x + b[1] * rel.p.y + b[2] * rel.p.z;

      // R_w = B R_rel
      for (int j = 0; j < 3; j++) {
        Vec column = b[0] * rel.r[0][j] + b[1] * rel.r[1][j] + b[2] * rel.r[2][j];
        t.r[0][j] = column.x;
        t.r[1][j] = column.y;
        t.r[2][j] = column.z;
      }

      return t;
    }

    // The item pulled out of a holster, drawn in the hand
    struct Hold {
      const uint8_t* form     = nullptr;
      uint32_t       formId   = 0;
      int32_t        slot     = -1;
      std::string    name;
      std::string    model;
      uint32_t       emptyBase = 0;
      bool           food     = false;
      bool           stim     = false;
      bool           eating   = false;
      MouthGate      gate;
      bool           armedLogged = false;
      float          nearest  = 1e9f;
    };

    struct Visual {
      void*            node     = nullptr;
      const uint8_t*   form     = nullptr;
      bool             failed   = false;
      bool             centred  = false;
      Vec              centre   { };
      std::vector<Box> mesh;
      bool             hungLogged = false;
    };

    // The empty bottle given to a hand
    struct Empty {
      uint32_t refId     = 0;
      uint32_t base      = 0;
      bool     staged    = false;
      uint64_t firstTry  = 0;
      uint64_t nextTry   = 0;
      uint64_t deadline  = 0;
      bool     latch     = false;
      Rel      rel;
      bool     guardLogged = false;
    };

    struct Fragile {
      uint32_t id = 0, base = 0;
      Sample   previous { };
    };

    struct EatJob {
      int32_t        hand = -1;
      const uint8_t* form = nullptr;
      uint32_t       formId = 0;
      std::string    name;
      uint32_t       emptyBase = 0;
      Rel            rel;
      float          distance = 0;
      /// Used already (the holster's hold A / X): only its empty bottle
      bool           alreadyUsed = false;
    };

    struct EatResult {
      int32_t     hand = -1;
      double      consumed = 0;
      uint32_t    emptyRef = 0;
      uint32_t    emptyBase = 0;
      std::string name;
      Rel         rel;
      bool        alreadyUsed = false;
    };

    enum class RefJobKind { Pose, Stow, Break };

    struct RefJob {
      RefJobKind kind = RefJobKind::Pose;
      uint32_t   refId = 0;
      uint32_t   base  = 0;
      Transform  pose { };
    };

    std::mutex              g_mutex;
    Hold                    g_hold[2];
    Visual                  g_visual[2];
    Empty                   g_empty[2];
    std::vector<Fragile>    g_fragile;
    std::vector<EatJob>     g_eatJobs;
    std::vector<EatResult>  g_eatResults;
    std::vector<RefJob>     g_refJobs;
    VrGameCameraPose        g_handPose[2];
    bool                    g_handKnown[2] = { };
    Vec                     g_mouth { };
    bool                    g_mouthKnown = false;
    float                   g_mouthDist[2] = { -1.0f, -1.0f };
    uint64_t                g_mouthDistAt[2] = { };
    Rel                     g_itemRel[2];
    bool                    g_itemRelKnown[2] = { };
    bool                    g_keyWas[2] = { };
    bool                    g_stimWant[2] = { };
    bool                    g_stimGiven[2] = { };
    uint32_t                g_heldRefs[2] = { };
    uint32_t                g_bottleBreaks = 0;

    // ---- scripts (compiled once, on the main loop) ---------------------------------------------------------------------------------

    void* g_modelScript   = nullptr;
    void* g_countScript   = nullptr;
    void* g_consumeScript = nullptr;
    void* g_placeScript   = nullptr;
    void* g_angleScript   = nullptr;
    void* g_posScript     = nullptr;
    void* g_stowScript    = nullptr;
    void* g_breakScript   = nullptr;
    bool  g_compiled      = false;

    void compileScripts() {
      if (g_compiled || !vrNvseAvailable())
        return;

      g_compiled = true;
      g_modelScript   = vrNvseCompile("ref rItem\nBegin Function { rItem }\nSetFunctionValue (GetModelPath rItem)\nEnd\n");
      g_countScript   = vrNvseCompile("ref rItem\nBegin Function { rItem }\nSetFunctionValue (player.GetItemCount rItem)\nEnd\n");
      // FC: "Consume through the engine inventory-use path, retaining all normal effects" (EquipItemAlt item 0 1); used if the count fell
      g_consumeScript = vrNvseCompile(
        "ref rItem\nshort iBefore\nshort iAfter\nBegin Function { rItem }\n"
        "set iBefore to player.GetItemCount rItem\n"
        "if iBefore < 1\nSetFunctionValue -1\nreturn\nendif\n"
        "player.EquipItem rItem 0 1\n"
        "set iAfter to player.GetItemCount rItem\n"
        "SetFunctionValue (iBefore - iAfter)\nEnd\n");
      // FC leaveEmptyBottle: reuse one empty already returned by another consumption mod, else PlaceAtMe; one SetPosEx (no MoveTo)
      g_placeScript = vrNvseCompile(
        "ref rBase\nfloat fX\nfloat fY\nfloat fZ\nfloat fBefore\nref rMade\nBegin Function { rBase, fX, fY, fZ, fBefore }\n"
        "if player.GetItemCount rBase > fBefore\nplayer.RemoveItem rBase 1 1\nendif\n"
        "set rMade to player.PlaceAtMe rBase 1\n"
        "rMade.SetPosEx fX fY fZ\n"
        "SetFunctionValue rMade\nEnd\n");
      g_angleScript = vrNvseCompile("ref rRef\nfloat fX\nfloat fY\nfloat fZ\nBegin Function { rRef, fX, fY, fZ }\nrRef.SetAngleEx fX fY fZ 1\nEnd\n");
      g_posScript   = vrNvseCompile("ref rRef\nfloat fX\nfloat fY\nfloat fZ\nBegin Function { rRef, fX, fY, fZ }\nrRef.SetPosEx fX fY fZ\nEnd\n");
      g_stowScript  = vrNvseCompile("ref rRef\nBegin Function { rRef }\nrRef.Activate player\nEnd\n");
      g_breakScript = vrNvseCompile("ref rRef\nBegin Function { rRef }\nrRef.Disable\nrRef.MarkForDelete\nEnd\n");

      Logger::info(str::format("VR: Snacks (Filthy Casual TTR): scripts ", g_modelScript ? "model " : "MODEL? ", g_consumeScript ? "use " : "USE? ",
        g_placeScript ? "empty " : "EMPTY? ", g_angleScript ? "angle " : "ANGLE? ", g_posScript ? "pos " : "POS? ", g_stowScript ? "stow " : "STOW? ",
        g_breakScript ? "break" : "BREAK?"));
    }

    // FC: ax = atan2(r21, r22), ay = -asin(r20), az = atan2(r10, r00), in degrees, for SetAngleEx ... 1
    void poseRef(void* ref, const Transform& t) {
      constexpr float Deg = 57.295779513f;
      float ax = std::atan2(t.r[2][1], t.r[2][2]) * Deg;
      float ay = -std::asin(std::clamp(t.r[2][0], -1.f, 1.f)) * Deg;
      float az = std::atan2(t.r[1][0], t.r[0][0]) * Deg;

      if (g_angleScript)
        vrNvseRunRefNumbers(g_angleScript, ref, ax, ay, az);
      if (g_posScript)
        vrNvseRunRefNumbers(g_posScript, ref, t.p.x, t.p.y, t.p.z);
    }

    void trackBottle(uint32_t id, uint32_t base) {
      if (!g_smashOn || !id || !emptyBottleBase(base))
        return;

      for (const Fragile& f : g_fragile) {
        if (f.id == id)
          return;
      }

      if (g_fragile.size() >= 64)
        g_fragile.erase(g_fragile.begin());

      g_fragile.push_back({ id, base, { } });

      if (logOk())
        Logger::info(str::format("VR: Bottles: ", std::hex, id, std::dec, " (an empty bottle) is fragile now (", g_fragile.size(), " tracked)"));
    }

    bool glassAt(Vec point, Vec normal, void* surface, void* ref, uint32_t id) {
      // FNVVR: the game's own glass decal (TXST DecalGlassBallistic 0x19068) for FC's original artwork (Filthy Casual Glass.esp)
      void* texture = formById(0x19068);
      void* root = refRoot(ref);
      void* node = raySurface(point, normal, root);

      if (!node)
        node = parentNode(surface);

      void* cell = impactCell(point);
      bool ok = addDecal(point, normal, node, cell, texture, root);
      bool puffed = puff(point, normal, cell);
      bool heard = smashSound(point);

      if (logOk())
        Logger::info(str::format("VR: Bottles: ", std::hex, id, std::dec, " broke: glass decal ", ok ? "placed" : "NOT placed", " (surface ", node ? name(node) : "none",
          ", ", decalCount(), " decals), puff ", puffed ? "yes" : "no", ", sound ", heard ? "yes" : "no", "; at ", point.x, " ", point.y, " ", point.z));

      // FC: the bottle is gone only once the decal was accepted; FNVVR: gone anyway once it hit hard (the puff and the sound played)
      if (g_breakScript)
        vrNvseRun(g_breakScript, ref);

      ++g_bottleBreaks;
      return true;
    }

    bool staging(uint32_t id) {
      for (const Empty& e : g_empty) {
        if (e.refId == id && e.staged)
          return true;
      }

      return false;
    }

    void tickBottleImpacts(uint64_t now) {
      if (!g_smashOn)
        return;

      // Any of the four empties a hand holds is fragile too (FC: the held one, tracked)
      for (uint32_t h = 0; h < 2; h++) {
        if (g_heldRefs[h]) {
          if (void* ref = liveRef(g_heldRefs[h]))
            trackBottle(g_heldRefs[h], baseOf(ref));
        }
      }

      for (auto i = g_fragile.begin(); i != g_fragile.end(); ) {
        // A spawned replacement is being moved into the hand, not thrown. Ignore spawn/teleport contacts until that handoff completes;
        // otherwise a nearby wall can shatter it during the 3D-loading delay (FC 1.8.0-beta.2)
        if (staging(i->id)) {
          i->previous = { };

          for (Empty& e : g_empty) {
            if (e.refId == i->id && !e.guardLogged) {
              e.guardLogged = true;

              if (logOk())
                Logger::info(str::format("VR: Bottles: pickup guard: ", std::hex, i->id, std::dec, " waits for the hand, no impact judged until it is held"));
            }
          }

          ++i;
          continue;
        }

        void* ref = liveRef(i->id, i->base);
        void* root = ref ? refRoot(ref) : nullptr;

        if (!root) {
          i = g_fragile.erase(i);
          continue;
        }

        bool held = g_heldRefs[0] == i->id || g_heldRefs[1] == i->id;
        void* surface = nullptr;
        Sample sample = sampleOf(root, held, double(now) * .001, &surface);
        Vec change = sample.velocity - i->previous.velocity;
        float speed = length(change);
        Vec normal = speed > .001f ? change * (1.f / speed) : Vec { 0, 0, 1 };
        Verdict verdict = judge(i->previous, sample);
        i->previous = sample;

        if (verdict.smash) {
          if (logOk())
            Logger::info(str::format("VR: Bottles: impact ", std::hex, i->id, std::dec, ": closing ", verdict.closingSpeed, " m/s, velocity change ",
              verdict.velocityChange, " m/s"));

          if (glassAt(world(root).p, normal, surface, ref, i->id)) {
            i = g_fragile.erase(i);
            continue;
          }
        }

        ++i;
      }
    }

    void runEatJob(const EatJob& job) {
      EatResult result;
      result.hand = job.hand;
      result.name = job.name;
      result.rel  = job.rel;

      double emptyBefore = 0;
      void* emptyForm = job.emptyBase && g_emptiesOn ? formById(job.emptyBase) : nullptr;

      if (emptyForm && g_countScript)
        vrNvseNumber(g_countScript, emptyForm, emptyBefore);

      double used = -2;

      if (job.alreadyUsed)
        used = 1;
      else if (!g_consumeScript || !vrNvseNumber(g_consumeScript, const_cast<uint8_t*>(job.form), used))
        used = -2;

      result.consumed = used;
      result.alreadyUsed = job.alreadyUsed;

      if (used >= 1) {
        if (!job.alreadyUsed)
          vrInventoryRan("Snacks: used at the mouth");

        if (emptyForm && g_placeScript && g_handKnown[job.hand]) {
          Transform at = fromRel(g_handPose[job.hand], job.rel);
          void* made = nullptr;

          if (vrNvseFormRefNumbers(g_placeScript, emptyForm, at.p.x, at.p.y, at.p.z, float(emptyBefore), made) && made
           && readable(made, 0x10)) {
            poseRef(made, at);
            result.emptyRef  = field<uint32_t>(made, VrGame::FormId);
            result.emptyBase = job.emptyBase;
          }
        }
      }

      Logger::info(str::format("VR: Snacks: '", job.name, "' (", std::hex, job.formId, std::dec, ") ", job.alreadyUsed ? std::string("used by the holster's hold A / X: ")
        : str::format("at the mouth ", int(job.distance / VrGameUnitsPerMetre * 100.0f + 0.5f), " cm for 0.65 s: "), used >= 1 ? "consumed (the game's use)" : used == -1 ? "refused: none left in the inventory" : used == 0 ? "refused by the game (count unchanged)"
          : "refused: the use script did not run", result.emptyRef ? str::format("; empty bottle ", std::hex, result.emptyRef, " (base ", job.emptyBase, std::dec, ") placed in the hand's place") : std::string()));

      g_eatResults.push_back(result);
    }

    void runRefJob(const RefJob& job) {
      void* ref = liveRef(job.refId, job.base);

      if (!ref)
        return;

      switch (job.kind) {
        case RefJobKind::Pose:
          poseRef(ref, job.pose);
          break;

        case RefJobKind::Stow:
          if (g_stowScript) {
            vrNvseRun(g_stowScript, ref);
            vrInventoryRan("Snacks: empty bottle stowed");
          }
          break;

        case RefJobKind::Break:
          if (g_breakScript)
            vrNvseRun(g_breakScript, ref);
          break;
      }
    }

    void forgetEmpty(uint32_t h, const char* why) {
      Empty& e = g_empty[h];

      if (e.refId && why && logOk())
        Logger::info(str::format("VR: Bottles: the ", h ? "right" : "left", " hand's empty bottle ", std::hex, e.refId, std::dec, ": ", why));

      e = Empty();
    }

    void freeVisual(Visual& v) {
      using DetachFn = void (__thiscall*)(void* node, void* child);

      if (v.node) {
        void* p = parent(v.node);

        if (p && readable(p, 0xA8)) {
          void** vt = field<void**>(p, 0);
          reinterpret_cast<DetachFn>(vt[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, v.node);
        }

        vrNodeAssign(&v.node, nullptr);
      }

      v = Visual();
    }

  }


  // 06/12 round 13 (perf-0512): the 8 scripts compiled on a main-menu frame (before, at the first use in play: 66 ms)
  double vrFilthySnacksPrecompile() {
    const auto from = std::chrono::steady_clock::now();
    compileScripts();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
  }


  void vrFilthySnacksConfigure(bool model, bool mouth, bool stimHandoff, bool empties, bool smash) {
    g_modelOn   = model;
    g_mouthOn   = mouth;
    g_stimOn    = stimHandoff;
    g_emptiesOn = empties;
    g_smashOn   = smash;
    Logger::info(str::format("VR: Snacks (port of Filthy Casual TTR by nikamigaming-create, MIT): a holster's pulled item drawn in the hand ",
      model ? "on" : "off (d3d9.vrHolsterItemModel = False)", "; pulled food / drink / chem to the mouth ",
      mouth ? "on" : "off (d3d9.vrSnacksMouth = False)", "; pulled Stimpak to the neck's stab ", stimHandoff ? "on" : "off (d3d9.vrSnacksStimHandoff = False)",
      "; empty bottles ", empties ? "on" : "off (d3d9.vrEmptyBottles = False)", "; bottles break on hard hits ", smash ? "on" : "off (d3d9.vrBottleSmash = False)"));
  }


  VrSnacksOutput vrFilthySnacksUpdate(const VrSnacksInput& in) {
    VrSnacksOutput out;
    std::lock_guard<std::mutex> lock(g_mutex);

    g_mouthKnown = in.active && in.mouthKnown;
    g_mouth = toVec(in.mouth);

    for (uint32_t h = 0; h < 2; h++) {
      g_handKnown[h] = in.tracked[h];
      g_handPose[h]  = in.hand[h];
      g_heldRefs[h]  = in.heldRef[h];
    }

    // What the main loop did
    for (const EatResult& r : g_eatResults) {
      if (r.hand < 0 || r.hand > 1)
        continue;

      Hold& hold = g_hold[r.hand];

      if (r.consumed >= 1) {
        bool drink = r.emptyBase != 0 || emptyBaseForModel(hold.model) != 0;

        if (!r.alreadyUsed) {
          out.itemUsed[r.hand] = true;
          out.pulse[r.hand] = 0.5f;
          out.message = vrOptionsMenuEnglish() ? std::string(drink ? "Drank: " : "Ate: ") + r.name
                                               : std::string(drink ? "Bebeu: " : "Comeu: ") + r.name;
        }

        hold = Hold();

        if (r.emptyRef) {
          Empty& e = g_empty[r.hand];

          if (e.refId)
            g_refJobs.push_back({ RefJobKind::Stow, e.refId, e.base, { } });

          e = Empty();
          e.refId    = r.emptyRef;
          e.base     = r.emptyBase;
          e.staged   = true;
          e.rel      = r.rel;
          // FC: pendingAt = now + 150, aidDeadline = pendingAt + 2000
          e.firstTry = in.now + 150;
          e.nextTry  = in.now + 150;
          e.deadline = in.now + 2150;
          trackBottle(r.emptyRef, r.emptyBase);

          if (logOk())
            Logger::info(str::format("VR: Bottles: empty bottle ", std::hex, r.emptyRef, std::dec, " staged for the ", r.hand ? "right" : "left", " hand (2 s to take it)"));
        }
      } else {
        // Refused: the item stays in the hand; a fresh approach is needed
        hold.eating = false;
        hold.gate.reset();
        out.pulse[r.hand] = 0.15f;
      }
    }

    g_eatResults.clear();

    for (uint32_t h = 0; h < 2; h++) {
      const char* hn = h ? "right" : "left";
      bool keyRise = in.key[h] && !g_keyWas[h];
      g_keyWas[h] = in.key[h];

      // A drink used by the holster's hold A / X (MODWVR) leaves its empty bottle too (FNVVR; FC only has the mouth)
      if (in.usedByHolster[h] && g_hold[h].form && g_hold[h].emptyBase && g_emptiesOn && !g_hold[h].eating) {
        EatJob job;
        job.hand        = int32_t(h);
        job.form        = g_hold[h].form;
        job.formId      = g_hold[h].formId;
        job.name        = g_hold[h].name;
        job.emptyBase   = g_hold[h].emptyBase;
        job.rel         = g_itemRelKnown[h] ? g_itemRel[h] : Rel();
        job.alreadyUsed = true;
        g_eatJobs.push_back(job);
        g_hold[h].eating = true;
      }

      // ---- the item pulled out of a holster ----
      const uint8_t* form = in.pulledSlot[h] >= 0 ? in.pulledForm[h] : nullptr;
      uint32_t formId = form && readable(form, 0x10) ? field<uint32_t>(const_cast<uint8_t*>(form), VrGame::FormId) : 0;
      bool stim = formId == StimpakId;
      // 14/11 (user: "FAÇA": a holster's pull showed no item in the hand): every item pulled out (food, drink, Stimpak, chem, bottle...)
      // is drawn in the hand (d3d9.vrHolsterItemModel); a food / drink / chem also goes to the mouth (FC: every ingestible but the Stimpak)
      bool food = form && in.pulledType[h] == FormTypeIngestible && !stim && g_mouthOn;
      // (an ingestible only: an apparel on a hotkey is not drawn as its ground model in the hand; a weapon is drawn by the holster)
      bool shown = form && in.active && in.pulledType[h] == FormTypeIngestible && (g_modelOn || food);

      // A Stimpak pulled out goes to FNVVR's stab at the neck (FC: TTR's native trigger-and-body-stab)
      if (!form || !stim || !g_stimOn) {
        g_stimWant[h]  = false;
        g_stimGiven[h] = false;
      } else if (in.stimHand == int32_t(h)) {
        if (!g_stimGiven[h] && logOk())
          Logger::info(str::format("VR: Snacks: the Stimpak pulled out of holster ", in.pulledSlot[h] + 1, " is in the ", hn, " hand for the stab"));

        g_stimGiven[h] = true;
        g_stimWant[h]  = false;
      } else {
        g_stimWant[h] = !g_stimGiven[h] && in.active;
      }

      Hold& hold = g_hold[h];

      if (!shown || (hold.form && (hold.form != form || hold.slot != in.pulledSlot[h]))) {
        if (hold.form && !hold.eating && logOk())
          Logger::info(str::format("VR: Snacks: '", hold.name, "' left the ", hn, " hand (", !form ? "put back / used by the holster" : !in.active ? "not in game" : "another item", ")"));

        if (!hold.eating)
          hold = Hold();
      }

      if (shown && !hold.form) {
        hold.form   = form;
        hold.formId = formId;
        hold.slot   = in.pulledSlot[h];
        hold.name   = in.pulledName[h];
        hold.food   = food;
        hold.stim   = stim;

        std::string model;
        compileScripts();

        if (g_modelScript)
          vrNvseString(g_modelScript, const_cast<uint8_t*>(form), model);

        hold.model     = model;
        hold.emptyBase = emptyBaseForModel(model);

        if (logOk())
          Logger::info(str::format("VR: Holsters: holster ", hold.slot + 1, ": the item's model '", model.empty() ? "none" : model, "' in the ", hn, " hand ('",
            hold.name, "', ", std::hex, formId, std::dec, ")", hold.emptyBase ? str::format("; leaves empty bottle ", std::hex, hold.emptyBase, std::dec) : std::string(),
            food ? "; bring it to the mouth to use it" : stim ? (g_stimOn ? "; the neck's stab takes it" : "") : ""));
      }

      // The mouth (FC MouthGate on the distance from the mouth to the nearest point of the item's mesh)
      if (hold.form && hold.food && !hold.eating) {
        float d = in.now - g_mouthDistAt[h] < 250 && g_mouthKnown ? g_mouthDist[h] : -1.0f;
        bool wasArmed = hold.gate.armed;
        bool wasDwelling = hold.gate.since != 0;

        if (d >= 0)
          hold.nearest = std::min(hold.nearest, d);

        if (hold.gate.update(d >= 0, d, in.now)) {
          hold.eating = true;
          EatJob job;
          job.hand      = int32_t(h);
          job.form      = hold.form;
          job.formId    = hold.formId;
          job.name      = hold.name;
          job.emptyBase = hold.emptyBase;
          job.rel       = g_itemRelKnown[h] ? g_itemRel[h] : Rel();
          job.distance  = d;
          g_eatJobs.push_back(job);
        } else {
          if (hold.gate.armed && !wasArmed && !hold.armedLogged) {
            hold.armedLogged = true;

            if (logOk())
              Logger::info(str::format("VR: Snacks: '", hold.name, "' ", int(d / VrGameUnitsPerMetre * 100.0f + 0.5f), " cm from the mouth: armed (in within 16 cm, 0.65 s)"));
          }

          if (wasDwelling && !hold.gate.since && logOk() && g_logs < 200)
            Logger::info(str::format("VR: Snacks: '", hold.name, "' left the mouth before 0.65 s (", d >= 0 ? int(d / VrGameUnitsPerMetre * 100.0f + 0.5f) : -1, " cm now)"));
        }
      }

      // ---- the empty bottle ----
      Empty& e = g_empty[h];

      if (e.refId && !in.active) {
        if (e.staged) {
          g_refJobs.push_back({ RefJobKind::Stow, e.refId, e.base, { } });
          forgetEmpty(h, "not in game while it waited for the hand: put in the inventory");
        } else {
          e.latch = false;
        }
      }

      if (e.refId && e.staged) {
        if (in.heldRef[h] == e.refId) {
          e.staged = false;
          // FC: a squeeze already held at the handoff is native holding at once
          e.latch  = !in.grip[h];

          if (logOk())
            Logger::info(str::format("VR: Bottles: empty bottle ", std::hex, e.refId, std::dec, " in the ", hn, " hand (", e.latch
              ? "held without the grip; squeeze to hold it as usual, A / X puts it away" : "the grip is held: an ordinary hold, let go to drop / throw", ")"));
        } else if (in.now >= e.deadline) {
          g_refJobs.push_back({ RefJobKind::Stow, e.refId, e.base, { } });
          out.message = vrOptionsMenuEnglish() ? "Item returned to inventory" : "Item devolvido ao inventário";
          forgetEmpty(h, "not taken by the hand in 2 s: put in the inventory");
        } else if (in.now >= e.nextTry && in.tracked[h]) {
          e.nextTry = in.now + 100;
          RefJob job;
          job.kind  = RefJobKind::Pose;
          job.refId = e.refId;
          job.base  = e.base;
          job.pose  = fromRel(in.hand[h], e.rel);
          g_refJobs.push_back(job);
        }
      } else if (e.refId) {
        if (in.heldRef[h] != e.refId) {
          forgetEmpty(h, "left the hand (let go, thrown or taken)");
        } else if (e.latch && in.grip[h]) {
          e.latch = false;

          if (logOk())
            Logger::info(str::format("VR: Bottles: the ", hn, " grip squeezed: the empty bottle is held as usual (let go to drop / throw)"));
        } else if (e.latch && keyRise) {
          g_refJobs.push_back({ RefJobKind::Stow, e.refId, e.base, { } });
          out.message = vrOptionsMenuEnglish() ? "Item returned to inventory" : "Item devolvido ao inventário";
          out.pulse[h] = 0.3f;
          forgetEmpty(h, h ? "A pressed: put in the inventory" : "X pressed: put in the inventory");
        }
      }

      out.gripForGrab[h] = e.refId && (e.staged || e.latch);
      out.freeForGrab[h] = e.refId != 0;
    }

    return out;
  }


  uint32_t vrFilthySnacksTakeRef(uint32_t hand) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const Empty& e = g_empty[hand & 1];
    return e.refId && e.staged && GetTickCount64() >= e.firstTry ? e.refId : 0;
  }


  void* vrFilthySnacksBody(uint32_t refId) {
    void* ref = liveRef(refId);
    void* bodies[1] = { };
    return ref && vrNpcTouchRagdollBodies(ref, bodies, 1) ? bodies[0] : nullptr;
  }


  bool vrFilthySnacksStimWanted(uint32_t hand) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_stimOn && g_stimWant[hand & 1];
  }


  bool vrFilthySnacksTakesKey(uint32_t hand) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const Empty& e = g_empty[hand & 1];
    return e.refId && !e.staged && e.latch;
  }


  void vrFilthySnacksOnMainLoop() {
    std::vector<EatJob> eats;
    std::vector<RefJob> refs;

    {
      std::lock_guard<std::mutex> lock(g_mutex);

      if (g_eatJobs.empty() && g_refJobs.empty() && g_fragile.empty() && !g_heldRefs[0] && !g_heldRefs[1])
        return;

      compileScripts();

      // FNVVR's inventory gate: no inventory change while a menu is open (vr_nvse.h); asked again next turn
      if (!g_eatJobs.empty() && !vrInventoryDefer("Snacks: the use at the mouth"))
        eats.swap(g_eatJobs);

      refs.swap(g_refJobs);
    }

    // The scripts run without the lock (they may take the game's own)
    for (const EatJob& job : eats) {
      std::lock_guard<std::mutex> lock(g_mutex);
      runEatJob(job);
    }

    for (const RefJob& job : refs) {
      std::lock_guard<std::mutex> lock(g_mutex);
      runRefJob(job);
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    tickBottleImpacts(GetTickCount64());
  }


  bool vrFilthySnacksShare(uint32_t& hand, std::string& path, VrGameRotation& rot, VrVector3& at) {
    std::lock_guard<std::mutex> lock(g_mutex);
    VrVector3 shift;

    if (!vrFirstPersonDrawShift(shift))
      return false;

    for (uint32_t h = 0; h < 2; h++) {
      const Hold& hold = g_hold[h];
      const Visual& v = g_visual[h];

      if (!v.node || !hold.form || hold.eating || hold.model.empty())
        continue;

      if (field<uint32_t>(v.node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
        continue;

      static uint32_t longLogs = 0;

      if (hold.model.size() > 46) {
        if (longLogs++ < 3)
          Logger::info(str::format("VR: Snacks: the model '", hold.model, "' of the item in the hand has a path too long for the pose (46 characters): not shown to the other players"));

        continue;
      }

      Transform t = world(v.node);

      for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++)
          rot.m[r][c] = t.r[r][c];
      }

      at   = VrVector3 { t.p.x + shift.x, t.p.y + shift.y, t.p.z + shift.z };
      path = hold.model;
      hand = h;
      return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
    }

    return false;
  }


  void vrFilthySnacksPlaceHeld(uint8_t* root, void* updateData) {
    using LoadFn    = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn   = void* (__thiscall*)(void* object, void* process);
    using InitFn    = void  (__thiscall*)(void* process, float scale);
    using FreeFn    = void  (__thiscall*)(void* process);
    using AttachFn  = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn  = void  (__thiscall*)(void* node, void* child);
    using UpdateFn  = void  (__fastcall*)(void* object, void* unused, void* updateData);

    std::lock_guard<std::mutex> lock(g_mutex);
    VrVector3 shift;
    bool shifted = root && vrFirstPersonDrawShift(shift);
    uint64_t now = GetTickCount64();

    for (uint32_t h = 0; h < 2; h++) {
      Hold& hold = g_hold[h];
      Visual& v = g_visual[h];
      // A Stimpak taken by the neck's stab is drawn by the stab (vr_weapon_hand's Stempax model), not twice
      bool wanted = shifted && hold.form && !hold.eating && !hold.model.empty() && !(hold.stim && g_stimGiven[h]);

      if (v.node && v.form != hold.form)
        freeVisual(v);

      if (!wanted) {
        if (v.node)
          field<uint32_t>(v.node, VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;

        g_itemRelKnown[h] = false;
        continue;
      }

      if (!v.node) {
        if (v.failed)
          continue;

        v.form = hold.form;
        std::string path = hold.model;

        {
          std::string lower = path;
          std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

          if (lower.rfind("meshes\\", 0) != 0)
            path = "Meshes\\" + path;
        }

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
          v.failed = true;
          Logger::warn(str::format("VR: Snacks: the model '", path, "' was not read: '", hold.name, "' is not shown in the hand (the mouth does not work for it)"));
          continue;
        }

        // Drawn only: no collision of its own
        vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 24, [] (uintptr_t object, uint32_t) {
          *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;
        });

        vrNodeAssign(&v.node, copy);
        v.centred = false;
        v.mesh.clear();
      }

      void* bone = reinterpret_cast<void*>(vrFindGameObject(reinterpret_cast<uintptr_t>(root), h ? "Bip01 R Hand" : "Bip01 L Hand", 64));
      void* index = bone ? reinterpret_cast<void*>(vrFindGameObject(reinterpret_cast<uintptr_t>(bone), h ? "Bip01 R Finger1" : "Bip01 L Finger1", 8)) : nullptr;
      void* pinky = bone ? reinterpret_cast<void*>(vrFindGameObject(reinterpret_cast<uintptr_t>(bone), h ? "Bip01 R Finger4" : "Bip01 L Finger4", 8)) : nullptr;

      if (!bone || !index || !pinky)
        continue;

      if (void* p = parent(v.node); p != bone) {
        if (p)
          reinterpret_cast<DetachFn>(field<void**>(p, 0)[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, v.node);

        reinterpret_cast<AttachFn>(field<void**>(bone, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(bone, v.node, 1);

        if (parent(v.node) != bone)
          continue;
      }

      // FC scene::palm in the bone's frame: index and pinky roots, 0.35 of their sum, 2 units out along the palm's normal
      Transform b = world(bone);
      float bs = std::abs(b.scale) > .001f ? b.scale : 1.0f;
      auto inBone = [&] (void* node) { return inverseRotate(b, world(node).p - b.p) * (1.0f / bs); };
      Vec a = inBone(index), c = inBone(pinky);
      Vec normal = cross(a, c);
      float nl = length(normal);

      if (nl > .01f)
        normal = normal * ((h ? 1.f : -1.f) / nl);

      Vec palm = (a + c) * .35f + normal * 2.0f;

      // The item as a fist holds a bottle: its Z (up) from the pinky's side to the index's, its X along the fingers
      Vec up = a - c;
      float ul = length(up);
      up = ul > .01f ? up * (1.0f / ul) : Vec { 0, 0, 1 };
      Vec along = a + c;
      along = along - up * dot(along, up);
      float al = length(along);
      along = al > .01f ? along * (1.0f / al) : Vec { 1, 0, 0 };
      Vec side = cross(up, along);

      Transform local { };
      local.scale = 1.0f;

      for (int r = 0; r < 3; r++) {
        local.r[r][0] = r == 0 ? along.x : r == 1 ? along.y : along.z;
        local.r[r][1] = r == 0 ? side.x  : r == 1 ? side.y  : side.z;
        local.r[r][2] = r == 0 ? up.x    : r == 1 ? up.y    : up.z;
      }

      auto place = [&] () {
        local.p = palm - rotate(local, v.centre);
        field<Transform>(v.node, 0x34) = local;
        field<uint32_t>(v.node, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
        reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(v.node, nullptr, updateData);
      };

      place();

      // Once: the middle of its bound in its own frame, so that the middle is in the palm
      if (!v.centred) {
        auto bound = field<const float*>(v.node, VrGame::ObjectWorldBound);
        Transform w = world(v.node);

        if (bound && readable(bound, 16) && std::abs(w.scale) > .001f) {
          v.centre = inverseRotate(w, Vec { bound[0], bound[1], bound[2] } - w.p) * (1.0f / w.scale);
          v.centred = true;
          boxes(v.node, v.mesh);
          place();
        }
      }

      if (!v.hungLogged) {
        v.hungLogged = true;

        if (logOk())
          Logger::info(str::format("VR: Snacks: '", hold.name, "' drawn on the ", h ? "right" : "left", " hand's bone (", v.mesh.size(), " mesh part(s), its middle ",
            v.centre.x, " ", v.centre.y, " ", v.centre.z, ")"));
      }

      // Its distance to the mouth (both in the game world: the drawn model + the draw shift), and its pose in the controller's frame
      Vec mouthDrawn = g_mouth - toVec(shift);

      if (g_mouthKnown && !v.mesh.empty()) {
        g_mouthDist[h]   = touchDistance(v.mesh, mouthDrawn);
        g_mouthDistAt[h] = now;
      } else if (g_mouthKnown) {
        g_mouthDist[h]   = distance(world(v.node).p, mouthDrawn);
        g_mouthDistAt[h] = now;
      }

      if (g_handKnown[h]) {
        Transform w = world(v.node);
        w.p = w.p + toVec(shift);
        g_itemRel[h] = toRel(g_handPose[h], w);
        g_itemRelKnown[h] = true;
      }
    }
  }

}
