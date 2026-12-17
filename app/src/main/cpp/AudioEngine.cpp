#include "AudioEngine.h"
#include "AdaptiveMusicSynth.h"

#include <aaudio/AAudio.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>

namespace hpp {

namespace {

constexpr int32_t kRequestedSampleRate = 48000;
constexpr int32_t kChannelCount = 2;
constexpr uint32_t kQueueCapacity = 128; // Potência de 2 para fila SPSC lock-free
constexpr uint32_t kQueueMask = kQueueCapacity - 1;
constexpr uint32_t kMaxVoices = 16;
constexpr float kTwoPi = 2.0f * kPi;

inline float SafeFinite(float v, float fallback) {
    return std::isfinite(v) ? v : fallback;
}

inline uint32_t Xorshift32(uint32_t& state) {
    uint32_t x = state;
    if (x == 0) x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

inline float NextWhiteNoise(uint32_t& state) {
    // [-1.0, +1.0] uniforme
    const uint32_t u = Xorshift32(state);
    return (static_cast<float>(u >> 8) * (1.0f / 8388608.0f)) - 1.0f;
}

struct Voice {
    static constexpr uint32_t kMaxPartials = 4;

    bool active = false;
    AudioCueType cue = AudioCueType::PaddleHit;
    uint64_t ageSamples = 0;
    uint32_t sampleIndex = 0;
    uint32_t totalSamples = 0;

    float gainL = 0.0f;
    float gainR = 0.0f;
    uint32_t rngState = 0x9E3779B9u;

    // 4 parciais / notas com atraso e decaimento exponencial recursivo
    float phase[kMaxPartials]{};
    float phaseInc[kMaxPartials]{};
    float amp[kMaxPartials]{};
    float env[kMaxPartials]{};
    float decay[kMaxPartials]{};
    uint32_t delaySamples[kMaxPartials]{};
    uint32_t attackSamples[kMaxPartials]{};

    // Pitch sweep no parcial 0 (usado em SmashImpact, FloorBounce, Heartbeat)
    bool usePitchSweep0 = false;
    uint32_t sweepSamples = 1;
    float sweepStartInc = 0.0f;
    float sweepEndInc = 0.0f;

    bool useSubSaturate0 = false;
    bool useTriangleMix = false;

    // Ruído filtrado (Biquad Bandpass Transposed Direct Form II)
    float noiseAmp = 0.0f;
    float noiseEnv = 0.0f;
    float noiseDecay = 0.0f;
    uint32_t noiseAttackSamples = 1;
    float bqB0 = 0.0f;
    float bqB1 = 0.0f;
    float bqB2 = 0.0f;
    float bqA1 = 0.0f;
    float bqA2 = 0.0f;
    float bqZ1 = 0.0f;
    float bqZ2 = 0.0f;

    // Síntese dedicada para HeroSparkFire (faíscas 0..150 ms + ignição whoosh-fwoom 0..420 ms)
    bool useHeroSparkFire = false;
    float voiceSampleRate = 48000.0f;
    uint32_t sparkEndSamples = 0;
    float sparkNoiseAmp = 0.0f;
    float sparkNoiseEnv = 0.0f;
    float sparkNoiseDecay = 0.0f;
    dsp::SvfFilter sparkHpFilter{};

    float flameNoiseAmp = 0.0f;
    uint32_t flameAttackSamples = 1;
    uint32_t flamePeakSamples = 1;
    float flameCrackleSmooth = 1.0f;
    dsp::SvfFilter flameBpFilter{};

    // Síntese dedicada para SpinWhir (raspar da borracha 0..95 ms + zumbido aerodinâmico 0..640 ms)
    bool useSpinWhir = false;
    uint32_t spinZipSamples = 1;
    uint32_t spinZipAttackSamples = 1;
    float spinZipAmp = 0.0f;
    float spinZipPitchVar = 1.0f;
    dsp::SvfFilter spinZipBpFilter{};

    float spinF0Start = 320.0f;
    float spinF0End = 270.0f;
    float spinNormVal = 0.5f;
    float spinPhase0 = 0.0f;
    float spinPhase1 = 0.0f;
    float spinLfoPhase = 0.0f;
    float spinLfoInc = 0.0f;
    float spinToneAmp = 0.0f;
    float spinVortexAmp = 0.0f;
    float spinVortexFcStart = 900.0f;
    float spinVortexFcEnd = 720.0f;
    uint32_t spinWhirAttackSamples = 1;
    dsp::SvfFilter spinVortexBpFilter{};
};

void ResetVoice(Voice& v) {
    v.active = false;
    v.ageSamples = 0;
    v.sampleIndex = 0;
    v.totalSamples = 0;
    v.gainL = 0.0f;
    v.gainR = 0.0f;
    for (uint32_t i = 0; i < Voice::kMaxPartials; ++i) {
        v.phase[i] = 0.0f;
        v.phaseInc[i] = 0.0f;
        v.amp[i] = 0.0f;
        v.env[i] = 0.0f;
        v.decay[i] = 0.0f;
        v.delaySamples[i] = 0;
        v.attackSamples[i] = 1;
    }
    v.usePitchSweep0 = false;
    v.sweepSamples = 1;
    v.sweepStartInc = 0.0f;
    v.sweepEndInc = 0.0f;
    v.useSubSaturate0 = false;
    v.useTriangleMix = false;
    v.noiseAmp = 0.0f;
    v.noiseEnv = 0.0f;
    v.noiseDecay = 0.0f;
    v.noiseAttackSamples = 1;
    v.bqB0 = v.bqB1 = v.bqB2 = v.bqA1 = v.bqA2 = 0.0f;
    v.bqZ1 = v.bqZ2 = 0.0f;
    v.useHeroSparkFire = false;
    v.voiceSampleRate = 48000.0f;
    v.sparkEndSamples = 0;
    v.sparkNoiseAmp = 0.0f;
    v.sparkNoiseEnv = 0.0f;
    v.sparkNoiseDecay = 0.0f;
    v.sparkHpFilter.Reset();
    v.flameNoiseAmp = 0.0f;
    v.flameAttackSamples = 1;
    v.flamePeakSamples = 1;
    v.flameCrackleSmooth = 1.0f;
    v.flameBpFilter.Reset();
    v.useSpinWhir = false;
    v.spinZipSamples = 1;
    v.spinZipAttackSamples = 1;
    v.spinZipAmp = 0.0f;
    v.spinZipPitchVar = 1.0f;
    v.spinZipBpFilter.Reset();
    v.spinF0Start = 320.0f;
    v.spinF0End = 270.0f;
    v.spinNormVal = 0.5f;
    v.spinPhase0 = 0.0f;
    v.spinPhase1 = 0.0f;
    v.spinLfoPhase = 0.0f;
    v.spinLfoInc = 0.0f;
    v.spinToneAmp = 0.0f;
    v.spinVortexAmp = 0.0f;
    v.spinVortexFcStart = 900.0f;
    v.spinVortexFcEnd = 720.0f;
    v.spinWhirAttackSamples = 1;
    v.spinVortexBpFilter.Reset();
}

inline float DecayFromTau(float tauSec, float sr) {
    if (tauSec <= 1e-5f) return 0.0f;
    return std::exp(-1.0f / (tauSec * sr));
}

inline uint32_t MsToSamples(float ms, float sr) {
    return std::max<uint32_t>(1u, static_cast<uint32_t>(std::round(ms * 0.001f * sr)));
}

void ConfigureBandpass(Voice& v, float centerHz, float q, float sr) {
    const float fc = Clamp(centerHz, 40.0f, 0.45f * sr);
    const float safeQ = std::max(0.4f, q);
    const float omega = kTwoPi * fc / sr;
    const float sinW = std::sin(omega);
    const float cosW = std::cos(omega);
    const float alpha = sinW / (2.0f * safeQ);
    const float invA0 = 1.0f / (1.0f + alpha);

    v.bqB0 = alpha * invA0;
    v.bqB1 = 0.0f;
    v.bqB2 = -alpha * invA0;
    v.bqA1 = (-2.0f * cosW) * invA0;
    v.bqA2 = (1.0f - alpha) * invA0;
    v.bqZ1 = 0.0f;
    v.bqZ2 = 0.0f;
}

void SetPartial(Voice& v, uint32_t idx, float freqHz, float amplitude,
                float tauSec, float delayMs, float attackMs, float sr) {
    if (idx >= Voice::kMaxPartials) return;
    const float f = Clamp(freqHz, 20.0f, 0.45f * sr);
    v.phase[idx] = 0.0f;
    v.phaseInc[idx] = kTwoPi * f / sr;
    v.amp[idx] = amplitude;
    v.env[idx] = 1.0f;
    v.decay[idx] = DecayFromTau(tauSec, sr);
    v.delaySamples[idx] = (delayMs > 0.0f) ? MsToSamples(delayMs, sr) : 0u;
    v.attackSamples[idx] = MsToSamples(attackMs, sr);
}

void TriggerVoice(Voice& v, const AudioTrigger& t, float sr, uint32_t seed) {
    ResetVoice(v);
    v.active = true;
    v.cue = t.cue;
    v.voiceSampleRate = std::max(8000.0f, sr);
    v.rngState = seed ^ (static_cast<uint32_t>(t.cue) * 2654435761u);
    if (v.rngState == 0) v.rngState = 0x13579BDFu;

    const float intensity = Clamp(SafeFinite(t.intensity, 0.5f), 0.0f, 1.0f);
    const float spinNorm = Clamp(SafeFinite(t.spinNorm, 0.0f), 0.0f, 1.0f);
    const float pan = Clamp(SafeFinite(t.pan, 0.0f), -1.0f, 1.0f);
    const float distM = std::max(0.15f, SafeFinite(t.distanceM, 1.0f));
    const float sweetSpot = Clamp(SafeFinite(t.sweetSpot, 1.0f), 0.0f, 1.0f);
    const float edgeFactor = 1.0f - sweetSpot;

    // Constant-power panning: [-1..+1] -> [0..pi/2]
    const float panTheta = (pan + 1.0f) * (0.25f * kPi);
    const float panL = std::cos(panTheta);
    const float panR = std::sin(panTheta);

    // Atenuação espacial realista (suave para HUD / cues musicais)
    float distAtten = 1.0f;
    switch (t.cue) {
        case AudioCueType::PaddleHit:
        case AudioCueType::TableBounce:
        case AudioCueType::NetClip:
        case AudioCueType::FloorBounce:
        case AudioCueType::SmashImpact:
        case AudioCueType::GlassShatter:
        case AudioCueType::HeroSparkFire:
        case AudioCueType::SpinWhir: {
            constexpr float kRefDist = 0.85f;
            distAtten = Clamp(kRefDist / (kRefDist + 0.55f * std::max(0.0f, distM - kRefDist)),
                              0.15f, 1.0f);
            break;
        }
        default:
            distAtten = 1.0f;
            break;
    }

    // Micro-variação orgânica (+/- 3.5%) para rallies contínuos não soarem mecânicos
    const float pitchVar = 1.0f + 0.035f * NextWhiteNoise(v.rngState);

    float cueGain = 1.0f;

    switch (t.cue) {
        case AudioCueType::PaddleHit: {
            cueGain = (0.25f + 0.75f * intensity) * (1.0f - 0.14f * edgeFactor);
            // Transiente oco da bola ABS (~1.9–2.6 kHz no sweet spot; mais escuro/atenuado na borda)
            SetPartial(v, 0,
                       (1950.0f + 220.0f * intensity) * (1.0f - 0.24f * edgeFactor) * pitchVar,
                       0.36f * (1.0f - 0.55f * edgeFactor),
                       0.011f * (1.0f - 0.35f * edgeFactor), 0.0f, 0.4f, sr);
            SetPartial(v, 1,
                       (2480.0f + 160.0f * intensity) * (1.0f - 0.26f * edgeFactor) * pitchVar,
                       0.24f * (1.0f - 0.65f * edgeFactor),
                       0.008f * (1.0f - 0.35f * edgeFactor), 0.0f, 0.4f, sr);
            // Ressonância da madeira (limpa no centro; thud mais grave e abafado na borda)
            SetPartial(v, 2,
                       (540.0f + 90.0f * intensity - 230.0f * edgeFactor) * pitchVar,
                       0.30f + 0.18f * edgeFactor,
                       0.022f + 0.008f * edgeFactor, 0.0f, 0.6f + 0.8f * edgeFactor, sr);
            SetPartial(v, 3,
                       (760.0f + 60.0f * intensity - 290.0f * edgeFactor) * pitchVar,
                       0.20f * (1.0f - 0.35f * edgeFactor),
                       0.016f, 0.0f, 0.6f + 0.6f * edgeFactor, sr);
            // Ruído filtrado de atrito da borracha proporcional ao spinNorm (mais abafado na borda)
            ConfigureBandpass(v, (3200.0f + 1600.0f * spinNorm) - 1400.0f * edgeFactor, 1.6f, sr);
            v.noiseAmp = (0.08f + 0.58f * spinNorm) * (0.4f + 0.6f * intensity) * (1.0f - 0.35f * edgeFactor);
            v.noiseEnv = 1.0f;
            v.noiseDecay = DecayFromTau(0.015f + 0.020f * spinNorm, sr);
            v.noiseAttackSamples = MsToSamples(2.5f, sr);
            v.totalSamples = MsToSamples(110.0f, sr);
            break;
        }

        case AudioCueType::TableBounce: {
            cueGain = 0.20f + 0.75f * intensity;
            // "Toc" seco e característico de MDF (~950 Hz + ~2.3 kHz, decaimento rápido ~22 ms)
            SetPartial(v, 0, 950.0f * pitchVar, 0.42f, 0.012f, 0.0f, 0.3f, sr);
            SetPartial(v, 1, 2300.0f * pitchVar, 0.32f, 0.008f, 0.0f, 0.3f, sr);
            SetPartial(v, 2, 480.0f * pitchVar, 0.14f, 0.014f, 0.0f, 0.4f, sr);
            ConfigureBandpass(v, 2100.0f, 1.8f, sr);
            v.noiseAmp = 0.18f;
            v.noiseEnv = 1.0f;
            v.noiseDecay = DecayFromTau(0.005f, sr);
            v.noiseAttackSamples = MsToSamples(0.3f, sr);
            v.totalSamples = MsToSamples(65.0f, sr);
            break;
        }

        case AudioCueType::NetClip: {
            cueGain = 0.25f + 0.70f * intensity;
            // Ruído suave abafado em banda média-baixa (~320 Hz)
            ConfigureBandpass(v, 320.0f, 2.0f, sr);
            v.noiseAmp = 0.75f;
            v.noiseEnv = 1.0f;
            v.noiseDecay = DecayFromTau(0.028f, sr);
            v.noiseAttackSamples = MsToSamples(2.0f, sr);
            SetPartial(v, 0, 295.0f * pitchVar, 0.18f, 0.018f, 0.0f, 1.5f, sr);
            v.totalSamples = MsToSamples(120.0f, sr);
            break;
        }

        case AudioCueType::FloorBounce: {
            cueGain = 0.22f + 0.70f * intensity;
            // Batida mais grave e abafada no piso de madeira do ginásio (~280 Hz + ~700 Hz)
            SetPartial(v, 0, 280.0f, 0.48f, 0.032f, 0.0f, 1.0f, sr);
            v.usePitchSweep0 = true;
            v.sweepSamples = MsToSamples(45.0f, sr);
            v.sweepStartInc = kTwoPi * 280.0f / sr;
            v.sweepEndInc = kTwoPi * 205.0f / sr;
            SetPartial(v, 1, 700.0f * pitchVar, 0.24f, 0.016f, 0.0f, 0.8f, sr);
            ConfigureBandpass(v, 420.0f, 1.2f, sr);
            v.noiseAmp = 0.26f;
            v.noiseEnv = 1.0f;
            v.noiseDecay = DecayFromTau(0.018f, sr);
            v.noiseAttackSamples = MsToSamples(1.0f, sr);
            v.totalSamples = MsToSamples(140.0f, sr);
            break;
        }

        case AudioCueType::SmashImpact: {
            cueGain = 0.55f + 0.45f * intensity;
            // Impacto dramático estilo Ping Pong the Animation:
            // Punch sub-bass 90->42 Hz + crack agudo
            SetPartial(v, 0, 90.0f, 0.72f, 0.085f, 0.0f, 1.2f, sr);
            v.usePitchSweep0 = true;
            v.useSubSaturate0 = true;
            v.sweepSamples = MsToSamples(130.0f, sr);
            v.sweepStartInc = kTwoPi * 90.0f / sr;
            v.sweepEndInc = kTwoPi * 42.0f / sr;

            SetPartial(v, 1, 660.0f * pitchVar, 0.34f, 0.026f, 0.0f, 0.4f, sr);
            SetPartial(v, 2, 2550.0f * pitchVar, 0.40f, 0.010f, 0.0f, 0.3f, sr);
            SetPartial(v, 3, 4100.0f * pitchVar, 0.26f, 0.007f, 0.0f, 0.3f, sr);

            ConfigureBandpass(v, 3800.0f, 1.1f, sr);
            v.noiseAmp = 0.55f * (0.5f + 0.5f * spinNorm);
            v.noiseEnv = 1.0f;
            v.noiseDecay = DecayFromTau(0.018f, sr);
            v.noiseAttackSamples = MsToSamples(0.4f, sr);
            v.totalSamples = MsToSamples(340.0f, sr);
            break;
        }

        case AudioCueType::Heartbeat: {
            cueGain = 0.45f + 0.45f * intensity;
            // Duplo pulso grave "lub-dub" (55 Hz) para tensão de match point
            SetPartial(v, 0, 55.0f, 0.65f, 0.075f, 0.0f, 8.0f, sr);
            v.usePitchSweep0 = true;
            v.sweepSamples = MsToSamples(70.0f, sr);
            v.sweepStartInc = kTwoPi * 62.0f / sr;
            v.sweepEndInc = kTwoPi * 48.0f / sr;
            SetPartial(v, 1, 110.0f, 0.16f, 0.045f, 0.0f, 8.0f, sr);

            SetPartial(v, 2, 52.0f, 0.55f, 0.065f, 190.0f, 6.0f, sr);
            SetPartial(v, 3, 104.0f, 0.13f, 0.040f, 190.0f, 6.0f, sr);
            v.totalSamples = MsToSamples(560.0f, sr);
            break;
        }

        case AudioCueType::PointWin: {
            cueGain = 0.35f + 0.45f * intensity;
            // Arpejo musical limpo C5 - E5 - G5 (+ shimmer)
            SetPartial(v, 0, 523.25f, 0.28f, 0.130f, 0.0f, 3.0f, sr);
            SetPartial(v, 1, 659.25f, 0.28f, 0.140f, 65.0f, 3.0f, sr);
            SetPartial(v, 2, 783.99f, 0.34f, 0.220f, 130.0f, 3.0f, sr);
            SetPartial(v, 3, 1567.98f, 0.09f, 0.140f, 130.0f, 4.0f, sr);
            v.totalSamples = MsToSamples(650.0f, sr);
            break;
        }

        case AudioCueType::PointLose: {
            cueGain = 0.35f + 0.40f * intensity;
            // Chime descendente suave E4 -> C4
            v.useTriangleMix = true;
            SetPartial(v, 0, 329.63f, 0.26f, 0.110f, 0.0f, 4.0f, sr);
            SetPartial(v, 1, 261.63f, 0.30f, 0.180f, 95.0f, 4.0f, sr);
            v.totalSamples = MsToSamples(520.0f, sr);
            break;
        }

        case AudioCueType::ServeLet: {
            cueGain = 0.35f + 0.40f * intensity;
            // Duplo sinal limpo de LET (A5)
            SetPartial(v, 0, 880.0f, 0.26f, 0.045f, 0.0f, 2.0f, sr);
            SetPartial(v, 1, 880.0f, 0.26f, 0.055f, 95.0f, 2.0f, sr);
            v.totalSamples = MsToSamples(280.0f, sr);
            break;
        }

        case AudioCueType::UiHover: {
            cueGain = 0.25f + 0.35f * intensity;
            SetPartial(v, 0, 1320.0f, 0.18f, 0.008f, 0.0f, 0.8f, sr);
            v.totalSamples = MsToSamples(32.0f, sr);
            break;
        }

        case AudioCueType::UiClick: {
            cueGain = 0.35f + 0.45f * intensity;
            SetPartial(v, 0, 880.0f, 0.22f, 0.016f, 0.0f, 0.8f, sr);
            SetPartial(v, 1, 1318.51f, 0.24f, 0.022f, 14.0f, 0.8f, sr);
            v.totalSamples = MsToSamples(85.0f, sr);
            break;
        }

        case AudioCueType::MatchVictory: {
            cueGain = 0.45f + 0.45f * intensity;
            // Fanfarra de vitória C5 - E5 - G5 - C6
            SetPartial(v, 0, 523.25f, 0.28f, 0.180f, 0.0f, 3.0f, sr);
            SetPartial(v, 1, 659.25f, 0.28f, 0.180f, 85.0f, 3.0f, sr);
            SetPartial(v, 2, 783.99f, 0.30f, 0.220f, 170.0f, 3.0f, sr);
            SetPartial(v, 3, 1046.50f, 0.38f, 0.360f, 260.0f, 4.0f, sr);
            v.totalSamples = MsToSamples(1250.0f, sr);
            break;
        }

        case AudioCueType::GlassShatter: {
            cueGain = 0.65f + 0.35f * intensity;
            // Transiente seco de impacto/estalo (~15 ms) + 4 parciais inarmonicos vitreos com micro-delays (0-45 ms)
            ConfigureBandpass(v, 5400.0f, 0.90f, sr);
            v.noiseAmp = 0.72f * (0.60f + 0.40f * intensity);
            v.noiseEnv = 1.0f;
            v.noiseDecay = DecayFromTau(0.008f, sr);
            v.noiseAttackSamples = MsToSamples(0.3f, sr);

            const float p0Var = 1.0f + 0.03f * NextWhiteNoise(v.rngState);
            const float p1Var = 1.0f + 0.03f * NextWhiteNoise(v.rngState);
            const float p2Var = 1.0f + 0.03f * NextWhiteNoise(v.rngState);
            const float p3Var = 1.0f + 0.03f * NextWhiteNoise(v.rngState);

            SetPartial(v, 0, 3400.0f * p0Var, 0.38f, 0.085f, 0.0f, 0.35f, sr);
            SetPartial(v, 1, 4900.0f * p1Var, 0.34f, 0.095f, 11.0f, 0.35f, sr);
            SetPartial(v, 2, 6700.0f * p2Var, 0.30f, 0.075f, 24.0f, 0.30f, sr);
            SetPartial(v, 3, 8200.0f * p3Var, 0.26f, 0.065f, 42.0f, 0.30f, sr);
            v.totalSamples = MsToSamples(320.0f, sr);
            break;
        }

        case AudioCueType::HeroSparkFire: {
            cueGain = 0.68f + 0.32f * intensity;
            v.useHeroSparkFire = true;

            // 1) Faíscas elétricas/incandescentes (0..150 ms): 4 pings/chirps metálicos rápidos (3200..6800 Hz)
            const float p1Var = 1.0f + 0.04f * NextWhiteNoise(v.rngState);
            const float p2Var = 1.0f + 0.04f * NextWhiteNoise(v.rngState);
            const float p3Var = 1.0f + 0.04f * NextWhiteNoise(v.rngState);

            SetPartial(v, 0, 3550.0f * pitchVar, 0.34f, 0.0085f, 0.0f, 0.25f, sr);
            v.usePitchSweep0 = true;
            v.sweepSamples = MsToSamples(18.0f, sr);
            v.sweepStartInc = kTwoPi * (3550.0f * pitchVar) / sr;
            v.sweepEndInc = kTwoPi * (2550.0f * pitchVar) / sr;

            SetPartial(v, 1, 4650.0f * p1Var, 0.30f, 0.0065f, 18.0f, 0.25f, sr);
            SetPartial(v, 2, 5750.0f * p2Var, 0.28f, 0.0055f, 44.0f, 0.25f, sr);
            SetPartial(v, 3, 6650.0f * p3Var, 0.25f, 0.0050f, 76.0f, 0.25f, sr);

            // Micro-estalos de ruído em alta frequência (0..150 ms)
            v.sparkEndSamples = MsToSamples(150.0f, sr);
            v.sparkNoiseAmp = 0.42f * (0.65f + 0.35f * intensity);
            v.sparkNoiseEnv = 1.0f;
            v.sparkNoiseDecay = DecayFromTau(0.045f, sr);
            v.sparkHpFilter.SetCoeffs(4800.0f, 1.15f, sr);

            // 2) Ignição de fogo "WHOOSH-FWOOM!" (0..420 ms): banda-passante varrendo 200 -> 980 -> 300 Hz
            v.totalSamples = MsToSamples(420.0f, sr);
            v.flameAttackSamples = MsToSamples(24.0f, sr);
            v.flamePeakSamples = MsToSamples(118.0f, sr);
            v.flameNoiseAmp = 0.85f * (0.60f + 0.40f * intensity);
            v.flameCrackleSmooth = 1.0f;
            v.flameBpFilter.SetCoeffs(200.0f, 1.50f, sr);
            break;
        }

        case AudioCueType::SpinWhir: {
            cueGain = 0.42f + 0.48f * intensity;
            v.useSpinWhir = true;
            v.spinNormVal = spinNorm;

            // Fase 1: Raspar da borracha / "ZIP!" do slice (0..95 ms), sweep 1100 Hz -> 3400 Hz
            v.spinZipSamples = MsToSamples(95.0f, sr);
            v.spinZipAttackSamples = MsToSamples(3.5f, sr);
            v.spinZipAmp = (0.40f + 0.42f * spinNorm) * (0.65f + 0.35f * intensity);
            v.spinZipPitchVar = pitchVar;
            v.spinZipBpFilter.SetCoeffs(1100.0f * pitchVar, 1.85f, sr);

            // Fase 2: Zumbido aerodinâmico da bola girando no ar (0..640 ms)
            v.totalSamples = MsToSamples(640.0f, sr);
            v.spinWhirAttackSamples = MsToSamples(18.0f, sr);

            const float f0Base = (260.0f + 380.0f * spinNorm) * pitchVar;
            v.spinF0Start = Clamp(f0Base, 240.0f, 670.0f);
            v.spinF0End = Clamp(f0Base * 0.84f, 200.0f, 590.0f);

            const float flutterHz = 28.0f + 28.0f * spinNorm;
            v.spinLfoPhase = 0.0f;
            v.spinLfoInc = kTwoPi * flutterHz / v.voiceSampleRate;

            v.spinPhase0 = 0.0f;
            v.spinPhase1 = 0.0f;
            v.spinToneAmp = (0.24f + 0.24f * spinNorm) * (0.60f + 0.40f * intensity);

            const float vortexStart = Clamp(650.0f + 1150.0f * spinNorm, 650.0f, 1800.0f);
            v.spinVortexFcStart = vortexStart;
            v.spinVortexFcEnd = Clamp(vortexStart * 0.78f, 650.0f, 1800.0f);
            v.spinVortexAmp = (0.26f + 0.32f * spinNorm) * (0.60f + 0.40f * intensity);
            v.spinVortexBpFilter.SetCoeffs(v.spinVortexFcStart, 1.35f, sr);
            break;
        }
    }

    const float finalGain = cueGain * distAtten;
    v.gainL = finalGain * panL;
    v.gainR = finalGain * panR;
}

inline float SynthesizeVoiceSample(Voice& v) {
    if (!v.active) return 0.0f;

    const uint32_t sIdx = v.sampleIndex;
    if (sIdx >= v.totalSamples) {
        v.active = false;
        return 0.0f;
    }

    float sum = 0.0f;

    for (uint32_t i = 0; i < Voice::kMaxPartials; ++i) {
        if (v.amp[i] <= 0.0f || sIdx < v.delaySamples[i]) continue;

        const uint32_t localIdx = sIdx - v.delaySamples[i];
        float inc = v.phaseInc[i];
        if (i == 0 && v.usePitchSweep0) {
            const float t = (localIdx < v.sweepSamples)
                ? (static_cast<float>(localIdx) / static_cast<float>(v.sweepSamples))
                : 1.0f;
            inc = v.sweepStartInc + (v.sweepEndInc - v.sweepStartInc) * t;
        }

        float osc = std::sin(v.phase[i]);
        if (v.useTriangleMix) {
            // Mistura suave com onda triangular (seno + 3o harmônico atenuado)
            const float triApprox = osc - (1.0f / 9.0f) * std::sin(3.0f * v.phase[i]);
            osc = 0.55f * osc + 0.45f * triApprox;
        }
        if (i == 0 && v.useSubSaturate0) {
            osc = std::tanh(2.1f * osc);
        }

        float attack = 1.0f;
        if (localIdx < v.attackSamples[i]) {
            attack = static_cast<float>(localIdx + 1) / static_cast<float>(v.attackSamples[i]);
        }

        sum += osc * v.amp[i] * v.env[i] * attack;
        v.env[i] *= v.decay[i];
        v.phase[i] += inc;
        if (v.phase[i] >= kTwoPi) v.phase[i] -= kTwoPi;
    }

    if (v.noiseAmp > 0.0f) {
        const float rawNoise = NextWhiteNoise(v.rngState);
        const float bp = v.bqB0 * rawNoise + v.bqZ1;
        v.bqZ1 = v.bqB1 * rawNoise - v.bqA1 * bp + v.bqZ2;
        v.bqZ2 = v.bqB2 * rawNoise - v.bqA2 * bp;

        float nAttack = 1.0f;
        if (sIdx < v.noiseAttackSamples) {
            nAttack = static_cast<float>(sIdx + 1) / static_cast<float>(v.noiseAttackSamples);
        }

        sum += bp * v.noiseAmp * v.noiseEnv * nAttack;
        v.noiseEnv *= v.noiseDecay;
    }

    if (v.useHeroSparkFire) {
        if (sIdx < v.sparkEndSamples) {
            const float rawSpark = NextWhiteNoise(v.rngState);
            const float sparkBurst = (std::fabs(rawSpark) > 0.90f) ? (rawSpark * 1.45f) : (rawSpark * 0.65f);
            const float hpSpark = v.sparkHpFilter.ProcessHighpass(sparkBurst);

            float sparkGate = 1.0f;
            const uint32_t fadeStart = (v.sparkEndSamples * 3u) / 4u;
            if (sIdx >= fadeStart && v.sparkEndSamples > fadeStart) {
                sparkGate = static_cast<float>(v.sparkEndSamples - sIdx) /
                            static_cast<float>(v.sparkEndSamples - fadeStart);
            }
            sum += hpSpark * v.sparkNoiseAmp * v.sparkNoiseEnv * sparkGate;
            v.sparkNoiseEnv *= v.sparkNoiseDecay;
        }

        if ((sIdx & 7u) == 0u) {
            float fc = 300.0f;
            if (sIdx < v.flamePeakSamples) {
                const float tUp = static_cast<float>(sIdx) / static_cast<float>(v.flamePeakSamples);
                fc = 200.0f * std::pow(980.0f / 200.0f, Clamp(tUp, 0.0f, 1.0f));
            } else {
                const uint32_t downDenom = std::max<uint32_t>(1u, v.totalSamples - v.flamePeakSamples);
                const float tDown = static_cast<float>(sIdx - v.flamePeakSamples) / static_cast<float>(downDenom);
                fc = 980.0f * std::pow(300.0f / 980.0f, Clamp(tDown, 0.0f, 1.0f));
            }
            v.flameBpFilter.SetCoeffs(fc, 1.50f, v.voiceSampleRate);
        }

        const float flameRaw = NextWhiteNoise(v.rngState);
        v.flameCrackleSmooth = Clamp(
            0.985f * v.flameCrackleSmooth + 0.015f * (0.95f + 0.45f * flameRaw),
            0.55f,
            1.35f);
        const float flameExcite = flameRaw * v.flameCrackleSmooth + ((flameRaw > 0.93f) ? 0.35f : 0.0f);
        const float bpFlame = v.flameBpFilter.ProcessBandpass(flameExcite);

        const float fAttack = (sIdx < v.flameAttackSamples)
            ? (static_cast<float>(sIdx + 1u) / static_cast<float>(v.flameAttackSamples))
            : 1.0f;
        const float normT = static_cast<float>(sIdx) / static_cast<float>(v.totalSamples);
        const float tailEnv = std::exp(-2.6f * std::max(0.0f, normT - 0.14f));
        const float flameOut = std::tanh(bpFlame * 2.2f) * 0.72f;
        sum += flameOut * v.flameNoiseAmp * fAttack * tailEnv;
    }

    if (v.useSpinWhir) {
        const float normT = static_cast<float>(sIdx) / static_cast<float>(v.totalSamples);

        // Fase 1: Raspar da borracha / "ZIP!" do slice (0..95 ms)
        float zipOut = 0.0f;
        if (sIdx < v.spinZipSamples) {
            const float tZip = static_cast<float>(sIdx) / static_cast<float>(v.spinZipSamples);
            if ((sIdx & 3u) == 0u) {
                const float fcZip = (1100.0f * std::pow(3400.0f / 1100.0f, Clamp(tZip, 0.0f, 1.0f))) *
                                    v.spinZipPitchVar;
                v.spinZipBpFilter.SetCoeffs(fcZip, 1.85f, v.voiceSampleRate);
            }
            const float zipNoise = NextWhiteNoise(v.rngState);
            const float bpZip = v.spinZipBpFilter.ProcessBandpass(zipNoise);
            const float zipAttack = (sIdx < v.spinZipAttackSamples)
                ? (static_cast<float>(sIdx + 1u) / static_cast<float>(v.spinZipAttackSamples))
                : 1.0f;
            const float zipEndFade = (tZip > 0.78f)
                ? Clamp((1.0f - tZip) / 0.22f, 0.0f, 1.0f)
                : 1.0f;
            const float zipEnv = zipAttack * std::exp(-3.6f * tZip) * zipEndFade;
            zipOut = bpZip * v.spinZipAmp * zipEnv * 1.45f;
        }

        // Fase 2: Zumbido aerodinâmico da bola girando no ar (0..640 ms)
        const float lfo = std::sin(v.spinLfoPhase);
        v.spinLfoPhase += v.spinLfoInc;
        if (v.spinLfoPhase >= kTwoPi) v.spinLfoPhase -= kTwoPi;

        const float f0 = v.spinF0Start + (v.spinF0End - v.spinF0Start) * normT;
        const float fmMod = 1.0f + (0.032f + 0.034f * v.spinNormVal) * lfo;
        const float instFreq = f0 * fmMod;
        const float inc0 = kTwoPi * instFreq / v.voiceSampleRate;
        const float inc1 = inc0 * 2.0f;

        const float fundOsc = std::sin(v.spinPhase0);
        const float harmOsc = std::sin(v.spinPhase1) * (0.20f + 0.14f * v.spinNormVal);
        v.spinPhase0 += inc0;
        if (v.spinPhase0 >= kTwoPi) v.spinPhase0 -= kTwoPi;
        v.spinPhase1 += inc1;
        if (v.spinPhase1 >= kTwoPi) v.spinPhase1 -= kTwoPi;

        const float amDepth = 0.24f + 0.16f * v.spinNormVal;
        const float amMod = 1.0f - amDepth * (0.5f - 0.5f * lfo);

        if ((sIdx & 15u) == 0u) {
            const float fcVortex = v.spinVortexFcStart +
                (v.spinVortexFcEnd - v.spinVortexFcStart) * normT;
            v.spinVortexBpFilter.SetCoeffs(fcVortex, 1.35f, v.voiceSampleRate);
        }
        const float vortexNoise = NextWhiteNoise(v.rngState);
        const float bpVortex = v.spinVortexBpFilter.ProcessBandpass(vortexNoise);
        const float vortexOut = bpVortex * v.spinVortexAmp * (0.80f + 0.20f * lfo);

        const float whirAttack = (sIdx < v.spinWhirAttackSamples)
            ? (static_cast<float>(sIdx + 1u) / static_cast<float>(v.spinWhirAttackSamples))
            : 1.0f;
        const float whirDecay = std::exp(-2.65f * normT) * (1.0f - 0.18f * normT);
        const float whirEnv = whirAttack * whirDecay;

        const float toneOut = (fundOsc + harmOsc) * v.spinToneAmp * amMod;
        const float phase2Out = (toneOut + vortexOut) * whirEnv;

        sum += std::tanh((zipOut + phase2Out) * 1.15f) * 0.82f;
    }

    // Fade-out de segurança nos últimos 64 samples para evitar clique de truncamento
    constexpr uint32_t kTailFade = 64u;
    const uint32_t remaining = v.totalSamples - sIdx;
    if (remaining <= kTailFade) {
        sum *= static_cast<float>(remaining) / static_cast<float>(kTailFade);
    }

    v.sampleIndex = sIdx + 1;
    v.ageSamples += 1;
    if (v.sampleIndex >= v.totalSamples) {
        v.active = false;
    }

    return sum;
}

} // namespace

struct AudioEngine::Impl {
    AAudioStream* stream = nullptr;
    float sampleRate = static_cast<float>(kRequestedSampleRate);
    bool isPaused = false;

