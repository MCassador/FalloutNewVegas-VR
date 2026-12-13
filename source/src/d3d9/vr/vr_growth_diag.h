#pragma once

#include <cstdint>

#include <d3d9.h>

namespace dxvk {

  /**
   * \brief 13/11 (FPS 66 -> 38 over 3.5 min, the eyes 10 -> 17 ms, the game's thread in the kernel 34-54 %): what grows
   *
   * Every 30 s (d3d9.vrGrowthLog), one 'VR: Growth:' line: the time since the start and since the last loading
   * screen, the player's place and cell, draw calls and render passes per frame (DXVK's counters), GPU memory used,
   * the process's private bytes, address space used, handles, page faults and file reads per second, the game's
   * thread's kernel and user time, the game's process levels (high/middle/low actors), its temporary effects, muzzle
   * flashes, mobile objects and decals (world, skin), the world scene graph's children (ours hang there: tracers, slot
   * balls) and our wounds. Scene or accumulation: draws and actors follow the scene; a count that only climbs while
   * the place stays is a leak.
   */
  void vrGrowthConfigure(bool enabled);

  /// Once per main frame on the game's thread (cheap: a counter and a clock)
  void vrGrowthFrame(IDirect3DDevice9* device, bool loading);

  /// 13/11: DXVK's draw-call counter so far (both eyes and everything else; 0 without a device)
  uint64_t vrDrawCallCount(IDirect3DDevice9* device);

}
