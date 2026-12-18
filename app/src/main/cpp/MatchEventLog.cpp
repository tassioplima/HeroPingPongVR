#include "MatchEventLog.h"

#include <cmath>
#include <cstring>

namespace hpp {

namespace {

// Copia o texto escapando para string JSON (sem aspas externas)
void JsonEscape(const char* in, char* out, size_t outSize) {
    size_t o = 0;
    for (size_t i = 0; in && in[i] != '\0' && o + 7 < outSize; ++i) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = static_cast<char>(c);
        } else if (c < 0x20) {
            o += static_cast<size_t>(std::snprintf(out + o, outSize - o, "\\u%04x", c));
        } else {
            out[o++] = static_cast<char>(c);
        }
    }
    out[o] = '\0';
}

float Finite(float v) { return std::isfinite(v) ? v : 0.0f; }

} // namespace

const char* MatchEventLog::ModeName(GameMode mode) {
    switch (mode) {
        case GameMode::Match:           return "MATCH";
        case GameMode::TrainingMachine: return "MACHINE";
        case GameMode::EndlessRally:    return "RALLY";
        case GameMode::SmashPractice:   return "ATTACK";
        case GameMode::ServeBot:        return "SERVE BOT";
        case GameMode::TargetSmash:     return "BREAK GLASS";
        case GameMode::SuperhotTime:    return "SUPERHOT";
        case GameMode::HeroMode:        return "HERO MODE";
    }
    return "MATCH";
}

const char* MatchEventLog::SpinName(SpinClass sc) {
    switch (sc) {
        case SpinClass::Topspin:  return "TOPSPIN";
        case SpinClass::Backspin: return "BACKSPIN";
        case SpinClass::Sidespin: return "SIDESPIN";
        default:                  return "FLAT";
    }
}

bool MatchEventLog::Open(const char* dir, int64_t epochMs, int32_t tzOffsetSec, const char* localStamp,
                         const char* version) {
    Close();
    if (dir == nullptr || dir[0] == '\0' || localStamp == nullptr) {
        return false;
    }
    path_ = std::string(dir) + "/hpp_events_" + localStamp + ".jsonl";
    file_ = std::fopen(path_.c_str(), "w");
    if (file_ == nullptr) {
        path_.clear();
        return false;
    }
    char ver[48];
    JsonEscape(version ? version : "", ver, sizeof(ver));
    char line[192];
    std::snprintf(line, sizeof(line), "{\"t\":%lld,\"ev\":\"session\",\"tz\":%d,\"local\":\"%s\",\"ver\":\"%s\"}",
                  static_cast<long long>(epochMs), static_cast<int>(tzOffsetSec), localStamp, ver);
    WriteRaw(line);
    std::fflush(file_);
    hasPrev_ = false;
    return true;
}

void MatchEventLog::Close() {
    if (file_ != nullptr) {
        std::fflush(file_);
        std::fclose(file_);
        file_ = nullptr;
    }
}

void MatchEventLog::WriteRaw(const char* line) {
    if (file_ == nullptr) return;
    std::fputs(line, file_);
    std::fputc('\n', file_);
    ++linesSinceFlush_;
}

void MatchEventLog::WriteState(const MatchState& m, int64_t t) {
    char line[256];
    std::snprintf(line, sizeof(line),
                  "{\"t\":%lld,\"ev\":\"state\",\"mode\":\"%s\",\"ps\":%u,\"as\":%u,\"pset\":%u,\"aset\":%u,"
                  "\"rally\":%u,\"best\":%u,\"top\":%.1f,\"wave\":%u,\"hits\":%u,\"att\":%u}",
                  static_cast<long long>(t), ModeName(m.mode),
                  static_cast<unsigned>(m.playerScore), static_cast<unsigned>(m.aiScore),
                  static_cast<unsigned>(m.playerSets), static_cast<unsigned>(m.aiSets),
                  static_cast<unsigned>(m.currentRally), static_cast<unsigned>(m.bestRally),
                  static_cast<double>(Finite(m.sessionTopShotKmh)),
                  static_cast<unsigned>(m.currentTargetWave),
                  static_cast<unsigned>(m.trainingHits), static_cast<unsigned>(m.trainingAttempts));
    WriteRaw(line);
}

