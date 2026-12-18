#include "Settings.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace hpp {
namespace {

constexpr const char* kConfigFileName = "hero_ping_pong_v1.cfg";
constexpr size_t kMaxLineBytes = 256;
constexpr int kMaxLines = 256;

float SanitizeFloat(float value, float fallback, float minVal, float maxVal) {
    if (!std::isfinite(value)) {
        return fallback;
    }
    return Clamp(value, minVal, maxVal);
}

float SanitizeRefreshRate(float hz, float fallback) {
    if (!std::isfinite(hz)) {
        return fallback;
    }
    constexpr std::array<float, 4> kValidRates = {72.0f, 80.0f, 90.0f, 120.0f};
    float best = kValidRates[0];
    float bestDiff = std::fabs(hz - best);
    for (size_t i = 1; i < kValidRates.size(); ++i) {
        const float diff = std::fabs(hz - kValidRates[i]);
        if (diff < bestDiff) {
            bestDiff = diff;
            best = kValidRates[i];
        }
    }
    return best;
}

uint8_t SanitizeMsaa(uint8_t samples) {
    if (samples <= 1) return 1;
    if (samples <= 2) return 2;
    return 4;
}

template <typename EnumT>
EnumT SanitizeEnum(EnumT value, uint8_t maxValue, EnumT fallback) {
    const uint8_t raw = static_cast<uint8_t>(value);
    return (raw <= maxValue) ? value : fallback;
}

std::string JoinPath(const char* dir, const char* fileName) {
    std::string path(dir);
    if (!path.empty() && path.back() != '/' && path.back() != '\\') {
        path.push_back('/');
    }
    path.append(fileName);
    return path;
}

std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

bool ParseFloatStrict(const std::string& str, float& outVal) {
    if (str.empty()) return false;
    char* endPtr = nullptr;
    const float val = std::strtof(str.c_str(), &endPtr);
    if (endPtr == str.c_str() || *endPtr != '\0' || !std::isfinite(val)) {
        return false;
    }
    outVal = val;
    return true;
}

bool ParseIntStrict(const std::string& str, int& outVal) {
    if (str.empty()) return false;
    char* endPtr = nullptr;
    const long val = std::strtol(str.c_str(), &endPtr, 10);
    if (endPtr == str.c_str() || *endPtr != '\0') {
        return false;
    }
    if (val < -1000000L || val > 1000000L) {
        return false;
    }
    outVal = static_cast<int>(val);
    return true;
}

bool ParseBoolStrict(const std::string& str, bool& outVal) {
    if (str == "1" || str == "true" || str == "TRUE") {
        outVal = true;
        return true;
    }
    if (str == "0" || str == "false" || str == "FALSE") {
        outVal = false;
        return true;
    }
    return false;
}

void ApplyKeyValue(const std::string& key, const std::string& val, GameSettings& s) {
    float f = 0.0f;
    int i = 0;
    bool b = false;

    if (key == "refreshRateHz" && ParseFloatStrict(val, f)) {
        s.refreshRateHz = f;
    } else if (key == "resolutionScale" && ParseFloatStrict(val, f)) {
        s.resolutionScale = f;
    } else if (key == "msaaSamples" && ParseIntStrict(val, i)) {
        s.msaaSamples = static_cast<uint8_t>(std::clamp(i, 1, 4));
    } else if (key == "foveation" && ParseIntStrict(val, i)) {
        s.foveation = static_cast<FoveationMode>(std::clamp(i, 0, 255));
    } else if (key == "cpuLevel" && ParseIntStrict(val, i)) {
        s.cpuLevel = static_cast<PerfLevel>(std::clamp(i, 0, 255));
    } else if (key == "gpuLevel" && ParseIntStrict(val, i)) {
        s.gpuLevel = static_cast<PerfLevel>(std::clamp(i, 0, 255));
    } else if (key == "colorSpace" && ParseIntStrict(val, i)) {
        s.colorSpace = static_cast<ColorSpaceMode>(std::clamp(i, 0, 255));
    } else if (key == "visualPreset" && ParseIntStrict(val, i)) {
        s.visualPreset = static_cast<VisualPreset>(std::clamp(i, 0, 255));
    } else if (key == "animeOutlines" && ParseBoolStrict(val, b)) {
        s.animeOutlines = b;
    } else if (key == "animeSpeedLines" && ParseBoolStrict(val, b)) {
        s.animeSpeedLines = b;
    } else if (key == "animeBallTrail" && ParseBoolStrict(val, b)) {
        s.animeBallTrail = b;
    } else if (key == "tableHeight" && ParseFloatStrict(val, f)) {
        s.tableHeight = f;
    } else if (key == "spinMultiplier" && ParseFloatStrict(val, f)) {
        s.spinMultiplier = f;
    } else if (key == "airDragScale" && ParseFloatStrict(val, f)) {
        s.airDragScale = f;
    } else if (key == "ballSpeedScale" && ParseFloatStrict(val, f)) {
        s.ballSpeedScale = f;
    } else if (key == "slowMoMode" && ParseIntStrict(val, i)) {
        s.slowMoMode = static_cast<uint8_t>(std::clamp(i, 0, 255));
    } else if (key == "autoHighlightReplay" && ParseBoolStrict(val, b)) {
        s.autoHighlightReplay = b;
    } else if (key == "showShotHud" && ParseBoolStrict(val, b)) {
        s.showShotHud = b;
    } else if (key == "glassInfinite" && ParseBoolStrict(val, b)) {
        s.glassInfinite = b;
    } else if (key == "glassDropSpeed" && ParseIntStrict(val, i)) {
        s.glassDropSpeed = static_cast<uint8_t>(Clamp(i, 0, 2));
    } else if (key == "infiniteHero" && ParseBoolStrict(val, b)) {
        s.infiniteHero = b;
    } else if (key == "oneControllerMode" && ParseBoolStrict(val, b)) {
        s.oneControllerMode = b;
    } else if (key == "dominantHand" && ParseIntStrict(val, i)) {
        s.dominantHand = static_cast<Hand>(std::clamp(i, 0, 255));
    } else if (key == "gripStyle" && ParseIntStrict(val, i)) {
        s.gripStyle = static_cast<GripStyle>(std::clamp(i, 0, 255));
    } else if (key == "rubberType" && ParseIntStrict(val, i)) {
        s.rubberType = static_cast<RubberType>(std::clamp(i, 0, 255));
    } else if (key == "dualPaddleMode" && ParseBoolStrict(val, b)) {
        s.dualPaddleMode = b;
    } else if (key == "handTrackingEnabled" && ParseBoolStrict(val, b)) {
        s.handTrackingEnabled = b;
    } else if (key == "gripPitchOffsetDeg" && ParseFloatStrict(val, f)) {
        s.gripPitchOffsetDeg = f;
    } else if (key == "gripYawOffsetDeg" && ParseFloatStrict(val, f)) {
        s.gripYawOffsetDeg = f;
    } else if (key == "gripRollOffsetDeg" && ParseFloatStrict(val, f)) {
        s.gripRollOffsetDeg = f;
    } else if (key == "masterVolume" && ParseFloatStrict(val, f)) {
        s.masterVolume = f;
    } else if (key == "sfxVolume" && ParseFloatStrict(val, f)) {
        s.sfxVolume = f;
    } else if (key == "musicVolume" && ParseFloatStrict(val, f)) {
        s.musicVolume = f;
    } else if (key == "musicEnabled" && ParseBoolStrict(val, b)) {
        s.musicEnabled = b;
    } else if (key == "muteAudio" && ParseBoolStrict(val, b)) {
        s.muteAudio = b;
    } else if (key == "hapticsEnabled" && ParseBoolStrict(val, b)) {
        s.hapticsEnabled = b;
    } else if (key == "gameMode" && ParseIntStrict(val, i)) {
        s.gameMode = static_cast<GameMode>(std::clamp(i, 0, 255));
    } else if (key == "opponent" && ParseIntStrict(val, i)) {
        s.opponent = static_cast<OpponentId>(std::clamp(i, 0, 255));
    } else if (key == "machineFeed" && ParseIntStrict(val, i)) {
        s.machineFeed = static_cast<BallFeedType>(std::clamp(i, 0, 255));
    } else if (key == "botReturnStyle" && ParseIntStrict(val, i)) {
        s.botReturnStyle = static_cast<BotReturnStyle>(std::clamp(i, 0, 255));
    } else if (key == "machineIntervalSec" && ParseFloatStrict(val, f)) {
        s.machineIntervalSec = f;
    } else if (key == "setsToWin" && ParseIntStrict(val, i)) {
        s.setsToWin = static_cast<uint8_t>(std::clamp(i, 0, 255));
    } else if (key == "bestTopSpeedKmh" && ParseFloatStrict(val, f)) {
        s.bestTopSpeedKmh = f;
    } else if (key == "bestRallyEver" && ParseIntStrict(val, i)) {
        s.bestRallyEver = static_cast<uint16_t>(std::clamp(i, 0, 9999));
    } else if (key == "bestTargetWave" && ParseIntStrict(val, i)) {
        s.bestTargetWave = static_cast<uint32_t>(std::clamp(i, 0, 999));
    }
}

} // namespace

