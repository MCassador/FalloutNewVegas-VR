#include <cstring>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_space.h"
#include "vr_repeated_passes.h"
#include "vr_water_reflection.h"

// 25/11: port of upstream v0.20 (7169b3861 "Line the water reflections up with the headset's frustum"); option
// d3d9.vrWaterReflectionFrustum (True). The three call sites checked against the running game's decrypted image
// (fnv-re\FalloutNV.mem) by fnvvr-aviao\scripts\upstream_v1_check_exe.py.
//
// BSUtilities::ReflectCameraAboutArbitraryPlane (__cdecl: camera, plane, reflected camera) mirrors a camera about a water plane for
// the water reflections: it negates the up axis and copies the camera's frustum, and the water shader reads the reflection at the
// pixel's own screen position flipped vertically. That only lines up for a vertically symmetric frustum: with the headset eye's
// frustum every pixel read its reflection several degrees too high (distant water reflecting the hazy sky instead of the shore,
// turning grey beyond a distance, reflections moving with the head). The mirrored camera gets its frustum flipped vertically, which
// leaves a symmetric one (the scope's own view) as it is. With d3d9.vrShareWater the left eye's reflection, drawn this way, is the
// one both eyes read.

namespace dxvk {

  namespace {

    constexpr uintptr_t ReflectCameraAboutPlane  = 0x00C4BF40;
    constexpr uintptr_t ReflectCameraCallSites[] = { 0x004E9E2D, 0x004EAB27, 0x004EB098 };

    using ReflectCameraFn = void (__cdecl*)(void* camera, void* plane, void* reflected);

    // The game's function, or another plugin's hook on its calls (one for the three calls)
    uintptr_t g_reflectCamera = ReflectCameraAboutPlane;

    void __cdecl reflectCameraHook(void* camera, void* plane, void* reflected) {
      reinterpret_cast<ReflectCameraFn>(g_reflectCamera)(camera, plane, reflected);

      if (!reflected)
        return;

      // The frustum is read when the reflection is culled and drawn, after this call: nothing derived from it needs updating here
      auto frustumAddress = static_cast<uint8_t*>(reflected) + VrGame::CameraFrustum;

      VrGameFrustum frustum;
      std::memcpy(&frustum, frustumAddress, sizeof(frustum));

      VrGameFrustum mirrored = frustum;
      mirrored.top    = -frustum.bottom;
      mirrored.bottom = -frustum.top;
      std::memcpy(frustumAddress, &mirrored, sizeof(mirrored));
    }

  }


  bool vrWaterReflectionInstall(bool on) {
    if (!on) {
      Logger::info("VR: Water reflections: the mirrored camera keeps the eye's frustum (d3d9.vrWaterReflectionFrustum False)");
      return false;
    }

    // The three calls must reach the same function (the game's, or one plugin hook on all of them)
    uintptr_t held = 0;
    bool same = VrGameMemory::callTarget(ReflectCameraCallSites[0], &held);

    for (uintptr_t site : ReflectCameraCallSites) {
      uintptr_t target = 0;
      same = same && VrGameMemory::callTarget(site, &target) && target == held;
    }

    bool installed = same;

    if (same) {
      uintptr_t previous = 0;

      for (uintptr_t site : ReflectCameraCallSites)
        installed = installed && vrChainGameCall(site, ReflectCameraAboutPlane, reinterpret_cast<const void*>(&reflectCameraHook), &previous);

      if (installed)
        g_reflectCamera = previous;
    }

    if (installed)
      Logger::info("VR: Water reflections are drawn for the headset's frustum (d3d9.vrWaterReflectionFrustum)");
    else
      Logger::warn("VR: Water reflections: the reflection camera's calls were not found, reflections are read too high in the headset");

    return installed;
  }

}
