#include "AiOpponent.h"
#include "BitmapFont.h"
#include "CoreTypes.h"
#include "GameLogic.h"
#include "Haptics.h"
#include "MatchEventLog.h"
#include "Physics.h"
#include "Settings.h"
#include "VrUi.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace hpp;

struct TestContext {
    int passed = 0;
    int failed = 0;
    std::string currentSuite;
};

#define EXPECT_TRUE(ctx, cond)                                                                    \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d (%s): %s\n", __FILE__, __LINE__,                   \
                         (ctx).currentSuite.c_str(), #cond);                                      \
            (ctx).failed++;                                                                       \
        } else {                                                                                  \
            (ctx).passed++;                                                                       \
        }                                                                                         \
    } while (0)

#define EXPECT_FALSE(ctx, cond) EXPECT_TRUE(ctx, !(cond))

#define EXPECT_NEAR(ctx, a, b, eps)                                                               \
    do {                                                                                          \
        const double va_ = static_cast<double>(a);                                                \
        const double vb_ = static_cast<double>(b);                                                \
        const double diff_ = std::fabs(va_ - vb_);                                                \
        if (!std::isfinite(va_) || !std::isfinite(vb_) || diff_ > static_cast<double>(eps)) {     \
            std::fprintf(stderr, "[FAIL] %s:%d (%s): |%s (%.6g) - %s (%.6g)| = %.6g > %.6g\n",   \
                         __FILE__, __LINE__, (ctx).currentSuite.c_str(), #a, va_, #b, vb_, diff_, \
                         static_cast<double>(eps));                                               \
            (ctx).failed++;                                                                       \
        } else {                                                                                  \
            (ctx).passed++;                                                                       \
        }                                                                                         \
    } while (0)

bool IsFiniteVec3(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool IsFiniteVec2(const Vec2& v) {
    return std::isfinite(v.x) && std::isfinite(v.y);
}

bool IsFiniteVec4(const Vec4& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
}

bool IsFiniteQuat(const Quat& q) {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

class TempDirGuard {
public:
    explicit TempDirGuard(const std::string& name) {
        std::error_code ec;
        path_ = std::filesystem::temp_directory_path(ec) / name;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& Path() const { return path_; }
    std::string Str() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

// ============================================================================
// 1. Testes de Fisica (480Hz, Magnus, Swept CCD, Spin, Colisoes, Predicao)
// ============================================================================
void TestPhysics(TestContext& ctx) {
    ctx.currentSuite = "Physics";
    const GameSettings def{};
    const PaddleState idlePaddlePlayer{
        {0.0f, 1.0f, 5.0f}, Quat::Identity(), {}, {}, 0.84f, 0.98f
    };
    const PaddleState idlePaddleAi{
        {0.0f, 1.0f, -5.0f}, Quat::Identity(), {}, {}, 0.84f, 0.98f
    };

    // 1.1 Sub-stepping 480Hz e guards de dt/estado
    {
        Physics phys;
        BallState ball{};
        phys.ResetBall(ball, {0.0f, 2.0f, 0.0f}, {}, {});
        ball.active = false;
        const PhysicsStepResult rInactive = phys.StepFrame(
            ball, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
        EXPECT_TRUE(ctx, rInactive.eventCount == 0);
        EXPECT_NEAR(ctx, ball.pos.y, 2.0f, 1e-6f);

        ball.active = true;
        ball.heldForServe = true;
        const PhysicsStepResult rHeld = phys.StepFrame(
            ball, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
        EXPECT_TRUE(ctx, rHeld.eventCount == 0);
        EXPECT_NEAR(ctx, ball.pos.y, 2.0f, 1e-6f);

        ball.heldForServe = false;
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const PhysicsStepResult rNan = phys.StepFrame(
            ball, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, nanVal, def);
        EXPECT_TRUE(ctx, rNan.eventCount == 0);
        EXPECT_NEAR(ctx, ball.pos.y, 2.0f, 1e-6f);

        // 18 frames a 90Hz (0.20s = 96 substeps a 480Hz): queda livre y(t) ~ 2 - 0.5*g*t^2
        for (int i = 0; i < 18; ++i) {
            phys.StepFrame(ball, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi,
                           1.0f / 90.0f, def);
        }
        EXPECT_TRUE(ctx, ball.vel.y < -1.85f && ball.vel.y > -2.05f);
        EXPECT_TRUE(ctx, ball.pos.y < 1.82f && ball.pos.y > 1.78f);

        // ResetBall clampa NaN e velocidades absurdas
        BallState badBall{};
        phys.ResetBall(badBall, {nanVal, 1.0f, 0.0f}, {200.0f, 0.0f, 0.0f}, {0.0f, 5000.0f, 0.0f});
        EXPECT_TRUE(ctx, IsFiniteVec3(badBall.pos));
        EXPECT_TRUE(ctx, Length(badBall.vel) <= 52.01f);
        EXPECT_TRUE(ctx, Length(badBall.spinRadPerSec) <= 1200.01f);
    }

    // 1.2 Efeito Magnus: Topspin vs Flat vs Backspin viajando para -Z
    {
        auto simulateArc = [&](const Vec3& spin) -> BallState {
            Physics phys;
            BallState ball{};
            phys.ResetBall(ball, {0.0f, 1.25f, 1.0f}, {0.0f, 1.6f, -11.0f}, spin);
            for (int i = 0; i < 20; ++i) {
                phys.StepFrame(ball, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi,
                               1.0f / 90.0f, def);
            }
            return ball;
        };

        // Em -Z: spin.x < 0 = topspin (Magnus para -Y), spin.x > 0 = backspin (Magnus para +Y)
        const BallState top = simulateArc({-220.0f, 0.0f, 0.0f});
        const BallState flat = simulateArc({0.0f, 0.0f, 0.0f});
        const BallState back = simulateArc({220.0f, 0.0f, 0.0f});

        EXPECT_TRUE(ctx, top.pos.y < flat.pos.y - 0.04f);
        EXPECT_TRUE(ctx, back.pos.y > flat.pos.y + 0.04f);
        EXPECT_TRUE(ctx, top.vel.y < back.vel.y);

        // Sidespin em Y desvia em X
        const BallState sidePos = simulateArc({0.0f, 220.0f, 0.0f});
        const BallState sideNeg = simulateArc({0.0f, -220.0f, 0.0f});
        EXPECT_TRUE(ctx, sidePos.pos.x < flat.pos.x - 0.04f);
        EXPECT_TRUE(ctx, sideNeg.pos.x > flat.pos.x + 0.04f);
    }

    // 1.3 Swept CCD bola-raquete em smash de 120 km/h (33.333 m/s) - zero tunneling
    {
        Physics phys;
        BallState ball{};
        const float smashSpeedMps = 120.0f / 3.6f; // 33.3333 m/s
        // Bola comeca antes da raquete (z=1.05) e em 1 frame (0.37m) atravessaria sem CCD
        phys.ResetBall(ball, {0.0f, 1.0f, 1.05f}, {0.0f, 0.0f, smashSpeedMps}, {});

        const PaddleState playerPaddle{
            {0.0f, 1.0f, 1.22f}, Quat::Identity(), {0.0f, 0.0f, 0.0f}, {}, 0.88f, 0.98f
        };

        bool hitDetected = false;
        for (int frame = 0; frame < 4; ++frame) {
            const PhysicsStepResult res = phys.StepFrame(
                ball, playerPaddle, playerPaddle, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < res.eventCount; ++i) {
                if (res.events[i].type == PhysicsEventType::PaddleHitPlayer) {
                    hitDetected = true;
                    EXPECT_TRUE(ctx, res.events[i].impactSpeed > 25.0f);
                }
            }
        }
        EXPECT_TRUE(ctx, hitDetected);
        EXPECT_TRUE(ctx, ball.vel.z < -15.0f);
        EXPECT_TRUE(ctx, ball.pos.z < playerPaddle.pos.z);

        // Tambem testa raquete em movimento rápido varrendo a bola parada/lenta (smash ativo)
        Physics phys2;
        BallState ball2{};
        phys2.ResetBall(ball2, {0.0f, 1.0f, 1.15f}, {0.0f, 0.0f, 2.0f}, {});
        const PaddleState pPrev{
            {0.0f, 1.0f, 1.32f}, Quat::Identity(), {0.0f, 0.0f, -24.0f}, {}, 0.92f, 0.98f
        };
        const PaddleState pCurr{
            {0.0f, 1.0f, 1.02f}, Quat::Identity(), {0.0f, 0.0f, -24.0f}, {}, 0.92f, 0.98f
        };
        const PhysicsStepResult res2 = phys2.StepFrame(
            ball2, pPrev, pCurr, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
        bool smashHit = false;
        for (uint32_t i = 0; i < res2.eventCount; ++i) {
            if (res2.events[i].type == PhysicsEventType::PaddleHitPlayer) {
                smashHit = true;
            }
        }
        EXPECT_TRUE(ctx, smashHit);
        EXPECT_TRUE(ctx, ball2.vel.z < -20.0f);
    }

    // 1.4 Transferencia de spin tangencial (topspin loop vs backspin chop)
    {
        Physics physTop;
        BallState bTop{};
        physTop.ResetBall(bTop, {0.0f, 1.0f, 1.16f}, {0.0f, 0.0f, 6.0f}, {});
        const PaddleState pBrushUp{
            {0.0f, 1.0f, 1.20f}, Quat::Identity(), {0.0f, 9.0f, -2.0f}, {}, 0.80f, 1.25f
        };
        bool topHit = false;
        float topSpinRpm = 0.0f;
        for (int f = 0; f < 3 && !topHit; ++f) {
            const PhysicsStepResult r = physTop.StepFrame(
                bTop, pBrushUp, pBrushUp, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::PaddleHitPlayer) {
                    topHit = true;
                    topSpinRpm = r.events[i].spinRpm;
                }
            }
        }
        EXPECT_TRUE(ctx, topHit);
        EXPECT_TRUE(ctx, bTop.vel.y > 1.0f);
        EXPECT_TRUE(ctx, bTop.spinRadPerSec.x < -50.0f); // topspin indo para -Z
        EXPECT_TRUE(ctx, topSpinRpm > 400.0f);

        Physics physChop;
        BallState bChop{};
        physChop.ResetBall(bChop, {0.0f, 1.0f, 1.16f}, {0.0f, 0.0f, 6.0f}, {});
        const PaddleState pChopDown{
            {0.0f, 1.0f, 1.20f}, Quat::Identity(), {0.0f, -9.0f, -2.0f}, {}, 0.80f, 1.25f
        };
        bool chopHit = false;
        for (int f = 0; f < 3 && !chopHit; ++f) {
            const PhysicsStepResult r = physChop.StepFrame(
                bChop, pChopDown, pChopDown, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::PaddleHitPlayer) {
                    chopHit = true;
                }
            }
        }
        EXPECT_TRUE(ctx, chopHit);
        EXPECT_TRUE(ctx, bChop.spinRadPerSec.x > 50.0f); // backspin indo para -Z
    }

    // 1.5 Colisoes com mesa (Player/AI/fora), rede (malha + net cord) e chao
    {
        // Quique lado do jogador
        Physics phys;
        BallState b{};
        phys.ResetBall(b, {0.0f, kDefaultTableHeight + 0.04f, 0.65f}, {0.0f, -4.0f, 1.0f}, {});
        bool bouncePlayer = false;
        for (int f = 0; f < 5; ++f) {
            const PhysicsStepResult r = phys.StepFrame(
                b, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::TableBouncePlayer) {
                    bouncePlayer = true;
                }
            }
        }
        EXPECT_TRUE(ctx, bouncePlayer);
        EXPECT_TRUE(ctx, b.vel.y > 2.5f);

        // Quique lado da IA
        phys.ResetBall(b, {0.0f, kDefaultTableHeight + 0.04f, -0.65f}, {0.0f, -4.0f, -1.0f}, {});
        bool bounceAi = false;
        for (int f = 0; f < 5; ++f) {
            const PhysicsStepResult r = phys.StepFrame(
                b, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::TableBounceAi) {
                    bounceAi = true;
                }
            }
        }
        EXPECT_TRUE(ctx, bounceAi);

        // Bola fora da largura da mesa nao quica na mesa
        phys.ResetBall(b, {kTableHalfWidth + 0.15f, kDefaultTableHeight + 0.03f, 0.5f},
                       {0.0f, -4.0f, 0.0f}, {});
        bool bouncedOutside = false;
        for (int f = 0; f < 4; ++f) {
            const PhysicsStepResult r = phys.StepFrame(
                b, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::TableBouncePlayer ||
                    r.events[i].type == PhysicsEventType::TableBounceAi) {
                    bouncedOutside = true;
                }
            }
        }
        EXPECT_FALSE(ctx, bouncedOutside);

        // Colisao com a rede (malha)
        phys.ResetBall(b, {0.0f, kDefaultTableHeight + 0.07f, 0.06f}, {0.0f, 0.0f, -10.0f}, {});
        bool hitNet = false;
        for (int f = 0; f < 4; ++f) {
            const PhysicsStepResult r = phys.StepFrame(
                b, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::NetHit) {
                    hitNet = true;
                }
            }
        }
        EXPECT_TRUE(ctx, hitNet);
        EXPECT_TRUE(ctx, Length(b.vel) < 4.0f);

        // Bola de FOGO do Hero Time: fura a rede (NetPierce), sem NetHit, e segue rapido para o oponente
        phys.ResetBall(b, {0.0f, kDefaultTableHeight + 0.07f, 0.30f}, {0.0f, 0.0f, -10.0f}, {});
        b.onFire = true;
        b.fireIntensity = 1.0f;
        b.pierceNet = true;
        bool pierced = false;
        bool bouncedOffNet = false;
        for (int f = 0; f < 6; ++f) {
            const PhysicsStepResult r = phys.StepFrame(
                b, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::NetPierce) pierced = true;
                if (r.events[i].type == PhysicsEventType::NetHit) bouncedOffNet = true;
            }
        }
        EXPECT_TRUE(ctx, pierced);
        EXPECT_FALSE(ctx, bouncedOffNet);
        EXPECT_TRUE(ctx, b.pos.z < -0.15f && b.vel.z < -8.0f);
        // Sem a flag (bola so em chamas, sem Hero Time ativo) a rede segura normalmente
        phys.ResetBall(b, {0.0f, kDefaultTableHeight + 0.07f, 0.30f}, {0.0f, 0.0f, -10.0f}, {});
        b.onFire = true;
        b.fireIntensity = 1.0f;
        b.pierceNet = false;
        bool piercedNoFlag = false;
        for (int f = 0; f < 6; ++f) {
            const PhysicsStepResult r = phys.StepFrame(
                b, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::NetPierce) piercedNoFlag = true;
            }
        }
        EXPECT_FALSE(ctx, piercedNoFlag);
        EXPECT_TRUE(ctx, b.pos.z > -0.05f);

        // Colisao com o chao
        phys.ResetBall(b, {0.0f, 0.045f, 2.0f}, {0.0f, -5.0f, 0.0f}, {});
        bool hitFloor = false;
        for (int f = 0; f < 4; ++f) {
            const PhysicsStepResult r = phys.StepFrame(
                b, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi, 1.0f / 90.0f, def);
            for (uint32_t i = 0; i < r.eventCount; ++i) {
                if (r.events[i].type == PhysicsEventType::FloorHit) {
                    hitFloor = true;
                }
            }
        }
        EXPECT_TRUE(ctx, hitFloor);
        EXPECT_TRUE(ctx, b.vel.y > 2.0f);
        EXPECT_TRUE(ctx, b.pos.y >= kBallRadius - 1e-4f);
    }

    // 1.6 PredictBallAtPlaneZ
    {
        Physics phys;
        BallState b{};
        phys.ResetBall(b, {0.10f, kDefaultTableHeight + 0.35f, 0.90f}, {-0.25f, 1.8f, -8.5f},
                       {-90.0f, 20.0f, 0.0f});
        Vec3 predPos{};
        Vec3 predVel{};
        float predT = 0.0f;
        const bool ok = Physics::PredictBallAtPlaneZ(
            b, -1.22f, kDefaultTableHeight, 1.0f, 1.0f, 1.8f, predPos, predVel, predT);
        EXPECT_TRUE(ctx, ok);
        EXPECT_NEAR(ctx, predPos.z, -1.22f, 2e-3f);
        EXPECT_TRUE(ctx, predT > 0.10f && predT < 0.60f);
        EXPECT_TRUE(ctx, predPos.y > kDefaultTableHeight);

        // Compara com simulacao real de StepFrame por predT segundos
        BallState realBall = b;
        const int steps = static_cast<int>(std::lround(predT * 480.0f));
        for (int s = 0; s < steps; ++s) {
            phys.StepFrame(realBall, idlePaddlePlayer, idlePaddlePlayer, idlePaddleAi, idlePaddleAi,
                           kPhysicsDt, def);
        }
        EXPECT_NEAR(ctx, realBall.pos.z, predPos.z, 0.05f);
        EXPECT_NEAR(ctx, realBall.pos.x, predPos.x, 0.04f);
        EXPECT_NEAR(ctx, realBall.pos.y, predPos.y, 0.05f);

        // Bola inativa ou em sentido contrario -> false
        BallState inactive = b;
        inactive.active = false;
        EXPECT_FALSE(ctx, Physics::PredictBallAtPlaneZ(
            inactive, -1.22f, kDefaultTableHeight, 1.0f, 1.0f, 1.8f, predPos, predVel, predT));

        BallState goingAway = b;
        goingAway.vel.z = 8.5f;
        EXPECT_FALSE(ctx, Physics::PredictBallAtPlaneZ(
            goingAway, -1.22f, kDefaultTableHeight, 1.0f, 1.0f, 1.8f, predPos, predVel, predT));
    }
}