GameSettings SettingsStore::Sanitize(const GameSettings& raw) {
    const GameSettings def{};
    GameSettings out = raw;

    out.refreshRateHz = SanitizeRefreshRate(raw.refreshRateHz, def.refreshRateHz);
    out.resolutionScale = SanitizeFloat(raw.resolutionScale, def.resolutionScale, 0.8f, 1.4f);
    out.msaaSamples = SanitizeMsaa(raw.msaaSamples);
    out.foveation = SanitizeEnum(raw.foveation, static_cast<uint8_t>(FoveationMode::Dynamic), def.foveation);
    out.cpuLevel = SanitizeEnum(raw.cpuLevel, static_cast<uint8_t>(PerfLevel::Boost), def.cpuLevel);
    out.gpuLevel = SanitizeEnum(raw.gpuLevel, static_cast<uint8_t>(PerfLevel::Boost), def.gpuLevel);
    out.colorSpace = SanitizeEnum(raw.colorSpace, static_cast<uint8_t>(ColorSpaceMode::Rec709), def.colorSpace);

    out.visualPreset = SanitizeEnum(raw.visualPreset, static_cast<uint8_t>(VisualPreset::SuperhotCrystal), def.visualPreset);

    out.tableHeight = SanitizeFloat(raw.tableHeight, def.tableHeight, 0.65f, 0.90f);
    out.spinMultiplier = SanitizeFloat(raw.spinMultiplier, def.spinMultiplier, 0.7f, 1.3f);
    out.airDragScale = SanitizeFloat(raw.airDragScale, def.airDragScale, 0.8f, 1.2f);
    out.ballSpeedScale = SanitizeFloat(raw.ballSpeedScale, def.ballSpeedScale, 0.50f, 1.20f);
    out.slowMoMode = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(raw.slowMoMode), 0, 2));

    out.dominantHand = SanitizeEnum(raw.dominantHand, static_cast<uint8_t>(Hand::Right), def.dominantHand);
    out.gripStyle = SanitizeEnum(raw.gripStyle, static_cast<uint8_t>(GripStyle::Penhold), def.gripStyle);
    out.rubberType = SanitizeEnum(raw.rubberType, static_cast<uint8_t>(RubberType::SpeedMonster), def.rubberType);
    out.gripPitchOffsetDeg = SanitizeFloat(raw.gripPitchOffsetDeg, def.gripPitchOffsetDeg, -45.0f, 45.0f);
    out.gripYawOffsetDeg = SanitizeFloat(raw.gripYawOffsetDeg, def.gripYawOffsetDeg, -45.0f, 45.0f);
    out.gripRollOffsetDeg = SanitizeFloat(raw.gripRollOffsetDeg, def.gripRollOffsetDeg, -45.0f, 45.0f);

    out.masterVolume = SanitizeFloat(raw.masterVolume, def.masterVolume, 0.0f, 1.0f);
    out.sfxVolume = SanitizeFloat(raw.sfxVolume, def.sfxVolume, 0.0f, 1.0f);
    out.musicVolume = SanitizeFloat(raw.musicVolume, def.musicVolume, 0.0f, 1.0f);

    out.gameMode = SanitizeEnum(raw.gameMode, static_cast<uint8_t>(GameMode::SuperhotTime), def.gameMode);
    out.opponent = SanitizeEnum(raw.opponent, static_cast<uint8_t>(OpponentId::Kong), def.opponent);
    out.machineFeed = SanitizeEnum(raw.machineFeed, static_cast<uint8_t>(BallFeedType::RandomMix), def.machineFeed);
    out.botReturnStyle = SanitizeEnum(raw.botReturnStyle, static_cast<uint8_t>(BotReturnStyle::Mixed), def.botReturnStyle);
    out.machineIntervalSec = SanitizeFloat(raw.machineIntervalSec, def.machineIntervalSec, 0.7f, 3.0f);
    out.setsToWin = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(raw.setsToWin), 1, 3));
    out.bestTopSpeedKmh = SanitizeFloat(raw.bestTopSpeedKmh, def.bestTopSpeedKmh, 0.0f, 350.0f);
    out.bestRallyEver = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(raw.bestRallyEver), 0, 9999));
    out.bestTargetWave = static_cast<uint32_t>(std::clamp<uint32_t>(raw.bestTargetWave, 0u, 999u));

    return out;
}

