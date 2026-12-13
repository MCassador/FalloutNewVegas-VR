#pragma once

#include "vr_types.h"
#include "vr_game_space.h"

namespace dxvk {

  void vrVatsAimUpdate(
    const VrGameCameraPose& baseCamera,
    const VrPose&           handInReference,
    bool                    hasHand);

}

