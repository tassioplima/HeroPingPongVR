#pragma once
#include "CoreTypes.h"

struct android_app;

namespace hpp {

class XrEngine {
public:
    XrEngine() = default;
    ~XrEngine();

    XrEngine(const XrEngine&) = delete;
    XrEngine& operator=(const XrEngine&) = delete;

    bool Initialize(android_app* app, const GameSettings& initialSettings);
    void Shutdown();

    bool PollEvents(bool& outShouldRender, bool& outExitRequested);
    bool BeginFrame(FrameInput& outInput, FrameRenderTarget& outTarget,
                    uint8_t requestedMsaa, bool& outShouldRender);
    void EndFrame(bool didRender);

    // Controles ao vivo das extensoes Quest 2 (graceful fallback)
    bool ApplyRefreshRate(float hz);
    bool ApplyFoveation(FoveationMode mode);
    bool ApplyPerformanceLevels(PerfLevel cpu, PerfLevel gpu);
    bool ApplyColorSpace(ColorSpaceMode mode);
    bool RecreateSwapchains(float resolutionScale);
    void ApplyHaptic(const HapticPulse& pulse);

    const XrCapabilities& GetCapabilities() const { return caps_; }
    bool IsSessionRunning() const { return sessionRunning_; }
    void QueryThermalState(float& outHeadroom, bool& outWarning) const;

private:
    struct Impl;
    Impl* impl_ = nullptr; // Pimpl evita vazar <openxr.h>/<EGL/egl.h> para main.cpp
    XrCapabilities caps_{};
    bool sessionRunning_ = false;
};

} // namespace hpp
