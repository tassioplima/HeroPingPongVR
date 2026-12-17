#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android_native_app_glue.h>

#include <algorithm>
#include <chrono>
#include <cstdint>

#include "AudioEngine.h"
#include "CoreTypes.h"
#include "GameLogic.h"
#include "Haptics.h"
#include "Renderer.h"
#include "Settings.h"
#include "VrUi.h"
#include "XrEngine.h"

namespace {

constexpr const char* kLogTag = "HeroPingPongMain";

#define HPP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, kLogTag, __VA_ARGS__)
#define HPP_LOGW(...) __android_log_print(ANDROID_LOG_WARN, kLogTag, __VA_ARGS__)
#define HPP_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, kLogTag, __VA_ARGS__)

struct AppState {
    bool resumed = false;
    bool windowReady = false;
    bool destroyRequested = false;
    hpp::AudioEngine* audio = nullptr;
};

void OnAppCmd(struct android_app* app, int32_t cmd) {
    if (!app || !app->userData) {
        return;
    }
    auto* state = static_cast<AppState*>(app->userData);
    switch (cmd) {
        case APP_CMD_RESUME:
            state->resumed = true;
            if (state->audio) {
                state->audio->SetPaused(false);
            }
            HPP_LOGI("Lifecycle: APP_CMD_RESUME");
            break;

        case APP_CMD_PAUSE:
            state->resumed = false;
            if (state->audio) {
                state->audio->SetPaused(true);
            }
            HPP_LOGI("Lifecycle: APP_CMD_PAUSE");
            break;

        case APP_CMD_INIT_WINDOW:
            state->windowReady = (app->window != nullptr);
            HPP_LOGI("Lifecycle: APP_CMD_INIT_WINDOW (ready=%d)", state->windowReady ? 1 : 0);
            break;

        case APP_CMD_TERM_WINDOW:
            state->windowReady = false;
            HPP_LOGI("Lifecycle: APP_CMD_TERM_WINDOW");
            break;

        case APP_CMD_DESTROY:
            state->destroyRequested = true;
            HPP_LOGI("Lifecycle: APP_CMD_DESTROY");
            break;

        default:
            break;
    }
}

inline float UpdateEma(float currentEma, float sample, bool& hasSample, float alpha) {
    if (!hasSample) {
        hasSample = true;
        return sample;
    }
    return currentEma * (1.0f - alpha) + sample * alpha;
}

} // namespace

