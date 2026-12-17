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

Vec3 MoveTowards(const Vec3& curr, const Vec3& target, float maxDelta) {
    const Vec3 diff = target - curr;
    const float dist = Length(diff);
    if (dist <= maxDelta || dist < 1e-6f) {
        return target;
    }
    return curr + diff * (maxDelta / dist);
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
    swingPhase_ = 0.0f;
    trackingIncoming_ = false;
    swinging_ = false;
    sawAiBounce_ = false;
    prevBallVelY_ = 0.0f;
}

void AiOpponent::Update(
    float dtSec,
    const BallState& ball,
    const MatchState& match,
    const GameSettings& settings,
    PaddleState& inOutAiPaddle,
    float& outAuraIntensity)
{
    const float dt = Clamp(dtSec, 0.0f, 0.05f);
    auraTime_ += dt;
    const float tableH = Clamp(settings.tableHeight, 0.65f, 0.90f);
    const bool isServeBot = (match.mode == GameMode::ServeBot);
    const float maxMoveSpeed = isServeBot ? std::max(profile_.maxMoveSpeed, 6.8f) : profile_.maxMoveSpeed;
    const float maxSwingSpeed = isServeBot ? std::max(profile_.maxSwingSpeed, 17.5f) : profile_.maxSwingSpeed;
    readyPos_ = {0.0f, tableH + 0.28f, isServeBot ? -1.48f : profile_.readyZ};

    inOutAiPaddle.restitution = 0.84f + 0.06f * profile_.aggressiveness;
    inOutAiPaddle.rubberFriction = 0.95f + 0.25f * profile_.topspinBias;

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

    const bool ballComingToAi = ball.active && !ball.heldForServe && (ball.vel.z < -0.25f);
    const bool waitOwnServeBounce = (match.mode == GameMode::Match &&
                                     match.phase == RallyPhase::ServeBounceOwn &&
                                     match.lastHitter == MatchSide::Ai);

    if (!ballComingToAi || waitOwnServeBounce) {
        trackingIncoming_ = false;
        swinging_ = false;
        swingPhase_ = 0.0f;
        sawAiBounce_ = false;
        prevBallVelY_ = ball.vel.y;
        plannedSwingVel_ = {};

        const Vec3 prevPos = inOutAiPaddle.pos;
        inOutAiPaddle.pos = MoveTowards(inOutAiPaddle.pos, readyPos_, maxMoveSpeed * 0.75f * dt);
        inOutAiPaddle.rot = Quat::Slerp(inOutAiPaddle.rot, Quat::Identity(), Clamp(dt * 8.0f, 0.0f, 1.0f));
        inOutAiPaddle.linearVel = (dt > 1e-5f) ? (inOutAiPaddle.pos - prevPos) / dt : Vec3{};
        inOutAiPaddle.angularVel = {};
        return;
    }

    if (!trackingIncoming_) {
        trackingIncoming_ = true;
        swinging_ = false;
        swingPhase_ = 0.0f;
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
        (match.mode == GameMode::Match || isServeBot),
        alreadyBouncedOnAi,
        pred);

    const Vec3 predPos = hasPrediction ? pred.pos : readyPos_;
    const Vec3 predVel = hasPrediction ? pred.vel : Vec3{};
    const float predTime = hasPrediction ? pred.timeSec : 0.5f;
    const bool predBouncedOnAi = hasPrediction ? pred.bouncedOnAi : alreadyBouncedOnAi;

    if (!hasPrediction) {
        // Sem previsao valida de quique na mesa da IA: evita interceptar bolas longas fora da mesa
        Vec3 fallbackTarget = readyPos_;
        if ((!isServeBot && match.mode != GameMode::Match) || alreadyBouncedOnAi) {
            fallbackTarget = {
                Clamp(ball.pos.x, -1.0f, 1.0f),
                Clamp(ball.pos.y, tableH + 0.12f, tableH + 0.55f),
                readyPos_.z
            };
        } else if (ball.pos.z > 0.0f) {
            fallbackTarget = {
                Clamp(ball.pos.x * 0.45f, -0.45f, 0.45f),
                readyPos_.y,
                readyPos_.z
            };
        }
        swinging_ = false;
        swingPhase_ = 0.0f;
        const Vec3 prevPos = inOutAiPaddle.pos;
        inOutAiPaddle.pos = MoveTowards(inOutAiPaddle.pos, fallbackTarget, maxMoveSpeed * dt);
        inOutAiPaddle.rot = Quat::Slerp(inOutAiPaddle.rot, Quat::Identity(), Clamp(dt * 8.0f, 0.0f, 1.0f));
        inOutAiPaddle.linearVel = (dt > 1e-5f) ? (inOutAiPaddle.pos - prevPos) / dt : Vec3{};
        inOutAiPaddle.angularVel = {};
        return;
    }

    targetInterceptPos_ = predPos;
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

    // Fecha levemente a face no topspin ou abre no backspin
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

    const bool legalToSwing = (!isServeBot && match.mode != GameMode::Match) || alreadyBouncedOnAi || predBouncedOnAi;
    if (!swinging_ && legalToSwing && reactionTimer_ <= 0.0f && predTime <= 0.085f) {
        swinging_ = true;
        swingPhase_ = 0.0f;
    }

    const Vec3 prepPos = targetInterceptPos_ - desiredNormal * 0.14f;
    const Vec3 prevPos = inOutAiPaddle.pos;
    if (swinging_) {
        swingPhase_ += dt;
        // Interpola suavemente de prepPos para targetInterceptPos_ sem puxar para tras alem de prepPos
        Vec3 sweepTarget = targetInterceptPos_;
        if (predTime >= 0.0f) {
            const float u = 1.0f - Clamp(predTime / 0.085f, 0.0f, 1.0f);
            sweepTarget = Lerp(prepPos, targetInterceptPos_, u);
        } else {
            const float followDist = Clamp(Length(plannedSwingVel_) * std::min(-predTime, 0.03f), 0.0f, 0.20f);
            const Vec3 followDir = Normalized(plannedSwingVel_, desiredNormal);
            sweepTarget = targetInterceptPos_ + followDir * followDist;
        }
        inOutAiPaddle.pos = MoveTowards(inOutAiPaddle.pos, sweepTarget, maxSwingSpeed * 1.35f * dt);
        inOutAiPaddle.rot = Quat::Slerp(inOutAiPaddle.rot, targetRot_, Clamp(dt * 45.0f, 0.0f, 1.0f));
        inOutAiPaddle.linearVel = plannedSwingVel_;
        inOutAiPaddle.angularVel = {};
        if (swingPhase_ > 0.16f) {
            swinging_ = false;
        }
    } else if (reactionTimer_ <= 0.0f) {
        // Prepara a raquete logo atras do ponto de interceptacao
        inOutAiPaddle.pos = MoveTowards(inOutAiPaddle.pos, prepPos, maxMoveSpeed * dt);
        inOutAiPaddle.rot = Quat::Slerp(inOutAiPaddle.rot, targetRot_, Clamp(dt * 12.0f, 0.0f, 1.0f));
        inOutAiPaddle.linearVel = (dt > 1e-5f) ? (inOutAiPaddle.pos - prevPos) / dt : Vec3{};
        inOutAiPaddle.angularVel = {};
    } else {
        inOutAiPaddle.linearVel = {};
        inOutAiPaddle.angularVel = {};
    }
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
