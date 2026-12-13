#pragma once

#include <chrono>
#include <cstdint>

#include <windows.h>

namespace dxvk {

  /**
   * \brief 18/11 (the log: "gaze, holster, wheel and weapon hand" +8 / +16 ms in dozens of slow frames, usually
   *    0.01-0.2 ms): checkpoints inside that block of a frame, on the game's thread only. The block's end logs the
   *    largest gaps between them (from which checkpoint to which) when the block took 4 ms or more.
   */
  struct VrHitchProbe {
    static constexpr uint32_t Max = 128;
    const char* label[Max] = { };
    std::chrono::steady_clock::time_point at[Max];
    uint32_t count  = 0;
    uint32_t lost   = 0;
    DWORD    thread = 0;
    bool     on     = false;
  };

  inline VrHitchProbe g_vrHitchProbe;

  inline void vrHitchProbeBegin(const char* label) {
    VrHitchProbe& p = g_vrHitchProbe;
    p.count  = 0;
    p.lost   = 0;
    p.thread = GetCurrentThreadId();
    p.on     = true;
    p.label[0] = label;
    p.at[0]    = std::chrono::steady_clock::now();
    p.count    = 1;
  }

  inline void vrHitchMark(const char* label) {
    VrHitchProbe& p = g_vrHitchProbe;

    if (!p.on || p.thread != GetCurrentThreadId())
      return;

    if (p.count >= VrHitchProbe::Max) {
      p.lost++;
      return;
    }

    p.label[p.count] = label;
    p.at[p.count]    = std::chrono::steady_clock::now();
    p.count++;
  }

}
