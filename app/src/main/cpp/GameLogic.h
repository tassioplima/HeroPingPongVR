#pragma once
#include "CoreTypes.h"
#include "Physics.h"
#include "AiOpponent.h"

namespace hpp {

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
    void RecenterTable(const Vec3& hmdPosStage, const Quat& hmdRotStage, float tableHeight);
    void StartInstantReplay();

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
    void SpawnShatterExplosion(const Vec3& posTable, const Vec3& ballVel, const Vec4& color, TargetKind kind);
    void SpawnSpark(const Vec3& posStage, const Vec3& normalStage, const Vec4& color, float scale);
    void ClearTrail();
    float NextRand01();
};

} // namespace hpp
