// HeroPingPongVR - Standalone physics fuzz + AI balance + soft-lock simulation harness.
// Build (from repo root):
//   g++ -std=c++17 -O2 -Wall -Wextra -Werror -static -Iapp/src/main/cpp tests/sim/physics_fuzz.cpp
//       app/src/main/cpp/{Physics,AiOpponent,GameLogic,Settings,VrUi,Haptics}.cpp -o /tmp/hpp/fuzz.exe
// Exits non-zero on any invariant violation.
#include "AiOpponent.h"
#include "CoreTypes.h"
#ifndef HPP_FUZZ_AI_ONLY
#include "GameLogic.h"
#endif
#include "Physics.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <cstdlib>

using namespace hpp;

namespace {

int gFailures = 0;
int gChecks = 0;

#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        ++gChecks;                                                         \
        if (!(cond)) {                                                     \
            if (gFailures < 40) {                                          \
                std::fprintf(stderr, "[FAIL] %s:%d %s :: ", __FILE__, __LINE__, #cond); \
                std::fprintf(stderr, __VA_ARGS__);                         \
                std::fprintf(stderr, "\n");                                \
            }                                                              \
            ++gFailures;                                                   \
        }                                                                  \
    } while (0)

struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
    float U() {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return static_cast<float>(s & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    }
    float R(float lo, float hi) { return lo + (hi - lo) * U(); }
};

bool Finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Energia mecanica especifica (J/kg): translacao + potencial + rotacao (casca esferica)
float SpecificEnergy(const BallState& b) {
    const float rot = 0.5f * (kBallInertia / kBallMass) * LengthSq(b.spinRadPerSec);
    return 0.5f * LengthSq(b.vel) + kGravity * b.pos.y + rot;
}

PaddleState FarPaddle(float z) {
    PaddleState p{};
    p.pos = {0.0f, -10.0f, z};
    return p;
}

// ---------------------------------------------------------------------------
// 1. Fuzz de tiros aleatorios: NaN, tunelamento na mesa/rede, energia, soft-lock
// ---------------------------------------------------------------------------
void FuzzShots(int count) {
    Rng rng(0xC0FFEEu);
    int eventFlood = 0, tableTunnel = 0, netTunnel = 0, energyGain = 0, nanCount = 0, stuck = 0;
    float worstGain = 0.0f;

    for (int i = 0; i < count; ++i) {
        GameSettings s{};
        s.tableHeight = kDefaultTableHeight;
        const float h = s.tableHeight;
        const float frameDt = (i % 3 == 0) ? 1.0f / 72.0f : ((i % 3 == 1) ? 1.0f / 90.0f : 1.0f / 120.0f);

        const Vec3 start{rng.R(-0.7f, 0.7f), h + rng.R(0.03f, 0.7f), rng.R(0.9f, 1.7f)};
        const Vec3 aim{rng.R(-0.9f, 0.9f), h + rng.R(-0.2f, 0.4f), rng.R(-1.5f, 0.3f)};
        const float speed = rng.R(2.0f, 41.7f); // ate 150 km/h
        const Vec3 vel = Normalized(aim - start, {0.0f, 0.0f, -1.0f}) * speed;
        const Vec3 spin{rng.R(-1000.0f, 1000.0f), rng.R(-600.0f, 600.0f), rng.R(-300.0f, 300.0f)};

        Physics phys;
        BallState ball{};
        phys.ResetBall(ball, start, vel, spin);
        const PaddleState farP = FarPaddle(6.0f);
        const PaddleState farA = FarPaddle(-6.0f);

        bool floorHit = false;
        float sinceNet = 10.0f;
        int lastFrameEvents = 0;
        for (int f = 0; f < static_cast<int>(12.0f / frameDt) && !floorHit; ++f) {
            const BallState before = ball;
            const PhysicsStepResult r = phys.StepFrame(ball, farP, farP, farA, farA, frameDt, s);
            bool tableEv = false, netEv = false, other = false;
            for (uint32_t e = 0; e < r.eventCount; ++e) {
                const auto t = r.events[e].type;
                if (t == PhysicsEventType::TableBouncePlayer || t == PhysicsEventType::TableBounceAi) tableEv = true;
                else if (t == PhysicsEventType::NetHit || t == PhysicsEventType::NetPierce) netEv = true;
                else if (t == PhysicsEventType::FloorHit) { floorHit = true; other = true; }
                else other = true;
            }
            sinceNet = netEv ? 0.0f : sinceNet + frameDt;
            lastFrameEvents = static_cast<int>(r.eventCount);

            if (!Finite(ball.pos) || !Finite(ball.vel) || !Finite(ball.spinRadPerSec)) {
                ++nanCount;
                break;
            }

            // Tunelamento na mesa: o segmento do frame cruza o plano de contato dentro da mesa
            // (margem interna de 1 cm), a bola termina abaixo do plano e nao houve quique.
            const float contactY = h + kBallRadius;
            if (!tableEv && before.pos.y > contactY + 1e-4f && ball.pos.y < contactY - 0.004f) {
                const float t = (before.pos.y - contactY) / (before.pos.y - ball.pos.y);
                const Vec3 c = Lerp(before.pos, ball.pos, t);
                if (std::fabs(c.x) < kTableHalfWidth - 0.01f && std::fabs(c.z) < kTableHalfLength - 0.01f) {
                    ++tableTunnel;
                }
            }

            // Tunelamento na rede: cruza z=0 abaixo do topo da rede, acima da mesa, sem NetHit recente
            if ((before.pos.z > 0.0f) != (ball.pos.z > 0.0f) && sinceNet > 0.1f) {
                const float t = before.pos.z / (before.pos.z - ball.pos.z);
                const Vec3 c = Lerp(before.pos, ball.pos, t);
                if (std::fabs(c.x) < kNetHalfWidth - 0.01f && c.y > h + kBallRadius + 0.005f &&
                    c.y < h + kNetHeight - 0.005f) {
                    ++netTunnel;
                }
            }

            // Energia: quiques na mesa (sem outros eventos) nunca devem ganhar energia
            if (tableEv && !netEv && !other) {
                const float e0 = SpecificEnergy(before);
                const float e1 = SpecificEnergy(ball);
                const float gain = e1 - e0;
                if (gain > 0.01f * e0 + 0.30f) {
                    ++energyGain;
                    worstGain = std::max(worstGain, gain);
                }
            }
        }
        // Bola morta parada/rolando lentamente (ex.: encostada na rede) e valida para a fisica;
        // o GameLogic encerra o ponto via regras/watchdog. Soft-lock = ainda em movimento apos 12 s.
        if (!floorHit && Length(Vec3{ball.vel.x, 0.0f, ball.vel.z}) > 0.10f) {
            if (stuck < 5) {
                std::printf("  stuck sample: spin(%.6g,%.6g,%.6g) start(%.9g,%.9g,%.9g) v(%.9g,%.9g,%.9g) dt=%.6g -> pos(%.3f,%.3f,%.3f) vel(%.3f,%.3f,%.3f)\n",
                            spin.x, spin.y, spin.z, start.x, start.y, start.z, vel.x, vel.y, vel.z, frameDt, ball.pos.x, ball.pos.y, ball.pos.z,
                            ball.vel.x, ball.vel.y, ball.vel.z);
            }
            ++stuck;
        }
        if (!floorHit && lastFrameEvents > 2) {
            ++eventFlood;
        }
    }

    std::printf("[fuzz] %d shots: tableTunnel=%d netTunnel=%d energyGain=%d (worst %.3f J/kg) nan=%d stillMovingAfter12s=%d restingEventFlood=%d\n",
                count, tableTunnel, netTunnel, energyGain, worstGain, nanCount, stuck, eventFlood);
    CHECK(nanCount == 0, "NaN propagated in %d shots", nanCount);
    CHECK(tableTunnel == 0, "%d shots tunneled/missed the table", tableTunnel);
    CHECK(netTunnel == 0, "%d shots tunneled through the net", netTunnel);
    CHECK(energyGain == 0, "%d table bounces gained energy", energyGain);
    CHECK(stuck == 0, "%d shots still moving after 12 s without reaching the floor (soft-lock)", stuck);
    CHECK(eventFlood == 0, "%d resting balls still emit a bounce event every sub-step", eventFlood);
}

// ---------------------------------------------------------------------------
// 2. Tunelamento na raquete: raquete parada/movel atravessada por bolas rapidas
// ---------------------------------------------------------------------------
void FuzzPaddle(int count) {
    Rng rng(0xBADA55u);
    int tunnels = 0, misses = 0, nan = 0;
    GameSettings s{};
    for (int i = 0; i < count; ++i) {
        const float paddleSpeed = rng.R(0.0f, 20.0f);
        PaddleState p0{};
        p0.pos = {rng.R(-0.3f, 0.3f), 1.0f + rng.R(-0.1f, 0.1f), -1.0f};
        p0.rot = Quat::FromEulerYXZ(rng.R(-0.5f, 0.5f), rng.R(-0.5f, 0.5f), rng.R(-3.0f, 3.0f));
        const Vec3 n = p0.rot.RotateVec({0.0f, 0.0f, 1.0f});
        p0.linearVel = n * paddleSpeed;
        const float frameDt = 1.0f / 90.0f;

        // Bola mirando um ponto dentro de 70% da elipse, vindo de +Z
        const Vec3 aimLocal{rng.R(-0.7f, 0.7f) * kPaddleRadiusX * 0.7f, rng.R(-0.7f, 0.7f) * kPaddleRadiusY * 0.7f, 0.0f};
        const Vec3 aimWorld = p0.pos + p0.rot.RotateVec(aimLocal);
        const float ballSpeed = rng.R(3.0f, 41.7f);
        const Vec3 dir = Normalized(Vec3{rng.R(-0.15f, 0.15f), rng.R(-0.1f, 0.1f), -1.0f});
        // Ponto de partida tal que o encontro ocorra em ~0.1 s considerando o movimento da raquete
        const float tMeet = 0.06f;
        const Vec3 start = aimWorld + p0.linearVel * tMeet - dir * (ballSpeed * tMeet) +
                           Vec3{0.0f, 0.5f * kGravity * tMeet * tMeet, 0.0f};

        Physics phys;
        BallState ball{};
        phys.ResetBall(ball, start, dir * ballSpeed, {rng.R(-400.0f, 400.0f), rng.R(-400.0f, 400.0f), 0.0f});
        const PaddleState farP = FarPaddle(6.0f);
        PaddleState prev = p0, curr = p0;
        bool hit = false, passed = false;
        for (int f = 0; f < 40 && !hit; ++f) {
            prev = curr;
            curr.pos = prev.pos + curr.linearVel * frameDt;
            const BallState before = ball;
            const PhysicsStepResult r = phys.StepFrame(ball, farP, farP, prev, curr, frameDt, s);
            for (uint32_t e = 0; e < r.eventCount; ++e) {
                if (r.events[e].type == PhysicsEventType::PaddleHitAi) hit = true;
            }
            if (!Finite(ball.pos) || !Finite(ball.vel)) { ++nan; break; }
            if (!hit) {
                // Lado da face (+Z local) no inicio e no fim do frame
                const Quat qi = curr.rot.Conjugate();
                const Vec3 l0 = prev.rot.Conjugate().RotateVec(before.pos - prev.pos);
                const Vec3 l1 = qi.RotateVec(ball.pos - curr.pos);
                if (l0.z > 0.0f && l1.z < 0.0f) {
                    const float t = l0.z / (l0.z - l1.z);
                    const Vec3 c = Lerp(l0, l1, t);
                    const float nx = c.x / kPaddleRadiusX, ny = c.y / kPaddleRadiusY;
                    if (nx * nx + ny * ny < 0.81f) { passed = true; break; }
                }
            }
        }
        if (passed) {
            if (tunnels < 4) {
                std::printf("  paddle tunnel: paddleSpeed=%.2f ballSpeed=%.2f start(%.3f %.3f %.3f) dir(%.3f %.3f %.3f) n(%.2f %.2f %.2f)\n",
                            paddleSpeed, ballSpeed, start.x, start.y, start.z, dir.x, dir.y, dir.z, n.x, n.y, n.z);
            }
            ++tunnels;
        }
        else if (!hit) ++misses;
    }
    std::printf("[paddle] %d shots (paddle up to 20 m/s, ball up to 150 km/h): tunnels=%d noContact=%d nan=%d\n",
                count, tunnels, misses, nan);
    CHECK(tunnels == 0, "%d balls passed through the paddle face", tunnels);
    CHECK(nan == 0, "%d NaN", nan);
}

// ---------------------------------------------------------------------------
// 3. Balanco da IA: taxa de devolucao valida por oponente e por faixa de velocidade
// ---------------------------------------------------------------------------
struct ReturnStats { int attempts = 0; int returned = 0; int hits = 0; float maxPaddleJumpPerFrame = 0.0f; float maxPaddleAccel = 0.0f; };

ReturnStats RunAiBalance(OpponentId id, float minKmh, float maxKmh, int count, uint32_t seed, float frameDt,
                         bool anime = false) {
    Rng rng(seed);
    ReturnStats st{};
    GameSettings s{};
    s.opponent = id;
    const float h = s.tableHeight;
    AiOpponent ai;
    ai.Reset(id, h);
    PaddleState aiCurr{};
    aiCurr.pos = {0.0f, h + 0.28f, -1.58f};

    for (int i = 0; i < count; ++i) {
        // Tiro do jogador que quica legalmente no lado da IA
        const float kmh = rng.R(minKmh, maxKmh);
        const Vec3 start{rng.R(-0.5f, 0.5f), h + rng.R(0.15f, 0.40f), 1.45f};
        const Vec3 land{rng.R(-0.6f, 0.6f), h + kBallRadius, rng.R(-1.2f, -0.35f)};
        const Vec3 d{land.x - start.x, 0.0f, land.z - start.z};
        const float horiz = kmh / 3.6f;
        const float T = Length(d) / horiz;
        Vec3 v = d * (1.0f / T);
        v.y = (land.y - start.y + 0.5f * kGravity * T * T) / T;
        const float spinK = anime ? 2.0f : 1.0f; // HERO MODE: spin bem mais forte
        const Vec3 spin{rng.R(-250.0f, 250.0f) * spinK, rng.R(-120.0f, 120.0f) * spinK, 0.0f};
        {
            // Pre-simulacao sem raquetes: corrige vy ate o primeiro quique cair no lado da IA
            for (int it = 0; it < 12; ++it) {
                Physics pre;
                BallState b{};
                pre.ResetBall(b, start, v, spin);
                b.animePhysics = anime;
                const PaddleState far = FarPaddle(6.0f);
                int verdict = 0; // 1=ok, -1=curto/rede, 2=longo
                for (int f = 0; f < 300 && verdict == 0; ++f) {
                    const PhysicsStepResult r = pre.StepFrame(b, far, far, far, far, frameDt, s);
                    for (uint32_t e = 0; e < r.eventCount && verdict == 0; ++e) {
                        const auto t = r.events[e].type;
                        if (t == PhysicsEventType::TableBounceAi) verdict = 1;
                        else if (t == PhysicsEventType::FloorHit) verdict = (b.pos.z < 0.0f) ? 2 : -1;
                        else verdict = -1;
                    }
                }
                if (verdict == 1) break;
                v.y += (verdict == 2) ? -0.25f : 0.25f;
            }
        }

        Physics phys;
        BallState ball{};
        phys.ResetBall(ball, start, v, spin);
        ball.animePhysics = anime;
        MatchState m{};
        m.mode = anime ? GameMode::HeroMode : GameMode::Match;
        m.opponent = id;
        m.phase = RallyPhase::InRally;
        m.lastHitter = MatchSide::Player;
        m.lastBounceSide = MatchSide::Player;
        m.bouncesOnCurrentSide = 0;

        const PaddleState farP = FarPaddle(6.0f);
        bool legalStart = false, decided = false, success = false, aiHit = false;
        float aura = 0.0f;
        Vec3 prevVel = aiCurr.linearVel;
        for (int f = 0; f < static_cast<int>(4.0f / frameDt) && !decided; ++f) {
            const PaddleState aiPrev = aiCurr;
            ai.Update(frameDt, ball, m, s, aiCurr, aura);
            st.maxPaddleJumpPerFrame = std::max(st.maxPaddleJumpPerFrame, Length(aiCurr.pos - aiPrev.pos));
            st.maxPaddleAccel = std::max(st.maxPaddleAccel, Length(aiCurr.linearVel - prevVel) / frameDt);
            prevVel = aiCurr.linearVel;
            const PhysicsStepResult r = phys.StepFrame(ball, farP, farP, aiPrev, aiCurr, frameDt, s);
            for (uint32_t e = 0; e < r.eventCount && !decided; ++e) {
                const auto t = r.events[e].type;
                if (!legalStart) {
                    if (t == PhysicsEventType::TableBounceAi) {
                        legalStart = true;
                        m.lastBounceSide = MatchSide::Ai;
                        m.bouncesOnCurrentSide = 1;
                    } else {
                        decided = true; // tiro do jogador invalido: descarta
                    }
                    continue;
                }
                if (!aiHit) {
                    if (t == PhysicsEventType::PaddleHitAi) {
                        aiHit = true;
                        ball.animePhysics = false; // bola da IA: fisica real (como no jogo)
                        m.lastHitter = MatchSide::Ai;
                        m.bouncesOnCurrentSide = 0;
                        m.currentRally++;
                    } else if (t != PhysicsEventType::NetHit) {
                        decided = true; // segundo quique / chao: IA nao devolveu
                    }
                } else {
                    if (t == PhysicsEventType::TableBouncePlayer) { success = true; decided = true; }
                    else if (t == PhysicsEventType::TableBounceAi || t == PhysicsEventType::FloorHit) { decided = true; }
                }
            }
            CHECK(Finite(aiCurr.pos) && Finite(aiCurr.linearVel) && Finite(aiCurr.angularVel), "AI paddle non-finite");
        }
        if (legalStart) {
            st.attempts++;
            if (success) st.returned++;
            if (aiHit) st.hits++;
        }
        // Deixa a IA recuperar entre tiros
        for (int f = 0; f < static_cast<int>(0.6f / frameDt); ++f) {
            BallState idle{};
            ai.Update(frameDt, idle, m, s, aiCurr, aura);
        }
    }
    return st;
}

void AiBalance() {
    const OpponentId ids[4] = {OpponentId::Smile, OpponentId::Peco, OpponentId::Dragon, OpponentId::Kong};
    const char* names[4] = {"Smile", "Peco", "Dragon", "Kong"};
    std::printf("[ai] legal-return rate (Match rules)   slow 25-45   medium 45-75   fast 75-110 km/h   | max jump/frame, max accel\n");
    for (int i = 0; i < 4; ++i) {
        const ReturnStats a = RunAiBalance(ids[i], 25.0f, 45.0f, 150, 1000u + i, 1.0f / 90.0f);
        const ReturnStats b = RunAiBalance(ids[i], 45.0f, 75.0f, 150, 2000u + i, 1.0f / 90.0f);
        const ReturnStats c = RunAiBalance(ids[i], 75.0f, 110.0f, 150, 3000u + i, 1.0f / 90.0f);
        const ReturnStats d = RunAiBalance(ids[i], 25.0f, 45.0f, 150, 1000u + i, 1.0f / 72.0f);
        auto pct = [](const ReturnStats& r) { return r.attempts ? 100.0f * r.returned / r.attempts : 0.0f; };
        std::printf("[ai] %-6s  %5.1f%% (%3d)  %5.1f%% (%3d)  %5.1f%% (%3d)  slow@72Hz %5.1f%%  | %.3f m, %.0f m/s^2 | contact %d/%d/%d\n",
                    names[i], pct(a), a.attempts, pct(b), b.attempts, pct(c), c.attempts, pct(d),
                    std::max({a.maxPaddleJumpPerFrame, b.maxPaddleJumpPerFrame, c.maxPaddleJumpPerFrame}),
                    std::max({a.maxPaddleAccel, b.maxPaddleAccel, c.maxPaddleAccel}), a.hits, b.hits, c.hits);
        CHECK(a.attempts >= 50, "%s: too few legal slow shots (%d)", names[i], a.attempts);
        // Baseline (AI anterior, mesma fisica): slow 35-67%, medium 10-36%, fast 9-21%
        CHECK(pct(a) >= 25.0f, "%s: returns only %.1f%% of slow balls (too weak)", names[i], pct(a));
        CHECK(pct(c) <= 60.0f || c.attempts < 20, "%s: returns %.1f%% of fast balls (superhuman)", names[i], pct(c));
        CHECK(a.maxPaddleAccel < 1200.0f, "%s: AI paddle acceleration %.0f m/s^2 (snapping)", names[i], a.maxPaddleAccel);
        const ReturnStats hero = RunAiBalance(ids[i], 25.0f, 60.0f, 150, 4000u + i, 1.0f / 90.0f, true);
        std::printf("[ai] %-6s  HERO MODE anime shots 25-60 km/h: %5.1f%% returned (%d legal)\n", names[i], pct(hero), hero.attempts);
        CHECK(hero.attempts >= 40, "%s: too few legal hero shots (%d)", names[i], hero.attempts);
        CHECK(pct(hero) >= 8.0f, "%s: AI can't return any HERO MODE ball (%.1f%%)", names[i], pct(hero));
        CHECK(std::fabs(pct(a) - pct(d)) <= 15.0f, "%s: frame-rate dependent return rate (90Hz %.1f vs 72Hz %.1f)",
              names[i], pct(a), pct(d));
        // Sem teleporte: no maximo ~ (velocidade max de swing * 1.15) por frame
        CHECK(a.maxPaddleJumpPerFrame < 0.30f, "%s: AI paddle teleported %.3f m in one frame", names[i], a.maxPaddleJumpPerFrame);
    }
}

#ifndef HPP_FUZZ_AI_ONLY
// ---------------------------------------------------------------------------
// 4. Soft-lock do GameLogic: cenarios que podiam travar a partida
// ---------------------------------------------------------------------------
FrameInput Idle(float dt) {
    FrameInput in{};
    in.deltaTimeSec = dt;
    return in;
}

void SoftLockToss(GameMode mode, const char* name) {
    GameSettings s{};
    s.gameMode = mode;
    GameLogic g;
    g.Initialize(s);
    SceneRenderState scene{};
    MatchState m{};
    GameStepOutput out{};
    const float dt = 1.0f / 90.0f;

    // Mao secundaria rastreada sobre o lado da IA, parada: lanca a bola para cima sem bater
    FrameInput in = Idle(dt);
    const int off = (s.dominantHand == Hand::Right) ? 0 : 1;
    in.hands[off].tracked = true;
    TableTransform xf{};
    in.hands[off].gripPos = xf.TableToStage({0.0f, s.tableHeight + 0.30f, -0.45f});
    for (int f = 0; f < 5; ++f) g.Update(in, s, false, scene, m, out);
    in.hands[off].primaryBtnJustPressed = true;
    g.Update(in, s, false, scene, m, out);
    in.hands[off].primaryBtnJustPressed = false;
    in.hands[off].gripPos = xf.TableToStage({0.0f, s.tableHeight + 0.60f, 1.6f}); // mao volta para o jogador
    const bool tossed = (m.phase == RallyPhase::ServeToss);
    float stuckSec = 0.0f;
    for (int f = 0; f < static_cast<int>(20.0f / dt); ++f) {
        g.Update(in, s, false, scene, m, out);
        if (m.phase == RallyPhase::ServeToss) stuckSec += dt; else break;
    }
    std::printf("[softlock] %-12s toss over AI side: tossed=%d, ServeToss lasted %.2f s\n", name, tossed ? 1 : 0, stuckSec);
    CHECK(tossed, "%s: toss did not start", name);
    CHECK(stuckSec < 9.0f, "%s: soft-lock, ball tossed over AI half never resolved (%.1f s)", name, stuckSec);
    CHECK(Finite(scene.ballStage.pos), "%s: ball NaN", name);
}

// BREAK GLASS: bolas infinitas caem sozinhas (sem lancar), rapido, e X trava o ponto de queda
void BreakGlassFeederChecks() {
    GameSettings s{};
    s.gameMode = GameMode::TargetSmash;
    GameLogic g;
    g.Initialize(s);
    SceneRenderState scene{};
    MatchState m{};
    GameStepOutput out{};
    const float dt = 1.0f / 90.0f;
    FrameInput in = Idle(dt);
    in.hands[0].tracked = true;
    in.hands[1].tracked = true;
    TableTransform xf{};
    in.hands[0].gripPos = xf.TableToStage({-0.30f, 1.00f, 1.60f});
    in.hands[1].gripPos = xf.TableToStage({0.30f, 1.00f, 1.60f});

    auto unhitCount = [&]() {
        uint32_t n = 0;
        for (uint32_t i = 0; i < scene.glassBallCount; ++i) n += scene.glassBalls[i].hit ? 0u : 1u;
        return n;
    };
    auto hitCount = [&]() { return scene.glassBallCount - unhitCount(); };

    // Comeca no MANUAL: sem bola caindo sozinha
    bool anyDropManual = false;
    for (int f = 0; f < static_cast<int>(3.0f / dt); ++f) {
        g.Update(in, s, false, scene, m, out);
        anyDropManual = anyDropManual || (scene.glassBallCount > 0);
    }
    CHECK(!anyDropManual, "BreakGlass: ball fell by itself with BALLS: X ONLY");

    auto tapX = [&]() {
        in.hands[0].primaryBtnJustPressed = true;
        in.hands[0].primaryBtnDown = true;
        g.Update(in, s, false, scene, m, out);
        in.hands[0].primaryBtnJustPressed = false;
        g.Update(in, s, false, scene, m, out);
        in.hands[0].primaryBtnDown = false;
        g.Update(in, s, false, scene, m, out);
    };

    // METRALHADORA: cada toque rapido em X lanca uma bola NOVA para cima e as anteriores continuam no ar
    int tosses = 0;
    for (int k = 0; k < 5; ++k) {
        const uint32_t before = scene.glassBallCount;
        tapX();
        bool goingUp = false;
        for (uint32_t i = 0; i < scene.glassBallCount; ++i) goingUp = goingUp || scene.glassBalls[i].ball.vel.y > 0.2f;
        if (scene.glassBallCount == before + 1 && goingUp) tosses++;
        for (int f = 0; f < 6; ++f) g.Update(in, s, false, scene, m, out);
    }
    CHECK(tosses == 5, "BreakGlass: only %d of 5 X taps added a ball", tosses);
    for (int f = 0; f < static_cast<int>(6.0f / dt); ++f) g.Update(in, s, false, scene, m, out);
    CHECK(scene.glassBallCount == 0, "BreakGlass: %u balls never left", scene.glassBallCount);

    // 10 X seguidos = 10 bolas no ar ao mesmo tempo (sem limite de 1 bola)
    uint32_t maxAir = 0;
    for (int k = 0; k < 10; ++k) {
        tapX();
        maxAir = std::max(maxAir, scene.glassBallCount);
    }
    std::printf("[glass] 10 rapid X taps: %u balls in the air at once\n", maxAir);
    CHECK(maxAir >= 10, "BreakGlass: only %u balls in the air after 10 X taps", maxAir);
    for (int f = 0; f < static_cast<int>(6.0f / dt); ++f) g.Update(in, s, false, scene, m, out);

    // Menu BALLS: INFINITE liga a queda automatica
    s.glassInfinite = true;

    int drops = 0;
    float longestFall = 0.0f, cur = 0.0f, firstDrop = -1.0f;
    uint32_t prevUnhit = unhitCount();
    for (int f = 0; f < static_cast<int>(20.0f / dt); ++f) {
        g.Update(in, s, false, scene, m, out);
        const uint32_t u = unhitCount();
        if (u > prevUnhit) {
            drops++;
            if (firstDrop < 0.0f) firstDrop = f * dt;
        }
        if (u > 0) {
            cur += dt;
            longestFall = std::max(longestFall, cur);
        } else {
            cur = 0.0f;
        }
        prevUnhit = u;
        for (uint32_t i = 0; i < scene.glassBallCount; ++i) CHECK(Finite(scene.glassBalls[i].ball.pos), "BreakGlass: ball NaN");
    }
    int active = 0;
    for (const auto& t : scene.targets) active += t.active ? 1 : 0;
    std::printf("[glass] 20 s unattended: drops=%d first=%.2f s longest fall=%.2f s targets=%d\n",
                drops, firstDrop, longestFall, active);
    CHECK(firstDrop >= 0.0f && firstDrop < 1.2f, "BreakGlass: first ball took %.2f s", firstDrop);
    CHECK(drops >= 12, "BreakGlass: only %d balls in 20 s (feed too slow)", drops);
    CHECK(longestFall > 0.6f, "BreakGlass: SLOW drop fell too fast (%.2f s)", longestFall);
    CHECK(longestFall < 2.6f, "BreakGlass: ball hung %.2f s", longestFall);
    CHECK(active >= 6, "BreakGlass: wave has %d targets", active);

    // SEGURAR X: bola vai para a mao, acompanha a mao; SOLTAR solta a bola ali e vira o ponto de queda
    in.hands[0].gripPos = xf.TableToStage({-0.40f, 1.10f, 1.20f});
    in.hands[0].primaryBtnJustPressed = true;
    in.hands[0].primaryBtnDown = true;
    g.Update(in, s, false, scene, m, out);
    in.hands[0].primaryBtnJustPressed = false;
    for (int f = 0; f < 60; ++f) { // carrega a bola ate outro lugar (passa do tempo de segurar)
        const float t = static_cast<float>(f) / 59.0f;
        in.hands[0].gripPos = xf.TableToStage({-0.40f + 0.20f * t, 1.10f + 0.20f * t, 1.20f - 0.30f * t});
        g.Update(in, s, false, scene, m, out);
    }
    const Vec3 handNow = in.hands[0].gripPos + Vec3{0.0f, 0.06f, 0.0f};
    CHECK(scene.ballStage.active && Length(scene.ballStage.pos - handNow) < 0.03f, "BreakGlass: held ball does not follow the hand");
    in.hands[0].linearVel = xf.TableToStageDir({0.0f, 1.5f, -2.0f}); // joga a bola para frente
    in.hands[0].primaryBtnDown = false;
    g.Update(in, s, false, scene, m, out);
    in.hands[0].linearVel = {};
    bool thrown = false;
    for (uint32_t i = 0; i < scene.glassBallCount; ++i) {
        const auto& b = scene.glassBalls[i].ball;
        thrown = thrown || (Length(b.pos - handNow) < 0.10f && Length(b.vel) > 1.0f);
    }
    CHECK(thrown, "BreakGlass: released ball ignored the hand throw");
    CHECK(!scene.ballStage.active, "BreakGlass: held ball stayed after release");
    CHECK(scene.glassDropAnchor.w > 0.5f, "BreakGlass: releasing X did not lock the drop point");
    CHECK(Length(Vec3{scene.glassDropAnchor.x, scene.glassDropAnchor.y, scene.glassDropAnchor.z} - handNow) < 0.03f,
          "BreakGlass: drop point is not where the ball was released");
    bool sawNearAnchor = false;
    for (int f = 0; f < 300 && !sawNearAnchor; ++f) {
        g.Update(in, s, false, scene, m, out);
        for (uint32_t i = 0; i < scene.glassBallCount; ++i) {
            const Vec3 d = scene.glassBalls[i].ball.pos -
                           Vec3{scene.glassDropAnchor.x, scene.glassDropAnchor.y, scene.glassDropAnchor.z};
            if (!scene.glassBalls[i].hit && Length(d) < 0.12f && Length(scene.glassBalls[i].ball.vel) < 1.0f) sawNearAnchor = true;
        }
    }
    CHECK(sawNearAnchor, "BreakGlass: ball did not drop from the locked point");

    // BALLS: X ONLY desliga o infinito: depois da bola atual, nada mais cai
    s.glassInfinite = false;
    int dropsOff = 0;
    uint32_t pu = unhitCount();
    for (int f = 0; f < static_cast<int>(8.0f / dt); ++f) {
        g.Update(in, s, false, scene, m, out);
        const uint32_t u = unhitCount();
        if (f > static_cast<int>(3.0f / dt) && u > pu) dropsOff++;
        pu = u;
    }
    CHECK(dropsOff == 0, "BreakGlass: %d balls fell after turning infinite off", dropsOff);

    // Raquetadas seguidas: cada X lanca uma bola, a raquete passa por ela e a bola rebatida VOA
    // (visivel, rapida, com rastro) enquanto as outras continuam no ar
    in.hands[1].gripRot = xf.TableToStageRot(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, -1.5708f));
    in.hands[0].gripPos = xf.TableToStage({-0.20f, 1.00f, 1.10f});
    for (int f = 0; f < 10; ++f) g.Update(in, s, false, scene, m, out);
    uint32_t maxHit = 0;
    int swingsWithShot = 0;
    bool fastWithTrail = false;
    for (int k = 0; k < 4; ++k) {
        tapX();
        for (int f = 0; f < 25; ++f) g.Update(in, s, false, scene, m, out);
        // bola ainda nao rebatida mais perto da mao do X (a recem-lancada)
        const Vec3 handS = in.hands[0].gripPos;
        int pick = -1;
        float best = 1e9f;
        for (uint32_t i = 0; i < scene.glassBallCount; ++i) {
            if (scene.glassBalls[i].hit) continue;
            const float d = Length(scene.glassBalls[i].ball.pos - handS);
            if (d < best) { best = d; pick = static_cast<int>(i); }
        }
        if (pick < 0) continue;
        const uint32_t hitBefore = hitCount();
        const Vec3 ballS = scene.glassBalls[pick].ball.pos;
        const Vec3 off = scene.playerPaddleStage.pos - in.hands[1].gripPos;
        const Vec3 n = scene.playerPaddleStage.rot.RotateVec({0.0f, 0.0f, 1.0f});
        bool gotHit = false;
        for (int f = 0; f < 8; ++f) {
            const float t = static_cast<float>(f) / 7.0f;
            in.hands[1].gripPos = ballS - off + n * (-0.25f + 0.5f * t);
            in.hands[1].linearVel = n * (0.5f * 90.0f / 7.0f);
            in.hands[1].velocityValid = true;
            g.Update(in, s, false, scene, m, out);
            gotHit = gotHit || hitCount() > hitBefore;
            maxHit = std::max(maxHit, hitCount());
        }
        in.hands[1].linearVel = {};
        in.hands[1].gripPos = xf.TableToStage({0.40f, 0.90f, 1.50f});
        for (int f = 0; f < 4; ++f) {
            g.Update(in, s, false, scene, m, out);
            for (uint32_t i = 0; i < scene.glassBallCount; ++i) {
                const auto& gv = scene.glassBalls[i];
                if (gv.hit && Length(gv.ball.vel) > 2.0f && gv.trailCount >= 3) fastWithTrail = true;
            }
        }
        if (gotHit) swingsWithShot++;
    }
    std::printf("[glass] machine-gun: %d/4 swings hit, max %u hit balls flying\n", swingsWithShot, maxHit);
    CHECK(swingsWithShot >= 3, "BreakGlass: swings did not hit the tossed balls (%d/4)", swingsWithShot);
    CHECK(maxHit >= 2, "BreakGlass: never had 2 hit balls in the air at once (%u)", maxHit);
    CHECK(fastWithTrail, "BreakGlass: hit ball has no speed/trail (invisible ball bug)");

