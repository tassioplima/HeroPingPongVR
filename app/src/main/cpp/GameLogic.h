#pragma once
#include "CoreTypes.h"
#include "Physics.h"
#include "AiOpponent.h"
#include <memory>

namespace hpp {

// Detector de duplo toque rapido no gatilho analogico (histerese press > 0.6 / release < 0.35).
// Dispara na borda de pressao do 2o toque quando o 1o toque foi curto e o intervalo entre as
// bordas de pressao e <= kDoubleTapWindowSec. Sem alocacao; testavel isoladamente.
class RewindTapDetector {
public:
    static constexpr float kPressThreshold = 0.60f;
    static constexpr float kReleaseThreshold = 0.35f;
    static constexpr float kDoubleTapWindowSec = 0.30f;
    static constexpr float kMaxTapHoldSec = 0.25f;

    bool Update(float trigger, float dtSec) {
        const float dt = (dtSec > 0.0f && dtSec < 1.0f) ? dtSec : 0.0f;
        const float v = (trigger == trigger) ? trigger : 0.0f; // NaN -> solto
        timeSincePress_ = std::min(timeSincePress_ + dt, 10.0f);
        if (pressed_) {
            holdSec_ += dt;
        }
        bool fired = false;
        if (!pressed_ && v > kPressThreshold) {
            pressed_ = true;
            holdSec_ = 0.0f;
            if (firstTapValid_ && timeSincePress_ <= kDoubleTapWindowSec) {
                fired = true;
                firstTapValid_ = false;
                firstTapPending_ = false;
            } else {
                firstTapPending_ = true;
                firstTapValid_ = false;
            }
            timeSincePress_ = 0.0f;
        } else if (pressed_ && v < kReleaseThreshold) {
            pressed_ = false;
            if (firstTapPending_) {
                firstTapValid_ = (holdSec_ <= kMaxTapHoldSec);
                firstTapPending_ = false;
            }
        }
        if (firstTapValid_ && timeSincePress_ > kDoubleTapWindowSec) {
            firstTapValid_ = false;
        }
        return fired;
    }

    void Reset() { *this = RewindTapDetector{}; }
    bool IsPressed() const { return pressed_; }

private:
    bool pressed_ = false;
    bool firstTapPending_ = false;
    bool firstTapValid_ = false;
    float holdSec_ = 0.0f;
    float timeSincePress_ = 10.0f;
};

struct GameStepOutput {
    std::array<AudioTrigger, kMaxAudioTriggers> audioTriggers{};
    uint32_t audioTriggerCount = 0;
    std::array<HapticPulse, 4> hapticPulses{};
    uint32_t hapticPulseCount = 0;
};

class GameLogic {
public:
    GameLogic() = default;

    void Initialize(const GameSettings& settings);
    void ResetMatch(const GameSettings& settings);
    void ActivateHeroTime(const GameSettings& settings, GameStepOutput& out);
    // Teste/debug: concede um ponto como se o rally tivesse terminado (mesmas regras do jogo)
    void DebugAwardPoint(MatchSide winner, const GameSettings& settings) {
        GameStepOutput tmp{};
        AwardPoint(winner, nullptr, settings, tmp);
    }
    void RecenterTable(const Vec3& hmdPosStage, const Quat& hmdRotStage, float tableHeight);
    void StartInstantReplay();

    // REWIND: amostras de 30Hz, volta 3 s (ou a amostra mais antiga disponivel)
    static constexpr uint32_t kRewindHz = 30;
    static constexpr uint32_t kRewindCapacity = 240;      // 8 s de historico
    static constexpr uint32_t kRewindStepsBack = 90;      // fallback: 3 s (sem toque de raquete no historico)
    static constexpr uint32_t kRewindLeadSteps = 5;       // volta ~0.17 s ANTES do meu ultimo toque (bola a ~1 m da raquete)
    static constexpr float kRewindPlaybackRate = 0.60f;   // rebobinar em CAMERA LENTA: 0.6x do tempo real (de tras p/ frente)
    static constexpr float kRewindMaxPlaybackSec = 4.0f;  // limite da animacao (historicos longos aceleram ate caber)
    bool IsRewindPlaying() const { return rewindPlaying_; }
    bool IsRewindFrozen() const { return rewindFrozen_; }
    static constexpr float kRewindCooldownSec = 1.5f;
    static constexpr float kRewindFxDurationSec = 0.6f;
    uint32_t GetRewindSnapshotCount() const { return rewind_ ? rewind_->count : 0u; }