// ============================================================================
// 2. Testes da IA (4 Perfis, LaunchAiServe legal, Interceptacao de Rally)
// ============================================================================
void TestAiOpponent(TestContext& ctx) {
    ctx.currentSuite = "AiOpponent";

    const std::array<OpponentId, 4> opponents = {
        OpponentId::Smile, OpponentId::Peco, OpponentId::Dragon, OpponentId::Kong
    };
    const std::array<const char*, 4> expectedNames = {
        "SMILE", "PECO", "DRAGON", "KONG"
    };

    for (size_t idx = 0; idx < opponents.size(); ++idx) {
        const OpponentId id = opponents[idx];
        const AiProfile prof = AiOpponent::GetProfileDef(id);
        EXPECT_TRUE(ctx, prof.id == id);
        EXPECT_TRUE(ctx, std::strcmp(prof.name, expectedNames[idx]) == 0);
        EXPECT_TRUE(ctx, prof.reactionDelaySec > 0.0f && prof.reactionDelaySec < 0.3f);
        EXPECT_TRUE(ctx, prof.maxMoveSpeed > 3.0f && prof.maxSwingSpeed > 8.0f);
        EXPECT_TRUE(ctx, prof.consistency > 0.5f && prof.consistency <= 1.0f);
        EXPECT_TRUE(ctx, IsFiniteVec4(prof.auraColor));

        // 2.1 LaunchAiServe legal: quica primeiro no lado da IA e depois no lado do jogador
        GameSettings settings{};
        settings.opponent = id;
        settings.tableHeight = kDefaultTableHeight;

        AiOpponent ai;
        ai.Reset(id, settings.tableHeight);

        for (int trial = 0; trial < 4; ++trial) {
            Physics phys;
            BallState ball{};
            ai.LaunchAiServe(ball, settings.tableHeight, settings);

            EXPECT_TRUE(ctx, ball.active);
            EXPECT_FALSE(ctx, ball.heldForServe);
            EXPECT_TRUE(ctx, ball.vel.z > 2.0f);
            EXPECT_TRUE(ctx, IsFiniteVec3(ball.pos));
            EXPECT_TRUE(ctx, IsFiniteVec3(ball.vel));
            EXPECT_TRUE(ctx, IsFiniteVec3(ball.spinRadPerSec));

            const PaddleState farPlayer{
                {0.0f, 1.0f, 4.0f}, Quat::Identity(), {}, {}, 0.84f, 0.98f
            };
            const PaddleState farAi{
                {0.0f, 1.0f, -4.0f}, Quat::Identity(), {}, {}, 0.84f, 0.98f
            };

            bool bouncedAi = false;
            bool bouncedPlayerAfterAi = false;
            bool hitNetMesh = false;
            for (int f = 0; f < 120; ++f) {
                const PhysicsStepResult res = phys.StepFrame(
                    ball, farPlayer, farPlayer, farAi, farAi, 1.0f / 90.0f, settings);
                for (uint32_t e = 0; e < res.eventCount; ++e) {
                    const auto t = res.events[e].type;
                    if (t == PhysicsEventType::TableBounceAi && !bouncedAi) {
                        bouncedAi = true;
                    } else if (t == PhysicsEventType::TableBouncePlayer && bouncedAi) {
                        bouncedPlayerAfterAi = true;
                    } else if (t == PhysicsEventType::NetHit) {
                        hitNetMesh = true;
                    }
                }
                if (bouncedPlayerAfterAi) break;
            }
            EXPECT_TRUE(ctx, bouncedAi);
            EXPECT_TRUE(ctx, bouncedPlayerAfterAi);
            EXPECT_FALSE(ctx, hitNetMesh);
        }

        // 2.2 Interceptacao de rally
        AiOpponent aiRally;
        aiRally.Reset(id, settings.tableHeight);

        Physics phys;
        BallState ball{};
        // Bola legal vinda do lado do jogador que quica na metade da IA (~z=-0.85m)
        phys.ResetBall(ball, {0.15f, settings.tableHeight + 0.30f, 0.95f},
                       {-0.20f, 0.65f, -5.5f}, {-60.0f, 0.0f, 0.0f});

        PaddleState aiPrev{};
        aiPrev.pos = {0.0f, settings.tableHeight + 0.28f, -1.58f};
        PaddleState aiCurr = aiPrev;
        const PaddleState farPlayer{
            {0.0f, 1.0f, 4.0f}, Quat::Identity(), {}, {}, 0.84f, 0.98f
        };

        MatchState match{};
        match.mode = GameMode::Match;
        match.opponent = id;
        match.phase = RallyPhase::InRally;
        match.lastHitter = MatchSide::Player;
        match.currentRally = 6;

        bool aiHit = false;
        float lastAura = 0.0f;
        for (int f = 0; f < 100; ++f) {
            aiPrev = aiCurr;
            aiRally.Update(1.0f / 90.0f, ball, match, settings, aiCurr, lastAura);
            EXPECT_TRUE(ctx, std::isfinite(lastAura) && lastAura >= 0.15f && lastAura <= 1.0f);
            EXPECT_TRUE(ctx, IsFiniteVec3(aiCurr.pos));
            EXPECT_TRUE(ctx, IsFiniteQuat(aiCurr.rot));

            const PhysicsStepResult res = phys.StepFrame(
                ball, farPlayer, farPlayer, aiPrev, aiCurr, 1.0f / 90.0f, settings);
            for (uint32_t e = 0; e < res.eventCount; ++e) {
                if (res.events[e].type == PhysicsEventType::PaddleHitAi) {
                    aiHit = true;
                }
            }
            if (aiHit && ball.vel.z > 0.0f) {
                break;
            }
        }
        EXPECT_TRUE(ctx, aiHit);
        EXPECT_TRUE(ctx, ball.vel.z > 1.5f);
    }
}

// ============================================================================
// Helpers para testar GameLogic via FrameInput sintetico
// ============================================================================
FrameInput MakeIdleFrameInput(float dt = 1.0f / 90.0f) {
    FrameInput in{};
    in.deltaTimeSec = dt;
    in.hmdPos = {0.0f, 1.60f, 0.30f};
    in.hmdRot = Quat::Identity();
    in.hands[0].tracked = true;
    in.hands[0].gripPos = {-0.25f, 1.15f, -0.25f};
    in.hands[1].tracked = true;
    in.hands[1].gripPos = {0.20f, 1.05f, -0.20f};
    return in;
}

// Constroi quaternion cujo eixo -Z local aponta para `negZ`.
Quat QuatFromNegZ(const Vec3& negZ) {
    const Vec3 zAxis = Normalized(-negZ, {0.0f, 0.0f, 1.0f});
    Vec3 upRef{0.0f, 1.0f, 0.0f};
    if (std::fabs(Dot(upRef, zAxis)) > 0.96f) {
        upRef = {1.0f, 0.0f, 0.0f};
    }
    const Vec3 xAxis = Normalized(Cross(upRef, zAxis), {1.0f, 0.0f, 0.0f});
    const Vec3 yAxis = Normalized(Cross(zAxis, xAxis), {0.0f, 1.0f, 0.0f});
    const float trace = xAxis.x + yAxis.y + zAxis.z;
    Quat q{};
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(yAxis.z - zAxis.y) / s, (zAxis.x - xAxis.z) / s, (xAxis.y - yAxis.x) / s, 0.25f * s};
    } else if (xAxis.x > yAxis.y && xAxis.x > zAxis.z) {
        const float s = std::sqrt(1.0f + xAxis.x - yAxis.y - zAxis.z) * 2.0f;
        q = {0.25f * s, (yAxis.x + xAxis.y) / s, (zAxis.x + xAxis.z) / s, (yAxis.z - zAxis.y) / s};
    } else if (yAxis.y > zAxis.z) {
        const float s = std::sqrt(1.0f + yAxis.y - xAxis.x - zAxis.z) * 2.0f;
        q = {(yAxis.x + xAxis.y) / s, 0.25f * s, (zAxis.y + yAxis.z) / s, (zAxis.x - xAxis.z) / s};
    } else {
        const float s = std::sqrt(1.0f + zAxis.z - xAxis.x - yAxis.y) * 2.0f;
        q = {(zAxis.x + xAxis.z) / s, (zAxis.y + yAxis.z) / s, 0.25f * s, (xAxis.y - yAxis.x) / s};
    }
    return q.Normalized();
}