    // Niveis: nomes em ciclo de 7 e pontos por tipo
    CHECK(std::string(GameLogic::TargetLevelName(4)) == "BALLOON SKY", "level 4 name");
    CHECK(std::string(GameLogic::TargetLevelName(8)) == GameLogic::TargetLevelName(1), "levels cycle every 7");
    CHECK(GameLogic::TargetPoints(TargetKind::Watermelon) > GameLogic::TargetPoints(TargetKind::Can), "melon worth more than can");
}

// Fim de set / fim de partida: regras (11 pontos, 2 de vantagem, melhor de 1/3/5) e NUNCA travar
void MatchFlowChecks() {
    const float dt = 1.0f / 90.0f;
    const GameMode ruleModes[3] = {GameMode::Match, GameMode::SuperhotTime, GameMode::HeroMode};
    for (GameMode mode : ruleModes) {
        for (uint8_t sets = 1; sets <= 3; ++sets) {
            GameSettings s{};
            s.gameMode = mode;
            s.setsToWin = sets;
            GameLogic g;
            g.Initialize(s);
            SceneRenderState scene{};
            MatchState m{};
            GameStepOutput out{};
            FrameInput in = Idle(dt);
            auto step = [&](int frames) { for (int f = 0; f < frames; ++f) g.Update(in, s, false, scene, m, out); };
            auto award = [&](MatchSide w) {
                g.DebugAwardPoint(w, s);
                step(1);
                // passa a tela de ponto/set e para assim que o proximo saque esta pronto
                for (int f = 0; f < static_cast<int>(3.0f / dt) && m.phase == RallyPhase::PointOver; ++f) step(1);
            };
            step(5);
            // Deuce: 10-10 -> 11-10 nao fecha; 12-10 fecha
            for (int k = 0; k < 10; ++k) { award(MatchSide::Player); award(MatchSide::Ai); }
            CHECK(m.playerScore == 10 && m.aiScore == 10, "deuce setup %u-%u", m.playerScore, m.aiScore);
            award(MatchSide::Player);
            CHECK(m.playerSets == 0 && m.playerScore == 11, "11-10 must not close the set (%u sets, %u pts)", m.playerSets, m.playerScore);
            award(MatchSide::Player);
            CHECK(m.playerSets == 1 && (sets == 1 || (m.playerScore == 0 && m.aiScore == 0)),
                  "12-10 must close the set (sets %u, %u-%u)", m.playerSets, m.playerScore, m.aiScore);
            // Cartao grande: SET GANHO (ou VITORIA no melhor de 1) com o placar do set
            CHECK(m.matchCard == (sets == 1 ? 3 : 1), "set end card missing (card %u)", m.matchCard);
            CHECK(std::string(m.matchCardLine1).find("12-10") != std::string::npos, "card line '%s' lacks 12-10", m.matchCardLine1);
            if (sets > 1) {
                CHECK(std::string(m.matchCardLine2).find("NEXT: SET 2") != std::string::npos, "card line2 '%s' lacks next set",
                      m.matchCardLine2);
                // aviso de SET/MATCH POINT: IA com 10-0
                for (int k = 0; k < 10; ++k) award(MatchSide::Ai);
                // jogador ja tem 1 set: para a IA e SET POINT (ainda nao e match point)
                CHECK(m.pointAlert == 3, "point alert %u at 0-10 (sets %u)", m.pointAlert, sets);
                award(MatchSide::Ai); // IA fecha esse set 11-0
            }
            // Proximo(s) set(s): IA vence 11-0 cada um
            int setsPlayed = 1;
            while (m.phase != RallyPhase::MatchOver && setsPlayed < 8) {
                for (int k = 0; k < 11 && m.phase != RallyPhase::MatchOver; ++k) award(MatchSide::Ai);
                setsPlayed++;
                if (m.phase != RallyPhase::MatchOver) {
                    CHECK(m.phase == RallyPhase::WaitingForServe || m.phase == RallyPhase::ServeBounceOwn ||
                          m.phase == RallyPhase::InRally || m.phase == RallyPhase::ServeCrossNet,
                          "after set the game must continue (phase %d)", static_cast<int>(m.phase));
                }
            }
            const bool expectAiWin = (sets >= 1);
            CHECK(m.phase == RallyPhase::MatchOver || m.playerSets == 0, "mode %d bo%u: match did not end",
                  static_cast<int>(mode), sets * 2 - 1);
            (void)expectAiWin;
            if (sets == 1) {
                // (o 12-10 acima ja fechou a partida no melhor de 1)
                // Melhor de 1: o 12-10 do jogador ja fechou a partida
                CHECK(m.phase == RallyPhase::MatchOver && m.playerSets == 1, "bo1 must end after one set");
            } else {
                CHECK(m.aiSets == sets, "bo%u: AI should have %u sets (has %u)", sets * 2 - 1, sets, m.aiSets);
            }
            CHECK(m.matchCard == 3 || m.matchCard == 4, "match over card missing (%u)", m.matchCard);
            // NAO TRAVA: depois do placar final, comeca uma partida nova sozinha
            step(static_cast<int>(5.5f / dt));
            CHECK(m.phase != RallyPhase::MatchOver, "mode %d bo%u: stuck on MATCH OVER", static_cast<int>(mode), sets * 2 - 1);
            CHECK(m.playerScore == 0 && m.aiScore == 0 && m.playerSets == 0 && m.aiSets == 0,
                  "new match did not reset score (%u-%u, sets %u-%u)", m.playerScore, m.aiScore, m.playerSets, m.aiSets);
            CHECK(scene.ballStage.active, "new match: ball did not come back");
            CHECK(m.matchCard == 0, "card still up after new match");
        }
    }

    // Botao pula a tela de fim de partida
    {
        GameSettings s{};
        s.gameMode = GameMode::Match;
        s.setsToWin = 1;
        GameLogic g;
        g.Initialize(s);
        SceneRenderState scene{};
        MatchState m{};
        GameStepOutput out{};
        FrameInput in = Idle(dt);
        for (int k = 0; k < 11; ++k) {
            g.DebugAwardPoint(MatchSide::Ai, s);
            g.Update(in, s, false, scene, m, out);
            for (int f = 0; f < 270 && m.phase == RallyPhase::PointOver; ++f) g.Update(in, s, false, scene, m, out);
        }
        CHECK(m.phase == RallyPhase::MatchOver, "11-0 bo1 must end the match");
        for (int f = 0; f < 150; ++f) g.Update(in, s, false, scene, m, out);
        in.hands[1].primaryBtnJustPressed = true;
        in.hands[0].primaryBtnJustPressed = true;
        g.Update(in, s, false, scene, m, out);
        CHECK(m.phase != RallyPhase::MatchOver, "A/X did not skip the match-over screen");
    }

    // Jogo REAL sem DebugAward: jogador so lanca o saque e nunca rebate; IA fecha os sets 11-0.
    // O jogo nunca pode ficar parado na mesma fase por muito tempo, em nenhum modo.
    const GameMode all[7] = {GameMode::HeroMode, GameMode::Match, GameMode::SuperhotTime, GameMode::EndlessRally,
                             GameMode::TrainingMachine, GameMode::SmashPractice, GameMode::ServeBot};
    const char* names[7] = {"Hero", "Match", "Superhot", "Rally", "Training", "Attack", "ServeBot"};
    for (int mi = 0; mi < 7; ++mi) {
        GameSettings s{};
        s.gameMode = all[mi];
        s.setsToWin = 1;
        GameLogic g;
        g.Initialize(s);
        SceneRenderState scene{};
        MatchState m{};
        GameStepOutput out{};
        FrameInput in = Idle(dt);
        TableTransform xf{};
        in.hands[0].tracked = true;
        in.hands[1].tracked = true;
        in.hands[0].gripPos = xf.TableToStage({-0.30f, 1.05f, 1.55f});
        in.hands[1].gripPos = xf.TableToStage({0.45f, 0.70f, 1.90f}); // raquete longe da bola
        float sincePhaseChange = 0.0f, longest = 0.0f;
        RallyPhase prev = m.phase;
        int matchesEnded = 0, pointsAfterRestart = 0;
        bool sawOver = false;
        uint32_t lastTotal = 0;
        for (int f = 0; f < static_cast<int>(240.0f / dt); ++f) {
            const bool held = scene.ballStage.active && scene.ballStage.heldForServe;
            in.hands[0].primaryBtnJustPressed = held && (f % 45 == 0); // X (mao livre) lanca o saque
            // a cada ~1.2 s a IA ganha o rally (regras reais de ponto/set/partida, sem reset manual)
            if (mi < 3 && f % 108 == 107 && m.phase != RallyPhase::PointOver && m.phase != RallyPhase::MatchOver) {
                g.DebugAwardPoint(MatchSide::Ai, s);
            }
            g.Update(in, s, false, scene, m, out);
            if (m.phase != prev) { sincePhaseChange = 0.0f; prev = m.phase; } else { sincePhaseChange += dt; }
            longest = std::max(longest, sincePhaseChange);
            if (m.phase == RallyPhase::MatchOver && !sawOver) { sawOver = true; matchesEnded++; }
            if (m.phase != RallyPhase::MatchOver) sawOver = false;
            const uint32_t total = m.playerScore + m.aiScore;
            if (matchesEnded > 0 && total > lastTotal) pointsAfterRestart++;
            lastTotal = total;
        }
        std::printf("[match-flow] %-9s 240 s: longest same phase %.1f s, matches ended %d, points after restart %d, score %u-%u sets %u-%u\n",
                    names[mi], longest, matchesEnded, pointsAfterRestart, m.playerScore, m.aiScore, m.playerSets, m.aiSets);
        CHECK(longest < 12.0f, "%s: game stuck %.1f s in one phase", names[mi], longest);
        if (mi < 3) {
            CHECK(matchesEnded >= 2, "%s: only %d matches ended in 240 s", names[mi], matchesEnded);
            CHECK(pointsAfterRestart >= 3, "%s: no points played after the match ended (%d)", names[mi], pointsAfterRestart);
        }
    }
}