    void Update(
        const FrameInput& input,
        const GameSettings& settings,
        bool uiBlocksGameplay,
        SceneRenderState& outScene,
        MatchState& outMatch,
        GameStepOutput& outAudioHaptics);

private:
    Physics physics_{};
    AiOpponent ai_{};
    TableTransform tableTransform_{};
    BallState ball_{};
    PaddleState playerPaddlePrev_{};
    PaddleState playerPaddleCurr_{};
    PaddleState playerOffhandPaddlePrev_{};
    PaddleState playerOffhandPaddleCurr_{};
    bool playerOffhandPaddleActive_ = false;
    PaddleState aiPaddlePrev_{};
    PaddleState aiPaddleCurr_{};
    MatchState match_{};
    bool wasUiBlocked_ = false;
    bool serveTriggerArmed_ = true;
    bool physicsAdvancedLastFrame_ = true; // false quando o ultimo StepFrame nao executou sub-steps (slow-mo)
    float rallyIdleSec_ = 0.0f;            // watchdog anti soft-lock: tempo de simulacao sem toque de raquete

    std::array<Vec3, kMaxTrailPoints> trailTable_{};
    uint32_t trailHead_ = 0;
    uint32_t trailCount_ = 0;
    float trailSampleAccum_ = 0.0f;
    float machineFeedTimer_ = 0.0f;
    float aiServeTimer_ = 0.0f;
    float speedLinesIntensity_ = 0.0f;
    float aiAuraIntensity_ = 0.3f;
    float heartbeatCooldown_ = 0.0f;
    MatchSide setStartingServer_ = MatchSide::Player;
    uint32_t rngState_ = 0x51A7BEEFu;

    std::array<ImpactSpark, kMaxImpactSparks> sparks_{};
    std::array<BreakableTarget, kMaxBreakableTargets> targetsTable_{};
    std::array<ShatterShard, kMaxShatterShards> shardsTable_{};
    std::array<float, kMaxBreakableTargets> targetBaseX_{};
    uint32_t targetWave_ = 1;
    uint32_t targetsDestroyed_ = 0;
    uint32_t waveTargetCount_ = 0;
    // BREAK GLASS: alimentador infinito de bolas caindo ao lado do jogador
    float glassFeedTimer_ = 0.0f;
    float glassBallAirSec_ = 0.0f;     // tempo de voo da bola atual (encerra rapido para a proxima)
    bool glassDropLocked_ = false;      // X na mao livre trava o ponto de queda
    Vec3 glassDropAnchor_{};            // ponto de queda travado (coordenadas da mesa)
    Vec3 glassDropAnchorLast_{};        // ultimo ponto de queda usado (visual)
    float glassXTapTimer_ = 0.0f;       // duplo toque em X volta a seguir a cabeca
    bool glassPlacing_ = false;
    // Bolas ja rebatidas no BREAK GLASS: voam sozinhas ate os alvos enquanto a proxima ja e lancada
    struct GlassBall {
        Physics phys;                 // fisica propria (cooldowns/acumulador independentes)
        BallState ball{};
        bool hit = false;
        float age = 0.0f;             // desde o lancamento
        float hitAge = 0.0f;          // desde a raquetada
        uint32_t combo = 0;
        Vec3 trail[SceneRenderState::kGlassTrail]{};
        uint32_t trailCount = 0;
        float trailAccum = 0.0f;
        bool active = false;
    };
    std::array<GlassBall, SceneRenderState::kMaxGlassBalls> glassBalls_{};
    // Lanca uma bola nova no conjunto (mais antiga e reaproveitada se estiver cheio)
    void SpawnGlassBall(const Vec3& posTable, const Vec3& velTable, float gravityScale);
    uint32_t CountUnhitGlassBalls() const;
    float glassXHoldSec_ = -1.0f;       // tempo segurando X (-1 = solto); >= 0.22 s pega a bola         // segurando X: a bola fica na mao para escolher o ponto de queda
    uint32_t ballBreakCombo_ = 0;       // alvos quebrados pela mesma tacada

