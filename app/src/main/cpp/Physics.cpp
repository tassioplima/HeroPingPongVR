#include "Physics.h"
#include <algorithm>
#include <cmath>

namespace hpp {

namespace {

inline constexpr float kTableEdgeTolerance = 0.008f;
inline const float kSpinDecayPhysicsStep = std::exp(-0.22f * kPhysicsDt);
inline const float kSpinDecayPredStep = std::exp(-0.22f * (1.0f / 240.0f));
inline constexpr float kHeavyBallDip = 0.16f; // HERO MODE: mergulho extra (m/s^2 por (m/s)^2)

inline bool IsFiniteVec3(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool IsFiniteQuat(const Quat& q) {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

inline float ComputeSpinRpm(const Vec3& spinRadPerSec) {
    return Length(spinRadPerSec) * (60.0f / (2.0f * kPi));
}

inline void ClampBallKinematics(BallState& ball) {
    if (!IsFiniteVec3(ball.pos)) ball.pos = {0.0f, 1.0f, 0.5f};
    if (!IsFiniteVec3(ball.vel)) ball.vel = {};
    if (!IsFiniteVec3(ball.spinRadPerSec)) ball.spinRadPerSec = {};

    const float speed = Length(ball.vel);
    constexpr float kMaxBallSpeed = 52.0f;
    if (speed > kMaxBallSpeed) {
        ball.vel *= (kMaxBallSpeed / speed);
    }

    const float spin = Length(ball.spinRadPerSec);
    constexpr float kMaxSpinRad = 1200.0f;
    if (spin > kMaxSpinRad) {
        ball.spinRadPerSec *= (kMaxSpinRad / spin);
    }
}

inline PaddleState InterpolatePaddle(const PaddleState& a, const PaddleState& b, float t) {
    PaddleState out{};
    out.pos = Lerp(a.pos, b.pos, t);
    out.rot = Quat::Slerp(a.rot, b.rot, t).Normalized();
    out.linearVel = Lerp(a.linearVel, b.linearVel, t);
    out.angularVel = Lerp(a.angularVel, b.angularVel, t);
    out.restitution = a.restitution + (b.restitution - a.restitution) * t;
    out.rubberFriction = a.rubberFriction + (b.rubberFriction - a.rubberFriction) * t;
    return out;
}

inline bool PointInPaddleEllipse(float x, float y) {
    const float nx = x / kPaddleRadiusX;
    const float ny = y / kPaddleRadiusY;
    return (nx * nx + ny * ny) <= 1.0f;
}

// Resolve intersecao do segmento [local0, local1] com o cilindro eliptico |z| <= halfH.
// Calcula o intervalo do segmento dentro da faixa de espessura e testa a entrada pela face
// e tambem pela borda eliptica (golpes obliquos na borda nao atravessam a raquete).
inline bool SegmentHitsPaddleSlab(
    const Vec3& local0,
    const Vec3& local1,
    float halfH,
    float& outT,
    Vec3& outLocalHit,
    float& outNormalSignZ,
    bool& outStartedInsideZ)
{
    outStartedInsideZ = (std::fabs(local0.z) <= halfH);
    const float dz = local1.z - local0.z;

    float ta = 0.0f;
    float tb = 1.0f;
    if (std::fabs(dz) < 1e-7f) {
        if (!outStartedInsideZ) {
            return false;
        }
    } else {
        float t1 = (-halfH - local0.z) / dz;
        float t2 = (halfH - local0.z) / dz;
        if (t1 > t2) std::swap(t1, t2);
        ta = std::max(0.0f, t1);
        tb = std::min(1.0f, t2);
        if (ta > tb) {
            return false;
        }
    }

    const Vec3 pa = Lerp(local0, local1, ta);
    if (PointInPaddleEllipse(pa.x, pa.y)) {
        outT = ta;
        outLocalHit = pa;
        if (outStartedInsideZ) {
            outNormalSignZ = (local0.z >= 0.0f) ? 1.0f : -1.0f;
        } else {
            outNormalSignZ = (dz < 0.0f) ? 1.0f : -1.0f;
        }
        return true;
    }

    // Entrada lateral pela borda eliptica enquanto |z| <= halfH
    const float dx = local1.x - local0.x;
    const float dy = local1.y - local0.y;
    const float rx = kPaddleRadiusX;
    const float ry = kPaddleRadiusY;
    const float A = (dx * dx) / (rx * rx) + (dy * dy) / (ry * ry);
    if (A > 1e-9f) {
        const float B = 2.0f * ((local0.x * dx) / (rx * rx) + (local0.y * dy) / (ry * ry));
        const float C = (local0.x * local0.x) / (rx * rx) + (local0.y * local0.y) / (ry * ry) - 1.0f;
        const float disc = B * B - 4.0f * A * C;
        if (disc >= 0.0f) {
            const float t = (-B - std::sqrt(disc)) / (2.0f * A);
            if (t >= ta && t <= tb) {
                const Vec3 hit = Lerp(local0, local1, t);
                outT = t;
                outLocalHit = hit;
                outNormalSignZ = (hit.z >= 0.0f) ? 1.0f : -1.0f;
                return true;
            }
        }
    }

    return false;
}

inline void StepAeroCore(
    BallState& ball,
    float dt,
    float spinMultiplier,
    float airDragScale)
{
    Vec3 acc{0.0f, -kGravity * Clamp(ball.gravityScale, 0.1f, 1.0f), 0.0f};

    const float speed = Length(ball.vel);
    if (speed > 1e-5f) {
        const float dragK = (0.5f * kAirDensity * kBallDragCoeff * kBallArea * airDragScale) / kBallMass;
        acc -= (dragK * speed) * ball.vel;
    }

    // Efeito Magnus: a_magnus = kMagnusBaseFactor * spinMult * (omega x v)
    // HERO MODE: curva anime (3.2x) - a bola "dobra" no ar
    const float animeMagnus = ball.animePhysics ? 3.2f : 1.0f;
    acc += (kMagnusBaseFactor * spinMultiplier * animeMagnus) * Cross(ball.spinRadPerSec, ball.vel);
    // HERO MODE: BOLA PESADA - quanto mais forte a pancada indo para o lado da IA, mais ela "afunda" no
    // fim (mergulho extra proporcional a velocidade horizontal): da para bater com muita forca e cair na mesa
    // O mergulho so comeca depois de cruzar a rede (z < 0) e cresce ate ~40 cm dentro da mesa da IA,
    // entao a bola mantem a linha ate a rede e "cai pesada" no final.
    if (ball.animePhysics && ball.vel.z < 0.0f && ball.pos.z < 0.05f) {
        const float vh = std::sqrt(ball.vel.x * ball.vel.x + ball.vel.z * ball.vel.z);
        const float ramp = Clamp((0.05f - ball.pos.z) / 0.40f, 0.0f, 1.0f);
        acc.y -= ramp * std::min(kHeavyBallDip * vh * vh, 60.0f);
    }

    ball.vel += acc * dt;
    ball.pos += ball.vel * dt;

    // Decaimento suave do spin no ar (fator pre-calculado para 480Hz e predicao 240Hz)
    if (ball.animePhysics) {
        ball.spinRadPerSec *= std::exp(-0.08f * dt); // spin anime dura muito mais
    } else if (std::fabs(dt - kPhysicsDt) < 1e-7f) {
        ball.spinRadPerSec *= kSpinDecayPhysicsStep;
    } else if (std::fabs(dt - (1.0f / 240.0f)) < 1e-7f) {
        ball.spinRadPerSec *= kSpinDecayPredStep;
    } else {
        ball.spinRadPerSec *= std::exp(-0.22f * dt);
    }

    const float spinMag = Length(ball.spinRadPerSec);
    if (spinMag > 1e-3f) {
        const Quat dq = Quat::FromAxisAngle(ball.spinRadPerSec / spinMag, spinMag * dt);
        ball.visualRot = (dq * ball.visualRot).Normalized();
    }
}

inline bool ResolveTableBounceCore(
    BallState& ball,
    const Vec3& prevPos,
    float tableHeight,
    float spinMult,
    PhysicsEvent& outEvent)
{
    if (ball.vel.y >= 0.0f) return false;

    const float surfaceY = tableHeight;
    const float contactY = surfaceY + kBallRadius;
    if (ball.pos.y > contactY) return false;

    // Swept: se o passo comecou acima do plano de contato, avalia os limites da mesa no
    // instante exato do cruzamento (evita perder bolas de borda e tunelamento vertical rapido)
    Vec3 contact = ball.pos;
    if (prevPos.y > contactY) {
        const float denom = prevPos.y - ball.pos.y;
        const float t = (denom > 1e-9f) ? Clamp((prevPos.y - contactY) / denom, 0.0f, 1.0f) : 1.0f;
        contact = Lerp(prevPos, ball.pos, t);
    } else if (ball.pos.y < surfaceY - kTableThickness - kBallRadius) {
        return false;
    }
    if (std::fabs(contact.x) > kTableHalfWidth + kTableEdgeTolerance) return false;
    if (std::fabs(contact.z) > kTableHalfLength + kTableEdgeTolerance) return false;

    ball.pos.y = surfaceY + kBallRadius;

    const float vn = ball.vel.y;
    constexpr float kTableRestitution = 0.89f;
    constexpr float kTableFriction = 0.18f;

    const float jn = -(1.0f + kTableRestitution) * vn * kBallMass;
    const Vec3 rBall{0.0f, -kBallRadius, 0.0f};
    const Vec3 vContact = ball.vel + Cross(ball.spinRadPerSec, rBall);
    const Vec3 vRelT{vContact.x, 0.0f, vContact.z};
    const float vt = Length(vRelT);

    // Massa efetiva tangencial da casca esferica oca: 0.4 * m
    Vec3 jt = -vRelT * (0.4f * kBallMass);
    const float jtMax = kTableFriction * jn;
    const float jtMag = Length(jt);
    if (jtMag > jtMax && jtMag > 1e-8f) {
        jt *= (jtMax / jtMag);
    }

    const float spinScale = Clamp(spinMult, 0.5f, 1.5f);
    ball.vel += (Vec3{0.0f, jn, 0.0f} + jt) / kBallMass;
    ball.spinRadPerSec += (Cross(rBall, jt) / kBallInertia) * spinScale;

    // HERO MODE - "SPIN KICK": o spin agarra a mesa de forma exagerada.
    //   backspin forte -> a bola freia e VOLTA para quem bateu; topspin -> dispara rasante para frente;
    //   sidespin (eixo vertical) -> sai de lado "com tudo" para o lado da curva.
    outEvent.animeKick = 0.0f;
    if (ball.animePhysics) {
        const Vec3 w = ball.spinRadPerSec;
        if (Length(w) > 150.0f) {
            constexpr float kGain = 0.55f;
            // atrito de contato (omega x r, r = -R y) -> chute tangencial no sentido "real", so que gigante
            Vec3 kick{-w.z * kBallRadius * kGain, 0.0f, w.x * kBallRadius * kGain};
            // sidespin vira chute lateral na direcao da curva de Magnus
            const Vec3 vh{ball.vel.x, 0.0f, ball.vel.z};
            const float vhLen = Length(vh);
            if (vhLen > 0.3f && std::fabs(w.y) > 80.0f) {
                const Vec3 side = Cross(Vec3{0.0f, w.y, 0.0f}, vh / vhLen);
                const float sideLen = Length(side);
                if (sideLen > 1e-4f) {
                    kick += (side / sideLen) * std::min(std::fabs(w.y) * kBallRadius * 0.9f, 4.5f);
                }
            }
            const float k = Length(kick);
            constexpr float kMaxKick = 7.0f;
            if (k > kMaxKick) {
                kick *= kMaxKick / k;
            }
            ball.vel += kick;
            ball.spinRadPerSec *= 0.55f; // o chute "gasta" parte do spin
            outEvent.animeKick = std::min(k, kMaxKick);
        }
    }

    outEvent.type = (contact.z >= 0.0f)
        ? PhysicsEventType::TableBouncePlayer
        : PhysicsEventType::TableBounceAi;
    outEvent.worldPosTable = {contact.x, surfaceY, contact.z};
    outEvent.impactSpeed = -vn;
    outEvent.tangentialSpeed = vt;
    outEvent.spinRpm = ComputeSpinRpm(ball.spinRadPerSec);
    return true;
}

inline void PushEvent(PhysicsStepResult& result, const PhysicsEvent& ev) {
    if (result.eventCount < kMaxFrameEvents) {
        result.events[result.eventCount++] = ev;
    }
}

} // namespace

void Physics::ResetBall(BallState& ball, const Vec3& pos, const Vec3& vel, const Vec3& spin) {
    ball.pos = pos;
    ball.vel = vel;
    ball.spinRadPerSec = spin;
    ball.visualRot = Quat::Identity();
    ball.active = true;
    ball.heldForServe = false;
    ball.gravityScale = 1.0f;
    ClampBallKinematics(ball);

    accumulator_ = 0.0f;
    playerHitCooldown_ = 0.0f;
    player2HitCooldown_ = 0.0f;
    aiHitCooldown_ = 0.0f;
    netHitCooldown_ = 0.0f;
    tableContactLastStep_ = false;
}

void Physics::StepBallAerodynamics(BallState& ball, float dt, const GameSettings& settings) {
    const float spinMult = Clamp(settings.spinMultiplier, 0.7f, 1.3f);
    const float dragScale = Clamp(settings.airDragScale, 0.8f, 1.2f);
    StepAeroCore(ball, dt, spinMult, dragScale);
}

bool Physics::SweptBallVsPaddle(
    BallState& ball,
    const PaddleState& p0,
    const PaddleState& p1,
    float dt,
    float spinMult,
    PhysicsEvent& outEvent,
    float spinGain)
{
    if (!IsFiniteVec3(p0.pos) || !IsFiniteVec3(p1.pos) || !IsFiniteQuat(p0.rot) || !IsFiniteQuat(p1.rot)) {
        return false;
    }

    const Vec3 ballPrevPos = ball.pos - ball.vel * dt;
    const Vec3 ballCurrPos = ball.pos;

    const Quat q0Inv = p0.rot.Normalized().Conjugate();
    const Quat q1Inv = p1.rot.Normalized().Conjugate();

    const Vec3 local0 = q0Inv.RotateVec(ballPrevPos - p0.pos);
    const Vec3 local1 = q1Inv.RotateVec(ballCurrPos - p1.pos);

    const float halfH = kPaddleHalfThickness + kBallRadius;
    float tHit = 0.0f;
    Vec3 localHit{};
    float normalSignZ = 1.0f;
    bool startedInsideZ = false;

    if (!SegmentHitsPaddleSlab(local0, local1, halfH, tHit, localHit, normalSignZ, startedInsideZ)) {
        return false;
    }

    const PaddleState pHit = InterpolatePaddle(p0, p1, tHit);
    const Vec3 rLocalPaddle{localHit.x, localHit.y, normalSignZ * kPaddleHalfThickness};

    if (startedInsideZ) {
        const Vec3 rTestWorld = pHit.rot.RotateVec(rLocalPaddle);
        const Vec3 vPaddleTest = pHit.linearVel + Cross(pHit.angularVel, rTestWorld);
        const Vec3 vRelLocal = pHit.rot.Conjugate().RotateVec(ball.vel - vPaddleTest);
        if (std::fabs(vRelLocal.z) > 0.05f) {
            normalSignZ = (vRelLocal.z < 0.0f) ? 1.0f : -1.0f;
        }
    }

    const Vec3 rFinalLocal{localHit.x, localHit.y, normalSignZ * kPaddleHalfThickness};
    const Vec3 rLocalWorld = pHit.rot.RotateVec(rFinalLocal);
    const Vec3 n = Normalized(pHit.rot.RotateVec({0.0f, 0.0f, normalSignZ}), {0.0f, 0.0f, 1.0f});

    const Vec3 rBall = -n * kBallRadius;
    const Vec3 vContactBall = ball.vel + Cross(ball.spinRadPerSec, rBall);
    const Vec3 vContactPaddle = pHit.linearVel + Cross(pHit.angularVel, rLocalWorld);
    const Vec3 vRel = vContactBall - vContactPaddle;

    const float vn = Dot(vRel, n);
    if (vn >= 0.0f) {
        return false;
    }

    const float nx = localHit.x / kPaddleRadiusX;
    const float ny = localHit.y / kPaddleRadiusY;
    const float rNorm = Clamp(std::sqrt(nx * nx + ny * ny), 0.0f, 1.0f);

    float sweetSpot = 1.0f;
    if (rNorm > 0.45f) {
        const float u = Clamp((rNorm - 0.45f) / (1.0f - 0.45f), 0.0f, 1.0f);
        const float s = u * u * (3.0f - 2.0f * u);
        sweetSpot = 1.0f - s;
    }
    const float edgeFactor = 1.0f - sweetSpot;

    const float restitution = Clamp(pHit.restitution, 0.45f, 0.96f) * (1.0f - 0.15f * edgeFactor);
    const float mu = Clamp(pHit.rubberFriction, 0.25f, 1.60f) * (1.0f - 0.18f * edgeFactor);

    const float jn = -(1.0f + restitution) * vn * kBallMass;
    const Vec3 vRelT = vRel - vn * n;
    const float vt = Length(vRelT);

    Vec3 jt = -vRelT * (0.4f * kBallMass);
    const float jtMax = mu * jn;
    const float jtMag = Length(jt);
    if (jtMag > jtMax && jtMag > 1e-8f) {
        jt *= (jtMax / jtMag);
    }

    const float spinScale = Clamp(spinMult, 0.5f, 1.5f) * Clamp(spinGain, 0.5f, 2.5f);
    ball.vel += (jn * n + jt) / kBallMass;
    ball.spinRadPerSec += (Cross(rBall, jt) / kBallInertia) * spinScale;

    const Vec3 contactWorld = pHit.pos + rLocalWorld;
    ball.pos = contactWorld + n * (kBallRadius + 0.0005f);
    ClampBallKinematics(ball);

    outEvent.worldPosTable = contactWorld;
    outEvent.impactSpeed = -vn;
    outEvent.tangentialSpeed = vt;
    outEvent.spinRpm = ComputeSpinRpm(ball.spinRadPerSec);
    outEvent.sweetSpot = sweetSpot;
    return true;
}

bool Physics::ResolveTableCollision(BallState& ball, const Vec3& prevBallPos, float tableHeight, float spinMult, PhysicsEvent& outEvent) {
    return ResolveTableBounceCore(ball, prevBallPos, tableHeight, spinMult, outEvent);
}

bool Physics::ResolveNetCollision(BallState& ball, const Vec3& prevBallPos, float tableHeight, PhysicsEvent& outEvent) {
    if (netHitCooldown_ > 0.0f) return false;

    const float netMinY = tableHeight;
    const float netMaxY = tableHeight + kNetHeight;
    const float halfT = kNetThickness * 0.5f;

    const Vec3 minExpanded{-kNetHalfWidth - kBallRadius, netMinY, -halfT - kBallRadius};
    const Vec3 maxExpanded{kNetHalfWidth + kBallRadius, netMaxY + kBallRadius, halfT + kBallRadius};

    const Vec3 delta = ball.pos - prevBallPos;
    float tMin = 0.0f;
    float tMax = 1.0f;

    auto clipAxis = [&](float p0, float d, float bMin, float bMax) -> bool {
        if (std::fabs(d) < 1e-8f) {
            return (p0 >= bMin && p0 <= bMax);
        }
        const float invD = 1.0f / d;
        float t1 = (bMin - p0) * invD;
        float t2 = (bMax - p0) * invD;
        if (t1 > t2) std::swap(t1, t2);
        tMin = std::max(tMin, t1);
        tMax = std::min(tMax, t2);
        return tMin <= tMax;
    };

    if (!clipAxis(prevBallPos.x, delta.x, minExpanded.x, maxExpanded.x) ||
        !clipAxis(prevBallPos.y, delta.y, minExpanded.y, maxExpanded.y) ||
        !clipAxis(prevBallPos.z, delta.z, minExpanded.z, maxExpanded.z)) {
        return false;
    }

    auto closestOnNetBox = [&](const Vec3& p) -> Vec3 {
        return {
            Clamp(p.x, -kNetHalfWidth, kNetHalfWidth),
            Clamp(p.y, netMinY, netMaxY),
            Clamp(p.z, -halfT, halfT)
        };
    };

    auto distSqToNetBox = [&](const Vec3& p) -> float {
        return LengthSq(p - closestOnNetBox(p));
    };

    const float rSq = kBallRadius * kBallRadius;
    float tContact = tMin;
    Vec3 hitPos = Lerp(prevBallPos, ball.pos, tContact);
    float hitDistSq = distSqToNetBox(hitPos);

    if (hitDistSq >= rSq + 1e-5f) {
        // Quina da caixa expandida: busca o ponto de menor distancia dentro de [tMin, tMax]
        float lo = tMin;
        float hi = tMax;
        for (int i = 0; i < 8; ++i) {
            const float m1 = lo + (hi - lo) * (1.0f / 3.0f);
            const float m2 = hi - (hi - lo) * (1.0f / 3.0f);
            if (distSqToNetBox(Lerp(prevBallPos, ball.pos, m1)) <= distSqToNetBox(Lerp(prevBallPos, ball.pos, m2))) {
                hi = m2;
            } else {
                lo = m1;
            }
        }
        const float tBest = 0.5f * (lo + hi);
        if (distSqToNetBox(Lerp(prevBallPos, ball.pos, tBest)) >= rSq) {
            return false;
        }
        // Refina o instante de entrada exato em [tMin, tBest]
        float a = tMin;
        float b = tBest;
        for (int i = 0; i < 6; ++i) {
            const float mid = 0.5f * (a + b);
            if (distSqToNetBox(Lerp(prevBallPos, ball.pos, mid)) <= rSq) {
                b = mid;
            } else {
                a = mid;
            }
        }
        tContact = b;
        hitPos = Lerp(prevBallPos, ball.pos, tContact);
    } else if (tMin == 0.0f && hitDistSq >= rSq) {
        return false;
    }

    const Vec3 closest = closestOnNetBox(hitPos);
    const Vec3 diff = hitPos - closest;
    const float preSpeed = Length(ball.vel);

    // BOLA DE FOGO (Hero Time): ignora a rede, abre um buraco e segue em direcao ao oponente
    if (ball.pierceNet && ball.onFire) {
        ball.vel *= 0.97f;
        netHitCooldown_ = 0.30f;
        outEvent.type = PhysicsEventType::NetPierce;
        outEvent.worldPosTable = {Clamp(hitPos.x, -kNetHalfWidth, kNetHalfWidth),
                                  Clamp(hitPos.y, netMinY, netMaxY), 0.0f};
        outEvent.impactSpeed = preSpeed;
        outEvent.tangentialSpeed = 0.0f;
        outEvent.spinRpm = ComputeSpinRpm(ball.spinRadPerSec);
        return true;
    }
    const Vec3 fallbackNormal = {0.0f, 0.0f, (ball.vel.z >= 0.0f) ? -1.0f : 1.0f};
    const Vec3 n = Normalized(diff, fallbackNormal);

    // Bola raspou no topo da rede (net cord) vs malha da rede
    if (hitPos.y >= netMaxY - 0.006f && n.y > 0.35f) {
        ball.pos = {hitPos.x, netMaxY + kBallRadius + 0.001f, hitPos.z};
        ball.vel.y = std::max(0.45f, std::fabs(ball.vel.y) * 0.45f + 0.55f);
        ball.vel.z *= 0.62f;
        ball.vel.x *= 0.85f;
        ball.spinRadPerSec *= 0.75f;
    } else {
        ball.pos = closest + n * (kBallRadius + 0.001f);
        const float vn = Dot(ball.vel, n);
        if (vn < 0.0f) {
            // Malha da rede absorve a maior parte da energia
            const Vec3 vNormal = vn * n;
            const Vec3 vTangent = ball.vel - vNormal;
            ball.vel = vTangent * 0.35f - vNormal * 0.16f;
        } else {
            ball.vel *= 0.35f;
        }
        ball.spinRadPerSec *= 0.5f;
    }

    netHitCooldown_ = 0.08f;
    outEvent.type = PhysicsEventType::NetHit;
    outEvent.worldPosTable = closest;
    outEvent.impactSpeed = preSpeed;
    outEvent.tangentialSpeed = 0.0f;
    outEvent.spinRpm = ComputeSpinRpm(ball.spinRadPerSec);
    return true;
}

bool Physics::ResolveFloorCollision(BallState& ball, PhysicsEvent& outEvent) {
    if (ball.pos.y - kBallRadius > 0.0f || ball.vel.y >= 0.0f) {
        return false;
    }

    const float impactSpeed = -ball.vel.y;
    ball.pos.y = kBallRadius;
    ball.vel.y = impactSpeed * 0.72f;
    ball.vel.x *= 0.84f;
    ball.vel.z *= 0.84f;
    ball.spinRadPerSec *= 0.70f;

    outEvent.type = PhysicsEventType::FloorHit;
    outEvent.worldPosTable = {ball.pos.x, 0.0f, ball.pos.z};
    outEvent.impactSpeed = impactSpeed;
    outEvent.tangentialSpeed = Length(Vec3{ball.vel.x, 0.0f, ball.vel.z});
    outEvent.spinRpm = ComputeSpinRpm(ball.spinRadPerSec);
    return true;
}

PhysicsStepResult Physics::StepFrame(
    BallState& ball,
    const PaddleState& playerPrev, const PaddleState& playerCurr,
    const PaddleState& aiPrev, const PaddleState& aiCurr,
    float frameDtSec,
    const GameSettings& settings,
    const PaddleState* player2Prev,
    const PaddleState* player2Curr)
{
    PhysicsStepResult result{};

    if (!ball.active || ball.heldForServe) {
        return result;
    }

    if (!std::isfinite(frameDtSec) || frameDtSec <= 0.0f) {
        return result;
    }

    const float clampedDt = Clamp(frameDtSec, 0.0f, 0.05f);
    accumulator_ += clampedDt;

    int32_t steps = 0;
    while (accumulator_ + 1e-5f >= kPhysicsDt && steps < kMaxPhysicsSubsteps) {
        accumulator_ = std::max(0.0f, accumulator_ - kPhysicsDt);
        ++steps;
    }
    if (steps == kMaxPhysicsSubsteps && accumulator_ + 1e-5f >= kPhysicsDt) {
        accumulator_ = 0.0f;
    }
    if (steps <= 0) {
        return result;
    }

    result.substeps = static_cast<uint32_t>(steps);
    const float tableHeight = Clamp(settings.tableHeight, 0.65f, 0.90f);
    const float spinMult = Clamp(settings.spinMultiplier, 0.7f, 1.3f);
    const bool hasPlayer2 = (player2Prev != nullptr && player2Curr != nullptr);

    for (int32_t s = 0; s < steps; ++s) {
        playerHitCooldown_ = std::max(0.0f, playerHitCooldown_ - kPhysicsDt);
        player2HitCooldown_ = std::max(0.0f, player2HitCooldown_ - kPhysicsDt);
        aiHitCooldown_ = std::max(0.0f, aiHitCooldown_ - kPhysicsDt);
        netHitCooldown_ = std::max(0.0f, netHitCooldown_ - kPhysicsDt);

        const float t0 = static_cast<float>(s) / static_cast<float>(steps);
        const float t1 = static_cast<float>(s + 1) / static_cast<float>(steps);

        const Vec3 prevBallPos = ball.pos;
        StepBallAerodynamics(ball, kPhysicsDt, settings);

        auto checkPaddleHit = [&](float& cooldown,
                                  const PaddleState& prev, const PaddleState& curr,
                                  PhysicsEventType eventType) {
            if (cooldown > 0.0f) return;
            const PaddleState sub0 = InterpolatePaddle(prev, curr, t0);
            const PaddleState sub1 = InterpolatePaddle(prev, curr, t1);
            PhysicsEvent ev{};
            // HERO MODE: raquetada do jogador gera spin muito mais facil (1.9x)
            const float spinGain = (ball.animePhysics && eventType == PhysicsEventType::PaddleHitPlayer) ? 1.9f : 1.0f;
            if (SweptBallVsPaddle(ball, sub0, sub1, kPhysicsDt, spinMult, ev, spinGain)) {
                ev.type = eventType;
                cooldown = 0.08f;
                ball.gravityScale = 1.0f; // rebatida: fisica normal a partir daqui
                PushEvent(result, ev);
            }
        };

        checkPaddleHit(playerHitCooldown_, playerPrev, playerCurr, PhysicsEventType::PaddleHitPlayer);
        if (hasPlayer2) {
            checkPaddleHit(player2HitCooldown_, *player2Prev, *player2Curr, PhysicsEventType::PaddleHitPlayer);
        }
        checkPaddleHit(aiHitCooldown_, aiPrev, aiCurr, PhysicsEventType::PaddleHitAi);

        {
            PhysicsEvent ev{};
            if (ResolveNetCollision(ball, prevBallPos, tableHeight, ev)) {
                PushEvent(result, ev);
            }
        }
        {
            PhysicsEvent ev{};
            const bool tableContact = ResolveTableCollision(ball, prevBallPos, tableHeight, spinMult, ev);
            // Contato de repouso/rolagem (micro-quiques da gravidade a cada sub-step) nao gera eventos
            // repetidos: evita inundar audio/regras com dezenas de "quiques" por frame
            if (tableContact && !(tableContactLastStep_ && ev.impactSpeed < 0.15f)) {
                PushEvent(result, ev);
            }
            tableContactLastStep_ = tableContact;
        }
        {
            PhysicsEvent ev{};
            if (ResolveFloorCollision(ball, ev)) {
                PushEvent(result, ev);
            }
        }
    }

    return result;
}

bool Physics::PredictBallAtPlaneZ(
    const BallState& ball,
    float targetZ,
    float tableHeight,
    float spinMultiplier,
    float airDragScale,
    float maxHorizonSec,
    Vec3& outPos,
    Vec3& outVel,
    float& outTimeSec)
{
    if (!ball.active || ball.heldForServe || maxHorizonSec <= 0.0f) {
        return false;
    }

    BallState sim = ball;
    ClampBallKinematics(sim);

    const float clampedTableH = Clamp(tableHeight, 0.65f, 0.90f);
    const float clampedSpin = Clamp(spinMultiplier, 0.7f, 1.3f);
    const float clampedDrag = Clamp(airDragScale, 0.8f, 1.2f);
    constexpr float kPredDt = 1.0f / 240.0f;

    if (std::fabs(sim.pos.z - targetZ) < 1e-4f) {
        outPos = sim.pos;
        outVel = sim.vel;
        outTimeSec = 0.0f;
        return true;
    }

    float elapsed = 0.0f;
    while (elapsed < maxHorizonSec) {
        const Vec3 prevPos = sim.pos;
        const Vec3 prevVel = sim.vel;

        StepAeroCore(sim, kPredDt, clampedSpin, clampedDrag);

        PhysicsEvent dummy{};
        ResolveTableBounceCore(sim, prevPos, clampedTableH, clampedSpin, dummy);

        if (sim.pos.y <= kBallRadius && sim.vel.y < 0.0f) {
            return false;
        }

        const float dzPrev = prevPos.z - targetZ;
        const float dzCurr = sim.pos.z - targetZ;
        if ((dzPrev <= 0.0f && dzCurr >= 0.0f) || (dzPrev >= 0.0f && dzCurr <= 0.0f)) {
            const float denom = sim.pos.z - prevPos.z;
            const float frac = (std::fabs(denom) > 1e-6f)
                ? Clamp((targetZ - prevPos.z) / denom, 0.0f, 1.0f)
                : 0.0f;
            outPos = Lerp(prevPos, sim.pos, frac);
            outVel = Lerp(prevVel, sim.vel, frac);
            outTimeSec = elapsed + frac * kPredDt;
            return true;
        }

        elapsed += kPredDt;
    }

    return false;
}

} // namespace hpp
