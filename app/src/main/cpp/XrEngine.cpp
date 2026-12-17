#include "XrEngine.h"

#include <android/log.h>
#include <android_native_app_glue.h>
#include <jni.h>

#include <EGL/egl.h>
#include <GLES3/gl32.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace hpp {

namespace {

constexpr const char* kLogTag = "HeroPingPongXR";

#define HPP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, kLogTag, __VA_ARGS__)
#define HPP_LOGW(...) __android_log_print(ANDROID_LOG_WARN, kLogTag, __VA_ARGS__)
#define HPP_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, kLogTag, __VA_ARGS__)

template <typename T>
inline T MakeXr(XrStructureType type) {
    T obj{};
    obj.type = type;
    return obj;
}

inline bool CheckXr(XrInstance instance, XrResult res, const char* op) {
    if (XR_SUCCEEDED(res)) {
        return true;
    }
    char errBuf[XR_MAX_RESULT_STRING_SIZE] = {};
    if (instance != XR_NULL_HANDLE) {
        xrResultToString(instance, res, errBuf);
    } else {
        std::snprintf(errBuf, sizeof(errBuf), "XrResult(%d)", static_cast<int>(res));
    }
    HPP_LOGW("%s failed: %s (%d)", op, errBuf, static_cast<int>(res));
    return false;
}

inline Vec3 ToVec3(const XrVector3f& v) {
    return {v.x, v.y, v.z};
}

inline Quat ToQuat(const XrQuaternionf& q) {
    return Quat{q.x, q.y, q.z, q.w}.Normalized();
}

inline XrPerfSettingsLevelEXT ToXrPerfLevel(PerfLevel level) {
    switch (level) {
        case PerfLevel::PowerSavings:  return XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT;
        case PerfLevel::SustainedLow:  return XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT;
        case PerfLevel::SustainedHigh: return XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
        case PerfLevel::Boost:         return XR_PERF_SETTINGS_LEVEL_BOOST_EXT;
    }
    return XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
}

inline uint32_t AlignUp4(uint32_t v) {
    return (v + 3u) & ~3u;
}

} // namespace

struct XrEngine::Impl {
    android_app* app = nullptr;

    // EGL / GLES 3.2
    EGLDisplay eglDisplay = EGL_NO_DISPLAY;
    EGLConfig eglConfig = nullptr;
    EGLSurface eglSurface = EGL_NO_SURFACE;
    EGLContext eglContext = EGL_NO_CONTEXT;

    // OpenXR core
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId systemId = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSessionState sessionState = XR_SESSION_STATE_UNKNOWN;
    XrSpace stageSpace = XR_NULL_HANDLE;
    XrSpace viewSpace = XR_NULL_HANDLE;

    std::array<XrViewConfigurationView, 2> viewConfigViews{};
    std::array<XrView, 2> views{};
    int64_t colorSwapchainFormat = 0;

    // Swapchains (Multiview = index 0 only; 2-pass = index 0 & 1)
    bool isMultiview = false;
    uint32_t swapchainGeneration = 0;
    uint32_t swapchainWidth = 1440;
    uint32_t swapchainHeight = 1584;
    uint32_t maxSwapchainWidth = 4096;
    uint32_t maxSwapchainHeight = 4096;

    std::array<XrSwapchain, 2> swapchains{XR_NULL_HANDLE, XR_NULL_HANDLE};
    std::array<std::vector<XrSwapchainImageOpenGLESKHR>, 2> swapchainImages{};
    std::array<uint32_t, 2> acquiredIndices{};
    bool imagesAcquired = false;

    // Frame state
    XrFrameState frameState{};
    bool frameBegun = false;
    double prevPredictedDisplayTimeSec = 0.0;
    bool hasPrevDisplayTime = false;

    // Actions
    XrActionSet actionSet = XR_NULL_HANDLE;
    std::array<XrPath, 2> handSubactionPaths{XR_NULL_PATH, XR_NULL_PATH};
    XrAction gripPoseAction = XR_NULL_HANDLE;
    XrAction aimPoseAction = XR_NULL_HANDLE;
    XrAction triggerAction = XR_NULL_HANDLE;
    XrAction squeezeAction = XR_NULL_HANDLE;
    XrAction thumbstickYAction = XR_NULL_HANDLE;
    XrAction primaryBtnAction = XR_NULL_HANDLE;
    XrAction secondaryBtnAction = XR_NULL_HANDLE;
    XrAction menuAction = XR_NULL_HANDLE;
    XrAction hapticAction = XR_NULL_HANDLE;

    std::array<XrSpace, 2> gripSpaces{XR_NULL_HANDLE, XR_NULL_HANDLE};
    std::array<XrSpace, 2> aimSpaces{XR_NULL_HANDLE, XR_NULL_HANDLE};

    // Edge, velocity fallback tracking & One-Euro adaptive velocity filter
    struct OneEuroVec3 {
        bool initialized = false;
        Vec3 prevRaw{};
        Vec3 prevFiltered{};
        Vec3 prevDeriv{};

        void Reset() {
            initialized = false;
            prevRaw = {};
            prevFiltered = {};
            prevDeriv = {};
        }

        static float Alpha(float dt, float cutoffHz) {
            const float r = 2.0f * kPi * cutoffHz * dt;
            return r / (r + 1.0f);
        }

        Vec3 Filter(const Vec3& value, float dt, float minCutoffHz, float beta, float dCutoffHz) {
            if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
                Reset();
                return {};
            }
            if (dt <= 1e-5f) {
                return initialized ? prevFiltered : value;
            }
            if (!initialized) {
                initialized = true;
                prevRaw = value;
                prevFiltered = value;
                prevDeriv = {};
                return value;
            }

            const Vec3 rawDeriv = (value - prevRaw) / dt;
            const float aDeriv = Alpha(dt, dCutoffHz);
            const Vec3 ed = prevDeriv + (rawDeriv - prevDeriv) * aDeriv;

            const float cutoffHz = minCutoffHz + beta * Length(ed);
            const float aVal = Alpha(dt, cutoffHz);
            const Vec3 filtered = prevFiltered + (value - prevFiltered) * aVal;

            prevRaw = value;
            prevFiltered = filtered;
            prevDeriv = ed;
            return filtered;
        }
    };

    static constexpr float kVelMinCutoffHz = 16.0f;
    static constexpr float kVelBeta = 0.08f;
    static constexpr float kVelDerivCutoffHz = 20.0f;
    static constexpr float kMaxFallbackSpeedMps = 25.0f;

    std::array<bool, 2> prevTriggerDown{false, false};
    std::array<bool, 2> prevPrimaryDown{false, false};
    std::array<bool, 2> prevSecondaryDown{false, false};
    bool prevMenuDown = false;
    std::array<bool, 2> prevHandPinchDown{false, false};
    std::array<bool, 2> prevHandMiddlePinchDown{false, false};
    std::array<bool, 2> prevWasHandTracked{false, false};
    std::array<bool, 2> prevGripValid{false, false};
    std::array<Vec3, 2> prevGripPos{};
    std::array<Quat, 2> prevGripRot{Quat::Identity(), Quat::Identity()};
    std::array<OneEuroVec3, 2> linearVelFilter{};
    std::array<OneEuroVec3, 2> angularVelFilter{};

    // Hand tracking (XR_EXT_hand_tracking)
    std::array<XrHandTrackerEXT, 2> handTrackers{XR_NULL_HANDLE, XR_NULL_HANDLE};

    // Auto-recenter da mesa ao segurar botao Meta do controle direito (ou 1o frame focado)
    bool recenterPending = false;
    XrTime recenterChangeTime = 0;
    bool initialRecenterPending = true;

    // Cached Quest extension state & desired preferences (reapplied on XR_SESSION_STATE_READY)
    FoveationMode currentFoveation = FoveationMode::HighTop;
    FoveationMode desiredFoveation = FoveationMode::HighTop;
    float desiredRefreshRateHz = 90.0f;
    PerfLevel desiredCpuLevel = PerfLevel::SustainedHigh;
    PerfLevel desiredGpuLevel = PerfLevel::SustainedHigh;
    ColorSpaceMode desiredColorSpace = ColorSpaceMode::QuestNative;
    bool hasDesiredFoveation = false;
    bool hasDesiredRefreshRate = false;
    bool hasDesiredPerfLevels = false;
    bool hasDesiredColorSpace = false;
    XrFoveationProfileFB activeFoveationProfile = XR_NULL_HANDLE;
    float cachedThermalHeadroom = 1.0f;
    bool cachedThermalWarning = false;

    // Extension function pointers
    PFN_xrGetOpenGLESGraphicsRequirementsKHR pfnGetGlesRequirements = nullptr;
    PFN_xrEnumerateDisplayRefreshRatesFB pfnEnumRefreshRates = nullptr;
    PFN_xrGetDisplayRefreshRateFB pfnGetRefreshRate = nullptr;
    PFN_xrRequestDisplayRefreshRateFB pfnRequestRefreshRate = nullptr;
    PFN_xrCreateFoveationProfileFB pfnCreateFoveationProfile = nullptr;
    PFN_xrDestroyFoveationProfileFB pfnDestroyFoveationProfile = nullptr;
    PFN_xrUpdateSwapchainFB pfnUpdateSwapchain = nullptr;
    PFN_xrPerfSettingsSetPerformanceLevelEXT pfnSetPerfLevel = nullptr;
    PFN_xrEnumerateColorSpacesFB pfnEnumColorSpaces = nullptr;
    PFN_xrSetColorSpaceFB pfnSetColorSpace = nullptr;
    PFN_xrThermalGetTemperatureTrendEXT pfnThermalGetTrend = nullptr;
    PFN_xrCreateHandTrackerEXT pfnCreateHandTracker = nullptr;
    PFN_xrDestroyHandTrackerEXT pfnDestroyHandTracker = nullptr;
    PFN_xrLocateHandJointsEXT pfnLocateHandJoints = nullptr;

    bool InitEgl(XrCapabilities& caps);
    void ShutdownEgl();
    bool CreateInstanceAndSystem(android_app* androidApp, XrCapabilities& caps);
    void LoadExtensionFunctions(const XrCapabilities& caps);
    bool CreateSessionAndSpaces(const XrCapabilities& caps);
    bool CreateActions();
    void CreateHandTrackers(XrCapabilities& caps);
    void ResetGripVelocityState(int h);
    void UpdateHandVelocity(int h, float dtSec,
                            bool linValid, const Vec3& rawXrLinVel,
                            bool angValid, const Vec3& rawXrAngVel,
                            HandInput& hand);
    bool CreateSwapchains(float resolutionScale, const XrCapabilities& caps);
    void DestroySwapchains();
    void QuerySupportedRefreshRates(XrCapabilities& caps);
    bool ApplyFoveationToSwapchains(FoveationMode mode, const XrCapabilities& caps);
};

