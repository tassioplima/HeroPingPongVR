#include "AiOpponent.h"
#include "Physics.h"
#include <algorithm>
#include <cmath>

namespace hpp {

namespace {

// Constroi quaternion cuja normal +Z local aponta para `normalZ`
Quat QuatFromPaddleNormal(const Vec3& normalZ) {
    const Vec3 zAxis = Normalized(normalZ, {0.0f, 0.0f, 1.0f});
    Vec3 upRef{0.0f, 1.0f, 0.0f};
    if (std::fabs(Dot(upRef, zAxis)) > 0.96f) {
        upRef = {1.0f, 0.0f, 0.0f};
    }
    const Vec3 xAxis = Normalized(Cross(upRef, zAxis), {1.0f, 0.0f, 0.0f});
    const Vec3 yAxis = Normalized(Cross(zAxis, xAxis), {0.0f, 1.0f, 0.0f});

    // Matriz de rotacao com colunas [xAxis, yAxis, zAxis] -> Quaternion
    const float m00 = xAxis.x, m01 = yAxis.x, m02 = zAxis.x;
    const float m10 = xAxis.y, m11 = yAxis.y, m12 = zAxis.y;
    const float m20 = xAxis.z, m21 = yAxis.z, m22 = zAxis.z;

    const float trace = m00 + m11 + m22;
    Quat q{};
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    return q.Normalized();
}

struct AiInterceptPrediction {
    Vec3 pos{};
    Vec3 vel{};
    float timeSec = 0.0f;
    bool bouncedOnAi = false;
};

void FillCandidatePlanesZ(OpponentId id, float (&outPlanes)[3]) {
    switch (id) {
        case OpponentId::Smile:
            outPlanes[0] = -1.64f;
            outPlanes[1] = -1.42f;
            outPlanes[2] = -1.12f;
            break;
        case OpponentId::Peco:
            outPlanes[0] = -1.22f;
            outPlanes[1] = -1.42f;
            outPlanes[2] = -0.96f;
            break;
        case OpponentId::Dragon:
            outPlanes[0] = -1.46f;
            outPlanes[1] = -1.24f;
            outPlanes[2] = -0.96f;
            break;
        case OpponentId::Kong:
        default:
            outPlanes[0] = -1.48f;
            outPlanes[1] = -1.16f;
            outPlanes[2] = -0.90f;
            break;
    }
}

// Avalia os 3 planos Z candidatos e a deteccao de quique na mesa da IA em uma unica integracao
bool PredictAiInterceptSinglePass(
    const BallState& ball,
    const float (&planesZ)[3],
    float tableHeight,
    float spinMultiplier,
    float airDragScale,
    float maxHorizonSec,
    bool requireAiBounce,
    bool alreadyBouncedOnAi,
    AiInterceptPrediction& outPred)
{
    if (!ball.active || ball.heldForServe || maxHorizonSec <= 0.0f) {
        return false;
    }

    BallState sim = ball;
    const float clampedTableH = Clamp(tableHeight, 0.65f, 0.90f);
    const float clampedSpin = Clamp(spinMultiplier, 0.7f, 1.3f);
    const float clampedDrag = Clamp(airDragScale, 0.8f, 1.2f);

    constexpr float kPredDt = 1.0f / 240.0f;
    constexpr float kTableEdgeTolerance = 0.008f;
    constexpr float kTableRestitution = 0.89f;
    constexpr float kTableFriction = 0.18f;
    static const float kSpinDecayPredStep = std::exp(-0.22f * kPredDt);

    const float dragK = (0.5f * kAirDensity * kBallDragCoeff * kBallArea * clampedDrag) / kBallMass;
    const float spinScale = Clamp(clampedSpin, 0.5f, 1.5f);

    struct PlaneCandidate {
        bool crossed = false;
        bool valid = false;
        AiInterceptPrediction pred{};
    };
    PlaneCandidate cands[3]{};
    bool bouncedOnAiSoFar = alreadyBouncedOnAi;

    for (int i = 0; i < 3; ++i) {
        if (std::fabs(sim.pos.z - planesZ[i]) < 1e-4f) {
            cands[i].crossed = true;
            const bool inBounds = (sim.pos.y >= clampedTableH + 0.02f &&
                                   sim.pos.y <= clampedTableH + 0.90f &&
                                   std::fabs(sim.pos.x) <= 1.25f);
            cands[i].valid = inBounds && (!requireAiBounce || bouncedOnAiSoFar);
            cands[i].pred = {sim.pos, sim.vel, 0.0f, bouncedOnAiSoFar};
        }
    }
    if (cands[0].valid) {
        outPred = cands[0].pred;
        return true;
    }

    float elapsed = 0.0f;
    while (elapsed < maxHorizonSec) {
        const Vec3 prevPos = sim.pos;
        const Vec3 prevVel = sim.vel;

        Vec3 acc{0.0f, -kGravity, 0.0f};
        const float speed = Length(sim.vel);
        if (speed > 1e-5f) {
            acc -= (dragK * speed) * sim.vel;
        }
        acc += (kMagnusBaseFactor * clampedSpin) * Cross(sim.spinRadPerSec, sim.vel);

        sim.vel += acc * kPredDt;
        sim.pos += sim.vel * kPredDt;
        sim.spinRadPerSec *= kSpinDecayPredStep;

        if (sim.vel.y < 0.0f &&
            sim.pos.y - kBallRadius <= clampedTableH &&
            sim.pos.y >= clampedTableH - kTableThickness - kBallRadius &&
            std::fabs(sim.pos.x) <= kTableHalfWidth + kTableEdgeTolerance &&
            std::fabs(sim.pos.z) <= kTableHalfLength + kTableEdgeTolerance) {
            sim.pos.y = clampedTableH + kBallRadius;
            const float vn = sim.vel.y;
            const float jn = -(1.0f + kTableRestitution) * vn * kBallMass;
            const Vec3 rBall{0.0f, -kBallRadius, 0.0f};
            const Vec3 vContact = sim.vel + Cross(sim.spinRadPerSec, rBall);
            const Vec3 vRelT{vContact.x, 0.0f, vContact.z};

            Vec3 jt = -vRelT * (0.4f * kBallMass);
            const float jtMax = kTableFriction * jn;
            const float jtMag = Length(jt);
            if (jtMag > jtMax && jtMag > 1e-8f) {
                jt *= (jtMax / jtMag);
            }
            sim.vel += (Vec3{0.0f, jn, 0.0f} + jt) / kBallMass;
            sim.spinRadPerSec += (Cross(rBall, jt) / kBallInertia) * spinScale;

            if (sim.pos.z <= 0.0f) {
                bouncedOnAiSoFar = true;
            }
        }

        if (sim.pos.y <= kBallRadius && sim.vel.y < 0.0f) {
            break;
        }

        for (int i = 0; i < 3; ++i) {
            if (cands[i].crossed) continue;
            const float targetZ = planesZ[i];
            const float dzPrev = prevPos.z - targetZ;
            const float dzCurr = sim.pos.z - targetZ;
            if ((dzPrev <= 0.0f && dzCurr >= 0.0f) || (dzPrev >= 0.0f && dzCurr <= 0.0f)) {
                const float denom = sim.pos.z - prevPos.z;
                const float frac = (std::fabs(denom) > 1e-6f)
                    ? Clamp((targetZ - prevPos.z) / denom, 0.0f, 1.0f)
                    : 0.0f;
                const Vec3 p = Lerp(prevPos, sim.pos, frac);
                const Vec3 v = Lerp(prevVel, sim.vel, frac);
                const float t = elapsed + frac * kPredDt;

                cands[i].crossed = true;
                const bool inBounds = (p.y >= clampedTableH + 0.02f &&
                                       p.y <= clampedTableH + 0.90f &&
                                       std::fabs(p.x) <= 1.25f);
                cands[i].valid = inBounds && (!requireAiBounce || bouncedOnAiSoFar);
                cands[i].pred = {p, v, t, bouncedOnAiSoFar};
            }
        }

        if (cands[0].valid || (cands[0].crossed && cands[1].crossed && cands[2].crossed)) {
            break;
        }

        elapsed += kPredDt;
    }

    for (int i = 0; i < 3; ++i) {
        if (cands[i].valid) {
            outPred = cands[i].pred;
            return true;
        }
    }
    return false;
}

} // namespace

AiProfile AiOpponent::GetProfileDef(OpponentId id) {
    AiProfile p{};
    switch (id) {
        case OpponentId::Smile:
            p.id = OpponentId::Smile;
            p.name = "SMILE";
            p.title = "THE ROBOT";
            p.auraColor = {0.15f, 0.85f, 1.0f, 1.0f};
            p.reactionDelaySec = 0.13f;
            p.maxMoveSpeed = 4.4f;
            p.maxSwingSpeed = 10.5f;
            p.topspinBias = 0.25f;
            p.backspinBias = 0.65f;
            p.aggressiveness = 0.38f;
            p.consistency = 0.96f;
            p.readyZ = -1.66f;
            p.maxAccel = 260.0f;
            p.trackingOmega = 30.0f;
            break;

        case OpponentId::Peco:
            p.id = OpponentId::Peco;
            p.name = "PECO";
            p.title = "HERO KENZAN";
            p.auraColor = {1.0f, 0.78f, 0.12f, 1.0f};
            p.reactionDelaySec = 0.10f;
            p.maxMoveSpeed = 5.5f;
            p.maxSwingSpeed = 14.5f;
            p.topspinBias = 0.85f;
            p.backspinBias = 0.10f;
            p.aggressiveness = 0.85f;
            p.consistency = 0.87f;
            p.readyZ = -1.46f;
            p.maxAccel = 360.0f;
            p.trackingOmega = 38.0f;
            break;

        case OpponentId::Dragon:
            p.id = OpponentId::Dragon;
            p.name = "DRAGON";
            p.title = "KAZAMA";
            p.auraColor = {0.95f, 0.18f, 0.22f, 1.0f};
            p.reactionDelaySec = 0.06f;
            p.maxMoveSpeed = 6.8f;
            p.maxSwingSpeed = 17.5f;
            p.topspinBias = 0.90f;
            p.backspinBias = 0.15f;
            p.aggressiveness = 0.92f;
            p.consistency = 0.95f;
            p.readyZ = -1.52f;
            p.maxAccel = 400.0f;
            p.trackingOmega = 40.0f;
            break;

        case OpponentId::Kong:
            p.id = OpponentId::Kong;
            p.name = "KONG";
            p.title = "CHINA";
            p.auraColor = {0.15f, 0.90f, 0.55f, 1.0f};
            p.reactionDelaySec = 0.09f;
            p.maxMoveSpeed = 5.2f;
            p.maxSwingSpeed = 13.5f;
            p.topspinBias = 0.55f;
            p.backspinBias = 0.40f;
            p.aggressiveness = 0.68f;
            p.consistency = 0.92f;
            p.readyZ = -1.54f;
            p.maxAccel = 300.0f;
            p.trackingOmega = 32.0f;
            break;
    }
    return p;
}

float AiOpponent::NextRand01() {
    rngState_ ^= rngState_ << 13;
    rngState_ ^= rngState_ >> 17;
    rngState_ ^= rngState_ << 5;
    return static_cast<float>(rngState_ & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

void AiOpponent::SetProfile(OpponentId id) {
    profile_ = GetProfileDef(id);
}

void AiOpponent::Reset(OpponentId id, float tableHeight) {
    SetProfile(id);
    const float h = Clamp(tableHeight, 0.65f, 0.90f);
    readyPos_ = {0.0f, h + 0.28f, profile_.readyZ};
    targetInterceptPos_ = readyPos_;
    targetRot_ = Quat::Identity();
    plannedSwingVel_ = {};
    reactionTimer_ = 0.0f;
    strokeT_ = 0.0f;
    strokeDur_ = 0.10f;
    strokeIntercept_ = readyPos_;
    strokeVel_ = {};
    trackingIncoming_ = false;
    swinging_ = false;
    sawAiBounce_ = false;
    prevBallVelY_ = 0.0f;
    rollCur_ = -0.40f;
    rollTarget_ = -0.40f;
    wristCur_ = Quat::Identity();
    plannedMiss_ = false;
    missOffset_ = {};
}

void AiOpponent::Update(
    float dtSec,
    const BallState& ball,
    const MatchState& match,
    const GameSettings& settings,
    PaddleState& inOutAiPaddle,
    float& outAuraIntensity)
{
    const float dt = Clamp(std::isfinite(dtSec) ? dtSec : 0.0f, 0.0f, 0.05f);
    auraTime_ += dt;
    const float tableH = Clamp(settings.tableHeight, 0.65f, 0.90f);
    const bool isServeBot = (match.mode == GameMode::ServeBot);
    const float maxMoveSpeed = isServeBot ? std::max(profile_.maxMoveSpeed, 6.8f) : profile_.maxMoveSpeed;
    const float maxSwingSpeed = isServeBot ? std::max(profile_.maxSwingSpeed, 17.5f) : profile_.maxSwingSpeed;
    const float maxAccel = isServeBot ? std::max(profile_.maxAccel, 400.0f) : profile_.maxAccel;
    const float omega = isServeBot ? std::max(profile_.trackingOmega, 40.0f) : profile_.trackingOmega;
    readyPos_ = {0.0f, tableH + 0.28f, isServeBot ? -1.48f : profile_.readyZ};

    inOutAiPaddle.restitution = 0.84f + 0.06f * profile_.aggressiveness;
    inOutAiPaddle.rubberFriction = 0.95f + 0.25f * profile_.topspinBias;

    // Estado cinematico invalido (NaN/inf): reposiciona na base sem propagar lixo
    if (!std::isfinite(inOutAiPaddle.pos.x) || !std::isfinite(inOutAiPaddle.pos.y) || !std::isfinite(inOutAiPaddle.pos.z)) {
        inOutAiPaddle.pos = readyPos_;
        inOutAiPaddle.linearVel = {};
    }
    if (!std::isfinite(inOutAiPaddle.linearVel.x) || !std::isfinite(inOutAiPaddle.linearVel.y) ||
        !std::isfinite(inOutAiPaddle.linearVel.z)) {
        inOutAiPaddle.linearVel = {};
    }
    inOutAiPaddle.rot = inOutAiPaddle.rot.Normalized();

    // Intensidade dramatica da aura estilo Ping Pong the Animation
    float baseAura = 0.25f + 0.15f * profile_.aggressiveness;
    if (match.currentRally >= 5) {
        baseAura += Clamp(static_cast<float>(match.currentRally - 4) * 0.04f, 0.0f, 0.30f);
    }
    if (match.playerScore >= 9 || match.aiScore >= 9) {
        const float pulse = 0.5f + 0.5f * std::sin(auraTime_ * 7.5f);
        baseAura += 0.20f + 0.25f * pulse;
    }
    if (swinging_) {
        baseAura += 0.22f;
    }
    outAuraIntensity = Clamp(baseAura, 0.15f, 1.0f);

    // Pose de espera "viva": leve balanco de base entre os golpes (nunca congelada)
    // (passinhos laterais + "quique" de prontidao, para o robo nao ficar paradao)
    const Vec3 idleSway{
        0.045f * std::sin(auraTime_ * 1.6f) + 0.015f * std::sin(auraTime_ * 4.3f),
        0.018f * std::sin(auraTime_ * 3.4f + 0.7f),
        0.022f * std::sin(auraTime_ * 1.2f + 1.9f)
    };
    // Raquete de espera: forehand neutro, ponta levemente para fora
    rollTarget_ = -0.62f + 0.14f * std::sin(auraTime_ * 1.1f);
    const Quat readyRot = QuatFromPaddleNormal(Normalized(Vec3{0.06f * std::sin(auraTime_ * 1.7f), 0.08f, 1.0f}, {0.0f, 0.0f, 1.0f}));

    // Alvo "hold" (sem golpe): posicao/rotacao para onde a mola leva a raquete
    Vec3 holdTarget = readyPos_ + idleSway;
    Quat holdRot = readyRot;
    float holdRotRate = 8.0f;
    float holdSpeedLimit = maxMoveSpeed * 0.75f;

    const bool ballComingToAi = ball.active && !ball.heldForServe && (ball.vel.z < -0.25f);
    const bool waitOwnServeBounce = ((match.mode == GameMode::Match || match.mode == GameMode::HeroMode) &&
                                     match.phase == RallyPhase::ServeBounceOwn &&
                                     match.lastHitter == MatchSide::Ai);

    if (!ballComingToAi || waitOwnServeBounce) {
        // Golpe em andamento (contato ocorreu ou a bola mudou de direcao): termina o follow-through
        trackingIncoming_ = false;
        sawAiBounce_ = false;
        prevBallVelY_ = ball.vel.y;
    } else {
        if (!trackingIncoming_) {
            trackingIncoming_ = true;
            reactionTimer_ = isServeBot ? 0.03f : profile_.reactionDelaySec;

            if (isServeBot) {
                if (settings.botReturnStyle == BotReturnStyle::HighBall) {
                    plannedTopspin_ = true;
                } else if (settings.botReturnStyle == BotReturnStyle::LowBall) {
                    plannedTopspin_ = false;
                } else {
                    // Mixed: alterna entre lob alto e bola baixa a cada retorno
                    plannedTopspin_ = !plannedTopspin_;
                }

                plannedMiss_ = false; // SERVE BOT nao erra de proposito (e treino de saque)
                missOffset_ = {};
                const float forehandBias = (settings.dominantHand == Hand::Right) ? 0.06f : -0.06f;
                chosenTargetX_ = Clamp(forehandBias + (NextRand01() * 2.0f - 1.0f) * 0.22f, -0.28f, 0.28f);
                chosenTargetZ_ = 0.68f + 0.34f * NextRand01();
            } else {
                plannedTopspin_ = (NextRand01() < profile_.topspinBias);

                // Escolhe alvo tatico na mesa do jogador dentro de zonas seguras
                const float sideRand = (NextRand01() * 2.0f - 1.0f);
                const float depthRand = NextRand01();
                const float maxSafeX = kTableHalfWidth * 0.82f;

                if (profile_.id == OpponentId::Kong) {
                    // Kong varia drops curtos e angulos cruzados afiados
                    const bool shortDrop = (NextRand01() < 0.35f);
                    chosenTargetX_ = ((ball.pos.x >= 0.0f) ? -1.0f : 1.0f) * maxSafeX * (0.60f + 0.35f * NextRand01());
                    chosenTargetZ_ = shortDrop ? (0.36f + 0.22f * depthRand) : (0.72f + 0.40f * depthRand);
                    if (shortDrop) {
                        plannedTopspin_ = false;
                    }
                } else if (profile_.id == OpponentId::Dragon) {
                    // Kazama pressiona os cantos profundos com angulos cortantes
                    chosenTargetX_ = ((NextRand01() < 0.5f) ? -1.0f : 1.0f) * maxSafeX * (0.72f + 0.25f * NextRand01());
                    chosenTargetZ_ = 0.84f + 0.31f * depthRand;
                } else if (profile_.id == OpponentId::Peco) {
                    // Peco ataca o lado aberto com loops profundos
                    chosenTargetX_ = Clamp(-ball.pos.x * 0.7f + sideRand * 0.30f, -maxSafeX, maxSafeX);
                    chosenTargetZ_ = 0.72f + 0.40f * depthRand;
                } else {
                    // Smile ("The Robot") joga consistente e profundo perto dos cantos medios
                    chosenTargetX_ = sideRand * maxSafeX * 0.72f;
                    chosenTargetZ_ = 0.68f + 0.38f * depthRand;
                }

                // Ruido inversamente proporcional a consistencia
                const float errScale = (1.0f - profile_.consistency) * 0.40f;
                chosenTargetX_ = Clamp(chosenTargetX_ + (NextRand01() * 2.0f - 1.0f) * errScale, -maxSafeX, maxSafeX);
                chosenTargetZ_ = Clamp(chosenTargetZ_ + (NextRand01() * 2.0f - 1.0f) * errScale * 0.5f, 0.35f, 1.15f);

                // ERRO HUMANO: quanto mais rapida/girada/longe a bola, maior a chance de falhar.
                // Bola facil quase sempre volta; bola dificil as vezes volta, as vezes nao.
                const float inSpeed = Length(ball.vel);
                const float inSpin = Length(ball.spinRadPerSec);
                const float reach = Clamp(std::fabs(ball.pos.x + ball.vel.x * 0.30f - inOutAiPaddle.pos.x) / 0.90f, 0.0f, 1.0f);
                const float difficulty = Clamp(0.50f * Clamp((inSpeed - 5.0f) / 9.0f, 0.0f, 1.0f) +
                                               0.25f * Clamp(inSpin / 450.0f, 0.0f, 1.0f) +
                                               0.25f * reach, 0.0f, 1.0f);
                const float missChance = Clamp((1.0f - profile_.consistency) * 0.60f +
                                               difficulty * difficulty * 0.50f, 0.02f, 0.55f);
                plannedBallCount_++;
                missOffset_ = {};
                plannedMiss_ = (NextRand01() < missChance);
                if (plannedMiss_) {
                    plannedMissCount_++;
                    const float kindRoll = NextRand01();
                    if (kindRoll < 0.45f) {
                        // Furada: le mal a bola e passa a raquete do lado (estica o braco e erra)
                        const float side = (NextRand01() < 0.5f) ? -1.0f : 1.0f;
                        missOffset_ = {side * (0.13f + 0.06f * NextRand01()), (NextRand01() - 0.35f) * 0.12f, 0.0f};
                    } else if (kindRoll < 0.75f) {
                        // Atrasado: reage tarde e tenta salvar com um golpe curto (as vezes ainda pega)
                        reactionTimer_ += 0.14f + 0.16f * NextRand01();
                    } else {
                        // Pega mal: a bola volta, mas sai longa ou pela lateral
                        if (NextRand01() < 0.5f) {
                            chosenTargetZ_ = 1.55f + 0.30f * NextRand01();
                        } else {
                            chosenTargetX_ = ((chosenTargetX_ >= 0.0f) ? 1.0f : -1.0f) * (kTableHalfWidth + 0.12f + 0.15f * NextRand01());
                        }
                    }
                }
            }
        }

        reactionTimer_ = std::max(0.0f, reactionTimer_ - dt);

        if (!sawAiBounce_ &&
            ball.pos.z < 0.0f && ball.pos.z >= -kTableHalfLength - kBallRadius &&
            std::fabs(ball.pos.x) <= kTableHalfWidth + kBallRadius &&
            ball.vel.y > 0.0f && prevBallVelY_ <= 0.0f) {
            sawAiBounce_ = true;
        }
        prevBallVelY_ = ball.vel.y;

        const bool alreadyBouncedOnAi =
            (match.bouncesOnCurrentSide >= 1 && match.lastBounceSide == MatchSide::Ai) || sawAiBounce_;

        // Avalia os 3 planos Z candidatos por oponente em uma unica integracao
        float candidatePlanes[3]{};
        if (isServeBot) {
            candidatePlanes[0] = -1.46f;
            candidatePlanes[1] = -1.18f;
            candidatePlanes[2] = -0.88f;
        } else {
            FillCandidatePlanesZ(profile_.id, candidatePlanes);
        }

        AiInterceptPrediction pred{};
        const bool hasPrediction = PredictAiInterceptSinglePass(
            ball,
            candidatePlanes,
            tableH,
            settings.spinMultiplier,
            settings.airDragScale,
            isServeBot ? 2.2f : 1.8f,
            ((match.mode == GameMode::Match || match.mode == GameMode::HeroMode) || isServeBot),
            alreadyBouncedOnAi,
            pred);

        if (!hasPrediction) {
            // Sem previsao valida de quique na mesa da IA: evita interceptar bolas longas fora da mesa
            if ((!isServeBot && (match.mode != GameMode::Match && match.mode != GameMode::HeroMode)) || alreadyBouncedOnAi) {
                holdTarget = {
                    Clamp(ball.pos.x, -1.0f, 1.0f),
                    Clamp(ball.pos.y, tableH + 0.12f, tableH + 0.55f),
                    readyPos_.z
                };
            } else if (ball.pos.z > 0.0f) {
                holdTarget = {
                    Clamp(ball.pos.x * 0.45f, -0.45f, 0.45f),
                    readyPos_.y,
                    readyPos_.z
                };
            }
            holdTarget += idleSway * 0.5f;
            holdSpeedLimit = maxMoveSpeed;
        } else {
            const Vec3 predVel = pred.vel;
            const float predTime = pred.timeSec;

            targetInterceptPos_ = pred.pos + missOffset_;
            targetInterceptPos_.x = Clamp(targetInterceptPos_.x, -1.25f, 1.25f);
            targetInterceptPos_.y = Clamp(targetInterceptPos_.y, tableH + 0.04f, tableH + 0.85f);

            // Calcula solucao balistica de retorno valido para a mesa do jogador
            const Vec3 landingTarget{chosenTargetX_, tableH + kBallRadius, chosenTargetZ_};
            const float distXZ = Length(Vec3{landingTarget.x - targetInterceptPos_.x, 0.0f, landingTarget.z - targetInterceptPos_.z});

            const bool highBall = (targetInterceptPos_.y > tableH + 0.32f);
            const bool serveBotHigh = isServeBot && (
                settings.botReturnStyle == BotReturnStyle::HighBall ||
                (settings.botReturnStyle == BotReturnStyle::Mixed && plannedTopspin_));

            float flightT = 0.36f;
            if (isServeBot) {
                flightT = serveBotHigh ? 0.64f : 0.34f;
            } else {
                float baseShotSpeed = 5.0f + 3.2f * profile_.aggressiveness + (highBall ? 1.8f : 0.0f);
                if (profile_.id == OpponentId::Dragon && highBall) {
                    baseShotSpeed += 0.8f;
                }
                baseShotSpeed = Clamp(baseShotSpeed, 4.8f, 10.2f);
                const float minFlightT = (profile_.id == OpponentId::Dragon && highBall) ? 0.19f : 0.24f;
                const float maxFlightT = (profile_.id == OpponentId::Kong && chosenTargetZ_ < 0.60f) ? 0.62f : 0.56f;
                flightT = Clamp(distXZ / baseShotSpeed, minFlightT, maxFlightT);
            }

            Vec3 vOut{};
            vOut.x = (landingTarget.x - targetInterceptPos_.x) / flightT;
            vOut.z = (landingTarget.z - targetInterceptPos_.z) / flightT;
            vOut.y = (landingTarget.y - targetInterceptPos_.y + 0.5f * kGravity * flightT * flightT) / flightT;

            // Compensa levemente o arrasto aerodinamico e o efeito Magnus para acertar a zona alvo
            const bool doTopspin = isServeBot ? serveBotHigh : (highBall || plannedTopspin_);
            vOut.x *= 1.07f;
            vOut.z *= 1.07f;
            if (isServeBot) {
                if (serveBotHigh) {
                    // Lob suave e alto para o jogador atacar
                    vOut.y += 0.14f;
                } else {
                    // Bola baixa e rasa com leve backspin/flat
                    vOut.y -= 0.06f;
                }
            } else if (doTopspin) {
                vOut.y += ((profile_.id == OpponentId::Peco) ? 0.35f : 0.30f) * profile_.topspinBias;
            } else {
                vOut.y -= ((profile_.id == OpponentId::Smile) ? 0.14f : 0.12f) * profile_.backspinBias;
            }

            // Garante folga segura sobre a rede (z = 0)
            if (vOut.z > 0.2f) {
                const float tNet = -targetInterceptPos_.z / vOut.z;
                const float yAtNet = targetInterceptPos_.y + vOut.y * tNet - 0.5f * kGravity * tNet * tNet;
                float minNetY = tableH + kNetHeight + 0.06f;
                if (isServeBot) {
                    minNetY = serveBotHigh
                        ? (tableH + kNetHeight + 0.43f)
                        : (tableH + kNetHeight + 0.045f);
                }
                if (yAtNet < minNetY && tNet > 1e-4f) {
                    vOut.y += (minNetY - yAtNet) / tNet;
                }
            }

            // Fecha a face no topspin (escova para cima) ou abre no backspin/chop
            float faceTiltY = 0.0f;
            if (isServeBot) {
                faceTiltY = serveBotHigh ? -0.015f : 0.025f;
            } else {
                faceTiltY = doTopspin
                    ? ((profile_.id == OpponentId::Peco) ? -0.045f : -0.03f)
                    : ((profile_.id == OpponentId::Smile) ? 0.040f : 0.03f);
            }
            Vec3 desiredNormal = Normalized(vOut - predVel * 0.55f, {0.0f, 0.1f, 1.0f});
            desiredNormal.y += faceTiltY;
            if (desiredNormal.z < 0.25f) {
                desiredNormal.z = 0.25f;
            }
            desiredNormal = Normalized(desiredNormal, {0.0f, 0.0f, 1.0f});
            targetRot_ = QuatFromPaddleNormal(desiredNormal);

            // Forehand (lado do braco da raquete, +X) com a ponta para fora; backhand cruzando o corpo.
            // Bola alta deita mais a raquete; bola baixa deixa a ponta mais para baixo/vertical.
            {
                const bool forehand = (targetInterceptPos_.x > -0.10f);
                const float hNorm = Clamp((targetInterceptPos_.y - (tableH + 0.10f)) / 0.50f, 0.0f, 1.0f);
                const float mag = 0.42f + 0.55f * hNorm;
                rollTarget_ = forehand ? -mag : mag;
            }

            // Resolve velocidade normal exata da raquete via restituicao:
            // vOut_n = (1 + e) * vPaddle_n - e * vIn_n
            const float e = inOutAiPaddle.restitution;
            const Vec3 vInContact = predVel + Cross(ball.spinRadPerSec * 0.90f, -desiredNormal * kBallRadius);
            const float vOutN = Dot(vOut, desiredNormal);
            const float vInN = Dot(predVel, desiredNormal);
            const float vPaddleN = (vOutN + e * vInN) / (1.0f + e);

            // Resolve componente tangencial exata considerando o spin incidente da bola:
            // vBallOut_t = vBallIn_t - 0.4 * (vInContact_t - vPaddle_t)  =>  vPaddle_t = (vOut_t - vBallIn_t)/0.4 + vInContact_t
            const Vec3 vOutT = vOut - vOutN * desiredNormal;
            const Vec3 vBallInT = predVel - vInN * desiredNormal;
            const Vec3 vInContactT = vInContact - Dot(vInContact, desiredNormal) * desiredNormal;
            Vec3 vPaddleT = (vOutT - vBallInT) * 2.5f + vInContactT;

            const float maxTan = maxSwingSpeed * 0.85f;
            const float tanMag = Length(vPaddleT);
            if (tanMag > maxTan && tanMag > 1e-6f) {
                vPaddleT *= (maxTan / tanMag);
            }

            Vec3 swingVel = desiredNormal * vPaddleN + vPaddleT;
            const float swingMag = Length(swingVel);
            if (swingMag > maxSwingSpeed) {
                swingVel *= (maxSwingSpeed / swingMag);
            }
            plannedSwingVel_ = swingVel;

            // Duracao do swing de aceleracao uniforme (a partir do repouso no backswing) que atinge
            // exatamente plannedSwingVel_ no contato respeitando o limite de aceleracao do perfil
            const float swingSpeed = Length(plannedSwingVel_);
            const float swingDur = Clamp(swingSpeed / (0.75f * maxAccel), 0.07f, 0.16f);
            // Bloqueio (velocidade normal negativa): essa parcela e mantida constante, para que o
            // backswing nunca fique a frente do ponto de contato
            const float swingVn = std::min(Dot(plannedSwingVel_, desiredNormal), 0.0f);
            const Vec3 swingVConst = desiredNormal * swingVn;
            const Vec3 backswingPos = targetInterceptPos_ - (plannedSwingVel_ - swingVConst) * (0.5f * swingDur) -
                                      swingVConst * swingDur;

            const bool legalToSwing = (!isServeBot && (match.mode != GameMode::Match && match.mode != GameMode::HeroMode)) || alreadyBouncedOnAi || pred.bouncedOnAi;
            if (!swinging_ && legalToSwing && reactionTimer_ <= 0.0f && predTime <= swingDur) {
                swinging_ = true;
                // Pouco tempo ate o contato: golpe curto/compacto (sem backswing completo)
                strokeDur_ = Clamp(predTime, 0.04f, swingDur);
            }

            if (swinging_ && strokeT_ <= 0.0f) {
                // Antes do contato: re-sincroniza o golpe com a previsao mais recente
                strokeT_ = -std::max(predTime, 0.0f);
                strokeIntercept_ = targetInterceptPos_;
                strokeVel_ = plannedSwingVel_;
                strokeNormal_ = desiredNormal;
            } else if (!swinging_ && reactionTimer_ <= 0.0f) {
                // Preparacao: leva a raquete ao ponto de backswing com a face ja orientada
                holdTarget = backswingPos;
                holdRot = targetRot_;
                holdRotRate = 12.0f;
                // Investida: quanto menos tempo ate o contato, mais rapido o deslocamento (ate o limite do swing)
                const float urgency = Clamp(0.35f / std::max(predTime, 0.05f), 1.0f, 2.2f);
                holdSpeedLimit = std::min(maxMoveSpeed * urgency, maxSwingSpeed);
            }
        }
    }

    // ------------------------------------------------------------------
    // Integracao de 2a ordem (mola criticamente amortecida + feed-forward) em sub-passos fixos
    // de 480Hz: independente do frame-rate, sem alocacao, sem teleporte e sem paradas bruscas.
    // ------------------------------------------------------------------
    constexpr float kFollowThroughSec = 0.14f;
    const Quat prevRot = inOutAiPaddle.rot;
    Vec3 pos = inOutAiPaddle.pos;
    Vec3 vel = inOutAiPaddle.linearVel;

    const int32_t subSteps = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(dt / kPhysicsDt - 1e-4f)));
    const float h = (dt > 0.0f) ? (dt / static_cast<float>(subSteps)) : 0.0f;
    for (int32_t k = 0; k < subSteps && h > 0.0f; ++k) {
        Vec3 pRef = holdTarget;
        Vec3 vRef{};
        Vec3 aRef{};
        float speedLimit = holdSpeedLimit;
        float w = omega;

        if (swinging_) {
            const float D = std::max(strokeDur_, 0.05f);
            const float tau = -strokeT_; // tempo ate o contato
            // Parcela de bloqueio (normal negativa) em velocidade constante; resto com aceleracao uniforme
            const Vec3 vConst = strokeNormal_ * std::min(Dot(strokeVel_, strokeNormal_), 0.0f);
            const Vec3 vAcc = strokeVel_ - vConst;
            if (tau >= D) {
                pRef = strokeIntercept_ - vAcc * (0.5f * D) - vConst * D;
            } else if (tau >= 0.0f) {
                // Swing: aceleracao uniforme do backswing ate o contato
                vRef = vAcc * (1.0f - tau / D) + vConst;
                pRef = strokeIntercept_ - vAcc * (tau * (1.0f - tau / (2.0f * D))) - vConst * tau;
                aRef = vAcc * (1.0f / D);
            } else {
                // Follow-through: desacelera atravessando o ponto de contato
                const float t = std::min(-tau, kFollowThroughSec);
                vRef = strokeVel_ * (1.0f - t / kFollowThroughSec);
                pRef = strokeIntercept_ + strokeVel_ * (t - t * t / (2.0f * kFollowThroughSec));
                aRef = strokeVel_ * (-1.0f / kFollowThroughSec);
            }
            speedLimit = maxSwingSpeed * 1.35f;
            w = std::max(omega * 2.0f, 36.0f);
        }

        Vec3 acc = aRef + (pRef - pos) * (w * w) + (vRef - vel) * (2.0f * w);
        const float accMag = Length(acc);
        const float accLimit = swinging_ ? maxAccel * 2.5f : maxAccel;
        if (accMag > accLimit) {
            acc *= (accLimit / accMag);
        }
        vel += acc * h;
        const float spd = Length(vel);
        if (spd > speedLimit) {
            vel *= (speedLimit / spd);
        }
        pos += vel * h;

        if (swinging_) {
            // Convergencia suave na trajetoria de referencia perto do contato (sem teleporte:
            // correcao limitada por sub-passo), para que pose e velocidade reais batam com o golpe
            const float D2 = std::max(strokeDur_, 0.05f);
            const float tau2 = -strokeT_;
            if (tau2 >= 0.0f && tau2 < D2) {
                const float k = 1.0f - tau2 / D2;
                const float kk = k * k * 0.5f;
                Vec3 dPos = (pRef + vRef * h - pos) * kk;
                const float maxCorr = maxSwingSpeed * 1.0f * h;
                const float dLen = Length(dPos);
                if (dLen > maxCorr && dLen > 1e-6f) {
                    dPos *= (maxCorr / dLen);
                }
                pos += dPos;
                vel += (vRef - vel) * kk;
            }
        }

        if (swinging_) {
            strokeT_ += h;
            if (strokeT_ >= kFollowThroughSec) {
                // Fim do follow-through: recuperacao para a base (hold)
                swinging_ = false;
                strokeT_ = 0.0f;
            }
        }
    }

    // Rotacao: slerp exponencial (independente de frame-rate) para a face do golpe/espera
    const float rotRate = swinging_ ? 30.0f : holdRotRate;
    const float rotAlpha = 1.0f - std::exp(-rotRate * dt);
    // Giro do pulso (roll em torno da normal da face - nao muda a fisica do contato, so a pegada)
    rollCur_ += (rollTarget_ - rollCur_) * (1.0f - std::exp(-(swinging_ ? 18.0f : 9.0f) * dt));
    const Quat rotTarget = (swinging_ ? targetRot_ : holdRot) *
                           Quat::FromAxisAngle({0.0f, 0.0f, 1.0f}, rollCur_);
    Quat newRot = Quat::Slerp(inOutAiPaddle.rot, rotTarget, rotAlpha).Normalized();

    // Velocidade angular derivada da rotacao efetivamente aplicada
    Vec3 angVel{};
    if (dt > 1e-5f) {
        Quat dq = (newRot * prevRot.Conjugate()).Normalized();
        if (dq.w < 0.0f) {
            dq = {-dq.x, -dq.y, -dq.z, -dq.w};
        }
        const float sinHalf = std::sqrt(dq.x * dq.x + dq.y * dq.y + dq.z * dq.z);
        if (sinHalf > 1e-6f) {
            const float angle = 2.0f * std::atan2(sinHalf, dq.w);
            angVel = Vec3{dq.x, dq.y, dq.z} * (angle / (sinHalf * dt));
            const float angMag = Length(angVel);
            if (angMag > 25.0f) {
                angVel *= (25.0f / angMag);
            }
        }
    }

    // Pulso visual: abre no backswing, fecha/cruza no follow-through (identidade no contato)
    {
        Quat wristTarget = Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, 0.10f * std::sin(auraTime_ * 2.3f));
        if (swinging_) {
            const float D = std::max(strokeDur_, 0.05f);
            const float ph = Clamp(-strokeT_ / D, -1.3f, 1.2f); // + antes do contato, - depois
            const float side = (rollTarget_ < 0.0f) ? 1.0f : -1.0f; // forehand / backhand
            wristTarget = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, ph * 0.60f * side) *
                          Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, -ph * 0.30f);
        }
        const float wa = 1.0f - std::exp(-(swinging_ ? 40.0f : 10.0f) * dt);
        wristCur_ = Quat::Slerp(wristCur_, wristTarget, wa).Normalized();
    }

    inOutAiPaddle.pos = pos;
    inOutAiPaddle.linearVel = vel;
    inOutAiPaddle.rot = newRot;
    inOutAiPaddle.angularVel = angVel;
}