// HERO MODE: fisica anime - backspin volta, sidespin chuta de lado, curva maior; bola normal nao muda
void HeroPhysicsChecks() {
    GameSettings s{};
    s.tableHeight = kDefaultTableHeight;
    const float h = s.tableHeight;
    const float dt = 1.0f / 90.0f;
    const PaddleState farP = FarPaddle(6.0f);
    const PaddleState farA = FarPaddle(-6.0f);
    // Bola do jogador indo para o lado da IA (-z), descendo sobre a mesa da IA
    auto firstBounceThen = [&](bool anime, const Vec3& spin, Vec3& velAfter, float& kick) {
        Physics phys;
        BallState b{};
        phys.ResetBall(b, {0.0f, h + 0.10f, -0.30f}, {0.0f, -2.5f, -3.5f}, spin);
        b.animePhysics = anime;
        kick = 0.0f;
        for (int f = 0; f < 120; ++f) {
            const PhysicsStepResult r = phys.StepFrame(b, farP, farP, farA, farA, dt, s);
            for (uint32_t e = 0; e < r.eventCount; ++e) {
                if (r.events[e].type == PhysicsEventType::TableBounceAi) {
                    kick = r.events[e].animeKick;
                    velAfter = b.vel;
                    return true;
                }
            }
        }
        return false;
    };
    Vec3 vN{}, vA{};
    float kN = 0.0f, kA = 0.0f;
    // backspin para bola indo em -z: spin.x > 0
    const bool okN = firstBounceThen(false, {600.0f, 0.0f, 0.0f}, vN, kN);
    const bool okA = firstBounceThen(true, {600.0f, 0.0f, 0.0f}, vA, kA);
    std::printf("[hero] backspin bounce: real vz=%.2f  anime vz=%.2f kick=%.2f\n", vN.z, vA.z, kA);
    CHECK(okN && okA, "hero: ball did not bounce");
    CHECK(vN.z < 0.0f, "real physics: backspin ball should still go forward (vz %.2f)", vN.z);
    CHECK(vA.z > 0.3f, "HERO MODE: heavy backspin must come BACK after the bounce (vz %.2f)", vA.z);
    CHECK(kN == 0.0f && kA > 1.5f, "anime kick only in hero physics (%.2f / %.2f)", kN, kA);
    // sidespin: chute lateral forte
    Vec3 sN{}, sA{};
    firstBounceThen(false, {0.0f, 500.0f, 0.0f}, sN, kN);
    firstBounceThen(true, {0.0f, 500.0f, 0.0f}, sA, kA);
    std::printf("[hero] sidespin bounce: real vx=%.2f  anime vx=%.2f\n", sN.x, sA.x);
    CHECK(std::fabs(sA.x) > std::fabs(sN.x) + 2.0f, "HERO MODE: sidespin must kick sideways hard (%.2f vs %.2f)", sA.x, sN.x);
    // curva no ar (Magnus) maior
    auto lateralAfter = [&](bool anime) {
        Physics phys;
        BallState b{};
        phys.ResetBall(b, {0.0f, h + 0.60f, 1.2f}, {0.0f, 1.0f, -6.0f}, {0.0f, 400.0f, 0.0f});
        b.animePhysics = anime;
        for (int f = 0; f < 30; ++f) phys.StepFrame(b, farP, farP, farA, farA, dt, s);
        return std::fabs(b.pos.x);
    };
    const float curveN = lateralAfter(false), curveA = lateralAfter(true);
    std::printf("[hero] air curve after 0.33 s: real %.3f m  anime %.3f m\n", curveN, curveA);
    CHECK(curveA > curveN * 2.0f, "HERO MODE: Magnus curve not exaggerated (%.3f vs %.3f)", curveA, curveN);

    // BOLA PESADA: pancadas fortes (70-120 km/h) que na fisica real saem longas caem na mesa no HERO MODE
    auto landRate = [&](bool anime) {
        Rng rng(777u);
        int onTable = 0, total = 0;
        for (int i = 0; i < 200; ++i) {
            const float kmh = rng.R(70.0f, 120.0f);
            const Vec3 start{rng.R(-0.4f, 0.4f), h + rng.R(0.20f, 0.40f), 1.45f};
            const Vec3 aim{rng.R(-0.6f, 0.6f), h + rng.R(0.05f, 0.25f), -kTableHalfLength - 0.3f}; // mira alem do fundo
            const Vec3 v = Normalized(aim - start, {0.0f, 0.0f, -1.0f}) * (kmh / 3.6f);
            const Vec3 spin{rng.R(-150.0f, 50.0f), rng.R(-60.0f, 60.0f), 0.0f}; // topspin leve/flat
            Physics phys;
            BallState b{};
            phys.ResetBall(b, start, v, spin);
            b.animePhysics = anime;
            int verdict = 0;
            for (int f = 0; f < 200 && verdict == 0; ++f) {
                const PhysicsStepResult r = phys.StepFrame(b, farP, farP, farA, farA, dt, s);
                for (uint32_t e = 0; e < r.eventCount && verdict == 0; ++e) {
                    const auto ty = r.events[e].type;
                    if (ty == PhysicsEventType::TableBounceAi) verdict = 1;
                    else if (ty == PhysicsEventType::NetHit || ty == PhysicsEventType::TableBouncePlayer) verdict = 2;
                    else if (ty == PhysicsEventType::FloorHit) verdict = -1;
                }
            }
            if (verdict == 2) continue; // so conta as pancadas que passam a rede: caiu na mesa ou saiu longa
            total++;
            onTable += (verdict == 1) ? 1 : 0;
        }
        return total ? 100.0f * onTable / total : 0.0f;
    };
    const float landN = landRate(false), landA = landRate(true);
    std::printf("[hero] power shots 70-120 km/h aimed long (past the net): land on AI table real %.0f%%  anime %.0f%%\n", landN, landA);
    CHECK(landA >= landN + 30.0f, "HERO MODE: heavy ball does not pull power shots onto the table (%.0f%% vs %.0f%%)", landA, landN);
    CHECK(landA >= 60.0f, "HERO MODE: only %.0f%% of power shots land", landA);

    // Partida HERO MODE: so a bola do jogador fica anime; AI devolve normalmente (sem travar)
    GameSettings gs{};
    gs.gameMode = GameMode::HeroMode;
    GameLogic g;
    g.Initialize(gs);
    SceneRenderState scene{};
    MatchState m{};
    GameStepOutput out{};
    FrameInput in = Idle(dt);
    for (int f = 0; f < 10; ++f) g.Update(in, gs, false, scene, m, out);
    CHECK(m.mode == GameMode::HeroMode, "hero mode not selected");
    CHECK(std::string(m.statusBanner).find("HERO MODE") != std::string::npos, "hero mode banner '%s'", m.statusBanner);
}

