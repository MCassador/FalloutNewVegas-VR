#pragma once

// 10/12 (replay1012, d3d9.vrSecondEyeReplay): the device's side of the second-eye replay (vr_second_eye_replay.h); the CS thread's
// helpers used by d3d9_device.cpp and d3d9_constant_buffer.cpp

#include "../../dxvk/dxvk_context.h"
#include "../../dxvk/dxvk_cs.h"

#include "vr_second_eye_replay.h"

namespace dxvk {

  class D3D9DeviceEx;

  // The game's device (its constructor / destructor)
  void vrRepAttach(D3D9DeviceEx* device);
  void vrRepDetach(D3D9DeviceEx* device);

  // d3d9_device.cpp PrepareDraw: the right eye's draws compared with the left eye's (d3d9.vrSecondEyeReplayCheck)
  extern bool g_vrRepCompare;
  // d3d9_device.cpp LockBuffer: d3d9.vrSecondEyeReplay on (the copy on write of a buffer a recording draws from)
  extern bool g_vrRepEnabled;

  // CS thread, while the recorded chunks run again: a buffer whose storage the replay changes, given back after it
  void vrRepCsNoteRestore(const Rc<DxvkBuffer>& buffer);

  // A recorded buffer invalidation (the replay runs it again: the storage it held kept, the live one given back after)
  inline void vrRepCsInvalidate(DxvkContext* ctx, const Rc<DxvkBuffer>& buffer, Rc<DxvkResourceAllocation>& slice) {
    if (unlikely(g_dxvkCsReplay))
      vrRepCsNoteRestore(buffer);

    ctx->invalidateBuffer(buffer, dxvkCsTake(slice));
  }

  // A buffer the recording drew from, its storage then: put back for the replay if the game renamed it since
  inline void vrRepCsPin(DxvkContext* ctx, const Rc<DxvkBuffer>& buffer, const Rc<DxvkResourceAllocation>& slice) {
    if (g_dxvkCsReplay && buffer->storage() != slice) {
      vrRepCsNoteRestore(buffer);
      ctx->invalidateBuffer(buffer, Rc<DxvkResourceAllocation>(slice));
    }
  }

}