// Posiciona o controle direito para que a raquete (em Table Space) fique em `paddleTablePos`
// com velocidade `paddleTableVel`. Compensa o gripPitchOffset (-28 deg para Shakehand)
// para que a orientacao da raquete seja exatamente `paddleRotTable`.
void PlaceRightPaddle(FrameInput& in, const Vec3& paddleTablePos, const Vec3& paddleTableVel,
                      const Quat& paddleRotTable = Quat::Identity()) {
    // Espelha GameLogic::ComputePlayerPaddleFromHand (Shakehand, mao direita, offsets 0)
    const Quat gripOffsetRot = (Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, -78.0f * (kPi / 180.0f))
        * Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, -82.0f * (kPi / 180.0f))).Normalized();
    const Quat gripRotStage = (paddleRotTable * gripOffsetRot.Conjugate()).Normalized();
    const Vec3 bladeOffsetLocal{0.0f, 0.020f, -0.115f};
    const Vec3 offsetWorld = gripRotStage.RotateVec(bladeOffsetLocal);
    const Vec3 gripTable = paddleTablePos - offsetWorld;
    in.hands[1].tracked = true;
    in.hands[1].gripPos = {gripTable.x, gripTable.y, gripTable.z - 1.72f};
    in.hands[1].gripRot = gripRotStage;
    in.hands[1].linearVel = paddleTableVel;
    in.hands[1].angularVel = {};
    in.hands[1].velocityValid = true;
}

struct PlannedShot {
    Vec3 vel{};
    Quat rot = Quat::Identity();
    Vec3 normal{0.0f, 0.0f, -1.0f};
};

// Simula a colisao bola-raquete com atrito de Coulomb identico a Physics.cpp e retorna (vAfter, spinAfter).
void SimulatePaddleImpact(const Vec3& ballVel, const Vec3& ballSpin, const PaddleState& paddle,
                          const Vec3& normal, Vec3& outVel, Vec3& outSpin) {
    const Vec3 rBall = -normal * kBallRadius;
    const Vec3 vContactBall = ballVel + Cross(ballSpin, rBall);
    const Vec3 vRel = vContactBall - paddle.linearVel;
    const float vn = Dot(vRel, normal);
    if (vn >= 0.0f) {
        outVel = ballVel;
        outSpin = ballSpin;
        return;
    }
    const float jn = -(1.0f + paddle.restitution) * vn * kBallMass;
    const Vec3 vRelT = vRel - vn * normal;
    Vec3 jt = -vRelT * (0.4f * kBallMass);
    const float jtMax = paddle.rubberFriction * jn;
    const float jtMag = Length(jt);
    if (jtMag > jtMax && jtMag > 1e-8f) {
        jt *= (jtMax / jtMag);
    }
    outVel = ballVel + (jn * normal + jt) / kBallMass;
    outSpin = ballSpin + (Cross(rBall, jt) / kBallInertia);
}

// Verifica se um tiro (pos, vAfter, spinAfter) passa sobre a rede e quica na mesa alvo.
bool VerifyShotTrajectory(const Vec3& startPos, const Vec3& vAfter, const Vec3& spinAfter,
                          float tableHeight, bool isServeOwnSide, Vec3& outBouncePos) {
    Vec3 pos = startPos;
    Vec3 vel = vAfter;
    Vec3 spin = spinAfter;
    constexpr float dt = 1.0f / 240.0f;
    const float dragK = (0.5f * kAirDensity * kBallDragCoeff * kBallArea) / kBallMass;
    bool clearedNet = false;
    Vec3 prevPos = pos;

    for (int step = 0; step < 240; ++step) {
        prevPos = pos;
        Vec3 acc{0.0f, -kGravity, 0.0f};
        const float spd = Length(vel);
        if (spd > 1e-5f) {
            acc -= (dragK * spd) * vel;
        }
        acc += kMagnusBaseFactor * Cross(spin, vel);
        vel += acc * dt;
        pos += vel * dt;
        spin *= std::exp(-0.22f * dt);

        if (prevPos.z > 0.0f && pos.z <= 0.0f) {
            const float frac = prevPos.z / (prevPos.z - pos.z);
            const float yAtNet = prevPos.y + (pos.y - prevPos.y) * frac;
            if (yAtNet < tableHeight + kNetHeight + 0.036f) {
                return false;
            }
            clearedNet = true;
        }

        if (vel.y < 0.0f && pos.y - kBallRadius <= tableHeight) {
            if (isServeOwnSide) {
                return (pos.z >= 0.25f && pos.z <= kTableHalfLength - 0.10f &&
                        std::fabs(pos.x) <= kTableHalfWidth - 0.10f);
            }
            if (clearedNet && pos.z <= -0.25f && pos.z >= -kTableHalfLength + 0.22f &&
                std::fabs(pos.x) <= kTableHalfWidth - 0.14f) {
                outBouncePos = pos;
                return true;
            }
            return false;
        }
    }
    return false;
}

// Calcula orientacao e velocidade da raquete para rebater `ball` ate atingir `targetTable`
// com folga segura sobre a rede e quique verificado dentro da mesa considerando Magnus e Coulomb.
PlannedShot ComputeOrientedShot(const Vec3& ballPosTable, const Vec3& ballVelTable,
                                const Vec3& ballSpinTable, const Vec3& targetTable,
                                float minFlightT, float tableHeight,
                                bool compensateDrag = false) {
    const bool isServeOwnSide = (targetTable.z > 0.0f);
    PlannedShot bestShot{};
    bool found = false;

    for (int step = 0; step < 14 && !found; ++step) {
        const float T = minFlightT + 0.020f * static_cast<float>(step);
        constexpr float kBiases[7] = {0.0f, 0.40f, -0.40f, 0.85f, -0.85f, 1.40f, 2.00f};
        for (int yBiasIdx = 0; yBiasIdx < 7 && !found; ++yBiasIdx) {
            const float yAdjust = kBiases[yBiasIdx];
            Vec3 vOut{};
            vOut.x = (targetTable.x - ballPosTable.x) / T;
            vOut.z = (targetTable.z - ballPosTable.z) / T;
            vOut.y = (targetTable.y - ballPosTable.y + 0.5f * kGravity * T * T) / T + yAdjust;
            if (compensateDrag) {
                vOut.x *= 1.03f;
                vOut.z *= 1.03f;
            }

            const Vec3 desiredNormal = Normalized(vOut - ballVelTable, {0.0f, 0.0f, -1.0f});
            const float e = 0.84f;
            const Vec3 vInContact = ballVelTable + Cross(ballSpinTable, -desiredNormal * kBallRadius);
            const float vOutN = Dot(vOut, desiredNormal);
            const float vInN = Dot(ballVelTable, desiredNormal);
            const float vPaddleN = (vOutN + e * vInN) / (1.0f + e);

            const Vec3 vOutT = vOut - vOutN * desiredNormal;
            const Vec3 vInT = ballVelTable - vInN * desiredNormal;
            const Vec3 vInContactT = vInContact - Dot(vInContact, desiredNormal) * desiredNormal;
            const Vec3 vPaddleT = (vOutT - vInT) * 2.5f + vInContactT;

            PlannedShot cand{};
            cand.vel = desiredNormal * vPaddleN + vPaddleT;
            cand.rot = QuatFromNegZ(desiredNormal);
            cand.normal = desiredNormal;

            PaddleState pSim{};
            pSim.linearVel = cand.vel;
            pSim.restitution = 0.84f;
            pSim.rubberFriction = 0.98f;
            Vec3 vAfter{}, spinAfter{};
            SimulatePaddleImpact(ballVelTable, ballSpinTable, pSim, desiredNormal, vAfter, spinAfter);

            Vec3 bouncePos{};
            if (VerifyShotTrajectory(ballPosTable, vAfter, spinAfter, tableHeight, isServeOwnSide, bouncePos)) {
                bestShot = cand;
                found = true;
            }
        }
    }

    if (found) {
        return bestShot;
    }

    // Segunda tentativa: alvo seguro bem no centro da mesa alvo (com maior tempo de voo)
    const Vec3 safeTarget = isServeOwnSide
        ? Vec3{0.0f, tableHeight + kBallRadius, 0.65f}
        : Vec3{0.0f, tableHeight + kBallRadius, -0.65f};
    for (int step = 0; step < 16 && !found; ++step) {
        const float T = 0.22f + 0.025f * static_cast<float>(step);
        constexpr float kSafeBiases[7] = {0.0f, 0.40f, -0.40f, 0.90f, -0.90f, 1.50f, -1.50f};
        for (int yBiasIdx = 0; yBiasIdx < 7 && !found; ++yBiasIdx) {
            Vec3 vOut{};
            vOut.x = (safeTarget.x - ballPosTable.x) / T;
            vOut.z = (safeTarget.z - ballPosTable.z) / T;
            vOut.y = (safeTarget.y - ballPosTable.y + 0.5f * kGravity * T * T) / T + kSafeBiases[yBiasIdx];

            const Vec3 desiredNormal = Normalized(vOut - ballVelTable, {0.0f, 0.0f, -1.0f});
            const float e = 0.84f;
            const Vec3 vInContact = ballVelTable + Cross(ballSpinTable, -desiredNormal * kBallRadius);
            const float vOutN = Dot(vOut, desiredNormal);
            const float vInN = Dot(ballVelTable, desiredNormal);
            const float vPaddleN = (vOutN + e * vInN) / (1.0f + e);

            const Vec3 vOutT = vOut - vOutN * desiredNormal;
            const Vec3 vInT = ballVelTable - vInN * desiredNormal;
            const Vec3 vInContactT = vInContact - Dot(vInContact, desiredNormal) * desiredNormal;
            const Vec3 vPaddleT = (vOutT - vInT) * 2.5f + vInContactT;

            PlannedShot cand{};
            cand.vel = desiredNormal * vPaddleN + vPaddleT;
            cand.rot = QuatFromNegZ(desiredNormal);
            cand.normal = desiredNormal;

            PaddleState pSim{};
            pSim.linearVel = cand.vel;
            pSim.restitution = 0.84f;
            pSim.rubberFriction = 0.98f;
            Vec3 vAfter{}, spinAfter{};
            SimulatePaddleImpact(ballVelTable, ballSpinTable, pSim, desiredNormal, vAfter, spinAfter);

            Vec3 bouncePos{};
            if (VerifyShotTrajectory(ballPosTable, vAfter, spinAfter, tableHeight, isServeOwnSide, bouncePos)) {
                bestShot = cand;
                found = true;
            }
        }
    }
    if (found) {
        return bestShot;
    }

    // Fallback final
    const float T = minFlightT + 0.16f;
    Vec3 vOut{};
    vOut.x = (safeTarget.x - ballPosTable.x) / T;
    vOut.z = (safeTarget.z - ballPosTable.z) / T;
    vOut.y = (safeTarget.y - ballPosTable.y + 0.5f * kGravity * T * T) / T;
    const Vec3 desiredNormal = Normalized(vOut - ballVelTable, {0.0f, 0.0f, -1.0f});
    const float e = 0.84f;
    const float vPaddleN = (Dot(vOut, desiredNormal) + e * Dot(ballVelTable, desiredNormal)) / (1.0f + e);
    bestShot.vel = desiredNormal * vPaddleN;
    bestShot.rot = QuatFromNegZ(desiredNormal);
    bestShot.normal = desiredNormal;
    return bestShot;
}