void android_main(struct android_app* app) {
    if (!app) {
        return;
    }

    AppState appState{};
    app->userData = &appState;
    app->onAppCmd = OnAppCmd;

    const char* internalDataPath =
        (app->activity && app->activity->internalDataPath)
            ? app->activity->internalDataPath
            : nullptr;

    hpp::GameSettings settings{};
    hpp::SettingsStore::Load(internalDataPath, settings);

    hpp::XrEngine xr;
    if (!xr.Initialize(app, settings)) {
        HPP_LOGE("Failed to initialize XrEngine");
        xr.Shutdown();
        return;
    }

    hpp::Renderer renderer;
    if (!renderer.Initialize(xr.GetCapabilities())) {
        HPP_LOGE("Failed to initialize Renderer");
        renderer.Shutdown();
        xr.Shutdown();
        return;
    }

    hpp::GameLogic gameLogic;
    gameLogic.Initialize(settings);

    hpp::AudioEngine audio;
    if (audio.Initialize()) {
        appState.audio = &audio;
        audio.SetPaused(!appState.resumed);
    } else {
        HPP_LOGW("AudioEngine initialization failed; continuing without audio");
    }

    hpp::VrUi vrUi;
    vrUi.Initialize();

    // Aplicar configuracoes iniciais nos subsistemas (extensoes Quest ja aplicadas em XrEngine::Initialize + READY)
    audio.UpdateMixSettings(
        settings.masterVolume,
        settings.sfxVolume,
        settings.muteAudio,
        settings.musicVolume,
        settings.musicEnabled);

    hpp::FrameInput frameInput{};
    hpp::FrameRenderTarget renderTarget{};
    hpp::SceneRenderState sceneState{};
    hpp::MatchState matchState{};
    hpp::TelemetrySnapshot telemetry{};
    hpp::UiRenderList uiList{};
    hpp::UiActions uiActions{};
    hpp::GameStepOutput stepOut{};

    sceneState.visualPreset = settings.visualPreset;
    sceneState.tableHeight = settings.tableHeight;
    sceneState.opponent = settings.opponent;

    using Clock = std::chrono::steady_clock;
    auto prevFrameTimestamp = Clock::now();
    bool hasFrameSample = false;
    bool hasPhysicsSample = false;
    bool hasRenderSample = false;
    float emaFrameMs = 11.11f;
    float emaPhysicsMs = 0.0f;
    float emaRenderMs = 0.0f;
    constexpr float kEmaAlpha = 0.10f;
    constexpr float kThermalQueryIntervalSec = 1.0f;
    float thermalQueryAccumSec = kThermalQueryIntervalSec;

    while (!app->destroyRequested && !appState.destroyRequested) {
        int pollTimeoutMs = (appState.resumed || xr.IsSessionRunning()) ? 0 : 100;
        int events = 0;
        struct android_poll_source* source = nullptr;
        while (true) {
            const int ident = ALooper_pollOnce(
                pollTimeoutMs, nullptr, &events, reinterpret_cast<void**>(&source));
            if (ident < 0) {
                break;
            }
            if (source) {
                source->process(app, source);
            }
            if (app->destroyRequested || appState.destroyRequested) {
                break;
            }
            pollTimeoutMs = 0;
        }

        if (app->destroyRequested || appState.destroyRequested) {
            break;
        }

        bool shouldRender = false;
        bool exitRequested = false;
        xr.PollEvents(shouldRender, exitRequested);
        if (exitRequested) {
            if (app->activity) {
                ANativeActivity_finish(app->activity);
            }
            break;
        }

        if (xr.IsSessionRunning() &&
            xr.BeginFrame(frameInput, renderTarget, settings.msaaSamples, shouldRender)) {
            const auto frameNow = Clock::now();
            const float rawFrameMs = std::chrono::duration<float, std::milli>(
                frameNow - prevFrameTimestamp).count();
            prevFrameTimestamp = frameNow;
            if (rawFrameMs > 0.1f && rawFrameMs < 250.0f) {
                emaFrameMs = UpdateEma(emaFrameMs, rawFrameMs, hasFrameSample, kEmaAlpha);
            }
            telemetry.frameTimeMs = emaFrameMs;
            telemetry.fps = (emaFrameMs > 0.01f) ? (1000.0f / emaFrameMs) : 0.0f;
            thermalQueryAccumSec += std::max(0.0f, frameInput.deltaTimeSec);
            if (thermalQueryAccumSec >= kThermalQueryIntervalSec) {
                thermalQueryAccumSec -= kThermalQueryIntervalSec;
                if (thermalQueryAccumSec >= kThermalQueryIntervalSec) {
                    thermalQueryAccumSec = 0.0f;
                }
                xr.QueryThermalState(telemetry.thermalHeadroom, telemetry.thermalWarning);
            }

            uiActions = hpp::UiActions{};

            if (shouldRender) {
                if (frameInput.recenterRequested) {
                    gameLogic.RecenterTable(
                        frameInput.hmdPos, frameInput.hmdRot, settings.tableHeight);
                }

                // 1. Atualizar UI diegetica 3D e processar acoes imediatas
                vrUi.UpdateAndBuild(
                    frameInput,
                    xr.GetCapabilities(),
                    sceneState.tableTransform,
                    matchState,
                    telemetry,
                    settings,
                    uiList,
                    uiActions);

                if (uiActions.refreshRateChanged) {
                    xr.ApplyRefreshRate(settings.refreshRateHz);
                }
                if (uiActions.foveationChanged) {
                    xr.ApplyFoveation(settings.foveation);
                }
                if (uiActions.perfLevelChanged) {
                    xr.ApplyPerformanceLevels(settings.cpuLevel, settings.gpuLevel);
                }
                if (uiActions.colorSpaceChanged) {
                    xr.ApplyColorSpace(settings.colorSpace);
                }
                if (uiActions.recenterTableRequested) {
                    gameLogic.RecenterTable(
                        frameInput.hmdPos, frameInput.hmdRot, settings.tableHeight);
                }
                if (uiActions.resetMatchRequested || uiActions.modeOrOpponentChanged) {
                    gameLogic.ResetMatch(settings);
                }
                if (uiActions.replayRequested) {
                    gameLogic.StartInstantReplay();
                }
                if (uiActions.settingsDirtyToSave) {
                    audio.UpdateMixSettings(
                        settings.masterVolume,
                        settings.sfxVolume,
                        settings.muteAudio,
                        settings.musicVolume,
                        settings.musicEnabled);
                    hpp::SettingsStore::Save(internalDataPath, settings);
                }
                if (uiActions.emitHoverFeedback) {
                    hpp::AudioTrigger hoverAudio{};
                    hoverAudio.cue = hpp::AudioCueType::UiHover;
                    hoverAudio.intensity = 0.65f;
                    hoverAudio.pan = 0.0f;
                    hoverAudio.distanceM = 1.0f;
                    audio.EnqueueTrigger(hoverAudio);

                    if (settings.hapticsEnabled) {
                        xr.ApplyHaptic(hpp::Haptics::BuildUiHoverPulse(uiActions.feedbackHand));
                    }
                }
                if (uiActions.emitClickFeedback) {
                    hpp::AudioTrigger clickAudio{};
                    clickAudio.cue = hpp::AudioCueType::UiClick;
                    clickAudio.intensity = 0.85f;
                    clickAudio.pan = 0.0f;
                    clickAudio.distanceM = 1.0f;
                    audio.EnqueueTrigger(clickAudio);

                    if (settings.hapticsEnabled) {
                        xr.ApplyHaptic(hpp::Haptics::BuildUiClickPulse(uiActions.feedbackHand));
                    }
                }

                // 2. Passo de fisica, IA e regras de jogo
                const bool uiBlocksGameplay = vrUi.IsMenuOpen() || !frameInput.sessionFocused;
                const auto physStart = Clock::now();
                gameLogic.Update(
                    frameInput,
                    settings,
                    uiBlocksGameplay,
                    sceneState,
                    matchState,
                    stepOut);
                const auto physEnd = Clock::now();
                const float rawPhysMs = std::chrono::duration<float, std::milli>(
                    physEnd - physStart).count();
                emaPhysicsMs = UpdateEma(emaPhysicsMs, rawPhysMs, hasPhysicsSample, kEmaAlpha);
                telemetry.physicsTimeMs = emaPhysicsMs;

                bool newCareerRecord = false;
                if (matchState.topSpeedKmh > settings.bestTopSpeedKmh + 0.5f) {
                    settings.bestTopSpeedKmh = std::min(matchState.topSpeedKmh, 350.0f);
                    newCareerRecord = true;
                }
                const uint16_t cappedRally = std::min<uint16_t>(matchState.bestRally, 9999);
                if (cappedRally > settings.bestRallyEver) {
                    settings.bestRallyEver = cappedRally;
                    newCareerRecord = true;
                }
                if (matchState.mode == hpp::GameMode::TargetSmash) {
                    const uint32_t cappedWave = std::min<uint32_t>(matchState.currentTargetWave, 999u);
                    if (cappedWave > settings.bestTargetWave) {
                        settings.bestTargetWave = cappedWave;
                        newCareerRecord = true;
                    }
                }
                if (newCareerRecord) {
                    hpp::SettingsStore::Save(internalDataPath, settings);
                }

                for (uint32_t i = 0; i < stepOut.audioTriggerCount; ++i) {
                    audio.EnqueueTrigger(stepOut.audioTriggers[i]);
                }
                audio.UpdateMusicContext(
                    vrUi.IsMenuOpen(),
                    matchState.currentRally,
                    sceneState.matchPointDrama,
                    matchState.lastShotKmh);
                if (settings.hapticsEnabled) {
                    for (uint32_t i = 0; i < stepOut.hapticPulseCount; ++i) {
                        xr.ApplyHaptic(stepOut.hapticPulses[i]);
                    }
                }

                // 3. Sincronizar preset visual e telemetria do ultimo golpe
                sceneState.visualPreset = settings.visualPreset;
                telemetry.lastShotKmh = matchState.lastShotKmh;
                telemetry.lastShotRpm = matchState.lastShotRpm;
                telemetry.lastSpinClass = matchState.lastSpinClass;
                telemetry.currentRally = matchState.currentRally;
                telemetry.bestRally = matchState.bestRally;

                // 4. Renderizar cena + UI 3D
                const auto renderStart = Clock::now();
                renderer.RenderFrame(renderTarget, sceneState, vrUi.GetFontAtlas(), uiList);
                const auto renderEnd = Clock::now();
                const float rawRenderMs = std::chrono::duration<float, std::milli>(
                    renderEnd - renderStart).count();
                emaRenderMs = UpdateEma(emaRenderMs, rawRenderMs, hasRenderSample, kEmaAlpha);
                telemetry.renderTimeMs = emaRenderMs;
            }

            xr.EndFrame(shouldRender);

            // Apos EndFrame, recriar swapchains se a escala de resolucao foi alterada
            if (uiActions.swapchainRecreateRequested) {
                xr.RecreateSwapchains(settings.resolutionScale);
            }
        }
    }

    appState.audio = nullptr;
    renderer.Shutdown();
    audio.Shutdown();
    xr.Shutdown();
}