    // Fila SPSC lock-free (produtor: main thread, consumidor: callback AAudio)
    std::array<AudioTrigger, kQueueCapacity> queue{};
    alignas(64) std::atomic<uint32_t> writeIdx{0};
    alignas(64) std::atomic<uint32_t> readIdx{0};

    // Controles de mix e estado atômicos (zero lock no audio thread)
    std::atomic<float> masterVolume{0.85f};
    std::atomic<float> sfxVolume{0.90f};
    std::atomic<float> musicVolume{0.55f};
    std::atomic<bool> musicEnabled{true};
    std::atomic<bool> muted{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> streamLost{false};
    std::atomic<uint64_t> packedMusicContext{1ull}; // Bit 0 = inMenu = true na inicialização
    std::chrono::steady_clock::time_point lastReopenAttempt{};
    bool hasReopenAttempt = false;

    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "packedMusicContext must be lock-free");

    // Pool fixo de 16 vozes + sintetizador musical adaptativo (acesso exclusivo do audio thread)
    std::array<Voice, kMaxVoices> voices{};
    uint32_t seedCounter = 0x517CC1B7u;
    MusicSynthEngine musicSynth{};
    float sfxEnv = 0.0f;
    float smoothSfxGain = 0.0f;
    float smoothMusicGain = 0.0f;
    float envAttackCoeff = 0.01f;
    float envReleaseCoeff = 0.99985f;
    float gainSmoothCoeff = 0.002f;
    bool musicInitialized = false;
    float lastMusicSampleRate = 0.0f;