bool XrEngine::Impl::InitEgl(XrCapabilities& caps) {
    eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (eglDisplay == EGL_NO_DISPLAY) {
        HPP_LOGE("eglGetDisplay failed");
        return false;
    }

    EGLint major = 0, minor = 0;
    if (!eglInitialize(eglDisplay, &major, &minor)) {
        HPP_LOGE("eglInitialize failed: 0x%x", eglGetError());
        return false;
    }

    const EGLint configAttribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 0,
        EGL_STENCIL_SIZE, 0,
        EGL_NONE
    };

    EGLint numConfigs = 0;
    if (!eglChooseConfig(eglDisplay, configAttribs, &eglConfig, 1, &numConfigs) || numConfigs < 1) {
        HPP_LOGE("eglChooseConfig failed: 0x%x", eglGetError());
        return false;
    }

    const EGLint pbufferAttribs[] = {
        EGL_WIDTH, 16,
        EGL_HEIGHT, 16,
        EGL_NONE
    };
    eglSurface = eglCreatePbufferSurface(eglDisplay, eglConfig, pbufferAttribs);
    if (eglSurface == EGL_NO_SURFACE) {
        HPP_LOGE("eglCreatePbufferSurface failed: 0x%x", eglGetError());
        return false;
    }

    const EGLint ctxAttribs32[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 2,
        EGL_NONE
    };
    eglContext = eglCreateContext(eglDisplay, eglConfig, EGL_NO_CONTEXT, ctxAttribs32);
    if (eglContext == EGL_NO_CONTEXT) {
        HPP_LOGW("GLES 3.2 context creation failed (0x%x), trying 3.0 fallback", eglGetError());
        const EGLint ctxAttribs30[] = {
            EGL_CONTEXT_MAJOR_VERSION, 3,
            EGL_CONTEXT_MINOR_VERSION, 0,
            EGL_NONE
        };
        eglContext = eglCreateContext(eglDisplay, eglConfig, EGL_NO_CONTEXT, ctxAttribs30);
    }

    if (eglContext == EGL_NO_CONTEXT) {
        HPP_LOGE("eglCreateContext failed: 0x%x", eglGetError());
        return false;
    }

    if (!eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext)) {
        HPP_LOGE("eglMakeCurrent failed: 0x%x", eglGetError());
        return false;
    }

    GLint numExts = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &numExts);
    for (GLint i = 0; i < numExts; ++i) {
        const char* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
        if (!ext) continue;
        if (std::strcmp(ext, "GL_OVR_multiview2") == 0) {
            caps.glMultiview2 = true;
        } else if (std::strcmp(ext, "GL_OVR_multiview_multisampled_render_to_texture") == 0) {
            caps.glMultiviewMsaaRtt = true;
        } else if (std::strcmp(ext, "GL_EXT_multisampled_render_to_texture") == 0) {
            caps.glExtMsaaRtt = true;
        }
    }

    GLint maxSamples = 1;
    glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
    caps.maxGlSamples = std::max<int32_t>(1, maxSamples);

    const char* glRenderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const char* glVersion = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    HPP_LOGI("EGL %d.%d | GL: %s (%s) | multiview2=%d mvMsaa=%d extMsaa=%d maxSamples=%d",
             major, minor,
             glRenderer ? glRenderer : "(unknown)",
             glVersion ? glVersion : "(unknown)",
             caps.glMultiview2 ? 1 : 0,
             caps.glMultiviewMsaaRtt ? 1 : 0,
             caps.glExtMsaaRtt ? 1 : 0,
             caps.maxGlSamples);

    return true;
}

void XrEngine::Impl::ShutdownEgl() {
    if (eglDisplay != EGL_NO_DISPLAY) {
        eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (eglContext != EGL_NO_CONTEXT) {
            eglDestroyContext(eglDisplay, eglContext);
            eglContext = EGL_NO_CONTEXT;
        }
        if (eglSurface != EGL_NO_SURFACE) {
            eglDestroySurface(eglDisplay, eglSurface);
            eglSurface = EGL_NO_SURFACE;
        }
        eglTerminate(eglDisplay);
        eglDisplay = EGL_NO_DISPLAY;
    }
    eglConfig = nullptr;
}

bool XrEngine::Impl::CreateInstanceAndSystem(android_app* androidApp, XrCapabilities& caps) {
    PFN_xrInitializeLoaderKHR pfnInitLoader = nullptr;
    xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                          reinterpret_cast<PFN_xrVoidFunction*>(&pfnInitLoader));
    if (pfnInitLoader) {
        auto loaderInfo = MakeXr<XrLoaderInitInfoAndroidKHR>(XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR);
        loaderInfo.applicationVM = androidApp->activity->vm;
        loaderInfo.applicationContext = androidApp->activity->clazz;
        const XrResult r = pfnInitLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo));
        if (XR_FAILED(r)) {
            HPP_LOGE("xrInitializeLoaderKHR failed: %d", static_cast<int>(r));
            return false;
        }
    } else {
        HPP_LOGW("xrInitializeLoaderKHR entry point unavailable");
    }

    uint32_t extCount = 0;
    if (!CheckXr(XR_NULL_HANDLE, xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr),
                 "xrEnumerateInstanceExtensionProperties(count)")) {
        return false;
    }

    std::vector<XrExtensionProperties> availExts(
        extCount, MakeXr<XrExtensionProperties>(XR_TYPE_EXTENSION_PROPERTIES));
    if (!CheckXr(XR_NULL_HANDLE,
                 xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, availExts.data()),
                 "xrEnumerateInstanceExtensionProperties(data)")) {
        return false;
    }

    auto hasExt = [&](const char* name) -> bool {
        for (const auto& e : availExts) {
            if (std::strcmp(e.extensionName, name) == 0) {
                return true;
            }
        }
        return false;
    };

    if (!hasExt(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME) ||
        !hasExt(XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME)) {
        HPP_LOGE("Required OpenXR Android/GLES extensions missing");
        return false;
    }

    std::vector<const char*> enabledExts;
    enabledExts.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
    enabledExts.push_back(XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME);

    auto tryEnable = [&](const char* extName, bool& flag) {
        if (hasExt(extName)) {
            enabledExts.push_back(extName);
            flag = true;
        } else {
            flag = false;
        }
    };

    tryEnable(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME, caps.extRefreshRate);
    tryEnable(XR_FB_FOVEATION_EXTENSION_NAME, caps.extFoveation);
    if (caps.extFoveation) {
        tryEnable(XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME, caps.extFoveationConfig);
    }
    tryEnable(XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME, caps.extSwapchainUpdateState);
    if (caps.extSwapchainUpdateState) {
        tryEnable(XR_FB_SWAPCHAIN_UPDATE_STATE_OPENGL_ES_EXTENSION_NAME, caps.extSwapchainUpdateStateGles);
    }
    tryEnable(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME, caps.extPerfSettings);
    tryEnable(XR_FB_COLOR_SPACE_EXTENSION_NAME, caps.extColorSpace);
    tryEnable(XR_EXT_THERMAL_QUERY_EXTENSION_NAME, caps.extThermalQuery);
    tryEnable(XR_EXT_HAND_TRACKING_EXTENSION_NAME, caps.extHandTracking);

    auto androidInfo = MakeXr<XrInstanceCreateInfoAndroidKHR>(XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR);
    androidInfo.applicationVM = androidApp->activity->vm;
    androidInfo.applicationActivity = androidApp->activity->clazz;

    auto instInfo = MakeXr<XrInstanceCreateInfo>(XR_TYPE_INSTANCE_CREATE_INFO);
    instInfo.next = &androidInfo;
    std::strncpy(instInfo.applicationInfo.applicationName, "HeroPingPongVR", XR_MAX_APPLICATION_NAME_SIZE - 1);
    instInfo.applicationInfo.applicationVersion = 1;
    std::strncpy(instInfo.applicationInfo.engineName, "HeroEngine", XR_MAX_ENGINE_NAME_SIZE - 1);
    instInfo.applicationInfo.engineVersion = 1;
    instInfo.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    instInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExts.size());
    instInfo.enabledExtensionNames = enabledExts.data();

    if (!CheckXr(XR_NULL_HANDLE, xrCreateInstance(&instInfo, &instance), "xrCreateInstance")) {
        return false;
    }

    auto sysInfo = MakeXr<XrSystemGetInfo>(XR_TYPE_SYSTEM_GET_INFO);
    sysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!CheckXr(instance, xrGetSystem(instance, &sysInfo, &systemId), "xrGetSystem")) {
        return false;
    }

    if (caps.extHandTracking) {
        auto handProps = MakeXr<XrSystemHandTrackingPropertiesEXT>(XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT);
        auto sysProps = MakeXr<XrSystemProperties>(XR_TYPE_SYSTEM_PROPERTIES);
        sysProps.next = &handProps;
        if (CheckXr(instance, xrGetSystemProperties(instance, systemId, &sysProps),
                    "xrGetSystemProperties(handTracking)")) {
            caps.extHandTracking = (handProps.supportsHandTracking == XR_TRUE);
        } else {
            caps.extHandTracking = false;
        }
        HPP_LOGI("OpenXR hand tracking system support: %d", caps.extHandTracking ? 1 : 0);
    }

    LoadExtensionFunctions(caps);

    if (pfnGetGlesRequirements) {
        auto reqs = MakeXr<XrGraphicsRequirementsOpenGLESKHR>(XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR);
        if (!CheckXr(instance, pfnGetGlesRequirements(instance, systemId, &reqs),
                     "xrGetOpenGLESGraphicsRequirementsKHR")) {
            return false;
        }
        HPP_LOGI("OpenXR GLES requirements: min=%u.%u max=%u.%u",
                 XR_VERSION_MAJOR(reqs.minApiVersionSupported),
                 XR_VERSION_MINOR(reqs.minApiVersionSupported),
                 XR_VERSION_MAJOR(reqs.maxApiVersionSupported),
                 XR_VERSION_MINOR(reqs.maxApiVersionSupported));
    }

    uint32_t viewCount = 0;
    viewConfigViews[0] = MakeXr<XrViewConfigurationView>(XR_TYPE_VIEW_CONFIGURATION_VIEW);
    viewConfigViews[1] = MakeXr<XrViewConfigurationView>(XR_TYPE_VIEW_CONFIGURATION_VIEW);
    if (!CheckXr(instance,
                 xrEnumerateViewConfigurationViews(instance, systemId,
                                                   XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                   2, &viewCount, viewConfigViews.data()),
                 "xrEnumerateViewConfigurationViews") ||
        viewCount < 2) {
        HPP_LOGE("Stereo view configuration unavailable (count=%u)", viewCount);
        return false;
    }

    caps.recommendedWidth = viewConfigViews[0].recommendedImageRectWidth;
    caps.recommendedHeight = viewConfigViews[0].recommendedImageRectHeight;
    maxSwapchainWidth = viewConfigViews[0].maxImageRectWidth > 0 ? viewConfigViews[0].maxImageRectWidth : 4096;
    maxSwapchainHeight = viewConfigViews[0].maxImageRectHeight > 0 ? viewConfigViews[0].maxImageRectHeight : 4096;

    HPP_LOGI("Recommended eye resolution: %ux%u (max %ux%u)",
             caps.recommendedWidth, caps.recommendedHeight,
             maxSwapchainWidth, maxSwapchainHeight);

    return true;
}