void AiOpponent::LaunchAiServe(BallState& ball, float tableHeight, const GameSettings& settings) {
    const float h = Clamp(tableHeight, 0.65f, 0.90f);
    const float sideSign = (NextRand01() < 0.5f) ? -1.0f : 1.0f;
    const float startX = sideSign * (0.16f + 0.26f * NextRand01());
    const Vec3 startPos{startX, h + 0.30f, -1.34f};

    // Primeiro quique firme na metade da IA (z ~ -0.78) com velocidade para cruzar a rede
    const float targetX = -sideSign * (0.15f + 0.32f * NextRand01()) * (0.75f + 0.25f * profile_.aggressiveness);
    const float ownBounceZ = -0.78f;
    const float tOwn = 0.125f;

    const float vz = (ownBounceZ - startPos.z) / tOwn; // ~4.48 m/s
    const float ownBounceX = startPos.x + (targetX - startPos.x) * 0.32f;
    const float vx = (ownBounceX - startPos.x) / tOwn;
    const float vy = ((h + kBallRadius) - startPos.y + 0.5f * kGravity * tOwn * tOwn) / tOwn;

    // Ao viajar para +Z: spin.x > 0 e topspin, spin.x < 0 e backspin
    Vec3 spin{-25.0f, 0.0f, 0.0f};
    if (profile_.id == OpponentId::Kong) {
        spin = {-15.0f, sideSign * 120.0f, 0.0f}; // saque assinatura com sidespin
    } else if (profile_.id == OpponentId::Dragon) {
        spin = {45.0f, sideSign * 70.0f, 0.0f};
    } else if (profile_.id == OpponentId::Peco) {
        spin = {35.0f, sideSign * 45.0f, 0.0f};
    }
    spin *= Clamp(settings.spinMultiplier, 0.7f, 1.3f);

    ball.pos = startPos;
    ball.vel = {vx, vy, vz};
    ball.spinRadPerSec = spin;
    ball.visualRot = Quat::Identity();
    ball.active = true;
    ball.heldForServe = false;
}

} // namespace hpp
