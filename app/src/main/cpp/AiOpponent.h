#pragma once
#include "CoreTypes.h"

namespace hpp {

struct AiProfile {
    OpponentId id = OpponentId::Smile;
    const char* name = "SMILE";
    const char* title = "THE ROBOT";
    Vec4 auraColor{0.15f, 0.85f, 1.0f, 1.0f};
    float reactionDelaySec = 0.14f;
    float maxMoveSpeed = 4.2f;
    float maxSwingSpeed = 11.0f;
    float topspinBias = 0.4f;
    float backspinBias = 0.25f;
    float aggressiveness = 0.45f;
    float consistency = 0.94f;
    float readyZ = -1.58f;
};

class AiOpponent {
public:
    AiOpponent() = default;

    void Reset(OpponentId id, float tableHeight);
    void SetProfile(OpponentId id);
    const AiProfile& GetProfile() const { return profile_; }

    // Atualiza a raquete da IA em Table Space
    void Update(
        float dtSec,
        const BallState& ball,
        const MatchState& match,
        const GameSettings& settings,
        PaddleState& inOutAiPaddle,
        float& outAuraIntensity);

    // Gera um saque legal da IA em direcao ao lado do jogador
    void LaunchAiServe(BallState& ball, float tableHeight, const GameSettings& settings);

    static AiProfile GetProfileDef(OpponentId id);

private:
    AiProfile profile_{};
    Vec3 readyPos_{0.0f, 1.05f, -1.58f};
    Vec3 targetInterceptPos_{0.0f, 1.05f, -1.58f};
    Quat targetRot_ = Quat::Identity();
    Vec3 plannedSwingVel_{};
    float reactionTimer_ = 0.0f;
    float swingPhase_ = 0.0f;
    float auraTime_ = 0.0f;
    float chosenTargetX_ = 0.0f;
    float chosenTargetZ_ = 0.80f;
    bool trackingIncoming_ = false;
    bool plannedTopspin_ = true;
    bool swinging_ = false;
    bool sawAiBounce_ = false;
    float prevBallVelY_ = 0.0f;
    uint32_t rngState_ = 0x12345678u;
    float NextRand01();
};

} // namespace hpp