// Executa um ponto para o lado desejado usando apenas o loop real GameLogic::Update.
// Retorna true somente se `desiredWinner` venceu o ponto dentro do orcamento de frames.
bool PlaySyntheticPoint(GameLogic& gl, const GameSettings& settings, MatchSide desiredWinner,
                        SceneRenderState& scene, MatchState& match, GameStepOutput& out) {
    for (int f = 0; f < 220 && match.phase == RallyPhase::PointOver; ++f) {
        FrameInput in = MakeIdleFrameInput();
        PlaceRightPaddle(in, {0.0f, settings.tableHeight + 0.35f, 1.85f}, {});
        gl.Update(in, settings, false, scene, match, out);
    }
    if (match.phase != RallyPhase::WaitingForServe) {
        return false;
    }

    const uint16_t startP = match.playerScore;
    const uint16_t startA = match.aiScore;
    const uint8_t startPSets = match.playerSets;
    const uint8_t startASets = match.aiSets;

    if (match.server == MatchSide::Player) {
        // Player saca: 1) pressiona e solta gatilho da mao esquerda para toss
        FrameInput pressIn = MakeIdleFrameInput();
        pressIn.hands[0].gripPos = {0.0f, settings.tableHeight - 0.05f, 1.15f - 1.72f};
        PlaceRightPaddle(pressIn, {0.0f, settings.tableHeight + 0.35f, 1.85f}, {});
        pressIn.hands[0].trigger = 1.0f;
        pressIn.hands[0].triggerJustPressed = true;
        gl.Update(pressIn, settings, false, scene, match, out);

        FrameInput tossIn = MakeIdleFrameInput();
        tossIn.hands[0].gripPos = {0.0f, settings.tableHeight - 0.05f, 1.15f - 1.72f};
        PlaceRightPaddle(tossIn, {0.0f, settings.tableHeight + 0.35f, 1.85f}, {});
        tossIn.hands[0].triggerJustReleased = true;
        gl.Update(tossIn, settings, false, scene, match, out);

        // Espera a bola chegar perto do apice do toss (vel.y <= 0.25) para tacada limpa
        for (int f = 0; f < 30 && match.phase == RallyPhase::ServeToss; ++f) {
            const Vec3 bVel = scene.tableTransform.StageToTableDir(scene.ballStage.vel);
            if (bVel.y <= 0.25f) break;
            FrameInput waitIn = MakeIdleFrameInput();
            PlaceRightPaddle(waitIn, {0.0f, settings.tableHeight + 0.35f, 1.85f}, {});
            gl.Update(waitIn, settings, false, scene, match, out);
        }

        // 2) Prepara atras da bola (sem colidir) e varre atraves dela
        if (match.phase == RallyPhase::ServeToss) {
            const Vec3 bPos = scene.tableTransform.StageToTable(scene.ballStage.pos);
            const Vec3 bVel = scene.tableTransform.StageToTableDir(scene.ballStage.vel);
            PlannedShot shot{};
            if (desiredWinner == MatchSide::Player) {
                const Vec3 bSpin = scene.tableTransform.StageToTableDir(scene.ballStage.spinRadPerSec);
                shot = ComputeOrientedShot(bPos, bVel, bSpin, {0.0f, settings.tableHeight + kBallRadius, 0.60f},
                                           0.135f, settings.tableHeight, false);
            } else {
                shot.vel = {0.0f, -6.0f, -8.0f};
                shot.rot = Quat::Identity();
                shot.normal = {0.0f, 0.0f, -1.0f};
            }

            FrameInput prepIn = MakeIdleFrameInput();
            PlaceRightPaddle(prepIn, bPos - shot.normal * 0.12f, shot.vel, shot.rot);
            gl.Update(prepIn, settings, false, scene, match, out);

            for (int f = 0; f < 3 && match.phase == RallyPhase::ServeToss; ++f) {
                FrameInput hitIn = MakeIdleFrameInput();
                const Vec3 bPos2 = scene.tableTransform.StageToTable(scene.ballStage.pos);
                PlaceRightPaddle(hitIn, bPos2 + shot.normal * 0.06f, shot.vel, shot.rot);
                gl.Update(hitIn, settings, false, scene, match, out);
            }
        }
    }

    // Deixa o rally rodar: se desejamos vitoria do Player, devolvemos bolas medias com angulo cruzado
    // seguro (flightT=0.23s) e matamos qualquer bola alta (>= +0.32m) com smash indefensavel (0.11s).
    for (int f = 0; f < 3600; ++f) {
        FrameInput in = MakeIdleFrameInput();
        PlaceRightPaddle(in, {0.0f, settings.tableHeight + 0.35f, 1.85f}, {});

        const bool playerCanHit =
            (desiredWinner == MatchSide::Player) &&
            scene.ballStage.active &&
            !scene.ballStage.heldForServe &&
            match.lastHitter == MatchSide::Ai &&
            match.bouncesOnCurrentSide >= 1 &&
            (match.phase == RallyPhase::ServeCrossNet || match.phase == RallyPhase::InRally);

        if (playerCanHit) {
            const Vec3 bPos = scene.tableTransform.StageToTable(scene.ballStage.pos);
            const Vec3 bVel = scene.tableTransform.StageToTableDir(scene.ballStage.vel);
            const bool highBall = (bPos.y >= settings.tableHeight + 0.26f && bPos.z < 1.35f);
            const bool urgentReturn = (bPos.z >= 1.35f && bPos.z <= 2.35f);
            const bool fallingMid = (bVel.y < -0.15f && bPos.y >= settings.tableHeight + 0.14f);
            if (bPos.z > 0.35f && bPos.z <= 2.35f && bVel.z > 0.3f && (highBall || urgentReturn || fallingMid)) {
                const Vec3 aiPos = scene.tableTransform.StageToTable(scene.aiPaddleStage.pos);
                const float aimX = highBall
                    ? ((aiPos.x >= 0.0f) ? -0.58f : 0.58f)
                    : ((aiPos.x >= 0.0f) ? -0.48f : 0.48f);
                const float targetZ = highBall ? -0.96f : -0.78f;
                const float minFlightT = highBall ? 0.115f : 0.150f;
                const Vec3 target{aimX, settings.tableHeight + kBallRadius, targetZ};
                // prep0: posiciona longe atras da bola (vel=0) para evitar colisao no teleporte
                PlaceRightPaddle(in, bPos + Vec3{0.0f, 0.0f, 0.28f}, {});
                gl.Update(in, settings, false, scene, match, out);

                if (scene.ballStage.active && match.lastHitter == MatchSide::Ai) {
                    const Vec3 bPos1 = scene.tableTransform.StageToTable(scene.ballStage.pos);
                    const Vec3 bVel1 = scene.tableTransform.StageToTableDir(scene.ballStage.vel);
                    const Vec3 bSpin1 = scene.tableTransform.StageToTableDir(scene.ballStage.spinRadPerSec);
                    const float dt1 = 1.0f / 90.0f;
                    const Vec3 estPos2 = bPos1 + bVel1 * (0.5f * dt1) + Vec3{0.0f, -0.5f * kGravity * (0.5f * dt1) * (0.5f * dt1), 0.0f};
                    const Vec3 estVel2 = bVel1 + Vec3{0.0f, -kGravity * (0.5f * dt1), 0.0f};
                    const PlannedShot shot = ComputeOrientedShot(estPos2, estVel2, bSpin1, target, minFlightT, settings.tableHeight, true);

                    FrameInput prep1 = MakeIdleFrameInput();
                    PlaceRightPaddle(prep1, bPos1 - shot.normal * 0.14f, shot.vel, shot.rot);
                    gl.Update(prep1, settings, false, scene, match, out);

                    if (scene.ballStage.active && match.lastHitter == MatchSide::Ai) {
                        const Vec3 bPos2 = scene.tableTransform.StageToTable(scene.ballStage.pos);
                        FrameInput hitIn = MakeIdleFrameInput();
                        PlaceRightPaddle(hitIn, bPos2 + shot.normal * 0.10f, shot.vel, shot.rot);
                        gl.Update(hitIn, settings, false, scene, match, out);
                    }
                }
            } else {
                gl.Update(in, settings, false, scene, match, out);
            }
        } else {
            gl.Update(in, settings, false, scene, match, out);
        }

        const bool playerScored = (match.playerScore > startP) || (match.playerSets > startPSets);
        const bool aiScored = (match.aiScore > startA) || (match.aiSets > startASets);
        if (playerScored || aiScored || match.phase == RallyPhase::MatchOver) {
            if (desiredWinner == MatchSide::Player) {
                return playerScored;
            }
            return aiScored;
        }
    }
    return false;
}