bool SettingsStore::Load(const char* internalDataDir, GameSettings& outSettings) {
    outSettings = Sanitize(GameSettings{});
    if (internalDataDir == nullptr || internalDataDir[0] == '\0') {
        return false;
    }

    const std::string cfgPath = JoinPath(internalDataDir, kConfigFileName);
    FILE* f = std::fopen(cfgPath.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }

    GameSettings parsed = outSettings;
    char buf[kMaxLineBytes];
    int lineCount = 0;

    while (lineCount < kMaxLines && std::fgets(buf, sizeof(buf), f) != nullptr) {
        ++lineCount;
        const size_t len = std::strlen(buf);
        const bool truncated = (len == sizeof(buf) - 1 && buf[len - 1] != '\n');
        if (truncated) {
            constexpr size_t kMaxDrainBytes = 4096;
            size_t drained = 0;
            int ch = 0;
            bool foundEol = false;
            while (drained < kMaxDrainBytes) {
                ch = std::fgetc(f);
                if (ch == EOF) {
                    foundEol = true;
                    break;
                }
                ++drained;
                if (ch == '\n') {
                    foundEol = true;
                    break;
                }
            }
            if (!foundEol) {
                break;
            }
            continue;
        }

        const std::string line = Trim(std::string(buf, len));
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }

        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) {
            continue;
        }

        const std::string key = Trim(line.substr(0, eq));
        const std::string val = Trim(line.substr(eq + 1));
        ApplyKeyValue(key, val, parsed);
    }

    std::fclose(f);
    outSettings = Sanitize(parsed);
    return true;
}