    void ConfigureDspRates() {
        const float sr = std::max(8000.0f, sampleRate);
        envAttackCoeff = 1.0f - std::exp(-1.0f / (0.002f * sr));
        envReleaseCoeff = std::exp(-1.0f / (0.140f * sr));
        gainSmoothCoeff = 1.0f - std::exp(-1.0f / (0.010f * sr));
        if (!musicInitialized || std::fabs(sr - lastMusicSampleRate) > 1.0f) {
            musicSynth.Initialize(sr);
            musicInitialized = true;
            lastMusicSampleRate = sr;
        }
    }

    static MusicContext DecodeMusicContext(uint64_t packed) {
        MusicContext ctx{};
        ctx.inMenu = (packed & 1ull) != 0ull;
        ctx.matchPoint = (packed & 2ull) != 0ull;
        ctx.rallyCount = static_cast<uint16_t>((packed >> 16) & 0xFFFFull);
        ctx.lastShotKmh = static_cast<float>((packed >> 32) & 0xFFFFull) * 0.01f;
        return ctx;
    }

    bool OpenAndStartStream();
    void CloseStream();

    bool PopTrigger(AudioTrigger& out) {
        const uint32_t r = readIdx.load(std::memory_order_relaxed);
        const uint32_t w = writeIdx.load(std::memory_order_acquire);
        if (r == w) {
            return false;
        }
        out = queue[r & kQueueMask];
        readIdx.store(r + 1, std::memory_order_release);
        return true;
    }

