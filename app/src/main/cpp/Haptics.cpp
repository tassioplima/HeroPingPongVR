#include "Haptics.h"
#include <cmath>

namespace hpp {

namespace {

inline float SafeFinite(float v, float fallback = 0.0f) {
    return std::isfinite(v) ? v : fallback;
}

} // namespace

HapticPulse Haptics::BuildPaddleHitPulse(Hand hand, float impactSpeedMps, float spinRpm, float sweetSpot) {
    const float speed = std::abs(SafeFinite(impactSpeedMps, 0.0f));
    const float spin = std::abs(SafeFinite(spinRpm, 0.0f));
    const float ss = Clamp(SafeFinite(sweetSpot, 1.0f), 0.0f, 1.0f);
    const float edge = 1.0f - ss;

    // Normaliza velocidade (toque leve ~1.5 m/s, drive ~9 m/s, smash >= 18 m/s)
    // e spin (loop pesado até ~6000 RPM)
    const float speedNorm = Clamp(speed / 18.0f, 0.0f, 1.0f);
    const float spinNorm = Clamp(spin / 6000.0f, 0.0f, 1.0f);

    const float amplitude = Clamp(
        (0.18f + 0.72f * std::pow(speedNorm, 0.85f) + 0.10f * spinNorm) * (1.0f - 0.16f * edge),
        0.15f,
        1.0f);

    // Pulsos nítidos de 15–45 ms calibrados para os atuadores LRA do Quest 2 Touch
    const float durationSec = Clamp(
        0.015f + 0.028f * speedNorm + 0.002f * spinNorm + 0.005f * edge,
        0.015f,
        0.045f);

    // Ressonância base ~150 Hz sobe com spin; centro nítido vs borda mais grave/abafada
    const float frequencyHz = Clamp(
        (150.0f + 130.0f * spinNorm + 40.0f * speedNorm) - 35.0f * edge,
        125.0f,
        320.0f);

    return HapticPulse{hand, amplitude, durationSec, frequencyHz};
}

HapticPulse Haptics::BuildUiHoverPulse(Hand hand) {
    return HapticPulse{hand, 0.16f, 0.012f, 220.0f};
}

HapticPulse Haptics::BuildUiClickPulse(Hand hand) {
    return HapticPulse{hand, 0.45f, 0.020f, 185.0f};
}

HapticPulse Haptics::BuildServeTossPulse(Hand hand) {
    return HapticPulse{hand, 0.25f, 0.018f, 145.0f};
}

} // namespace hpp