// ============================================================================
// 3. Testes de GameLogic (ITTF, LET, Deuce, Sets, Training, Endless, Recenter, SpeedLines)
// ============================================================================
void TestGameLogic(TestContext& ctx) {
    ctx.currentSuite = "GameLogic";

    // 3.1 RecenterTable
    {
        GameSettings s{};
        GameLogic gl;
        gl.Initialize(s);

        const Vec3 hmdPos{1.2f, 1.65f, -0.4f};
        // Olhando para +X: girar {0,0,-1} por -90 graus em Y resulta em {+1, 0, 0}
        const Quat hmdRot = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, -kPi * 0.5f);
        gl.RecenterTable(hmdPos, hmdRot, s.tableHeight);

        SceneRenderState scene{};
        MatchState match{};
        GameStepOutput out{};
        gl.Update(MakeIdleFrameInput(), s, true, scene, match, out);

        EXPECT_NEAR(ctx, scene.tableTransform.floorOriginStage.x, 1.2f + 1.72f, 1e-3f);
        EXPECT_NEAR(ctx, scene.tableTransform.floorOriginStage.y, 0.0f, 1e-4f);
        EXPECT_NEAR(ctx, scene.tableTransform.floorOriginStage.z, -0.4f, 1e-3f);
        EXPECT_NEAR(ctx, scene.tableTransform.yawRad, -kPi * 0.5f, 1e-3f);
    }

    // 3.2 LET oficial ITTF no saque (bola toca rede em ServeCrossNet e quica na mesa oposta)
    {
        GameSettings s{};
        s.gameMode = GameMode::Match;
        GameLogic gl;
        gl.Initialize(s);

        SceneRenderState scene{};
        MatchState match{};
        GameStepOutput out{};

        bool sawLetCue = false;
        bool sawLetBanner = false;
        for (int attempt = 0; attempt < 20 && !sawLetCue; ++attempt) {
            gl.ResetMatch(s);
            FrameInput tIn = MakeIdleFrameInput();
            // Solta a bola baixo para o apice ficar em ~tableH + 0.17m
            tIn.hands[0].gripPos = {0.0f, s.tableHeight - 0.13f, 1.15f - 1.72f};
            PlaceRightPaddle(tIn, {0.0f, s.tableHeight + 0.35f, 1.85f}, {});
            tIn.hands[0].triggerJustReleased = true;
            gl.Update(tIn, s, false, scene, match, out);

            for (int f = 0; f < 30 && match.phase == RallyPhase::ServeToss; ++f) {
                const Vec3 bVel = scene.tableTransform.StageToTableDir(scene.ballStage.vel);
                if (bVel.y <= 0.25f) break;
                FrameInput waitIn = MakeIdleFrameInput();
                PlaceRightPaddle(waitIn, {0.0f, s.tableHeight + 0.35f, 1.85f}, {});
                gl.Update(waitIn, s, false, scene, match, out);
            }

            if (match.phase == RallyPhase::ServeToss) {
                const Vec3 bPos = scene.tableTransform.StageToTable(scene.ballStage.pos);
                const Vec3 bVel = scene.tableTransform.StageToTableDir(scene.ballStage.vel);
                const float bounceZ = 0.62f;
                const float flightT = 0.088f + 0.0012f * static_cast<float>(attempt);
                const Vec3 bSpin = scene.tableTransform.StageToTableDir(scene.ballStage.spinRadPerSec);
                const PlannedShot shot = ComputeOrientedShot(bPos, bVel, bSpin, {0.0f, s.tableHeight + kBallRadius, bounceZ}, flightT, s.tableHeight);

                FrameInput prepIn = MakeIdleFrameInput();
                PlaceRightPaddle(prepIn, bPos - shot.normal * 0.12f, shot.vel, shot.rot);
                gl.Update(prepIn, s, false, scene, match, out);

                for (int f = 0; f < 3 && match.phase == RallyPhase::ServeToss; ++f) {
                    FrameInput hitIn = MakeIdleFrameInput();
                    const Vec3 bPos2 = scene.tableTransform.StageToTable(scene.ballStage.pos);
                    PlaceRightPaddle(hitIn, bPos2 + shot.normal * 0.06f, shot.vel, shot.rot);
                    gl.Update(hitIn, s, false, scene, match, out);
                }
            }

            for (int f = 0; f < 160; ++f) {
                FrameInput idle = MakeIdleFrameInput();
                PlaceRightPaddle(idle, {0.0f, s.tableHeight + 0.35f, 1.85f}, {});
                gl.Update(idle, s, false, scene, match, out);
                for (uint32_t c = 0; c < out.audioTriggerCount; ++c) {
                    if (out.audioTriggers[c].cue == AudioCueType::ServeLet) {
                        sawLetCue = true;
                    }
                }
                if (std::strstr(match.statusBanner, "LET") != nullptr) {
                    sawLetBanner = true;
                }
                if (sawLetCue) break;
            }
        }
        EXPECT_TRUE(ctx, sawLetCue);
        EXPECT_TRUE(ctx, sawLetBanner);
        EXPECT_TRUE(ctx, match.playerScore == 0 && match.aiScore == 0);
        EXPECT_TRUE(ctx, match.phase == RallyPhase::WaitingForServe);
    }

    // 3.3 Regras ITTF: alternancia de saque 2-a-2, Deuce 10-10 alternando 1-a-1, Sets e MatchOver
    {
        GameSettings s{};
        s.gameMode = GameMode::Match;
        s.setsToWin = 2; // Melhor de 3
        s.autoHighlightReplay = false; // Teste sintetico de 35 pontos sem aguardar replay slow-mo
        GameLogic gl;
        gl.Initialize(s);

        SceneRenderState scene{};
        MatchState match{};
        GameStepOutput out{};

        // Verifica alternancia de saque antes de 10-10 (usando pontos da AI pois sao rapidos e 100% deterministicos,
        // ou alternando com Player). Primeiro 10 pontos da AI para chegar a 0-10 e testar alternancia 2-a-2:
        std::vector<MatchSide> observedServers;
        for (int pt = 0; pt < 10; ++pt) {
            for (int f = 0; f < 220 && match.phase == RallyPhase::PointOver; ++f) {
                gl.Update(MakeIdleFrameInput(), s, false, scene, match, out);
            }
            observedServers.push_back(match.server);
            const bool ok = PlaySyntheticPoint(gl, s, MatchSide::Ai, scene, match, out);
            EXPECT_TRUE(ctx, ok);
        }
        // Pontos totais 0..9: P, P, A, A, P, P, A, A, P, P
        EXPECT_TRUE(ctx, observedServers.size() == 10);
        EXPECT_TRUE(ctx, observedServers[0] == MatchSide::Player);
        EXPECT_TRUE(ctx, observedServers[1] == MatchSide::Player);
        EXPECT_TRUE(ctx, observedServers[2] == MatchSide::Ai);
        EXPECT_TRUE(ctx, observedServers[3] == MatchSide::Ai);
        EXPECT_TRUE(ctx, observedServers[4] == MatchSide::Player);
        EXPECT_TRUE(ctx, observedServers[5] == MatchSide::Player);
        EXPECT_TRUE(ctx, observedServers[6] == MatchSide::Ai);
        EXPECT_TRUE(ctx, observedServers[7] == MatchSide::Ai);
        EXPECT_TRUE(ctx, observedServers[8] == MatchSide::Player);
        EXPECT_TRUE(ctx, observedServers[9] == MatchSide::Player);
        EXPECT_TRUE(ctx, match.aiScore == 10 && match.playerScore == 0);

        // Agora Player marca 10 pontos seguidos para chegar ao Deuce 10-10
        for (int pt = 0; pt < 10; ++pt) {
            const bool ok = PlaySyntheticPoint(gl, s, MatchSide::Player, scene, match, out);
            EXPECT_TRUE(ctx, ok);
        }
        EXPECT_TRUE(ctx, match.playerScore == 10 && match.aiScore == 10);
        EXPECT_TRUE(ctx, match.playerSets == 0 && match.aiSets == 0);

        // Em 10-10, alterna saque a cada 1 ponto: total=20 -> Player, total=21 -> Ai
        for (int f = 0; f < 220 && match.phase == RallyPhase::PointOver; ++f) {
            gl.Update(MakeIdleFrameInput(), s, false, scene, match, out);
        }
        EXPECT_TRUE(ctx, match.server == MatchSide::Player);

        // 11-10 (nao ganha o set ainda porque diff < 2!)
        EXPECT_TRUE(ctx, PlaySyntheticPoint(gl, s, MatchSide::Ai, scene, match, out));
        EXPECT_TRUE(ctx, match.playerScore == 10 && match.aiScore == 11);
        EXPECT_TRUE(ctx, match.aiSets == 0);
        for (int f = 0; f < 220 && match.phase == RallyPhase::PointOver; ++f) {
            gl.Update(MakeIdleFrameInput(), s, false, scene, match, out);
        }
        EXPECT_TRUE(ctx, match.server == MatchSide::Ai);

        // 12-10 -> AI vence o 1o set!
        EXPECT_TRUE(ctx, PlaySyntheticPoint(gl, s, MatchSide::Ai, scene, match, out));
        EXPECT_TRUE(ctx, match.aiSets == 1 && match.playerSets == 0);
        EXPECT_TRUE(ctx, match.playerScore == 0 && match.aiScore == 0);
        // Set 2 comeca com AI sacando (alternou do set 1)
        EXPECT_TRUE(ctx, match.server == MatchSide::Ai);

        // AI vence mais 11 pontos para ganhar o 2o set e a partida (setsToWin = 2)
        for (int pt = 0; pt < 11; ++pt) {
            EXPECT_TRUE(ctx, PlaySyntheticPoint(gl, s, MatchSide::Ai, scene, match, out));
        }
        EXPECT_TRUE(ctx, match.aiSets == 2);
        EXPECT_TRUE(ctx, match.phase == RallyPhase::MatchOver);

        // Tambem verifica MatchVictory quando Player vence (setsToWin=1 para teste rapido)
        GameSettings sBo1 = s;
        sBo1.setsToWin = 1;
        gl.ResetMatch(sBo1);
        gl.Update(MakeIdleFrameInput(), sBo1, true, scene, match, out);
        bool sawVictoryCue = false;
        for (int pt = 0; pt < 11; ++pt) {
            EXPECT_TRUE(ctx, PlaySyntheticPoint(gl, sBo1, MatchSide::Player, scene, match, out));
            for (uint32_t c = 0; c < out.audioTriggerCount; ++c) {
                if (out.audioTriggers[c].cue == AudioCueType::MatchVictory) {
                    sawVictoryCue = true;
                }
            }
        }
        EXPECT_TRUE(ctx, match.playerSets == 1);
        EXPECT_TRUE(ctx, match.phase == RallyPhase::MatchOver);
        EXPECT_TRUE(ctx, sawVictoryCue);
    }

    // 3.4 TrainingMachine e contagem de hits/attempts
    {
        GameSettings s{};
        s.gameMode = GameMode::TrainingMachine;
        s.machineFeed = BallFeedType::FastDrive;
        s.machineIntervalSec = 0.7f;
        GameLogic gl;
        gl.Initialize(s);

        SceneRenderState scene{};
        MatchState match{};
        GameStepOutput out{};

        bool ballLaunched = false;
        bool playerHitBall = false;
        for (int f = 0; f < 180; ++f) {
            FrameInput in = MakeIdleFrameInput();
            if (scene.ballStage.active) {
                const Vec3 bTable = scene.tableTransform.StageToTable(scene.ballStage.pos);
                if (bTable.z > 0.75f && bTable.z < 1.35f && !playerHitBall) {
                    PlaceRightPaddle(in, bTable + Vec3{0.0f, 0.0f, 0.006f}, {0.0f, 1.0f, -10.0f});
                }
            }
            gl.Update(in, s, false, scene, match, out);
            if (match.trainingAttempts >= 1) ballLaunched = true;
            if (match.trainingHits >= 1) playerHitBall = true;
            if (ballLaunched && playerHitBall) break;
        }
        EXPECT_TRUE(ctx, ballLaunched);
        EXPECT_TRUE(ctx, playerHitBall);
        EXPECT_TRUE(ctx, match.bestRally >= 1);
        EXPECT_TRUE(ctx, match.playerScore == 0 && match.aiScore == 0);
    }

    // 3.5 EndlessRally: placar livre (sem sets); toss que cai sem saque nao vale ponto
    {
        GameSettings s{};
        s.gameMode = GameMode::EndlessRally;
        GameLogic gl;
        gl.Initialize(s);

        SceneRenderState scene{};
        MatchState match{};
        GameStepOutput out{};

        FrameInput tossIn = MakeIdleFrameInput();
        tossIn.hands[0].gripPos = {0.0f, 1.05f, -0.52f};
        tossIn.hands[0].triggerJustReleased = true;
        gl.Update(tossIn, s, false, scene, match, out);

        // Bola cai no chao sem rebater
        for (int f = 0; f < 180; ++f) {
            FrameInput idle = MakeIdleFrameInput();
            PlaceRightPaddle(idle, {2.5f, 1.2f, 2.5f}, {});
            gl.Update(idle, s, false, scene, match, out);
        }
        EXPECT_TRUE(ctx, match.playerScore == 0 && match.aiScore == 0); // toss que cai sem saque nao e ponto
        EXPECT_TRUE(ctx, match.playerSets == 0 && match.aiSets == 0);
        EXPECT_TRUE(ctx, match.phase == RallyPhase::WaitingForServe);
    }

    // 3.6 Geracao de speedLinesIntensity em smash (>= 65 km/h -> > 0, ~120 km/h -> 1.0)
    {
        GameSettings s{};
        s.gameMode = GameMode::EndlessRally;
        s.animeSpeedLines = true;
        GameLogic gl;
        gl.Initialize(s);

        SceneRenderState scene{};
        MatchState match{};
        GameStepOutput out{};

        FrameInput tossIn = MakeIdleFrameInput();
        tossIn.hands[0].gripPos = {0.0f, 1.05f, -0.52f};
        tossIn.hands[0].triggerJustReleased = true;
        gl.Update(tossIn, s, false, scene, match, out);

        // Smash extremo de ~120 km/h (vel raquete ~ 19 m/s gera bola ~ 34 m/s = 122 km/h)
        {
            FrameInput prepIn = MakeIdleFrameInput();
            const Vec3 bTab0 = scene.tableTransform.StageToTable(scene.ballStage.pos);
            PlaceRightPaddle(prepIn, bTab0 + Vec3{0.0f, 0.0f, 0.09f}, {0.0f, 0.5f, -19.0f});
            gl.Update(prepIn, s, false, scene, match, out);
        }
        float peakSpeedLines = 0.0f;
        for (int f = 0; f < 10; ++f) {
            FrameInput smashIn = MakeIdleFrameInput();
            const Vec3 bTab = scene.tableTransform.StageToTable(scene.ballStage.pos);
            PlaceRightPaddle(smashIn, bTab + Vec3{0.0f, 0.0f, -0.05f}, {0.0f, 0.5f, -19.0f});
            gl.Update(smashIn, s, false, scene, match, out);
            peakSpeedLines = std::max(peakSpeedLines, scene.speedLinesIntensity);
        }
        EXPECT_TRUE(ctx, peakSpeedLines > 0.7f);

        // Quando animeSpeedLines = false, deve sair zerado na renderizacao
        s.animeSpeedLines = false;
        gl.Update(MakeIdleFrameInput(), s, false, scene, match, out);
        EXPECT_NEAR(ctx, scene.speedLinesIntensity, 0.0f, 1e-6f);
    }
}

