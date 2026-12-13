/*
 * Portions of this file are ported from Filthy Casual TTR / Filthy Flashlight
 * (https://github.com/nikamigaming-create/filthy-casual-ttr, tag filthy-flashlight-v1.0.0), by nikamigaming-create /
 * Nikami contributors, used under the MIT License: source/wrist_light.hpp (nativeLight, restore, the native branch of
 * publish: the knuckle frame, the beam's ray, the light carried to its spot, its radius and fade, the shadow scene's
 * refresh), source/lamp_light_adapter.hpp (the three fill lights), source/lamp_falloff.hpp (fade),
 * source/vehicle-vr/road_contacts.hpp (ray, owner) and source/scene_adapter.hpp (the scene helpers):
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
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_flashlight.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_own_car.h"

namespace dxvk {

  // The VR menu's rows (vr_options_menu.cpp)
  bool  vrOptionsFlashlightOn();
  float vrOptionsFlashlightBrightness();
  float vrOptionsFlashlightRangeM();
  float vrOptionsFlashlightBeamDeg();

  namespace {

    // ---- scene helpers (scene_adapter.hpp, MIT) -----------------------------------------------------------------------
    namespace scene {
      struct Vec { float x = 0, y = 0, z = 0; };
      inline Vec operator+(Vec a, Vec b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
      inline Vec operator-(Vec a, Vec b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
      inline Vec operator*(Vec a, float s) { return { a.x * s, a.y * s, a.z * s }; }
      inline Vec cross(Vec a, Vec b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
      inline float distance(Vec a, Vec b) { auto d = a - b; return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z); }
      struct Transform { float r[3][3]; Vec p; float scale; };
      static_assert(sizeof(Transform) == 0x34, "NiTransform");
      template<class T> inline T& field(void* p, size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(p) + offset); }
      inline Vec rotate(const Transform& t, Vec v) {
        return { t.r[0][0] * v.x + t.r[0][1] * v.y + t.r[0][2] * v.z, t.r[1][0] * v.x + t.r[1][1] * v.y + t.r[1][2] * v.z,
                 t.r[2][0] * v.x + t.r[2][1] * v.y + t.r[2][2] * v.z };
      }
      inline Vec inverseRotate(const Transform& t, Vec v) {
        return { t.r[0][0] * v.x + t.r[1][0] * v.y + t.r[2][0] * v.z, t.r[0][1] * v.x + t.r[1][1] * v.y + t.r[2][1] * v.z,
                 t.r[0][2] * v.x + t.r[1][2] * v.y + t.r[2][2] * v.z };
      }
      inline Transform& local(void* node) { return field<Transform>(node, 0x34); }
      inline void* parent(void* node) { return node ? field<void*>(node, 0x18) : nullptr; }
      inline Transform world(void* node) { return field<Transform>(node, 0x68); }
      inline void retain(void* node) { if (node) InterlockedIncrement(&field<LONG>(node, 4)); }
      inline void release(void* node) {
        if (node && !InterlockedDecrement(&field<LONG>(node, 4)))
          reinterpret_cast<void(__thiscall*)(void*)>(field<void**>(node, 0)[1])(node);
      }
      inline void update(void* node) {
        static unsigned char data[12] { };
        reinterpret_cast<void(__thiscall*)(void*, const void*, unsigned)>(field<void**>(node, 0)[0xA4 / 4])(node, data, 0);
      }
      inline void moveParent(void* node, void* target) {
        retain(node);
        auto old = parent(node);
        if (old) reinterpret_cast<void(__thiscall*)(void*, void*)>(field<void**>(old, 0)[0xE8 / 4])(old, node);
        if (target) reinterpret_cast<void(__thiscall*)(void*, void*, bool)>(field<void**>(target, 0)[0xDC / 4])(target, node, true);
        release(node);
      }
      inline bool setWorld(void* node, const Transform& wanted) {
        auto p = parent(node);
        if (!p) return false;
        auto base = world(p);
        if (!std::isfinite(base.scale) || std::abs(base.scale) < .01f) return false;
        Transform l { };
        l.p = inverseRotate(base, wanted.p - base.p) * (1 / base.scale);
        l.scale = wanted.scale / base.scale;
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) l.r[r][c] += base.r[k][r] * wanted.r[k][c];
        field<Transform>(node, 0x34) = l;
        update(node);
        return true;
      }
    }
    using scene::Vec;

    // ---- lamp_falloff.hpp (MIT) ----------------------------------------------------------------------------------------
    float fade(float distance, float range) {
      if (!(range > 0) || !(distance >= 0)) return 0;
      float x = std::clamp(distance / range, 0.f, 1.f), edge = std::clamp((x - .72f) / .28f, 0.f, 1.f);
      return (1 - edge * edge * (3 - 2 * edge)) / (1 + 1.25f * x * x);
    }

    // ---- road_contacts.hpp ray (MIT): the game's world ray (0x458440 on TES), the player ignored -----------------------
    void* owner(void* node) {
      for (unsigned n = 0; node && n < 64; n++, node = scene::parent(node))
        if (scene::field<unsigned>(node, 0) == 0x10A8F90) { auto ref = scene::field<void*>(node, 0xCC); if (ref) return ref; }
      return nullptr;
    }

    bool rayChecked = false, rayOk = false;

    bool ray(Vec start, Vec& end, Vec& normal, void* ignore) {
      if (!rayChecked) {
        rayChecked = true;
        static const uint8_t signature[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x89, 0x4D, 0xF8 };
        rayOk = VrGameMemory::matches(0x458440, signature, sizeof(signature)) && VrGameMemory::readable(0x11DEA10, 4);
      }
      if (!rayOk) return false;
      auto tes = *reinterpret_cast<void**>(0x11DEA10);
      if (!tes) return false;
      auto delta = end - start; float length = scene::distance(delta, { });
      if (!std::isfinite(length) || length < 1) return false;
      auto direction = delta * (1 / length);
      for (unsigned i = 0; i < 8; i++) {
        alignas(16) unsigned char data[0xB0] { };
        scene::field<Vec>(data, 0) = start * .14287498593330383f; scene::field<Vec>(data, 0x10) = end * .14287498593330383f;
        scene::field<unsigned>(data, 0x24) = 6; scene::field<float>(data, 0x40) = 1; scene::field<int>(data, 0x44) = scene::field<int>(data, 0x50) = -1;
        auto node = reinterpret_cast<void*(__thiscall*)(void*, void*, bool)>(0x458440)(tes, data, true);
        auto fraction = scene::field<float>(data, 0x40);
        if (!std::isfinite(fraction) || fraction < 0 || fraction > 1) return false;
        auto hit = start + (end - start) * fraction;
        void* ref = owner(node);
        if (!node && fraction >= 1) return false;
        if (ref != ignore) {
          normal = scene::field<Vec>(data, 0x30); float n = scene::distance(normal, { });
          if (!std::isfinite(n) || n < .1f) return false;
          normal = normal * (1 / n); end = hit; return true;
        }
        start = hit + direction * 2;
        if (scene::distance(start, end) < 2) return false;
      }
      return false;
    }

    // ---- lamp_light_adapter.hpp (MIT): three fill point lights in the shadow scene ------------------------------------
    namespace fills {
      void* points[3] { }; void* records[3] { };
      bool checked = false, supported = false; unsigned allocations = 0, activeCount = 0;
      bool verify() {
        if (checked) return supported;
        checked = true;
        const unsigned char factory[] = { 0x56, 0x68, 0x10, 1, 0, 0, 0xE8, 0xF5, 0x3C, 2, 0 };
        const unsigned char queue[] = { 0x6A, 0xFF, 0x68, 0x68, 0x79, 0xF2, 0, 0x64, 0xA1, 0, 0, 0 };
        const unsigned char ctor[] = { 0x6A, 0xFF, 0x68, 0x4E, 0xA3, 0xF2, 0, 0x64, 0xA1, 0, 0, 0 };
        const unsigned char alloc[] = { 0x51, 0x8B, 0x44, 0x24, 8, 0x85, 0xC0, 0x75, 5, 0xB8, 1, 0 };
        const unsigned char refresh[] = { 0x83, 0xEC, 0x2C, 0x57, 0x8B, 0xF9, 0x8B, 0x4C, 0x24, 0x34, 0x8B, 0x81 };
        supported = VrGameMemory::matches(0xA7D6E0, factory, sizeof factory) && VrGameMemory::matches(0xB5ECA0, queue, sizeof queue)
          && VrGameMemory::matches(0xB9FDA0, ctor, sizeof ctor) && VrGameMemory::matches(0xAA1070, alloc, sizeof alloc)
          && VrGameMemory::matches(0xB5D300, refresh, sizeof refresh);
        return supported;
      }
      void* root() { return *reinterpret_cast<void**>(0x11F91C8); }
      void* registered(void* sceneRoot, void* light) {
        struct Entry { Entry* next; Entry* previous; void* value; };
        auto e = scene::field<Entry*>(sceneRoot, 0xB4);
        for (unsigned n = 0; e && n < 1024; e = e->next, ++n) if (e->value && scene::field<void*>(e->value, 0xF8) == light) return e->value;
        return nullptr;
      }
      void disable() {
        activeCount = 0;
        if (!supported) return;
        auto s = root();
        for (auto p : points) if (p) {
          scene::field<float>(p, 0xC4) = 0; scene::field<bool>(p, 0x9C) = false; scene::field<unsigned>(p, 0x30) |= 1;
          if (s) if (auto data = registered(s, p)) reinterpret_cast<void(__thiscall*)(void*, void*)>(0xB5D300)(s, data);
        }
      }
      bool ensure(int i) {
        if (!verify()) return false;
        if (!points[i]) { points[i] = reinterpret_cast<void*(__cdecl*)()>(0xA7D6E0)(); if (!points[i]) return false; scene::retain(points[i]); ++allocations; }
        if (!records[i]) {
          auto memory = reinterpret_cast<void*(__cdecl*)(unsigned)>(0xAA1070)(0x250);
          if (!memory) return false;
          records[i] = reinterpret_cast<void*(__thiscall*)(void*)>(0xB9FDA0)(memory); scene::retain(records[i]);
          scene::field<unsigned char>(records[i], 0xF4) = 1; scene::field<unsigned char>(records[i], 0xF5) = 0;
          scene::field<void*>(records[i], 0xF8) = points[i]; scene::retain(points[i]);
          scene::field<unsigned char>(records[i], 0xFC) = 1;
        }
        return true;
      }
      void apply(int i, Vec position, float radius, float brightness, const float* rgb) {
        if (!ensure(i)) return;
        auto s = root(); if (!s) return;
        auto p = points[i];
        scene::field<unsigned>(p, 0x30) = (scene::field<unsigned>(p, 0x30) & ~1u) | 0x60000020u;
        scene::field<bool>(p, 0x9C) = brightness > .001f; scene::field<unsigned char>(p, 0x9D) = 2;
        scene::field<bool>(p, 0x9E) = false; scene::field<unsigned char>(p, 0x9F) = 0;
        auto t = scene::world(p); t.p = position; t.scale = 1; scene::local(p) = t; scene::field<scene::Transform>(p, 0x68) = t;
        scene::field<float>(p, 0xC4) = brightness; scene::field<Vec>(p, 0xC8) = { };
        scene::field<Vec>(p, 0xD4) = { rgb[0], rgb[1], rgb[2] }; scene::field<float>(p, 0xE0) = radius;
        scene::field<float>(p, 0xE4) = 1; scene::field<void*>(p, 0xE8) = nullptr; scene::field<void*>(p, 0xEC) = nullptr;
        scene::field<float>(p, 0xF0) = 0; scene::field<float>(p, 0xF4) = 1; scene::field<float>(p, 0xF8) = 0;
        if (auto data = registered(s, p)) reinterpret_cast<void(__thiscall*)(void*, void*)>(0xB5D300)(s, data);
        else if (brightness > .001f) { scene::field<void*>(records[i], 0x240) = scene::field<void*>(s, 0x1E0); reinterpret_cast<void(__thiscall*)(void*, void*)>(0xB5ECA0)(s, records[i]); }
        if (brightness > .001f) ++activeCount;
      }
    }

    // ---- our state ---------------------------------------------------------------------------------------------------
    VrFlashlightConfig g_cfg;
    bool g_checked = false, g_nativeOk = false;

    // wrist_light.hpp's nativeLight (MIT): the PipBoyLight spell's LightEffect on the player, its NiPointLight (LightEffect +0x48,
    // fnv-decomp include/LightEffect.h; vtable 0x0107A2CC = ??_7LightEffect; 0x0093CCD0 = MagicSystem::GetPipBoyLightSpell)
    void* nativeLight(void* player) {
      if (!g_checked) {
        g_checked = true;
        static const uint8_t getBytes[] = { 0x55, 0x8B, 0xEC, 0xA1, 0x8C, 0x35, 0x1C, 0x01 };   // as vr_net.cpp ownPipBoyLight
        g_nativeOk = VrGameMemory::matches(0x93CCD0, getBytes, sizeof(getBytes));
      }
      if (!g_nativeOk || !player || !VrGameMemory::readable(uintptr_t(player) + 0x94, 4)) return nullptr;
      auto item = reinterpret_cast<unsigned char*(__cdecl*)()>(0x93CCD0)();
      if (!item) return nullptr;
      auto target = static_cast<unsigned char*>(player) + 0x94; auto vt = scene::field<void**>(target, 0);
      struct Entry { unsigned char* effect; Entry* next; };
      auto first = reinterpret_cast<Entry*(__thiscall*)(void*)>(vt[2])(target);
      for (unsigned n = 0; first && n < 128; first = first->next, ++n) {
        auto e = first->effect;
        if (e && scene::field<unsigned>(e, 0) == 0x107A2CC && scene::field<void*>(e, 8) == item + 0x18) return scene::field<void*>(e, 0x48);
      }
      return nullptr;
    }

    // The light as the game had it (wrist_light.hpp's restore)
    void* g_changed = nullptr;
    scene::Transform g_originalLocal { };
    float g_originalFade = 0, g_originalRadius = 0;
    Vec   g_originalColour { };

    void restoreLight(void* light) {
      if (light && light == g_changed) {
        scene::local(light) = g_originalLocal; scene::field<float>(light, 0xC4) = g_originalFade;
        scene::field<float>(light, 0xE0) = g_originalRadius; scene::field<Vec>(light, 0xD4) = g_originalColour;
        scene::update(light);
      }
      g_changed = nullptr;
      fills::disable();
    }

    void refreshShadowLight(void* light) {
      if (!fills::verify()) return;   // 0xB5D300's bytes checked there
      if (auto shadow = *reinterpret_cast<void**>(0x11F91C8)) {
        if (auto data = fills::registered(shadow, light))
          reinterpret_cast<void(__thiscall*)(void*, void*)>(0xB5D300)(shadow, data);
      }
    }

    // The gesture
    bool     g_armed = false, g_fired = false, g_taking = false;
    std::chrono::steady_clock::time_point g_pressAt;
    float    g_apartAtFire = -1.0f;
    bool     g_leftTriggerWas = false;
    uint32_t g_nearMissLogs = 0;
    bool     g_requested = false;
    std::chrono::steady_clock::time_point g_requestAt;

    // The lamp model (wrist-beam.nif's FCLampGear under the drawn left hand)
    void* g_lampRoot = nullptr;   // the clone, held
    void* g_lamp     = nullptr;   // FCLampGear, retained
    bool  g_lampTried = false, g_lampMissing = false;

    // The frame
    bool  g_wasOn = false, g_started = false;
    std::chrono::steady_clock::time_point g_lastFrame, g_statsSince;
    // 5 s stats
    double   g_onSeconds = 0, g_cpuUs = 0, g_cpuMaxUs = 0;
    uint32_t g_frames = 0, g_hits = 0, g_fromHand = 0, g_fromController = 0, g_fillFrames = 0, g_statLines = 0;
    // 06/12 (Filthy Flashlight 1.0.1, MIT; its notes: "the flashlight turned off through doors: now restored automatically after interior /
    // exterior cell transitions when it was on before the door, and kept off when switched off by hand"; its plugin's 'WRIST LIGHT restored
    // after cell change'; the source of 1.0.1 is not public, written here from the notes): the light as the player left it in game, the cell
    // then, a save's load seen while out of the game (its own light state rules), and back in game in another cell with the light gone, the
    // game's Pip-Boy control asked once (d3d9.vrFlashlightRestoreAfterDoor)
    bool      g_wanted = false, g_wasPlaying = false, g_saveLoadSeen = false, g_restoreWatch = false, g_restoreAsked = false;
    bool      g_restoreAsk = false, g_restoreRequest = false;
    uintptr_t g_cellBefore = 0;
    std::chrono::steady_clock::time_point g_backAt, g_askAt;
    uint32_t  g_restores = 0, g_restoreLogs = 0, g_nearPulls = 0, g_nearHits = 0;

    uintptr_t parentCellOf(void* player) {
      return player && VrGameMemory::readable(uintptr_t(player) + 0x40, 4) ? *reinterpret_cast<uintptr_t*>(uintptr_t(player) + 0x40) : 0;
    }

    bool saveLoading() {
      if (!VrGameMemory::readable(VrGame::SaveLoadGame, 4))
        return false;

      auto game = *reinterpret_cast<const uint8_t* const*>(VrGame::SaveLoadGame);

      if (game && VrGameMemory::readable(uintptr_t(game) + VrGame::SaveLoadFlags, 4)
       && (*reinterpret_cast<const uint32_t*>(game + VrGame::SaveLoadFlags) & VrGame::SaveLoadLoading))
        return true;

      return VrGameMemory::readable(VrGame::LoadingNewGame, 1) && *reinterpret_cast<const uint8_t*>(VrGame::LoadingNewGame);
    }
    // round 2: the drawn hand's distance from the controller, the beam's angle off the controller's pointing ray, no drawn hand kept
    double   g_handGapSum = 0, g_handGapMax = 0, g_offSum = 0;
    uint32_t g_handGapFrames = 0, g_noDrawn = 0, g_probeLines = 0;
    // the last frame's ray, for the probe line
    Vec      g_lastOrigin, g_lastDir, g_lastEnd;
    bool     g_lastHit = false, g_lastFromHand = false;
    uint32_t g_lastLayer = 0;
    float    g_lastReach = 0, g_lastOff = 0, g_lastGap = -1;
    // round 3: the ray every Nth frame (it costs 0.3-0.5 ms when it meets something), the last distance and result kept between
    uint32_t g_rayTick = 0, g_rays = 0;
    // round 4: the right hand in the beam
    uint32_t g_blockedFrames = 0, g_partialFrames = 0, g_blockLogs = 0;
    float    g_blockMax = 0.0f;
    bool     g_wasBlocked = false;
    double   g_rayUs = 0;
    float    g_heldDistance = -1.0f;
    bool     g_heldHit = false;
    uint32_t g_heldLayer = 0;

    void* playerRef() { return VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<void**>(VrGame::Player) : nullptr; }

    // 06/12 round 2: the first-person model is DRAWN SHIFTED (VrWeaponHand::keepFirstPersonHands adds m_drawShift to its bones' world
    // translation), and at the frame's start its bones hold the game's update, not our placement: the hand's place and turn come from
    // firstPersonHand (kept right after our placement, shift added); the knuckles from the bones only as offsets in the hand's own frame
    bool fingerLocals(void* player, Vec& indexL, Vec& pinkyL, void*& handNode, float& handScale) {
      Vec hw, iw, pw;
      void* node = nullptr;
      bool drawnHand(void* player, Vec& hand, Vec& index, Vec& pinky, void*& handNode);
      if (!drawnHand(player, hw, iw, pw, node)) return false;
      auto t = scene::world(node);
      if (!std::isfinite(t.scale) || t.scale < .01f) return false;
      indexL = scene::inverseRotate(t, iw - hw) * (1 / t.scale);
      pinkyL = scene::inverseRotate(t, pw - hw) * (1 / t.scale);
      handNode = node;
      handScale = t.scale;
      return true;
    }

    // 06/12 round 4: the right hand's knuckle offsets in its own frame (as fingerLocals, for the beam's blocking)
    bool rightFingerLocals(void* player, Vec& indexL, Vec& pinkyL) {
      if (!player || !VrGameMemory::readable(uintptr_t(player) + VrGame::PlayerFirstPersonRoot, 4)) return false;
      uintptr_t root = *reinterpret_cast<uintptr_t*>(uintptr_t(player) + VrGame::PlayerFirstPersonRoot);
      static uintptr_t s_root = 0, s_hand = 0, s_index = 0, s_pinky = 0;
      if (!root) return false;
      if (root != s_root || !s_hand) {
        s_root  = root;
        s_hand  = vrFindGameObject(root, "Bip01 R Hand", 40);
        s_index = s_hand ? vrFindGameObject(s_hand, "Bip01 R Finger1", 8) : 0;
        s_pinky = s_hand ? vrFindGameObject(s_hand, "Bip01 R Finger4", 8) : 0;
      }
      if (!s_hand || !s_index || !s_pinky) return false;
      auto t = scene::world(reinterpret_cast<void*>(s_hand));
      if (!std::isfinite(t.scale) || t.scale < .01f) return false;
      indexL = scene::inverseRotate(t, scene::world(reinterpret_cast<void*>(s_index)).p - t.p) * (1 / t.scale);
      pinkyL = scene::inverseRotate(t, scene::world(reinterpret_cast<void*>(s_pinky)).p - t.p) * (1 / t.scale);
      return std::isfinite(indexL.x) && std::isfinite(pinkyL.x);
    }

    // The area two discs share (an angular disc of the beam and of a ball of the hand)
    float discOverlap(float d, float r1, float r2) {
      if (d >= r1 + r2) return 0.0f;
      if (d <= std::fabs(r1 - r2)) { float r = std::min(r1, r2); return 3.14159265f * r * r; }
      float a = r1 * r1 * std::acos(std::clamp((d * d + r1 * r1 - r2 * r2) / (2 * d * r1), -1.0f, 1.0f));
      float b = r2 * r2 * std::acos(std::clamp((d * d + r2 * r2 - r1 * r1) / (2 * d * r2), -1.0f, 1.0f));
      float c = 0.5f * std::sqrt(std::max(0.0f, (-d + r1 + r2) * (d + r1 - r2) * (d - r1 + r2) * (d + r1 + r2)));
      return a + b - c;
    }

    // The first-person left hand and its two knuckle bones, as their nodes hold them (the model's own, shifted space)
    bool drawnHand(void* player, Vec& hand, Vec& index, Vec& pinky, void*& handNode) {
      if (!player || !VrGameMemory::readable(uintptr_t(player) + VrGame::PlayerFirstPersonRoot, 4)) return false;
      uintptr_t root = *reinterpret_cast<uintptr_t*>(uintptr_t(player) + VrGame::PlayerFirstPersonRoot);
      static uintptr_t s_root = 0, s_hand = 0, s_index = 0, s_pinky = 0;
      if (!root) return false;
      if (root != s_root || !s_hand) {
        s_root  = root;
        s_hand  = vrFindGameObject(root, "Bip01 L Hand", 40);
        s_index = s_hand ? vrFindGameObject(s_hand, "Bip01 L Finger1", 8) : 0;
        s_pinky = s_hand ? vrFindGameObject(s_hand, "Bip01 L Finger4", 8) : 0;
      }
      if (!s_hand || !s_index || !s_pinky) return false;
      hand  = scene::world(reinterpret_cast<void*>(s_hand)).p;
      index = scene::world(reinterpret_cast<void*>(s_index)).p;
      pinky = scene::world(reinterpret_cast<void*>(s_pinky)).p;
      handNode = reinterpret_cast<void*>(s_hand);
      return std::isfinite(hand.x) && std::isfinite(index.x) && std::isfinite(pinky.x);
    }

    using LoadFn   = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn  = void* (__thiscall*)(void* object, void* process);
    using InitFn   = void  (__thiscall*)(void* process, float scale);
    using FreeFn   = void  (__thiscall*)(void* process);
    using AssignFn = void* (__thiscall*)(void* pointer, void* object);

    void* lampModel() {
      if (g_lamp || g_lampTried) return g_lamp;
      g_lampTried = true;
      void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, 4) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, "Meshes\\FilthyCasual\\wrist-beam.nif", 0, 1, 0, 0, 0) : nullptr;
      if (!cached) {
        g_lampMissing = true;
        Logger::info("VR: Flashlight: no lamp model (Data\\Meshes\\FilthyCasual\\wrist-beam.nif not installed): the light works without it");
        return nullptr;
      }
      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
      reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      if (!copy) return nullptr;
      reinterpret_cast<AssignFn>(VrGame::NiPointerAssign)(&g_lampRoot, copy);
      uintptr_t lamp = vrFindGameObject(uintptr_t(g_lampRoot), "FCLampGear", 16);
      if (!lamp) {
        Logger::warn("VR: Flashlight: the lamp model has no FCLampGear node: not drawn");
        return nullptr;
      }
      g_lamp = reinterpret_cast<void*>(lamp);
      scene::retain(g_lamp);
      Logger::info("VR: Flashlight: the lamp model read (wrist-beam.nif's FCLampGear; its beam sheets and cord not used)");
      return g_lamp;
    }

    void hideLamp() {
      if (g_lamp) scene::field<unsigned>(g_lamp, VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;
    }

    // The lamp under the drawn hand bone, its frame given in the hand's own space (wrist_light.hpp's frame: y the beam, x = y x dorsal,
    // z = x x y; the glove mount 4 u along the knuckles, 4.1 u to the back of the hand): drawn with the model wherever it is drawn
    void placeLamp(void* handNode, Vec dirL, Vec dorsalL, float handScale) {
      void* lamp = lampModel();
      if (!lamp || !handNode || handScale < .01f) return;
      if (scene::parent(lamp) != handNode)
        scene::moveParent(lamp, handNode);
      auto y = dirL; auto x = scene::cross(y, dorsalL); float xl = scene::distance(x, { });
      if (xl < 1e-4f) return;
      x = x * (1 / xl); auto z = scene::cross(x, y);
      scene::Transform frame { { { x.x, y.x, z.x }, { x.y, y.y, z.y }, { x.z, y.z, z.z } }, (dirL * 4.f + dorsalL * 4.1f) * (1 / handScale), 1 / handScale };
      scene::field<unsigned>(lamp, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
      scene::local(lamp) = frame;
      scene::update(lamp);
    }

    Vec turnBy(const VrGameRotation& r, Vec v) {
      return { r.m[0][0] * v.x + r.m[0][1] * v.y + r.m[0][2] * v.z, r.m[1][0] * v.x + r.m[1][1] * v.y + r.m[1][2] * v.z,
               r.m[2][0] * v.x + r.m[2][1] * v.y + r.m[2][2] * v.z };
    }

    Vec unitOf(Vec v, Vec fallback) {
      float l = scene::distance(v, { });
      return l > 1e-5f ? v * (1 / l) : fallback;
    }

    // The beam's first stop: ours (vrOwnCarAimRay: the tanks' aim, proven 05/12; skips the player's own collision) or Filthy's
    bool beamRay(Vec from, Vec dir, float reach, void* player, bool ported, Vec& point, uint32_t& layer) {
      if (ported) {
        Vec end = from + dir * reach, normal { };
        layer = 0;
        bool hit = ray(from, end, normal, player);
        point = end;
        return hit;
      }
      VrVector3 a = { from.x, from.y, from.z }, b = { from.x + dir.x * reach, from.y + dir.y * reach, from.z + dir.z * reach }, at { };
      if (!vrOwnCarAimRay(a, b, at, layer)) return false;
      point = { at.x, at.y, at.z };
      return true;
    }
  }


  void vrFlashlightConfigure(const VrFlashlightConfig& config) {
    g_cfg = config;
    Logger::info(str::format("VR: Flashlight: ", config.enabled ? "on" : "OFF", " (d3d9.vrFlashlight; Filthy Flashlight's native path, MIT): the game's Pip-Boy light, while on, carried to where the drawn left knuckles' beam meets the world",
      "; fill lights ", config.fills ? "on" : "off", " (d3d9.vrFlashlightFill); lamp model ", config.model ? "on" : "off", " (d3d9.vrFlashlightModel); gesture ",
      config.gesture ? str::format("right hand at the Pip-Boy + left trigger held ", config.holdSeconds, " s") : std::string("off"), " (d3d9.vrFlashlightGesture); colour ",
      config.rgb[0], " ", config.rgb[1], " ", config.rgb[2], " (d3d9.vrFlashlightColor); no shadow map, no projector pass (none drawn by us)"));
  }


  bool vrFlashlightOn() {
    return g_wasOn;
  }


  uint32_t vrFlashlightInput(bool playing, bool allowed, bool rightAtPipBoy, bool leftTrigger, float apartM) {
    uint32_t result = 0;
    bool active = g_cfg.enabled && g_cfg.gesture && vrOptionsFlashlightOn() && playing;
    // 06/12 (Filthy Flashlight 1.0.1): the light asked back after a door (vrFlashlightFrame), on foot in game
    uint32_t restore = 0;

    if (g_restoreAsk && playing && allowed) {
      g_restoreAsk = false;
      g_restoreRequest = true;
      restore = 4u;
    }

    bool fresh = leftTrigger && !g_leftTriggerWas;
    g_leftTriggerWas = leftTrigger;

    // round 2: a press with the hands together that did not count, and why (the user switched by the right grip only)
    if (fresh && !(active && allowed && rightAtPipBoy) && apartM >= 0.0f && apartM < 0.30f && g_nearMissLogs < 30) {
      g_nearMissLogs++;
      Logger::info(str::format("VR: Flashlight: the left trigger pressed with the right controller ", int(apartM * 100.0f), " cm from the left one, NOT a switch: ",
        !active ? "the feature, the gesture or play off" : !allowed ? "not on foot, or sighting a scope" : "the right hand not at the Pip-Boy's screen (its 15 cm test, the Pip-Boy closed, no two-hand grip)"));
    }

    if (!leftTrigger) {
      g_armed = g_fired = g_taking = false;
      return restore;
    }

    // A fresh press of the left trigger with the right hand at the Pip-Boy (on foot, not sighting) arms it; taken from the rest until let go
    if (!g_taking && active && allowed && rightAtPipBoy) {
      g_taking = true;
      g_armed  = true;
      g_fired  = false;
      g_pressAt = std::chrono::steady_clock::now();
    }

    if (!g_taking)
      return restore;

    result |= 1u;

    if (g_armed && !rightAtPipBoy)
      g_armed = false;   // the right hand left before the hold: no switch (the trigger stays ours until let go)

    if (g_armed && !g_fired && std::chrono::duration<float>(std::chrono::steady_clock::now() - g_pressAt).count() >= g_cfg.holdSeconds) {
      g_fired = true;
      g_apartAtFire = apartM;
      result |= 4u;
    }

    return result | restore;
  }


  void vrFlashlightNoteRequest(bool asked, float holdSeconds) {
    if (g_restoreRequest) {
      g_restoreRequest = false;
      g_askAt = std::chrono::steady_clock::now();
      Logger::info(str::format("VR: Flashlight: back on after the door: the game's Pip-Boy control held ", holdSeconds, " s ",
        asked ? "now" : "NOT (its setting not found, or a switch already running)", " (d3d9.vrFlashlightRestoreAfterDoor; Filthy Flashlight 1.0.1)"));
      return;
    }

    g_requested = asked;
    g_requestAt = std::chrono::steady_clock::now();
    Logger::info(str::format("VR: Flashlight: the wrist gesture (right hand at the Pip-Boy, ", int(g_apartAtFire * 100.0f), " cm from the left controller; left trigger held ",
      g_cfg.holdSeconds, " s): the game's Pip-Boy control held ", holdSeconds, " s ", asked ? "now" : "NOT (its setting not found, or a switch already running)"));
  }


  void vrFlashlightWarmup() {
    if (!g_cfg.enabled || !g_cfg.model || g_lampTried)
      return;

    auto t0 = std::chrono::steady_clock::now();
    bool read = lampModel() != nullptr;
    Logger::info(str::format("VR: Flashlight: the lamp model ", read ? "read" : "NOT read", " on a main-menu frame in ",
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms (not at the first switch on)"));
  }


  void vrFlashlightFrame(bool playing, bool hasLeft, const VrVector3& leftAt, const VrVector3& leftForward,
      bool hasDrawn, const VrVector3& drawnAt, const VrGameRotation& drawnRotation,
      bool hasRight, const VrVector3& rightAt, const VrGameRotation& rightRotation) {
    auto now = std::chrono::steady_clock::now();
    float dt = g_started ? std::chrono::duration<float>(now - g_lastFrame).count() : 0.0f;
    g_lastFrame = now;

    if (!g_started) {
      g_started = true;
      g_statsSince = now;
    }

    void* player = playerRef();
    void* light = playing ? nativeLight(player) : nullptr;
    bool feature = g_cfg.enabled && vrOptionsFlashlightOn();

    // 06/12 (Filthy Flashlight 1.0.1): back on after a door (see g_wanted)
    {
      uintptr_t cell = parentCellOf(player);

      if (!playing) {
        if (saveLoading())
          g_saveLoadSeen = true;
      } else {
        if (!g_wasPlaying) {
          bool door = g_cellBefore && cell && cell != g_cellBefore;
          g_restoreWatch = g_cfg.restoreAfterDoor && feature && door && g_wanted && !g_saveLoadSeen;
          g_restoreAsked = false;
          g_backAt = now;

          if (door && g_wanted && g_restoreLogs < 60) {
            g_restoreLogs++;
            Logger::info(str::format("VR: Flashlight: back in game in another cell with the light on before it: ", g_saveLoadSeen ? "a save was loaded, its own light state stays"
              : !g_cfg.restoreAfterDoor ? "not restored (d3d9.vrFlashlightRestoreAfterDoor False)" : !feature ? "the feature is off" : light ? "the game kept it on"
              : "it went off: asked back in 0.75 s unless it comes back by itself"));
          }

          g_saveLoadSeen = false;
        }

        float since = std::chrono::duration<float>(now - g_backAt).count();

        if (g_restoreWatch) {
          if (light) {
            if (g_restoreAsked && g_restoreLogs < 60) {
              g_restoreLogs++;
              Logger::info(str::format("VR: Flashlight: restored after the door, ", since, " s back in game"));
            }

            g_restoreWatch = false;
          } else if (!g_restoreAsked && since >= 0.75f) {
            g_restoreAsked = true;
            g_restoreAsk = true;
            g_askAt = now;
            g_restores++;
          } else if (g_restoreAsked && std::chrono::duration<float>(now - g_askAt).count() >= 4.0f) {
            g_restoreAsk = false;
            g_restoreWatch = false;

            if (g_restoreLogs < 60) {
              g_restoreLogs++;
              Logger::info("VR: Flashlight: NOT back 4 s after asking for it after the door (left off)");
            }
          }
        } else {
          g_wanted = light != nullptr;   // in game: as the player has it (switched off by hand stays off)
        }

        g_cellBefore = cell;
      }

      g_wasPlaying = playing;
    }
    bool on = feature && light != nullptr;

    // The toggle's line: the Pip-Boy light came on / went off
    if (on != g_wasOn) {
      bool byGesture = g_requested && std::chrono::duration<float>(now - g_requestAt).count() < 3.0f;
      Logger::info(str::format("VR: Flashlight: ", on ? "on" : "off", byGesture ? " (the wrist gesture" : " (the game's Pip-Boy light: its control or the temple gesture",
        byGesture ? str::format(", the right hand ", int(g_apartAtFire * 100.0f), " cm from the left controller)") : std::string(")"),
        "; path: the game's Pip-Boy light carried to the beam's spot", g_cfg.fills ? " + 3 fill lights" : "", g_cfg.model ? (g_lampMissing ? "; no lamp model" : "; lamp on the drawn knuckles") : ""));
      g_requested = false;

      if (!on) {
        restoreLight(light);
        hideLamp();
      }

      g_wasOn = on;
    }

    if (!feature && g_changed) {
      restoreLight(light);
      hideLamp();
    }

    if (!on) {
      if (g_lamp) hideLamp();
    } else {
      LARGE_INTEGER t0, t1, freq;
      QueryPerformanceCounter(&t0);
      g_onSeconds += dt;
      g_frames++;

      // The knuckle frame (wrist_light.hpp): index and little finger bases off the wrist, in the hand's own frame, turned by the hand as DRAWN
      Vec h, direction, dorsal, origin, indexL, pinkyL, dirL, dorsalL;
      void* handNode = nullptr;
      float handScale = 1.0f;
      bool fromHand = hasDrawn && fingerLocals(player, indexL, pinkyL, handNode, handScale);
      Vec ctrl = { leftAt.x, leftAt.y, leftAt.z };

      if (!hasDrawn)
        g_noDrawn++;

      if (fromHand) {
        dirL = unitOf((indexL + pinkyL) * .5f, { 1, 0, 0 });
        dorsalL = unitOf(scene::cross(indexL, pinkyL), { 0, 0, 1 });
        fromHand = scene::distance((indexL + pinkyL) * .5f, { }) >= .01f && scene::distance(scene::cross(indexL, pinkyL), { }) >= .01f;
      }

      if (fromHand) {
        h = { drawnAt.x, drawnAt.y, drawnAt.z };
        direction = unitOf(turnBy(drawnRotation, dirL), { 1, 0, 0 });
        dorsal = unitOf(turnBy(drawnRotation, dorsalL), { 0, 0, 1 });
        origin = h + direction * (4.f * handScale) + dorsal * (4.1f * handScale);   // the glove mount

        // The drawn wrist's distance from the controller's grip (normal: about 10-12 cm); past 45 cm the controller's aim instead
        if (hasLeft) {
          float gap = scene::distance(h, ctrl);
          g_handGapSum += gap / VrGameUnitsPerMetre * 100.0;
          g_handGapMax = std::max(g_handGapMax, double(gap) / VrGameUnitsPerMetre * 100.0);
          g_handGapFrames++;
          g_lastGap = gap / VrGameUnitsPerMetre * 100.0f;

          if (gap > 0.45f * VrGameUnitsPerMetre)
            fromHand = false;
        }
      }

      if (!fromHand) {
        if (!hasLeft) {
          QueryPerformanceCounter(&t1);
          return;
        }
        direction = { leftForward.x, leftForward.y, leftForward.z };
        float l = scene::distance(direction, { });
        if (l < 1e-3f) return;
        direction = direction * (1 / l);
        dorsal = { 0, 0, 1 };
        origin = ctrl + direction * 6.f;
        g_fromController++;
      } else {
        g_fromHand++;
      }

      float rangeM = vrOptionsFlashlightRangeM(), angle = vrOptionsFlashlightBeamDeg(), brightness = vrOptionsFlashlightBrightness();
      float reach = rangeM * VrGameUnitsPerMetre;
      Vec end;
      uint32_t layer = 0;
      bool hit;

      if (g_heldDistance < 0.0f || (++g_rayTick % std::max(g_cfg.rayEvery, 1u)) == 0) {
        LARGE_INTEGER r0, r1, rf;
        QueryPerformanceCounter(&r0);
        hit = beamRay(origin + direction * 8, direction, reach, player, g_cfg.portedRay, end, layer);
        QueryPerformanceCounter(&r1);
        QueryPerformanceFrequency(&rf);
        g_rayUs += double(r1.QuadPart - r0.QuadPart) * 1e6 / double(rf.QuadPart);
        g_rays++;
        g_heldDistance = hit ? scene::distance(origin, end) : -2.0f;
        g_heldHit = hit;
        g_heldLayer = layer;
      } else {
        // between rays: the same distance along this frame's beam (the direction is never late)
        hit = g_heldHit;
        layer = g_heldLayer;
        end = origin + direction * (hit ? g_heldDistance : reach);
      }

      // round 2: nothing within reach: the light this far along the beam (it never goes dark while on)
      if (!hit)
        end = origin + direction * std::min(reach, g_cfg.missMetres * VrGameUnitsPerMetre);

      // the beam off the controller's pointing ray (degrees)
      Vec pointing = unitOf({ leftForward.x, leftForward.y, leftForward.z }, direction);
      float off = std::acos(std::clamp(direction.x * pointing.x + direction.y * pointing.y + direction.z * pointing.z, -1.0f, 1.0f)) * 57.29578f;
      g_offSum += off;
      g_lastOrigin = origin; g_lastDir = direction; g_lastEnd = end; g_lastHit = hit; g_lastLayer = layer;
      g_lastReach = reach; g_lastOff = off; g_lastFromHand = fromHand;

      if (g_changed != light) {
        g_changed = light;
        g_originalLocal = scene::local(light); g_originalFade = scene::field<float>(light, 0xC4);
        g_originalRadius = scene::field<float>(light, 0xE0); g_originalColour = scene::field<Vec>(light, 0xD4);
      }

      auto target = scene::world(light);
      float distance = scene::distance(origin, end);
      float radius = std::clamp(distance * std::tan(angle * .5f * .0174532925f), hit ? 30.f : 60.f, 850.f);
      // toward the lamp from the surface (our ray gives no normal): the lit side
      // 06/12 (Filthy Flashlight 1.0.1's "off-axis jump in small dark rooms"; d3d9.vrFlashlightNearPull): the pull back above is at least 10.5
      // units (radius 30 at the least), so a wall under ~26 cm from the lamp put the light at the lamp or behind it, lighting the hand and the
      // room round it instead of the spot: at most a quarter of the way back toward the lamp
      float pull = std::min(radius * .35f, 40.f);

      if (hit && scene::distance(origin, end) < 0.25f * VrGameUnitsPerMetre)
        g_nearHits++;

      if (hit && g_cfg.nearPull && pull > 0.25f * scene::distance(origin, end)) {
        pull = 0.25f * scene::distance(origin, end);
        g_nearPulls++;
      }

      target.p = hit ? end - direction * pull : end;
      float dimmer = brightness * fade(distance, reach);

      // 06/12 round 4 (user: "in the original, the other hand in front of the light showed its shadow"; d3d9.vrFlashlightHandBlocks): the right
      // hand AS DRAWN (firstPersonHand, its wrist, knuckles and fingertips as 4.5 cm balls) against the beam's cone between the lamp and the
      // spot: the share of the cone it covers dims the spot; covering half or more, the light sits on the hand (lit) and the wall goes dark.
      // Not a shaped shadow: the game's point light has no shadow map here
      float cover = 0.0f;

      if (g_cfg.handBlocks && hasRight) {
        Vec iL, pL;
        Vec rh = { rightAt.x, rightAt.y, rightAt.z };
        bool fingers = rightFingerLocals(player, iL, pL);
        Vec mid = fingers ? (iL + pL) * .5f : Vec { 8.f, 0.f, 0.f };
        Vec points[3] = { rh, rh + turnBy(rightRotation, mid), rh + turnBy(rightRotation, mid * 1.9f) };
        float half = angle * .5f * .0174532925f, keep = 1.0f, nearest = 1e9f;
        const float ball = 0.045f * VrGameUnitsPerMetre;
        Vec nearestAt { };

        for (const Vec& p : points) {
          Vec v = p - origin;
          float t = v.x * direction.x + v.y * direction.y + v.z * direction.z;
          float len = scene::distance(v, { });

          if (t < 6.0f || t > distance - 5.0f || len < 1.0f)
            continue;

          float theta = std::atan2(scene::distance(v - direction * t, { }), t);
          float rho = std::asin(std::min(ball / len, 1.0f));
          float f = std::min(discOverlap(theta, half, rho) / (3.14159265f * half * half), 1.0f);

          if (f > 0.0f && t < nearest) {
            nearest = t;
            nearestAt = p;
          }

          keep *= 1.0f - f;
        }

        cover = 1.0f - keep;

        if (cover >= 0.5f) {
          target.p = nearestAt - direction * 3.0f;
          radius = 30.0f;
          dimmer = brightness * 0.8f;
          g_blockedFrames++;
        } else if (cover > 0.05f) {
          dimmer *= 1.0f - cover;
          g_partialFrames++;
        }

        g_blockMax = std::max(g_blockMax, cover);
        bool blocked = cover >= 0.5f;

        if (blocked != g_wasBlocked && g_blockLogs < 40) {
          g_blockLogs++;
          Logger::info(blocked ? str::format("VR: Flashlight: the beam blocked by the right hand: ", int(cover * 100.0f), "% of the cone, the light on the hand ",
                                   nearest / VrGameUnitsPerMetre * 100.0f, " cm from the lamp (the spot dark)")
                               : std::string("VR: Flashlight: the beam free of the right hand again"));
        }

        g_wasBlocked = blocked;
      }

      scene::field<float>(light, 0xC4) = dimmer;
      scene::field<float>(light, 0xE0) = radius;
      scene::field<Vec>(light, 0xD4) = { g_cfg.rgb[0], g_cfg.rgb[1], g_cfg.rgb[2] };
      scene::field<bool>(light, 0x9E) = false;
      scene::setWorld(light, target);
      refreshShadowLight(light);
      g_hits += hit ? 1 : 0;

      // The three rim fills (lamp_light_adapter.hpp), only with d3d9.vrFlashlightFill
      fills::activeCount = 0;
      auto across = scene::cross(direction, dorsal); float acrossLen = scene::distance(across, { });

      if (g_cfg.fills && acrossLen > .001f && fills::verify()) {
        across = across * (1 / acrossLen); auto up = scene::cross(across, direction);
        float spread = std::tan(angle * .5f * .0174532925f) * .90f;

        for (int i = 0; i < 3; i++) {
          float theta = (i * 120.f + 90.f) * .0174532925f;
          auto r = direction + (across * std::cos(theta) + up * std::sin(theta)) * spread;
          r = r * (1 / scene::distance(r, { }));
          auto point = origin + r * reach; Vec n { };
          bool found = ray(origin + r * 8, point, n, player);
          float d = scene::distance(origin, point), rad = std::clamp(d * std::tan(angle * .5f * .0174532925f) * 1.05f, 40.f, 750.f);
          float power = found ? brightness * .65f * fade(d, reach) : 0;
          fills::apply(i, point + n * std::min(rad * .28f, 40.f), rad, power, g_cfg.rgb);
        }

        g_fillFrames++;
      } else {
        fills::disable();
      }

      // The lamp on the drawn knuckles (only from the drawn hand: never on the raw controller)
      if (g_cfg.model && fromHand)
        placeLamp(handNode, dirL, dorsalL, handScale);
      else
        hideLamp();

      QueryPerformanceCounter(&t1);
      QueryPerformanceFrequency(&freq);
      double us = double(t1.QuadPart - t0.QuadPart) * 1e6 / double(freq.QuadPart);
      g_cpuUs += us;
      g_cpuMaxUs = std::max(g_cpuMaxUs, us);
    }

    if (now - g_statsSince >= std::chrono::seconds(5)) {
      double win = std::chrono::duration<double>(now - g_statsSince).count();

      if (g_frames && g_statLines < 2000) {
        g_statLines++;
        Logger::info(str::format("VR: Stats flashlight: win=", win, " on_s=", g_onSeconds, " frames=", g_frames, " hit_pct=", g_frames ? 100.0 * g_hits / g_frames : 0.0,
          " from_hand=", g_fromHand, " from_controller=", g_fromController, " fills=", g_cfg.fills ? 1 : 0, " fill_frames=", g_fillFrames,
          " cpu_us=", g_frames ? g_cpuUs / g_frames : 0.0, " cpu_us_max=", g_cpuMaxUs, " gpu_pass=none lamp=", g_lamp ? 1 : 0,
          " range_m=", vrOptionsFlashlightRangeM(), " beam_deg=", vrOptionsFlashlightBeamDeg(), " brightness=", vrOptionsFlashlightBrightness(),
          " hand_gap_cm=", g_handGapFrames ? g_handGapSum / g_handGapFrames : -1.0, " hand_gap_cm_max=", g_handGapMax, " no_drawn=", g_noDrawn,
          " off_deg=", g_frames ? g_offSum / g_frames : 0.0, " miss_m=", g_cfg.missMetres, " ray=", g_cfg.portedRay ? "filthy" : "ours",
          " rays=", g_rays, " ray_us=", g_rays ? g_rayUs / g_rays : 0.0, " ray_every=", g_cfg.rayEvery,
          " hand_blocked_frames=", g_blockedFrames, " hand_partial_frames=", g_partialFrames, " hand_cover_max=", g_blockMax,
          " near_hits=", g_nearHits, " near_pulls=", g_nearPulls, " door_restores=", g_restores));

        // One frame's ray in full, and Filthy's own ray along the same line for comparison
        if (g_probeLines < 400) {
          g_probeLines++;
          Vec other = g_lastOrigin + g_lastDir * g_lastReach, n { };
          bool otherHit = ray(g_lastOrigin + g_lastDir * 8, other, n, player);
          Logger::info(str::format("VR: Flashlight probe: from ", g_lastFromHand ? "the drawn hand" : "the controller", " at ", g_lastOrigin.x, " ", g_lastOrigin.y, " ", g_lastOrigin.z,
            " way ", g_lastDir.x, " ", g_lastDir.y, " ", g_lastDir.z, " (", g_lastDir.z * 57.29578f, " deg up-ish), ", g_lastReach, " u long; ",
            g_lastHit ? str::format("our ray met layer ", g_lastLayer, " at ", scene::distance(g_lastOrigin, g_lastEnd) / VrGameUnitsPerMetre, " m")
                      : str::format("our ray met nothing: the light ", scene::distance(g_lastOrigin, g_lastEnd) / VrGameUnitsPerMetre, " m along the beam"),
            "; Filthy's ray ", otherHit ? str::format("met something at ", scene::distance(g_lastOrigin, other) / VrGameUnitsPerMetre, " m") : std::string("met nothing"),
            "; the beam ", g_lastOff, " deg off the left controller's pointing ray; the drawn wrist ", g_lastGap, " cm from the controller"));
        }
      }

      g_handGapSum = g_handGapMax = g_offSum = 0;
      g_handGapFrames = g_noDrawn = 0;
      g_rays = 0;
      g_rayUs = 0;
      g_blockedFrames = g_partialFrames = 0;
      g_nearHits = g_nearPulls = 0;
      g_blockMax = 0.0f;

      g_onSeconds = g_cpuUs = g_cpuMaxUs = 0;
      g_frames = g_hits = g_fromHand = g_fromController = g_fillFrames = 0;
      g_statsSince = now;
    }
  }

}