void SoftLockMachineModes() {
    const GameMode modes[2] = {GameMode::TrainingMachine, GameMode::SmashPractice};
    const char* names[2] = {"Training", "SmashPract"};
    for (int k = 0; k < 2; ++k) {
        GameSettings s{};
        s.gameMode = modes[k];
        GameLogic g;
        g.Initialize(s);
        SceneRenderState scene{};
        MatchState m{};
        GameStepOutput out{};
        Rng rng(77u + k);
        float inPlay = 0.0f, worst = 0.0f;
        int transitions = 0;
        RallyPhase last = RallyPhase::WaitingForServe;
        for (int f = 0; f < static_cast<int>(240.0f / (1.0f / 90.0f)); ++f) {
            const float dt = rng.R(1.0f / 120.0f, 1.0f / 60.0f);
            FrameInput in = Idle(dt);
            // Jogador ausente (maos nao rastreadas): a maquina lanca bolas indefinidamente
            g.Update(in, s, false, scene, m, out);
            const bool inPlayPhase = (m.phase == RallyPhase::ServeToss || m.phase == RallyPhase::ServeBounceOwn ||
                                      m.phase == RallyPhase::ServeCrossNet || m.phase == RallyPhase::InRally);
            inPlay = inPlayPhase ? inPlay + dt : 0.0f;
            worst = std::max(worst, inPlay);
            if (m.phase != last) { ++transitions; last = m.phase; }
            CHECK(Finite(scene.ballStage.pos) && Finite(scene.aiPaddleStage.pos), "%s: NaN in scene", names[k]);
            if (m.phase == RallyPhase::MatchOver) break;
        }
        std::printf("[softlock] %-12s 240 s unattended: phase transitions=%d, longest in-play stretch=%.2f s, score %u-%u\n",
                    names[k], transitions, worst, m.playerScore, m.aiScore);
        CHECK(worst < 10.0f, "%s: ball in play for %.1f s without resolution", names[k], worst);
        CHECK(m.trainingAttempts >= 20, "%s: machine fed only %u balls in 240 s", names[k], m.trainingAttempts);
        // Placar dos modos livres: bola perdida soma para a maquina (antes ficava 0-0)
        CHECK(m.aiScore >= 20, "%s: scoreboard stuck (%u-%u)", names[k], m.playerScore, m.aiScore);
    }
}