// ============================================================================
// 4. Testes de SettingsStore (Sanitize NaN/Inf/Ranges/Enums + Save/Load Atomico)
// ============================================================================
void TestMatchEventLog(TestContext& ctx) {
    ctx.currentSuite = "MatchEventLog";
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "hpp_eventlog_test";
    fs::create_directories(dir);
    MatchEventLog log;
    EXPECT_FALSE(ctx, log.Open(nullptr, 0, 0, "x", "v"));
    EXPECT_TRUE(ctx, log.Open(dir.string().c_str(), 1000, 3600, "20261217-120000", "hpp"));
    MatchState m{};
    m.mode = GameMode::EndlessRally;
    log.Observe(m, false, 1000);           // estado inicial
    log.Observe(m, false, 1011);           // nada mudou: nada gravado
    m.myShotSerial = 1;
    m.myLastShotKmh = 98.4f;
    m.myLastShotRpm = 2400.0f;
    m.myLastSpinClass = SpinClass::Topspin;
    std::snprintf(m.statusBanner, sizeof(m.statusBanner), "SAY \"HI\"");
    log.Observe(m, false, 1500);
    m.playerScore = 1;
    log.Observe(m, true, 2000);
    const std::string path = log.Path();
    log.Close();
    std::FILE* f = std::fopen(path.c_str(), "r");
    EXPECT_TRUE(ctx, f != nullptr);
    std::string all;
    if (f) {
        char buf[512];
        while (std::fgets(buf, sizeof(buf), f)) all += buf;
        std::fclose(f);
    }
    size_t lines = 0;
    for (char c : all) lines += (c == '\n') ? 1u : 0u;
    // session + state inicial + shot + banner + state(placar) + pause
    EXPECT_TRUE(ctx, lines == 6u);
    EXPECT_TRUE(ctx, all.find("\"ev\":\"session\",\"tz\":3600") != std::string::npos);
    EXPECT_TRUE(ctx, all.find("\"ev\":\"shot\",\"kmh\":98.4,\"rpm\":2400,\"spin\":\"TOPSPIN\"") != std::string::npos);
    EXPECT_TRUE(ctx, all.find("\"text\":\"SAY \\\"HI\\\"\"") != std::string::npos); // aspas escapadas
    EXPECT_TRUE(ctx, all.find("\"mode\":\"RALLY\",\"ps\":1,\"as\":0") != std::string::npos);
    EXPECT_TRUE(ctx, all.find("\"ev\":\"pause\",\"on\":1") != std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

void TestSettingsStore(TestContext& ctx) {
    ctx.currentSuite = "SettingsStore";
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();

    // 4.1 Sanitize contra NaN, +/-Inf, out-of-range e enums invalidos
    {
        GameSettings raw{};
        raw.refreshRateHz = nanVal;
        raw.resolutionScale = infVal;
        raw.msaaSamples = 99;
        raw.foveation = static_cast<FoveationMode>(250);
        raw.cpuLevel = static_cast<PerfLevel>(99);
        raw.gpuLevel = static_cast<PerfLevel>(42);
        raw.colorSpace = static_cast<ColorSpaceMode>(88);
        raw.visualPreset = static_cast<VisualPreset>(77);
        raw.tableHeight = -infVal;
        raw.spinMultiplier = nanVal;
        raw.airDragScale = 999.0f;
        raw.dominantHand = static_cast<Hand>(10);
        raw.gripStyle = static_cast<GripStyle>(10);
        raw.rubberType = static_cast<RubberType>(10);
        raw.gripPitchOffsetDeg = -100.0f;
        raw.masterVolume = nanVal;
        raw.sfxVolume = 5.0f;
        raw.gameMode = static_cast<GameMode>(9);
        raw.opponent = static_cast<OpponentId>(9);
        raw.machineFeed = static_cast<BallFeedType>(9);
        raw.machineIntervalSec = -2.0f;
        raw.setsToWin = 99;

        const GameSettings san = SettingsStore::Sanitize(raw);
        const GameSettings def{};

        EXPECT_NEAR(ctx, san.refreshRateHz, def.refreshRateHz, 1e-5f);
        EXPECT_NEAR(ctx, san.resolutionScale, def.resolutionScale, 1e-5f);
        EXPECT_TRUE(ctx, san.msaaSamples == 4);
        EXPECT_TRUE(ctx, san.foveation == def.foveation);
        EXPECT_TRUE(ctx, san.cpuLevel == def.cpuLevel);
        EXPECT_TRUE(ctx, san.gpuLevel == def.gpuLevel);
        EXPECT_TRUE(ctx, san.colorSpace == def.colorSpace);
        EXPECT_TRUE(ctx, san.visualPreset == def.visualPreset);
        EXPECT_NEAR(ctx, san.tableHeight, def.tableHeight, 1e-5f);
        EXPECT_NEAR(ctx, san.spinMultiplier, def.spinMultiplier, 1e-5f);
        EXPECT_NEAR(ctx, san.airDragScale, 1.2f, 1e-5f);
        EXPECT_TRUE(ctx, san.dominantHand == def.dominantHand);
        EXPECT_TRUE(ctx, san.gripStyle == def.gripStyle);
        EXPECT_TRUE(ctx, san.rubberType == def.rubberType);
        EXPECT_NEAR(ctx, san.gripPitchOffsetDeg, -45.0f, 1e-5f);
        EXPECT_NEAR(ctx, san.masterVolume, def.masterVolume, 1e-5f);
        EXPECT_NEAR(ctx, san.sfxVolume, 1.0f, 1e-5f);
        EXPECT_TRUE(ctx, san.gameMode == def.gameMode);
        EXPECT_TRUE(ctx, san.opponent == def.opponent);
        EXPECT_TRUE(ctx, san.machineFeed == def.machineFeed);
        EXPECT_NEAR(ctx, san.machineIntervalSec, 0.7f, 1e-5f);
        EXPECT_TRUE(ctx, san.setsToWin == 3);

        // Snap de refresh rate e msaa
        GameSettings r2{};
        r2.refreshRateHz = 81.5f;
        r2.msaaSamples = 0;
        r2.setsToWin = 0;
        const GameSettings s2 = SettingsStore::Sanitize(r2);
        EXPECT_NEAR(ctx, s2.refreshRateHz, 80.0f, 1e-5f);
        EXPECT_TRUE(ctx, s2.msaaSamples == 1);
        EXPECT_TRUE(ctx, s2.setsToWin == 1);
    }

    // 4.2 Save/Load roundtrip atomico em diretorio temporario isolado + inputs malformados
    {
        TempDirGuard tmp("hpp_qa_settings_test");
        const std::string dir = tmp.Str();

        GameSettings in{};
        in.refreshRateHz = 120.0f;
        in.resolutionScale = 1.2f;
        in.msaaSamples = 2;
        in.foveation = FoveationMode::Dynamic;
        in.cpuLevel = PerfLevel::Boost;
        in.gpuLevel = PerfLevel::SustainedLow;
        in.colorSpace = ColorSpaceMode::Rec709;
        in.visualPreset = VisualPreset::MangaBW;
        in.animeOutlines = false;
        in.animeSpeedLines = false;
        in.animeBallTrail = false;
        in.tableHeight = 0.82f;
        in.spinMultiplier = 1.15f;
        in.airDragScale = 0.90f;
        in.oneControllerMode = true;
        in.dominantHand = Hand::Left;
        in.gripStyle = GripStyle::Penhold;
        in.rubberType = RubberType::SpinMaster;
        in.gripPitchOffsetDeg = 12.0f;
        in.masterVolume = 0.45f;
        in.sfxVolume = 0.60f;
        in.muteAudio = true;
        in.hapticsEnabled = false;
        in.gameMode = GameMode::TrainingMachine;
        in.opponent = OpponentId::Dragon;
        in.machineFeed = BallFeedType::SidespinServe;
        in.machineIntervalSec = 2.4f;
        in.setsToWin = 3;

        EXPECT_TRUE(ctx, SettingsStore::Save(dir.c_str(), in));
        // Nao deve restar arquivo .tmp apos rename atomico
        EXPECT_FALSE(ctx, std::filesystem::exists(tmp.Path() / "hero_ping_pong_v1.cfg.tmp"));
        EXPECT_TRUE(ctx, std::filesystem::exists(tmp.Path() / "hero_ping_pong_v1.cfg"));

        GameSettings out{};
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), out));
        EXPECT_NEAR(ctx, out.refreshRateHz, 120.0f, 1e-4f);
        EXPECT_NEAR(ctx, out.resolutionScale, 1.2f, 1e-3f);
        EXPECT_TRUE(ctx, out.msaaSamples == 2);
        EXPECT_TRUE(ctx, out.foveation == FoveationMode::Dynamic);
        EXPECT_TRUE(ctx, out.cpuLevel == PerfLevel::Boost);
        EXPECT_TRUE(ctx, out.gpuLevel == PerfLevel::SustainedLow);
        EXPECT_TRUE(ctx, out.colorSpace == ColorSpaceMode::Rec709);
        EXPECT_TRUE(ctx, out.visualPreset == VisualPreset::MangaBW);
        EXPECT_FALSE(ctx, out.animeOutlines);
        EXPECT_FALSE(ctx, out.animeSpeedLines);
        EXPECT_FALSE(ctx, out.animeBallTrail);
        EXPECT_NEAR(ctx, out.tableHeight, 0.82f, 1e-3f);
        EXPECT_NEAR(ctx, out.spinMultiplier, 1.15f, 1e-3f);
        EXPECT_NEAR(ctx, out.airDragScale, 0.90f, 1e-3f);
        EXPECT_TRUE(ctx, out.oneControllerMode);
        EXPECT_TRUE(ctx, out.dominantHand == Hand::Left);
        EXPECT_TRUE(ctx, out.gripStyle == GripStyle::Penhold);
        EXPECT_TRUE(ctx, out.rubberType == RubberType::SpinMaster);
        EXPECT_NEAR(ctx, out.gripPitchOffsetDeg, 12.0f, 1e-2f);
        EXPECT_NEAR(ctx, out.masterVolume, 0.45f, 1e-3f);
        EXPECT_NEAR(ctx, out.sfxVolume, 0.60f, 1e-3f);
        EXPECT_TRUE(ctx, out.muteAudio);
        EXPECT_FALSE(ctx, out.hapticsEnabled);
        EXPECT_TRUE(ctx, out.gameMode == GameMode::TrainingMachine);
        EXPECT_TRUE(ctx, out.opponent == OpponentId::Dragon);
        EXPECT_TRUE(ctx, out.machineFeed == BallFeedType::SidespinServe);
        EXPECT_NEAR(ctx, out.machineIntervalSec, 2.4f, 1e-3f);
        EXPECT_TRUE(ctx, out.setsToWin == 3);

        // Falhas de I/O: nullptr, vazio, diretorio inexistente
        GameSettings dummy{};
        EXPECT_FALSE(ctx, SettingsStore::Save(nullptr, in));
        EXPECT_FALSE(ctx, SettingsStore::Save("", in));
        EXPECT_FALSE(ctx, SettingsStore::Load(nullptr, dummy));
        EXPECT_FALSE(ctx, SettingsStore::Load("", dummy));
        EXPECT_FALSE(ctx, SettingsStore::Load((dir + "/nao_existe_12345").c_str(), dummy));
        EXPECT_FALSE(ctx, SettingsStore::Save((dir + "/nao_existe_12345").c_str(), in));

        // Arquivo com linhas malformadas, NaN, linha gigante (>256B), enum invalido
        const std::string cfgPath = (tmp.Path() / "hero_ping_pong_v1.cfg").string();
        FILE* f = std::fopen(cfgPath.c_str(), "wb");
        EXPECT_TRUE(ctx, f != nullptr);
        if (f != nullptr) {
            std::string longGarbage(350, 'A');
            std::fprintf(f,
                         "# Comentario\n"
                         "linha_sem_igual\n"
                         "=valor_sem_chave\n"
                         "refreshRateHz=nan\n"
                         "tableHeight=inf\n"
                         "opponent=999\n"
                         "setsToWin=-5\n"
                         "longKey=%s\n"
                         "masterVolume=0.33\n",
                         longGarbage.c_str());
            std::fclose(f);
        }
        GameSettings malOut{};
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), malOut));
        EXPECT_TRUE(ctx, std::isfinite(malOut.refreshRateHz));
        EXPECT_TRUE(ctx, malOut.tableHeight >= 0.65f && malOut.tableHeight <= 0.90f);
        EXPECT_TRUE(ctx, malOut.opponent == OpponentId::Smile);
        EXPECT_TRUE(ctx, malOut.setsToWin >= 1 && malOut.setsToWin <= 3);
        EXPECT_NEAR(ctx, malOut.masterVolume, 0.33f, 1e-3f);
    }
}

// ============================================================================
// 5. Testes de BitmapFont & VrUi (Atlas 256x128, UVs, 4 Abas <= 512 Quads, Laser/Trigger)
// ============================================================================
void ValidateUiRenderList(TestContext& ctx, const UiRenderList& list) {
    EXPECT_TRUE(ctx, list.quadCount > 0);
    EXPECT_TRUE(ctx, list.quadCount <= kMaxUiQuads);
    EXPECT_TRUE(ctx, list.lineCount <= kMaxUiLines);

    for (uint32_t i = 0; i < list.quadCount; ++i) {
        const UiQuad& q = list.quads[i];
        EXPECT_TRUE(ctx, IsFiniteVec3(q.centerStage));
        EXPECT_TRUE(ctx, IsFiniteQuat(q.rotStage));
        EXPECT_TRUE(ctx, IsFiniteVec2(q.sizeMeters));
        EXPECT_TRUE(ctx, q.sizeMeters.x > 0.0f && q.sizeMeters.y > 0.0f);
        EXPECT_TRUE(ctx, IsFiniteVec4(q.color));
        EXPECT_TRUE(ctx, IsFiniteVec2(q.uvMin) && IsFiniteVec2(q.uvMax));
        EXPECT_TRUE(ctx, q.uvMin.x >= 0.0f && q.uvMax.x <= 1.0f && q.uvMin.x < q.uvMax.x);
        EXPECT_TRUE(ctx, q.uvMin.y >= 0.0f && q.uvMax.y <= 1.0f && q.uvMin.y < q.uvMax.y);
    }
    for (uint32_t i = 0; i < list.lineCount; ++i) {
        const UiLine& l = list.lines[i];
        EXPECT_TRUE(ctx, IsFiniteVec3(l.startStage) && IsFiniteVec3(l.endStage));
        EXPECT_TRUE(ctx, IsFiniteVec4(l.color));
        EXPECT_TRUE(ctx, std::isfinite(l.radiusMeters) && l.radiusMeters > 0.0f);
    }
}

// Calcula `aimPos` e `aimRot` para o raio do controle direito intersectar o ponto local (lx, ly)
// do painel ancorado quando HMD = {0, 1.60, 0.30}, Identity (panelCenter = {0, 1.48, -1.05},
// panelRot = Rx(-0.19)).
void AimRightLaserAtPanelLocal(FrameInput& in, float lx, float ly, bool pressTrigger) {
    const Vec3 panelCenter{0.0f, 1.48f, -1.05f};
    const Quat panelRot = Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, -0.19f).Normalized();
    const Vec3 rightAxis = panelRot.RotateVec({1.0f, 0.0f, 0.0f});
    const Vec3 upAxis = panelRot.RotateVec({0.0f, 1.0f, 0.0f});
    const Vec3 targetStage = panelCenter + rightAxis * lx + upAxis * ly;

    const Vec3 aimPos{0.15f, 1.25f, 0.0f};
    const Vec3 dir = Normalized(targetStage - aimPos, {0.0f, 0.0f, -1.0f});
    // Construir Quat cujo -Z local aponta para `dir`:
    // Forward local = {0,0,-1} -> Z local = -dir
    const Vec3 zAxis = -dir;
    const Vec3 xAxis = Normalized(Cross({0.0f, 1.0f, 0.0f}, zAxis), {1.0f, 0.0f, 0.0f});
    const Vec3 yAxis = Normalized(Cross(zAxis, xAxis), {0.0f, 1.0f, 0.0f});
    // Rodrigues/matriz -> Quat via eixo-angulo ou trace
    const float trace = xAxis.x + yAxis.y + zAxis.z;
    Quat q{};
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(yAxis.z - zAxis.y) / s, (zAxis.x - xAxis.z) / s, (xAxis.y - yAxis.x) / s, 0.25f * s};
    } else if (xAxis.x > yAxis.y && xAxis.x > zAxis.z) {
        const float s = std::sqrt(1.0f + xAxis.x - yAxis.y - zAxis.z) * 2.0f;
        q = {0.25f * s, (yAxis.x + xAxis.y) / s, (zAxis.x + xAxis.z) / s, (yAxis.z - zAxis.y) / s};
    } else if (yAxis.y > zAxis.z) {
        const float s = std::sqrt(1.0f + yAxis.y - xAxis.x - zAxis.z) * 2.0f;
        q = {(yAxis.x + xAxis.y) / s, 0.25f * s, (zAxis.y + yAxis.z) / s, (zAxis.x - xAxis.z) / s};
    } else {
        const float s = std::sqrt(1.0f + zAxis.z - xAxis.x - yAxis.y) * 2.0f;
        q = {(zAxis.x + xAxis.z) / s, (zAxis.y + yAxis.z) / s, 0.25f * s, (xAxis.y - yAxis.x) / s};
    }
    in.hands[1].tracked = true;
    in.hands[1].aimPos = aimPos;
    in.hands[1].aimRot = q.Normalized();
    in.hands[1].triggerJustPressed = pressTrigger;
    in.hands[1].trigger = pressTrigger ? 1.0f : 0.0f;
}