void MatchEventLog::Observe(const MatchState& m, bool menuOpen, int64_t t) {
    if (file_ == nullptr) return;
    char line[256];
    bool important = false;

    if (!hasPrev_) {
        WriteState(m, t);
        hasPrev_ = true;
        prev_ = m;
        prevMenuOpen_ = menuOpen;
        std::fflush(file_);
        return;
    }

    if (m.myShotSerial != prev_.myShotSerial) {
        std::snprintf(line, sizeof(line),
                      "{\"t\":%lld,\"ev\":\"shot\",\"kmh\":%.1f,\"rpm\":%.0f,\"spin\":\"%s\",\"serve\":%d,"
                      "\"hero\":%d,\"top\":%.1f,\"maxrpm\":%.0f}",
                      static_cast<long long>(t), static_cast<double>(Finite(m.myLastShotKmh)),
                      static_cast<double>(Finite(m.myLastShotRpm)), SpinName(m.myLastSpinClass),
                      m.myLastShotWasServe ? 1 : 0, m.heroTimeActive ? 1 : 0,
                      static_cast<double>(Finite(m.sessionTopShotKmh)), static_cast<double>(Finite(m.sessionTopRpm)));
        WriteRaw(line);
        important = true;
    }

    if (m.playerScore != prev_.playerScore || m.aiScore != prev_.aiScore || m.playerSets != prev_.playerSets ||
        m.aiSets != prev_.aiSets || m.mode != prev_.mode || m.currentRally != prev_.currentRally ||
        m.currentTargetWave != prev_.currentTargetWave || m.trainingHits != prev_.trainingHits) {
        WriteState(m, t);
        important = true;
    }

    if (std::strncmp(m.statusBanner, prev_.statusBanner, sizeof(m.statusBanner)) != 0) {
        char esc[160];
        JsonEscape(m.statusBanner, esc, sizeof(esc));
        std::snprintf(line, sizeof(line), "{\"t\":%lld,\"ev\":\"banner\",\"text\":\"%s\"}",
                      static_cast<long long>(t), esc);
        WriteRaw(line);
    }

    if (m.heroTimeActive != prev_.heroTimeActive) {
        std::snprintf(line, sizeof(line), "{\"t\":%lld,\"ev\":\"hero\",\"on\":%d}",
                      static_cast<long long>(t), m.heroTimeActive ? 1 : 0);
        WriteRaw(line);
    }
    if (m.slowMoActive != prev_.slowMoActive) {
        std::snprintf(line, sizeof(line), "{\"t\":%lld,\"ev\":\"slowmo\",\"on\":%d}",
                      static_cast<long long>(t), m.slowMoActive ? 1 : 0);
        WriteRaw(line);
    }
    if (m.rewindEventCount != prev_.rewindEventCount) {
        std::snprintf(line, sizeof(line), "{\"t\":%lld,\"ev\":\"rewind\"}", static_cast<long long>(t));
        WriteRaw(line);
    }
    if (menuOpen != prevMenuOpen_) {
        std::snprintf(line, sizeof(line), "{\"t\":%lld,\"ev\":\"pause\",\"on\":%d}",
                      static_cast<long long>(t), menuOpen ? 1 : 0);
        WriteRaw(line);
        important = true;
    }

    prev_ = m;
    prevMenuOpen_ = menuOpen;
    // Flush em eventos importantes (ou a cada 16 linhas): se o app for fechado, perde no maximo um instante
    if (important || linesSinceFlush_ >= 16u) {
        std::fflush(file_);
        linesSinceFlush_ = 0;
    }
}

} // namespace hpp