void NanInputRobustness() {
    GameSettings s{};
    GameLogic g;
    g.Initialize(s);
    SceneRenderState scene{};
    MatchState m{};
    GameStepOutput out{};
    FrameInput in = Idle(std::nanf(""));
    in.hands[1].tracked = true;
    in.hands[1].gripPos = {std::nanf(""), 1.0f, 0.0f};
    in.hands[1].linearVel = {INFINITY, 0.0f, 0.0f};
    in.hmdPos = {std::nanf(""), 1.6f, 0.0f};
    for (int f = 0; f < 200; ++f) {
        in.hands[1].primaryBtnJustPressed = (f == 10);
        g.Update(in, s, false, scene, m, out);
    }
    CHECK(Finite(scene.aiPaddleStage.pos), "AI paddle NaN after NaN input");
    CHECK(std::isfinite(m.currentBallKmh), "ball kmh NaN after NaN input");
    std::printf("[nan] NaN/inf input robustness: ball=(%.2f,%.2f,%.2f)\n", scene.ballStage.pos.x, scene.ballStage.pos.y, scene.ballStage.pos.z);
}

void InfiniteHeroChecks() {
    // ULT INFINITA: gatilho direito liga/desliga o Hero Time; carga sempre 100%, sem limite de tempo
    GameSettings s{};
    s.gameMode = GameMode::TrainingMachine;
    s.machineIntervalSec = 0.7f;
    s.infiniteHero = true;
    GameLogic g;
    g.Initialize(s);
    SceneRenderState scene{};
    MatchState m{};
    GameStepOutput out{};
    const float dt = 1.0f / 90.0f;
    FrameInput in = Idle(dt);
    const int dom = (s.dominantHand == Hand::Right) ? 1 : 0;
    in.hands[dom].tracked = true;
    in.hands[dom].gripPos = {0.3f, 1.0f, 0.4f};
    auto run = [&](int frames) { for (int k = 0; k < frames; ++k) g.Update(in, s, false, scene, m, out); };
    auto click = [&]() {
        in.hands[dom].triggerJustPressed = true;
        g.Update(in, s, false, scene, m, out);
        in.hands[dom].triggerJustPressed = false;
    };
    run(120);
    CHECK(m.heroCharge >= 0.999f, "infinite ult: charge must be 100%% (%.2f)", m.heroCharge);
    click();
    CHECK(m.heroTimeActive, "infinite ult: trigger must turn Hero Time on");
    run(900); // 10 s: no modo normal acabaria em 5.5 s
    CHECK(m.heroTimeActive, "infinite ult: Hero Time must not expire");
    CHECK(m.heroCharge >= 0.999f, "infinite ult: charge must stay 100%%");
    click();
    CHECK(!m.heroTimeActive, "infinite ult: second click must turn Hero Time off");
    run(5);
    CHECK(!m.heroTimeActive, "infinite ult: must stay off (no instant re-activation)");
    click();
    CHECK(m.heroTimeActive, "infinite ult: can turn on again");
    // Desligando a opcao, volta ao normal: Hero Time expira em 5.5 s
    s.infiniteHero = false;
    run(540);
    CHECK(!m.heroTimeActive, "normal ult must expire after leaving infinite mode");
    std::printf("[ult] infinite toggle ok\n");
}

