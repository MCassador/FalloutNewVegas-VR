#pragma once

#include <cstdint>
#include <string>

namespace dxvk {

  struct VrGameCameraPose;

  /**
   * \brief 07/12 (heli0712): the camera a game frame was drawn from, kept with the frame in the OpenXR ring
   *
   * The user: "mini trepidadas ao virar para o lado com o helicoptero" with SSW (frame gen off). 'VR: Stats fg_motion' only runs with
   * our frame gen; this is the same measure for SSW and the plain path: the shown camera slot by slot (d3d9.vrSlotMotion, True).
   * bucket: 0 on foot, 1 car / ride 1st person, 2 car 3rd person, 3 aircraft (cockpit or chase), 4 a menu / not in game.
   * tSim: QPC ticks of the game timer's update for this frame (the game's world: XRE moves the aircraft by it);
   * tCam: QPC ticks just after our waitFrame returned (frameSeconds: our dt, the free flight's turn and the chase filter).
   */
  struct VrSlotCam {
    bool     valid = false;
    bool     hasVehicle = false;
    uint32_t bucket = 0;
    float    pos[3] = { };      // the eyes' base (the game camera we draw from), game units
    float    yaw = 0.0f;        // its heading, radians (atan2(forward.x, forward.y))
    float    vpos[3] = { };     // the vehicle's own point (a seat / the cockpit's eyes), game units
    float    vyaw = 0.0f;       // its heading, radians
    int64_t  tSim = 0, tCam = 0;
    uint64_t frame = 0;         // our stereo frame count (a gap = frames never shown)
  };

  void vrSlotMotionConfigure(bool on);
  bool vrSlotMotionOn();

  /** Game thread, right after the stereo frame's waitFrame (our dt is taken there) */
  void vrSlotMotionFrameStart();

  /** Game thread, the left eye's copy: the camera the eyes were drawn from (vehicle: its seat / cockpit point, or null) */
  void vrSlotMotionNote(uint32_t bucket, const VrGameCameraPose& camera, const VrGameCameraPose* vehicle);

  /** Game thread, submitFrame: the note for the frame being submitted (taken once; invalid if none) */
  VrSlotCam vrSlotMotionTakeNote();

  /**
   * \brief OpenXR fill thread, each slot shown without our frame gen
   *
   * \param [in] fresh A new frame (else the last one again)
   * \param [in] cam The shown frame's camera
   * \param [in] displayNs This slot's display time (XrTime)
   * \param [in] drawnForNs The display time the frame was drawn for (0: unknown / a repeat)
   * \param [in] depth Slots from the frame's begin to this one (0: a repeat)
   * \param [in] skipped Newer frames passed over before this one
   * \param [in] pxPerDeg The eye's pixels per degree at its centre
   * \param [in] rideTurnDeg 08/12 (trep0812): the turn d3d9.vrRideReproject submitted this slot's picture with (game yaw, degrees, + = right;
   *   0 = not turned): the picture is seen as from the camera's heading plus this
   */
  void vrSlotMotionShown(bool fresh, const VrSlotCam& cam, int64_t displayNs, int64_t drawnForNs, uint32_t depth, uint64_t skipped, double pxPerDeg,
    double rideTurnDeg = 0.0);

  /** OpenXR fill thread, the stats window: " mode=... key=value ..." (empty when nothing was noted) and the window's jolt events logged */
  std::string vrSlotMotionStatsTake(const char* mode);

}