bool SettingsStore::Save(const char* internalDataDir, const GameSettings& settings) {
    if (internalDataDir == nullptr || internalDataDir[0] == '\0') {
        return false;
    }

    const GameSettings s = Sanitize(settings);
    const std::string cfgPath = JoinPath(internalDataDir, kConfigFileName);
    const std::string tmpPath = cfgPath + ".tmp";

    FILE* f = std::fopen(tmpPath.c_str(), "wb");
    if (f == nullptr) {
        return false;
    }

    const int written = std::fprintf(
        f,
        "# Hero Ping Pong VR Config v1\n"
        "refreshRateHz=%.2f\n"
        "resolutionScale=%.3f\n"
        "msaaSamples=%u\n"
        "foveation=%u\n"
        "cpuLevel=%u\n"
        "gpuLevel=%u\n"
        "colorSpace=%u\n"
        "visualPreset=%u\n"
        "animeOutlines=%d\n"
        "animeSpeedLines=%d\n"
        "animeBallTrail=%d\n"
        "tableHeight=%.4f\n"
        "spinMultiplier=%.3f\n"
        "airDragScale=%.3f\n"
        "ballSpeedScale=%.2f\n"
        "slowMoMode=%u\n"
        "autoHighlightReplay=%d\n"
        "showShotHud=%d\n"
        "glassInfinite=%d\n"
        "glassDropSpeed=%u\n"
        "infiniteHero=%d\n"
        "oneControllerMode=%d\n"
        "dominantHand=%u\n"
        "gripStyle=%u\n"
        "rubberType=%u\n"
        "dualPaddleMode=%d\n"
        "handTrackingEnabled=%d\n"
        "gripPitchOffsetDeg=%.2f\n"
        "gripYawOffsetDeg=%.2f\n"
        "gripRollOffsetDeg=%.2f\n"
        "masterVolume=%.3f\n"
        "sfxVolume=%.3f\n"
        "musicVolume=%.3f\n"
        "musicEnabled=%d\n"
        "muteAudio=%d\n"
        "hapticsEnabled=%d\n"
        "gameMode=%u\n"
        "opponent=%u\n"
        "machineFeed=%u\n"
        "botReturnStyle=%u\n"
        "machineIntervalSec=%.3f\n"
        "setsToWin=%u\n"
        "bestTopSpeedKmh=%.2f\n"
        "bestRallyEver=%u\n"
        "bestTargetWave=%u\n",
        static_cast<double>(s.refreshRateHz),
        static_cast<double>(s.resolutionScale),
        static_cast<unsigned>(s.msaaSamples),
        static_cast<unsigned>(s.foveation),
        static_cast<unsigned>(s.cpuLevel),
        static_cast<unsigned>(s.gpuLevel),
        static_cast<unsigned>(s.colorSpace),
        static_cast<unsigned>(s.visualPreset),
        s.animeOutlines ? 1 : 0,
        s.animeSpeedLines ? 1 : 0,
        s.animeBallTrail ? 1 : 0,
        static_cast<double>(s.tableHeight),
        static_cast<double>(s.spinMultiplier),
        static_cast<double>(s.airDragScale),
        static_cast<double>(s.ballSpeedScale),
        static_cast<unsigned>(s.slowMoMode),
        s.autoHighlightReplay ? 1 : 0,
        s.showShotHud ? 1 : 0,
        s.glassInfinite ? 1 : 0,
        static_cast<unsigned>(s.glassDropSpeed),
        s.infiniteHero ? 1 : 0,
        s.oneControllerMode ? 1 : 0,
        static_cast<unsigned>(s.dominantHand),
        static_cast<unsigned>(s.gripStyle),
        static_cast<unsigned>(s.rubberType),
        s.dualPaddleMode ? 1 : 0,
        s.handTrackingEnabled ? 1 : 0,
        static_cast<double>(s.gripPitchOffsetDeg),
        static_cast<double>(s.gripYawOffsetDeg),
        static_cast<double>(s.gripRollOffsetDeg),
        static_cast<double>(s.masterVolume),
        static_cast<double>(s.sfxVolume),
        static_cast<double>(s.musicVolume),
        s.musicEnabled ? 1 : 0,
        s.muteAudio ? 1 : 0,
        s.hapticsEnabled ? 1 : 0,
        static_cast<unsigned>(s.gameMode),
        static_cast<unsigned>(s.opponent),
        static_cast<unsigned>(s.machineFeed),
        static_cast<unsigned>(s.botReturnStyle),
        static_cast<double>(s.machineIntervalSec),
        static_cast<unsigned>(s.setsToWin),
        static_cast<double>(s.bestTopSpeedKmh),
        static_cast<unsigned>(s.bestRallyEver),
        static_cast<unsigned>(s.bestTargetWave));

    const bool flushOk = (std::fflush(f) == 0);
    const bool closeOk = (std::fclose(f) == 0);
    if (written <= 0 || !flushOk || !closeOk) {
        std::remove(tmpPath.c_str());
        return false;
    }

    if (std::rename(tmpPath.c_str(), cfgPath.c_str()) != 0) {
#ifdef _WIN32
        std::remove(cfgPath.c_str());
        if (std::rename(tmpPath.c_str(), cfgPath.c_str()) == 0) {
            return true;
        }
#endif
        std::remove(tmpPath.c_str());
        return false;
    }

    return true;
}

} // namespace hpp
