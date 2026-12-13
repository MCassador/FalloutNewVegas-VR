#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * 25/11 (port of upstream v0.20 "Work no longer repeated in the right eye and in scopes", e34ab549e; option
   * d3d9.vrRepeatedPassesOnce, True by default):
   *
   * The game moves a few things on by the frame's time step while it draws the world: fading objects
   * (BSFadeNode::OnVisible reads the timer's step), the fade of lights and their shadows and the eyes' adaptation
   * (the shader timers' step), the loading screen's black fader (Main::Swap adds the real time), the water's noise
   * and wading ripples. It also does work there that does not depend on the view: the water sounds, the wading
   * actors, the wading stencil, the water's noise map, the screenshot key. In VR the world is drawn for each eye
   * and for a scope's own view, so all of this ran two or three times a frame.
   *
   * The left eye's pass does it all. During the other passes (right eye, scope's own view, scope heal pass), the
   * shader timers' step and the step the fades read are zero, and the work that does not depend on the view is
   * skipped. With d3d9.vrCullOnce / d3d9.vrSinglePass the right eye does not walk the scene (no OnVisible), and
   * with d3d9.vrShareWater it does not run the water pass at all: those stay ours, this only covers what they do
   * not (the right eye's walk when they are off, the scope pass, the shader timers of the scene's own shaders).
   * Each piece is checked byte for byte before it is taken; a piece not found is logged and left to the game.
   */

  /// Reads d3d9.vrRepeatedPassesOnce (vr_system.cpp), before the renderer is made
  void vrRepeatedPassesConfigure(bool on);

  /// Takes the game's code (the renderer's creation); does nothing when the option is off
  void vrRepeatedPassesInstall();

  /// Once per frame of the main loop, before the world is drawn
  void vrRepeatedPassesBeginFrame();

  /// A world pass the left eye's pass already did (right eye, scope, heal pass); on the game's thread, not nested
  void vrRepeatedPassesBegin();

  void vrRepeatedPassesEnd();

  /// 25/11: a 5-byte call redirected to \p hook when it reaches \p expected or another module's hook over it (kept in the chain:
  /// \p previous is what the hook must call); upstream's VrGameMemory::chainCall
  bool vrChainGameCall(uintptr_t site, uintptr_t expected, const void* hook, uintptr_t* previous);

  /// 25/11: d3d9.vrOcclusionCulling (upstream v1.0 port, True), read by vr_system before the renderer installs it
  void vrOcclusionCullingConfigure(bool on);
  bool vrOcclusionCullingWanted();

}
