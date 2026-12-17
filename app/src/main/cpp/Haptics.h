#pragma once
#include "CoreTypes.h"

namespace hpp {

class Haptics {
public:
    static HapticPulse BuildPaddleHitPulse(Hand hand, float impactSpeedMps, float spinRpm, float sweetSpot = 1.0f);
    static HapticPulse BuildUiHoverPulse(Hand hand);
    static HapticPulse BuildUiClickPulse(Hand hand);
    static HapticPulse BuildServeTossPulse(Hand hand);
};

} // namespace hpp
