#pragma once

// Written by fnv-re/xre-ferramentas/cabine/build_cabin.py: where the cabin's screens are from the pilot's eyes,
// in units, on the aircraft's axes (X right, Y forward, Z up)

namespace dxvk {

  namespace VrCabinScreens {

    constexpr float EyeX = 56.0000f;
    constexpr float MapCentre[3] = { -56.0000f, 48.7371f, -17.4557f };
    constexpr float MapRight[3] = { 1.0000f, 0.0000f, 0.0000f };
    constexpr float MapNormal[3] = { 0.0000f, -0.9874f, 0.1580f };
    constexpr float MapWidth = 47.0000f;
    constexpr float FaceCentre[3] = { -56.0000f, 45.8000f, -38.0000f };
    constexpr float FaceRight[3] = { 1.0000f, 0.0000f, 0.0000f };
    constexpr float FaceNormal[3] = { 0.0000f, -0.9874f, 0.1580f };
    constexpr float FaceWidth = 208.0000f;
    constexpr float FaceHeight = 72.0000f;

  }

}