void TestBitmapFontAndVrUi(TestContext& ctx) {
    ctx.currentSuite = "BitmapFont_VrUi";

    // 5.1 BitmapFont
    {
        BitmapFont font;
        const FontAtlasDesc& desc = font.GetAtlasDesc();
        EXPECT_TRUE(ctx, desc.width == 256);
        EXPECT_TRUE(ctx, desc.height == 128);
        EXPECT_TRUE(ctx, desc.rgbaPixels != nullptr);
        EXPECT_TRUE(ctx, desc.version >= 1);

        // Todos os glifos ASCII 32..127 e caracteres fora da faixa tem UVs validas
        for (int c = 0; c <= 255; ++c) {
            Vec2 uvMin{}, uvMax{};
            font.GetGlyphUv(static_cast<char>(c), uvMin, uvMax);
            EXPECT_TRUE(ctx, uvMin.x >= 0.0f && uvMax.x <= 1.0f && uvMin.x < uvMax.x);
            EXPECT_TRUE(ctx, uvMin.y >= 0.0f && uvMax.y <= 1.0f && uvMin.y < uvMax.y);
        }

        // Medicao de texto e copia segura
        EXPECT_NEAR(ctx, font.MeasureTextWidth(nullptr, 0.03f), 0.0f, 1e-6f);
        EXPECT_NEAR(ctx, font.MeasureTextWidth("", 0.03f), 0.0f, 1e-6f);
        EXPECT_NEAR(ctx, font.MeasureTextWidth("ABC", -0.01f), 0.0f, 1e-6f);
        const float w3 = font.MeasureTextWidth("ABC", 0.04f);
        const float w6 = font.MeasureTextWidth("ABCDEF", 0.04f);
        EXPECT_TRUE(ctx, w3 > 0.0f && w6 > w3);

        BitmapFont copyFont(font);
        EXPECT_TRUE(ctx, copyFont.GetAtlasDesc().rgbaPixels != desc.rgbaPixels);
        EXPECT_TRUE(ctx, copyFont.GetAtlasDesc().width == 256);
    }

    // 5.2 VrUi: todas as 4 abas dentro de kMaxUiQuads (512), hover/click e UiActions
    {
        VrUi ui;
        ui.Initialize();
        EXPECT_TRUE(ctx, ui.IsMenuOpen());

        XrCapabilities caps{};
        caps.supportedRefreshRates = {72.0f, 80.0f, 90.0f, 120.0f};
        caps.supportedRefreshRateCount = 4;
        caps.maxGlSamples = 4;

        TableTransform tbl{};
        MatchState match{};
        std::snprintf(match.statusBanner, sizeof(match.statusBanner), "VERY LONG STATUS BANNER 1234567890");
        match.lastShotKmh = 118.0f;
        match.lastShotRpm = 4250.0f;
        match.currentRally = 19;
        match.bestRally = 42;

        TelemetrySnapshot tel{};
        tel.fps = 90.0f;
        tel.frameTimeMs = 11.1f;
        tel.thermalWarning = true;

        GameSettings settings{};
        UiRenderList list{};
        UiActions actions{};

        // Aba 0 (PLAY): Hover em OPPONENT (kColR=0.245, kRow4[0]=0.128)
        FrameInput in = MakeIdleFrameInput();
        AimRightLaserAtPanelLocal(in, 0.245f, 0.128f, false);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list);
        EXPECT_TRUE(ctx, actions.emitHoverFeedback);

        // Clique em OPPONENT -> altera opponent + modeOrOpponentChanged + settingsDirtyToSave + emitClickFeedback
        AimRightLaserAtPanelLocal(in, 0.245f, 0.128f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list);
        EXPECT_FALSE(ctx, actions.emitHoverFeedback); // mesmo widget
        EXPECT_TRUE(ctx, actions.emitClickFeedback);
        EXPECT_TRUE(ctx, actions.modeOrOpponentChanged);
        EXPECT_TRUE(ctx, actions.settingsDirtyToSave);
        EXPECT_TRUE(ctx, settings.opponent == OpponentId::Peco);

        // Clique em RECENTER TABLE (kColL=-0.245, kRow4[3]=-0.112)
        AimRightLaserAtPanelLocal(in, -0.245f, -0.112f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, actions.recenterTableRequested);

        // Clique em RESET MATCH (kColR=0.245, kRow4[2]=-0.032)
        AimRightLaserAtPanelLocal(in, 0.245f, -0.032f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, actions.resetMatchRequested);

        // Aba 1 (QUEST PERF): x=-0.120, y=0.218
        AimRightLaserAtPanelLocal(in, -0.120f, 0.218f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list);

        // Clique em HZ (kColL=-0.245, kRow4[0]=0.128)
        AimRightLaserAtPanelLocal(in, -0.245f, 0.128f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, actions.refreshRateChanged);
        EXPECT_NEAR(ctx, settings.refreshRateHz, 120.0f, 1e-4f);

        // Clique em RES (kColR=0.245, kRow4[0]=0.128) -> swapchainRecreateRequested
        AimRightLaserAtPanelLocal(in, 0.245f, 0.128f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, actions.swapchainRecreateRequested);
        EXPECT_NEAR(ctx, settings.resolutionScale, 1.2f, 1e-3f);

        // Clique em FFR (kColR=0.245, kRow4[1]=0.048) -> foveationChanged
        AimRightLaserAtPanelLocal(in, 0.245f, 0.048f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, actions.foveationChanged);

        // Clique em CPU (kColL=-0.245, kRow4[2]=-0.032) -> perfLevelChanged
        AimRightLaserAtPanelLocal(in, -0.245f, -0.032f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, actions.perfLevelChanged);

        // Clique em COLOR (kColL=-0.245, kRow4[3]=-0.112) -> colorSpaceChanged
        AimRightLaserAtPanelLocal(in, -0.245f, -0.112f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, actions.colorSpaceChanged);

        // Aba 2 (VIS/AUDIO): x=0.120, y=0.218
        AimRightLaserAtPanelLocal(in, 0.120f, 0.218f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list);

        // Clique em STYLE PRESET (kColL=-0.245, kRow5[0]=0.132)
        AimRightLaserAtPanelLocal(in, -0.245f, 0.132f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, settings.visualPreset == VisualPreset::MangaBW);
        EXPECT_TRUE(ctx, actions.settingsDirtyToSave);

        // Aba 3 (PADDLE/PHY): x=0.360, y=0.218
        AimRightLaserAtPanelLocal(in, 0.360f, 0.218f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list);

        // Clique em RUBBER (kColL=-0.245, kRow6[1]=0.080)
        AimRightLaserAtPanelLocal(in, -0.245f, 0.080f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, settings.rubberType == RubberType::SpinMaster);

        // Clique em RESUME PLAY (x=0.0, kRow6[5]=-0.160) -> fecha menu
        AimRightLaserAtPanelLocal(in, 0.0f, -0.160f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        EXPECT_FALSE(ctx, ui.IsMenuOpen());
        ValidateUiRenderList(ctx, list);

        // Reabre menu via secondaryBtnJustPressed
        FrameInput toggleIn = MakeIdleFrameInput();
        toggleIn.hands[1].secondaryBtnJustPressed = true;
        ui.UpdateAndBuild(toggleIn, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, ui.IsMenuOpen());
        ValidateUiRenderList(ctx, list);
    }
}

// ============================================================================
// 6. Testes de Haptics (Envelopes Seguros & NaN-Safe)
// ============================================================================
void TestHaptics(TestContext& ctx) {
    ctx.currentSuite = "Haptics";
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();

    const auto checkPulse = [&](const HapticPulse& p, Hand expectedHand) {
        EXPECT_TRUE(ctx, p.hand == expectedHand);
        EXPECT_TRUE(ctx, std::isfinite(p.amplitude) && p.amplitude >= 0.10f && p.amplitude <= 1.0f);
        EXPECT_TRUE(ctx, std::isfinite(p.durationSec) && p.durationSec >= 0.010f && p.durationSec <= 0.050f);
        EXPECT_TRUE(ctx, std::isfinite(p.frequencyHz) && p.frequencyHz >= 120.0f && p.frequencyHz <= 320.0f);
    };

    const HapticPulse soft = Haptics::BuildPaddleHitPulse(Hand::Right, 1.0f, 100.0f);
    const HapticPulse smash = Haptics::BuildPaddleHitPulse(Hand::Right, 25.0f, 6000.0f);
    const HapticPulse huge = Haptics::BuildPaddleHitPulse(Hand::Left, 9999.0f, 99999.0f);
    const HapticPulse nanPulse = Haptics::BuildPaddleHitPulse(Hand::Left, nanVal, -infVal);
    const HapticPulse infPulse = Haptics::BuildPaddleHitPulse(Hand::Right, -infVal, infVal);

    checkPulse(soft, Hand::Right);
    checkPulse(smash, Hand::Right);
    checkPulse(huge, Hand::Left);
    checkPulse(nanPulse, Hand::Left);
    checkPulse(infPulse, Hand::Right);

    EXPECT_TRUE(ctx, smash.amplitude > soft.amplitude);
    EXPECT_TRUE(ctx, smash.durationSec > soft.durationSec);
    EXPECT_TRUE(ctx, smash.frequencyHz > soft.frequencyHz);

    checkPulse(Haptics::BuildUiHoverPulse(Hand::Left), Hand::Left);
    checkPulse(Haptics::BuildUiClickPulse(Hand::Right), Hand::Right);
    checkPulse(Haptics::BuildServeTossPulse(Hand::Left), Hand::Left);
}

// ============================================================================
// 7. QA Ops: Settings (campos novos v1.9.x, parsing tolerante, idempotencia)
// ============================================================================
bool WriteTextFile(const std::filesystem::path& p, const std::string& content) {
    FILE* f = std::fopen(p.string().c_str(), "wb");
    if (f == nullptr) return false;
    const size_t n = std::fwrite(content.data(), 1, content.size(), f);
    return (std::fclose(f) == 0) && n == content.size();
}

