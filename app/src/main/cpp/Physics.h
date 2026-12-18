#pragma once
#include "CoreTypes.h"
#include <array>

namespace hpp {

struct PhysicsStepResult {
    std::array<PhysicsEvent, kMaxFrameEvents> events{};
    uint32_t eventCount = 0;
    uint32_t substeps = 0; // sub-steps de 480Hz efetivamente executados neste frame
};

class Physics {
public:
    Physics() = default;

    void ResetBall(BallState& ball, const Vec3& pos, const Vec3& vel, const Vec3& spin);

    // Avanca a simulacao em sub-steps fixos de 480Hz com interpolacao de poses e Swept CCD
    PhysicsStepResult StepFrame(
        BallState& ball,
        const PaddleState& playerPrev, const PaddleState& playerCurr,
        const PaddleState& aiPrev, const PaddleState& aiCurr,
        float frameDtSec,
        const GameSettings& settings,
        const PaddleState* player2Prev = nullptr,
        const PaddleState* player2Curr = nullptr);

    // Predicao futura usada pelo solver da IA (nao altera o estado real)
    static bool PredictBallAtPlaneZ(
        const BallState& ball,
        float targetZ,
        float tableHeight,
        float spinMultiplier,
        float airDragScale,
        float maxHorizonSec,
        Vec3& outPos,
        Vec3& outVel,
        float& outTimeSec);

private:
    float accumulator_ = 0.0f;
    float playerHitCooldown_ = 0.0f;
    float player2HitCooldown_ = 0.0f;
    float aiHitCooldown_ = 0.0f;
    float netHitCooldown_ = 0.0f;
    bool tableContactLastStep_ = false; // bola em contato continuo (rolando/parada) com a mesa

    bool SweptBallVsPaddle(
        BallState& ball,
        const PaddleState& p0,
        const PaddleState& p1,
        float dt,
        float spinMult,
        PhysicsEvent& outEvent,
        float spinGain = 1.0f);

    void StepBallAerodynamics(BallState& ball, float dt, const GameSettings& settings);
    bool ResolveTableCollision(BallState& ball, const Vec3& prevBallPos, float tableHeight, float spinMult, PhysicsEvent& outEvent);
    bool ResolveNetCollision(BallState& ball, const Vec3& prevBallPos, float tableHeight, PhysicsEvent& outEvent);
    bool ResolveFloorCollision(BallState& ball, PhysicsEvent& outEvent);
};

} // namespace hpp
