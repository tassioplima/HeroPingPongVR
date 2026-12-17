#pragma once

#include "CoreTypes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace hpp {

struct MusicContext {
    bool inMenu = true;
    uint16_t rallyCount = 0;
    bool matchPoint = false;
    float lastShotKmh = 0.0f;
};

namespace dsp {

inline constexpr float kTwoPi = 2.0f * kPi;

inline float SafeFinite(float v, float fallback) {
    return std::isfinite(v) ? v : fallback;
}

inline float FlushDenormal(float x) {
    return (!std::isfinite(x) || std::fabs(x) < 1e-20f) ? 0.0f : x;
}

inline float DecayFromTau(float tauSec, float sr) {
    if (tauSec <= 1e-5f || sr <= 1.0f) return 0.0f;
    return std::exp(-1.0f / (tauSec * sr));
}

inline float SmoothCoeff(float tauSec, float dt) {
    if (tauSec <= 1e-5f || dt <= 0.0f) return 1.0f;
    return 1.0f - std::exp(-dt / tauSec);
}

inline float MidiToHz(float midiNote) {
    return 440.0f * std::pow(2.0f, (midiNote - 69.0f) * (1.0f / 12.0f));
}

inline float PolyBlep(float p, float dt) {
    if (dt <= 0.0f) return 0.0f;
    if (p < dt) {
        const float t = p / dt;
        return t + t - t * t - 1.0f;
    }
    if (p > 1.0f - dt) {
        const float t = (p - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

inline float OscSaw(float p, float dt) {
    return (2.0f * p - 1.0f) - PolyBlep(p, dt);
}

inline float OscPulse(float p, float dt, float duty) {
    const float d = Clamp(duty, 0.15f, 0.85f);
    float v = (p < d) ? 1.0f : -1.0f;
    v += PolyBlep(p, dt);
    float p2 = p - d;
    if (p2 < 0.0f) p2 += 1.0f;
    v -= PolyBlep(p2, dt);
    return v;
}

inline float OscTri(float p) {
    return 4.0f * std::fabs(p - 0.5f) - 1.0f;
}

inline float OscSine(float p) {
    return std::sin(kTwoPi * p);
}

inline void AdvancePhase(float& p, float dt) {
    p += dt;
    if (p >= 1.0f) {
        p -= std::floor(p);
    } else if (p < 0.0f) {
        p = 0.0f;
    }
}

inline float NextNoise(uint32_t& state) {
    uint32_t x = state;
    if (x == 0u) x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return (static_cast<float>(x >> 8) * (1.0f / 8388608.0f)) - 1.0f;
}

// Cytomic TPT Zero-Delay Feedback 2-Pole State Variable Filter
struct SvfFilter {
    float g = 0.1f;
    float k = 1.0f;
    float a1 = 0.5f;
    float a2 = 0.1f;
    float a3 = 0.01f;
    float ic1eq = 0.0f;
    float ic2eq = 0.0f;

    void Reset() {
        ic1eq = 0.0f;
        ic2eq = 0.0f;
    }

    void SetCoeffs(float cutoffHz, float q, float sampleRate) {
        const float sr = std::max(8000.0f, sampleRate);
        const float fc = Clamp(SafeFinite(cutoffHz, 1000.0f), 25.0f, 0.45f * sr);
        const float safeQ = std::max(0.4f, SafeFinite(q, 0.707f));
        g = std::tan(kPi * fc / sr);
        k = 1.0f / safeQ;
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }

    void Step(float v0, float& outLp, float& outBp, float& outHp) {
        const float v3 = v0 - ic2eq;
        const float v1 = a1 * ic1eq + a2 * v3;
        const float v2 = ic2eq + a2 * ic1eq + a3 * v3;
        ic1eq = FlushDenormal(2.0f * v1 - ic1eq);
        ic2eq = FlushDenormal(2.0f * v2 - ic2eq);
        outLp = v2;
        outBp = k * v1;
        outHp = v0 - k * v1 - v2;
    }

    float ProcessLowpass(float v0) {
        float lp = 0.0f, bp = 0.0f, hp = 0.0f;
        Step(v0, lp, bp, hp);
        return lp;
    }

    float ProcessBandpass(float v0) {
        float lp = 0.0f, bp = 0.0f, hp = 0.0f;
        Step(v0, lp, bp, hp);
        return bp;
    }

    float ProcessHighpass(float v0) {
        float lp = 0.0f, bp = 0.0f, hp = 0.0f;
        Step(v0, lp, bp, hp);
        return hp;
    }
};

} // namespace dsp

class MusicSynthEngine {
public:
    MusicSynthEngine() { Initialize(48000.0f); }

    void Initialize(float sampleRate = 48000.0f) {
        sampleRate_ = Clamp(dsp::SafeFinite(sampleRate, 48000.0f), 8000.0f, 192000.0f);
        Reset();
    }

    void Reset() {
        sampleClock_ = 0;
        hasLastHitSample_ = false;
        lastHitSample_ = 0;
        rngState_ = 0x517CC1B7u;

        currentBpm_ = 126.0f;
        rallyBpmTarget_ = 118.0f;
        bpmSmashBoost_ = 0.0f;

        stepIndex_ = 0;
        barIndex_ = 0;
        // Dispara o passo 0 imediatamente na primeira amostra
        stepSampleAccum_ = (60.0f / currentBpm_) * 0.25f * sampleRate_;
        controlCounter_ = 0;

        // Ganhos iniciais das camadas (Menu pronto na inicializacao)
        gBass_ = context_.inMenu ? 0.85f : 0.45f;
        gTocTac_ = context_.inMenu ? 0.95f : 0.45f;
        gDrums_ = context_.inMenu ? 0.65f : 0.0f;
        gMenuHook_ = context_.inMenu ? 0.88f : 0.0f;
        gArp_ = context_.inMenu ? 0.25f : 0.0f;
        gHeroLead_ = 0.0f;
        smoothBaseCutoff_ = context_.inMenu ? 3200.0f : 520.0f;

        // Envelopes reativos
        tableGrooveEnv_ = 0.0f;
        smashCutoffBurstHz_ = 0.0f;
        floorSweepEnv_ = 0.0f;
        floorSweepAttacking_ = false;
        bedDuckEnv_ = 0.0f;
        floorAlternator_ = 0;
        accentStep_ = 0;

        // Vozes do sequenciador
        bass_ = BassVoice{};
        pluck_ = PluckLeadVoice{};
        arp_ = ArpVoice{};
        hero_ = HeroLeadVoice{};
        drums_ = DrumRack{};
        accent_ = AccentVoice{};
        tablePulse_ = TablePulseVoice{};
        smashChord_ = SmashChordVoice{};
        floorCadence_ = FloorCadenceVoice{};

        bass_.svf.Reset();
        pluck_.svf.Reset();
        arp_.svf.Reset();
        hero_.svf.Reset();
        drums_.snareSvf.Reset();
        drums_.hatSvf.Reset();
        drums_.tocSvf.Reset();
        drums_.tacSvf.Reset();
        accent_.svf.Reset();
        bedFilterL_.Reset();
        bedFilterR_.Reset();
        drumSweepL_.Reset();
        drumSweepR_.Reset();

        delayBufL_.fill(0.0f);
        delayBufR_.fill(0.0f);
        delayWriteIdx_ = 0;
        delayLpL_ = 0.0f;
        delayLpR_ = 0.0f;

        UpdateControlRate(true);
    }

    void SetContext(const MusicContext& ctx) {
        context_.inMenu = ctx.inMenu;
        context_.rallyCount = ctx.rallyCount;
        context_.matchPoint = ctx.matchPoint;
        context_.lastShotKmh = Clamp(dsp::SafeFinite(ctx.lastShotKmh, 0.0f), 0.0f, 300.0f);
    }

    void OnAudioTrigger(const AudioTrigger& trig) {
        const float intensity = Clamp(dsp::SafeFinite(trig.intensity, 0.5f), 0.0f, 1.0f);
        const float spinNorm = Clamp(dsp::SafeFinite(trig.spinNorm, 0.0f), 0.0f, 1.0f);
        const float pan = Clamp(dsp::SafeFinite(trig.pan, 0.0f), -1.0f, 1.0f);
        const float sweetSpot = Clamp(dsp::SafeFinite(trig.sweetSpot, 1.0f), 0.0f, 1.0f);

        switch (trig.cue) {
            case AudioCueType::PaddleHit:
            case AudioCueType::SmashImpact: {
                if (hasLastHitSample_ && sampleClock_ >= lastHitSample_) {
                    const float dtSec = static_cast<float>(sampleClock_ - lastHitSample_) / sampleRate_;
                    if (dtSec >= 0.20f && dtSec <= 1.45f) {
                        const float pace = Clamp((0.85f - dtSec) / (0.85f - 0.25f), 0.0f, 1.0f);
                        const float speedBonus =
                            Clamp((context_.lastShotKmh - 35.0f) / 65.0f, 0.0f, 1.0f) * 6.0f;
                        rallyBpmTarget_ = 118.0f + 22.0f * pace + speedBonus;
                    }
                }
                lastHitSample_ = sampleClock_;
                hasLastHitSample_ = true;

                if (trig.cue == AudioCueType::PaddleHit) {
                    TriggerPaddleAccent(intensity, spinNorm, pan, sweetSpot);
                    bedDuckEnv_ = std::max(bedDuckEnv_, 0.18f);
                } else {
                    smashCutoffBurstHz_ = 2800.0f;
                    bpmSmashBoost_ = std::min(bpmSmashBoost_ + 4.5f, 8.0f);
                    TriggerSmashChord(intensity, pan);
                    bedDuckEnv_ = std::max(bedDuckEnv_, 0.48f);
                }
                break;
            }

            case AudioCueType::TableBounce: {
                tableGrooveEnv_ = std::max(tableGrooveEnv_, 0.45f + 0.45f * intensity);
                TriggerTablePulse(intensity, pan);
                break;
            }

            case AudioCueType::FloorBounce: {
                floorSweepAttacking_ = true;
                bpmSmashBoost_ = 0.0f;
                rallyBpmTarget_ = 118.0f;
                TriggerFloorCadence(intensity, pan);
                break;
            }

            case AudioCueType::PointWin:
            case AudioCueType::PointLose:
            case AudioCueType::MatchVictory: {
                bedDuckEnv_ = std::max(bedDuckEnv_, 0.55f);
                bpmSmashBoost_ *= 0.25f;
                break;
            }

            default:
                break;
        }
    }

    void ProcessSample(float& outL, float& outR) {
        // Atualizacao de controle a cada 16 amostras (3 kHz @ 48 kHz)
        if (controlCounter_ == 0u) {
            UpdateControlRate(false);
        }
        controlCounter_ = (controlCounter_ + 1u) & (kControlRateSamples - 1u);

        // Avanco do sequenciador de 16 semicolcheias
        const float samplesPer16th = (60.0f / std::max(60.0f, currentBpm_)) * 0.25f * sampleRate_;
        if (stepSampleAccum_ >= samplesPer16th) {
            stepSampleAccum_ -= samplesPer16th;
            TriggerStep(barIndex_, stepIndex_);
            stepIndex_ = (stepIndex_ + 1u) & 15u;
            if (stepIndex_ == 0u) {
                barIndex_ = (barIndex_ + 1u) & 3u;
            }
        }
        stepSampleAccum_ += 1.0f;

        // 1. Sintese das camadas musicais
        const float bassMono = SynthesizeBass() * gBass_;

        float pluckL = 0.0f, pluckR = 0.0f;
        if (gMenuHook_ > 1e-4f || pluck_.env > 1e-4f) {
            const float p = SynthesizePluck() * gMenuHook_;
            const float panTheta = (pluck_.pan + 1.0f) * (0.25f * kPi);
            pluckL = p * std::cos(panTheta);
            pluckR = p * std::sin(panTheta);
        }

        float arpL = 0.0f, arpR = 0.0f;
        if (gArp_ > 1e-4f || arp_.env > 1e-4f) {
            const float a = SynthesizeArp() * gArp_;
            const float panTheta = (arp_.pan + 1.0f) * (0.25f * kPi);
            arpL = a * std::cos(panTheta);
            arpR = a * std::sin(panTheta);
        }

        const float heroMono = (gHeroLead_ > 1e-4f || hero_.env > 1e-4f)
            ? (SynthesizeHeroLead() * gHeroLead_)
            : 0.0f;

        // 2. Reacoes diretas aos eventos fisicos
        float accentL = 0.0f, accentR = 0.0f;
        if (accent_.active) {
            const float ac = SynthesizeAccent();
            const float panTheta = (accent_.pan + 1.0f) * (0.25f * kPi);
            accentL = ac * std::cos(panTheta);
            accentR = ac * std::sin(panTheta);
        }

        float tablePulseL = 0.0f, tablePulseR = 0.0f;
        if (tablePulse_.active) {
            const float tp = SynthesizeTablePulse();
            const float panTheta = (tablePulse_.pan + 1.0f) * (0.25f * kPi);
            tablePulseL = tp * std::cos(panTheta);
            tablePulseR = tp * std::sin(panTheta);
        }

        float smashL = 0.0f, smashR = 0.0f;
        if (smashChord_.active) {
            const float sm = SynthesizeSmashChord();
            const float panTheta = (smashChord_.pan + 1.0f) * (0.25f * kPi);
            smashL = sm * std::cos(panTheta);
            smashR = sm * std::sin(panTheta);
        }

        float cadenceL = 0.0f, cadenceR = 0.0f;
        if (floorCadence_.active) {
            const float fc = SynthesizeFloorCadence();
            const float panTheta = (floorCadence_.pan + 1.0f) * (0.25f * kPi);
            cadenceL = fc * std::cos(panTheta);
            cadenceR = fc * std::sin(panTheta);
        }

        // 3. Ping-Pong Stereo Delay (recebe 16% de Pluck + Arp + Accent)
        const float sendL = (pluckL + arpL + accentL) * 0.16f;
        const float sendR = (pluckR + arpR + accentR) * 0.16f;
        const uint32_t readIdx = (delayWriteIdx_ + kDelaySamples - delayTimeSamples_) & kDelayMask;
        const float tapL = delayBufL_[readIdx];
        const float tapR = delayBufR_[readIdx];

        delayLpL_ = dsp::FlushDenormal(delayLpL_ + delayLpCoeff_ * (tapL - delayLpL_));
        delayLpR_ = dsp::FlushDenormal(delayLpR_ + delayLpCoeff_ * (tapR - delayLpR_));
        delayBufL_[delayWriteIdx_] = dsp::FlushDenormal(sendL + delayLpR_ * 0.28f);
        delayBufR_[delayWriteIdx_] = dsp::FlushDenormal(sendR + delayLpL_ * 0.28f);
        delayWriteIdx_ = (delayWriteIdx_ + 1u) & kDelayMask;

        // 4. Bateria eletronica + percussao "toc-tac"
        float drumL = 0.0f, drumR = 0.0f;
        SynthesizeDrums(drumL, drumR);
        drumL = drumSweepL_.ProcessLowpass(drumL);
        drumR = drumSweepR_.ProcessLowpass(drumR);

        // 5. Ducking interno nos leitos sustentados (destaca Smash e Fanfarra)
        const float bedDuck = Clamp(1.0f - 0.55f * Clamp(bedDuckEnv_, 0.0f, 1.0f), 0.42f, 1.0f);

        const float rawBedL = (bassMono + heroMono * 0.85f + arpL + tapL * 0.90f) * bedDuck;
        const float rawBedR = (bassMono + heroMono * 0.85f + arpR + tapR * 0.90f) * bedDuck;

        const float filtBedL = bedFilterL_.ProcessLowpass(rawBedL);
        const float filtBedR = bedFilterR_.ProcessLowpass(rawBedR);

        // 6. Mix final do sintetizador
        const float mixL = filtBedL + pluckL + accentL + tablePulseL + smashL + cadenceL + drumL;
        const float mixR = filtBedR + pluckR + accentR + tablePulseR + smashR + cadenceR + drumR;

        outL = dsp::FlushDenormal(Clamp(mixL, -1.25f, 1.25f));
        outR = dsp::FlushDenormal(Clamp(mixR, -1.25f, 1.25f));

        // 7. Decaimento de envelopes de reacao em sample-rate
        tableGrooveEnv_ = dsp::FlushDenormal(tableGrooveEnv_ * tableGrooveDecay_);
        smashCutoffBurstHz_ = dsp::FlushDenormal(smashCutoffBurstHz_ * smashBurstDecay_);
        bpmSmashBoost_ = dsp::FlushDenormal(bpmSmashBoost_ * bpmBoostDecay_);
        bedDuckEnv_ = dsp::FlushDenormal(bedDuckEnv_ * bedDuckDecay_);

        if (floorSweepAttacking_) {
            floorSweepEnv_ += (1.0f - floorSweepEnv_) * floorSweepAtkCoeff_;
            if (floorSweepEnv_ >= 0.96f) {
                floorSweepEnv_ = 1.0f;
                floorSweepAttacking_ = false;
            }
        } else {
            floorSweepEnv_ = dsp::FlushDenormal(floorSweepEnv_ * floorSweepRelDecay_);
        }

        sampleClock_ += 1;
    }

    void RenderBlock(float* outInterleavedStereo, int32_t numFrames) {
        if (!outInterleavedStereo || numFrames <= 0) return;
        for (int32_t f = 0; f < numFrames; ++f) {
            float l = 0.0f;
            float r = 0.0f;
            ProcessSample(l, r);
            outInterleavedStereo[f * 2 + 0] = l;
            outInterleavedStereo[f * 2 + 1] = r;
        }
    }

    float GetCurrentBpm() const { return currentBpm_; }
    float GetTargetBpm() const { return targetBpm_; }
    float GetActiveCutoffHz() const { return activeCutoffHz_; }
    uint32_t GetStepIndex() const { return stepIndex_; }
    uint32_t GetBarIndex() const { return barIndex_; }

private:
    static constexpr uint32_t kControlRateSamples = 16u;
    static constexpr uint32_t kDelaySamples = 16384u;
    static constexpr uint32_t kDelayMask = kDelaySamples - 1u;

    // Tabela harmonica: Re Menor / Fa Maior Pentatonico (D4..F6)
    static constexpr std::array<uint8_t, 12> kPentatonicMidi = {
        62, 65, 67, 69, 72, 74, 77, 79, 81, 84, 86, 89
    };

    // 4 compassos: Dm7, Fmaj7/add9, Gm7sus, C9sus4->Am7
    static constexpr std::array<std::array<uint8_t, 4>, 4> kBarChords = {{
        {{62, 65, 69, 72}},
        {{65, 69, 72, 74}},
        {{67, 72, 74, 77}},
        {{72, 74, 79, 81}}
    }};

    static constexpr std::array<uint8_t, 4> kBarBassRoots = {38, 41, 43, 48};

    static constexpr std::array<uint8_t, 16> kBassGroove = {
        1, 0, 2, 0, 1, 0, 2, 3, 1, 2, 0, 2, 1, 0, 3, 2
    };
    static constexpr std::array<uint8_t, 16> kBassServe = {
        1, 0, 0, 0, 0, 0, 3, 0, 1, 0, 0, 0, 0, 0, 0, 0
    };
    static constexpr std::array<uint8_t, 16> kArpPattern = {
        0, 1, 2, 3, 2, 3, 1, 2, 0, 2, 3, 2, 1, 3, 2, 1
    };

    // Hook alegre do Menu Principal ("HERO KENZAN! Ping Pong Groove")
    static constexpr std::array<std::array<uint8_t, 16>, 4> kMenuHook = {{
        {{74, 0, 77, 0, 81, 0, 79, 0, 77, 0, 74, 77, 0, 81, 0, 79}},
        {{77, 0, 81, 0, 84, 0, 81, 0, 79, 0, 77, 79, 0, 81, 0, 77}},
        {{79, 0, 81, 0, 84, 0, 86, 0, 84, 0, 81, 79, 0, 77, 0, 79}},
        {{81, 0, 79, 0, 77, 0, 74, 0, 72, 0, 74, 77, 0, 79, 81, 0}}
    }};

    // Lead epico do Hero Mode (Rally 8+ / MatchPoint)
    static constexpr std::array<std::array<uint8_t, 16>, 4> kHeroLead = {{
        {{74, 0, 0, 77, 81, 0, 0, 0, 86, 0, 84, 0, 81, 0, 79, 0}},
        {{77, 0, 0, 81, 84, 0, 0, 0, 81, 0, 79, 0, 77, 0, 81, 0}},
        {{79, 0, 0, 84, 86, 0, 0, 0, 84, 0, 81, 0, 84, 0, 86, 0}},
        {{89, 0, 0, 86, 84, 0, 81, 0, 79, 0, 81, 0, 84, 0, 0, 0}}
    }};

    // Bateria & Percussao "Toc-Tac" de Ping Pong
    static constexpr std::array<uint8_t, 16> kKickPattern = {
        1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0
    };
    static constexpr std::array<uint8_t, 16> kSnarePattern = {
        0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 2
    };
    static constexpr std::array<uint8_t, 16> kHatPattern = {
        1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 3, 2
    };
    static constexpr std::array<uint8_t, 16> kTocTacPattern = {
        1, 0, 2, 0, 0, 1, 0, 2, 1, 0, 2, 0, 1, 2, 0, 2
    };

    struct BassVoice {
        float phase = 0.0f;
        float freqHz = 73.42f;
        float env = 0.0f;
        float decay = 0.999f;
        float filtEnv = 0.0f;
        float filtDecay = 0.999f;
        float attackEnv = 1.0f;
        dsp::SvfFilter svf{};
    };

    struct PluckLeadVoice {
        float phase = 0.0f;
        float freqHz = 587.33f;
        float env = 0.0f;
        float decay = 0.999f;
        float attack = 0.0f;
        float pan = -0.32f;
        float panSign = -1.0f;
        dsp::SvfFilter svf{};
    };

    struct ArpVoice {
        float phase = 0.0f;
        float freqHz = 293.66f;
        float env = 0.0f;
        float decay = 0.999f;
        float pan = 0.28f;
        float panSign = 1.0f;
        dsp::SvfFilter svf{};
    };

    struct HeroLeadVoice {
        float phaseA = 0.0f;
        float phaseB = 0.0f;
        float vibPhase = 0.0f;
        float currentFreqHz = 587.33f;
        float targetFreqHz = 587.33f;
        float env = 0.0f;
        float decay = 0.999f;
        float attack = 0.0f;
        dsp::SvfFilter svf{};
    };

    struct DrumRack {
        float kickPhase = 0.0f;
        float kickEnv = 0.0f;
        float kickSweepEnv = 0.0f;

        float snarePhase = 0.0f;
        float snareToneEnv = 0.0f;
        float snareNoiseEnv = 0.0f;
        dsp::SvfFilter snareSvf{};

        float hatEnv = 0.0f;
        float hatDecay = 0.99f;
        float hatGain = 0.18f;
        dsp::SvfFilter hatSvf{};

        float tocPhase = 0.0f;
        float tocExciteEnv = 0.0f;
        dsp::SvfFilter tocSvf{};

        float tacPhase = 0.0f;
        float tacExciteEnv = 0.0f;
        dsp::SvfFilter tacSvf{};
    };

    struct AccentVoice {
        bool active = false;
        float phase = 0.0f;
        float shimmerPhase = 0.0f;
        float freqHz = 587.33f;
        float env = 0.0f;
        float decay = 0.999f;
        float gain = 0.0f;
        float shimmerGain = 0.0f;
        float cutoffHz = 2400.0f;
        float pan = 0.0f;
        uint32_t sampleIdx = 0;
        uint32_t attackSamples = 96;
        dsp::SvfFilter svf{};
    };

    struct TablePulseVoice {
        bool active = false;
        float phase = 0.0f;
        float env = 0.0f;
        float decay = 0.999f;
        float pan = 0.0f;
        uint32_t sampleIdx = 0;
        uint32_t sweepSamples = 1056;
    };

    struct SmashChordVoice {
        bool active = false;
        std::array<float, 3> phase{};
        std::array<float, 3> freqHz{293.66f, 440.0f, 587.33f};
        float env = 0.0f;
        float decay = 0.999f;
        float gain = 0.34f;
        float pan = 0.0f;
        uint32_t sampleIdx = 0;
        uint32_t attackSamples = 96;
    };

    struct FloorCadenceVoice {
        bool active = false;
        float phase0 = 0.0f;
        float phase1 = 0.0f;
        float freq0Hz = 349.23f;
        float freq1Hz = 293.66f;
        float env0 = 0.0f;
        float env1 = 0.0f;
        float decay = 0.999f;
        float gain = 0.24f;
        float pan = 0.0f;
        uint32_t sampleIdx = 0;
        uint32_t delay1Samples = 5520;
    };

    float sampleRate_ = 48000.0f;
    MusicContext context_{};

    uint64_t sampleClock_ = 0;
    uint64_t lastHitSample_ = 0;
    bool hasLastHitSample_ = false;
    uint32_t rngState_ = 0x517CC1B7u;

    float currentBpm_ = 126.0f;
    float targetBpm_ = 126.0f;
    float rallyBpmTarget_ = 118.0f;
    float bpmSmashBoost_ = 0.0f;

    uint32_t stepIndex_ = 0;
    uint32_t barIndex_ = 0;
    float stepSampleAccum_ = 0.0f;
    uint32_t controlCounter_ = 0;

    // Ganhos suavizados das camadas verticais
    float gBass_ = 0.85f;
    float gTocTac_ = 0.95f;
    float gDrums_ = 0.65f;
    float gMenuHook_ = 0.88f;
    float gArp_ = 0.25f;
    float gHeroLead_ = 0.0f;
    float smoothBaseCutoff_ = 3200.0f;
    float activeCutoffHz_ = 3200.0f;

    // Envelopes reativos
    float tableGrooveEnv_ = 0.0f;
    float smashCutoffBurstHz_ = 0.0f;
    float floorSweepEnv_ = 0.0f;
    bool floorSweepAttacking_ = false;
    float bedDuckEnv_ = 0.0f;
    uint32_t floorAlternator_ = 0;
    uint32_t accentStep_ = 0;

    // Coeficientes pre-calculados de sample rate
    float tableGrooveDecay_ = 0.999f;
    float smashBurstDecay_ = 0.999f;
    float bpmBoostDecay_ = 0.999f;
    float bedDuckDecay_ = 0.999f;
    float floorSweepAtkCoeff_ = 0.002f;
    float floorSweepRelDecay_ = 0.999f;
    float delayLpCoeff_ = 0.3f;
    float kickDecay_ = 0.999f;
    float kickSweepDecay_ = 0.999f;
    float snareToneDecay_ = 0.999f;
    float snareNoiseDecay_ = 0.999f;
    float tocTacDecay_ = 0.999f;
    float heroPortaCoeff_ = 0.001f;
    float bassAttackInc_ = 0.01f;
    float pluckAttackInc_ = 0.01f;
    float heroAttackInc_ = 0.003f;
    float tocPanL_ = 0.908f;
    float tocPanR_ = 0.419f;
    float tacPanL_ = 0.419f;
    float tacPanR_ = 0.908f;
    uint32_t delayTimeSamples_ = 12000;

    BassVoice bass_{};
    PluckLeadVoice pluck_{};
    ArpVoice arp_{};
    HeroLeadVoice hero_{};
    DrumRack drums_{};
    AccentVoice accent_{};
    TablePulseVoice tablePulse_{};
    SmashChordVoice smashChord_{};
    FloorCadenceVoice floorCadence_{};

    dsp::SvfFilter bedFilterL_{};
    dsp::SvfFilter bedFilterR_{};
    dsp::SvfFilter drumSweepL_{};
    dsp::SvfFilter drumSweepR_{};

    std::array<float, kDelaySamples> delayBufL_{};
    std::array<float, kDelaySamples> delayBufR_{};
    uint32_t delayWriteIdx_ = 0;
    float delayLpL_ = 0.0f;
    float delayLpR_ = 0.0f;

    void UpdateControlRate(bool forceImmediate) {
        const float dtBlock = static_cast<float>(kControlRateSamples) / sampleRate_;

        // Pre-calcula decaimentos baseados em sampleRate_
        if (forceImmediate) {
            tableGrooveDecay_ = dsp::DecayFromTau(0.11f, sampleRate_);
            smashBurstDecay_ = dsp::DecayFromTau(0.55f, sampleRate_);
            bpmBoostDecay_ = dsp::DecayFromTau(2.50f, sampleRate_);
            bedDuckDecay_ = dsp::DecayFromTau(0.14f, sampleRate_);
            floorSweepAtkCoeff_ = dsp::SmoothCoeff(0.012f, 1.0f / sampleRate_);
            floorSweepRelDecay_ = dsp::DecayFromTau(0.65f, sampleRate_);
            delayLpCoeff_ = dsp::SmoothCoeff(1.0f / (dsp::kTwoPi * 2800.0f), 1.0f / sampleRate_);
            kickDecay_ = dsp::DecayFromTau(0.095f, sampleRate_);
            kickSweepDecay_ = dsp::DecayFromTau(0.022f, sampleRate_);
            snareToneDecay_ = dsp::DecayFromTau(0.045f, sampleRate_);
            snareNoiseDecay_ = dsp::DecayFromTau(0.065f, sampleRate_);
            tocTacDecay_ = dsp::DecayFromTau(0.008f, sampleRate_);
            heroPortaCoeff_ = dsp::SmoothCoeff(0.016f, 1.0f / sampleRate_);
            bassAttackInc_ = 1.0f / std::max(1.0f, 0.0025f * sampleRate_);
            pluckAttackInc_ = 1.0f / std::max(1.0f, 0.002f * sampleRate_);
            heroAttackInc_ = 1.0f / std::max(1.0f, 0.008f * sampleRate_);
            const float tocTheta = (-0.45f + 1.0f) * (0.25f * kPi);
            tocPanL_ = std::cos(tocTheta);
            tocPanR_ = std::sin(tocTheta);
            const float tacTheta = (0.45f + 1.0f) * (0.25f * kPi);
            tacPanL_ = std::cos(tacTheta);
            tacPanR_ = std::sin(tacTheta);

            drums_.snareSvf.SetCoeffs(2200.0f, 1.1f, sampleRate_);
            drums_.hatSvf.SetCoeffs(7200.0f, 0.9f, sampleRate_);
            drums_.tocSvf.SetCoeffs(1050.0f, 4.5f, sampleRate_);
            drums_.tacSvf.SetCoeffs(1420.0f, 4.5f, sampleRate_);
        }

        // Selecao de camada alvo conforme tabela da especificacao
        float tBass = 0.45f;
        float tTocTac = 0.45f;
        float tDrums = 0.0f;
        float tMenuHook = 0.0f;
        float tArp = 0.0f;
        float tHeroLead = 0.0f;
        float tCutoff = 520.0f;

        if (context_.inMenu) {
            tBass = 0.85f;
            tTocTac = 0.95f;
            tDrums = 0.65f;
            tMenuHook = 0.88f;
            tArp = 0.25f;
            tHeroLead = 0.00f;
            tCutoff = 3200.0f;
        } else if (context_.rallyCount >= 8 || context_.matchPoint) {
            tBass = 1.00f;
            tTocTac = 0.80f;
            tDrums = 1.00f;
            tMenuHook = 0.00f;
            tArp = 0.95f;
            tHeroLead = 0.92f;
            tCutoff = 4600.0f;
        } else if (context_.rallyCount >= 4) {
            tBass = 0.90f;
            tTocTac = 0.90f;
            tDrums = 0.92f;
            tMenuHook = 0.00f;
            tArp = 0.82f;
            tHeroLead = 0.00f;
            tCutoff = 2600.0f;
        } else if (context_.rallyCount >= 1) {
            tBass = 0.82f;
            tTocTac = 0.85f;
            tDrums = 0.75f;
            tMenuHook = 0.00f;
            tArp = 0.15f;
            tHeroLead = 0.00f;
            tCutoff = 1350.0f;
        } else {
            // Serve / Rally 0
            tBass = 0.45f;
            tTocTac = 0.45f;
            tDrums = 0.00f;
            tMenuHook = 0.00f;
            tArp = 0.00f;
            tHeroLead = 0.00f;
            tCutoff = 520.0f;
        }

        // Em Serve sem rally/match point, BPM relaxa suavemente para 118
        if (!context_.inMenu && context_.rallyCount == 0 && !context_.matchPoint) {
            rallyBpmTarget_ += (118.0f - rallyBpmTarget_) * dsp::SmoothCoeff(1.2f, dtBlock);
        }

        const float matchPointBoost = (!context_.inMenu && context_.matchPoint) ? 4.0f : 0.0f;
        targetBpm_ = context_.inMenu
            ? 126.0f
            : Clamp(rallyBpmTarget_ + matchPointBoost + bpmSmashBoost_, 118.0f, 146.0f);

        if (forceImmediate) {
            currentBpm_ = targetBpm_;
            gBass_ = tBass;
            gTocTac_ = tTocTac;
            gDrums_ = tDrums;
            gMenuHook_ = tMenuHook;
            gArp_ = tArp;
            gHeroLead_ = tHeroLead;
            smoothBaseCutoff_ = tCutoff;
        } else {
            currentBpm_ += (targetBpm_ - currentBpm_) * dsp::SmoothCoeff(0.45f, dtBlock);

            const float cUp = dsp::SmoothCoeff(0.16f, dtBlock);
            const float cDown = dsp::SmoothCoeff(0.42f, dtBlock);
            auto smoothLayer = [cUp, cDown](float& cur, float tgt) {
                cur += (tgt - cur) * ((tgt > cur) ? cUp : cDown);
            };
            smoothLayer(gBass_, tBass);
            smoothLayer(gTocTac_, tTocTac);
            smoothLayer(gDrums_, tDrums);
            smoothLayer(gMenuHook_, tMenuHook);
            smoothLayer(gArp_, tArp);
            smoothLayer(gHeroLead_, tHeroLead);
            smoothLayer(smoothBaseCutoff_, tCutoff);
        }

        // Delay em colcheia pontuada sincronizado ao BPM atual
        const uint32_t rawDelay = static_cast<uint32_t>(
            std::round((60.0f / std::max(60.0f, currentBpm_)) * 0.375f * sampleRate_));
        delayTimeSamples_ = std::max<uint32_t>(1024u, std::min<uint32_t>(kDelaySamples - 1u, rawDelay));

        // Atualiza coeficientes SVF em control-rate (3 kHz)
        const float sweepMult = 1.0f - 0.82f * Clamp(floorSweepEnv_, 0.0f, 1.0f);
        activeCutoffHz_ = Clamp((smoothBaseCutoff_ + smashCutoffBurstHz_) * sweepMult,
                                120.0f, 0.44f * sampleRate_);

        // Filtro do baixo abre com groove e TableBounce
        const bool isServeMode = (!context_.inMenu && context_.rallyCount == 0 && !context_.matchPoint);
        const float bassBaseCut = isServeMode ? 360.0f : 420.0f;
        const float bassEnvCut = (isServeMode ? 240.0f : 950.0f) * bass_.filtEnv;
        const float bassCutoff = Clamp((bassBaseCut + bassEnvCut + 420.0f * tableGrooveEnv_ +
                                        0.35f * smashCutoffBurstHz_) * sweepMult,
                                       110.0f, 0.42f * sampleRate_);
        bass_.svf.SetCoeffs(bassCutoff, 1.65f, sampleRate_);

        // Filtro global dos leitos & sweep de bateria no FloorBounce
        bedFilterL_.SetCoeffs(activeCutoffHz_, 0.72f, sampleRate_);
        bedFilterR_.SetCoeffs(activeCutoffHz_, 0.72f, sampleRate_);

        const float drumSweepHz = Clamp(15500.0f * sweepMult, 380.0f, 0.44f * sampleRate_);
        drumSweepL_.SetCoeffs(drumSweepHz, 0.707f, sampleRate_);
        drumSweepR_.SetCoeffs(drumSweepHz, 0.707f, sampleRate_);

        // Filtros das vozes melodicas
        pluck_.svf.SetCoeffs(Clamp((1400.0f + 2800.0f * pluck_.env) * sweepMult, 200.0f, 0.44f * sampleRate_),
                             0.95f, sampleRate_);
        arp_.svf.SetCoeffs(Clamp((1200.0f + 2400.0f * arp_.env + 0.5f * smashCutoffBurstHz_) * sweepMult,
                                 200.0f, 0.44f * sampleRate_),
                           1.10f, sampleRate_);
        const float heroCut = Clamp((2600.0f + 3200.0f * hero_.env + smashCutoffBurstHz_) * sweepMult,
                                    300.0f, 0.44f * sampleRate_);
        hero_.svf.SetCoeffs(heroCut, 1.15f, sampleRate_);

        if (accent_.active) {
            accent_.svf.SetCoeffs(Clamp(accent_.cutoffHz * sweepMult, 220.0f, 0.44f * sampleRate_),
                                  1.05f, sampleRate_);
        }
    }

    void TriggerStep(uint32_t bar, uint32_t step) {
        const bool isServeMode = (!context_.inMenu && context_.rallyCount == 0 && !context_.matchPoint);
        const bool isHeroMode = (!context_.inMenu && (context_.rallyCount >= 8 || context_.matchPoint));

        // 1. Baixo Synth
        const uint8_t bassToken = isServeMode ? kBassServe[step] : kBassGroove[step];
        if (bassToken != 0u) {
            uint8_t rootMidi = kBarBassRoots[bar];
            if (bar == 3u && step >= 8u) {
                rootMidi = 45u; // Am7 na segunda metade do compasso 4
            }
            float noteMidi = static_cast<float>(rootMidi);
            if (bassToken == 2u) noteMidi += 12.0f;
            else if (bassToken == 3u) noteMidi += 7.0f;

            bass_.freqHz = dsp::MidiToHz(noteMidi);
            bass_.env = 1.0f;
            bass_.filtEnv = 1.0f;
            bass_.attackEnv = 0.0f;
            bass_.decay = dsp::DecayFromTau(isServeMode ? 0.16f : 0.085f, sampleRate_);
            bass_.filtDecay = dsp::DecayFromTau(0.085f, sampleRate_);
        }

        // 2. Melodia Pluck do Menu Principal
        if (gMenuHook_ > 0.01f) {
            const uint8_t hookMidi = kMenuHook[bar][step];
            if (hookMidi != 0u) {
                pluck_.freqHz = dsp::MidiToHz(static_cast<float>(hookMidi));
                pluck_.env = 1.0f;
                pluck_.attack = 0.0f;
                pluck_.decay = dsp::DecayFromTau(0.14f, sampleRate_);
                pluck_.panSign = -pluck_.panSign;
                pluck_.pan = 0.32f * pluck_.panSign;
            }
        }

        // 3. Arpejo Anime (Menu sutil / Rally 4-7 / Hero Mode)
        if (gArp_ > 0.01f) {
            const uint8_t chordIdx = kArpPattern[step];
            float arpMidi = static_cast<float>(kBarChords[bar][chordIdx]);
            if (isHeroMode && (step & 1u) != 0u) {
                arpMidi += 12.0f;
            }
            arp_.freqHz = dsp::MidiToHz(arpMidi);
            arp_.env = 1.0f;
            arp_.decay = dsp::DecayFromTau(0.075f, sampleRate_);
            arp_.panSign = -arp_.panSign;
            arp_.pan = 0.28f * arp_.panSign;
        }

        // 4. Hero Lead Synth
        if (gHeroLead_ > 0.01f) {
            const uint8_t leadMidi = kHeroLead[bar][step];
            if (leadMidi != 0u) {
                hero_.targetFreqHz = dsp::MidiToHz(static_cast<float>(leadMidi));
                hero_.env = 1.0f;
                hero_.attack = 0.0f;
                hero_.decay = dsp::DecayFromTau(0.28f, sampleRate_);
            }
        }

        // 5. Bateria Eletronica
        if (gDrums_ > 0.01f) {
            if (kKickPattern[step] != 0u) {
                drums_.kickPhase = 0.0f;
                drums_.kickEnv = 1.0f;
                drums_.kickSweepEnv = 1.0f;
            }
            const uint8_t snareToken = kSnarePattern[step];
            if (snareToken != 0u) {
                const float g = (snareToken == 2u) ? 0.45f : 1.0f;
                drums_.snarePhase = 0.0f;
                drums_.snareToneEnv = 1.0f * g;
                drums_.snareNoiseEnv = 1.0f * g;
            }
            const uint8_t hatToken = kHatPattern[step];
            if (hatToken != 0u) {
                drums_.hatEnv = 1.0f;
                if (hatToken == 1u) {
                    drums_.hatDecay = dsp::DecayFromTau(0.022f, sampleRate_);
                    drums_.hatGain = 0.16f;
                } else if (hatToken == 2u) {
                    drums_.hatDecay = dsp::DecayFromTau(0.014f, sampleRate_);
                    drums_.hatGain = 0.075f;
                } else {
                    drums_.hatDecay = dsp::DecayFromTau(0.090f, sampleRate_);
                    drums_.hatGain = 0.22f;
                }
            }
        }

        // 6. Percussao ritmica "Toc-Tac" de Ping Pong
        if (gTocTac_ > 0.01f) {
            const uint8_t tt = kTocTacPattern[step];
            if (tt == 1u) {
                drums_.tocPhase = 0.0f;
                drums_.tocExciteEnv = 1.0f;
            } else if (tt == 2u) {
                drums_.tacPhase = 0.0f;
                drums_.tacExciteEnv = 1.0f;
            }
        }
    }

    void TriggerPaddleAccent(float intensity, float spinNorm, float pan, float sweetSpot) {
        const uint32_t bar = barIndex_;
        const uint32_t idx = (sweetSpot >= 0.75f)
            ? (3u + (accentStep_ % 5u))
            : (accentStep_ % 4u);

        // Combina notas do acorde do compasso com a escala pentatonica D menor
        const float noteMidi = (sweetSpot >= 0.75f)
            ? static_cast<float>(kPentatonicMidi[idx])
            : static_cast<float>(kBarChords[bar][idx]);

        accent_.active = true;
        accent_.phase = 0.0f;
        accent_.shimmerPhase = 0.0f;
        accent_.freqHz = dsp::MidiToHz(noteMidi);
        accent_.env = 1.0f;
        accent_.decay = dsp::DecayFromTau(0.11f + 0.06f * sweetSpot, sampleRate_);
        accent_.gain = (0.14f + 0.14f * intensity);
        accent_.shimmerGain = (spinNorm > 0.45f) ? (0.35f * spinNorm) : 0.0f;
        accent_.cutoffHz = (sweetSpot >= 0.75f)
            ? (2600.0f + 2200.0f * sweetSpot)
            : (1100.0f + 1200.0f * sweetSpot);
        accent_.pan = Clamp(pan * 0.50f, -0.60f, 0.60f);
        accent_.sampleIdx = 0;
        accent_.attackSamples = std::max<uint32_t>(16u, static_cast<uint32_t>(0.002f * sampleRate_));
        accent_.svf.SetCoeffs(accent_.cutoffHz, 1.05f, sampleRate_);

        accentStep_ += (spinNorm > 0.45f) ? 2u : 1u;
    }

    void TriggerTablePulse(float intensity, float pan) {
        tablePulse_.active = true;
        tablePulse_.phase = 0.0f;
        tablePulse_.env = 0.12f * (0.5f + 0.5f * intensity);
        tablePulse_.decay = dsp::DecayFromTau(0.025f, sampleRate_);
        tablePulse_.pan = Clamp(pan * 0.35f, -0.50f, 0.50f);
        tablePulse_.sampleIdx = 0;
        tablePulse_.sweepSamples = std::max<uint32_t>(64u, static_cast<uint32_t>(0.022f * sampleRate_));
    }

    void TriggerSmashChord(float intensity, float pan) {
        const uint32_t bar = barIndex_;
        const uint8_t root = kBarChords[bar][0];
        const uint8_t thirdOrFifth = kBarChords[bar][2];

        smashChord_.active = true;
        smashChord_.phase = {0.0f, 0.0f, 0.0f};
        smashChord_.freqHz[0] = dsp::MidiToHz(static_cast<float>(root));
        smashChord_.freqHz[1] = dsp::MidiToHz(static_cast<float>(thirdOrFifth));
        smashChord_.freqHz[2] = dsp::MidiToHz(static_cast<float>(root + 12));
        smashChord_.env = 1.0f;
        smashChord_.decay = dsp::DecayFromTau(0.14f, sampleRate_);
        smashChord_.gain = 0.34f * (0.70f + 0.30f * intensity);
        smashChord_.pan = Clamp(pan * 0.45f, -0.55f, 0.55f);
        smashChord_.sampleIdx = 0;
        smashChord_.attackSamples = std::max<uint32_t>(16u, static_cast<uint32_t>(0.002f * sampleRate_));
    }

    void TriggerFloorCadence(float intensity, float pan) {
        const bool alt = (floorAlternator_ & 1u) != 0u;
        floorAlternator_ += 1u;

        floorCadence_.active = true;
        floorCadence_.phase0 = 0.0f;
        floorCadence_.phase1 = 0.0f;
        floorCadence_.freq0Hz = dsp::MidiToHz(alt ? 69.0f : 65.0f); // A4 ou F4
        floorCadence_.freq1Hz = dsp::MidiToHz(62.0f);                // D4 resolutivo
        floorCadence_.env0 = 1.0f;
        floorCadence_.env1 = 1.0f;
        floorCadence_.decay = dsp::DecayFromTau(0.16f, sampleRate_);
        floorCadence_.gain = 0.22f * (0.65f + 0.35f * intensity);
        floorCadence_.pan = Clamp(pan * 0.30f, -0.45f, 0.45f);
        floorCadence_.sampleIdx = 0;
        floorCadence_.delay1Samples = std::max<uint32_t>(1u, static_cast<uint32_t>(0.115f * sampleRate_));
    }

    float SynthesizeBass() {
        if (bass_.env <= 1e-5f) return 0.0f;
        const float dt = Clamp(bass_.freqHz / sampleRate_, 1e-5f, 0.45f);
        const float osc = 0.62f * dsp::OscSaw(bass_.phase, dt) + 0.38f * dsp::OscSine(bass_.phase);
        dsp::AdvancePhase(bass_.phase, dt);

        bass_.attackEnv = std::min(1.0f, bass_.attackEnv + bassAttackInc_);
        const float filt = bass_.svf.ProcessLowpass(osc);
        const float out = filt * bass_.env * bass_.attackEnv * 0.42f;

        bass_.env = dsp::FlushDenormal(bass_.env * bass_.decay);
        bass_.filtEnv = dsp::FlushDenormal(bass_.filtEnv * bass_.filtDecay);
        return out;
    }

    float SynthesizePluck() {
        if (pluck_.env <= 1e-5f) return 0.0f;
        const float dt = Clamp(pluck_.freqHz / sampleRate_, 1e-5f, 0.45f);
        const float osc = 0.55f * dsp::OscPulse(pluck_.phase, dt, 0.28f) +
                          0.45f * dsp::OscTri(pluck_.phase);
        dsp::AdvancePhase(pluck_.phase, dt);

        pluck_.attack = std::min(1.0f, pluck_.attack + pluckAttackInc_);
        const float filt = pluck_.svf.ProcessLowpass(osc);
        const float out = filt * pluck_.env * pluck_.attack * 0.28f;
        pluck_.env = dsp::FlushDenormal(pluck_.env * pluck_.decay);
        return out;
    }

    float SynthesizeArp() {
        if (arp_.env <= 1e-5f) return 0.0f;
        const float dt = Clamp(arp_.freqHz / sampleRate_, 1e-5f, 0.45f);
        const float osc = 0.60f * dsp::OscPulse(arp_.phase, dt, 0.36f) +
                          0.40f * dsp::OscSaw(arp_.phase, dt);
        dsp::AdvancePhase(arp_.phase, dt);

        const float filt = arp_.svf.ProcessLowpass(osc);
        const float out = filt * arp_.env * 0.21f;
        arp_.env = dsp::FlushDenormal(arp_.env * arp_.decay);
        return out;
    }

    float SynthesizeHeroLead() {
        if (hero_.env <= 1e-5f) return 0.0f;

        // Portamento exponencial suave (tau = 16ms)
        hero_.currentFreqHz += (hero_.targetFreqHz - hero_.currentFreqHz) * heroPortaCoeff_;

        // Vibrato LFO 5.5 Hz (+/- 0.35%)
        const float vibDt = 5.5f / sampleRate_;
        dsp::AdvancePhase(hero_.vibPhase, vibDt);
        const float vibMult = 1.0f + 0.0035f * dsp::OscSine(hero_.vibPhase);

        // Osciladores duplos desafinados (+/- 4 cents -> ratio ~ 1.002313)
        constexpr float kDetuneRatio = 1.002313f;
        const float dtA = Clamp((hero_.currentFreqHz * vibMult * kDetuneRatio) / sampleRate_, 1e-5f, 0.45f);
        const float dtB = Clamp((hero_.currentFreqHz * vibMult / kDetuneRatio) / sampleRate_, 1e-5f, 0.45f);

        const float oscA = 0.65f * dsp::OscSaw(hero_.phaseA, dtA) +
                           0.35f * dsp::OscPulse(hero_.phaseA, dtA, 0.42f);
        const float oscB = 0.65f * dsp::OscSaw(hero_.phaseB, dtB) +
                           0.35f * dsp::OscPulse(hero_.phaseB, dtB, 0.42f);
        dsp::AdvancePhase(hero_.phaseA, dtA);
        dsp::AdvancePhase(hero_.phaseB, dtB);

        hero_.attack = std::min(1.0f, hero_.attack + heroAttackInc_);
        const float filt = hero_.svf.ProcessLowpass(0.5f * (oscA + oscB));
        const float out = filt * hero_.env * hero_.attack * 0.24f;
        hero_.env = dsp::FlushDenormal(hero_.env * hero_.decay);
        return out;
    }

    void SynthesizeDrums(float& outL, float& outR) {
        const float noise = dsp::NextNoise(rngState_);
        float drumsCenter = 0.0f;

        if (gDrums_ > 1e-4f || drums_.kickEnv > 1e-4f ||
            drums_.snareNoiseEnv > 1e-4f || drums_.hatEnv > 1e-4f) {
            // Kick: sweep 135 Hz -> 46 Hz (55ms) + tanh(1.4 * x)
            if (drums_.kickEnv > 1e-5f) {
                const float kFreq = 46.0f + (135.0f - 46.0f) * drums_.kickSweepEnv;
                const float kDt = Clamp(kFreq / sampleRate_, 1e-5f, 0.45f);
                const float kOsc = std::tanh(1.4f * dsp::OscSine(drums_.kickPhase));
                dsp::AdvancePhase(drums_.kickPhase, kDt);
                drumsCenter += kOsc * drums_.kickEnv * 0.44f;
                drums_.kickEnv = dsp::FlushDenormal(drums_.kickEnv * kickDecay_);
                drums_.kickSweepEnv = dsp::FlushDenormal(drums_.kickSweepEnv * kickSweepDecay_);
            }

            // Snare: corpo 185 Hz + ruido BP 2200 Hz
            if (drums_.snareToneEnv > 1e-5f || drums_.snareNoiseEnv > 1e-5f) {
                const float sDt = Clamp(185.0f / sampleRate_, 1e-5f, 0.45f);
                const float sTone = dsp::OscSine(drums_.snarePhase) * drums_.snareToneEnv * 0.18f;
                dsp::AdvancePhase(drums_.snarePhase, sDt);
                const float sNoise = drums_.snareSvf.ProcessBandpass(noise) * drums_.snareNoiseEnv * 0.24f;
                drumsCenter += (sTone + sNoise);
                drums_.snareToneEnv = dsp::FlushDenormal(drums_.snareToneEnv * snareToneDecay_);
                drums_.snareNoiseEnv = dsp::FlushDenormal(drums_.snareNoiseEnv * snareNoiseDecay_);
            }

            // Hi-Hat: ruido HP 7200 Hz
            if (drums_.hatEnv > 1e-5f) {
                const float hNoise = drums_.hatSvf.ProcessHighpass(noise);
                drumsCenter += hNoise * drums_.hatEnv * drums_.hatGain;
                drums_.hatEnv = dsp::FlushDenormal(drums_.hatEnv * drums_.hatDecay);
            }
        }

        // Percussao "Toc-Tac" de bolinha (1050 Hz L / 1420 Hz R)
        float tocL = 0.0f, tocR = 0.0f;
        if (drums_.tocExciteEnv > 1e-5f || std::fabs(drums_.tocSvf.ic1eq) > 1e-6f) {
            const float dtToc = 1050.0f / sampleRate_;
            const float exc = (0.70f * dsp::OscTri(drums_.tocPhase) + 0.30f * noise) * drums_.tocExciteEnv;
            dsp::AdvancePhase(drums_.tocPhase, dtToc);
            const float toc = drums_.tocSvf.ProcessBandpass(exc) * 0.17f * gTocTac_;
            tocL = toc * tocPanL_;
            tocR = toc * tocPanR_;
            drums_.tocExciteEnv = dsp::FlushDenormal(drums_.tocExciteEnv * tocTacDecay_);
        }

        float tacL = 0.0f, tacR = 0.0f;
        if (drums_.tacExciteEnv > 1e-5f || std::fabs(drums_.tacSvf.ic1eq) > 1e-6f) {
            const float dtTac = 1420.0f / sampleRate_;
            const float exc = (0.70f * dsp::OscTri(drums_.tacPhase) + 0.30f * noise) * drums_.tacExciteEnv;
            dsp::AdvancePhase(drums_.tacPhase, dtTac);
            const float tac = drums_.tacSvf.ProcessBandpass(exc) * 0.17f * gTocTac_;
            tacL = tac * tacPanL_;
            tacR = tac * tacPanR_;
            drums_.tacExciteEnv = dsp::FlushDenormal(drums_.tacExciteEnv * tocTacDecay_);
        }

        const float dScaled = drumsCenter * gDrums_;
        outL = dScaled + tocL + tacL;
        outR = dScaled + tocR + tacR;
    }

    float SynthesizeAccent() {
        const float dt = Clamp(accent_.freqHz / sampleRate_, 1e-5f, 0.45f);
        const float osc = 0.55f * dsp::OscPulse(accent_.phase, dt, 0.32f) +
                          0.45f * dsp::OscTri(accent_.phase);
        dsp::AdvancePhase(accent_.phase, dt);

        float shim = 0.0f;
        if (accent_.shimmerGain > 0.0f) {
            const float sDt = Clamp((accent_.freqHz * 2.0f) / sampleRate_, 1e-5f, 0.45f);
            shim = dsp::OscSine(accent_.shimmerPhase) * accent_.shimmerGain;
            dsp::AdvancePhase(accent_.shimmerPhase, sDt);
        }

        const float atk = (accent_.sampleIdx < accent_.attackSamples)
            ? (static_cast<float>(accent_.sampleIdx + 1u) / static_cast<float>(accent_.attackSamples))
            : 1.0f;
        const float filt = accent_.svf.ProcessLowpass(osc + shim);
        const float out = filt * accent_.env * atk * accent_.gain;

        accent_.env = dsp::FlushDenormal(accent_.env * accent_.decay);
        accent_.sampleIdx += 1u;
        if (accent_.env <= 1e-4f) {
            accent_.active = false;
        }
        return out;
    }

    float SynthesizeTablePulse() {
        const float t = (tablePulse_.sampleIdx < tablePulse_.sweepSamples)
            ? (static_cast<float>(tablePulse_.sampleIdx) / static_cast<float>(tablePulse_.sweepSamples))
            : 1.0f;
        const float freq = 145.0f + (85.0f - 145.0f) * t;
        const float dt = Clamp(freq / sampleRate_, 1e-5f, 0.45f);
        const float out = dsp::OscSine(tablePulse_.phase) * tablePulse_.env;
        dsp::AdvancePhase(tablePulse_.phase, dt);

        tablePulse_.env = dsp::FlushDenormal(tablePulse_.env * tablePulse_.decay);
        tablePulse_.sampleIdx += 1u;
        if (tablePulse_.env <= 1e-4f) {
            tablePulse_.active = false;
        }
        return out;
    }

    float SynthesizeSmashChord() {
        float sum = 0.0f;
        for (uint32_t i = 0; i < 3u; ++i) {
            const float dt = Clamp(smashChord_.freqHz[i] / sampleRate_, 1e-5f, 0.45f);
            sum += 0.65f * dsp::OscSaw(smashChord_.phase[i], dt) +
                   0.35f * dsp::OscPulse(smashChord_.phase[i], dt, 0.35f);
            dsp::AdvancePhase(smashChord_.phase[i], dt);
        }
        const float atk = (smashChord_.sampleIdx < smashChord_.attackSamples)
            ? (static_cast<float>(smashChord_.sampleIdx + 1u) / static_cast<float>(smashChord_.attackSamples))
            : 1.0f;
        const float out = (sum * (1.0f / 3.0f)) * smashChord_.env * atk * smashChord_.gain;

        smashChord_.env = dsp::FlushDenormal(smashChord_.env * smashChord_.decay);
        smashChord_.sampleIdx += 1u;
        if (smashChord_.env <= 1e-4f) {
            smashChord_.active = false;
        }
        return out;
    }

    float SynthesizeFloorCadence() {
        float sum = 0.0f;

        if (floorCadence_.env0 > 1e-4f) {
            const float dt0 = Clamp(floorCadence_.freq0Hz / sampleRate_, 1e-5f, 0.45f);
            const float s0 = 0.55f * dsp::OscTri(floorCadence_.phase0) +
                             0.45f * dsp::OscSine(floorCadence_.phase0);
            dsp::AdvancePhase(floorCadence_.phase0, dt0);
            sum += s0 * floorCadence_.env0;
            floorCadence_.env0 = dsp::FlushDenormal(floorCadence_.env0 * floorCadence_.decay);
        }

        if (floorCadence_.sampleIdx >= floorCadence_.delay1Samples && floorCadence_.env1 > 1e-4f) {
            const float dt1 = Clamp(floorCadence_.freq1Hz / sampleRate_, 1e-5f, 0.45f);
            const float s1 = 0.55f * dsp::OscTri(floorCadence_.phase1) +
                             0.45f * dsp::OscSine(floorCadence_.phase1);
            dsp::AdvancePhase(floorCadence_.phase1, dt1);
            sum += s1 * floorCadence_.env1;
            floorCadence_.env1 = dsp::FlushDenormal(floorCadence_.env1 * floorCadence_.decay);
        }

        floorCadence_.sampleIdx += 1u;
        if (floorCadence_.env0 <= 1e-4f && floorCadence_.env1 <= 1e-4f &&
            floorCadence_.sampleIdx > floorCadence_.delay1Samples) {
            floorCadence_.active = false;
        }
        return sum * floorCadence_.gain;
    }
};

} // namespace hpp
