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
    float maxAccel = 170.0f;       // m/s^2 limite de aceleracao da raquete (dinamica de 2a ordem)
    float trackingOmega = 18.0f;   // rad/s frequencia natural da mola criticamente amortecida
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

    // IA falha de proposito: true quando a bola atual foi planejada como erro (furada, atraso ou bola fora)
    bool PlannedMiss() const { return plannedMiss_; }
    // Rotacao visual do pulso (local da raquete): backswing aberto -> contato (identidade) -> follow-through
    // cruzando o corpo. Zero no contato, entao nao muda a fisica - so deixa a raquete viva.
    Quat WristVisualOffset() const { return wristCur_; }
    uint32_t PlannedMissCount() const { return plannedMissCount_; }
    uint32_t PlannedBallCount() const { return plannedBallCount_; }

private:
    AiProfile profile_{};
    Vec3 readyPos_{0.0f, 1.05f, -1.58f};
    Vec3 targetInterceptPos_{0.0f, 1.05f, -1.58f};
    Quat targetRot_ = Quat::Identity();
    Vec3 plannedSwingVel_{};
    float reactionTimer_ = 0.0f;
    float auraTime_ = 0.0f;

    // Ciclo do golpe: preparacao -> backswing -> swing -> contato -> follow-through -> recuperacao
    // strokeT_ e o tempo relativo ao contato previsto (negativo antes do contato)
    float strokeT_ = 0.0f;
    float strokeDur_ = 0.10f;
    Vec3 strokeIntercept_{};
    Vec3 strokeVel_{};
    Vec3 strokeNormal_{0.0f, 0.0f, 1.0f};
    float chosenTargetX_ = 0.0f;
    float chosenTargetZ_ = 0.80f;
    bool trackingIncoming_ = false;
    bool plannedTopspin_ = true;
    bool swinging_ = false;
    bool sawAiBounce_ = false;
    float prevBallVelY_ = 0.0f;
    uint32_t rngState_ = 0x12345678u;
    // Raquete em diagonal como a de um humano: giro (roll) em torno da normal da face,
    // forehand/backhand e mais deitada em bolas altas
    Quat wristCur_ = Quat::Identity();
    float rollCur_ = -0.40f;
    float rollTarget_ = -0.40f;
    // Erro humano planejado por bola
    bool plannedMiss_ = false;
    Vec3 missOffset_{};
    uint32_t plannedMissCount_ = 0;
    uint32_t plannedBallCount_ = 0;
    float NextRand01();
};

} // namespace hpp