    Voice& AllocateVoice() {
        uint32_t oldestIdx = 0;
        uint64_t maxAge = 0;
        for (uint32_t i = 0; i < kMaxVoices; ++i) {
            if (!voices[i].active) {
                return voices[i];
            }
            if (voices[i].ageSamples >= maxAge) {
                maxAge = voices[i].ageSamples;
                oldestIdx = i;
            }
        }
        // Rouba a voz mais antiga quando todas as 16 estão ocupadas
        return voices[oldestIdx];
    }

    static aaudio_data_callback_result_t DataCallback(
        AAudioStream* /*stream*/,
        void* userData,
        void* audioData,
        int32_t numFrames) {
        auto* self = static_cast<Impl*>(userData);
        auto* out = static_cast<float*>(audioData);
        if (!self || !out || numFrames <= 0) {
            return AAUDIO_CALLBACK_RESULT_CONTINUE;
        }

        // Drena a fila SPSC mesmo pausado para não acumular gatilhos antigos
        AudioTrigger trig{};
        const bool isPausedNow = self->paused.load(std::memory_order_acquire);
        const float sfxDuckScale = Clamp(
            SafeFinite(self->sfxVolume.load(std::memory_order_relaxed), 0.90f), 0.0f, 1.0f);

        while (self->PopTrigger(trig)) {
            if (!isPausedNow) {
                Voice& v = self->AllocateVoice();
                self->seedCounter += 0x9E3779B9u;
                TriggerVoice(v, trig, self->sampleRate, self->seedCounter);

                self->musicSynth.OnAudioTrigger(trig);

                if (trig.cue == AudioCueType::PaddleHit || trig.cue == AudioCueType::SpinWhir) {
                    self->sfxEnv = std::max(self->sfxEnv, 0.18f * sfxDuckScale);
                } else if (trig.cue == AudioCueType::SmashImpact ||
                           trig.cue == AudioCueType::GlassShatter ||
                           trig.cue == AudioCueType::HeroSparkFire) {
                    self->sfxEnv = std::max(self->sfxEnv, 0.48f * sfxDuckScale);
                } else if (trig.cue == AudioCueType::PointWin ||
                           trig.cue == AudioCueType::PointLose ||
                           trig.cue == AudioCueType::MatchVictory) {
                    self->sfxEnv = std::max(self->sfxEnv, 0.55f * sfxDuckScale);
                }
            }
        }

        if (isPausedNow) {
            std::memset(out, 0, static_cast<size_t>(numFrames) * kChannelCount * sizeof(float));
            return AAUDIO_CALLBACK_RESULT_CONTINUE;
        }

        const uint64_t packedCtx = self->packedMusicContext.load(std::memory_order_acquire);
        self->musicSynth.SetContext(DecodeMusicContext(packedCtx));

        const bool isMutedNow = self->muted.load(std::memory_order_relaxed);
        const float master = Clamp(
            SafeFinite(self->masterVolume.load(std::memory_order_relaxed), 0.85f), 0.0f, 1.0f);
        const float sfx = sfxDuckScale;
        const float musVol = Clamp(
            SafeFinite(self->musicVolume.load(std::memory_order_relaxed), 0.55f), 0.0f, 1.0f);
        const bool musEnabled = self->musicEnabled.load(std::memory_order_relaxed);

        const float targetSfxGain = isMutedNow ? 0.0f : (master * sfx);
        const float targetMusicGain = (isMutedNow || !musEnabled) ? 0.0f : (master * musVol * 0.42f);

        const bool sfxSilent = (targetSfxGain <= 1e-5f && self->smoothSfxGain <= 1e-5f);
        const bool musicSilent = (targetMusicGain <= 1e-5f && self->smoothMusicGain <= 1e-5f);

        if (sfxSilent && musicSilent) {
            self->smoothSfxGain = 0.0f;
            self->smoothMusicGain = 0.0f;
            self->sfxEnv = 0.0f;
            std::memset(out, 0, static_cast<size_t>(numFrames) * kChannelCount * sizeof(float));
            // Avança as vozes silenciosamente para manter consistência temporal
            for (int32_t f = 0; f < numFrames; ++f) {
                for (uint32_t i = 0; i < kMaxVoices; ++i) {
                    if (self->voices[i].active) {
                        (void)SynthesizeVoiceSample(self->voices[i]);
                    }
                }
            }
            return AAUDIO_CALLBACK_RESULT_CONTINUE;
        }

        const float atkC = self->envAttackCoeff;
        const float relC = self->envReleaseCoeff;
        const float gC = self->gainSmoothCoeff;

        for (int32_t f = 0; f < numFrames; ++f) {
            self->smoothSfxGain += (targetSfxGain - self->smoothSfxGain) * gC;
            self->smoothMusicGain += (targetMusicGain - self->smoothMusicGain) * gC;

            float accumL = 0.0f;
            float accumR = 0.0f;

            for (uint32_t i = 0; i < kMaxVoices; ++i) {
                Voice& v = self->voices[i];
                if (!v.active) continue;
                const float s = SynthesizeVoiceSample(v);
                accumL += s * v.gainL;
                accumR += s * v.gainR;
            }

            const float sfxMag = std::max(std::fabs(accumL), std::fabs(accumR)) * sfx;
            self->sfxEnv = (sfxMag > self->sfxEnv)
                ? (self->sfxEnv + (sfxMag - self->sfxEnv) * atkC)
                : dsp::FlushDenormal(self->sfxEnv * relC);

            float musL = 0.0f;
            float musR = 0.0f;
            if (!musicSilent) {
                self->musicSynth.ProcessSample(musL, musR);
            }

            const float duckGain = Clamp(1.0f - 0.55f * Clamp(self->sfxEnv, 0.0f, 1.0f), 0.38f, 1.0f);
            const float finalL = dsp::SafeFinite(
                accumL * self->smoothSfxGain + musL * self->smoothMusicGain * duckGain, 0.0f);
            const float finalR = dsp::SafeFinite(
                accumR * self->smoothSfxGain + musR * self->smoothMusicGain * duckGain, 0.0f);

            // Soft limiter (std::tanh) evita qualquer clipping digital
            out[f * 2 + 0] = std::tanh(finalL);
            out[f * 2 + 1] = std::tanh(finalR);
        }

        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    static void ErrorCallback(
        AAudioStream* /*stream*/,
        void* userData,
        aaudio_result_t error) {
        auto* self = static_cast<Impl*>(userData);
        if (!self) return;
        if (error == AAUDIO_ERROR_DISCONNECTED) {
            // Apenas sinaliza atomicamente; o main thread reabre o stream com segurança
            self->streamLost.store(true, std::memory_order_release);
        }
    }
};

bool AudioEngine::Impl::OpenAndStartStream() {
    CloseStream();

    const aaudio_sharing_mode_t modesToTry[2] = {
        AAUDIO_SHARING_MODE_EXCLUSIVE,
        AAUDIO_SHARING_MODE_SHARED
    };

    for (aaudio_sharing_mode_t mode : modesToTry) {
        AAudioStreamBuilder* builder = nullptr;
        if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
            continue;
        }

        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setSampleRate(builder, kRequestedSampleRate);
        AAudioStreamBuilder_setChannelCount(builder, kChannelCount);
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
        AAudioStreamBuilder_setSharingMode(builder, mode);
        AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
        AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_SONIFICATION);
        AAudioStreamBuilder_setDataCallback(builder, &Impl::DataCallback, this);
        AAudioStreamBuilder_setErrorCallback(builder, &Impl::ErrorCallback, this);