void XrEngine::Impl::LoadExtensionFunctions(const XrCapabilities& caps) {
    auto loadFn = [&](const char* name, auto& outFn) {
        PFN_xrVoidFunction fn = nullptr;
        if (XR_SUCCEEDED(xrGetInstanceProcAddr(instance, name, &fn)) && fn != nullptr) {
            outFn = reinterpret_cast<decltype(outFn)>(fn);
        }
    };

    loadFn("xrGetOpenGLESGraphicsRequirementsKHR", pfnGetGlesRequirements);

    if (caps.extRefreshRate) {
        loadFn("xrEnumerateDisplayRefreshRatesFB", pfnEnumRefreshRates);
        loadFn("xrGetDisplayRefreshRateFB", pfnGetRefreshRate);
        loadFn("xrRequestDisplayRefreshRateFB", pfnRequestRefreshRate);
    }
    if (caps.extFoveation) {
        loadFn("xrCreateFoveationProfileFB", pfnCreateFoveationProfile);
        loadFn("xrDestroyFoveationProfileFB", pfnDestroyFoveationProfile);
    }
    if (caps.extSwapchainUpdateState) {
        loadFn("xrUpdateSwapchainFB", pfnUpdateSwapchain);
    }
    if (caps.extPerfSettings) {
        loadFn("xrPerfSettingsSetPerformanceLevelEXT", pfnSetPerfLevel);
    }
    if (caps.extColorSpace) {
        loadFn("xrEnumerateColorSpacesFB", pfnEnumColorSpaces);
        loadFn("xrSetColorSpaceFB", pfnSetColorSpace);
    }
    if (caps.extThermalQuery) {
        loadFn("xrThermalGetTemperatureTrendEXT", pfnThermalGetTrend);
    }
    if (caps.extHandTracking) {
        loadFn("xrCreateHandTrackerEXT", pfnCreateHandTracker);
        loadFn("xrDestroyHandTrackerEXT", pfnDestroyHandTracker);
        loadFn("xrLocateHandJointsEXT", pfnLocateHandJoints);
    }
}

void XrEngine::Impl::CreateHandTrackers(XrCapabilities& caps) {
    if (!caps.extHandTracking || session == XR_NULL_HANDLE ||
        !pfnCreateHandTracker || !pfnDestroyHandTracker || !pfnLocateHandJoints) {
        caps.extHandTracking = false;
        return;
    }

    const std::array<XrHandEXT, 2> xrHands{XR_HAND_LEFT_EXT, XR_HAND_RIGHT_EXT};
    bool anyCreated = false;
    for (int h = 0; h < 2; ++h) {
        auto createInfo = MakeXr<XrHandTrackerCreateInfoEXT>(XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT);
        createInfo.hand = xrHands[h];
        createInfo.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        if (CheckXr(instance, pfnCreateHandTracker(session, &createInfo, &handTrackers[h]),
                    h == 0 ? "xrCreateHandTrackerEXT(left)" : "xrCreateHandTrackerEXT(right)")) {
            anyCreated = true;
        } else {
            handTrackers[h] = XR_NULL_HANDLE;
        }
    }

    if (!anyCreated) {
        HPP_LOGW("OpenXR hand tracker creation failed for both hands, disabling hand tracking");
        caps.extHandTracking = false;
    } else {
        HPP_LOGI("OpenXR hand trackers created (L=%d, R=%d)",
                 handTrackers[0] != XR_NULL_HANDLE ? 1 : 0,
                 handTrackers[1] != XR_NULL_HANDLE ? 1 : 0);
    }
}

void XrEngine::Impl::ResetGripVelocityState(int h) {
    prevGripValid[h] = false;
    linearVelFilter[h].Reset();
    angularVelFilter[h].Reset();
}

void XrEngine::Impl::UpdateHandVelocity(int h, float dtSec,
                                        bool linValid, const Vec3& rawXrLinVel,
                                        bool angValid, const Vec3& rawXrAngVel,
                                        HandInput& hand) {
    if (!prevGripValid[h]) {
        linearVelFilter[h].Reset();
        angularVelFilter[h].Reset();
    }

    if (linValid &&
        std::isfinite(rawXrLinVel.x) && std::isfinite(rawXrLinVel.y) && std::isfinite(rawXrLinVel.z)) {
        hand.linearVel = rawXrLinVel;
        hand.velocityValid = true;
    } else if (prevGripValid[h] && dtSec > 1e-4f) {
        Vec3 rawLinVel = (hand.gripPos - prevGripPos[h]) / dtSec;
        const float speed = Length(rawLinVel);
        if (!std::isfinite(speed)) {
            rawLinVel = {};
        } else if (speed > kMaxFallbackSpeedMps) {
            rawLinVel *= (kMaxFallbackSpeedMps / speed);
        }
        hand.linearVel = rawLinVel;
        hand.velocityValid = true;
    } else {
        hand.linearVel = {};
        hand.velocityValid = false;
    }

    if (hand.velocityValid) {
        hand.linearVel = linearVelFilter[h].Filter(
            hand.linearVel, dtSec, kVelMinCutoffHz, kVelBeta, kVelDerivCutoffHz);
    }

    bool hasAngularVel = false;
    if (angValid &&
        std::isfinite(rawXrAngVel.x) && std::isfinite(rawXrAngVel.y) && std::isfinite(rawXrAngVel.z)) {
        hand.angularVel = rawXrAngVel;
        hasAngularVel = true;
    } else if (prevGripValid[h] && dtSec > 1e-4f) {
        Quat dq = hand.gripRot * prevGripRot[h].Conjugate();
        if (dq.w < 0.0f) {
            dq = {-dq.x, -dq.y, -dq.z, -dq.w};
        }
        const float imagLen = std::sqrt(dq.x * dq.x + dq.y * dq.y + dq.z * dq.z);
        if (imagLen > 1e-6f) {
            const float angle = 2.0f * std::atan2(imagLen, dq.w);
            const float factor = angle / (imagLen * dtSec);
            hand.angularVel = {dq.x * factor, dq.y * factor, dq.z * factor};
        } else {
            hand.angularVel = {};
        }
        hasAngularVel = true;
    } else {
        hand.angularVel = {};
    }

    if (hasAngularVel) {
        hand.angularVel = angularVelFilter[h].Filter(
            hand.angularVel, dtSec, kVelMinCutoffHz, kVelBeta, kVelDerivCutoffHz);
    }

    prevGripPos[h] = hand.gripPos;
    prevGripRot[h] = hand.gripRot;
    prevGripValid[h] = true;
}

bool XrEngine::Impl::CreateSessionAndSpaces(const XrCapabilities& caps) {
    auto glBinding = MakeXr<XrGraphicsBindingOpenGLESAndroidKHR>(XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR);
    glBinding.display = eglDisplay;
    glBinding.config = eglConfig;
    glBinding.context = eglContext;

    auto sessionInfo = MakeXr<XrSessionCreateInfo>(XR_TYPE_SESSION_CREATE_INFO);
    sessionInfo.next = &glBinding;
    sessionInfo.systemId = systemId;

    if (!CheckXr(instance, xrCreateSession(instance, &sessionInfo, &session), "xrCreateSession")) {
        return false;
    }

    // Prefer STAGE reference space, fallback to LOCAL
    auto spaceInfo = MakeXr<XrReferenceSpaceCreateInfo>(XR_TYPE_REFERENCE_SPACE_CREATE_INFO);
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    spaceInfo.poseInReferenceSpace = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    if (XR_FAILED(xrCreateReferenceSpace(session, &spaceInfo, &stageSpace))) {
        HPP_LOGW("STAGE reference space unavailable, falling back to LOCAL");
        spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        if (!CheckXr(instance, xrCreateReferenceSpace(session, &spaceInfo, &stageSpace),
                     "xrCreateReferenceSpace(LOCAL)")) {
            return false;
        }
    }

    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!CheckXr(instance, xrCreateReferenceSpace(session, &spaceInfo, &viewSpace),
                 "xrCreateReferenceSpace(VIEW)")) {
        return false;
    }

    // Pick swapchain color format
    uint32_t fmtCount = 0;
    if (!CheckXr(instance, xrEnumerateSwapchainFormats(session, 0, &fmtCount, nullptr),
                 "xrEnumerateSwapchainFormats(count)") ||
        fmtCount == 0) {
        return false;
    }
    std::vector<int64_t> formats(fmtCount);
    if (!CheckXr(instance, xrEnumerateSwapchainFormats(session, fmtCount, &fmtCount, formats.data()),
                 "xrEnumerateSwapchainFormats(data)")) {
        return false;
    }

    colorSwapchainFormat = formats[0];
    const std::array<int64_t, 2> preferredFormats{GL_SRGB8_ALPHA8, GL_RGBA8};
    bool foundPreferred = false;
    for (int64_t pref : preferredFormats) {
        if (std::find(formats.begin(), formats.end(), pref) != formats.end()) {
            colorSwapchainFormat = pref;
            foundPreferred = true;
            break;
        }
    }
    HPP_LOGI("Swapchain format selected: 0x%llx (preferred=%d)",
             static_cast<unsigned long long>(colorSwapchainFormat), foundPreferred ? 1 : 0);

    isMultiview = caps.glMultiview2;
    return true;
}