// REWIND depois de um ponto que o jogador ja ganhou: o ponto fica, o rally repetido e livre, e o tempo
// volta em camera lenta ao soltar a bola congelada
void RewindKeepsWonPoint() {
    GameSettings s{};
    s.gameMode = GameMode::Match;
    GameLogic g;
    g.Initialize(s);
    SceneRenderState scene{};
    MatchState m{};
    GameStepOutput out{};
    const float dt = 1.0f / 90.0f;
    FrameInput in = Idle(dt);
    TableTransform xf{};
    in.hands[0].tracked = true;
    in.hands[1].tracked = true;
    in.hands[0].gripPos = xf.TableToStage({-0.30f, 1.05f, 1.55f});
    in.hands[1].gripPos = xf.TableToStage({0.45f, 0.70f, 1.90f});
    auto step = [&](int n) { for (int k = 0; k < n; ++k) g.Update(in, s, false, scene, m, out); };
    step(200);
    // saque: bola no ar por um tempo (instantaneos com a bola em voo)
    in.hands[0].primaryBtnJustPressed = true;
    step(1);
    in.hands[0].primaryBtnJustPressed = false;
    CHECK(m.phase == RallyPhase::ServeToss, "keep-point: toss did not start");
    step(30);
    g.DebugAwardPoint(MatchSide::Player, s); // eu ganho o ponto
    step(1);
    CHECK(m.playerScore == 1, "keep-point: setup score %u", m.playerScore);
    step(20);
    // GRIP: rebobina para antes do ponto
    in.hands[0].squeeze = 0.9f;
    step(2);
    in.hands[0].squeeze = 0.0f;
    for (int k = 0; k < 500 && g.IsRewindPlaying(); ++k) step(1);
    CHECK(g.IsRewindFrozen(), "keep-point: ball not frozen after rewind");
    CHECK(m.playerScore == 1 && m.aiScore == 0, "keep-point: rewind took my point away (%u-%u)", m.playerScore, m.aiScore);
    // Gatilho direito com o tempo congelado liga o HERO TIME (bola de fogo)
    s.infiniteHero = true;
    in.hands[1].triggerJustPressed = true;
    step(1);
    in.hands[1].triggerJustPressed = false;
    CHECK(g.IsRewindFrozen() && m.heroTimeActive, "keep-point: right trigger did not start HERO TIME while frozen");
    s.infiniteHero = false;
    // solta o tempo: camera lenta
    step(40);
    in.hands[0].squeeze = 0.9f;
    step(2);
    in.hands[0].squeeze = 0.0f;
    CHECK(!g.IsRewindFrozen(), "keep-point: grip did not release");
    CHECK(m.slowMoActive, "keep-point: time did not resume in slow motion");
    // HERO TIME conta em "tempo de jogo": no slow-mo dura bem mais que 5.5 s reais
    step(static_cast<int>(1.5f / dt));
    CHECK(m.heroTimeActive && m.heroTimeLeftSec > 4.6f, "hero time drained in real time during slow-mo (%.2f s left)",
          m.heroTimeLeftSec);
    // "erro" no rally repetido: a IA ganha esse rally, mas o placar fica como antes do rewind
    g.DebugAwardPoint(MatchSide::Ai, s);
    step(1);
    CHECK(m.playerScore == 1 && m.aiScore == 0, "keep-point: missing the replayed rally cost a point (%u-%u)",
          m.playerScore, m.aiScore);
    // proximo ponto de verdade conta normalmente
    step(120);
    g.DebugAwardPoint(MatchSide::Ai, s);
    step(1);
    CHECK(m.playerScore == 1 && m.aiScore == 1, "keep-point: next real point did not count (%u-%u)", m.playerScore, m.aiScore);
    std::printf("[rewind] keep won point: ok, score %u-%u\n", m.playerScore, m.aiScore);
}

