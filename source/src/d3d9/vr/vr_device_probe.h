#pragma once

#include <chrono>
#include <cstdint>

namespace dxvk {

  /**
   * \brief 04/11 (user: walking or running, a little hitch; the log: the left eye's image space 40 to 83 ms now and then):
   *    what the device was asked meanwhile that can take that long: 0 making textures and surfaces, 1 reading a picture
   *    back, 2 making shaders. Their count and time so far, read before and after what is measured
   */
  inline uint32_t g_vrProbeCount[3] = { };
  inline double   g_vrProbeMs[3]    = { };
  inline bool     g_vrProbeImageSpace = false;
  /// 06/11: a world pass is being drawn (who makes a texture then, for a hitch every 20 s or so)
  inline bool     g_vrProbeInPass = false;
  /// 07/12 (painel0712c): the game's Main::UpdateOffscreenInterface is running (vr_console_screen.cpp's hook): the textures it makes
  /// at the real Pip-Boy's opening (24 file reads, 15 textures, 50-57 ms) logged with their file names
  inline bool     g_vrProbeInOffscreenUi = false;
  /// 05/11: this image space keeps the eye's adaptation as it is (see PrepareDraw in d3d9_device.cpp)
  inline bool     g_vrHoldExposure = false;
  /// 05/11: the right eye too always (d3d9.vrHoldExposureRightEye); off while a white haze only in the headset is looked into
  inline bool     g_vrHoldExposureRightEye = false;

  struct VrDeviceProbe {
    uint32_t kind;
    std::chrono::high_resolution_clock::time_point start = std::chrono::high_resolution_clock::now();

    explicit VrDeviceProbe(uint32_t k) : kind(k) { }

    ~VrDeviceProbe() {
      g_vrProbeCount[kind]++;
      g_vrProbeMs[kind] += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start).count();
    }
  };

}