    struct ReplayFrame {
        Vec3 ballPosTable{};
        Vec3 ballVelTable{};
        Vec3 aiPaddlePosTable{};
        Quat aiPaddleRotTable = Quat::Identity();
        Vec3 playerPaddlePosTable{};
        Quat playerPaddleRotTable = Quat::Identity();
        float dtSec = 1.0f / 90.0f;
    };
    static constexpr uint32_t kReplayCapacity = 240; // ~3s a 4s de rally
    std::array<ReplayFrame, kReplayCapacity> replayBuf_{};
    uint32_t replayWriteIdx_ = 0;
    uint32_t replayCount_ = 0;
    bool replayPlaying_ = false;
    float replayPlayCursor_ = 0.0f;
    float replayElapsedSec_ = 0.0f;
    bool autoReplayPending_ = false;
    float autoReplayDelaySec_ = 0.0f;
    uint32_t pointsSinceAutoReplay_ = 3;
    char autoReplayBanner_[64]{};
    char preReplayBanner_[64]{};

    struct RewindSnapshot {
        BallState ball{};
        MatchState match{};
        Physics physics{};
        AiOpponent ai{};
        PaddleState aiPaddlePrev{};
        PaddleState aiPaddleCurr{};
        float machineFeedTimer = 0.0f;
        float aiServeTimer = 0.0f;
        float rallyIdleSec = 0.0f;
        MatchSide setStartingServer = MatchSide::Player;
        uint32_t rngState = 0;
        uint32_t targetsDestroyed = 0;
        uint16_t targetActiveMask = 0;
        uint32_t touchCounter = 0;
        uint32_t playerTouchCounter = 0;
    };
    struct RewindRing {
        std::array<RewindSnapshot, kRewindCapacity> snaps{};
        uint32_t head = 0;
        uint32_t count = 0;
        float sampleAccum = 0.0f;
    };
    // Alocado uma unica vez (fora do hot path) para nao pesar na pilha da thread nativa
    std::unique_ptr<RewindRing> rewind_ = std::make_unique<RewindRing>();
    RewindTapDetector rewindTap_{};
    float rewindCooldown_ = 0.0f;
    float rewindFxTimer_ = 0.0f;
    uint32_t rewindEventCount_ = 0;
    bool rewindSlowMoSuppress_ = false;
    // Rebobinar para antes de um ponto que o JOGADOR ja ganhou: o ponto fica com ele e o rally repetido
    // e "livre" (nao muda o placar; ao terminar volta ao placar/saque guardados)
    struct ScoreKeep { uint16_t playerScore = 0, aiScore = 0; uint8_t playerSets = 0, aiSets = 0;
                       MatchSide server = MatchSide::Player, setStartingServer = MatchSide::Player; };
    ScoreKeep rewindPreScore_{};
    ScoreKeep rewindKeptScore_{};
    bool rewindFreeRally_ = false;
    bool rewindGripHeld_ = false;   // histerese do GRIP (rewind em 1 aperto)
    bool slowMoToggled_ = false;    // Time Slow em modo toggle (gatilho de cima)
    uint32_t touchCounter_ = 0;     // toques de raquete/lancamentos (alvo do rewind)
    uint32_t playerTouchCounter_ = 0;
    // Buracos queimados na rede pela bola de fogo (fecham sozinhos depois de alguns segundos)
    struct NetHole { float x = 0.0f; float y = 0.0f; float age = 0.0f; };
    NetHole netHoles_[4]{};
    uint32_t netHoleCount_ = 0;
public:
    static constexpr float kNetHoleLifeSec = 8.0f;
    static constexpr float kNetHoleRadius = 0.036f;
    uint32_t GetNetHoleCount() const { return netHoleCount_; }
private:
    // Estatisticas das MINHAS raquetadas: vivem a sessao inteira (nao zeram em troca de modo nem no rewind)
    float myLastShotKmh_ = 0.0f;
    float myLastShotRpm_ = 0.0f;
    SpinClass myLastSpin_ = SpinClass::Flat;
    bool myLastShotWasServe_ = false;
    uint32_t myShotSerial_ = 0;
    float sessionTopShotKmh_ = 0.0f;
    float sessionTopRpm_ = 0.0f;
    float sessionTopServeKmh_ = 0.0f;
    uint32_t sessionShots_ = 0; // toques da raquete do JOGADOR (alvo preferido do rewind)
    bool rewindFrozen_ = false;     // bola congelada no tempo apos o rewind, esperando a nova jogada
    float rewindFrozenSec_ = 0.0f;
    bool rewindPlaying_ = false;    // animacao de rebobinar em andamento
    float rewindCursor_ = 0.0f;
    float rewindCursorStart_ = 0.0f; // cursor no inicio do rebobinar (tamanho total do cone)     // indice (a partir do mais antigo) sendo exibido
    uint32_t rewindTargetIdx_ = 0;  // indice alvo (a partir do mais antigo)
    float rewindSpeed_ = 30.0f;     // instantaneos por segundo durante a animacao
    uint32_t RewindRingIndex(uint32_t idxFromOldest) const;
    void ApplyRewindSnapshot(uint32_t idxFromOldest);
    void FinishRewind(bool freeze);
    void ReleaseRewindFreeze(const char* banner, bool keepPaddleSweep = false);
    void ClearRewindBuffer();
    void RecordRewindSnapshot();
    bool PerformRewind(Hand feedbackHand, GameStepOutput& out);