        AAudioStream* candidate = nullptr;
        const aaudio_result_t openRes = AAudioStreamBuilder_openStream(builder, &candidate);
        AAudioStreamBuilder_delete(builder);

        if (openRes != AAUDIO_OK || !candidate) {
            continue;
        }

        if (AAudioStream_getFormat(candidate) != AAUDIO_FORMAT_PCM_FLOAT ||
            AAudioStream_getChannelCount(candidate) != kChannelCount) {
            AAudioStream_close(candidate);
            continue;
        }

        const int32_t actualRate = AAudioStream_getSampleRate(candidate);
        sampleRate = (actualRate > 8000) ? static_cast<float>(actualRate)
                                         : static_cast<float>(kRequestedSampleRate);
        ConfigureDspRates();

        const int32_t framesPerBurst = AAudioStream_getFramesPerBurst(candidate);
        if (framesPerBurst > 0) {
            AAudioStream_setBufferSizeInFrames(candidate, framesPerBurst * 2);
        }

        if (!paused.load(std::memory_order_acquire)) {
            const aaudio_result_t startRes = AAudioStream_requestStart(candidate);
            if (startRes != AAUDIO_OK) {
                AAudioStream_close(candidate);
                continue;
            }
        }

        stream = candidate;
        streamLost.store(false, std::memory_order_release);
        hasReopenAttempt = false;
        return true;
    }

