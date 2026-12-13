#pragma once

#include <cstdint>

#include "vr_types.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  /**
   * \brief 06/12 (user: "Filthy Flashlight ... quero que faca isso em nosso mod"): the wrist flashlight of Filthy Flashlight
   *        (Filthy Casual TTR, MIT), its native path: the game's own Pip-Boy light, while it is on, is carried to where a ray
   *        from the drawn left knuckles meets the world (radius from the beam's angle, dimmer by the distance), with up to
   *        three fill lights round the rim (optional). A lamp model (wrist-beam.nif's FCLampGear) rides the drawn left hand.
   *        See vr_flashlight.cpp and C:\src\fnv-re\filthy-casual-INDICE.md
   */
  struct VrFlashlightConfig {
    bool  enabled    = true;    // d3d9.vrFlashlight
    bool  fills      = false;   // d3d9.vrFlashlightFill (the three rim lights, default off: not measured here)
    bool  model      = true;    // d3d9.vrFlashlightModel (the lamp on the knuckles, when the NIF is installed)
    bool  gesture    = true;    // d3d9.vrFlashlightGesture (right hand at the Pip-Boy + left trigger held)
    float holdSeconds = 0.5f;   // d3d9.vrFlashlightHoldSeconds
    float rgb[3] = { 1.0f, 0.93f, 0.78f };   // d3d9.vrFlashlightColor
    float missMetres = 6.0f;    // d3d9.vrFlashlightMissMetres: the light this far along the beam when it meets nothing within reach
    bool  portedRay  = false;   // d3d9.vrFlashlightPortedRay: Filthy's own ray (0x458440) instead of ours (vrOwnCarAimRay)
    uint32_t rayEvery = 2;      // d3d9.vrFlashlightRayEvery: the ray cast every Nth frame; between, the spot at the last distance along the new beam
    bool  handBlocks = true;    // d3d9.vrFlashlightHandBlocks: the right hand (as drawn) in the cone dims the spot, or takes the light when it covers half
    // 06/12 (Filthy Flashlight 1.0.1's fixes, MIT): the light switched back on after a door when it was on before it (never after a save
    // loads, never when switched off by hand); a wall close to the lamp never pulls the light back to the lamp or behind it
    bool  restoreAfterDoor = true;   // d3d9.vrFlashlightRestoreAfterDoor
    bool  nearPull = true;           // d3d9.vrFlashlightNearPull: the light at most a quarter of the way back from the spot toward the lamp
  };

  void vrFlashlightConfigure(const VrFlashlightConfig& config);

  /**
   * \brief The gesture, once a frame before anything reads the left trigger: \p rightAtPipBoy the renderer's right hand at the
   *        Pip-Boy's screen (last frame), \p leftTrigger the left trigger (VrAction::Magazine), \p apartM the controllers'
   *        distance (m, for the log). Bit 1: the left trigger taken from everything else; bit 4: switch the Pip-Boy light now
   */
  uint32_t vrFlashlightInput(bool playing, bool allowed, bool rightAtPipBoy, bool leftTrigger, float apartM);

  /// The renderer asked the game's Pip-Boy control for the switch (for the toggle's log line)
  void vrFlashlightNoteRequest(bool asked, float holdSeconds);

  /**
   * \brief Once a frame, before the eyes: the beam aimed from the drawn left hand (the first-person bones as last placed),
   *        the controller's pose in the game's space (\p leftAt, \p leftForward, game units) only when no drawn hand is near it
   */
  void vrFlashlightFrame(bool playing, bool hasLeft, const VrVector3& leftAt, const VrVector3& leftForward,
    bool hasDrawn, const VrVector3& drawnAt, const VrGameRotation& drawnRotation,
    bool hasRight, const VrVector3& rightAt, const VrGameRotation& rightRotation);

  /// 06/12 round 2: the lamp's model read on a main-menu frame (it cost 36 ms at the first switch on)
  void vrFlashlightWarmup();

  /// The game's Pip-Boy light carried by the flashlight now
  bool vrFlashlightOn();

}
