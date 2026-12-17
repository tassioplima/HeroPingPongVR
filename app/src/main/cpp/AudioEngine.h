#pragma once
#include "CoreTypes.h"

namespace hpp {

class AudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool Initialize();
    void Shutdown();
    void SetPaused(bool paused);

    void UpdateMixSettings(
        float masterVolume,
        float sfxVolume,
        bool mute,
        float musicVolume = 0.55f,
        bool musicEnabled = true);

    void UpdateMusicContext(
        bool inMenu,
        uint16_t rallyCount,
        bool matchPoint,
        float lastShotKmh);

    bool EnqueueTrigger(const AudioTrigger& trigger); // Lock-free SPSC para audio callback

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace hpp