    return false;
}

void AudioEngine::Impl::CloseStream() {
    if (stream) {
        AAudioStream_requestStop(stream);
        AAudioStream_close(stream);
        stream = nullptr;
    }
}

AudioEngine::~AudioEngine() {
    Shutdown();
}

bool AudioEngine::Initialize() {
    if (impl_) {
        return impl_->stream != nullptr;
    }

    auto* newImpl = new Impl();
    for (Voice& v : newImpl->voices) {
        ResetVoice(v);
    }

    if (!newImpl->OpenAndStartStream()) {
        delete newImpl;
        return false;
    }

    impl_ = newImpl;
    return true;
}

void AudioEngine::Shutdown() {
    if (!impl_) return;
    impl_->CloseStream();
    delete impl_;
    impl_ = nullptr;
}

void AudioEngine::SetPaused(bool paused) {
    if (!impl_) return;
    impl_->paused.store(paused, std::memory_order_release);

    if (paused == impl_->isPaused) {
        return;
    }
    impl_->isPaused = paused;

    if (paused) {
        if (impl_->stream) {
            AAudioStream_requestPause(impl_->stream);
        }
    } else {
        if (impl_->streamLost.load(std::memory_order_acquire) || !impl_->stream) {
            impl_->OpenAndStartStream();
        } else {
            const aaudio_result_t res = AAudioStream_requestStart(impl_->stream);
            if (res == AAUDIO_ERROR_DISCONNECTED) {
                impl_->OpenAndStartStream();
            }
        }
    }
}

void AudioEngine::UpdateMixSettings(
    float masterVolume,
    float sfxVolume,
    bool mute,
    float musicVolume,
    bool musicEnabled) {
    if (!impl_) return;
    impl_->masterVolume.store(Clamp(SafeFinite(masterVolume, 0.85f), 0.0f, 1.0f),
                              std::memory_order_relaxed);
    impl_->sfxVolume.store(Clamp(SafeFinite(sfxVolume, 0.90f), 0.0f, 1.0f),
                           std::memory_order_relaxed);
    impl_->musicVolume.store(Clamp(SafeFinite(musicVolume, 0.55f), 0.0f, 1.0f),
                             std::memory_order_relaxed);
    impl_->musicEnabled.store(musicEnabled, std::memory_order_relaxed);
    impl_->muted.store(mute, std::memory_order_relaxed);
}

void AudioEngine::UpdateMusicContext(
    bool inMenu,
    uint16_t rallyCount,
    bool matchPoint,
    float lastShotKmh) {
    if (!impl_) return;
    const uint16_t speedX100 = static_cast<uint16_t>(
        Clamp(SafeFinite(lastShotKmh, 0.0f), 0.0f, 300.0f) * 100.0f);
    const uint64_t packed =
        (inMenu ? 1ull : 0ull) |
        (matchPoint ? 2ull : 0ull) |
        (static_cast<uint64_t>(rallyCount) << 16) |
        (static_cast<uint64_t>(speedX100) << 32);
    impl_->packedMusicContext.store(packed, std::memory_order_release);
}

bool AudioEngine::EnqueueTrigger(const AudioTrigger& trigger) {
    if (!impl_) return false;

    // Recuperação segura de stream desconectado no thread produtor (main loop) com cooldown de 250 ms
    if (impl_->streamLost.load(std::memory_order_acquire) &&
        !impl_->paused.load(std::memory_order_acquire)) {
        const auto now = std::chrono::steady_clock::now();
        if (!impl_->hasReopenAttempt ||
            (now - impl_->lastReopenAttempt) >= std::chrono::milliseconds(250)) {
            impl_->lastReopenAttempt = now;
            impl_->hasReopenAttempt = true;
            impl_->OpenAndStartStream();
        }
    }

    const uint32_t w = impl_->writeIdx.load(std::memory_order_relaxed);
    const uint32_t r = impl_->readIdx.load(std::memory_order_acquire);
    if ((w - r) >= kQueueCapacity) {
        return false;
    }

    impl_->queue[w & kQueueMask] = trigger;
    impl_->writeIdx.store(w + 1, std::memory_order_release);
    return true;
}

} // namespace hpp