bool XrEngine::Impl::CreateActions() {
    auto strToPath = [&](const char* pathStr) -> XrPath {
        XrPath p = XR_NULL_PATH;
        CheckXr(instance, xrStringToPath(instance, pathStr, &p), pathStr);
        return p;
    };

    handSubactionPaths[0] = strToPath("/user/hand/left");
    handSubactionPaths[1] = strToPath("/user/hand/right");

    auto setInfo = MakeXr<XrActionSetCreateInfo>(XR_TYPE_ACTION_SET_CREATE_INFO);
    std::strncpy(setInfo.actionSetName, "gameplay", XR_MAX_ACTION_SET_NAME_SIZE - 1);
    std::strncpy(setInfo.localizedActionSetName, "Gameplay", XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE - 1);
    setInfo.priority = 0;
    if (!CheckXr(instance, xrCreateActionSet(instance, &setInfo, &actionSet), "xrCreateActionSet")) {
        return false;
    }

    auto createAction = [&](const char* name, const char* locName, XrActionType type,
                            uint32_t subCount, const XrPath* subs, XrAction& outAct) -> bool {
        auto info = MakeXr<XrActionCreateInfo>(XR_TYPE_ACTION_CREATE_INFO);
        std::strncpy(info.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
        std::strncpy(info.localizedActionName, locName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
        info.actionType = type;
        info.countSubactionPaths = subCount;
        info.subactionPaths = subs;
        return CheckXr(instance, xrCreateAction(actionSet, &info, &outAct), name);
    };

    if (!createAction("hand_grip_pose", "Grip Pose", XR_ACTION_TYPE_POSE_INPUT, 2, handSubactionPaths.data(), gripPoseAction) ||
        !createAction("hand_aim_pose", "Aim Pose", XR_ACTION_TYPE_POSE_INPUT, 2, handSubactionPaths.data(), aimPoseAction) ||
        !createAction("trigger_value", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT, 2, handSubactionPaths.data(), triggerAction) ||
        !createAction("squeeze_value", "Grip Squeeze", XR_ACTION_TYPE_FLOAT_INPUT, 2, handSubactionPaths.data(), squeezeAction) ||
        !createAction("thumbstick_y", "Thumbstick Y", XR_ACTION_TYPE_FLOAT_INPUT, 2, handSubactionPaths.data(), thumbstickYAction) ||
        !createAction("primary_btn", "Primary Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 2, handSubactionPaths.data(), primaryBtnAction) ||
        !createAction("secondary_btn", "Secondary Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 2, handSubactionPaths.data(), secondaryBtnAction) ||
        !createAction("menu_btn", "Menu Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 1, &handSubactionPaths[0], menuAction) ||
        !createAction("haptic_out", "Haptics", XR_ACTION_TYPE_VIBRATION_OUTPUT, 2, handSubactionPaths.data(), hapticAction)) {
        return false;
    }

    const XrPath touchProfile = strToPath("/interaction_profiles/oculus/touch_controller");
    const std::array<XrActionSuggestedBinding, 17> bindings{{
        {gripPoseAction,    strToPath("/user/hand/left/input/grip/pose")},
        {gripPoseAction,    strToPath("/user/hand/right/input/grip/pose")},
        {aimPoseAction,     strToPath("/user/hand/left/input/aim/pose")},
        {aimPoseAction,     strToPath("/user/hand/right/input/aim/pose")},
        {triggerAction,     strToPath("/user/hand/left/input/trigger/value")},
        {triggerAction,     strToPath("/user/hand/right/input/trigger/value")},
        {squeezeAction,     strToPath("/user/hand/left/input/squeeze/value")},
        {squeezeAction,     strToPath("/user/hand/right/input/squeeze/value")},
        {thumbstickYAction, strToPath("/user/hand/left/input/thumbstick/y")},
        {thumbstickYAction, strToPath("/user/hand/right/input/thumbstick/y")},
        {primaryBtnAction,  strToPath("/user/hand/left/input/x/click")},
        {primaryBtnAction,  strToPath("/user/hand/right/input/a/click")},
        {secondaryBtnAction,strToPath("/user/hand/left/input/y/click")},
        {secondaryBtnAction,strToPath("/user/hand/right/input/b/click")},
        {menuAction,        strToPath("/user/hand/left/input/menu/click")},
        {hapticAction,      strToPath("/user/hand/left/output/haptic")},
        {hapticAction,      strToPath("/user/hand/right/output/haptic")}
    }};

    auto suggested = MakeXr<XrInteractionProfileSuggestedBinding>(XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING);
    suggested.interactionProfile = touchProfile;
    suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
    suggested.suggestedBindings = bindings.data();
    if (!CheckXr(instance, xrSuggestInteractionProfileBindings(instance, &suggested),
                 "xrSuggestInteractionProfileBindings(touch_controller)")) {
        return false;
    }

    for (int h = 0; h < 2; ++h) {
        auto spaceInfo = MakeXr<XrActionSpaceCreateInfo>(XR_TYPE_ACTION_SPACE_CREATE_INFO);
        spaceInfo.poseInActionSpace = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        spaceInfo.subactionPath = handSubactionPaths[h];

        spaceInfo.action = gripPoseAction;
        if (!CheckXr(instance, xrCreateActionSpace(session, &spaceInfo, &gripSpaces[h]), "xrCreateActionSpace(grip)")) {
            return false;
        }
        spaceInfo.action = aimPoseAction;
        if (!CheckXr(instance, xrCreateActionSpace(session, &spaceInfo, &aimSpaces[h]), "xrCreateActionSpace(aim)")) {
            return false;
        }
    }

    auto attachInfo = MakeXr<XrSessionActionSetsAttachInfo>(XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO);
    attachInfo.countActionSets = 1;
    attachInfo.actionSets = &actionSet;
    return CheckXr(instance, xrAttachSessionActionSets(session, &attachInfo), "xrAttachSessionActionSets");
}

bool XrEngine::Impl::CreateSwapchains(float resolutionScale, const XrCapabilities& caps) {
    DestroySwapchains();

    const float clampedScale = Clamp(resolutionScale, 0.5f, 1.6f);
    uint32_t w = AlignUp4(std::max<uint32_t>(64u, static_cast<uint32_t>(std::lround(caps.recommendedWidth * clampedScale))));
    uint32_t h = AlignUp4(std::max<uint32_t>(64u, static_cast<uint32_t>(std::lround(caps.recommendedHeight * clampedScale))));
    w = std::min(w, maxSwapchainWidth);
    h = std::min(h, maxSwapchainHeight);

    swapchainWidth = w;
    swapchainHeight = h;

    const uint32_t scCount = isMultiview ? 1u : 2u;
    const uint32_t arraySize = isMultiview ? 2u : 1u;

    for (uint32_t i = 0; i < scCount; ++i) {
        auto scInfo = MakeXr<XrSwapchainCreateInfo>(XR_TYPE_SWAPCHAIN_CREATE_INFO);
        scInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        scInfo.format = colorSwapchainFormat;
        scInfo.sampleCount = 1;
        scInfo.width = swapchainWidth;
        scInfo.height = swapchainHeight;
        scInfo.faceCount = 1;
        scInfo.arraySize = arraySize;
        scInfo.mipCount = 1;

        XrResult res = XR_ERROR_RUNTIME_FAILURE;
        if (caps.extFoveation) {
            auto fovCreate = MakeXr<XrSwapchainCreateInfoFoveationFB>(XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB);
            fovCreate.flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
            scInfo.next = &fovCreate;
            res = xrCreateSwapchain(session, &scInfo, &swapchains[i]);

            if (XR_FAILED(res)) {
                HPP_LOGW("Swapchain FDM foveation failed (%d), retrying SCALED_BIN", static_cast<int>(res));
                fovCreate.flags = XR_SWAPCHAIN_CREATE_FOVEATION_SCALED_BIN_BIT_FB;
                res = xrCreateSwapchain(session, &scInfo, &swapchains[i]);
            }
            if (XR_FAILED(res)) {
                HPP_LOGW("Swapchain foveation fallback failed (%d), retrying without foveation", static_cast<int>(res));
                scInfo.next = nullptr;
                res = xrCreateSwapchain(session, &scInfo, &swapchains[i]);
            }
        } else {
            res = xrCreateSwapchain(session, &scInfo, &swapchains[i]);
        }

        if (!CheckXr(instance, res, "xrCreateSwapchain")) {
            DestroySwapchains();
            return false;
        }

        uint32_t imgCount = 0;
        if (!CheckXr(instance, xrEnumerateSwapchainImages(swapchains[i], 0, &imgCount, nullptr),
                     "xrEnumerateSwapchainImages(count)") ||
            imgCount == 0) {
            DestroySwapchains();
            return false;
        }

        swapchainImages[i].assign(
            imgCount, MakeXr<XrSwapchainImageOpenGLESKHR>(XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR));
        if (!CheckXr(instance,
                     xrEnumerateSwapchainImages(swapchains[i], imgCount, &imgCount,
                                                reinterpret_cast<XrSwapchainImageBaseHeader*>(swapchainImages[i].data())),
                     "xrEnumerateSwapchainImages(data)")) {
            DestroySwapchains();
            return false;
        }
    }

    ++swapchainGeneration;
    ApplyFoveationToSwapchains(currentFoveation, caps);

    HPP_LOGI("Swapchains created (gen=%u, multiview=%d, %ux%u, scale=%.2f)",
             swapchainGeneration, isMultiview ? 1 : 0, swapchainWidth, swapchainHeight, clampedScale);
    return true;
}

void XrEngine::Impl::DestroySwapchains() {
    for (size_t i = 0; i < swapchains.size(); ++i) {
        if (swapchains[i] != XR_NULL_HANDLE) {
            xrDestroySwapchain(swapchains[i]);
            swapchains[i] = XR_NULL_HANDLE;
        }
        swapchainImages[i].clear();
    }
    imagesAcquired = false;
}

void XrEngine::Impl::QuerySupportedRefreshRates(XrCapabilities& caps) {
    caps.supportedRefreshRateCount = 0;
    caps.supportedRefreshRates.fill(0.0f);
    caps.currentRefreshRate = 72.0f;

    if (!caps.extRefreshRate || !pfnEnumRefreshRates) {
        return;
    }

    uint32_t count = 0;
    if (XR_SUCCEEDED(pfnEnumRefreshRates(session, 0, &count, nullptr)) && count > 0) {
        std::vector<float> rates(count);
        if (XR_SUCCEEDED(pfnEnumRefreshRates(session, count, &count, rates.data()))) {
            const uint32_t copyCount = std::min<uint32_t>({
                count,
                static_cast<uint32_t>(rates.size()),
                static_cast<uint32_t>(caps.supportedRefreshRates.size())
            });
            for (uint32_t i = 0; i < copyCount; ++i) {
                caps.supportedRefreshRates[i] = rates[i];
            }
            caps.supportedRefreshRateCount = copyCount;
        }
    }

    if (pfnGetRefreshRate) {
        float curRate = 0.0f;
        if (XR_SUCCEEDED(pfnGetRefreshRate(session, &curRate)) && curRate > 0.0f) {
            caps.currentRefreshRate = curRate;
        }
    }
}

bool XrEngine::Impl::ApplyFoveationToSwapchains(FoveationMode mode, const XrCapabilities& caps) {
    currentFoveation = mode;
    if (!caps.extFoveation || !caps.extFoveationConfig || !caps.extSwapchainUpdateState ||
        !pfnCreateFoveationProfile || !pfnUpdateSwapchain) {
        return false;
    }

    auto levelInfo = MakeXr<XrFoveationLevelProfileCreateInfoFB>(XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB);
    levelInfo.verticalOffset = 0.0f;
    levelInfo.dynamic = XR_FOVEATION_DYNAMIC_DISABLED_FB;

    switch (mode) {
        case FoveationMode::Off:
            levelInfo.level = XR_FOVEATION_LEVEL_NONE_FB;
            break;
        case FoveationMode::Low:
            levelInfo.level = XR_FOVEATION_LEVEL_LOW_FB;
            break;
        case FoveationMode::Medium:
            levelInfo.level = XR_FOVEATION_LEVEL_MEDIUM_FB;
            break;
        case FoveationMode::High:
            levelInfo.level = XR_FOVEATION_LEVEL_HIGH_FB;
            break;
        case FoveationMode::HighTop:
            levelInfo.level = XR_FOVEATION_LEVEL_HIGH_FB;
            levelInfo.verticalOffset = -0.18f;
            break;
        case FoveationMode::Dynamic:
            levelInfo.level = XR_FOVEATION_LEVEL_HIGH_FB;
            levelInfo.dynamic = XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB;
            break;
    }

    auto profileInfo = MakeXr<XrFoveationProfileCreateInfoFB>(XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB);
    profileInfo.next = &levelInfo;

    XrFoveationProfileFB newProfile = XR_NULL_HANDLE;
    if (!CheckXr(instance, pfnCreateFoveationProfile(session, &profileInfo, &newProfile),
                 "xrCreateFoveationProfileFB")) {
        return false;
    }

    auto fovState = MakeXr<XrSwapchainStateFoveationFB>(XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB);
    fovState.flags = 0;
    fovState.profile = newProfile;

    bool allOk = true;
    const uint32_t scCount = isMultiview ? 1u : 2u;
    for (uint32_t i = 0; i < scCount; ++i) {
        if (swapchains[i] != XR_NULL_HANDLE) {
            if (!CheckXr(instance,
                         pfnUpdateSwapchain(swapchains[i],
                                            reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&fovState)),
                         "xrUpdateSwapchainFB(foveation)")) {
                allOk = false;
            }
        }
    }

    if (activeFoveationProfile != XR_NULL_HANDLE && pfnDestroyFoveationProfile) {
        pfnDestroyFoveationProfile(activeFoveationProfile);
    }
    activeFoveationProfile = newProfile;
    return allOk;
}

// ============================================================================
// XrEngine Public API
// ============================================================================
XrEngine::~XrEngine() {
    Shutdown();
}

bool XrEngine::Initialize(android_app* app, const GameSettings& initialSettings) {
    Shutdown();
    if (!app || !app->activity) {
        return false;
    }

    impl_ = new Impl();
    impl_->app = app;
    impl_->currentFoveation = initialSettings.foveation;
    impl_->desiredFoveation = initialSettings.foveation;
    impl_->hasDesiredFoveation = true;
    impl_->desiredRefreshRateHz = initialSettings.refreshRateHz;
    impl_->hasDesiredRefreshRate = true;
    impl_->desiredCpuLevel = initialSettings.cpuLevel;
    impl_->desiredGpuLevel = initialSettings.gpuLevel;
    impl_->hasDesiredPerfLevels = true;
    impl_->desiredColorSpace = initialSettings.colorSpace;
    impl_->hasDesiredColorSpace = true;
    caps_ = XrCapabilities{};
    sessionRunning_ = false;

    if (!impl_->InitEgl(caps_)) {
        Shutdown();
        return false;
    }
    if (!impl_->CreateInstanceAndSystem(app, caps_)) {
        Shutdown();
        return false;
    }
    if (!impl_->CreateSessionAndSpaces(caps_)) {
        Shutdown();
        return false;
    }
    if (!impl_->CreateActions()) {
        Shutdown();
        return false;
    }

    impl_->CreateHandTrackers(caps_);

    impl_->QuerySupportedRefreshRates(caps_);

    if (!impl_->CreateSwapchains(initialSettings.resolutionScale, caps_)) {
        Shutdown();
        return false;
    }

    // Apply initial Quest 2 extensions (best-effort, graceful fallback)
    ApplyRefreshRate(initialSettings.refreshRateHz);
    ApplyPerformanceLevels(initialSettings.cpuLevel, initialSettings.gpuLevel);
    ApplyColorSpace(initialSettings.colorSpace);

    HPP_LOGI("XrEngine initialized successfully");
    return true;
}

void XrEngine::Shutdown() {
    if (!impl_) {
        return;
    }

    if (impl_->activeFoveationProfile != XR_NULL_HANDLE && impl_->pfnDestroyFoveationProfile) {
        impl_->pfnDestroyFoveationProfile(impl_->activeFoveationProfile);
        impl_->activeFoveationProfile = XR_NULL_HANDLE;
    }

    impl_->DestroySwapchains();

    for (int h = 0; h < 2; ++h) {
        if (impl_->handTrackers[h] != XR_NULL_HANDLE) {
            if (impl_->pfnDestroyHandTracker) {
                impl_->pfnDestroyHandTracker(impl_->handTrackers[h]);
            }
            impl_->handTrackers[h] = XR_NULL_HANDLE;
        }
        if (impl_->gripSpaces[h] != XR_NULL_HANDLE) {
            xrDestroySpace(impl_->gripSpaces[h]);
            impl_->gripSpaces[h] = XR_NULL_HANDLE;
        }
        if (impl_->aimSpaces[h] != XR_NULL_HANDLE) {
            xrDestroySpace(impl_->aimSpaces[h]);
            impl_->aimSpaces[h] = XR_NULL_HANDLE;
        }
    }

    if (impl_->actionSet != XR_NULL_HANDLE) {
        xrDestroyActionSet(impl_->actionSet);
        impl_->actionSet = XR_NULL_HANDLE;
    }
    if (impl_->viewSpace != XR_NULL_HANDLE) {
        xrDestroySpace(impl_->viewSpace);
        impl_->viewSpace = XR_NULL_HANDLE;
    }
    if (impl_->stageSpace != XR_NULL_HANDLE) {
        xrDestroySpace(impl_->stageSpace);
        impl_->stageSpace = XR_NULL_HANDLE;
    }
    if (impl_->session != XR_NULL_HANDLE) {
        if (sessionRunning_) {
            xrEndSession(impl_->session);
        }
        xrDestroySession(impl_->session);
        impl_->session = XR_NULL_HANDLE;
    }
    if (impl_->instance != XR_NULL_HANDLE) {
        xrDestroyInstance(impl_->instance);
        impl_->instance = XR_NULL_HANDLE;
    }

    impl_->ShutdownEgl();

    delete impl_;
    impl_ = nullptr;
    sessionRunning_ = false;
}

bool XrEngine::PollEvents(bool& outShouldRender, bool& outExitRequested) {
    outShouldRender = false;
    outExitRequested = false;

    if (!impl_ || impl_->instance == XR_NULL_HANDLE) {
        return false;
    }

    auto eventData = MakeXr<XrEventDataBuffer>(XR_TYPE_EVENT_DATA_BUFFER);
    while (true) {
        eventData.type = XR_TYPE_EVENT_DATA_BUFFER;
        eventData.next = nullptr;
        const XrResult res = xrPollEvent(impl_->instance, &eventData);
        if (res == XR_EVENT_UNAVAILABLE) {
            break;
        }
        if (XR_FAILED(res)) {
            CheckXr(impl_->instance, res, "xrPollEvent");
            break;
        }

        switch (eventData.type) {
            case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING: {
                HPP_LOGW("OpenXR instance loss pending");
                outExitRequested = true;
                break;
            }
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                const auto* ev = reinterpret_cast<const XrEventDataSessionStateChanged*>(&eventData);
                impl_->sessionState = ev->state;
                HPP_LOGI("Session state -> %d", static_cast<int>(ev->state));

                switch (ev->state) {
                    case XR_SESSION_STATE_READY: {
                        auto beginInfo = MakeXr<XrSessionBeginInfo>(XR_TYPE_SESSION_BEGIN_INFO);
                        beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        if (CheckXr(impl_->instance, xrBeginSession(impl_->session, &beginInfo), "xrBeginSession")) {
                            sessionRunning_ = true;
                            if (impl_->hasDesiredRefreshRate) {
                                ApplyRefreshRate(impl_->desiredRefreshRateHz);
                            }
                            if (impl_->hasDesiredPerfLevels) {
                                ApplyPerformanceLevels(impl_->desiredCpuLevel, impl_->desiredGpuLevel);
                            }
                            if (impl_->hasDesiredColorSpace) {
                                ApplyColorSpace(impl_->desiredColorSpace);
                            }
                            if (impl_->hasDesiredFoveation) {
                                ApplyFoveation(impl_->desiredFoveation);
                            }
                        }
                        break;
                    }
                    case XR_SESSION_STATE_STOPPING: {
                        if (sessionRunning_) {
                            CheckXr(impl_->instance, xrEndSession(impl_->session), "xrEndSession");
                            sessionRunning_ = false;
                        }
                        break;
                    }
                    case XR_SESSION_STATE_EXITING:
                    case XR_SESSION_STATE_LOSS_PENDING: {
                        sessionRunning_ = false;
                        outExitRequested = true;
                        break;
                    }
                    default:
                        break;
                }
                break;
            }
            case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING: {
                const auto* ev = reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(&eventData);
                HPP_LOGI("Reference space recenter pending (type=%d, changeTime=%lld)",
                         static_cast<int>(ev->referenceSpaceType),
                         static_cast<long long>(ev->changeTime));
                impl_->recenterPending = true;
                impl_->recenterChangeTime = ev->changeTime;
                break;
            }
            case XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB: {
                const auto* ev = reinterpret_cast<const XrEventDataDisplayRefreshRateChangedFB*>(&eventData);
                if (ev->toDisplayRefreshRate > 0.0f) {
                    caps_.currentRefreshRate = ev->toDisplayRefreshRate;
                    HPP_LOGI("Refresh rate changed: %.1f -> %.1f Hz",
                             ev->fromDisplayRefreshRate, ev->toDisplayRefreshRate);
                }
                break;
            }
            case XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT: {
                const auto* ev = reinterpret_cast<const XrEventDataPerfSettingsEXT*>(&eventData);
                if (ev->subDomain == XR_PERF_SETTINGS_SUB_DOMAIN_THERMAL_EXT) {
                    if (ev->toLevel >= XR_PERF_SETTINGS_NOTIF_LEVEL_IMPAIRED_EXT) {
                        impl_->cachedThermalWarning = true;
                        impl_->cachedThermalHeadroom = 0.15f;
                    } else if (ev->toLevel >= XR_PERF_SETTINGS_NOTIF_LEVEL_WARNING_EXT) {
                        impl_->cachedThermalWarning = true;
                        impl_->cachedThermalHeadroom = 0.45f;
                    } else {
                        impl_->cachedThermalWarning = false;
                        impl_->cachedThermalHeadroom = 1.0f;
                    }
                    HPP_LOGW("Thermal perf notification: domain=%d level=%d",
                             static_cast<int>(ev->domain), static_cast<int>(ev->toLevel));
                }
                break;
            }
            default:
                break;
        }
    }

    outShouldRender = sessionRunning_;
    return true;
}

bool XrEngine::BeginFrame(FrameInput& outInput, FrameRenderTarget& outTarget,
                          uint8_t requestedMsaa, bool& outShouldRender) {
    outShouldRender = false;
    if (!impl_ || !sessionRunning_ || impl_->session == XR_NULL_HANDLE) {
        return false;
    }

    auto waitInfo = MakeXr<XrFrameWaitInfo>(XR_TYPE_FRAME_WAIT_INFO);
    impl_->frameState = MakeXr<XrFrameState>(XR_TYPE_FRAME_STATE);
    if (!CheckXr(impl_->instance, xrWaitFrame(impl_->session, &waitInfo, &impl_->frameState), "xrWaitFrame")) {
        return false;
    }

    auto beginInfo = MakeXr<XrFrameBeginInfo>(XR_TYPE_FRAME_BEGIN_INFO);
    if (!CheckXr(impl_->instance, xrBeginFrame(impl_->session, &beginInfo), "xrBeginFrame")) {
        return false;
    }
    impl_->frameBegun = true;

    const bool sessionFocused = (impl_->sessionState == XR_SESSION_STATE_FOCUSED);
    outInput.sessionFocused = sessionFocused;

    const double displaySec = static_cast<double>(impl_->frameState.predictedDisplayTime) * 1e-9;
    const float nominalDt = (caps_.currentRefreshRate > 1.0f) ? (1.0f / caps_.currentRefreshRate) : (1.0f / 72.0f);
    float dtSec = nominalDt;
    if (sessionFocused && impl_->hasPrevDisplayTime) {
        const double rawDt = displaySec - impl_->prevPredictedDisplayTimeSec;
        if (rawDt > 1e-4 && rawDt < 0.25) {
            dtSec = static_cast<float>(rawDt);
            // Snap para o periodo nominal dentro de +-4% para eliminar beat de substeps na fisica 480Hz
            if (std::fabs(dtSec - nominalDt) <= nominalDt * 0.04f) {
                dtSec = nominalDt;
            }
        }
    }
    if (sessionFocused) {
        impl_->prevPredictedDisplayTimeSec = displaySec;
        impl_->hasPrevDisplayTime = true;
    } else {
        impl_->hasPrevDisplayTime = false;
    }

    outInput.predictedDisplayTimeSec = displaySec;
    outInput.deltaTimeSec = dtSec;

    // Sync actions when session is focused (ignore non-focused error)
    if (sessionFocused) {
        XrActiveActionSet activeSet{impl_->actionSet, XR_NULL_PATH};
        auto syncInfo = MakeXr<XrActionsSyncInfo>(XR_TYPE_ACTIONS_SYNC_INFO);
        syncInfo.countActiveActionSets = 1;
        syncInfo.activeActionSets = &activeSet;
        xrSyncActions(impl_->session, &syncInfo);
    }

    // Locate HMD pose in stage space
    outInput.recenterRequested = false;
    bool hmdPoseValid = false;
    {
        auto hmdLoc = MakeXr<XrSpaceLocation>(XR_TYPE_SPACE_LOCATION);
        if (XR_SUCCEEDED(xrLocateSpace(impl_->viewSpace, impl_->stageSpace,
                                       impl_->frameState.predictedDisplayTime, &hmdLoc))) {
            const bool posOk = (hmdLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
            const bool rotOk = (hmdLoc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;
            if (posOk) {
                outInput.hmdPos = ToVec3(hmdLoc.pose.position);
            }
            if (rotOk) {
                outInput.hmdRot = ToQuat(hmdLoc.pose.orientation);
            }
            hmdPoseValid = posOk && rotOk;
        }
    }

    if (sessionFocused && hmdPoseValid) {
        const bool pendingReady =
            impl_->recenterPending &&
            (impl_->recenterChangeTime == 0 ||
             impl_->frameState.predictedDisplayTime >= impl_->recenterChangeTime);
        if (pendingReady || impl_->initialRecenterPending) {
            outInput.recenterRequested = true;
            impl_->recenterPending = false;
            impl_->recenterChangeTime = 0;
            impl_->initialRecenterPending = false;
            HPP_LOGI("Applying automatic table recenter in front of HMD");
        }
    }

    // Locate hands & read controller inputs
    auto getFloatAction = [&](XrAction action, XrPath subPath) -> float {
        auto getInfo = MakeXr<XrActionStateGetInfo>(XR_TYPE_ACTION_STATE_GET_INFO);
        getInfo.action = action;
        getInfo.subactionPath = subPath;
        auto state = MakeXr<XrActionStateFloat>(XR_TYPE_ACTION_STATE_FLOAT);
        if (XR_SUCCEEDED(xrGetActionStateFloat(impl_->session, &getInfo, &state)) && state.isActive == XR_TRUE) {
            return state.currentState;
        }
        return 0.0f;
    };

    auto getBoolAction = [&](XrAction action, XrPath subPath) -> bool {
        auto getInfo = MakeXr<XrActionStateGetInfo>(XR_TYPE_ACTION_STATE_GET_INFO);
        getInfo.action = action;
        getInfo.subactionPath = subPath;
        auto state = MakeXr<XrActionStateBoolean>(XR_TYPE_ACTION_STATE_BOOLEAN);
        if (XR_SUCCEEDED(xrGetActionStateBoolean(impl_->session, &getInfo, &state)) && state.isActive == XR_TRUE) {
            return state.currentState == XR_TRUE;
        }
        return false;
    };

    bool menuJustPressed = false;
    if (sessionFocused) {
        const bool menuDown = getBoolAction(impl_->menuAction, impl_->handSubactionPaths[0]);
        menuJustPressed = menuDown && !impl_->prevMenuDown;
        impl_->prevMenuDown = menuDown;
    } else {
        impl_->prevMenuDown = false;
    }

    for (int h = 0; h < 2; ++h) {
        HandInput& hand = outInput.hands[h];
        hand = HandInput{};
        const XrPath subPath = impl_->handSubactionPaths[h];

        // Locate Touch controller grip pose + velocity first (controller has priority over bare-hand tracking)
        auto gripVel = MakeXr<XrSpaceVelocity>(XR_TYPE_SPACE_VELOCITY);
        auto gripLoc = MakeXr<XrSpaceLocation>(XR_TYPE_SPACE_LOCATION);
        gripLoc.next = &gripVel;
        const bool controllerTracked =
            XR_SUCCEEDED(xrLocateSpace(impl_->gripSpaces[h], impl_->stageSpace,
                                       impl_->frameState.predictedDisplayTime, &gripLoc)) &&
            (gripLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
            (gripLoc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;

        if (controllerTracked) {
            if (impl_->prevWasHandTracked[h]) {
                impl_->ResetGripVelocityState(h);
                impl_->prevHandPinchDown[h] = false;
                impl_->prevHandMiddlePinchDown[h] = false;
                impl_->prevWasHandTracked[h] = false;
            }

            if (sessionFocused) {
                hand.trigger = Clamp(getFloatAction(impl_->triggerAction, subPath), 0.0f, 1.0f);
                hand.squeeze = Clamp(getFloatAction(impl_->squeezeAction, subPath), 0.0f, 1.0f);
                hand.thumbstickY = Clamp(getFloatAction(impl_->thumbstickYAction, subPath), -1.0f, 1.0f);

                // Histerese no gatilho (liga >= 0.65f, desliga <= 0.45f) para evitar cliques duplos
                bool trigDown = impl_->prevTriggerDown[h];
                if (!trigDown && hand.trigger >= 0.65f) {
                    trigDown = true;
                } else if (trigDown && hand.trigger <= 0.45f) {
                    trigDown = false;
                }
                hand.triggerJustPressed = trigDown && !impl_->prevTriggerDown[h];
                hand.triggerJustReleased = !trigDown && impl_->prevTriggerDown[h];
                impl_->prevTriggerDown[h] = trigDown;

                const bool primDown = getBoolAction(impl_->primaryBtnAction, subPath);
                hand.primaryBtnJustPressed = primDown && !impl_->prevPrimaryDown[h];
                hand.primaryBtnDown = primDown;
                impl_->prevPrimaryDown[h] = primDown;

                const bool secDown = getBoolAction(impl_->secondaryBtnAction, subPath);
                hand.secondaryBtnJustPressed = secDown && !impl_->prevSecondaryDown[h];
                impl_->prevSecondaryDown[h] = secDown;

                hand.menuJustPressed = (h == 0) ? menuJustPressed : false;
            } else {
                impl_->prevTriggerDown[h] = false;
                impl_->prevPrimaryDown[h] = false;
                impl_->prevSecondaryDown[h] = false;
            }

            hand.tracked = true;
            hand.isHandTracked = false;
            hand.gripPos = ToVec3(gripLoc.pose.position);
            hand.gripRot = ToQuat(gripLoc.pose.orientation);

            impl_->UpdateHandVelocity(
                h, dtSec,
                (gripVel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) != 0,
                ToVec3(gripVel.linearVelocity),
                (gripVel.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) != 0,
                ToVec3(gripVel.angularVelocity),
                hand);

            // Aim pose (fallback to grip pose if aim invalid)
            auto aimLoc = MakeXr<XrSpaceLocation>(XR_TYPE_SPACE_LOCATION);
            if (XR_SUCCEEDED(xrLocateSpace(impl_->aimSpaces[h], impl_->stageSpace,
                                           impl_->frameState.predictedDisplayTime, &aimLoc)) &&
                (aimLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
                (aimLoc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0) {
                hand.aimPos = ToVec3(aimLoc.pose.position);
                hand.aimRot = ToQuat(aimLoc.pose.orientation);
            } else {
                hand.aimPos = hand.gripPos;
                hand.aimRot = hand.gripRot;
            }
        } else {
            impl_->prevTriggerDown[h] = false;
            impl_->prevPrimaryDown[h] = false;
            impl_->prevSecondaryDown[h] = false;

            // Bare-hand tracking fallback via XR_EXT_hand_tracking when Touch controller is not tracked
            bool handPoseOk = false;
            if (!hand.tracked && impl_->handTrackers[h] != XR_NULL_HANDLE && impl_->pfnLocateHandJoints != nullptr) {
                auto htLocateInfo = MakeXr<XrHandJointsLocateInfoEXT>(XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT);
                htLocateInfo.baseSpace = impl_->stageSpace;
                htLocateInfo.time = impl_->frameState.predictedDisplayTime;

                std::array<XrHandJointLocationEXT, XR_HAND_JOINT_COUNT_EXT> jointLocs{};
                std::array<XrHandJointVelocityEXT, XR_HAND_JOINT_COUNT_EXT> jointVels{};

                auto velocities = MakeXr<XrHandJointVelocitiesEXT>(XR_TYPE_HAND_JOINT_VELOCITIES_EXT);
                velocities.jointCount = XR_HAND_JOINT_COUNT_EXT;
                velocities.jointVelocities = jointVels.data();

                auto locations = MakeXr<XrHandJointLocationsEXT>(XR_TYPE_HAND_JOINT_LOCATIONS_EXT);
                locations.next = &velocities;
                locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
                locations.jointLocations = jointLocs.data();

                if (XR_SUCCEEDED(impl_->pfnLocateHandJoints(impl_->handTrackers[h], &htLocateInfo, &locations)) &&
                    locations.isActive == XR_TRUE) {
                    const XrHandJointLocationEXT& palm = jointLocs[XR_HAND_JOINT_PALM_EXT];
                    if ((palm.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
                        (palm.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0) {
                        handPoseOk = true;
                        if (!impl_->prevWasHandTracked[h]) {
                            impl_->ResetGripVelocityState(h);
                            impl_->prevHandPinchDown[h] = false;
                            impl_->prevHandMiddlePinchDown[h] = false;
                            impl_->prevWasHandTracked[h] = true;
                        }

                        hand.tracked = true;
                        hand.isHandTracked = true;
                        hand.gripPos = ToVec3(palm.pose.position);
                        hand.gripRot = ToQuat(palm.pose.orientation);
                        hand.aimPos = hand.gripPos;
                        hand.aimRot = hand.gripRot;

                        const XrHandJointVelocityEXT& palmVel = jointVels[XR_HAND_JOINT_PALM_EXT];
                        impl_->UpdateHandVelocity(
                            h, dtSec,
                            (palmVel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) != 0,
                            ToVec3(palmVel.linearVelocity),
                            (palmVel.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) != 0,
                            ToVec3(palmVel.angularVelocity),
                            hand);

                        if (sessionFocused) {
                            const XrHandJointLocationEXT& thumbTip = jointLocs[XR_HAND_JOINT_THUMB_TIP_EXT];
                            const XrHandJointLocationEXT& indexTip = jointLocs[XR_HAND_JOINT_INDEX_TIP_EXT];
                            const XrHandJointLocationEXT& middleTip = jointLocs[XR_HAND_JOINT_MIDDLE_TIP_EXT];

                            const bool thumbValid = (thumbTip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
                            const bool indexValid = (indexTip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;

                            if (thumbValid && indexValid) {
                                const float pinchDist = Length(
                                    ToVec3(thumbTip.pose.position) - ToVec3(indexTip.pose.position));
                                bool pinchDown = impl_->prevHandPinchDown[h];
                                if (!pinchDown && pinchDist <= 0.024f) {
                                    pinchDown = true;
                                } else if (pinchDown && pinchDist >= 0.036f) {
                                    pinchDown = false;
                                }
                                hand.trigger = pinchDown
                                    ? 1.0f
                                    : Clamp((0.036f - pinchDist) / (0.036f - 0.024f), 0.0f, 1.0f);
                                hand.triggerJustPressed = pinchDown && !impl_->prevHandPinchDown[h];
                                hand.triggerJustReleased = !pinchDown && impl_->prevHandPinchDown[h];
                                impl_->prevHandPinchDown[h] = pinchDown;
                            } else {
                                impl_->prevHandPinchDown[h] = false;
                            }

                            const bool middleValid = (middleTip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
                            if (h == 0 && thumbValid && middleValid) {
                                const float midPinchDist = Length(
                                    ToVec3(thumbTip.pose.position) - ToVec3(middleTip.pose.position));
                                bool midDown = impl_->prevHandMiddlePinchDown[h];
                                if (!midDown && midPinchDist <= 0.024f) {
                                    midDown = true;
                                } else if (midDown && midPinchDist >= 0.036f) {
                                    midDown = false;
                                }
                                hand.secondaryBtnJustPressed = midDown && !impl_->prevHandMiddlePinchDown[h];
                                impl_->prevHandMiddlePinchDown[h] = midDown;
                            } else {
                                impl_->prevHandMiddlePinchDown[h] = false;
                            }
                        } else {
                            impl_->prevHandPinchDown[h] = false;
                            impl_->prevHandMiddlePinchDown[h] = false;
                        }
                    }
                }
            }

            if (!handPoseOk) {
                hand.tracked = false;
                hand.isHandTracked = false;
                impl_->prevWasHandTracked[h] = false;
                impl_->ResetGripVelocityState(h);
                impl_->prevHandPinchDown[h] = false;
                impl_->prevHandMiddlePinchDown[h] = false;
            }
        }
    }

    const bool stateRenderable =
        (impl_->sessionState == XR_SESSION_STATE_VISIBLE ||
         impl_->sessionState == XR_SESSION_STATE_FOCUSED);
    if (!stateRenderable || impl_->frameState.shouldRender != XR_TRUE) {
        outShouldRender = false;
        return true;
    }

    // Locate stereo views
    auto locateInfo = MakeXr<XrViewLocateInfo>(XR_TYPE_VIEW_LOCATE_INFO);
    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locateInfo.displayTime = impl_->frameState.predictedDisplayTime;
    locateInfo.space = impl_->stageSpace;

    auto viewState = MakeXr<XrViewState>(XR_TYPE_VIEW_STATE);
    uint32_t viewCount = 0;
    impl_->views[0] = MakeXr<XrView>(XR_TYPE_VIEW);
    impl_->views[1] = MakeXr<XrView>(XR_TYPE_VIEW);
    if (!CheckXr(impl_->instance,
                 xrLocateViews(impl_->session, &locateInfo, &viewState, 2, &viewCount, impl_->views.data()),
                 "xrLocateViews") ||
        viewCount < 2) {
        outShouldRender = false;
        return true;
    }
    // Orientacao dos olhos invalida (tracking perdido): nao renderizar com pose lixo/identidade.
    // EndFrame ainda e chamado (0 layers), mantendo o pareamento Wait/Begin/End.
    // (Posicao invalida isolada e tolerada: o runtime mantem a ultima posicao conhecida.)
    if ((viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0) {
        outShouldRender = false;
        return true;
    }

    // Acquire & wait swapchain image(s)
    const uint32_t scCount = impl_->isMultiview ? 1u : 2u;
    bool acquired[2] = {false, false};
    auto releaseAcquired = [&]() {
        for (uint32_t j = 0; j < scCount; ++j) {
            if (acquired[j]) {
                auto relInfo = MakeXr<XrSwapchainImageReleaseInfo>(XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO);
                CheckXr(impl_->instance, xrReleaseSwapchainImage(impl_->swapchains[j], &relInfo),
                        "xrReleaseSwapchainImage(cleanup)");
                acquired[j] = false;
            }
        }
    };

    for (uint32_t i = 0; i < scCount; ++i) {
        auto acqInfo = MakeXr<XrSwapchainImageAcquireInfo>(XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO);
        if (!CheckXr(impl_->instance,
                     xrAcquireSwapchainImage(impl_->swapchains[i], &acqInfo, &impl_->acquiredIndices[i]),
                     "xrAcquireSwapchainImage")) {
            releaseAcquired();
            outShouldRender = false;
            return true;
        }
        acquired[i] = true;

        if (impl_->acquiredIndices[i] >= impl_->swapchainImages[i].size()) {
            HPP_LOGE("Swapchain[%u] acquired index %u out of bounds (size=%zu)",
                     i, impl_->acquiredIndices[i], impl_->swapchainImages[i].size());
            releaseAcquired();
            outShouldRender = false;
            return true;
        }

        auto waitImgInfo = MakeXr<XrSwapchainImageWaitInfo>(XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO);
        waitImgInfo.timeout = XR_INFINITE_DURATION;
        if (!CheckXr(impl_->instance,
                     xrWaitSwapchainImage(impl_->swapchains[i], &waitImgInfo),
                     "xrWaitSwapchainImage")) {
            releaseAcquired();
            outShouldRender = false;
            return true;
        }
    }
    impl_->imagesAcquired = true;

    // Determine effective MSAA sample count
    uint8_t effectiveMsaa = 1;
    if (requestedMsaa >= 4 && caps_.maxGlSamples >= 4) {
        effectiveMsaa = 4;
    } else if (requestedMsaa >= 2 && caps_.maxGlSamples >= 2) {
        effectiveMsaa = 2;
    }
    if (impl_->isMultiview && !caps_.glMultiviewMsaaRtt) {
        effectiveMsaa = 1;
    } else if (!impl_->isMultiview && !caps_.glExtMsaaRtt) {
        effectiveMsaa = 1;
    }

    outTarget.swapchainGeneration = impl_->swapchainGeneration;
    outTarget.isMultiview = impl_->isMultiview;
    outTarget.msaaSamples = effectiveMsaa;
    outTarget.width = impl_->swapchainWidth;
    outTarget.height = impl_->swapchainHeight;

    if (impl_->isMultiview) {
        outTarget.glColorTexArray = impl_->swapchainImages[0][impl_->acquiredIndices[0]].image;
        outTarget.glColorTexEye[0] = 0;
        outTarget.glColorTexEye[1] = 0;
    } else {
        outTarget.glColorTexArray = 0;
        outTarget.glColorTexEye[0] = impl_->swapchainImages[0][impl_->acquiredIndices[0]].image;
        outTarget.glColorTexEye[1] = impl_->swapchainImages[1][impl_->acquiredIndices[1]].image;
    }

    for (int eye = 0; eye < 2; ++eye) {
        const Vec3 eyePos = ToVec3(impl_->views[eye].pose.position);
        const Quat eyeRot = ToQuat(impl_->views[eye].pose.orientation);
        outTarget.eyePosStage[eye] = eyePos;
        outTarget.view[eye] = Mat4::ViewFromPose(eyePos, eyeRot);
        outTarget.proj[eye] = Mat4::PerspectiveFromXrFov(
            impl_->views[eye].fov.angleLeft,
            impl_->views[eye].fov.angleRight,
            impl_->views[eye].fov.angleUp,
            impl_->views[eye].fov.angleDown,
            0.05f,
            100.0f);
        outTarget.viewProj[eye] = outTarget.proj[eye] * outTarget.view[eye];
    }

    outShouldRender = true;
    return true;
}

void XrEngine::EndFrame(bool didRender) {
    if (!impl_ || !impl_->frameBegun) {
        return;
    }

    const bool submitLayer = didRender && impl_->imagesAcquired;
    if (impl_->imagesAcquired) {
        const uint32_t scCount = impl_->isMultiview ? 1u : 2u;
        for (uint32_t i = 0; i < scCount; ++i) {
            auto relInfo = MakeXr<XrSwapchainImageReleaseInfo>(XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO);
            CheckXr(impl_->instance, xrReleaseSwapchainImage(impl_->swapchains[i], &relInfo),
                    "xrReleaseSwapchainImage");
        }
        impl_->imagesAcquired = false;
    }

    std::array<XrCompositionLayerProjectionView, 2> projViews{};
    auto projLayer = MakeXr<XrCompositionLayerProjection>(XR_TYPE_COMPOSITION_LAYER_PROJECTION);
    const XrCompositionLayerBaseHeader* layerPtr = nullptr;

    if (submitLayer) {
        for (uint32_t eye = 0; eye < 2; ++eye) {
            projViews[eye] = MakeXr<XrCompositionLayerProjectionView>(
                XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW);
            projViews[eye].pose = impl_->views[eye].pose;
            projViews[eye].fov = impl_->views[eye].fov;
            projViews[eye].subImage.swapchain = impl_->isMultiview ? impl_->swapchains[0] : impl_->swapchains[eye];
            projViews[eye].subImage.imageRect = {{0, 0},
                {static_cast<int32_t>(impl_->swapchainWidth), static_cast<int32_t>(impl_->swapchainHeight)}};
            projViews[eye].subImage.imageArrayIndex = impl_->isMultiview ? eye : 0u;
        }
        projLayer.space = impl_->stageSpace;
        projLayer.viewCount = 2;
        projLayer.views = projViews.data();
        layerPtr = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projLayer);
    }

    auto endInfo = MakeXr<XrFrameEndInfo>(XR_TYPE_FRAME_END_INFO);
    endInfo.displayTime = impl_->frameState.predictedDisplayTime;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    endInfo.layerCount = submitLayer ? 1u : 0u;
    endInfo.layers = submitLayer ? &layerPtr : nullptr;

    CheckXr(impl_->instance, xrEndFrame(impl_->session, &endInfo), "xrEndFrame");
    impl_->frameBegun = false;
}

bool XrEngine::ApplyRefreshRate(float hz) {
    if (!impl_) {
        return false;
    }
    impl_->desiredRefreshRateHz = hz;
    impl_->hasDesiredRefreshRate = true;
    if (impl_->session == XR_NULL_HANDLE || !caps_.extRefreshRate || !impl_->pfnRequestRefreshRate) {
        return false;
    }

    float targetHz = hz;
    if (caps_.supportedRefreshRateCount > 0) {
        float best = caps_.supportedRefreshRates[0];
        float bestDiff = std::fabs(best - hz);
        for (uint32_t i = 1; i < caps_.supportedRefreshRateCount; ++i) {
            const float diff = std::fabs(caps_.supportedRefreshRates[i] - hz);
            if (diff < bestDiff) {
                best = caps_.supportedRefreshRates[i];
                bestDiff = diff;
            }
        }
        targetHz = best;
    }

    if (!CheckXr(impl_->instance, impl_->pfnRequestRefreshRate(impl_->session, targetHz),
                 "xrRequestDisplayRefreshRateFB")) {
        return false;
    }
    caps_.currentRefreshRate = targetHz;
    HPP_LOGI("Requested display refresh rate: %.1f Hz", targetHz);
    return true;
}

bool XrEngine::ApplyFoveation(FoveationMode mode) {
    if (!impl_) {
        return false;
    }
    impl_->desiredFoveation = mode;
    impl_->hasDesiredFoveation = true;
    if (impl_->session == XR_NULL_HANDLE) {
        return false;
    }
    return impl_->ApplyFoveationToSwapchains(mode, caps_);
}

bool XrEngine::ApplyPerformanceLevels(PerfLevel cpu, PerfLevel gpu) {
    if (!impl_) {
        return false;
    }
    impl_->desiredCpuLevel = cpu;
    impl_->desiredGpuLevel = gpu;
    impl_->hasDesiredPerfLevels = true;
    if (impl_->session == XR_NULL_HANDLE || !caps_.extPerfSettings || !impl_->pfnSetPerfLevel) {
        return false;
    }
    const bool okCpu = CheckXr(impl_->instance,
                               impl_->pfnSetPerfLevel(impl_->session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, ToXrPerfLevel(cpu)),
                               "xrPerfSettingsSetPerformanceLevelEXT(CPU)");
    const bool okGpu = CheckXr(impl_->instance,
                               impl_->pfnSetPerfLevel(impl_->session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, ToXrPerfLevel(gpu)),
                               "xrPerfSettingsSetPerformanceLevelEXT(GPU)");
    return okCpu && okGpu;
}

bool XrEngine::ApplyColorSpace(ColorSpaceMode mode) {
    if (!impl_) {
        return false;
    }
    impl_->desiredColorSpace = mode;
    impl_->hasDesiredColorSpace = true;
    if (impl_->session == XR_NULL_HANDLE || !caps_.extColorSpace || !impl_->pfnSetColorSpace) {
        return false;
    }

    const XrColorSpaceFB target = (mode == ColorSpaceMode::Rec709)
        ? XR_COLOR_SPACE_REC709_FB
        : XR_COLOR_SPACE_QUEST_FB;

    if (impl_->pfnEnumColorSpaces) {
        uint32_t count = 0;
        if (XR_SUCCEEDED(impl_->pfnEnumColorSpaces(impl_->session, 0, &count, nullptr)) && count > 0) {
            std::vector<XrColorSpaceFB> supported(count);
            if (XR_SUCCEEDED(impl_->pfnEnumColorSpaces(impl_->session, count, &count, supported.data()))) {
                if (std::find(supported.begin(), supported.end(), target) == supported.end()) {
                    HPP_LOGW("Requested color space %d not in supported list", static_cast<int>(target));
                    return false;
                }
            }
        }
    }

    return CheckXr(impl_->instance, impl_->pfnSetColorSpace(impl_->session, target), "xrSetColorSpaceFB");
}

bool XrEngine::RecreateSwapchains(float resolutionScale) {
    if (!impl_ || impl_->session == XR_NULL_HANDLE) {
        return false;
    }
    glFinish();
    return impl_->CreateSwapchains(resolutionScale, caps_);
}

void XrEngine::ApplyHaptic(const HapticPulse& pulse) {
    if (!impl_ || impl_->session == XR_NULL_HANDLE || impl_->hapticAction == XR_NULL_HANDLE) {
        return;
    }
    if (impl_->sessionState != XR_SESSION_STATE_FOCUSED) {
        return;
    }

    auto vibration = MakeXr<XrHapticVibration>(XR_TYPE_HAPTIC_VIBRATION);
    vibration.duration = static_cast<XrDuration>(std::max(0.001f, pulse.durationSec) * 1.0e9f);
    vibration.frequency = (pulse.frequencyHz > 0.0f) ? pulse.frequencyHz : XR_FREQUENCY_UNSPECIFIED;
    vibration.amplitude = Clamp(pulse.amplitude, 0.0f, 1.0f);

    auto hapticInfo = MakeXr<XrHapticActionInfo>(XR_TYPE_HAPTIC_ACTION_INFO);
    hapticInfo.action = impl_->hapticAction;
    hapticInfo.subactionPath = impl_->handSubactionPaths[(pulse.hand == Hand::Left) ? 0 : 1];

    xrApplyHapticFeedback(impl_->session, &hapticInfo,
                          reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
}

void XrEngine::QueryThermalState(float& outHeadroom, bool& outWarning) const {
    if (!impl_) {
        outHeadroom = 1.0f;
        outWarning = false;
        return;
    }

    outHeadroom = impl_->cachedThermalHeadroom;
    outWarning = impl_->cachedThermalWarning;

    if (caps_.extThermalQuery && impl_->pfnThermalGetTrend &&
        impl_->session != XR_NULL_HANDLE) {
        const std::array<XrPerfSettingsDomainEXT, 2> domains{
            XR_PERF_SETTINGS_DOMAIN_CPU_EXT,
            XR_PERF_SETTINGS_DOMAIN_GPU_EXT
        };
        float minHeadroom = 1.0f;
        bool hasHeadroom = false;
        bool anyWarning = false;

        for (XrPerfSettingsDomainEXT dom : domains) {
            XrPerfSettingsNotificationLevelEXT level = XR_PERF_SETTINGS_NOTIF_LEVEL_NORMAL_EXT;
            float headroom = 0.0f;
            float slope = 0.0f;
            if (XR_SUCCEEDED(impl_->pfnThermalGetTrend(impl_->session, dom,
                                                       &level, &headroom, &slope))) {
                if (level >= XR_PERF_SETTINGS_NOTIF_LEVEL_WARNING_EXT) {
                    anyWarning = true;
                }
                if (std::isfinite(headroom)) {
                    minHeadroom = hasHeadroom ? std::min(minHeadroom, Clamp(headroom, 0.0f, 1.0f))
                                              : Clamp(headroom, 0.0f, 1.0f);
                    hasHeadroom = true;
                }
            }
        }

        if (hasHeadroom) {
            outHeadroom = minHeadroom;
        }
        if (anyWarning) {
            outWarning = true;
        }
    }
}

} // namespace hpp
