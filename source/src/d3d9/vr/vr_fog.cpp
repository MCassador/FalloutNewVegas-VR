#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "vr_fog.h"
#include "vr_game_memory.h"
#include "vr_options.h"

namespace dxvk {

  namespace {

    // Sky::GetSingleton's static (0x011DEA20) and the shadow scene nodes' list BSShaderManager::GetFogProperty reads
    // (0x011F91C8, the property at +0x134 of the first)
    constexpr uintptr_t SkySingleton    = 0x011DEA20;
    constexpr uintptr_t ShadowScenes    = 0x011F91C8;
    constexpr uintptr_t SceneFogOffset  = 0x134;
    constexpr uintptr_t SkyModeOffset   = 0xF8;      // 3: outdoors, the full sky (decomp and JIP agree)
    constexpr uint32_t  SkyFull         = 3;
    // where the pair is looked for: the sky's fields after its colours, the property's first fields
    constexpr uintptr_t SkyLookFrom     = 0xCC, SkyLookTo = 0xF4;
    constexpr uintptr_t PropLookFrom    = 0x18, PropLookTo = 0x80;

    uint32_t  g_level      = 0;
    bool      g_found      = false;
    bool      g_gaveUp     = false;
    uint32_t  g_looks      = 0;
    uintptr_t g_skyAt      = 0;      // the sky's near (its far 4 bytes on)
    uintptr_t g_propAt     = 0;      // the property's near (its far 4 bytes on)
    float     g_wroteNear  = -1.0f, g_wroteFar = -1.0f;
    uint32_t  g_said       = 0;

    float readF(uintptr_t at) {
      float v;
      std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof(v));
      return v;
    }

    bool plausible(float nearD, float farD) {
      // 22/11 (the log's dump: the sky's +0xD4/+0xD8 = -10 / 100000, the fog property's +0x2C/+0x30 the same): the weathers'
      // near is negative, so a near under 0 is a distance too
      return std::isfinite(nearD) && std::isfinite(farD) && nearD > -1.0e5f && farD > nearD + 1.0f && farD < 5.0e6f;
    }

    bool where(uintptr_t& sky, uintptr_t& prop) {
      sky = VrGameMemory::readable(SkySingleton, 4) ? *reinterpret_cast<const uintptr_t*>(SkySingleton) : 0;
      uintptr_t scene = VrGameMemory::readable(ShadowScenes, 4) ? *reinterpret_cast<const uintptr_t*>(ShadowScenes) : 0;
      prop = scene && VrGameMemory::readable(scene + SceneFogOffset, 4) ? *reinterpret_cast<const uintptr_t*>(scene + SceneFogOffset) : 0;
      return sky && prop && VrGameMemory::readable(sky, 0x100) && VrGameMemory::readable(prop, PropLookTo + 8);
    }

    // The first outdoor frames: a pair of the sky's distances the property holds too (as the atmosphere copied them)
    void dump(uintptr_t sky, uintptr_t prop) {
      static bool done = false;

      if (done)
        return;

      done = true;
      std::string text = "VR: Fog DIAG: the sky's floats +0xC0..+0xFC:";

      for (uintptr_t s = 0xC0; s < 0x100; s += 4)
        text += str::format(" ", std::hex, s, std::dec, "=", readF(sky + s));

      text += " | the fog property's +0x00..+0x7C:";

      for (uintptr_t p = 0x00; p < 0x80; p += 4)
        text += str::format(" ", std::hex, p, std::dec, "=", readF(prop + p));

      Logger::info(text);
    }

    void look(uintptr_t sky, uintptr_t prop) {
      dump(sky, prop);
      for (uintptr_t s = SkyLookFrom; s + 4 <= SkyLookTo; s += 4) {
        float nearD = readF(sky + s), farD = readF(sky + s + 4);

        if (!plausible(nearD, farD) || farD < 5000.0f)
          continue;

        for (uintptr_t p = PropLookFrom; p + 4 <= PropLookTo; p += 4) {
          if (readF(prop + p) == nearD && readF(prop + p + 4) == farD) {
            g_found  = true;
            g_skyAt  = s;
            g_propAt = p;
            Logger::info(str::format("VR: Fog: the outdoor fog's distances found: the sky's +0x", std::hex, s, " / +0x", s + 4, ", the fog property's +0x", p,
                                     " / +0x", p + 4, std::dec, " (now ", nearD, " to ", farD, " units); the VR menu's level ", g_level));
            return;
          }
        }
      }

      if (++g_looks >= 600) {
        g_gaveUp = true;
        Logger::warn("VR: Fog: the outdoor fog's distances were NOT found in the sky and its fog property over 600 outdoor frames: the fog left as the game makes it");
      }
    }

  }


  void vrFogSetLevel(uint32_t level) {
    level = std::min(level, VrFogSteps - 1);

    if (level != g_level)
      Logger::info(str::format("VR: Fog: the outdoor fog's level ", level, " (its distances x", VrFogFactors[level], ")"));

    g_level = level;
  }


  void vrFogBeforeDraw() {
    if (g_gaveUp || (g_level == 0 && g_wroteFar < 0.0f))
      return;

    uintptr_t sky = 0, prop = 0;

    if (!where(sky, prop))
      return;

    // the level back to normal: the property given the sky's own distances once
    if (g_level == 0) {
      if (g_found) {
        float nearD = readF(sky + g_skyAt), farD = readF(sky + g_skyAt + 4);
        float propNear = readF(prop + g_propAt), propFar = readF(prop + g_propAt + 4);

        if (plausible(nearD, farD) && propNear == g_wroteNear && propFar == g_wroteFar) {
          std::memcpy(reinterpret_cast<void*>(prop + g_propAt), &nearD, sizeof(float));
          std::memcpy(reinterpret_cast<void*>(prop + g_propAt + 4), &farD, sizeof(float));
        }
      }

      g_wroteNear = g_wroteFar = -1.0f;
      return;
    }

    uint32_t mode = *reinterpret_cast<const uint32_t*>(sky + SkyModeOffset);

    if (mode != SkyFull)
      return;

    if (!g_found) {
      look(sky, prop);
      return;
    }

    float nearD = readF(sky + g_skyAt), farD = readF(sky + g_skyAt + 4);

    // under water (its fog short) or numbers that are no distances: the game's own
    if (!plausible(nearD, farD) || farD < 5000.0f)
      return;

    // the property still the game's (its copy of the sky's) or ours (last frame's): anything else, a change we don't know: stop
    float propNear = readF(prop + g_propAt), propFar = readF(prop + g_propAt + 4);
    bool game = propNear == nearD && propFar == farD;
    bool ours = propNear == g_wroteNear && propFar == g_wroteFar;

    if (!game && !ours) {
      if (g_said++ < 5)
        Logger::warn(str::format("VR: Fog: the fog property holds ", propNear, " / ", propFar, ", neither the sky's ", nearD, " / ", farD,
                                 " nor ours: left alone this frame"));
      return;
    }

    const float factor = VrFogFactors[g_level];
    g_wroteNear = nearD * factor;
    g_wroteFar  = farD * factor;
    std::memcpy(reinterpret_cast<void*>(prop + g_propAt), &g_wroteNear, sizeof(float));
    std::memcpy(reinterpret_cast<void*>(prop + g_propAt + 4), &g_wroteFar, sizeof(float));

    static uint32_t logged = 0;

    if (logged++ % 3600 == 0)
      Logger::info(str::format("VR: Fog: outdoors, the fog's ", nearD, " to ", farD, " units drawn as ", g_wroteNear, " to ", g_wroteFar, " (x", factor, ")"));
  }

}