void TestSettingsStoreExtended(TestContext& ctx) {
    ctx.currentSuite = "SettingsStore_Ext";
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    const GameSettings def{};

    // 7.1 Sanitize dos campos adicionados apos v1.0 (replay, dual paddle, recordes, musica)
    {
        GameSettings raw{};
        raw.resolutionScale = 0.1f;
        raw.ballSpeedScale = 5.0f;
        raw.slowMoMode = 7;
        raw.gripYawOffsetDeg = 90.0f;
        raw.gripRollOffsetDeg = -infVal;
        raw.musicVolume = -1.0f;
        raw.botReturnStyle = static_cast<BotReturnStyle>(9);
        raw.bestTopSpeedKmh = 1000.0f;
        raw.bestRallyEver = 60000;
        raw.bestTargetWave = 5000;

        const GameSettings san = SettingsStore::Sanitize(raw);
        EXPECT_NEAR(ctx, san.resolutionScale, 0.8f, 1e-5f);
        EXPECT_NEAR(ctx, san.ballSpeedScale, 1.2f, 1e-5f);
        EXPECT_TRUE(ctx, san.slowMoMode == 2);
        EXPECT_NEAR(ctx, san.gripYawOffsetDeg, 45.0f, 1e-5f);
        EXPECT_NEAR(ctx, san.gripRollOffsetDeg, def.gripRollOffsetDeg, 1e-5f);
        EXPECT_NEAR(ctx, san.musicVolume, 0.0f, 1e-5f);
        EXPECT_TRUE(ctx, san.botReturnStyle == def.botReturnStyle);
        EXPECT_NEAR(ctx, san.bestTopSpeedKmh, 350.0f, 1e-3f);
        EXPECT_TRUE(ctx, san.bestRallyEver == 9999);
        EXPECT_TRUE(ctx, san.bestTargetWave == 999);

        GameSettings raw2{};
        raw2.bestTopSpeedKmh = nanVal;
        raw2.ballSpeedScale = 0.1f;
        const GameSettings san2 = SettingsStore::Sanitize(raw2);
        EXPECT_NEAR(ctx, san2.ballSpeedScale, 0.5f, 1e-5f);
        EXPECT_NEAR(ctx, san2.bestTopSpeedKmh, 0.0f, 1e-5f);

        GameSettings raw3{};
        raw3.ballSpeedScale = nanVal;
        const GameSettings san3 = SettingsStore::Sanitize(raw3);
        EXPECT_NEAR(ctx, san3.ballSpeedScale, def.ballSpeedScale, 1e-5f);

        // Defaults ja sao validos: Sanitize(default) nao altera nada relevante
        const GameSettings sd = SettingsStore::Sanitize(def);
        EXPECT_NEAR(ctx, sd.refreshRateHz, def.refreshRateHz, 1e-6f);
        EXPECT_NEAR(ctx, sd.ballSpeedScale, def.ballSpeedScale, 1e-6f);
        EXPECT_TRUE(ctx, sd.msaaSamples == def.msaaSamples);
        EXPECT_TRUE(ctx, sd.slowMoMode == def.slowMoMode);
        EXPECT_TRUE(ctx, sd.setsToWin == def.setsToWin);
        EXPECT_TRUE(ctx, sd.gameMode == def.gameMode);
    }

    // 7.2 Idempotencia: Sanitize(Sanitize(x)) == Sanitize(x)
    {
        GameSettings raw{};
        raw.refreshRateHz = 101.0f;
        raw.resolutionScale = 9.0f;
        raw.msaaSamples = 3;
        raw.tableHeight = 0.1f;
        raw.ballSpeedScale = -3.0f;
        raw.slowMoMode = 200;
        raw.machineIntervalSec = infVal;
        raw.setsToWin = 250;
        const GameSettings a = SettingsStore::Sanitize(raw);
        const GameSettings b = SettingsStore::Sanitize(a);
        EXPECT_NEAR(ctx, a.refreshRateHz, b.refreshRateHz, 0.0f);
        EXPECT_NEAR(ctx, a.resolutionScale, b.resolutionScale, 0.0f);
        EXPECT_TRUE(ctx, a.msaaSamples == b.msaaSamples);
        EXPECT_TRUE(ctx, a.msaaSamples == 4);
        EXPECT_NEAR(ctx, a.tableHeight, b.tableHeight, 0.0f);
        EXPECT_NEAR(ctx, a.ballSpeedScale, b.ballSpeedScale, 0.0f);
        EXPECT_TRUE(ctx, a.slowMoMode == b.slowMoMode);
        EXPECT_NEAR(ctx, a.machineIntervalSec, b.machineIntervalSec, 0.0f);
        EXPECT_TRUE(ctx, a.setsToWin == b.setsToWin);
    }

    TempDirGuard tmp("hpp_qa_settings_ext_test");
    const std::string dir = tmp.Str();
    const std::filesystem::path cfg = tmp.Path() / "hero_ping_pong_v1.cfg";

    // 7.3 Roundtrip dos campos novos (replay, dual paddle, hand tracking, recordes)
    {
        GameSettings in{};
        in.ballSpeedScale = 0.75f;
        in.slowMoMode = 2;
        in.autoHighlightReplay = false;
        in.showShotHud = false;
        in.infiniteHero = true;
        in.glassDropSpeed = 2;
        in.glassInfinite = true;
        in.dualPaddleMode = true;
        in.handTrackingEnabled = false;
        in.gripYawOffsetDeg = -12.5f;
        in.gripRollOffsetDeg = 30.0f;
        in.musicVolume = 0.2f;
        in.musicEnabled = false;
        in.botReturnStyle = BotReturnStyle::Mixed;
        in.gameMode = GameMode::SuperhotTime;
        in.opponent = OpponentId::Kong;
        in.bestTopSpeedKmh = 123.45f;
        in.bestRallyEver = 321;
        in.bestTargetWave = 17;

        EXPECT_TRUE(ctx, SettingsStore::Save(dir.c_str(), in));
        GameSettings out{};
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), out));
        EXPECT_NEAR(ctx, out.ballSpeedScale, 0.75f, 1e-2f);
        EXPECT_TRUE(ctx, out.slowMoMode == 2);
        EXPECT_FALSE(ctx, out.autoHighlightReplay);
        EXPECT_FALSE(ctx, out.showShotHud);
        EXPECT_TRUE(ctx, out.infiniteHero);
        EXPECT_TRUE(ctx, out.glassDropSpeed == 2);
        EXPECT_TRUE(ctx, out.glassInfinite);
        EXPECT_TRUE(ctx, out.dualPaddleMode);
        EXPECT_FALSE(ctx, out.handTrackingEnabled);
        EXPECT_NEAR(ctx, out.gripYawOffsetDeg, -12.5f, 1e-2f);
        EXPECT_NEAR(ctx, out.gripRollOffsetDeg, 30.0f, 1e-2f);
        EXPECT_NEAR(ctx, out.musicVolume, 0.2f, 1e-3f);
        EXPECT_FALSE(ctx, out.musicEnabled);
        EXPECT_TRUE(ctx, out.botReturnStyle == BotReturnStyle::Mixed);
        EXPECT_TRUE(ctx, out.gameMode == GameMode::SuperhotTime);
        EXPECT_TRUE(ctx, out.opponent == OpponentId::Kong);
        EXPECT_NEAR(ctx, out.bestTopSpeedKmh, 123.45f, 1e-2f);
        EXPECT_TRUE(ctx, out.bestRallyEver == 321);
        EXPECT_TRUE(ctx, out.bestTargetWave == 17);

        // Segundo Save sobrescreve o primeiro (rename atomico sobre arquivo existente)
        GameSettings in2 = in;
        in2.bestRallyEver = 400;
        in2.opponent = OpponentId::Peco;
        EXPECT_TRUE(ctx, SettingsStore::Save(dir.c_str(), in2));
        GameSettings out2{};
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), out2));
        EXPECT_TRUE(ctx, out2.bestRallyEver == 400);
        EXPECT_TRUE(ctx, out2.opponent == OpponentId::Peco);

        // Save sanitiza antes de gravar: NaN nunca chega ao disco
        GameSettings bad = in;
        bad.masterVolume = nanVal;
        bad.tableHeight = infVal;
        EXPECT_TRUE(ctx, SettingsStore::Save(dir.c_str(), bad));
        GameSettings out3{};
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), out3));
        EXPECT_NEAR(ctx, out3.masterVolume, def.masterVolume, 1e-3f);
        EXPECT_NEAR(ctx, out3.tableHeight, def.tableHeight, 1e-3f);
    }

    // 7.4 Parsing estrito/tolerante: espacos, CRLF, sufixos invalidos, bools nao canonicos
    {
        const std::string content =
            "  masterVolume  =  0.5  \r\n"
            "sfxVolume=0.5abc\r\n"
            "muteAudio=yes\n"
            "musicEnabled=FALSE\n"
            "hapticsEnabled=true\n"
            "msaaSamples=3\n"
            "unknownKey=1\n"
            "bestRallyEver=99999999\n"
            "; comentario estilo ini\n"
            "opponent=3\r\n"
            "setsToWin=2\n";
        EXPECT_TRUE(ctx, WriteTextFile(cfg, content));
        GameSettings out{};
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), out));
        EXPECT_NEAR(ctx, out.masterVolume, 0.5f, 1e-4f);
        EXPECT_NEAR(ctx, out.sfxVolume, def.sfxVolume, 1e-5f);  // "0.5abc" rejeitado
        EXPECT_FALSE(ctx, out.muteAudio);                        // "yes" rejeitado -> default
        EXPECT_FALSE(ctx, out.musicEnabled);
        EXPECT_TRUE(ctx, out.hapticsEnabled);
        EXPECT_TRUE(ctx, out.msaaSamples == 4);                  // 3 nao e valido -> snap 4
        EXPECT_TRUE(ctx, out.bestRallyEver == def.bestRallyEver); // fora de +/-1e6 rejeitado
        EXPECT_TRUE(ctx, out.opponent == OpponentId::Kong);
        EXPECT_TRUE(ctx, out.setsToWin == 2);
    }

    // 7.5 Arquivo vazio -> Load ok com defaults; falha de Load reseta saida para defaults
    {
        EXPECT_TRUE(ctx, WriteTextFile(cfg, ""));
        GameSettings out{};
        out.masterVolume = 0.01f;
        out.opponent = OpponentId::Dragon;
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), out));
        EXPECT_NEAR(ctx, out.masterVolume, def.masterVolume, 1e-5f);
        EXPECT_TRUE(ctx, out.opponent == def.opponent);

        GameSettings fail{};
        fail.masterVolume = nanVal;
        fail.setsToWin = 200;
        EXPECT_FALSE(ctx, SettingsStore::Load((dir + "/nao_existe_ops").c_str(), fail));
        EXPECT_NEAR(ctx, fail.masterVolume, def.masterVolume, 1e-5f);
        EXPECT_TRUE(ctx, fail.setsToWin == def.setsToWin);
    }

    // 7.6 Arquivo binario/lixo sem '\n' maior que o buffer: nao trava, retorna defaults sanitizados
    {
        std::string garbage(9000, '\x7f');
        EXPECT_TRUE(ctx, WriteTextFile(cfg, garbage));
        GameSettings out{};
        EXPECT_TRUE(ctx, SettingsStore::Load(dir.c_str(), out));
        EXPECT_NEAR(ctx, out.refreshRateHz, def.refreshRateHz, 1e-5f);
        EXPECT_TRUE(ctx, out.gameMode == def.gameMode);
    }
}

// ============================================================================
// 8. QA Ops: VrUi hit-test edge cases (fora do painel, maos sem tracking, menu fechado)
// ============================================================================
void TestVrUiEdgeCases(TestContext& ctx) {
    ctx.currentSuite = "VrUi_Edge";

    XrCapabilities caps{};
    caps.supportedRefreshRates = {72.0f, 80.0f, 90.0f, 120.0f};
    caps.supportedRefreshRateCount = 4;
    caps.maxGlSamples = 4;
    TableTransform tbl{};
    MatchState match{};
    TelemetrySnapshot tel{};

    auto noStateActions = [](const UiActions& a) {
        return !a.swapchainRecreateRequested && !a.refreshRateChanged && !a.foveationChanged &&
               !a.perfLevelChanged && !a.colorSpaceChanged && !a.settingsDirtyToSave &&
               !a.resetMatchRequested && !a.recenterTableRequested && !a.modeOrOpponentChanged &&
               !a.replayRequested && !a.emitClickFeedback;
    };

    // 8.1 Laser fora do painel com gatilho: nenhuma acao, settings intactos
    {
        VrUi ui;
        ui.Initialize();
        GameSettings settings{};
        UiRenderList list{};
        UiActions actions{};
        FrameInput in = MakeIdleFrameInput();
        AimRightLaserAtPanelLocal(in, 3.0f, 0.0f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list);
        EXPECT_TRUE(ctx, noStateActions(actions));
        EXPECT_FALSE(ctx, actions.emitHoverFeedback);
        EXPECT_TRUE(ctx, settings.opponent == OpponentId::Smile);
        EXPECT_TRUE(ctx, ui.IsMenuOpen());
    }

    // 8.2 Ambas as maos sem tracking, mesmo com gatilho: nenhum clique
    {
        VrUi ui;
        ui.Initialize();
        GameSettings settings{};
        UiRenderList list{};
        UiActions actions{};
        FrameInput in = MakeIdleFrameInput();
        AimRightLaserAtPanelLocal(in, 0.245f, 0.128f, true); // mira em OPPONENT...
        in.hands[0].tracked = false;
        in.hands[1].tracked = false;                         // ...mas sem tracking
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list);
        EXPECT_TRUE(ctx, noStateActions(actions));
        EXPECT_TRUE(ctx, settings.opponent == OpponentId::Smile);
    }

    // 8.3 Menu fechado: clique na posicao de OPPONENT nao altera settings
    {
        VrUi ui;
        ui.Initialize();
        ui.SetMenuOpen(false);
        EXPECT_FALSE(ctx, ui.IsMenuOpen());
        GameSettings settings{};
        UiRenderList list{};
        UiActions actions{};
        FrameInput in = MakeIdleFrameInput();
        AimRightLaserAtPanelLocal(in, 0.245f, 0.128f, true);
        ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
        ValidateUiRenderList(ctx, list); // placar + HUD continuam visiveis
        EXPECT_TRUE(ctx, noStateActions(actions));
        EXPECT_FALSE(ctx, actions.emitHoverFeedback);
        EXPECT_TRUE(ctx, settings.opponent == OpponentId::Smile);

        // Toggle duplo (fechar/abrir) volta ao estado aberto
        FrameInput toggle = MakeIdleFrameInput();
        toggle.hands[0].menuJustPressed = true;
        ui.UpdateAndBuild(toggle, caps, tbl, match, tel, settings, list, actions);
        EXPECT_TRUE(ctx, ui.IsMenuOpen());
        ui.UpdateAndBuild(toggle, caps, tbl, match, tel, settings, list, actions);
        EXPECT_FALSE(ctx, ui.IsMenuOpen());
    }

    // 8.4 Hover sem gatilho nunca altera settings (apenas feedback de hover)
    {
        VrUi ui;
        ui.Initialize();
        GameSettings settings{};
        UiRenderList list{};
        UiActions actions{};
        FrameInput in = MakeIdleFrameInput();
        for (int i = 0; i < 5; ++i) {
            AimRightLaserAtPanelLocal(in, 0.245f, 0.128f, false);
            ui.UpdateAndBuild(in, caps, tbl, match, tel, settings, list, actions);
            EXPECT_TRUE(ctx, noStateActions(actions));
            // Hover feedback somente no primeiro frame em que o widget passa a ser apontado
            EXPECT_TRUE(ctx, actions.emitHoverFeedback == (i == 0));
        }
        EXPECT_TRUE(ctx, settings.opponent == OpponentId::Smile);
    }
}

} // namespace

int main() {
    TestContext ctx{};

    TestPhysics(ctx);
    TestAiOpponent(ctx);
    TestGameLogic(ctx);
    TestSettingsStore(ctx);
    TestMatchEventLog(ctx);
    TestBitmapFontAndVrUi(ctx);
    TestHaptics(ctx);
    TestSettingsStoreExtended(ctx);
    TestVrUiEdgeCases(ctx);

    std::printf("============================================================\n");
    std::printf("HeroPingPongVR C++17 Core QA Suite: %d passed, %d failed\n",
                ctx.passed, ctx.failed);
    std::printf("============================================================\n");

    return (ctx.failed == 0) ? 0 : 1;
}
