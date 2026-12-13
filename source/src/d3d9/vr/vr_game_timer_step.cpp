#include <algorithm>

#include "vr_game_timer_step.h"
#include "vr_bullet_time.h"

namespace dxvk {

  double vrGameTimerStepMs(double realMs) {
    double step = std::clamp(realMs, VrGameTimerMinStepMs, VrGameTimerMaxStepMs);
    return step * double(vrBulletTimeScale());
  }


  float vrHavokMaxStep(double stepMs, float settingSeconds) {
    float stepSeconds = float(stepMs / 1000.0);
    return stepSeconds < settingSeconds ? stepSeconds : settingSeconds;
  }

}
