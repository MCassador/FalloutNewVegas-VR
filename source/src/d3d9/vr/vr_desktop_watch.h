#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 18/11 (the friend: with the game open, the headset taken off and back at the PC, the mouse does not move and no
   *        window can be chosen, "the computer half freezes", then the game closes with 0xC0000096 nothing caught)
   *
   * A watcher of its own (not the game's loop), every 2 s and at each change, writes "VR: Desktop:" lines: the window in front
   * (the game's or which other, its process), the game's window hung (IsHungAppWindow, a WM_NULL's answer time), the cursor's
   * clip rectangle, the cursor shown and moved, Windows' last input, the headset (the backend's session state, the HMD's
   * activity level, CanRenderScene, the last user interaction event), the game's DirectInput mouse (exclusive or in the
   * background). The same lines go into fnvvr_crash.log's trace (vrCrashTrace).
   *
   * d3d9.vrReleaseMouseOffHead (True): the headset off the head (or its session not running) or the game's window not in front:
   * the game's mouse made non-exclusive (the game's own OSInputGlobals::RecreateDevice(1), as it does for its message boxes),
   * the cursor's clip taken off; taken back (exclusive) when the headset and the window are back. Each change logged.
   */
  void vrDesktopWatchStart(bool releaseMouse);

  /// 09/12 (unfocus0912): d3d9.vrUpscalerHostUnfocus: the game's window out of the front while the external FSR 4 runs, headset on
  void vrDesktopUnfocusForHost(bool on);

  /// 05/12 round 10 (perf-0512): d3d9.vrKeepAwakeInput: a zero mouse move after 50 s with no PC input, headset worn (resets Windows' idle timer)
  void vrDesktopKeepAwakeInput(bool on);

  /// 06/12 round 13 (perf-0512): the Windows lock screen is in front now
  bool vrDesktopLockScreenUp();

  /// The OpenVR backend's view of the headset, from its event poll (any thread)
  void vrDesktopNoteHeadset(int activityLevel, bool canRender, uint32_t sessionState);

  /// The HMD's user interaction events (103 started, 104 ended)
  void vrDesktopNoteInteraction(bool started);

  /// The game's thread drew a frame (counted by the crash log's hang watcher)
  void vrDesktopNoteFrame();

}