    Vec3 prevHmdPosStage_{};
    bool hasPrevHmdPos_ = false;
    float superhotScaleSmooth_ = 0.14f;

    PaddleState ComputePlayerPaddleFromHand(const HandInput& hand, Hand whichHand, const GameSettings& s) const;
    void ProcessPhysicsEvents(
        const PhysicsStepResult& res,
        const Vec3& hmdPosTable,
        const GameSettings& s,
        GameStepOutput& out);
    void AwardPoint(MatchSide winner, const char* reason, const GameSettings& s, GameStepOutput& out);
    void AdvanceServer(const GameSettings& s);
    void LaunchTrainingBall(const GameSettings& s);
    void LaunchSmashSetupBall(const GameSettings& s);
    void SpawnTargetWave(float tableHeight);
    // Quebra o alvo i (pontos, estilhacos, som, desaba quem estava apoiado nele). Retorna true se a
    // onda foi limpa (nova onda ja gerada - o chamador deve parar de iterar os alvos).
    bool BreakTarget(uint32_t i, const Vec3& hitVel, const Vec3& hmdPosTable, float tableH,
                     const GameSettings& s, GameStepOutput& out, bool collapse);
    void UpdateTargets(float dt, float tableH, const Vec3& hmdPosTable, const GameSettings& s, GameStepOutput& out);
    void UpdateGlassBalls(float realDt, float serveDt, float tableH, const Vec3& hmdPosTable,
                          const GameSettings& s, GameStepOutput& out);
    Vec3 ComputeGlassDropPoint(const Vec3& hmdPosTable, float tableH, const GameSettings& s) const;
public:
    static const char* TargetLevelName(uint32_t wave);
    static uint32_t TargetPoints(TargetKind kind);
private:
    void SpawnShatterExplosion(const Vec3& posTable, const Vec3& ballVel, const Vec4& color, TargetKind kind);
    void SpawnSpark(const Vec3& posStage, const Vec3& normalStage, const Vec4& color, float scale);
    void ClearTrail();
    float NextRand01();
};

} // namespace hpp
