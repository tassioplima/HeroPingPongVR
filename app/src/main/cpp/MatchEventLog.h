#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "CoreTypes.h"

namespace hpp {

// Registro de eventos da partida (JSON Lines) com horario de parede, para aplicar o overlay
// de placar/velocidade/RPM DEPOIS, no PC, sobre a gravacao de tela do Quest
// (scripts/overlay_recording.py). Nada disso aparece no headset.
//
// Arquivo: <dir>/hpp_events_YYYYMMDD-HHMMSS.jsonl  (dir = externalDataPath do app)
// Cada linha: {"t": <epoch ms UTC>, "ev": "<tipo>", ...}
class MatchEventLog {
public:
    MatchEventLog() = default;
    ~MatchEventLog() { Close(); }
    MatchEventLog(const MatchEventLog&) = delete;
    MatchEventLog& operator=(const MatchEventLog&) = delete;

    // Abre um arquivo novo para esta sessao. epochMs/tzOffsetSec/localStamp vem do chamador
    // (testavel no host). Retorna false se nao conseguir criar o arquivo (o jogo segue normal).
    bool Open(const char* dir, int64_t epochMs, int32_t tzOffsetSec, const char* localStamp, const char* version);
    void Close();
    bool IsOpen() const { return file_ != nullptr; }
    const std::string& Path() const { return path_; }

    // Compara com o estado anterior e grava so o que mudou.
    void Observe(const MatchState& m, bool menuOpen, int64_t epochMs);

    static const char* ModeName(GameMode mode);
    static const char* SpinName(SpinClass sc);

private:
    std::FILE* file_ = nullptr;
    std::string path_;
    bool hasPrev_ = false;
    MatchState prev_{};
    bool prevMenuOpen_ = false;
    uint32_t linesSinceFlush_ = 0;

    void WriteState(const MatchState& m, int64_t t);
    void WriteRaw(const char* line);
};

} // namespace hpp