void RewindChecks() {
    // Detector de duplo toque (histerese 0.6 / 0.35, janela 0.30 s, toque curto <= 0.25 s)
    auto runTaps = [](float hold1, float gap, float hold2) {
        RewindTapDetector d;
        const float dt = 1.0f / 90.0f;
        bool fired = false;
        float t = 0.0f;
        auto feed = [&](float v, float dur) { for (float e = 0.0f; e < dur; e += dt) { fired |= d.Update(v, dt); t += dt; } };
        feed(0.0f, 0.2f);
        feed(0.9f, hold1);
        feed(0.1f, gap);
        feed(0.9f, hold2);
        feed(0.0f, 0.2f);
        return fired;
    };
    CHECK(runTaps(0.08f, 0.10f, 0.08f), "quick double tap must fire");
    CHECK(!runTaps(0.08f, 0.40f, 0.08f), "slow double tap must not fire");
    CHECK(!runTaps(0.50f, 0.10f, 0.08f), "long first press (slow-mo hold) must not fire");
    {
        RewindTapDetector d;
        bool fired = false;
        for (int i = 0; i < 200; ++i) fired |= d.Update(0.5f, 1.0f / 90.0f); // entre os limiares: sem borda
        CHECK(!fired && !d.IsPressed(), "hysteresis band must not create edges");
    }

    // Rewind em jogo: TrainingMachine sem jogador; volta ~3 s e restaura o contador de lancamentos
    GameSettings s{};
    s.gameMode = GameMode::TrainingMachine;
    s.machineIntervalSec = 0.7f;
    GameLogic g;
    g.Initialize(s);
    SceneRenderState scene{};
    MatchState m{};
    GameStepOutput out{};
    const float dt = 1.0f / 90.0f;
    FrameInput in = Idle(dt);
    const int off = (s.dominantHand == Hand::Right) ? 0 : 1;
    in.hands[off].tracked = true;
    in.hands[off].gripPos = {-0.2f, 1.0f, -0.2f};

    for (int f = 0; f < 900; ++f) {
        g.Update(in, s, false, scene, m, out);

    }
    CHECK(g.GetRewindSnapshotCount() == GameLogic::kRewindCapacity, "rewind ring not full (%u)", g.GetRewindSnapshotCount());
    const uint32_t before = m.trainingAttempts;
    const uint32_t countBefore = m.rewindEventCount;
    int f = 900;
    auto tap = [&](float v, int frames) {
        for (int k = 0; k < frames; ++k, ++f) {
            in.hands[off].squeeze = v;
            g.Update(in, s, false, scene, m, out);
        }
    };
    tap(0.9f, 2); // GRIP: dispara no 1o aperto
    const bool fired = (m.rewindEventCount == countBefore + 1);
    CHECK(fired, "grip press did not rewind");
    CHECK(m.rewindFxTimer > 0.5f, "rewindFxTimer not set (%.2f)", m.rewindFxTimer);
    CHECK(scene.rewindEventCount == m.rewindEventCount, "scene rewind counter not exposed");
    CHECK(!m.slowMoActive, "slow-mo must be cancelled when rewind fires");
    // Animacao de rebobinar em andamento; termina em ~kRewindPlaybackSec
    CHECK(g.IsRewindPlaying(), "rewind playback did not start");
    // Bolinhas fantasma do caminho: varias, afinando em cone ate o alvo
    tap(0.0f, 3);
    CHECK(scene.rewindGhostCount >= 2u, "rewind ghost balls missing (%u)", scene.rewindGhostCount);
    {
        bool cone = true;
        for (uint32_t i = 1; i < scene.rewindGhostCount; ++i) {
            if (scene.rewindGhosts[i].w > scene.rewindGhosts[i - 1].w + 1e-4f) cone = false;
        }
        CHECK(cone, "rewind ghosts must taper toward the target");
        CHECK(scene.trajectoryPreviewCount >= 2u, "rewind funnel path missing (%u)", scene.trajectoryPreviewCount);
    }
    for (int w = 0; w < 420 && g.IsRewindPlaying(); ++w) tap(0.0f, 1); // camera lenta: ate ~4 s
    CHECK(!g.IsRewindPlaying(), "rewind playback did not finish within 4.7 s");
    // Alvo: logo antes do ultimo lancamento da maquina (sem toques do jogador) => 1..4 lancamentos desfeitos
    const uint32_t expected = (before > 2u) ? before - 2u : 0u;
    const uint32_t restored = m.trainingAttempts;
    const float fxAtRewind = m.rewindFxTimer;
    CHECK(restored <= before && restored + 4u >= before, "rewind restored attempts=%u (expected ~%u, before %u)", restored, expected, before);
    CHECK(g.GetRewindSnapshotCount() < GameLogic::kRewindCapacity, "history after restore point not discarded (%u)",
          g.GetRewindSnapshotCount());
    // Tempo congelado: a bola em jogo fica parada no ar esperando a nova jogada
    CHECK(g.IsRewindFrozen(), "ball must stay frozen in time after the rewind");
    const Vec3 frozenPos = scene.ballStage.pos;
    tap(0.0f, 60);
    CHECK(g.IsRewindFrozen() && Length(scene.ballStage.pos - frozenPos) < 1e-4f, "frozen ball moved (%.4f m)",
          Length(scene.ballStage.pos - frozenPos));
    CHECK(m.trainingAttempts == restored, "machine kept launching while time was frozen");
    // GRIP com a bola congelada solta o tempo (nao dispara outro rewind)
    tap(0.9f, 2);
    CHECK(!g.IsRewindFrozen(), "grip must release the frozen ball");
    CHECK(m.slowMoActive, "released ball must resume in slow motion");
    CHECK(m.rewindEventCount == countBefore + 1, "releasing the freeze must not count as a new rewind");
    tap(0.0f, 10);
    CHECK(Length(scene.ballStage.pos - frozenPos) > 1e-3f, "ball did not resume after release");
    // Cooldown: um segundo aperto imediato nao dispara
    tap(0.9f, 2);
    CHECK(m.rewindEventCount == countBefore + 1, "rewind cooldown not respected");
    // Menu aberto: nao grava instantaneos
    const uint32_t c0 = g.GetRewindSnapshotCount();
    in.hands[off].squeeze = 0.0f;
    for (int k = 0; k < 90; ++k) g.Update(in, s, true, scene, m, out);
    CHECK(g.GetRewindSnapshotCount() == c0, "snapshots recorded while UI blocks gameplay");
    // Mudanca de modo limpa o buffer
    s.gameMode = GameMode::EndlessRally;
    g.Update(in, s, true, scene, m, out);
    CHECK(g.GetRewindSnapshotCount() == 0, "mode change must clear rewind buffer (%u)", g.GetRewindSnapshotCount());
    std::printf("[rewind] tap detector ok, rewind fired=%d, attempts %u -> %u (expected ~%u), fx=%.2f\n",
                fired ? 1 : 0, before, restored, expected, fxAtRewind);
}

#endif // HPP_FUZZ_AI_ONLY

} // namespace

int main() {
    FuzzShots(6000);
    FuzzPaddle(3000);
    AiBalance();
#ifndef HPP_FUZZ_AI_ONLY
    SoftLockToss(GameMode::Match, "Match");
    BreakGlassFeederChecks();
    MatchFlowChecks();
    HeroPhysicsChecks();
    SoftLockMachineModes();
    NanInputRobustness();
    RewindChecks();
    RewindKeepsWonPoint();
    InfiniteHeroChecks();
#endif
    std::printf("==== physics_fuzz: %d checks, %d failures ====\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
