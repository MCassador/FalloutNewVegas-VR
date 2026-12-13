#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * 10/12 (mwpace1012): d3d9.vrModwvrPacing, MODWVR's way of pacing and submitting frames to OpenXR (no frame gen).
   *
   * MODWVR (decomp, notes in C:\src\modwvr-decomp\ritmo-openxr-modwvr.md): everything in the game's Present (D3D9 Present hook 0x105edf0d ->
   * S::tick 0x1089dad0 -> 0x10899d90 -> 0x10899bb0): xrEndFrame of frame N (backend vtable +0x3c = 0x10862d40, displayTime = the
   * predictedDisplayTime of N's own wait, views located for it), then at once the poll of frame N+1 (0x1088c9d0 -> vtable +0x18 =
   * 0x1087e5c0): xrWaitFrame (blocks the game thread), xrBeginFrame, xrSyncActions + head (VIEW in STAGE) + xrLocateViews at that
   * predictedDisplayTime (0x1087bbe0), the display step D(N+1)-D(N) handed to his time-update hook (0x101d3a40). The game then simulates and
   * draws N+1 for that time. One xrWaitFrame / xrBeginFrame / xrEndFrame per game frame; a slot the game misses gets nothing from him (the
   * runtime shows the last frame reprojected); no other thread submits.
   *
   * FNVVR's fill thread keeps its frame loop but runs it in lockstep with the game when this is on (vr_openxr_backend.cpp fillSlot):
   * xrWaitFrame -> xrBeginFrame at once -> the slot published to the game (label = that wait's predictedDisplayTime, no depth, no hold) ->
   * the game's frame for it waited for (no repeats while it draws; d3d9.vrModwvrPacingMaxWaitMs as a guard) -> copied (a frame still on the
   * GPU taken: the copy waits for it there) -> xrEndFrame(that displayTime) -> the next xrWaitFrame. The game thread, after handing a frame,
   * waits for the next slot (as MODWVR's game thread is held in xrWaitFrame after its xrEndFrame), so its time update knows the next display
   * time (d3d9.vrLockFrameTimeNoFg's planner gets the exact label). Frame gen off; SSW is the runtime's own business (label = its time).
   */

  /// Read by the OpenXR backend's constructor
  void vrModwvrPacingConfigure(bool on, bool gameWait, float maxWaitMs, float gameWaitCapMs, float hostWaitMs, bool hudQuad);

  bool   vrModwvrPacingOn();
  bool   vrModwvrPacingHudQuadWanted();
  double vrModwvrPacingMaxWaitMs();
  double vrModwvrPacingHostWaitMs();

  /// QPC -> runtime time (XR_KHR_win32_convert_performance_counter_time, enabled only with the pacing on): the function and the instance
  void vrModwvrPacingSetConvert(void* fn, uint64_t instance);

  /// Fill thread: slot \c seq published to the game (after its xrWaitFrame and xrBeginFrame)
  void vrModwvrPacingPublished(uint64_t seq);

  /// Game thread (waitFrame): slot \c seq taken for the frame now drawn
  void vrModwvrPacingTook(uint64_t seq);

  /// Game thread (VrD3D9Bridge, after DXVK's queue is let go): waits for the next slot as MODWVR's game thread waits in xrWaitFrame
  void vrModwvrPacingAfterSubmit();

  /// Game thread (locateViews): the eyes' poses located now for \c displayTime
  void vrModwvrPacingNoteLocate(int64_t displayTime);

  /**
   * \brief One slot of the fill thread in this mode (for 'VR: Stats modwvrpace' every 5 s)
   */
  struct VrMwSlotNote {
    double  waitMs       = 0.0;   // xrWaitFrame's block
    double  waitToEndMs  = 0.0;   // xrWaitFrame's return -> xrEndFrame's return
    double  gameWaitMs   = 0.0;   // the lockstep wait for the game's frame
    bool    timedOut     = false; // the guard ended it (no frame from the game in d3d9.vrModwvrPacingMaxWaitMs)
    bool    emptyByGame  = false; // the game said no frame for this slot
    bool    fresh        = false; // a new game frame shown
    bool    early        = false; // taken while still on the GPU
    bool    late         = false; // drawn for an earlier display time
    bool    endOk        = true;
    uint64_t skipped     = 0;     // game frames passed over (never shown)
    int64_t display      = 0;     // this slot's predictedDisplayTime
    int64_t period       = 0;
    int64_t takenDisplay = 0;     // the shown frame's label
    bool    poseValid    = false;
    double  poseDeg      = 0.0;   // the shown frame's eye pose against the one located again after xrEndFrame for its display time
  };

  void vrModwvrPacingSlotEnded(const VrMwSlotNote& note);

}
