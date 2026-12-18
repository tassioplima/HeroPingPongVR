#include "GameLogic.h"
#include "Haptics.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hpp {

namespace {

inline void SetBanner(MatchState& match, const char* text) {
    std::snprintf(match.statusBanner, sizeof(match.statusBanner), "%s", text ? text : "");
}

// Retorno rapido da bola apos o fim do ponto (resultado visivel ~0.45 s, depois bola na mao)
inline constexpr float kPointResultSec = 0.45f;
inline constexpr float kAiServeDelaySec = 0.45f;
// Fim de partida: placar final visivel por alguns segundos e depois NOVA PARTIDA automatica
// (A/X ou gatilho pulam a espera). Antes a fase MatchOver nunca terminava e o jogo travava.
inline constexpr float kMatchOverSec = 4.5f;

inline bool IsMatchRulesMode(GameMode mode) {
    return mode == GameMode::Match || mode == GameMode::SuperhotTime || mode == GameMode::HeroMode;
}

// Regras oficiais estritas (falta de voleio, saque com quique proprio): MATCH e HERO MODE
inline bool IsStrictMatchMode(GameMode mode) {
    return mode == GameMode::Match || mode == GameMode::HeroMode;
}

inline void PushAudio(GameStepOutput& out, const AudioTrigger& trigger) {
    if (out.audioTriggerCount < kMaxAudioTriggers) {
        out.audioTriggers[out.audioTriggerCount++] = trigger;
    }
}

inline void PushHaptic(GameStepOutput& out, const HapticPulse& pulse) {
    if (out.hapticPulseCount < out.hapticPulses.size()) {
        out.hapticPulses[out.hapticPulseCount++] = pulse;
    }
}

inline SpinClass ClassifyBallSpin(const Vec3& spinRadPerSec, const Vec3& vel) {
    const float total = Length(spinRadPerSec);
    if (total < 35.0f) {
        return SpinClass::Flat;
    }
    const float absX = std::fabs(spinRadPerSec.x);
    const float absY = std::fabs(spinRadPerSec.y);
    if (absY > absX * 1.15f) {
        return SpinClass::Sidespin;
    }
    const float topspinSign = (vel.z <= 0.0f) ? -spinRadPerSec.x : spinRadPerSec.x;
    return (topspinSign >= 0.0f) ? SpinClass::Topspin : SpinClass::Backspin;
}

inline float ComputeSpatialPan(const Vec3& posTable, const Vec3& hmdPosTable) {
    return Clamp((posTable.x - hmdPosTable.x) / 1.2f, -1.0f, 1.0f);
}

inline float ComputeSpatialDistance(const Vec3& posTable, const Vec3& hmdPosTable) {
    return Clamp(Length(posTable - hmdPosTable), 0.25f, 6.0f);
}

inline Vec4 SpinTrailSparkColor(SpinClass sc) {
    switch (sc) {
        case SpinClass::Topspin:  return {1.0f, 0.32f, 0.16f, 1.0f};
        case SpinClass::Backspin: return {0.18f, 0.72f, 1.0f, 1.0f};
        case SpinClass::Sidespin: return {0.20f, 0.95f, 0.55f, 1.0f};
        case SpinClass::Flat:
        default:                  return {1.0f, 0.85f, 0.25f, 1.0f};
    }
}

inline PaddleState PaddleToStage(const TableTransform& xf, const PaddleState& src) {
    PaddleState dst = src;
    dst.pos = xf.TableToStage(src.pos);
    dst.rot = xf.TableToStageRot(src.rot);
    dst.linearVel = xf.TableToStageDir(src.linearVel);
    dst.angularVel = xf.TableToStageDir(src.angularVel);
    return dst;
}

inline bool SegmentIntersectsAABB(const Vec3& p0, const Vec3& p1, const Vec3& bMin, const Vec3& bMax) {
    const Vec3 d = p1 - p0;
    float tMin = 0.0f;
    float tMax = 1.0f;
    const float p0Arr[3] = {p0.x, p0.y, p0.z};
    const float dArr[3] = {d.x, d.y, d.z};
    const float minArr[3] = {bMin.x, bMin.y, bMin.z};
    const float maxArr[3] = {bMax.x, bMax.y, bMax.z};
    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(dArr[axis]) < 1e-7f) {
            if (p0Arr[axis] < minArr[axis] || p0Arr[axis] > maxArr[axis]) {
                return false;
            }
        } else {
            const float invD = 1.0f / dArr[axis];
            float t1 = (minArr[axis] - p0Arr[axis]) * invD;
            float t2 = (maxArr[axis] - p0Arr[axis]) * invD;
            if (t1 > t2) {
                std::swap(t1, t2);
            }
            tMin = std::max(tMin, t1);
            tMax = std::min(tMax, t2);
            if (tMin > tMax) {
                return false;
            }
        }
    }
    return true;
}

inline void ExtinguishBallFire(BallState& ball) {
    ball.onFire = false;
    ball.fireIntensity = 0.0f;
}

ShatterShard& AcquireShardSlot(std::array<ShatterShard, kMaxShatterShards>& shards) {
    uint32_t slot = 0;
    float oldestAge = -1.0f;
    for (uint32_t i = 0; i < kMaxShatterShards; ++i) {
        if (!shards[i].active) {
            slot = i;
            break;
        }
        if (shards[i].ageSec > oldestAge) {
            oldestAge = shards[i].ageSec;
            slot = i;
        }
    }
    return shards[slot];
}

struct ReplayFireState {
    bool onFire = false;
    float fireIntensity = 0.0f;
};

std::array<ReplayFireState, 240> gReplayFireBuf{};
float gFireEmberAccum = 0.0f;

} // namespace

float GameLogic::NextRand01() {
    rngState_ ^= rngState_ << 13;
    rngState_ ^= rngState_ >> 17;
    rngState_ ^= rngState_ << 5;
    return static_cast<float>(rngState_ & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

void GameLogic::ClearTrail() {
    trailHead_ = 0;
    trailCount_ = 0;
    trailSampleAccum_ = 0.0f;
}

void GameLogic::SpawnSpark(const Vec3& posStage, const Vec3& normalStage, const Vec4& color, float scale) {
    uint32_t slot = 0;
    float oldestAge = -1.0f;
    for (uint32_t i = 0; i < kMaxImpactSparks; ++i) {
        if (!sparks_[i].active) {
            slot = i;
            break;
        }
        if (sparks_[i].ageSec > oldestAge) {
            oldestAge = sparks_[i].ageSec;
            slot = i;
        }
    }
    ImpactSpark& sp = sparks_[slot];
    sp.posStage = posStage;
    sp.normalStage = Normalized(normalStage, {0.0f, 1.0f, 0.0f});
    sp.ageSec = 0.0f;
    sp.maxAgeSec = 0.24f;
    sp.color = color;
    sp.scale = Clamp(scale, 0.4f, 2.5f);
    sp.active = true;
}

void GameLogic::StartInstantReplay() {
    if (replayCount_ < 12) {
        return;
    }
    if (!replayPlaying_) {
        std::snprintf(preReplayBanner_, sizeof(preReplayBanner_), "%s", match_.statusBanner);
    }
    replayPlaying_ = true;
    replayPlayCursor_ = 0.0f;
    replayElapsedSec_ = 0.0f;
}

void GameLogic::Initialize(const GameSettings& settings) {
    tableTransform_.floorOriginStage = {0.0f, 0.0f, -1.72f};
    tableTransform_.yawRad = 0.0f;
    ResetMatch(settings);
}

void GameLogic::ResetMatch(const GameSettings& settings) {
    static_assert(gReplayFireBuf.size() == kReplayCapacity, "gReplayFireBuf size mismatch");
    const bool modeChanged = (match_.mode != settings.gameMode);
    const float h = Clamp(settings.tableHeight, 0.65f, 0.90f);
    ai_.Reset(settings.opponent, h);

    match_ = MatchState{};
    match_.mode = settings.gameMode;
    match_.opponent = settings.opponent;
    match_.phase = RallyPhase::WaitingForServe;
    match_.server = MatchSide::Player;
    setStartingServer_ = MatchSide::Player;
    match_.lastHitter = MatchSide::Player;
    match_.lastBounceSide = MatchSide::Player;
    match_.netTouchedOnServe = false;
    match_.bouncesOnCurrentSide = 0;
    match_.bestRally = std::max(match_.bestRally, settings.bestRallyEver);
    match_.currentBallKmh = 0.0f;
    match_.lastServeKmh = 0.0f;
    match_.topSpeedKmh = std::max(0.0f, settings.bestTopSpeedKmh);
    match_.recordCalloutTimerSec = 0.0f;
    match_.recordCallout[0] = '\0';
    match_.slowMoCharge = 1.0f;
    match_.slowMoActive = false;
    match_.heroCharge = 0.35f;
    match_.heroTimeActive = false;
    match_.heroTimeLeftSec = 0.0f;

    playerPaddlePrev_ = PaddleState{};
    playerPaddlePrev_.pos = {0.15f, h + 0.20f, 1.48f};
    playerPaddleCurr_ = playerPaddlePrev_;

    playerOffhandPaddlePrev_ = PaddleState{};
    playerOffhandPaddlePrev_.pos = {-0.15f, h + 0.20f, 1.48f};
    playerOffhandPaddleCurr_ = playerOffhandPaddlePrev_;
    playerOffhandPaddleActive_ = false;

    aiPaddlePrev_ = PaddleState{};
    aiPaddlePrev_.pos = {0.0f, h + 0.28f, -1.58f};
    aiPaddleCurr_ = aiPaddlePrev_;

    physics_.ResetBall(ball_, {0.0f, h + 0.25f, 1.25f}, {}, {});
    ball_.active = false;
    ball_.heldForServe = false;
    ExtinguishBallFire(ball_);
    gFireEmberAccum = 0.0f;

    ClearTrail();
    speedLinesIntensity_ = 0.0f;
    aiAuraIntensity_ = 0.30f;
    heartbeatCooldown_ = 0.0f;
    machineFeedTimer_ = (match_.mode == GameMode::SmashPractice) ? 0.65f : 0.75f;
    aiServeTimer_ = kAiServeDelaySec;
    serveTriggerArmed_ = true;
    physicsAdvancedLastFrame_ = true;
    rallyIdleSec_ = 0.0f;

    for (auto& sp : sparks_) {
        sp.active = false;
    }
    for (auto& tgt : targetsTable_) {
        tgt.active = false;
    }
    for (auto& sh : shardsTable_) {
        sh.active = false;
    }
    targetBaseX_.fill(0.0f);
    targetWave_ = 1;
    targetsDestroyed_ = 0;
    waveTargetCount_ = 0;
    match_.currentTargetWave = targetWave_;
    glassFeedTimer_ = 0.6f;
    glassBallAirSec_ = 0.0f;
    glassXTapTimer_ = 0.0f;
    glassXHoldSec_ = -1.0f;
    glassPlacing_ = false;
    for (auto& gb : glassBalls_) {
        gb.active = false;
    }
    ballBreakCombo_ = 0;

    replayPlaying_ = false;
    replayPlayCursor_ = 0.0f;
    replayElapsedSec_ = 0.0f;
    autoReplayPending_ = false;
    autoReplayDelaySec_ = 0.0f;
    pointsSinceAutoReplay_ = 3;
    if (modeChanged) {
        replayWriteIdx_ = 0;
        replayCount_ = 0;
        gReplayFireBuf.fill({});
    }
    match_.replayPlaying = false;
    match_.replayAvailable = (replayCount_ >= 12);
    superhotScaleSmooth_ = 0.14f;
    ClearRewindBuffer();
    rewindTap_.Reset();
    rewindGripHeld_ = false;
    slowMoToggled_ = false;
    rewindPlaying_ = false;
    rewindFrozen_ = false;
    rewindCooldown_ = 0.0f;
    rewindFxTimer_ = 0.0f;
    rewindSlowMoSuppress_ = false;
    rewindFreeRally_ = false;

    if (match_.mode == GameMode::TrainingMachine) {
        SetBanner(match_, "TRAINING MACHINE READY");
    } else if (match_.mode == GameMode::SmashPractice) {
        SetBanner(match_, "ATTACK DEBUG - SMASH THE AI!");
    } else if (match_.mode == GameMode::EndlessRally) {
        SetBanner(match_, "ENDLESS RALLY - SERVE");
    } else if (match_.mode == GameMode::ServeBot) {
        match_.server = MatchSide::Player;
        SetBanner(match_, "SERVE BOT - SERVE NONSTOP!");
    } else if (match_.mode == GameMode::TargetSmash) {
        match_.server = MatchSide::Player;
        SpawnTargetWave(h);
        SetBanner(match_, "TAP X: TOSS BALL / HOLD X: GRAB & THROW");
    } else if (match_.mode == GameMode::SuperhotTime) {
        SetBanner(match_, "SUPERHOT - YOUR SERVE");
    } else if (match_.mode == GameMode::HeroMode) {
        SetBanner(match_, "HERO MODE - ANIME SPIN! YOUR SERVE");
    } else {
        SetBanner(match_, "YOUR SERVE - TOSS TO START");
    }
    std::snprintf(preReplayBanner_, sizeof(preReplayBanner_), "%s", match_.statusBanner);
}

void GameLogic::RecenterTable(const Vec3& hmdPosStage, const Quat& hmdRotStage, float /*tableHeight*/) {
    Vec3 forward = hmdRotStage.RotateVec({0.0f, 0.0f, -1.0f});
    forward.y = 0.0f;
    const float len = Length(forward);
    if (len < 1e-4f) {
        forward = {0.0f, 0.0f, -1.0f};
    } else {
        forward *= (1.0f / len);
    }

    // Coloca a rede a 1.72m a frente do jogador (borda do jogador a 0.35m)
    tableTransform_.floorOriginStage = {
        hmdPosStage.x + forward.x * 1.72f,
        0.0f,
        hmdPosStage.z + forward.z * 1.72f
    };
    tableTransform_.yawRad = std::atan2(-forward.x, -forward.z);
}

PaddleState GameLogic::ComputePlayerPaddleFromHand(const HandInput& hand, Hand whichHand, const GameSettings& s) const {
    PaddleState p{};
    const Vec3 gripPosTable = tableTransform_.StageToTable(hand.gripPos);
    const Quat gripRotTable = tableTransform_.StageToTableRot(hand.gripRot).Normalized();
    const Vec3 gripVelTable = tableTransform_.StageToTableDir(hand.linearVel);
    const Vec3 gripAngTable = tableTransform_.StageToTableDir(hand.angularVel);

    Quat gripOffsetRot = Quat::Identity();
    Vec3 bladeOffsetLocal{};

    if (hand.isHandTracked) {
        // OpenXR XR_HAND_JOINT_PALM_EXT: -Y aponta para fora da palma, -Z para os dedos.
        // Girar +90 deg em X (com 180 deg em Z) alinha +Y da lamina aos dedos (-Z)
        // e mantem a face +Z (borracha vermelha) paralela a palma (-Y).
        const float pitchOffRad = Clamp(s.gripPitchOffsetDeg, -45.0f, 45.0f) * (kPi / 180.0f);
        const float yawOffRad = Clamp(s.gripYawOffsetDeg, -45.0f, 45.0f) * (kPi / 180.0f);
        const float rollOffRad = Clamp(s.gripRollOffsetDeg, -45.0f, 45.0f) * (kPi / 180.0f);
        const Quat palmBaseRot = (Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, 90.0f * (kPi / 180.0f))
            * Quat::FromAxisAngle({0.0f, 0.0f, 1.0f}, kPi)).Normalized();
        gripOffsetRot = (palmBaseRot * Quat::FromEulerYXZ(yawOffRad, pitchOffRad, rollOffRad)).Normalized();
        bladeOffsetLocal = {0.0f, 0.0f, -0.025f};
    } else {
        // Ergonomia da raquete em relacao ao Touch Controller (Meta Quest 2)
        const float basePitchDeg = (s.gripStyle == GripStyle::Penhold) ? -68.0f : -78.0f;
        const float handSign = (whichHand == Hand::Right) ? -1.0f : 1.0f;
        const float baseFaceRollDeg = (s.gripStyle == GripStyle::Penhold) ? (handSign * 65.0f) : (handSign * 82.0f);

        const float pitchRad = (basePitchDeg + Clamp(s.gripPitchOffsetDeg, -45.0f, 45.0f)) * (kPi / 180.0f);
        const float yawRad = Clamp(s.gripYawOffsetDeg, -45.0f, 45.0f) * (kPi / 180.0f);
        const float rollRad = (baseFaceRollDeg + Clamp(s.gripRollOffsetDeg, -45.0f, 45.0f)) * (kPi / 180.0f);

        gripOffsetRot = (Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, yawRad)
            * Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, pitchRad)
            * Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, rollRad)).Normalized();
        bladeOffsetLocal = {0.0f, 0.020f, -0.115f};
    }

    p.rot = (gripRotTable * gripOffsetRot).Normalized();
    const Vec3 offsetWorld = gripRotTable.RotateVec(bladeOffsetLocal);
    p.pos = gripPosTable + offsetWorld;
    p.linearVel = gripVelTable + Cross(gripAngTable, offsetWorld);
    p.angularVel = gripAngTable;

    switch (s.rubberType) {
        case RubberType::SpinMaster:
            p.restitution = 0.80f;
            p.rubberFriction = 1.25f;
            break;
        case RubberType::SpeedMonster:
            p.restitution = 0.92f;
            p.rubberFriction = 0.82f;
            break;
        case RubberType::Allround:
        default:
            p.restitution = 0.84f;
            p.rubberFriction = 0.98f;
            break;
    }
    return p;
}

void GameLogic::AdvanceServer(const GameSettings& s) {
    (void)s;
    const uint16_t totalPoints = match_.playerScore + match_.aiScore;
    if (match_.playerScore >= 10 && match_.aiScore >= 10) {
        // Deuce: alterna a cada 1 ponto
        match_.server = (totalPoints % 2 == 0)
            ? setStartingServer_
            : ((setStartingServer_ == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player);
    } else {
        // Padrao ITTF: alterna a cada 2 pontos
        const uint16_t block = totalPoints / 2;
        match_.server = (block % 2 == 0)
            ? setStartingServer_
            : ((setStartingServer_ == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player);
    }
}

void GameLogic::AwardPoint(MatchSide winner, const char* reason, const GameSettings& s, GameStepOutput& out) {
    if (match_.phase == RallyPhase::PointOver || match_.phase == RallyPhase::MatchOver) {
        return;
    }

    // Rally repetido pelo REWIND depois de um ponto que o jogador ja tinha ganho: nao vale ponto
    // (nem para a IA); o placar e o saque voltam ao que estavam antes do rebobinar
    if (rewindFreeRally_) {
        rewindFreeRally_ = false;
        match_.playerScore = rewindKeptScore_.playerScore;
        match_.aiScore = rewindKeptScore_.aiScore;
        match_.playerSets = rewindKeptScore_.playerSets;
        match_.aiSets = rewindKeptScore_.aiSets;
        match_.server = rewindKeptScore_.server;
        setStartingServer_ = rewindKeptScore_.setStartingServer;
        ball_.active = false;
        ball_.heldForServe = false;
        ExtinguishBallFire(ball_);
        gFireEmberAccum = 0.0f;
        ClearTrail();
        match_.currentRally = 0;
        match_.phase = RallyPhase::PointOver;
        match_.phaseTimerSec = kPointResultSec;
        machineFeedTimer_ = std::max(machineFeedTimer_, 0.6f);
        SetBanner(match_, (winner == MatchSide::Player) ? "NICE! (POINT ALREADY YOURS)" : "FREE REPLAY - POINT KEPT");
        AudioTrigger pt{};
        pt.cue = (winner == MatchSide::Player) ? AudioCueType::PointWin : AudioCueType::UiClick;
        pt.intensity = 0.6f;
        pt.distanceM = 1.0f;
        PushAudio(out, pt);
        return;
    }

    // Avalia se o rally encerrado foi um HIGHLIGHT EPICO para disparo de Auto-Replay 3D
    pointsSinceAutoReplay_++;
    const uint16_t endedRally = match_.currentRally;
    const bool allowAutoReplayMode =
        IsMatchRulesMode(match_.mode) || (match_.mode == GameMode::EndlessRally);
    if (s.autoHighlightReplay && allowAutoReplayMode && replayCount_ >= 18) {
        const bool epicRally = (endedRally >= 8);
        const bool epicSmash = (endedRally >= 4 && match_.lastShotKmh >= 108.0f);
        const bool epicHero = (endedRally >= 3 && (match_.heroTimeActive || ball_.onFire));
        const bool epicRecord = (endedRally >= 2 && match_.recordCalloutTimerSec >= 4.0f);
        const bool cooldownOk = (pointsSinceAutoReplay_ >= 3) || epicRecord;
        if (cooldownOk && (epicRally || epicSmash || epicHero || epicRecord)) {
            pointsSinceAutoReplay_ = 0;
            autoReplayPending_ = true;
            autoReplayDelaySec_ = 0.55f;
            if (epicHero) {
                std::snprintf(autoReplayBanner_, sizeof(autoReplayBanner_), "HERO HIGHLIGHT! (A:SKIP)");
            } else if (epicRecord) {
                std::snprintf(autoReplayBanner_, sizeof(autoReplayBanner_), "RECORD REPLAY! (A:SKIP)");
            } else if (epicSmash) {
                std::snprintf(autoReplayBanner_, sizeof(autoReplayBanner_), "SMASH REPLAY %dKMH (A:SKIP)",
                              static_cast<int>(std::lround(match_.lastShotKmh)));
            } else {
                std::snprintf(autoReplayBanner_, sizeof(autoReplayBanner_), "EPIC %u-HIT REPLAY! (A:SKIP)",
                              static_cast<unsigned>(endedRally));
            }
        }
    }

    if (!IsMatchRulesMode(match_.mode)) {
        // Modos livres (RALLY/MACHINE/ATTACK/SERVE BOT): placar corrido sem sets - quem vence o
        // ponto soma no placar grande. BREAK GLASS: playerScore = pontos dos alvos quebrados.
        {
            if (match_.mode == GameMode::TargetSmash) {
                // pontos vem dos alvos quebrados (BreakTarget)
            } else if (winner == MatchSide::Player) {
                match_.playerScore = static_cast<uint16_t>(std::min<uint32_t>(match_.playerScore + 1u, 999u));
            } else {
                match_.aiScore = static_cast<uint16_t>(std::min<uint32_t>(match_.aiScore + 1u, 999u));
            }
        }
        ball_.active = false;
        ball_.heldForServe = false;
        ExtinguishBallFire(ball_);
        gFireEmberAccum = 0.0f;
        ClearTrail();
        match_.currentRally = 0;
        match_.phase = RallyPhase::WaitingForServe;
        if (match_.mode == GameMode::SmashPractice) {
            machineFeedTimer_ = kPointResultSec;
            SetBanner(match_, (winner == MatchSide::Player)
                ? "NICE SMASH! NEXT BALL..."
                : "NEXT BALL INCOMING...");
        } else if (match_.mode == GameMode::ServeBot) {
            match_.server = MatchSide::Player;
            match_.phase = RallyPhase::PointOver;
            match_.phaseTimerSec = 0.35f;
            SetBanner(match_, (winner == MatchSide::Player)
                ? "GREAT SERVE! NEXT..."
                : "SERVE AGAIN! (BOT READY)");
        } else if (match_.mode == GameMode::TargetSmash) {
            match_.server = MatchSide::Player;
            match_.phase = RallyPhase::PointOver;
            match_.phaseTimerSec = 0.05f; // bola infinita: a proxima cai quase na hora
            glassFeedTimer_ = 0.10f;
            if (reason) {
                SetBanner(match_, reason);
            }
        } else {
            machineFeedTimer_ = Clamp(s.machineIntervalSec, 0.7f, 3.0f);
            if (match_.mode == GameMode::EndlessRally) {
                SetBanner(match_, (winner == MatchSide::Player) ? "YOUR POINT! - SERVE" : "AI POINT - SERVE");
            } else {
                SetBanner(match_, "NEXT BALL INCOMING");
            }
        }
        return;
    }

    if (winner == MatchSide::Player) {
        match_.playerScore++;
    } else {
        match_.aiScore++;
    }

    ball_.active = false;
    ball_.heldForServe = false;
    ExtinguishBallFire(ball_);
    gFireEmberAccum = 0.0f;
    ClearTrail();
    match_.currentRally = 0;

    const int32_t p = static_cast<int32_t>(match_.playerScore);
    const int32_t a = static_cast<int32_t>(match_.aiScore);
    const bool setWon = (p >= 11 || a >= 11) && (std::abs(p - a) >= 2);

    if (setWon) {
        // Fim de game/partida: nao permite rewind atraves da tela de fim de set
        ClearRewindBuffer();
        rewindFreeRally_ = false;
        const unsigned setNumber = static_cast<unsigned>(match_.playerSets + match_.aiSets + 1u);
        std::snprintf(match_.matchCardLine1, sizeof(match_.matchCardLine1), "SET %u: %s %d-%d", setNumber,
                      (winner == MatchSide::Player) ? "YOU" : "AI", std::max(p, a), std::min(p, a));
        if (winner == MatchSide::Player) {
            match_.playerSets++;
        } else {
            match_.aiSets++;
        }

        const uint8_t setsTarget = static_cast<uint8_t>(std::min<uint32_t>(std::max<uint32_t>(s.setsToWin, 1u), 3u));
        if (match_.playerSets >= setsTarget || match_.aiSets >= setsTarget) {
            match_.phase = RallyPhase::MatchOver;
            match_.phaseTimerSec = kMatchOverSec; // depois disso comeca uma partida nova sozinha
            const bool playerWonMatch = (match_.playerSets >= setsTarget);
            match_.matchCard = playerWonMatch ? 3 : 4;
            match_.matchCardTimerSec = kMatchOverSec;
            std::snprintf(match_.matchCardTitle, sizeof(match_.matchCardTitle), "%s",
                          playerWonMatch ? "VICTORY!" : "GAME OVER");
            std::snprintf(match_.matchCardLine2, sizeof(match_.matchCardLine2), "SETS %u-%u  |  A/X: NEW MATCH",
                          static_cast<unsigned>(match_.playerSets), static_cast<unsigned>(match_.aiSets));
            SetBanner(match_, playerWonMatch ? "VICTORY! HERO KENZAN! (A: NEW MATCH)" : "DEFEAT - A: REMATCH");

            AudioTrigger trig{};
            trig.cue = playerWonMatch ? AudioCueType::MatchVictory : AudioCueType::PointLose;
            trig.intensity = 1.0f;
            trig.pan = 0.0f;
            trig.distanceM = 1.0f;
            PushAudio(out, trig);
            return;
        }

        // Proximo set
        match_.playerScore = 0;
        match_.aiScore = 0;
        setStartingServer_ = (setStartingServer_ == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player;
        match_.server = setStartingServer_;
        match_.phase = RallyPhase::PointOver;
        match_.phaseTimerSec = 1.75f;
        SetBanner(match_, (winner == MatchSide::Player) ? "SET WON!" : "SET LOST");
        match_.matchCard = (winner == MatchSide::Player) ? 1 : 2;
        match_.matchCardTimerSec = 3.6f;
        std::snprintf(match_.matchCardTitle, sizeof(match_.matchCardTitle), "%s",
                      (winner == MatchSide::Player) ? "SET WON!" : "SET LOST");
        std::snprintf(match_.matchCardLine2, sizeof(match_.matchCardLine2), "SETS %u-%u  >>  NEXT: SET %u (%s SERVE)",
                      static_cast<unsigned>(match_.playerSets), static_cast<unsigned>(match_.aiSets),
                      static_cast<unsigned>(match_.playerSets + match_.aiSets + 1u),
                      (match_.server == MatchSide::Player) ? "YOUR" : "AI");
    } else {
        AdvanceServer(s);
        match_.phase = RallyPhase::PointOver;
        match_.phaseTimerSec = kPointResultSec;
        SetBanner(match_, reason ? reason : ((winner == MatchSide::Player) ? "POINT PLAYER" : "POINT AI"));

        // Match point / set point: pulso cardiaco dramatico
        const bool isSetPoint = (p >= 10 || a >= 10) && (std::abs(p - a) <= 1);
        if (isSetPoint && heartbeatCooldown_ <= 0.0f) {
            AudioTrigger hb{};
            hb.cue = AudioCueType::Heartbeat;
            hb.intensity = 0.85f;
            hb.pan = 0.0f;
            hb.distanceM = 0.8f;
            PushAudio(out, hb);
            heartbeatCooldown_ = 1.5f;
        }
    }

    AudioTrigger pt{};
    pt.cue = (winner == MatchSide::Player) ? AudioCueType::PointWin : AudioCueType::PointLose;
    pt.intensity = 0.85f;
    pt.pan = 0.0f;
    pt.distanceM = 1.0f;
    PushAudio(out, pt);
}

void GameLogic::LaunchTrainingBall(const GameSettings& s) {
    const float h = Clamp(s.tableHeight, 0.65f, 0.90f);
    BallFeedType feed = s.machineFeed;
    if (feed == BallFeedType::RandomMix) {
        const int idx = static_cast<int>(NextRand01() * 4.0f) % 4;
        feed = static_cast<BallFeedType>(idx);
    }

    const Vec3 startPos{(NextRand01() - 0.5f) * 0.68f, h + 0.34f, -1.32f};
    const Vec3 targetPos{(NextRand01() - 0.5f) * 0.85f, h + kBallRadius, 0.58f + NextRand01() * 0.45f};

    float flightT = 0.36f;
    Vec3 spin{};
    float yComp = 0.0f;

    // Ao viajar para +Z: spin.x > 0 e topspin, spin.x < 0 e backspin
    switch (feed) {
        case BallFeedType::TopspinLoop:
            flightT = 0.32f;
            spin = {185.0f, (NextRand01() - 0.5f) * 35.0f, 0.0f};
            yComp = 0.55f;
            break;
        case BallFeedType::BackspinChop:
            flightT = 0.46f;
            spin = {-165.0f, (NextRand01() - 0.5f) * 25.0f, 0.0f};
            yComp = -0.25f;
            break;
        case BallFeedType::FastDrive:
            flightT = 0.27f;
            spin = {65.0f, 0.0f, 0.0f};
            yComp = 0.20f;
            break;
        case BallFeedType::SidespinServe:
        default: {
            flightT = 0.38f;
            const float sideSign = (NextRand01() < 0.5f) ? -1.0f : 1.0f;
            spin = {40.0f, sideSign * 175.0f, 0.0f};
            yComp = 0.15f;
            break;
        }
    }

    spin *= Clamp(s.spinMultiplier, 0.7f, 1.3f);

    Vec3 vel{};
    vel.x = (targetPos.x - startPos.x) / flightT;
    vel.z = (targetPos.z - startPos.z) / flightT;
    vel.y = (targetPos.y - startPos.y + 0.5f * kGravity * flightT * flightT) / flightT + yComp;

    physics_.ResetBall(ball_, startPos, vel, spin);
    ExtinguishBallFire(ball_);
    gFireEmberAccum = 0.0f;
    ClearTrail();

    match_.trainingAttempts++;
    match_.phase = RallyPhase::InRally;
    match_.lastHitter = MatchSide::Ai;
    match_.lastBounceSide = MatchSide::Ai;
    match_.bouncesOnCurrentSide = 0;
    match_.netTouchedOnServe = false;
    SetBanner(match_, "TRAINING - RETURN THE BALL");
}

void GameLogic::LaunchSmashSetupBall(const GameSettings& s) {
    const float h = Clamp(s.tableHeight, 0.65f, 0.90f);
    const float forehandSign = (s.dominantHand == Hand::Right) ? 1.0f : -1.0f;

    const Vec3 startPos{(NextRand01() - 0.5f) * 0.24f, h + 0.30f, -1.15f};
    const float targetX = forehandSign * 0.18f + (NextRand01() - 0.5f) * 0.24f;
    const float targetZ = 0.88f + NextRand01() * 0.17f;
    const Vec3 targetPos{targetX, h + kBallRadius, targetZ};

    constexpr float flightT = 0.52f;
    constexpr float yComp = 0.24f;
    const Vec3 spin{18.0f, 0.0f, 0.0f};

    Vec3 vel{};
    vel.x = (targetPos.x - startPos.x) / flightT;
    vel.z = (targetPos.z - startPos.z) / flightT;
    vel.y = (targetPos.y - startPos.y + 0.5f * kGravity * flightT * flightT) / flightT + yComp;

    physics_.ResetBall(ball_, startPos, vel, spin);
    ExtinguishBallFire(ball_);
    gFireEmberAccum = 0.0f;
    ClearTrail();

    match_.trainingAttempts++;
    match_.phase = RallyPhase::InRally;
    match_.lastHitter = MatchSide::Ai;
    match_.lastBounceSide = MatchSide::Ai;
    match_.bouncesOnCurrentSide = 0;
    match_.netTouchedOnServe = false;
    SetBanner(match_, "SMASH PRACTICE - ATTACK!");
}

const char* GameLogic::TargetLevelName(uint32_t wave) {
    static const char* kNames[7] = {
        "BOTTLES & CANS",
        "CAN PYRAMID",
        "CRYSTAL GALLERY",
        "BALLOON SKY",
        "LIGHT BULBS",
        "MELON SPLASH",
        "TOTAL CHAOS"
    };
    const uint32_t w = (wave == 0) ? 0u : (wave - 1u);
    return kNames[w % 7u];
}

uint32_t GameLogic::TargetPoints(TargetKind kind) {
    switch (kind) {
        case TargetKind::Bottle:     return 100;
        case TargetKind::Can:        return 100;
        case TargetKind::Vase:       return 150;
        case TargetKind::GlassPane:  return 150;
        case TargetKind::WineGlass:  return 200;
        case TargetKind::Bullseye:   return 200;
        case TargetKind::LightBulb:  return 250;
        case TargetKind::Balloon:    return 250;
        case TargetKind::Watermelon: return 300;
    }
    return 100;
}

void GameLogic::SpawnTargetWave(float tableHeight) {
    const float tableH = Clamp(tableHeight, 0.65f, 0.90f);
    for (auto& t : targetsTable_) {
        t = BreakableTarget{};
    }
    targetBaseX_.fill(0.0f);

    // Nivel 1..7 em ciclo; cada volta completa (tier) acelera os movimentos e afasta os alvos
    const uint32_t w = (targetWave_ == 0) ? 0u : (targetWave_ - 1u);
    const uint32_t level = (w % 7u) + 1u;
    const float tier = static_cast<float>(w / 7u);
    const float speedMul = 1.0f + 0.30f * tier;

    uint32_t idx = 0;
    auto add = [&](const Vec3& posTable, const Vec3& halfExtents, const Vec4& color, TargetKind kind,
                   TargetMotion motion = TargetMotion::Static, float amp = 0.0f, float rate = 1.0f,
                   float cordLen = 0.0f) -> int {
        if (idx >= kMaxBreakableTargets) {
            return -1;
        }
        BreakableTarget& t = targetsTable_[idx];
        t = BreakableTarget{};
        t.posStage = posTable;
        t.basePos = posTable;
        t.halfExtents = halfExtents;
        t.color = color;
        t.kind = kind;
        t.active = true;
        t.bobPhase = NextRand01() * 2.0f * kPi;
        t.motion = motion;
        t.motionAmp = amp;
        t.motionRate = rate * speedMul;
        t.cordLen = cordLen;
        targetBaseX_[idx] = posTable.x;
        return static_cast<int>(idx++);
    };
    auto jitter = [&](float a) { return (NextRand01() - 0.5f) * a; };

    const Vec4 glassColors[4] = {
        {0.14f, 0.88f, 0.44f, 0.88f}, {0.96f, 0.62f, 0.12f, 0.88f},
        {0.18f, 0.74f, 1.00f, 0.88f}, {0.92f, 0.30f, 0.62f, 0.88f}
    };
    const Vec4 canColors[5] = {
        {0.92f, 0.12f, 0.14f, 1.0f}, {0.10f, 0.42f, 0.95f, 1.0f}, {0.98f, 0.78f, 0.10f, 1.0f},
        {0.20f, 0.80f, 0.30f, 1.0f}, {0.85f, 0.85f, 0.90f, 1.0f}
    };
    const Vec4 balloonColors[5] = {
        {0.98f, 0.16f, 0.22f, 1.0f}, {0.15f, 0.55f, 1.00f, 1.0f}, {1.00f, 0.84f, 0.10f, 1.0f},
        {0.62f, 0.25f, 0.95f, 1.0f}, {0.15f, 0.88f, 0.55f, 1.0f}
    };
    const Vec3 kBottleHe{0.048f, 0.13f, 0.048f};
    const Vec3 kCanHe{0.040f, 0.068f, 0.040f};
    const Vec3 kVaseHe{0.065f, 0.14f, 0.065f};
    const Vec3 kWineHe{0.046f, 0.105f, 0.046f};
    const Vec3 kBalloonHe{0.105f, 0.135f, 0.105f};
    const Vec3 kBulbHe{0.050f, 0.085f, 0.050f};
    const Vec3 kMelonHe{0.125f, 0.105f, 0.125f};
    const Vec3 kPaneHe{0.15f, 0.13f, 0.022f};
    const Vec3 kBullHe{0.125f, 0.125f, 0.025f};
    const Vec4 kPaneColor{0.48f, 0.92f, 1.00f, 0.58f};
    const Vec4 kBullColors[2] = {{0.98f, 0.18f, 0.22f, 0.98f}, {0.98f, 0.92f, 0.90f, 0.98f}};

    auto addCanPyramid = [&](float cx, float cz, int baseCount) {
        // Piramide de latas: cada lata de cima apoia nas duas de baixo (quebrou o apoio -> desaba)
        int prevRow[6] = {-1, -1, -1, -1, -1, -1};
        int prevCount = 0;
        const float pitch = kCanHe.x * 2.0f + 0.006f;
        for (int row = 0; row < baseCount; ++row) {
            const int count = baseCount - row;
            int curRow[6] = {-1, -1, -1, -1, -1, -1};
            const float y = tableH + kCanHe.y + static_cast<float>(row) * (kCanHe.y * 2.0f + 0.002f);
            for (int c = 0; c < count; ++c) {
                const float x = cx + (static_cast<float>(c) - 0.5f * static_cast<float>(count - 1)) * pitch;
                const int id = add({x, y, cz}, kCanHe, canColors[(row * 3 + c + level) % 5], TargetKind::Can);
                curRow[c] = id;
                if (id >= 0 && row > 0 && prevCount > c + 1) {
                    targetsTable_[static_cast<uint32_t>(id)].supportA = static_cast<int8_t>(prevRow[c]);
                    targetsTable_[static_cast<uint32_t>(id)].supportB = static_cast<int8_t>(prevRow[c + 1]);
                }
            }
            for (int c = 0; c < 6; ++c) prevRow[c] = curRow[c];
            prevCount = count;
        }
    };
    auto addBalloon = [&](float x, float yAbove, float z, int colorIdx) {
        add({x, tableH + yAbove, z}, kBalloonHe, balloonColors[colorIdx % 5], TargetKind::Balloon,
            TargetMotion::FloatY, 0.07f, 1.1f + NextRand01() * 0.5f, 0.34f);
    };
    auto addBulb = [&](float x, float yAbove, float z, float swingRad) {
        add({x, tableH + yAbove, z}, kBulbHe, {1.00f, 0.95f, 0.70f, 0.80f}, TargetKind::LightBulb,
            TargetMotion::Pendulum, swingRad, 1.5f + NextRand01() * 0.6f, 0.42f);
    };

    switch (level) {
        case 1: { // BOTTLES & CANS: tudo parado em cima da mesa
            const float bx[4] = {-0.45f, -0.15f, 0.15f, 0.45f};
            for (int i = 0; i < 4; ++i) {
                add({bx[i] + jitter(0.06f), tableH + kBottleHe.y, -0.70f - NextRand01() * 0.45f},
                    kBottleHe, glassColors[i % 4], TargetKind::Bottle);
            }
            const float cx[4] = {-0.58f, -0.30f, 0.30f, 0.58f};
            for (int i = 0; i < 4; ++i) {
                add({cx[i] + jitter(0.05f), tableH + kCanHe.y, -0.95f - NextRand01() * 0.30f},
                    kCanHe, canColors[i % 5], TargetKind::Can);
            }
            break;
        }
        case 2: { // CAN PYRAMID: piramide 4-3-2-1 + duas garrafas de guarda
            addCanPyramid(jitter(0.20f), -0.95f, 4);
            add({-0.55f, tableH + kBottleHe.y, -0.70f}, kBottleHe, glassColors[0], TargetKind::Bottle);
            add({0.55f, tableH + kBottleHe.y, -0.70f}, kBottleHe, glassColors[2], TargetKind::Bottle);
            add({jitter(0.4f), tableH + kCanHe.y, -0.55f}, kCanHe, canColors[2], TargetKind::Can);
            break;
        }
        case 3: { // CRYSTAL GALLERY: vasos e tacas finas
            const float vx[3] = {-0.52f, 0.0f, 0.52f};
            for (int i = 0; i < 3; ++i) {
                add({vx[i] + jitter(0.06f), tableH + kVaseHe.y, -1.10f - NextRand01() * 0.15f},
                    kVaseHe, glassColors[(i + 1) % 4], TargetKind::Vase);
            }
            const float wx[4] = {-0.40f, -0.14f, 0.14f, 0.40f};
            for (int i = 0; i < 4; ++i) {
                add({wx[i] + jitter(0.05f), tableH + kWineHe.y, -0.62f - NextRand01() * 0.25f},
                    kWineHe, {0.85f, 0.95f, 1.00f, 0.70f}, TargetKind::WineGlass);
            }
            add({jitter(0.3f), tableH + 0.50f, -1.40f}, kPaneHe, kPaneColor, TargetKind::GlassPane,
                TargetMotion::SlideX, 0.20f, 0.9f);
            break;
        }
        case 4: { // BALLOON SKY: baloes bem altos flutuando acima e alem da mesa
            for (int i = 0; i < 8; ++i) {
                const float x = -0.70f + 0.20f * static_cast<float>(i) + jitter(0.06f);
                const float yAbove = 0.55f + NextRand01() * 0.75f;
                const float z = -0.80f - NextRand01() * 1.00f;
                addBalloon(x, yAbove, z, i);
            }
            break;
        }
        case 5: { // LIGHT BULBS: lampadas balancando + paineis de vidro
            const float lx[5] = {-0.56f, -0.28f, 0.0f, 0.28f, 0.56f};
            for (int i = 0; i < 5; ++i) {
                addBulb(lx[i] + jitter(0.04f), 0.40f + NextRand01() * 0.35f, -0.85f - NextRand01() * 0.45f,
                        0.35f + NextRand01() * 0.25f);
            }
            add({-0.36f, tableH + 0.30f, -1.45f}, kPaneHe, kPaneColor, TargetKind::GlassPane);
            add({0.36f, tableH + 0.30f, -1.45f}, kPaneHe, kPaneColor, TargetKind::GlassPane);
            break;
        }
        case 6: { // MELON SPLASH: melancias pesadas + miras que deslizam
            const float mx[3] = {-0.45f, 0.0f, 0.45f};
            for (int i = 0; i < 3; ++i) {
                add({mx[i] + jitter(0.08f), tableH + kMelonHe.y, -0.80f - NextRand01() * 0.40f},
                    kMelonHe, {1.0f, 1.0f, 1.0f, 1.0f}, TargetKind::Watermelon);
            }
            for (int i = 0; i < 2; ++i) {
                add({(i == 0 ? -0.30f : 0.30f), tableH + 0.45f + NextRand01() * 0.30f, -1.45f - NextRand01() * 0.25f},
                    kBullHe, kBullColors[i], TargetKind::Bullseye, TargetMotion::SlideX, 0.26f, 1.3f);
            }
            add({-0.62f, tableH + kCanHe.y, -0.55f}, kCanHe, canColors[0], TargetKind::Can);
            add({0.62f, tableH + kCanHe.y, -0.55f}, kCanHe, canColors[1], TargetKind::Can);
            break;
        }
        default: { // TOTAL CHAOS: de tudo um pouco, quase tudo se mexendo
            addCanPyramid(-0.35f + jitter(0.1f), -0.70f, 3);
            add({0.40f, tableH + kMelonHe.y, -0.85f}, kMelonHe, {1.0f, 1.0f, 1.0f, 1.0f}, TargetKind::Watermelon);
            add({0.15f, tableH + kWineHe.y, -0.55f}, kWineHe, {0.85f, 0.95f, 1.00f, 0.70f}, TargetKind::WineGlass);
            addBalloon(-0.50f, 0.85f + NextRand01() * 0.4f, -1.30f, 0);
            addBalloon(0.55f, 0.95f + NextRand01() * 0.4f, -1.50f, 3);
            addBulb(0.0f, 0.55f, -1.15f, 0.55f);
            add({0.0f, tableH + 0.40f, -1.55f}, kBullHe, kBullColors[0], TargetKind::Bullseye,
                TargetMotion::SlideX, 0.35f, 1.6f);
            add({0.62f, tableH + kVaseHe.y, -1.15f}, kVaseHe, glassColors[3], TargetKind::Vase,
                TargetMotion::SlideX, 0.10f, 1.2f);
            break;
        }
    }

    waveTargetCount_ = idx;
}

void GameLogic::SpawnShatterExplosion(const Vec3& posTable, const Vec3& ballVel, const Vec4& color, TargetKind kind) {
    uint32_t kShardsPerBreak = 12;
    float burstMul = 1.0f;
    switch (kind) {
        case TargetKind::Watermelon: kShardsPerBreak = 18; burstMul = 1.15f; break;
        case TargetKind::Balloon:    kShardsPerBreak = 9;  burstMul = 1.45f; break;
        case TargetKind::Can:        kShardsPerBreak = 7;  burstMul = 0.85f; break;
        case TargetKind::WineGlass:  kShardsPerBreak = 14; break;
        case TargetKind::LightBulb:  kShardsPerBreak = 14; break;
        default: break;
    }
    for (uint32_t n = 0; n < kShardsPerBreak; ++n) {
        ShatterShard& sh = AcquireShardSlot(shardsTable_);
        const Vec3 jitter{
            (NextRand01() - 0.5f) * 0.10f,
            (NextRand01() - 0.5f) * 0.14f,
            (NextRand01() - 0.5f) * 0.06f
        };
        const Vec3 radial = Normalized({
            NextRand01() * 2.0f - 1.0f,
            NextRand01() * 1.3f - 0.15f,
            NextRand01() * 2.0f - 1.0f
        }, {0.0f, 1.0f, 0.0f});
        const float burstSpeed = (1.4f + NextRand01() * 2.6f) * burstMul;

        sh.posStage = posTable + jitter;
        sh.velStage = ballVel * 0.32f + radial * burstSpeed + Vec3{0.0f, 1.0f + NextRand01() * 1.1f, 0.0f};
        sh.rot = Quat::FromEulerYXZ(NextRand01() * 2.0f * kPi, NextRand01() * kPi, NextRand01() * kPi);
        sh.angVel = {
            (NextRand01() - 0.5f) * 26.0f,
            (NextRand01() - 0.5f) * 26.0f,
            (NextRand01() - 0.5f) * 26.0f
        };
        Vec4 base = color;
        if (kind == TargetKind::Watermelon) {
            // Polpa vermelha + casca verde
            base = (n % 3u == 0u) ? Vec4{0.10f, 0.55f, 0.16f, 1.0f} : Vec4{0.98f, 0.20f, 0.26f, 1.0f};
        } else if (kind == TargetKind::Can) {
            base = (n % 2u == 0u) ? Vec4{0.80f, 0.82f, 0.86f, 1.0f} : color;
        } else if (kind == TargetKind::LightBulb) {
            base = (n % 4u == 0u) ? Vec4{0.55f, 0.55f, 0.58f, 1.0f} : Vec4{1.0f, 0.97f, 0.80f, 0.85f};
        }
        const float tint = 0.85f + 0.30f * NextRand01();
        sh.color = {
            Clamp(base.x * tint, 0.0f, 1.0f),
            Clamp(base.y * tint, 0.0f, 1.0f),
            Clamp(base.z * tint, 0.0f, 1.0f),
            Clamp(std::max(base.w, 0.82f), 0.70f, 0.98f)
        };
        if (kind == TargetKind::GlassPane) {
            sh.scale = 0.032f + NextRand01() * 0.026f;
        } else if (kind == TargetKind::Watermelon) {
            sh.scale = 0.030f + NextRand01() * 0.030f;
        } else if (kind == TargetKind::Balloon) {
            sh.scale = 0.018f + NextRand01() * 0.016f;
        } else {
            sh.scale = 0.024f + NextRand01() * 0.022f;
        }
        sh.ageSec = 0.0f;
        sh.maxAgeSec = 1.15f + NextRand01() * 0.55f;
        sh.active = true;
    }
}

bool GameLogic::BreakTarget(uint32_t i, const Vec3& hitVel, const Vec3& hmdPosTable, float tableH,
                            const GameSettings& s, GameStepOutput& out, bool collapse) {
    if (i >= kMaxBreakableTargets || !targetsTable_[i].active) {
        return false;
    }
    BreakableTarget& tgt = targetsTable_[i];
    tgt.active = false;
    tgt.falling = false;
    targetsDestroyed_++;

    const uint32_t combo = collapse ? 1u : std::min<uint32_t>(std::max<uint32_t>(ballBreakCombo_, 1u), 4u);
    uint32_t pts = TargetPoints(tgt.kind) * combo;
    if (collapse) {
        pts /= 2u;
    }
    match_.playerScore = static_cast<uint16_t>(std::min<uint32_t>(match_.playerScore + pts, 65535u));
    match_.currentRally++;
    match_.bestRally = std::max(match_.bestRally, match_.currentRally);

    SpawnShatterExplosion(tgt.posStage, hitVel, tgt.color, tgt.kind);
    SpawnSpark(
        tableTransform_.TableToStage(tgt.posStage),
        tableTransform_.TableToStageDir({0.0f, 0.4f, 1.0f}),
        (tgt.kind == TargetKind::Watermelon) ? Vec4{0.98f, 0.22f, 0.26f, 1.0f} : tgt.color,
        collapse ? 0.9f : 1.6f);

    const float hitSpeed = Length(hitVel);
    AudioTrigger trig{};
    switch (tgt.kind) {
        case TargetKind::Balloon:    trig.cue = AudioCueType::BalloonPop; break;
        case TargetKind::Can:        trig.cue = AudioCueType::MetalClank; break;
        case TargetKind::Watermelon: trig.cue = AudioCueType::MelonSplat; break;
        default:                     trig.cue = AudioCueType::GlassShatter; break;
    }
    trig.intensity = collapse ? 0.55f : Clamp(0.55f + hitSpeed / 22.0f, 0.55f, 1.0f);
    trig.pan = ComputeSpatialPan(tgt.posStage, hmdPosTable);
    trig.distanceM = ComputeSpatialDistance(tgt.posStage, hmdPosTable);
    trig.sweetSpot = 1.0f;
    PushAudio(out, trig);

    if (!collapse) {
        HapticPulse hp{};
        hp.hand = s.dominantHand;
        hp.amplitude = (combo >= 2u) ? 0.90f : 0.72f;
        hp.durationSec = 0.035f;
        hp.frequencyHz = 210.0f;
        PushHaptic(out, hp);
    }

    // Quem estava apoiado neste alvo perde o apoio e desaba
    for (uint32_t j = 0; j < kMaxBreakableTargets; ++j) {
        BreakableTarget& up = targetsTable_[j];
        if (up.active && !up.falling &&
            (up.supportA == static_cast<int8_t>(i) || up.supportB == static_cast<int8_t>(i))) {
            up.falling = true;
            up.fallVel = 0.2f;
        }
    }

    uint32_t remaining = 0;
    for (uint32_t j = 0; j < kMaxBreakableTargets; ++j) {
        if (targetsTable_[j].active) {
            remaining++;
        }
    }
    const uint32_t waveTotal = (waveTargetCount_ > 0) ? waveTargetCount_ : 1u;
    const uint32_t waveBroken = (waveTotal > remaining) ? (waveTotal - remaining) : waveTotal;
    char bannerBuf[64];
    if (combo >= 2u) {
        std::snprintf(bannerBuf, sizeof(bannerBuf), "COMBO x%u! +%u  (%u/%u)", combo, pts, waveBroken, waveTotal);
    } else if (collapse) {
        std::snprintf(bannerBuf, sizeof(bannerBuf), "COLLAPSE! +%u  (%u/%u)", pts, waveBroken, waveTotal);
    } else {
        std::snprintf(bannerBuf, sizeof(bannerBuf), "SHATTER! +%u  (%u/%u)", pts, waveBroken, waveTotal);
    }
    SetBanner(match_, bannerBuf);

    if (remaining == 0) {
        targetWave_++;
        AudioTrigger waveTrig{};
        waveTrig.cue = AudioCueType::MatchVictory;
        waveTrig.intensity = 0.95f;
        waveTrig.pan = 0.0f;
        waveTrig.distanceM = 1.0f;
        PushAudio(out, waveTrig);

        const uint32_t level = ((targetWave_ - 1u) % 7u) + 1u;
        std::snprintf(bannerBuf, sizeof(bannerBuf), "CLEAR! LEVEL %u: %s", level, TargetLevelName(targetWave_));
        SetBanner(match_, bannerBuf);
        SpawnTargetWave(tableH);
        ClearRewindBuffer();
        return true;
    }
    return false;
}

void GameLogic::UpdateTargets(float dt, float tableH, const Vec3& hmdPosTable, const GameSettings& s,
                              GameStepOutput& out) {
    const float th = Clamp(tableH, 0.65f, 0.90f);
    for (uint32_t i = 0; i < kMaxBreakableTargets; ++i) {
        BreakableTarget& tgt = targetsTable_[i];
        if (!tgt.active) {
            continue;
        }
        tgt.bobPhase += dt * tgt.motionRate;

        if (tgt.falling) {
            // Desabando (perdeu o apoio): cai com gravidade, tomba e quebra ao bater na mesa/chao
            tgt.fallVel += 9.8f * dt;
            tgt.posStage.y -= tgt.fallVel * dt;
            tgt.tiltRad += dt * ((i % 2u == 0u) ? 3.2f : -3.2f);
            const bool overTable = std::fabs(tgt.posStage.x) <= kTableHalfWidth &&
                                   std::fabs(tgt.posStage.z) <= kTableHalfLength;
            const float floorY = overTable ? th : 0.0f;
            if (tgt.posStage.y - tgt.halfExtents.y * 0.6f <= floorY) {
                if (BreakTarget(i, {0.0f, -tgt.fallVel, 0.0f}, hmdPosTable, tableH, s, out, true)) {
                    return; // onda nova ja gerada
                }
            }
            continue;
        }

        switch (tgt.motion) {
            case TargetMotion::SlideX:
                tgt.posStage.x = Clamp(tgt.basePos.x + std::sin(tgt.bobPhase) * tgt.motionAmp, -0.80f, 0.80f);
                break;
            case TargetMotion::FloatY:
                tgt.posStage.y = tgt.basePos.y + std::sin(tgt.bobPhase) * tgt.motionAmp;
                tgt.posStage.x = tgt.basePos.x + std::sin(tgt.bobPhase * 0.53f + 1.3f) * tgt.motionAmp * 0.8f;
                tgt.tiltRad = std::sin(tgt.bobPhase * 0.71f) * 0.14f;
                break;
            case TargetMotion::Pendulum: {
                // basePos = ponto mais baixo do arco; pivo fica cordLen + meia altura acima
                const float L = tgt.cordLen + tgt.halfExtents.y;
                const float ang = std::sin(tgt.bobPhase) * tgt.motionAmp;
                tgt.posStage.x = tgt.basePos.x + std::sin(ang) * L;
                tgt.posStage.y = tgt.basePos.y + L * (1.0f - std::cos(ang));
                tgt.tiltRad = ang;
                break;
            }
            case TargetMotion::Static:
            default:
                break;
        }
    }
}

void GameLogic::SpawnGlassBall(const Vec3& posTable, const Vec3& velTable, float gravityScale) {
    GlassBall* slot = nullptr;
    for (auto& gb : glassBalls_) {
        if (!gb.active) { slot = &gb; break; }
    }
    if (!slot) {
        // cheio: reaproveita a mais antiga (preferindo uma ja rebatida)
        slot = &glassBalls_[0];
        for (auto& gb : glassBalls_) {
            const bool better = (gb.hit && !slot->hit) || (gb.hit == slot->hit && gb.age > slot->age);
            if (better) slot = &gb;
        }
    }
    slot->phys = Physics{};
    slot->ball = BallState{};
    slot->phys.ResetBall(slot->ball, posTable, velTable, {});
    slot->ball.gravityScale = gravityScale;
    slot->hit = false;
    slot->age = 0.0f;
    slot->hitAge = 0.0f;
    slot->combo = 0;
    slot->trailCount = 0;
    slot->trailAccum = 0.0f;
    slot->active = true;
}

uint32_t GameLogic::CountUnhitGlassBalls() const {
    uint32_t n = 0;
    for (const auto& gb : glassBalls_) {
        if (gb.active && !gb.hit) n++;
    }
    return n;
}

void GameLogic::UpdateGlassBalls(float realDt, float serveDt, float tableH, const Vec3& hmdPosTable,
                                 const GameSettings& s, GameStepOutput& out) {
    const Vec3 pad{kBallRadius, kBallRadius, kBallRadius};
    for (auto& gb : glassBalls_) {
        if (!gb.active) {
            continue;
        }
        // Bola esperando a raquetada anda no tempo do saque (slow-mo); rebatida anda em tempo normal
        const float stepDt = gb.hit ? realDt : serveDt;
        gb.age += realDt;
        if (gb.hit) gb.hitAge += realDt;
        gb.ball.pierceNet = gb.ball.onFire && gb.hit;
        const Vec3 prevPos = gb.ball.pos;
        const PhysicsStepResult res = gb.phys.StepFrame(
            gb.ball, playerPaddlePrev_, playerPaddleCurr_, aiPaddlePrev_, aiPaddleCurr_, stepDt, s);

        bool killed = false;
        for (uint32_t e = 0; e < res.eventCount && !killed; ++e) {
            const PhysicsEvent& ev = res.events[e];
            AudioTrigger trig{};
            trig.pan = ComputeSpatialPan(ev.worldPosTable, hmdPosTable);
            trig.distanceM = ComputeSpatialDistance(ev.worldPosTable, hmdPosTable);
            switch (ev.type) {
                case PhysicsEventType::PaddleHitPlayer: {
                    const bool firstHit = !gb.hit;
                    gb.hit = true;
                    gb.hitAge = 0.0f;
                    gb.combo = 0;
                    if (match_.heroTimeActive) {
                        gb.ball.vel *= 1.32f;
                        gb.ball.spinRadPerSec *= 1.25f;
                        gb.ball.onFire = true;
                        gb.ball.fireIntensity = 1.0f;
                        speedLinesIntensity_ = std::max(speedLinesIntensity_, 0.85f);
                    } else {
                        match_.heroCharge = std::min(1.0f, match_.heroCharge + 0.10f + 0.06f * ev.sweetSpot);
                    }
                    match_.slowMoCharge = std::min(1.0f, match_.slowMoCharge + 0.05f);
                    trig.cue = (ev.impactSpeed > 9.0f) ? AudioCueType::SmashImpact : AudioCueType::PaddleHit;
                    trig.intensity = Clamp(ev.impactSpeed / 12.0f, 0.2f, 1.0f);
                    trig.sweetSpot = ev.sweetSpot;
                    PushAudio(out, trig);
                    HapticPulse hp{};
                    hp.hand = s.dominantHand;
                    hp.amplitude = Clamp(0.35f + ev.impactSpeed / 20.0f, 0.35f, 1.0f);
                    hp.durationSec = 0.025f;
                    hp.frequencyHz = 180.0f;
                    PushHaptic(out, hp);
                    // HUD km/h + RPM e recordes da sessao
                    const float kmh = Clamp(Length(gb.ball.vel) * 3.6f, 0.0f, 999.0f);
                    const float rpm = std::isfinite(ev.spinRpm) ? Clamp(std::fabs(ev.spinRpm), 0.0f, 99999.0f) : 0.0f;
                    myLastShotKmh_ = kmh;
                    myLastShotRpm_ = rpm;
                    myLastSpin_ = ClassifyBallSpin(gb.ball.spinRadPerSec, gb.ball.vel);
                    match_.lastSpinClass = myLastSpin_;
                    myLastShotWasServe_ = false;
                    myShotSerial_++;
                    sessionShots_++;
                    sessionTopShotKmh_ = std::max(sessionTopShotKmh_, kmh);
                    sessionTopRpm_ = std::max(sessionTopRpm_, rpm);
                    match_.lastShotKmh = kmh;
                    match_.topSpeedKmh = std::max(match_.topSpeedKmh, kmh);
                    match_.lastShotRpm = rpm;
                    (void)firstHit;
                    break;
                }
                case PhysicsEventType::TableBouncePlayer:
                case PhysicsEventType::TableBounceAi:
                    trig.cue = AudioCueType::TableBounce;
                    trig.intensity = Clamp(ev.impactSpeed / 7.0f, 0.12f, 1.0f);
                    PushAudio(out, trig);
                    break;
                case PhysicsEventType::NetHit:
                case PhysicsEventType::NetPierce:
                    trig.cue = AudioCueType::NetClip;
                    trig.intensity = 0.5f;
                    PushAudio(out, trig);
                    break;
                case PhysicsEventType::FloorHit:
                    trig.cue = AudioCueType::FloorBounce;
                    trig.intensity = Clamp(ev.impactSpeed / 6.0f, 0.15f, 0.9f);
                    PushAudio(out, trig);
                    killed = true;
                    break;
                default:
                    break;
            }
        }

        // Alvos (qualquer bola que passar quebra; combo por bola)
        if (!killed) {
            for (uint32_t i = 0; i < kMaxBreakableTargets; ++i) {
                const BreakableTarget& tgt = targetsTable_[i];
                if (!tgt.active) {
                    continue;
                }
                if (SegmentIntersectsAABB(prevPos, gb.ball.pos, tgt.posStage - tgt.halfExtents - pad,
                                          tgt.posStage + tgt.halfExtents + pad)) {
                    float damp = 0.80f;
                    switch (tgt.kind) {
                        case TargetKind::Balloon:    damp = 0.97f; break;
                        case TargetKind::Can:        damp = 0.85f; break;
                        case TargetKind::Watermelon: damp = 0.45f; break;
                        case TargetKind::WineGlass:
                        case TargetKind::LightBulb:  damp = 0.90f; break;
                        default: break;
                    }
                    gb.combo++;
                    ballBreakCombo_ = gb.combo;
                    const bool cleared = BreakTarget(i, gb.ball.vel, hmdPosTable, tableH, s, out, false);
                    gb.ball.vel *= damp;
                    if (cleared) {
                        break;
                    }
                }
            }
        }

        // Rastro: guarda posicoes recentes (~1 a cada 1/90 s) para a bola rapida nao "sumir"
        gb.trailAccum += realDt;
        if (gb.trailAccum >= 1.0f / 90.0f) {
            gb.trailAccum = 0.0f;
            for (uint32_t k = SceneRenderState::kGlassTrail - 1; k > 0; --k) {
                gb.trail[k] = gb.trail[k - 1];
            }
            gb.trail[0] = gb.ball.pos;
            gb.trailCount = std::min<uint32_t>(gb.trailCount + 1, SceneRenderState::kGlassTrail);
        }

        const bool outOfRoom = std::fabs(gb.ball.pos.x) > 3.2f || std::fabs(gb.ball.pos.z) > 4.0f ||
                               gb.ball.pos.y < -0.5f;
        const bool expired = gb.hit ? (gb.hitAge > 3.0f) : (gb.age > 12.0f);
        if (killed || outOfRoom || expired || !gb.ball.active) {
            gb.active = false;
        }
    }
}

Vec3 GameLogic::ComputeGlassDropPoint(const Vec3& hmdPosTable, float tableH, const GameSettings& s) const {
    if (glassDropLocked_) {
        return glassDropAnchor_;
    }
    // Padrao: um pouco a frente e ao lado da mao dominante, na altura do peito
    const float domSign = (s.dominantHand == Hand::Right) ? 1.0f : -1.0f;
    const float th = Clamp(tableH, 0.65f, 0.90f);
    Vec3 p{hmdPosTable.x + domSign * 0.30f, hmdPosTable.y - 0.12f, hmdPosTable.z - 0.30f};
    p.y = Clamp(p.y, th + 0.20f, 2.10f);
    return p;
}

void GameLogic::ProcessPhysicsEvents(
    const PhysicsStepResult& res,
    const Vec3& hmdPosTable,
    const GameSettings& s,
    GameStepOutput& out)
{
    for (uint32_t i = 0; i < res.eventCount; ++i) {
        // Ponto/saque ja resolvido por um evento anterior neste frame: ignora eventos residuais
        if (!ball_.active) {
            break;
        }
        const PhysicsEvent& ev = res.events[i];
        if (ev.type == PhysicsEventType::PaddleHitPlayer || ev.type == PhysicsEventType::PaddleHitAi) {
            rallyIdleSec_ = 0.0f;
            touchCounter_++;
            if (ev.type == PhysicsEventType::PaddleHitPlayer) {
                playerTouchCounter_++;
            }
        }
        const float pan = ComputeSpatialPan(ev.worldPosTable, hmdPosTable);
        const float dist = ComputeSpatialDistance(ev.worldPosTable, hmdPosTable);
        const Vec3 posStage = tableTransform_.TableToStage(ev.worldPosTable);

        // HERO MODE: "SPIN KICK" no quique - feedback de anime (banner, vento, linhas de velocidade)
        if (ev.animeKick > 1.5f &&
            (ev.type == PhysicsEventType::TableBouncePlayer || ev.type == PhysicsEventType::TableBounceAi)) {
            const char* kickName = "SPIN KICK!";
            const Vec3 vh{ball_.vel.x, 0.0f, ball_.vel.z};
            if (ev.type == PhysicsEventType::TableBounceAi && ball_.vel.z > 0.4f) {
                kickName = "PHANTOM BACKSPIN! IT CAME BACK!";
            } else if (std::fabs(ball_.vel.x) > 0.8f * Length(vh) && Length(vh) > 1.0f) {
                kickName = (ball_.vel.x < 0.0f) ? "DRAGON CURVE - LEFT!" : "DRAGON CURVE - RIGHT!";
            } else if (ev.animeKick > 4.0f) {
                kickName = "TOPSPIN ROCKET!";
            }
            SetBanner(match_, kickName);
            speedLinesIntensity_ = std::max(speedLinesIntensity_, Clamp(ev.animeKick / 7.0f, 0.4f, 1.0f));
            AudioTrigger kt{};
            kt.cue = AudioCueType::SpinWhir;
            kt.intensity = Clamp(0.5f + ev.animeKick / 10.0f, 0.5f, 1.0f);
            kt.spinNorm = 1.0f;
            kt.pan = pan;
            kt.distanceM = dist;
            PushAudio(out, kt);
            SpawnSpark(posStage, tableTransform_.TableToStageDir({0.0f, 1.0f, 0.0f}),
                              Vec4{0.35f, 1.0f, 0.55f, 1.0f}, Clamp(ev.animeKick / 3.0f, 0.8f, 2.0f));
        }

        switch (ev.type) {
            case PhysicsEventType::PaddleHitPlayer: {
                match_.slowMoCharge = std::min(1.0f, match_.slowMoCharge + 0.10f);
                if (match_.heroTimeActive) {
                    ball_.vel *= 1.32f;
                    ball_.spinRadPerSec *= 1.25f;
                    speedLinesIntensity_ = std::max(speedLinesIntensity_, 0.85f);
                    ball_.onFire = true;
                    ball_.fireIntensity = 1.0f;
                } else {
                    match_.heroCharge = std::min(1.0f, match_.heroCharge + 0.22f + 0.12f * ev.sweetSpot);
                }

                const float speedKmh = Length(ball_.vel) * 3.6f;
                const float effectiveRpm = ev.spinRpm * (match_.heroTimeActive ? 1.25f : 1.0f);
                const SpinClass sc = ClassifyBallSpin(ball_.spinRadPerSec, ball_.vel);
                match_.lastShotKmh = speedKmh;
                if (match_.phase == RallyPhase::ServeToss) {
                    match_.lastServeKmh = speedKmh;
                }
                if (speedKmh >= 22.0f && speedKmh > match_.topSpeedKmh + 1.5f) {
                    match_.topSpeedKmh = speedKmh;
                    const char* animal = "BICICLETA DE CORRIDA!";
                    if (speedKmh >= 200.0f) animal = "FALCAO PEREGRINO!";
                    else if (speedKmh >= 150.0f) animal = "TREM BALA SHINKANSEN!";
                    else if (speedKmh >= 120.0f) animal = "CARRO NA AUTOESTRADA!";
                    else if (speedKmh >= 95.0f) animal = "GUEPARDO EM CACA!";
                    else if (speedKmh >= 75.0f) animal = "JAGUAR CORRENDO!";
                    else if (speedKmh >= 55.0f) animal = "CAVALO A GALOPE!";
                    else if (speedKmh >= 40.0f) animal = "USAIN BOLT NO SPRINT!";
                    std::snprintf(match_.recordCallout, sizeof(match_.recordCallout),
                                  "RECORDE %d KMH! = %s",
                                  static_cast<int>(std::lround(speedKmh)), animal);
                    match_.recordCalloutTimerSec = 5.0f;
                    AudioTrigger recTrig{};
                    recTrig.cue = AudioCueType::PointWin;
                    recTrig.intensity = 0.85f;
                    PushAudio(out, recTrig);
                } else {
                    match_.topSpeedKmh = std::max(match_.topSpeedKmh, speedKmh);
                }
                match_.lastShotRpm = effectiveRpm;
                match_.lastSpinClass = sc;
                {
                    const bool isServe = (match_.phase == RallyPhase::ServeToss);
                    const float kmh = std::isfinite(speedKmh) ? Clamp(speedKmh, 0.0f, 999.0f) : 0.0f;
                    const float rpm = std::isfinite(effectiveRpm) ? Clamp(std::fabs(effectiveRpm), 0.0f, 99999.0f) : 0.0f;
                    myLastShotKmh_ = kmh;
                    myLastShotRpm_ = rpm;
                    myLastSpin_ = sc;
                    myLastShotWasServe_ = isServe;
                    myShotSerial_++;
                    sessionShots_++;
                    sessionTopShotKmh_ = std::max(sessionTopShotKmh_, kmh);
                    sessionTopRpm_ = std::max(sessionTopRpm_, rpm);
                    if (isServe) sessionTopServeKmh_ = std::max(sessionTopServeKmh_, kmh);
                }

                AudioTrigger trig{};
                trig.cue = (match_.heroTimeActive || speedKmh >= 65.0f) ? AudioCueType::SmashImpact : AudioCueType::PaddleHit;
                trig.intensity = Clamp(ev.impactSpeed / 14.0f, 0.15f, 1.0f);
                trig.spinNorm = Clamp(ev.tangentialSpeed / 8.0f, 0.0f, 1.0f);
                trig.pan = pan;
                trig.distanceM = dist;
                trig.sweetSpot = ev.sweetSpot;
                PushAudio(out, trig);
                if (match_.heroTimeActive) {
                    AudioTrigger fireTrig{};
                    fireTrig.cue = AudioCueType::HeroSparkFire;
                    fireTrig.intensity = Clamp(0.95f + 0.05f * Clamp(ev.impactSpeed / 14.0f, 0.0f, 1.0f), 0.95f, 1.0f);
                    fireTrig.spinNorm = Clamp(ev.tangentialSpeed / 8.0f, 0.0f, 1.0f);
                    fireTrig.pan = pan;
                    fireTrig.distanceM = dist;
                    fireTrig.sweetSpot = ev.sweetSpot;
                    PushAudio(out, fireTrig);
                }
                if (ev.spinRpm >= 1650.0f || ev.tangentialSpeed >= 2.2f) {
                    AudioTrigger spinTrig{};
                    spinTrig.cue = AudioCueType::SpinWhir;
                    spinTrig.intensity = Clamp(
                        std::max((ev.spinRpm - 1400.0f) / 3400.0f, (ev.tangentialSpeed - 1.8f) / 4.5f),
                        0.35f, 1.0f);
                    spinTrig.spinNorm = Clamp(ev.spinRpm / 5200.0f, 0.15f, 1.0f);
                    spinTrig.pan = pan;
                    spinTrig.distanceM = dist;
                    spinTrig.sweetSpot = ev.sweetSpot;
                    PushAudio(out, spinTrig);
                }

                const Hand offhandHand = (s.dominantHand == Hand::Right) ? Hand::Left : Hand::Right;
                Hand hitHand = s.dominantHand;
                if (playerOffhandPaddleActive_) {
                    const float dDom = LengthSq(ev.worldPosTable - playerPaddleCurr_.pos);
                    const float dOff = LengthSq(ev.worldPosTable - playerOffhandPaddleCurr_.pos);
                    if (dOff < dDom) {
                        hitHand = offhandHand;
                    }
                }
                PushHaptic(out, Haptics::BuildPaddleHitPulse(
                    hitHand, ev.impactSpeed, effectiveRpm, ev.sweetSpot));
                if (match_.heroTimeActive && s.hapticsEnabled) {
                    HapticPulse heroHp{};
                    heroHp.hand = hitHand;
                    heroHp.amplitude = 0.95f;
                    heroHp.durationSec = 0.045f;
                    heroHp.frequencyHz = 220.0f;
                    PushHaptic(out, heroHp);
                } else if (s.hapticsEnabled && ev.spinRpm >= 2200.0f) {
                    HapticPulse spinHp{};
                    spinHp.hand = hitHand;
                    spinHp.amplitude = 0.45f;
                    spinHp.durationSec = 0.030f;
                    spinHp.frequencyHz = 260.0f;
                    PushHaptic(out, spinHp);
                }

                if (match_.heroTimeActive) {
                    SpawnSpark(
                        posStage,
                        tableTransform_.TableToStageDir({0.0f, 0.4f, -1.0f}),
                        {1.0f, 0.72f, 0.15f, 1.0f},
                        1.45f);

                    // 10 faiscas incandescentes em cone radial a partir do ponto de impacto
                    static constexpr Vec4 kHeroSparkColors[3] = {
                        {1.0f, 0.96f, 0.75f, 1.0f},
                        {1.0f, 0.55f, 0.08f, 1.0f},
                        {1.0f, 0.22f, 0.05f, 1.0f}
                    };
                    const Vec3 coneAxis = Normalized(
                        (LengthSq(ball_.vel) > 0.25f)
                            ? (Normalized(ball_.vel) * 0.70f + Vec3{0.0f, 0.35f, -0.70f})
                            : Vec3{0.0f, 0.35f, -1.0f},
                        {0.0f, 0.35f, -1.0f});
                    for (uint32_t sp = 0; sp < 10; ++sp) {
                        ShatterShard& sh = AcquireShardSlot(shardsTable_);
                        const Vec3 spread{
                            NextRand01() * 2.0f - 1.0f,
                            NextRand01() * 1.6f - 0.5f,
                            NextRand01() * 2.0f - 1.0f
                        };
                        const Vec3 dir = Normalized(coneAxis * (0.65f + 0.55f * NextRand01()) + spread * 0.75f, coneAxis);
                        const float spd = 2.2f + NextRand01() * 3.3f;
                        sh.posStage = ev.worldPosTable + dir * (0.01f + 0.02f * NextRand01());
                        sh.velStage = dir * spd;
                        sh.rot = Quat::FromEulerYXZ(NextRand01() * 2.0f * kPi, NextRand01() * kPi, NextRand01() * kPi);
                        sh.angVel = {
                            (NextRand01() - 0.5f) * 32.0f,
                            (NextRand01() - 0.5f) * 32.0f,
                            (NextRand01() - 0.5f) * 32.0f
                        };
                        sh.color = kHeroSparkColors[sp % 3u];
                        sh.scale = 0.008f + NextRand01() * 0.008f;
                        sh.ageSec = 0.0f;
                        sh.maxAgeSec = 0.30f + NextRand01() * 0.22f;
                        sh.active = true;
                    }
                } else {
                    SpawnSpark(
                        posStage,
                        tableTransform_.TableToStageDir({0.0f, 0.4f, -1.0f}),
                        SpinTrailSparkColor(sc),
                        Clamp(0.75f + speedKmh / 65.0f, 0.7f, 2.0f));
                }

                if (match_.mode == GameMode::TrainingMachine) {
                    match_.trainingHits++;
                    match_.currentRally++;
                    match_.bestRally = std::max(match_.bestRally, match_.currentRally);
                    match_.lastHitter = MatchSide::Player;
                    match_.bouncesOnCurrentSide = 0;
                    break;
                }
                if (match_.mode == GameMode::TargetSmash) {
                    match_.phase = RallyPhase::InRally;
                    ballBreakCombo_ = 0;
                    glassBallAirSec_ = 0.0f;
                    match_.lastHitter = MatchSide::Player;
                    match_.bouncesOnCurrentSide = 0;
                    break;
                }

                if (match_.phase == RallyPhase::ServeToss) {
                    match_.phase = RallyPhase::ServeBounceOwn;
                    match_.lastHitter = MatchSide::Player;
                    match_.bouncesOnCurrentSide = 0;
                    match_.currentRally = 1;
                    match_.bestRally = std::max(match_.bestRally, match_.currentRally);
                    SetBanner(match_, "SERVE IN FLIGHT");
                } else if (match_.phase == RallyPhase::ServeBounceOwn || match_.phase == RallyPhase::ServeCrossNet) {
                    if (match_.lastHitter == MatchSide::Player) {
                        AwardPoint(MatchSide::Ai, "DOUBLE HIT ON SERVE", s, out);
                    } else if (match_.phase == RallyPhase::ServeCrossNet && match_.bouncesOnCurrentSide >= 1) {
                        match_.phase = RallyPhase::InRally;
                        match_.lastHitter = MatchSide::Player;
                        match_.bouncesOnCurrentSide = 0;
                        match_.currentRally++;
                        match_.bestRally = std::max(match_.bestRally, match_.currentRally);
                        SetBanner(match_, match_.heroTimeActive ? "HERO SMASH!" : ((speedKmh >= 65.0f) ? "SMASH!" : "RALLY ON!"));
                    } else {
                        AwardPoint(MatchSide::Ai, "FAULT: VOLLEY RETURN", s, out);
                    }
                } else if (match_.phase == RallyPhase::InRally) {
                    if (match_.lastHitter == MatchSide::Player) {
                        AwardPoint(MatchSide::Ai, "DOUBLE HIT", s, out);
                    } else if (IsStrictMatchMode(match_.mode) && match_.bouncesOnCurrentSide == 0) {
                        AwardPoint(MatchSide::Ai, "FAULT: VOLLEY", s, out);
                    } else {
                        match_.lastHitter = MatchSide::Player;
                        match_.bouncesOnCurrentSide = 0;
                        match_.currentRally++;
                        match_.bestRally = std::max(match_.bestRally, match_.currentRally);
                        SetBanner(match_, match_.heroTimeActive ? "HERO SMASH!" : ((speedKmh >= 65.0f) ? "SMASH!" : "RALLY ON!"));
                    }
                }
                break;
            }

            case PhysicsEventType::PaddleHitAi: {
                const float speedKmh = Length(ball_.vel) * 3.6f;
                const SpinClass sc = ClassifyBallSpin(ball_.spinRadPerSec, ball_.vel);
                match_.lastShotKmh = speedKmh;
                match_.topSpeedKmh = std::max(match_.topSpeedKmh, speedKmh);
                match_.lastShotRpm = ev.spinRpm;
                match_.lastSpinClass = sc;

                AudioTrigger trig{};
                trig.cue = (speedKmh >= 65.0f) ? AudioCueType::SmashImpact : AudioCueType::PaddleHit;
                trig.intensity = Clamp(ev.impactSpeed / 14.0f, 0.15f, 1.0f);
                trig.spinNorm = Clamp(ev.tangentialSpeed / 8.0f, 0.0f, 1.0f);
                trig.pan = pan;
                trig.distanceM = dist;
                trig.sweetSpot = ev.sweetSpot;
                PushAudio(out, trig);
                if (ev.spinRpm >= 2600.0f) {
                    AudioTrigger spinTrig{};
                    spinTrig.cue = AudioCueType::SpinWhir;
                    spinTrig.intensity = Clamp((ev.spinRpm - 2200.0f) / 3500.0f, 0.28f, 0.78f);
                    spinTrig.spinNorm = Clamp(ev.spinRpm / 5500.0f, 0.2f, 1.0f);
                    spinTrig.pan = pan;
                    spinTrig.distanceM = dist;
                    spinTrig.sweetSpot = ev.sweetSpot;
                    PushAudio(out, spinTrig);
                }

                SpawnSpark(
                    posStage,
                    tableTransform_.TableToStageDir({0.0f, 0.4f, 1.0f}),
                    ai_.GetProfile().auraColor,
                    Clamp(0.75f + speedKmh / 65.0f, 0.7f, 2.0f));

                if (IsStrictMatchMode(match_.mode) &&
                    (match_.phase == RallyPhase::InRally || match_.phase == RallyPhase::ServeCrossNet) &&
                    match_.bouncesOnCurrentSide == 0) {
                    AwardPoint(MatchSide::Player, "AI VOLLEY FAULT", s, out);
                } else if (match_.phase == RallyPhase::ServeCrossNet && match_.lastHitter == MatchSide::Player &&
                           match_.bouncesOnCurrentSide >= 1) {
                    match_.phase = RallyPhase::InRally;
                    match_.lastHitter = MatchSide::Ai;
                    match_.bouncesOnCurrentSide = 0;
                    match_.currentRally++;
                    match_.bestRally = std::max(match_.bestRally, match_.currentRally);
                } else if (match_.phase == RallyPhase::InRally && match_.lastHitter == MatchSide::Player) {
                    match_.lastHitter = MatchSide::Ai;
                    match_.bouncesOnCurrentSide = 0;
                    match_.currentRally++;
                    match_.bestRally = std::max(match_.bestRally, match_.currentRally);
                }
                break;
            }

            case PhysicsEventType::TableBouncePlayer: {
                AudioTrigger trig{};
                trig.cue = AudioCueType::TableBounce;
                trig.intensity = Clamp(ev.impactSpeed / 7.0f, 0.12f, 1.0f);
                trig.pan = pan;
                trig.distanceM = dist;
                PushAudio(out, trig);

                SpawnSpark(posStage, {0.0f, 1.0f, 0.0f}, {0.95f, 0.95f, 1.0f, 1.0f}, 0.55f);

                if (match_.mode == GameMode::TargetSmash) {
                    // BREAK GLASS: bola caindo pode quicar na mesa e ainda ser rebatida
                    break;
                }

                if (match_.phase == RallyPhase::ServeToss) {
                    // Jogador soltou a bola sem bater -> permite sacar de novo em VR
                    ball_.active = false;
                    ball_.heldForServe = false;
                    ExtinguishBallFire(ball_);
                    gFireEmberAccum = 0.0f;
                    ClearTrail();
                    match_.phase = RallyPhase::WaitingForServe;
                    SetBanner(match_, "TOSS AGAIN TO SERVE");
                } else if (match_.phase == RallyPhase::ServeBounceOwn) {
                    if (match_.lastHitter == MatchSide::Player) {
                        match_.phase = RallyPhase::ServeCrossNet;
                        match_.lastBounceSide = MatchSide::Player;
                        match_.bouncesOnCurrentSide = 0;
                    } else {
                        AwardPoint(MatchSide::Player, "AI SERVE FAULT", s, out);
                    }
                } else if (match_.phase == RallyPhase::ServeCrossNet) {
                    if (match_.lastHitter == MatchSide::Ai) {
                        match_.lastBounceSide = MatchSide::Player;
                        match_.bouncesOnCurrentSide++;
                        if (match_.netTouchedOnServe && match_.bouncesOnCurrentSide == 1) {
                            // LET oficial ITTF
                            ball_.active = false;
                            ball_.heldForServe = false;
                            ExtinguishBallFire(ball_);
                            gFireEmberAccum = 0.0f;
                            ClearTrail();
                            match_.phase = RallyPhase::WaitingForServe;
                            match_.netTouchedOnServe = false;
                            aiServeTimer_ = kAiServeDelaySec;
                            SetBanner(match_, "LET - SERVE AGAIN");
                            AudioTrigger letTrig{};
                            letTrig.cue = AudioCueType::ServeLet;
                            letTrig.intensity = 0.8f;
                            PushAudio(out, letTrig);
                        } else if (match_.bouncesOnCurrentSide >= 2) {
                            AwardPoint(MatchSide::Ai, "ACE! DOUBLE BOUNCE", s, out);
                        }
                    } else {
                        AwardPoint(MatchSide::Ai, "SERVE FAULT: OWN SIDE", s, out);
                    }
                } else if (match_.phase == RallyPhase::InRally) {
                    if (match_.lastHitter == MatchSide::Player) {
                        AwardPoint(MatchSide::Ai, "FAULT: OWN SIDE", s, out);
                    } else {
                        if (match_.lastBounceSide == MatchSide::Player) {
                            match_.bouncesOnCurrentSide++;
                        } else {
                            match_.lastBounceSide = MatchSide::Player;
                            match_.bouncesOnCurrentSide = 1;
                        }
                        if (match_.bouncesOnCurrentSide >= 2) {
                            AwardPoint(MatchSide::Ai, "POINT AI: DOUBLE BOUNCE", s, out);
                        }
                    }
                }
                break;
            }

            case PhysicsEventType::TableBounceAi: {
                AudioTrigger trig{};
                trig.cue = AudioCueType::TableBounce;
                trig.intensity = Clamp(ev.impactSpeed / 7.0f, 0.12f, 1.0f);
                trig.pan = pan;
                trig.distanceM = dist;
                PushAudio(out, trig);

                SpawnSpark(posStage, {0.0f, 1.0f, 0.0f}, {0.95f, 0.95f, 1.0f, 1.0f}, 0.55f);

                if (match_.mode == GameMode::TargetSmash) {
                    // BREAK GLASS: bola caindo pode quicar na mesa e ainda ser rebatida
                    break;
                }

                if (match_.phase == RallyPhase::ServeToss) {
                    // Bola lancada caiu no lado da IA sem ser golpeada (evita soft-lock com a bola parada na mesa)
                    ball_.active = false;
                    ball_.heldForServe = false;
                    ExtinguishBallFire(ball_);
                    gFireEmberAccum = 0.0f;
                    ClearTrail();
                    match_.phase = RallyPhase::WaitingForServe;
                    SetBanner(match_, "TOSS AGAIN TO SERVE");
                } else if (match_.phase == RallyPhase::ServeBounceOwn) {
                    if (match_.lastHitter == MatchSide::Ai) {
                        match_.phase = RallyPhase::ServeCrossNet;
                        match_.lastBounceSide = MatchSide::Ai;
                        match_.bouncesOnCurrentSide = 0;
                    } else if (match_.mode == GameMode::ServeBot ||
                               match_.mode == GameMode::EndlessRally ||
                               match_.mode == GameMode::SuperhotTime) {
                        // Nos modos de treino/rally, aceita saque direto sobre a rede sem exigir quique proprio
                        match_.phase = RallyPhase::InRally;
                        match_.lastBounceSide = MatchSide::Ai;
                        match_.bouncesOnCurrentSide = 1;
                        SetBanner(match_, "GOOD SHOT! AI RETURNING");
                    } else {
                        AwardPoint(MatchSide::Ai, "SERVE: BOUNCE OWN SIDE 1ST!", s, out);
                    }
                } else if (match_.phase == RallyPhase::ServeCrossNet) {
                    if (match_.lastHitter == MatchSide::Player) {
                        match_.lastBounceSide = MatchSide::Ai;
                        match_.bouncesOnCurrentSide++;
                        if (match_.netTouchedOnServe && match_.bouncesOnCurrentSide == 1) {
                            ball_.active = false;
                            ball_.heldForServe = false;
                            ExtinguishBallFire(ball_);
                            gFireEmberAccum = 0.0f;
                            ClearTrail();
                            match_.phase = RallyPhase::WaitingForServe;
                            match_.netTouchedOnServe = false;
                            SetBanner(match_, "LET - SERVE AGAIN");
                            AudioTrigger letTrig{};
                            letTrig.cue = AudioCueType::ServeLet;
                            letTrig.intensity = 0.8f;
                            PushAudio(out, letTrig);
                        } else if (match_.bouncesOnCurrentSide >= 2) {
                            AwardPoint(MatchSide::Player, "ACE! DOUBLE BOUNCE", s, out);
                        }
                    } else {
                        AwardPoint(MatchSide::Player, "AI SERVE FAULT", s, out);
                    }
                } else if (match_.phase == RallyPhase::InRally) {
                    if (match_.lastHitter == MatchSide::Ai) {
                        AwardPoint(MatchSide::Player, "AI FAULT: OWN SIDE", s, out);
                    } else {
                        if (match_.lastBounceSide == MatchSide::Ai) {
                            match_.bouncesOnCurrentSide++;
                        } else {
                            match_.lastBounceSide = MatchSide::Ai;
                            match_.bouncesOnCurrentSide = 1;
                        }
                        if (match_.bouncesOnCurrentSide >= 2) {
                            AwardPoint(MatchSide::Player, "POINT! DOUBLE BOUNCE", s, out);
                        }
                    }
                }
                break;
            }

            case PhysicsEventType::NetHit: {
                AudioTrigger trig{};
                trig.cue = AudioCueType::NetClip;
                trig.intensity = Clamp(ev.impactSpeed / 8.0f, 0.2f, 1.0f);
                trig.pan = pan;
                trig.distanceM = dist;
                PushAudio(out, trig);

                if (match_.phase == RallyPhase::ServeBounceOwn || match_.phase == RallyPhase::ServeCrossNet) {
                    match_.netTouchedOnServe = true;
                }
                SpawnSpark(posStage, {0.0f, 0.5f, 0.8f}, {1.0f, 1.0f, 1.0f, 1.0f}, 0.5f);
                break;
            }

            case PhysicsEventType::NetPierce: {
                // BOLA DE FOGO furou a rede: buraco queimado + explosao de brasas + som de fogo
                NetHole hole{};
                hole.x = ev.worldPosTable.x;
                hole.y = ev.worldPosTable.y - Clamp(s.tableHeight, 0.65f, 0.90f);
                if (netHoleCount_ < 4u) {
                    netHoles_[netHoleCount_++] = hole;
                } else {
                    uint32_t oldest = 0;
                    for (uint32_t h = 1; h < 4u; ++h) {
                        if (netHoles_[h].age > netHoles_[oldest].age) oldest = h;
                    }
                    netHoles_[oldest] = hole;
                }
                AudioTrigger fireTrig{};
                fireTrig.cue = AudioCueType::HeroSparkFire;
                fireTrig.intensity = 1.0f;
                fireTrig.pan = pan;
                fireTrig.distanceM = dist;
                PushAudio(out, fireTrig);
                AudioTrigger rip{};
                rip.cue = AudioCueType::NetClip;
                rip.intensity = 1.0f;
                rip.pan = pan;
                rip.distanceM = dist;
                PushAudio(out, rip);
                static constexpr Vec4 kBurnCols[3] = {
                    {1.0f, 0.92f, 0.55f, 1.0f}, {1.0f, 0.55f, 0.10f, 1.0f}, {1.0f, 0.25f, 0.05f, 1.0f}};
                for (int k = 0; k < 6; ++k) {
                    const float a = static_cast<float>(k) * 1.047f;
                    SpawnSpark(posStage, {std::cos(a), 0.6f, std::sin(a)}, kBurnCols[k % 3], 0.55f + 0.1f * static_cast<float>(k % 3));
                }
                speedLinesIntensity_ = std::max(speedLinesIntensity_, 0.9f);
                HapticPulse hp{};
                hp.hand = s.dominantHand;
                hp.amplitude = 0.9f;
                hp.durationSec = 0.10f;
                hp.frequencyHz = 120.0f;
                PushHaptic(out, hp);
                SetBanner(match_, "NET BURNED!");
                break;
            }

            case PhysicsEventType::FloorHit: {
                AudioTrigger trig{};
                trig.cue = AudioCueType::FloorBounce;
                trig.intensity = Clamp(ev.impactSpeed / 6.0f, 0.15f, 0.9f);
                trig.pan = pan;
                trig.distanceM = dist;
                PushAudio(out, trig);

                if (ball_.onFire) {
                    ball_.fireIntensity = std::min(ball_.fireIntensity, 0.55f);
                }
                if (match_.mode == GameMode::TargetSmash) {
                    AwardPoint(MatchSide::Player, nullptr, s, out);
                    break;
                }

                if (match_.phase == RallyPhase::ServeToss) {
                    ball_.active = false;
                    ball_.heldForServe = false;
                    ExtinguishBallFire(ball_);
                    gFireEmberAccum = 0.0f;
                    ClearTrail();
                    match_.phase = RallyPhase::WaitingForServe;
                    SetBanner(match_, "TOSS AGAIN TO SERVE");
                } else if (match_.phase == RallyPhase::ServeBounceOwn) {
                    const MatchSide winner = (match_.lastHitter == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player;
                    AwardPoint(winner, "SERVE FAULT", s, out);
                } else if (match_.phase == RallyPhase::ServeCrossNet) {
                    const MatchSide other = (match_.lastHitter == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player;
                    const MatchSide winner = (match_.bouncesOnCurrentSide >= 1) ? match_.lastHitter : other;
                    AwardPoint(winner, (winner == MatchSide::Player) ? "SERVE POINT!" : "SERVE OUT", s, out);
                } else if (match_.phase == RallyPhase::InRally) {
                    const MatchSide other = (match_.lastHitter == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player;
                    const bool validBounceOnOpponent = (match_.lastBounceSide != match_.lastHitter) && (match_.bouncesOnCurrentSide >= 1);
                    const MatchSide winner = validBounceOnOpponent ? match_.lastHitter : other;
                    AwardPoint(winner, (winner == MatchSide::Player) ? "POINT PLAYER!" : "BALL OUT", s, out);
                }
                break;
            }

            case PhysicsEventType::None:
            default:
                break;
        }
    }
}

void GameLogic::ClearRewindBuffer() {
    rewindPlaying_ = false;
    rewindFrozen_ = false;
    if (rewind_) {
        rewind_->head = 0;
        rewind_->count = 0;
        rewind_->sampleAccum = 0.0f;
    }
}

void GameLogic::RecordRewindSnapshot() {
    if (!rewind_) {
        return;
    }
    RewindRing& r = *rewind_;
    RewindSnapshot& snap = r.snaps[r.head];
    snap.ball = ball_;
    snap.match = match_;
    snap.physics = physics_;
    snap.ai = ai_;
    snap.aiPaddlePrev = aiPaddlePrev_;
    snap.aiPaddleCurr = aiPaddleCurr_;
    snap.machineFeedTimer = machineFeedTimer_;
    snap.aiServeTimer = aiServeTimer_;
    snap.rallyIdleSec = rallyIdleSec_;
    snap.setStartingServer = setStartingServer_;
    snap.rngState = rngState_;
    snap.targetsDestroyed = targetsDestroyed_;
    uint16_t mask = 0;
    for (uint32_t i = 0; i < kMaxBreakableTargets && i < 16u; ++i) {
        if (targetsTable_[i].active) {
            mask = static_cast<uint16_t>(mask | (1u << i));
        }
    }
    snap.targetActiveMask = mask;
    snap.touchCounter = touchCounter_;
    snap.playerTouchCounter = playerTouchCounter_;
    r.head = (r.head + 1u) % kRewindCapacity;
    if (r.count < kRewindCapacity) {
        r.count++;
    }
}

uint32_t GameLogic::RewindRingIndex(uint32_t idxFromOldest) const {
    const RewindRing& r = *rewind_;
    return (r.head + kRewindCapacity - r.count + idxFromOldest) % kRewindCapacity;
}

void GameLogic::ApplyRewindSnapshot(uint32_t idxFromOldest) {
    const RewindSnapshot& snap = rewind_->snaps[RewindRingIndex(idxFromOldest)];

    // Preserva recordes, cargas de poder e estado de replay (nao sao "tempo de jogo")
    const MatchState keep = match_;
    ball_ = snap.ball;
    match_ = snap.match;
    physics_ = snap.physics;
    ai_ = snap.ai;
    aiPaddlePrev_ = snap.aiPaddleCurr;
    aiPaddleCurr_ = snap.aiPaddleCurr;
    machineFeedTimer_ = snap.machineFeedTimer;
    aiServeTimer_ = snap.aiServeTimer;
    rallyIdleSec_ = snap.rallyIdleSec;
    setStartingServer_ = snap.setStartingServer;
    rngState_ = snap.rngState;
    targetsDestroyed_ = snap.targetsDestroyed;
    touchCounter_ = snap.touchCounter;
    playerTouchCounter_ = snap.playerTouchCounter;
    for (uint32_t i = 0; i < kMaxBreakableTargets && i < 16u; ++i) {
        targetsTable_[i].active = ((snap.targetActiveMask >> i) & 1u) != 0u;
    }

    match_.mode = keep.mode;
    match_.opponent = keep.opponent;
    match_.bestRally = std::max(keep.bestRally, match_.bestRally);
    match_.topSpeedKmh = std::max(keep.topSpeedKmh, match_.topSpeedKmh);
    match_.recordCalloutTimerSec = keep.recordCalloutTimerSec;
    std::snprintf(match_.recordCallout, sizeof(match_.recordCallout), "%s", keep.recordCallout);
    match_.slowMoCharge = keep.slowMoCharge;
    match_.slowMoActive = false;
    match_.replayPlaying = keep.replayPlaying;
    match_.replayAvailable = keep.replayAvailable;
    // Bola congelada no instantaneo durante a animacao (sem fisica)
    ball_.heldForServe = snap.ball.heldForServe;
}

bool GameLogic::PerformRewind(Hand feedbackHand, GameStepOutput& out) {
    if (!rewind_ || rewind_->count < 2u || rewindPlaying_ || rewindFrozen_) {
        return false;
    }
    RewindRing& r = *rewind_;
    const uint32_t newest = r.count - 1u;

    // Alvo: 2.5 s ANTES do ultimo toque de raquete (meu ou do oponente, ou lancamento/saque). Procura, do
    // mais novo para o mais antigo, o ultimo instantaneo antes do toque mais recente; recua kRewindLeadSteps
    // (limitado ao historico disponivel de 8 s).
    // Prioridade: o MEU ultimo toque (a bola volta ate um instante antes da minha raquete e congela ali);
    // sem toque meu no historico, usa o ultimo toque/lancamento de qualquer lado; senao, 3 s atras.
    uint32_t target = (newest > kRewindStepsBack) ? (newest - kRewindStepsBack) : 0u;
    bool found = false;
    const uint32_t lastPlayerTouch = r.snaps[RewindRingIndex(newest)].playerTouchCounter;
    for (uint32_t i = newest; i-- > 0u;) {
        if (r.snaps[RewindRingIndex(i)].playerTouchCounter != lastPlayerTouch) {
            target = (i > kRewindLeadSteps) ? (i - kRewindLeadSteps) : 0u;
            found = true;
            break;
        }
    }
    const uint32_t lastTouch = r.snaps[RewindRingIndex(newest)].touchCounter;
    for (uint32_t i = newest; !found && i-- > 0u;) {
        if (r.snaps[RewindRingIndex(i)].touchCounter != lastTouch) {
            target = (i > kRewindLeadSteps) ? (i - kRewindLeadSteps) : 0u;
            found = true;
        }
    }
    if (target >= newest) {
        target = (newest > 0u) ? newest - 1u : 0u;
    }
    // Para congelar a bola no tempo o alvo precisa ter bola em voo: se o instante escolhido e anterior ao
    // lancamento/saque (sem bola), avanca ate o primeiro instante com a bola ja no ar
    {
        uint32_t t = target;
        while (t + 1u < newest) {
            const BallState& b = r.snaps[RewindRingIndex(t)].ball;
            if (b.active && !b.heldForServe) break;
            ++t;
        }
        const BallState& bt = r.snaps[RewindRingIndex(t)].ball;
        if (bt.active && !bt.heldForServe) target = t;
    }

    rewindPreScore_.playerScore = match_.playerScore;
    rewindPreScore_.aiScore = match_.aiScore;
    rewindPreScore_.playerSets = match_.playerSets;
    rewindPreScore_.aiSets = match_.aiSets;
    rewindPreScore_.server = match_.server;
    rewindPreScore_.setStartingServer = setStartingServer_;

    rewindPlaying_ = true;
    rewindTargetIdx_ = target;
    rewindCursor_ = static_cast<float>(newest);
    rewindCursorStart_ = rewindCursor_;
    const float span = static_cast<float>(newest - target);
    rewindSpeed_ = std::max(static_cast<float>(kRewindHz) * kRewindPlaybackRate, span / kRewindMaxPlaybackSec);

    ClearTrail();
    gFireEmberAccum = 0.0f;
    autoReplayPending_ = false;
    serveTriggerArmed_ = false;

    rewindCooldown_ = kRewindCooldownSec;
    rewindFxTimer_ = 1.0f;
    rewindEventCount_++;
    rewindSlowMoSuppress_ = true;
    SetBanner(match_, "<< REWIND <<");

    AudioTrigger rewTrig{};
    rewTrig.cue = AudioCueType::Rewind;
    rewTrig.intensity = 0.85f;
    rewTrig.distanceM = 0.5f;
    PushAudio(out, rewTrig);

    HapticPulse hp{};
    hp.hand = feedbackHand;
    hp.amplitude = 0.70f;
    hp.durationSec = 0.06f;
    hp.frequencyHz = 90.0f;
    PushHaptic(out, hp);
    return true;
}

void GameLogic::FinishRewind(bool freeze) {
    RewindRing& r = *rewind_;
    ApplyRewindSnapshot(rewindTargetIdx_);
    // Voltou para antes de um ponto que EU ganhei? O ponto fica comigo; o rally repetido nao conta
    if (match_.mode != GameMode::TargetSmash &&
        (rewindPreScore_.playerScore > match_.playerScore || rewindPreScore_.playerSets > match_.playerSets)) {
        if (!rewindFreeRally_) {
            rewindKeptScore_ = rewindPreScore_;
        }
        rewindFreeRally_ = true;
    }
    if (rewindFreeRally_) {
        match_.playerScore = rewindKeptScore_.playerScore;
        match_.aiScore = rewindKeptScore_.aiScore;
        match_.playerSets = rewindKeptScore_.playerSets;
        match_.aiSets = rewindKeptScore_.aiSets;
    }
    // Descarta o historico posterior ao ponto restaurado
    const uint32_t ring = RewindRingIndex(rewindTargetIdx_);
    r.count = rewindTargetIdx_ + 1u;
    r.head = (ring + 1u) % kRewindCapacity;
    r.sampleAccum = 0.0f;

    // A raquete do jogador permanece na mao real (rastreada): sem sweep CCD de poses antigas
    playerPaddlePrev_ = playerPaddleCurr_;
    playerOffhandPaddlePrev_ = playerOffhandPaddleCurr_;
    physicsAdvancedLastFrame_ = true;
    ClearTrail();
    rewindPlaying_ = false;
    rewindCooldown_ = kRewindCooldownSec; // cooldown conta a partir da retomada do jogo
    rewindFxTimer_ = 1.0f; // anel colapsando no ponto de retomada
    // Bola em jogo: fica CONGELADA no tempo ate o jogador dar a nova jogada (raquetada, ou GRIP para soltar)
    rewindFrozen_ = freeze && ball_.active && !ball_.heldForServe;
    rewindFrozenSec_ = 0.0f;
    SetBanner(match_, rewindFrozen_ ? "TIME FROZEN - HIT IT!" : "REWIND!");
}

void GameLogic::ActivateHeroTime(const GameSettings& settings, GameStepOutput& out) {
    match_.heroTimeActive = true;
    match_.heroTimeLeftSec = 5.5f;
    match_.heroCharge = settings.infiniteHero ? 1.0f : 0.0f;
    speedLinesIntensity_ = std::max(speedLinesIntensity_, 0.85f);
    SetBanner(match_, "HERO TIME ATIVADO! +35% POWER!");

    AudioTrigger heroTrig{};
    heroTrig.cue = AudioCueType::SmashImpact;
    heroTrig.intensity = 0.95f;
    heroTrig.pan = 0.0f;
    heroTrig.distanceM = 0.8f;
    heroTrig.sweetSpot = 1.0f;
    PushAudio(out, heroTrig);

    HapticPulse heroHp{};
    heroHp.hand = settings.dominantHand;
    heroHp.amplitude = 0.85f;
    heroHp.durationSec = 0.045f;
    heroHp.frequencyHz = 200.0f;
    PushHaptic(out, heroHp);
}

void GameLogic::ReleaseRewindFreeze(const char* banner, bool keepPaddleSweep) {
    rewindFrozen_ = false;
    rewindFrozenSec_ = 0.0f;
    // Soltar pelo GRIP: sem sweep CCD. Soltar por CONTATO: mantem o sweep deste frame (prev->curr)
    // para a fisica aplicar a raquetada ja neste frame
    if (!keepPaddleSweep) {
        playerPaddlePrev_ = playerPaddleCurr_;
        playerOffhandPaddlePrev_ = playerOffhandPaddleCurr_;
    }
    physicsAdvancedLastFrame_ = true;
    rewindCooldown_ = kRewindCooldownSec;
    rewindFxTimer_ = std::max(rewindFxTimer_, 0.6f);
    // O tempo volta a correr em CAMERA LENTA (da tempo de rebater de novo). Gatilho de cima desliga;
    // termina sozinho no fim do rally.
    if (ball_.active && !ball_.heldForServe) {
        slowMoToggled_ = true;
        match_.slowMoCharge = std::max(match_.slowMoCharge, 0.75f);
        match_.slowMoActive = true;
    }
    SetBanner(match_, banner);
}

void GameLogic::Update(
    const FrameInput& input,
    const GameSettings& settings,
    bool uiBlocksGameplay,
    SceneRenderState& outScene,
    MatchState& outMatch,
    GameStepOutput& outAudioHaptics)
{
    outAudioHaptics.audioTriggerCount = 0;
    outAudioHaptics.hapticPulseCount = 0;

    if (match_.mode != settings.gameMode || match_.opponent != settings.opponent) {
        ResetMatch(settings);
    }

    const float dt = Clamp(input.deltaTimeSec, 0.0f, 0.05f);
    heartbeatCooldown_ = std::max(0.0f, heartbeatCooldown_ - dt);
    match_.recordCalloutTimerSec = std::max(0.0f, match_.recordCalloutTimerSec - dt);
    match_.matchCardTimerSec = std::max(0.0f, match_.matchCardTimerSec - dt);
    if (match_.matchCardTimerSec <= 0.0f && match_.phase != RallyPhase::MatchOver) {
        match_.matchCard = 0; // no fim da partida o cartao fica ate comecar a proxima
    }
    // Aviso de SET POINT / MATCH POINT (quem fizer o proximo ponto fecha o set / a partida)
    match_.pointAlert = 0;
    if (IsMatchRulesMode(match_.mode) && match_.phase != RallyPhase::MatchOver) {
        const int p = match_.playerScore;
        const int a = match_.aiScore;
        const uint8_t setsTarget = static_cast<uint8_t>(std::min<uint32_t>(std::max<uint32_t>(settings.setsToWin, 1u), 3u));
        if (p >= 10 && p > a) {
            match_.pointAlert = (match_.playerSets + 1 >= setsTarget) ? 2 : 1;
        } else if (a >= 10 && a > p) {
            match_.pointAlert = (match_.aiSets + 1 >= setsTarget) ? 4 : 3;
        }
    }

    const float tableH = Clamp(settings.tableHeight, 0.65f, 0.90f);

    float hmdSpeed = 0.0f;
    if (hasPrevHmdPos_ && dt > 1e-4f) {
        hmdSpeed = Length(input.hmdPos - prevHmdPosStage_) / dt;
    }
    prevHmdPosStage_ = input.hmdPos;
    hasPrevHmdPos_ = true;

    // Atualiza idade das sparks
    for (auto& sp : sparks_) {
        if (sp.active) {
            sp.ageSec += dt;
            if (sp.ageSec >= sp.maxAgeSec) {
                sp.active = false;
            }
        }
    }

    // Atualiza fisica dos estilhacos de vidro e animacao dos alvos
    if (!uiBlocksGameplay) {
        if (match_.mode == GameMode::TargetSmash) {
            match_.server = MatchSide::Player;
            // animacao/desabamento dos alvos roda no bloco da simulacao (respeita slow-mo e o congelamento)
        }

        for (auto& sh : shardsTable_) {
            if (!sh.active) {
                continue;
            }
            sh.ageSec += dt;
            if (sh.ageSec >= sh.maxAgeSec) {
                sh.active = false;
                continue;
            }

            const float prevY = sh.posStage.y;
            sh.velStage.y -= kGravity * dt;
            sh.velStage *= std::max(0.0f, 1.0f - 0.45f * dt);
            sh.posStage += sh.velStage * dt;

            const float angSpeed = Length(sh.angVel);
            if (angSpeed > 1e-4f) {
                const Quat dq = Quat::FromAxisAngle(sh.angVel / angSpeed, angSpeed * dt);
                sh.rot = (dq * sh.rot).Normalized();
            }

            const float shardFloorOffset = sh.scale * 0.35f;
            if (sh.velStage.y < 0.0f &&
                prevY >= tableH - 0.01f &&
                sh.posStage.y < tableH + shardFloorOffset &&
                std::fabs(sh.posStage.x) <= kTableHalfWidth &&
                std::fabs(sh.posStage.z) <= kTableHalfLength) {
                sh.posStage.y = tableH + shardFloorOffset;
                sh.velStage.y = -sh.velStage.y * 0.35f;
                sh.velStage.x *= 0.72f;
                sh.velStage.z *= 0.72f;
                sh.angVel *= 0.65f;
            } else if (sh.velStage.y < 0.0f && sh.posStage.y < shardFloorOffset) {
                sh.posStage.y = shardFloorOffset;
                sh.velStage.y = -sh.velStage.y * 0.28f;
                sh.velStage.x *= 0.62f;
                sh.velStage.z *= 0.62f;
                sh.angVel *= 0.55f;
            }
        }
    }

    const int domIdx = (settings.dominantHand == Hand::Right) ? 1 : 0;
    const int offIdx = 1 - domIdx;
    const HandInput& domHand = input.hands[domIdx];
    const HandInput& offHand = input.hands[offIdx];

    const Hand offhandHand = (settings.dominantHand == Hand::Right) ? Hand::Left : Hand::Right;
    // Se o ultimo StepFrame nao executou sub-steps (slow-mo/SUPERHOT), mantem a pose "prev" do ultimo
    // sub-step simulado para que o sweep CCD cubra todo o movimento da raquete (sem tunelamento)
    const bool advancePaddleHistory = physicsAdvancedLastFrame_;
    physicsAdvancedLastFrame_ = true;
    if (advancePaddleHistory) {
        playerPaddlePrev_ = playerPaddleCurr_;
    }
    if (domHand.tracked) {
        playerPaddleCurr_ = ComputePlayerPaddleFromHand(domHand, settings.dominantHand, settings);
    } else {
        playerPaddleCurr_.linearVel = {};
        playerPaddleCurr_.angularVel = {};
    }

    if (advancePaddleHistory) {
        playerOffhandPaddlePrev_ = playerOffhandPaddleCurr_;
    }
    if (!settings.oneControllerMode && offHand.tracked) {
        playerOffhandPaddleCurr_ = ComputePlayerPaddleFromHand(offHand, offhandHand, settings);
    } else {
        playerOffhandPaddleCurr_.linearVel = {};
        playerOffhandPaddleCurr_.angularVel = {};
    }

    // REWIND: 1 aperto no GRIP (gatilho de baixo) da mao secundaria volta 3 s
    rewindCooldown_ = std::max(0.0f, rewindCooldown_ - dt);
    rewindFxTimer_ = std::max(0.0f, rewindFxTimer_ - dt / kRewindFxDurationSec);
    {
        const float offSqueeze = (offHand.tracked && std::isfinite(offHand.squeeze)) ? offHand.squeeze : 0.0f;
        bool gripPressedEdge = false;
        if (!rewindGripHeld_ && offSqueeze > RewindTapDetector::kPressThreshold) {
            rewindGripHeld_ = true;
            gripPressedEdge = true;
        } else if (rewindGripHeld_ && offSqueeze < RewindTapDetector::kReleaseThreshold) {
            rewindGripHeld_ = false;
        }
        if (gripPressedEdge && rewindPlaying_ && !uiBlocksGameplay) {
            // Novo aperto durante o rebobinar: para aqui e retoma o jogo deste ponto
            rewindTargetIdx_ = static_cast<uint32_t>(std::max(0.0f, rewindCursor_));
            FinishRewind(true);
        } else if (gripPressedEdge && rewindFrozen_ && !uiBlocksGameplay) {
            // GRIP com a bola congelada: solta o tempo (a bola segue a trajetoria original)
            ReleaseRewindFreeze("TIME RESUMED");
        } else if (gripPressedEdge && !uiBlocksGameplay && rewindCooldown_ <= 0.0f && !replayPlaying_ &&
            match_.phase != RallyPhase::MatchOver) {
            if (PerformRewind(offhandHand, outAudioHaptics)) {
                slowMoToggled_ = false;
            }
        }
    }

    // Auto-Replay inteligente para rallies epicos / smashes / recordes
    if (autoReplayPending_ && !replayPlaying_ && !uiBlocksGameplay) {
        autoReplayDelaySec_ -= dt;
        if (autoReplayDelaySec_ <= 0.0f) {
            autoReplayPending_ = false;
            if (replayCount_ >= 12) {
                StartInstantReplay();
                if (replayPlaying_) {
                    SetBanner(match_, autoReplayBanner_);
                }
            }
        }
    }

    // Disparo do Replay Instantaneo 3D no VR (A / X na mao dominante)
    if (!replayPlaying_ && !uiBlocksGameplay && replayCount_ >= 12 &&
        match_.mode != GameMode::TargetSmash && // BREAK GLASS: A/X travam o ponto de queda das bolas
        (match_.phase == RallyPhase::PointOver || match_.phase == RallyPhase::WaitingForServe) &&
        domHand.primaryBtnJustPressed) {
        StartInstantReplay();
    }

    if (replayPlaying_) {
        if (replayCount_ < 12) {
            replayPlaying_ = false;
            replayPlayCursor_ = 0.0f;
            replayElapsedSec_ = 0.0f;
            SetBanner(match_, preReplayBanner_);
        } else if (!uiBlocksGameplay) {
            replayElapsedSec_ += dt;
            replayPlayCursor_ += dt * 90.0f * 0.30f;
            const bool skipPressed = (replayElapsedSec_ >= 0.25f) &&
                                     (domHand.primaryBtnJustPressed || domHand.triggerJustPressed);
            if (skipPressed || replayPlayCursor_ >= static_cast<float>(replayCount_ - 1)) {
                replayPlaying_ = false;
                replayPlayCursor_ = 0.0f;
                replayElapsedSec_ = 0.0f;
                SetBanner(match_, preReplayBanner_);
            }
        }
    }

    // Animacao do REWIND: percorre os instantaneos de tras para frente (bola/IA/placar voltando)
    if (rewindPlaying_) {
        if (!rewind_ || rewind_->count == 0u) {
            rewindPlaying_ = false;
        } else if (!uiBlocksGameplay) {
            rewindCursor_ -= dt * rewindSpeed_;
            const float tgt = static_cast<float>(rewindTargetIdx_);
            if (rewindCursor_ <= tgt) {
                FinishRewind(true);
            } else {
                // Camera lenta suave: aplica o instantaneo e interpola bola/raquete da IA ate o seguinte
                const uint32_t i0 = static_cast<uint32_t>(rewindCursor_);
                const float frac = rewindCursor_ - static_cast<float>(i0);
                ApplyRewindSnapshot(i0);
                if (frac > 1e-4f && i0 + 1u < rewind_->count) {
                    const RewindSnapshot& n = rewind_->snaps[RewindRingIndex(i0 + 1u)];
                    if (n.ball.active == ball_.active) {
                        ball_.pos = Lerp(ball_.pos, n.ball.pos, frac);
                        ball_.vel = Lerp(ball_.vel, n.ball.vel, frac);
                        ball_.spinRadPerSec = Lerp(ball_.spinRadPerSec, n.ball.spinRadPerSec, frac);
                        ball_.visualRot = Quat::Slerp(ball_.visualRot, n.ball.visualRot, frac).Normalized();
                    }
                    aiPaddleCurr_.pos = Lerp(aiPaddleCurr_.pos, n.aiPaddleCurr.pos, frac);
                    aiPaddleCurr_.rot = Quat::Slerp(aiPaddleCurr_.rot, n.aiPaddleCurr.rot, frac).Normalized();
                    aiPaddlePrev_ = aiPaddleCurr_;
                }
                rewindFxTimer_ = std::max(rewindFxTimer_, 0.85f);
                SetBanner(match_, "<< REWIND <<");

                // CHEAT "TIME BREAK": girar a raquete perto da bola durante o rebobinar quebra o tempo ali;
                // o jogo retoma deste ponto e a fisica normal (CCD) resolve a rebatida nos proximos sub-passos.
                if (ball_.active && !ball_.heldForServe) {
                    const auto touches = [&](const PaddleState& prev, const PaddleState& curr) {
                        // CONTATO real: a lamina (prev->curr neste frame) encosta na bola; chegar perto nao basta
                        const Vec3 seg = curr.pos - prev.pos;
                        const float segLenSq = LengthSq(seg);
                        const float tSeg = (segLenSq > 1e-8f) ? Clamp(Dot(ball_.pos - prev.pos, seg) / segLenSq, 0.0f, 1.0f) : 1.0f;
                        const Vec3 closest = prev.pos + seg * tSeg;
                        const float reach = std::max(kPaddleRadiusX, kPaddleRadiusY) + kBallRadius + 0.012f;
                        return Length(ball_.pos - closest) < reach && Length(curr.linearVel) > 0.35f;
                    };
                    const bool domHit = domHand.tracked && touches(playerPaddlePrev_, playerPaddleCurr_);
                    const bool offHit = !settings.oneControllerMode && offHand.tracked &&
                                        playerOffhandPaddleActive_ && touches(playerOffhandPaddlePrev_, playerOffhandPaddleCurr_);
                    if (domHit || offHit) {
                        rewindTargetIdx_ = i0;
                        const PaddleState keepPrev = playerPaddlePrev_;
                        const PaddleState keepOffPrev = playerOffhandPaddlePrev_;
                        FinishRewind(false);
                        playerPaddlePrev_ = keepPrev; // a fisica aplica a raquetada neste mesmo frame
                        playerOffhandPaddlePrev_ = keepOffPrev;
                        if (ball_.active && !ball_.heldForServe) { // retoma em camera lenta
                            slowMoToggled_ = true;
                            match_.slowMoCharge = std::max(match_.slowMoCharge, 0.75f);
                            match_.slowMoActive = true;
                        }
                        SetBanner(match_, "TIME BREAK!");
                        HapticPulse tb{};
                        tb.hand = domHit ? settings.dominantHand : offhandHand;
                        tb.amplitude = 0.85f;
                        tb.durationSec = 0.08f;
                        tb.frequencyHz = 160.0f;
                        PushHaptic(outAudioHaptics, tb);
                    }
                }
            }
        }
    }

    // Rally livre (apos rebobinar um ponto ja ganho) terminou sem ponto (ex.: saque refeito): volta ao placar
    // guardado e libera os proximos pontos normalmente
    if (rewindFreeRally_ && !rewindPlaying_ && !rewindFrozen_ && match_.phase == RallyPhase::WaitingForServe) {
        rewindFreeRally_ = false;
        match_.playerScore = rewindKeptScore_.playerScore;
        match_.aiScore = rewindKeptScore_.aiScore;
        match_.playerSets = rewindKeptScore_.playerSets;
        match_.aiSets = rewindKeptScore_.aiSets;
        match_.server = rewindKeptScore_.server;
        setStartingServer_ = rewindKeptScore_.setStartingServer;
    }

    // TEMPO CONGELADO apos o rewind: a bola fica parada no ar (girando no lugar) ate a nova jogada.
    // Uma raquetada perto dela solta o tempo e a fisica normal (CCD) resolve a rebatida.
    if (rewindFrozen_ && !uiBlocksGameplay) {
        rewindFrozenSec_ += dt;
        if (!ball_.active || ball_.heldForServe) {
            ReleaseRewindFreeze("REWIND!");
        } else {
            ball_.visualRot = (Quat::FromAxisAngle(Vec3{0.0f, 1.0f, 0.0f}, dt * 1.5f) * ball_.visualRot).Normalized();
            // Gatilho direito com o tempo parado: liga o HERO TIME (bola de fogo que fura a rede na batida)
            if (settings.infiniteHero) {
                match_.heroCharge = 1.0f;
            }
            if (domHand.triggerJustPressed) {
                if (!match_.heroTimeActive && match_.heroCharge >= 0.99f) {
                    ActivateHeroTime(settings, outAudioHaptics);
                } else if (match_.heroTimeActive && settings.infiniteHero) {
                    match_.heroTimeActive = false;
                    match_.heroTimeLeftSec = 0.0f;
                }
            }
            SetBanner(match_, match_.heroTimeActive ? "TIME FROZEN - HERO HIT IT!" : "TIME FROZEN - HIT IT!");
            rewindFxTimer_ = std::max(rewindFxTimer_, 0.35f);
            // So solta quando a raquete ENCOSTA na bola (pode chegar perto, mirar e preparar a batida a vontade)
            const auto touches = [&](const PaddleState& prev, const PaddleState& curr) {
                        // CONTATO real: a lamina (prev->curr neste frame) encosta na bola; chegar perto nao basta
                        const Vec3 seg = curr.pos - prev.pos;
                        const float segLenSq = LengthSq(seg);
                        const float tSeg = (segLenSq > 1e-8f) ? Clamp(Dot(ball_.pos - prev.pos, seg) / segLenSq, 0.0f, 1.0f) : 1.0f;
                        const Vec3 closest = prev.pos + seg * tSeg;
                        const float reach = std::max(kPaddleRadiusX, kPaddleRadiusY) + kBallRadius + 0.012f;
                        return Length(ball_.pos - closest) < reach && Length(curr.linearVel) > 0.35f;
                    };
            const bool domHit = domHand.tracked && touches(playerPaddlePrev_, playerPaddleCurr_);
            const bool offHit = !settings.oneControllerMode && offHand.tracked && playerOffhandPaddleActive_ &&
                                touches(playerOffhandPaddlePrev_, playerOffhandPaddleCurr_);
            if (domHit || offHit) {
                ReleaseRewindFreeze("TIME BREAK!", true);
                HapticPulse tb{};
                tb.hand = domHit ? settings.dominantHand : offhandHand;
                tb.amplitude = 0.85f;
                tb.durationSec = 0.08f;
                tb.frequencyHz = 160.0f;
                PushHaptic(outAudioHaptics, tb);
            }
        }
    }

    bool offhandPaddleActive = false;

    if (!replayPlaying_ && !rewindPlaying_ && !rewindFrozen_) {
        // Time Slow (gatilho esquerdo) + SUPERHOT Time + Hero Time (gatilho direito) + Ball Speed Scale
        const float ballSpd = Clamp(settings.ballSpeedScale, 0.50f, 1.20f);
        float simDt = dt * ballSpd;
        const bool inActiveBallPlay =
            !uiBlocksGameplay && ball_.active && !ball_.heldForServe && match_.phase != RallyPhase::WaitingForServe;
        if (inActiveBallPlay) {
            const bool infiniteSlow = (settings.slowMoMode >= 2);
            const float slowDrainRate = infiniteSlow ? 0.0f : ((settings.slowMoMode == 1) ? 0.08f : 0.28f);
            // Time Slow em TOGGLE: 1 clique no gatilho (de cima) da mao secundaria liga, outro desliga
            if (offHand.tracked && offHand.triggerJustPressed) {
                slowMoToggled_ = !slowMoToggled_;
            }
            if (slowMoToggled_ && !(infiniteSlow || match_.slowMoCharge > 0.04f)) {
                slowMoToggled_ = false; // carga esgotada: desliga sozinho
            }
            if (slowMoToggled_) {
                match_.slowMoActive = true;
                if (infiniteSlow) {
                    match_.slowMoCharge = 1.0f;
                } else {
                    match_.slowMoCharge = std::max(0.0f, match_.slowMoCharge - dt * slowDrainRate);
                }
                simDt = dt * 0.28f * std::min(ballSpd, 1.0f);
            } else {
                match_.slowMoActive = false;
                match_.slowMoCharge = std::min(1.0f, match_.slowMoCharge + dt * 0.16f);
            }

            // SUPERHOT: so o visual (manequins/cenario). O tempo NAO desacelera mais quando o jogador
            // fica parado - o unico slow-mo e o do gatilho esquerdo.
            superhotScaleSmooth_ = 1.0f;
            (void)hmdSpeed;
        } else {
            // BREAK GLASS: o slow-mo do gatilho pode ser ligado/desligado a qualquer momento e fica
            // ligado entre as bolas (vale para a bola do saque; as rebatidas voam em tempo normal)
            if (match_.mode == GameMode::TargetSmash && !uiBlocksGameplay && offHand.tracked &&
                offHand.triggerJustPressed) {
                slowMoToggled_ = !slowMoToggled_;
            }
            match_.slowMoActive = (match_.mode == GameMode::TargetSmash) && slowMoToggled_;
            superhotScaleSmooth_ = 1.0f;
            if (!uiBlocksGameplay) {
                // fim do rally/saque: proximo rally comeca em velocidade normal (no BREAK GLASS as bolas
                // caem sem parar, entao o slow-mo ligado continua valendo entre uma bola e outra)
                if (match_.mode != GameMode::TargetSmash) {
                    slowMoToggled_ = false;
                }
                match_.slowMoCharge = std::min(1.0f, match_.slowMoCharge + dt * 0.16f);
            }
        }

        // ULT INFINITA: carga sempre 100%; o gatilho direito liga/desliga o Hero Time sem limite de tempo
        // (o mesmo gatilho que lanca o saque nao desliga a ult enquanto a bola esta na mao)
        const bool heroToggleAllowed = !uiBlocksGameplay && domHand.triggerJustPressed &&
                                       !(ball_.active && ball_.heldForServe) &&
                                       (match_.phase != RallyPhase::WaitingForServe ||
                                        match_.mode == GameMode::TargetSmash);
        bool heroJustToggledOff = false;
        if (settings.infiniteHero) {
            match_.heroCharge = 1.0f;
            if (match_.heroTimeActive) {
                match_.heroTimeLeftSec = 5.5f;
                if (heroToggleAllowed) {
                    heroJustToggledOff = true;
                    match_.heroTimeActive = false;
                    match_.heroTimeLeftSec = 0.0f;
                    SetBanner(match_, "HERO TIME OFF");
                }
            }
        } else if (match_.heroTimeActive && match_.heroTimeLeftSec > 5.5f) {
            match_.heroTimeLeftSec = 5.5f; // saiu do modo infinito: volta a contar normalmente
        }

        if (match_.heroTimeActive) {
            if (!uiBlocksGameplay && !settings.infiniteHero) {
                // no slow-mo o HERO TIME dura o mesmo "tempo de jogo" (a bola lenta ainda chega pegando fogo)
                match_.heroTimeLeftSec -= match_.slowMoActive ? dt * 0.28f : dt;
                if (match_.heroTimeLeftSec <= 0.0f) {
                    match_.heroTimeLeftSec = 0.0f;
                    match_.heroTimeActive = false;
                }
            }
        } else if (match_.heroCharge >= 0.99f && !uiBlocksGameplay && domHand.triggerJustPressed && !heroJustToggledOff) {
            ActivateHeroTime(settings, outAudioHaptics);
        }

        if (advancePaddleHistory) {
            aiPaddlePrev_ = aiPaddleCurr_;
        }
        if (match_.mode == GameMode::TargetSmash) {
            aiPaddleCurr_.pos = {0.0f, -10.0f, -10.0f};
            aiPaddleCurr_.linearVel = {};
            aiPaddleCurr_.angularVel = {};
            aiPaddlePrev_ = aiPaddleCurr_;
            aiAuraIntensity_ = 0.0f;
        } else if (!uiBlocksGameplay) {
            ai_.Update(simDt, ball_, match_, settings, aiPaddleCurr_, aiAuraIntensity_);
        } else {
            aiPaddleCurr_.linearVel = {};
            aiPaddleCurr_.angularVel = {};
        }

        const Vec3 hmdPosTable = tableTransform_.StageToTable(input.hmdPos);

        if (uiBlocksGameplay) {
            serveTriggerArmed_ = false;
            wasUiBlocked_ = true;
        } else {
            if (wasUiBlocked_) {
                serveTriggerArmed_ = false;
                wasUiBlocked_ = false;
            }

            // BREAK GLASS - botao X (de baixo, mao livre):
            //   TOQUE rapido  -> liga/desliga as BOLAS INFINITAS (caem devagar do ultimo ponto onde voce soltou)
            //   SEGURAR       -> a bola vem para a mao; ao SOLTAR ela sai com o movimento da mao (do seu jeito).
            //                    Com o infinito ligado, esse lugar vira o ponto de queda das proximas.
            if (match_.mode == GameMode::TargetSmash) {
                constexpr float kHoldToGrabSec = 0.22f;
                const HandInput& lockHand = settings.oneControllerMode ? domHand : offHand;
                const Hand lockHapticHand = settings.oneControllerMode ? settings.dominantHand
                    : (settings.dominantHand == Hand::Right ? Hand::Left : Hand::Right);
                const Vec3 handBallPos = lockHand.tracked
                    ? tableTransform_.StageToTable(lockHand.gripPos) + Vec3{0.0f, 0.06f, 0.0f}
                    : Vec3{};
                auto pulse = [&](float amp, float dur, float hz) {
                    HapticPulse hp{};
                    hp.hand = lockHapticHand;
                    hp.amplitude = amp;
                    hp.durationSec = dur;
                    hp.frequencyHz = hz;
                    PushHaptic(outAudioHaptics, hp);
                };
                const float gScale = (settings.glassDropSpeed == 0) ? 0.40f
                                   : (settings.glassDropSpeed == 1) ? 0.22f : 1.0f;

                if (lockHand.tracked && lockHand.primaryBtnJustPressed) {
                    glassXHoldSec_ = 0.0f;
                }
                if (glassXHoldSec_ >= 0.0f) {
                    if (lockHand.tracked && lockHand.primaryBtnDown) {
                        glassXHoldSec_ += dt;
                        if (!glassPlacing_ && glassXHoldSec_ >= kHoldToGrabSec) {
                            glassPlacing_ = true;
                            SetBanner(match_, "GOT THE BALL - RELEASE X TO DROP/THROW");
                            pulse(0.30f, 0.025f, 150.0f);
                        }
                    } else {
                        if (!glassPlacing_ && lockHand.tracked) {
                            // TOQUE rapido = "metralhadora de bolas": cada X joga uma bola NOVA para cima a
                            // partir da mao. As anteriores continuam no ar (sem limite de 1 bola).
                            const float tossH = 0.30f; // sobe ~30 cm acima da mao
                            const float vy = std::sqrt(2.0f * kGravity * gScale * tossH);
                            const Vec3 handVel = tableTransform_.StageToTableDir(lockHand.linearVel) * 0.35f;
                            SpawnGlassBall(handBallPos, Vec3{handVel.x, vy + std::max(0.0f, handVel.y), handVel.z}, gScale);
                            glassFeedTimer_ = 0.6f; // infinito: da tempo de bater a bola lancada antes da proxima
                            pulse(0.22f, 0.015f, 140.0f);
                        } else if (glassPlacing_ && lockHand.tracked) {
                            // Soltou a bola segurada: sai com a velocidade da mao (soltar = cai, jogar = voa)
                            glassPlacing_ = false;
                            Vec3 throwVel = tableTransform_.StageToTableDir(lockHand.linearVel);
                            const float tv = Length(throwVel);
                            if (tv > 8.0f) {
                                throwVel *= 8.0f / tv;
                            }
                            SpawnGlassBall(handBallPos, throwVel, gScale);
                            ball_.active = false;
                            ball_.heldForServe = false;
                            glassDropAnchorLast_ = handBallPos;
                            // o lugar onde soltou vira o ponto de queda das bolas infinitas
                            glassDropLocked_ = true;
                            glassDropAnchor_ = handBallPos;
                            glassDropAnchor_.y = Clamp(glassDropAnchor_.y, tableH + 0.10f, 2.20f);
                            SetBanner(match_, settings.glassInfinite ? "DROP POINT SET - INFINITE BALLS" : "YOUR BALL - HIT IT!");
                            pulse(0.40f, 0.030f, 170.0f);
                        } else {
                            glassPlacing_ = false;
                        }
                        glassXHoldSec_ = -1.0f;
                    }
                }
                if (glassPlacing_) {
                    // Bola presa na mao (as que ja estao no ar continuam), alimentador pausado
                    ball_.pos = handBallPos;
                    ball_.vel = {};
                    ball_.spinRadPerSec = {};
                    ball_.active = true;
                    ball_.heldForServe = true;
                    ExtinguishBallFire(ball_);
                    ClearTrail();
                    match_.phase = RallyPhase::WaitingForServe;
                    glassFeedTimer_ = 0.0f;
                }
            }

            if (match_.phase == RallyPhase::MatchOver) {
                match_.phaseTimerSec -= dt;
                const bool skip = (match_.phaseTimerSec < kMatchOverSec - 1.2f) &&
                                  (domHand.primaryBtnJustPressed || offHand.primaryBtnJustPressed ||
                                   domHand.triggerJustPressed);
                if (match_.phaseTimerSec <= 0.0f || skip) {
                    const uint16_t keepBestRally = match_.bestRally;
                    const float keepTop = match_.topSpeedKmh;
                    const bool playerWon = match_.playerSets > match_.aiSets;
                    ResetMatch(settings);
                    match_.bestRally = std::max(match_.bestRally, keepBestRally);
                    match_.topSpeedKmh = std::max(match_.topSpeedKmh, keepTop);
                    serveTriggerArmed_ = false; // o gatilho que pulou a tela nao lanca o saque
                    SetBanner(match_, playerWon ? "NEW MATCH! - YOUR SERVE" : "REMATCH! - YOUR SERVE");
                }
            } else if (match_.phase == RallyPhase::PointOver) {
                match_.phaseTimerSec -= dt;
                if (match_.phaseTimerSec <= 0.0f) {
                    match_.phase = RallyPhase::WaitingForServe;
                    aiServeTimer_ = kAiServeDelaySec;
                    machineFeedTimer_ = Clamp(settings.machineIntervalSec, 0.7f, 3.0f);
                    if (match_.mode == GameMode::TargetSmash) {
                        // mantem o banner (SHATTER/COMBO/LEVEL) - as bolas caem sem parar
                    } else {
                        // Mantem o resultado do ponto visivel enquanto o proximo saque ja e possivel
                        char resultBuf[64];
                        std::snprintf(resultBuf, sizeof(resultBuf), "%s", match_.statusBanner);
                        char bannerBuf[64];
                        std::snprintf(bannerBuf, sizeof(bannerBuf), "%.36s - %s", resultBuf,
                                      (match_.server == MatchSide::Player) ? "YOUR SERVE" : "AI SERVING");
                        SetBanner(match_, bannerBuf);
                    }
                }
            } else if (match_.phase == RallyPhase::WaitingForServe) {
                if (match_.mode == GameMode::TrainingMachine) {
                    machineFeedTimer_ -= dt;
                    if (machineFeedTimer_ <= 0.0f) {
                        LaunchTrainingBall(settings);
                        touchCounter_++;
                        machineFeedTimer_ = Clamp(settings.machineIntervalSec, 0.7f, 3.0f);
                    }
                } else if (match_.mode == GameMode::SmashPractice) {
                    machineFeedTimer_ -= dt;
                    if (machineFeedTimer_ <= 0.0f) {
                        LaunchSmashSetupBall(settings);
                        touchCounter_++;
                        machineFeedTimer_ = 0.85f;
                    }
                } else if (match_.mode == GameMode::TargetSmash && glassPlacing_) {
                    // segurando X: bola na mao, alimentador pausado
                } else if (match_.mode == GameMode::TargetSmash && !settings.glassInfinite) {
                    // infinito desligado: so a bola que voce pega segurando X
                    ball_.active = false;
                    ball_.heldForServe = false;
                } else if (match_.mode == GameMode::TargetSmash) {
                    // Bola infinita: cai sozinha do ponto de queda (ao lado da mao dominante ou travado com X)
                    ball_.active = false;
                    ball_.heldForServe = false;
                    // proxima bola cai quando nao ha nenhuma esperando raquetada
                    if (CountUnhitGlassBalls() == 0) {
                        glassFeedTimer_ -= dt;
                    }
                    if (glassFeedTimer_ <= 0.0f) {
                        const Vec3 drop = ComputeGlassDropPoint(hmdPosTable, tableH, settings);
                        glassDropAnchorLast_ = drop;
                        // Queda flutuante (so a bola; o resto do jogo segue em tempo normal)
                        const float gScale = (settings.glassDropSpeed == 0) ? 0.40f
                                           : (settings.glassDropSpeed == 1) ? 0.22f : 1.0f;
                        SpawnGlassBall(drop, Vec3{0.0f, 0.9f * std::sqrt(gScale), 0.0f}, gScale);
                        glassFeedTimer_ = 0.15f;
                    }
                } else if (match_.server == MatchSide::Player ||
                           match_.mode == GameMode::EndlessRally ||
                           match_.mode == GameMode::ServeBot) {
                    const bool useOffhand = (!settings.oneControllerMode && offHand.tracked);
                    const float sideSign = (settings.dominantHand == Hand::Right) ? -1.0f : 1.0f;
                    const Vec3 holdPosTable = useOffhand
                        ? (tableTransform_.StageToTable(offHand.gripPos) + Vec3{0.0f, 0.055f, 0.0f})
                        : Vec3{sideSign * 0.16f, tableH + 0.24f, kTableHalfLength + 0.22f};

                    ball_.pos = holdPosTable;
                    ball_.vel = {};
                    ball_.spinRadPerSec = {};
                    ball_.active = true;
                    ball_.heldForServe = true;
                    ExtinguishBallFire(ball_);
                    gFireEmberAccum = 0.0f;
                    ClearTrail();

                    const HandInput& serveHand = useOffhand ? offHand : domHand;
                    if (serveHand.triggerJustPressed) {
                        serveTriggerArmed_ = true;
                    }
                    const bool tossTriggered = (serveTriggerArmed_ && serveHand.triggerJustReleased) ||
                                               serveHand.primaryBtnJustPressed;

                    const Vec3 localBall = playerPaddleCurr_.rot.Normalized().Conjugate().RotateVec(ball_.pos - playerPaddleCurr_.pos);
                    const float nx = localBall.x / kPaddleRadiusX;
                    const float ny = localBall.y / kPaddleRadiusY;
                    const bool onPaddleBlade =
                        (std::fabs(localBall.z) <= kPaddleHalfThickness + kBallRadius + 0.008f) &&
                        ((nx * nx + ny * ny) <= 1.15f);
                    const bool directPaddleTouch = onPaddleBlade && (Length(playerPaddleCurr_.linearVel) > 1.25f);

                    if (tossTriggered) {
                        const Vec3 handThrowVel = useOffhand ? tableTransform_.StageToTableDir(offHand.linearVel) * 0.35f : Vec3{};
                        physics_.ResetBall(ball_, holdPosTable, Vec3{handThrowVel.x, 2.25f, handThrowVel.z}, {});
                        ExtinguishBallFire(ball_);
                        gFireEmberAccum = 0.0f;
                        match_.phase = RallyPhase::ServeToss;
                        match_.lastHitter = MatchSide::Player;
                        match_.netTouchedOnServe = false;
                        match_.bouncesOnCurrentSide = 0;
                        SetBanner(match_, "HIT THE BALL!");

                        HapticPulse tossHp{};
                        tossHp.hand = useOffhand ? (domIdx == 1 ? Hand::Left : Hand::Right) : settings.dominantHand;
                        tossHp.amplitude = 0.28f;
                        tossHp.durationSec = 0.015f;
                        tossHp.frequencyHz = 140.0f;
                        PushHaptic(outAudioHaptics, tossHp);
                    } else if (directPaddleTouch) {
                        physics_.ResetBall(ball_, holdPosTable, {}, {});
                        ExtinguishBallFire(ball_);
                        gFireEmberAccum = 0.0f;
                        match_.phase = RallyPhase::ServeToss;
                        match_.lastHitter = MatchSide::Player;
                        match_.netTouchedOnServe = false;
                        match_.bouncesOnCurrentSide = 0;
                    }
                } else {
                    // Saque da IA
                    aiServeTimer_ -= dt;
                    if (aiServeTimer_ <= 0.0f) {
                        ai_.LaunchAiServe(ball_, settings.tableHeight, settings);
                        touchCounter_++;
                        // Zera acumulador/cooldowns da fisica e valida a cinematica do saque
                        physics_.ResetBall(ball_, ball_.pos, ball_.vel, ball_.spinRadPerSec);
                        ExtinguishBallFire(ball_);
                        gFireEmberAccum = 0.0f;
                        ClearTrail();
                        match_.phase = RallyPhase::ServeBounceOwn;
                        match_.lastHitter = MatchSide::Ai;
                        match_.lastBounceSide = MatchSide::Ai;
                        match_.bouncesOnCurrentSide = 0;
                        match_.netTouchedOnServe = false;
                        SetBanner(match_, "RETURN THE SERVE!");

                        AudioTrigger trig{};
                        trig.cue = AudioCueType::PaddleHit;
                        trig.intensity = 0.55f;
                        trig.pan = ComputeSpatialPan(ball_.pos, hmdPosTable);
                        trig.distanceM = ComputeSpatialDistance(ball_.pos, hmdPosTable);
                        PushAudio(outAudioHaptics, trig);
                    }
                }
            }
        }

        offhandPaddleActive =
            settings.dualPaddleMode && !settings.oneControllerMode && offHand.tracked &&
            !(ball_.active && ball_.heldForServe) &&
            (match_.phase != RallyPhase::ServeToss);
        playerOffhandPaddleActive_ = offhandPaddleActive;

        if (!uiBlocksGameplay && ball_.active && !ball_.heldForServe) {
            const Vec3 prevBallPosTable = ball_.pos;
            ball_.pierceNet = ball_.onFire && match_.lastHitter == MatchSide::Player;
            // HERO MODE: so as bolas do JOGADOR tem fisica anime (as da IA seguem a fisica real)
            ball_.animePhysics = (match_.mode == GameMode::HeroMode) && match_.lastHitter == MatchSide::Player;
            const PhysicsStepResult stepRes = physics_.StepFrame(
                ball_,
                playerPaddlePrev_, playerPaddleCurr_,
                aiPaddlePrev_, aiPaddleCurr_,
                simDt,
                settings,
                offhandPaddleActive ? &playerOffhandPaddlePrev_ : nullptr,
                offhandPaddleActive ? &playerOffhandPaddleCurr_ : nullptr);

            physicsAdvancedLastFrame_ = (stepRes.substeps > 0);
            ProcessPhysicsEvents(stepRes, hmdPosTable, settings, outAudioHaptics);

            // Watchdog anti soft-lock: bola em jogo sem toque de raquete por muito tempo (parada na mesa,
            // presa na rede etc.) encerra o ponto/lancamento. Usa tempo de simulacao (slow-mo nao dispara).
            const bool ballInPlayPhase = (match_.phase == RallyPhase::ServeToss ||
                                          match_.phase == RallyPhase::ServeBounceOwn ||
                                          match_.phase == RallyPhase::ServeCrossNet ||
                                          match_.phase == RallyPhase::InRally);
            if (ball_.active && !ball_.heldForServe && ballInPlayPhase) {
                rallyIdleSec_ += simDt;
                if (rallyIdleSec_ >= 8.0f) {
                    rallyIdleSec_ = 0.0f;
                    if (match_.phase == RallyPhase::ServeToss) {
                        ball_.active = false;
                        ball_.heldForServe = false;
                        ExtinguishBallFire(ball_);
                        gFireEmberAccum = 0.0f;
                        ClearTrail();
                        match_.phase = RallyPhase::WaitingForServe;
                        SetBanner(match_, "TOSS AGAIN TO SERVE");
                    } else if (match_.mode == GameMode::TargetSmash) {
                        AwardPoint(MatchSide::Player, nullptr, settings, outAudioHaptics);
                    } else {
                        const MatchSide other = (match_.lastHitter == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player;
                        const bool validBounceOnOpp = (match_.lastBounceSide != match_.lastHitter) && (match_.bouncesOnCurrentSide >= 1);
                        const MatchSide winner = validBounceOnOpp ? match_.lastHitter : other;
                        AwardPoint(winner, (winner == MatchSide::Player) ? "POINT PLAYER!" : "BALL DEAD", settings, outAudioHaptics);
                    }
                }
            } else {
                rallyIdleSec_ = 0.0f;
            }

            if (match_.mode == GameMode::TargetSmash && !uiBlocksGameplay) {
                // alvos em tempo normal (o slow-mo do BREAK GLASS vale so para a bola do saque)
                UpdateTargets(dt * ballSpd, tableH, hmdPosTable, settings, outAudioHaptics);
            }

            if (match_.mode == GameMode::TargetSmash && ball_.active && !ball_.heldForServe) {
                const Vec3 ballPad{kBallRadius, kBallRadius, kBallRadius};
                for (uint32_t i = 0; i < kMaxBreakableTargets; ++i) {
                    BreakableTarget& tgt = targetsTable_[i];
                    if (!tgt.active) {
                        continue;
                    }
                    const Vec3 bMin = tgt.posStage - tgt.halfExtents - ballPad;
                    const Vec3 bMax = tgt.posStage + tgt.halfExtents + ballPad;
                    if (SegmentIntersectsAABB(prevBallPosTable, ball_.pos, bMin, bMax)) {
                        // Bola atravessa/desacelera conforme o objeto: balao quase nada, melancia segura muito
                        float damp = 0.80f;
                        switch (tgt.kind) {
                            case TargetKind::Balloon:    damp = 0.97f; break;
                            case TargetKind::Can:        damp = 0.85f; break;
                            case TargetKind::Watermelon: damp = 0.45f; break;
                            case TargetKind::WineGlass:
                            case TargetKind::LightBulb:  damp = 0.90f; break;
                            default: break;
                        }
                        ballBreakCombo_++;
                        const bool cleared = BreakTarget(i, ball_.vel, hmdPosTable, tableH, settings, outAudioHaptics, false);
                        ball_.vel *= damp;
                        if (cleared) {
                            break;
                        }
                    }
                }
            }

            // BREAK GLASS: nao espera a bola morrer sozinha - depois da tacada (ou se ninguem rebater)
            // encerra rapido e a proxima ja cai
            if (match_.mode == GameMode::TargetSmash && ball_.active && !ball_.heldForServe) {
                glassBallAirSec_ += simDt;
                const float limitSec = (match_.phase == RallyPhase::ServeToss) ? 4.5f : 1.4f;
                if (glassBallAirSec_ >= limitSec) {
                    AwardPoint(MatchSide::Player, nullptr, settings, outAudioHaptics);
                }
            }

            // Verifica limites externos da arena caso a bola saia da sala sem tocar o chao
            if (ball_.active && (std::fabs(ball_.pos.x) > 3.2f || std::fabs(ball_.pos.z) > 4.0f || ball_.pos.y < -0.5f)) {
                if (match_.mode == GameMode::TargetSmash) {
                    AwardPoint(MatchSide::Player, nullptr, settings, outAudioHaptics);
                } else {
                    const MatchSide other = (match_.lastHitter == MatchSide::Player) ? MatchSide::Ai : MatchSide::Player;
                    const bool validBounceOnOpp = (match_.lastBounceSide != match_.lastHitter) && (match_.bouncesOnCurrentSide >= 1);
                    const MatchSide winner = validBounceOnOpp ? match_.lastHitter : other;
                    AwardPoint(winner, (winner == MatchSide::Player) ? "POINT PLAYER!" : "OUT OF BOUNDS", settings, outAudioHaptics);
                }
            }
        }

        // BREAK GLASS: varias bolas independentes no ar. A que ainda espera a raquetada anda no
        // tempo do saque (slow-mo se ligado); depois de rebatida voa em tempo normal.
        if (match_.mode == GameMode::TargetSmash && !uiBlocksGameplay) {
            const float realBallDt = dt * ballSpd;
            const float serveBallDt = slowMoToggled_ ? dt * 0.28f * std::min(ballSpd, 1.0f) : realBallDt;
            UpdateGlassBalls(realBallDt, serveBallDt, tableH, hmdPosTable, settings, outAudioHaptics);
        }

        if (!ball_.active || ball_.heldForServe) {
            rallyIdleSec_ = 0.0f;
        }

        // Gravacao no ring buffer de Replay Instantaneo 3D
        if (!replayPlaying_ && !uiBlocksGameplay &&
            ball_.active && !ball_.heldForServe && match_.phase != RallyPhase::WaitingForServe) {
            ReplayFrame rf{};
            rf.ballPosTable = ball_.pos;
            rf.ballVelTable = ball_.vel;
            rf.aiPaddlePosTable = aiPaddleCurr_.pos;
            rf.aiPaddleRotTable = aiPaddleCurr_.rot;
            rf.playerPaddlePosTable = playerPaddleCurr_.pos;
            rf.playerPaddleRotTable = playerPaddleCurr_.rot;
            rf.dtSec = simDt;
            replayBuf_[replayWriteIdx_] = rf;
            gReplayFireBuf[replayWriteIdx_] = {ball_.onFire, ball_.fireIntensity};
            replayWriteIdx_ = (replayWriteIdx_ + 1) % kReplayCapacity;
            if (replayCount_ < kReplayCapacity) {
                replayCount_++;
            }
        }

        // Fogo continuo na bola (Hero Time): intensidade e brasas de rastro
        if (!uiBlocksGameplay && ball_.onFire && ball_.active && !ball_.heldForServe) {
            const float ballSpeed = Length(ball_.vel);
            if (ballSpeed >= 2.2f && ball_.pos.y >= 0.12f) {
                ball_.fireIntensity = 1.0f;
            } else {
                ball_.fireIntensity = std::max(0.0f, ball_.fireIntensity - dt * 2.2f);
                if (ball_.fireIntensity <= 0.01f) {
                    ExtinguishBallFire(ball_);
                }
            }

            if (ball_.onFire && ball_.fireIntensity > 0.05f) {
                static constexpr Vec4 kEmberColors[3] = {
                    {1.0f, 0.92f, 0.55f, 1.0f},
                    {1.0f, 0.55f, 0.08f, 1.0f},
                    {1.0f, 0.25f, 0.05f, 1.0f}
                };
                const float emberDt = std::max(simDt, dt * 0.35f);
                gFireEmberAccum += emberDt;
                int spawned = 0;
                const Vec3 velDir = Normalized(ball_.vel, {0.0f, 0.0f, -1.0f});
                while (gFireEmberAccum >= 0.028f && spawned < 2) {
                    gFireEmberAccum -= 0.028f;
                    ShatterShard& em = AcquireShardSlot(shardsTable_);
                    const Vec3 jitter{
                        (NextRand01() - 0.5f) * 0.022f,
                        (NextRand01() - 0.5f) * 0.022f,
                        (NextRand01() - 0.5f) * 0.022f
                    };
                    em.posStage = ball_.pos - velDir * (kBallRadius * 0.90f) + jitter;
                    em.velStage = -velDir * (0.40f + NextRand01() * 0.65f) + Vec3{
                        (NextRand01() - 0.5f) * 0.45f,
                        1.15f + NextRand01() * 0.70f,
                        (NextRand01() - 0.5f) * 0.45f
                    };
                    em.rot = Quat::FromEulerYXZ(NextRand01() * 2.0f * kPi, NextRand01() * kPi, NextRand01() * kPi);
                    em.angVel = {
                        (NextRand01() - 0.5f) * 20.0f,
                        (NextRand01() - 0.5f) * 20.0f,
                        (NextRand01() - 0.5f) * 20.0f
                    };
                    const Vec4 baseCol = kEmberColors[static_cast<uint32_t>(NextRand01() * 3.0f) % 3u];
                    em.color = {
                        baseCol.x,
                        baseCol.y,
                        baseCol.z,
                        Clamp(ball_.fireIntensity, 0.35f, 1.0f)
                    };
                    em.scale = 0.006f + NextRand01() * 0.005f;
                    em.ageSec = 0.0f;
                    em.maxAgeSec = 0.22f + NextRand01() * 0.13f;
                    em.active = true;
                    spawned++;
                }
                if (gFireEmberAccum > 0.056f) {
                    gFireEmberAccum = 0.0f;
                }
            } else {
                gFireEmberAccum = 0.0f;
            }
        } else if (!ball_.onFire || !ball_.active || ball_.heldForServe) {
            gFireEmberAccum = 0.0f;
        }

        // Atualiza telemetria continua de velocidade da bola
        match_.currentBallKmh = (ball_.active && !ball_.heldForServe) ? (Length(ball_.vel) * 3.6f) : 0.0f;
        match_.topSpeedKmh = std::max(match_.topSpeedKmh, match_.currentBallKmh);

        // Atualiza trilha da bola e speed lines estilo anime
        if (ball_.active && !ball_.heldForServe) {
            trailSampleAccum_ += simDt;
            if (trailSampleAccum_ >= 0.008f) {
                trailSampleAccum_ = 0.0f;
                trailTable_[trailHead_] = ball_.pos;
                trailHead_ = (trailHead_ + 1) % kMaxTrailPoints;
                if (trailCount_ < kMaxTrailPoints) {
                    trailCount_++;
                }
            }
            const float speedKmh = Length(ball_.vel) * 3.6f;
            if (speedKmh >= 65.0f) {
                const float target = Clamp((speedKmh - 65.0f) / 35.0f, 0.0f, 1.0f);
                speedLinesIntensity_ = std::max(speedLinesIntensity_, target);
            } else {
                speedLinesIntensity_ = std::max(0.0f, speedLinesIntensity_ - dt * 2.5f);
            }
        } else {
            speedLinesIntensity_ = std::max(0.0f, speedLinesIntensity_ - dt * 3.0f);
        }
    } else {
        playerOffhandPaddleActive_ = false;
        speedLinesIntensity_ = std::max(0.0f, speedLinesIntensity_ - dt * 3.0f);
    }

    // Preenche SceneRenderState em Stage Space
    outScene.tableTransform = tableTransform_;
    outScene.tableHeight = Clamp(settings.tableHeight, 0.65f, 0.90f);
    outScene.opponent = settings.opponent;
    // BREAK GLASS (TargetSmash): sempre no visual cristalino estilo SUPERHOT (galeria branca + vidro)
    outScene.visualPreset = (match_.mode == GameMode::TargetSmash) ? VisualPreset::SuperhotCrystal : settings.visualPreset;
    outScene.aiAuraIntensity = aiAuraIntensity_;
    outScene.speedLinesIntensity = settings.animeSpeedLines ? speedLinesIntensity_ : 0.0f;
    outScene.animeOutlines = settings.animeOutlines;
    outScene.animeSpeedLines = settings.animeSpeedLines;
    outScene.animeBallTrail = settings.animeBallTrail;
    outScene.activeServer = match_.server;
    outScene.matchPointDrama = IsMatchRulesMode(match_.mode) &&
        (match_.playerScore >= 10 || match_.aiScore >= 10 || match_.currentRally >= 8);

    outScene.playerPaddleStage = PaddleToStage(tableTransform_, playerPaddleCurr_);
    outScene.playerOffhandPaddleActive = offhandPaddleActive;
    outScene.playerOffhandPaddleStage = PaddleToStage(tableTransform_, playerOffhandPaddleCurr_);

    outScene.offhandVisible = (!settings.oneControllerMode && offHand.tracked);
    outScene.offhandPosStage = offHand.gripPos;
    outScene.offhandRotStage = offHand.gripRot;

    if (replayPlaying_ && replayCount_ >= 12) {
        const float clampedCursor = Clamp(replayPlayCursor_, 0.0f, static_cast<float>(replayCount_ - 1));
        const uint32_t i0 = static_cast<uint32_t>(clampedCursor);
        const uint32_t i1 = std::min(i0 + 1u, replayCount_ - 1u);
        const float alpha = clampedCursor - static_cast<float>(i0);

        const uint32_t ring0 = (replayWriteIdx_ + kReplayCapacity - replayCount_ + i0) % kReplayCapacity;
        const uint32_t ring1 = (replayWriteIdx_ + kReplayCapacity - replayCount_ + i1) % kReplayCapacity;
        const ReplayFrame& f0 = replayBuf_[ring0];
        const ReplayFrame& f1 = replayBuf_[ring1];

        const Vec3 ballPosTable = Lerp(f0.ballPosTable, f1.ballPosTable, alpha);
        const Vec3 ballVelTable = Lerp(f0.ballVelTable, f1.ballVelTable, alpha);
        const Vec3 aiPosTable = Lerp(f0.aiPaddlePosTable, f1.aiPaddlePosTable, alpha);
        const Quat aiRotTable = Quat::Slerp(f0.aiPaddleRotTable, f1.aiPaddleRotTable, alpha);
        const Vec3 playerPosTable = Lerp(f0.playerPaddlePosTable, f1.playerPaddlePosTable, alpha);
        const Quat playerRotTable = Quat::Slerp(f0.playerPaddleRotTable, f1.playerPaddleRotTable, alpha);

        const ReplayFireState& fs0 = gReplayFireBuf[ring0];
        const ReplayFireState& fs1 = gReplayFireBuf[ring1];

        outScene.ballStage = BallState{};
        outScene.ballStage.pos = tableTransform_.TableToStage(ballPosTable);
        outScene.ballStage.vel = tableTransform_.TableToStageDir(ballVelTable);
        outScene.ballStage.visualRot = tableTransform_.TableToStageRot(Quat::Identity());
        outScene.ballStage.active = true;
        outScene.ballStage.heldForServe = false;
        outScene.ballStage.onFire = fs0.onFire || fs1.onFire;
        outScene.ballStage.fireIntensity = outScene.ballStage.onFire
            ? Clamp(fs0.fireIntensity + (fs1.fireIntensity - fs0.fireIntensity) * alpha, 0.0f, 1.0f)
            : 0.0f;

        outScene.aiPaddleStage = aiPaddleCurr_;
        outScene.aiPaddleStage.pos = tableTransform_.TableToStage(aiPosTable);
        outScene.aiPaddleStage.rot = tableTransform_.TableToStageRot(aiRotTable);
        outScene.aiPaddleStage.linearVel = {};
        outScene.aiPaddleStage.angularVel = {};

        outScene.replayGhostPaddleStage = playerPaddleCurr_;
        outScene.replayGhostPaddleStage.pos = tableTransform_.TableToStage(playerPosTable);
        outScene.replayGhostPaddleStage.rot = tableTransform_.TableToStageRot(playerRotTable);
        outScene.replayGhostPaddleStage.linearVel = {};
        outScene.replayGhostPaddleStage.angularVel = {};
        outScene.replayGhostPaddleVisible = true;
        outScene.replayGhostHeroFire = outScene.ballStage.onFire;

        const uint32_t availHistory = i0 + 1u;
        const uint32_t histCount = std::min<uint32_t>(availHistory, kMaxTrailPoints - 1u);
        const uint32_t firstHist = availHistory - histCount;
        uint32_t outTrailIdx = 0;
        for (uint32_t k = 0; k < histCount; ++k) {
            const uint32_t ringK = (replayWriteIdx_ + kReplayCapacity - replayCount_ + firstHist + k) % kReplayCapacity;
            outScene.trailPointsStage[outTrailIdx++] = tableTransform_.TableToStage(replayBuf_[ringK].ballPosTable);
        }
        outScene.trailPointsStage[outTrailIdx++] = outScene.ballStage.pos;
        outScene.trailCount = outTrailIdx;
        outScene.trailSpinClass = SpinClass::Flat;
        outScene.animeBallTrail = true;

        outScene.trajectoryPreviewCount = 0;
        outScene.slowMoActive = false;
        outScene.heroTimeActive = false;
        match_.currentBallKmh = Length(ballVelTable) * 3.6f;
        SetBanner(match_, "REPLAY 0.3X - PRESS A TO SKIP");
    } else {
        outScene.replayGhostPaddleVisible = false;
        outScene.replayGhostHeroFire = false;
        outScene.ballStage = ball_;
        outScene.ballStage.pos = tableTransform_.TableToStage(ball_.pos);
        outScene.ballStage.vel = tableTransform_.TableToStageDir(ball_.vel);
        outScene.ballStage.spinRadPerSec = tableTransform_.TableToStageDir(ball_.spinRadPerSec);
        outScene.ballStage.visualRot = tableTransform_.TableToStageRot(ball_.visualRot);

        {
            // pulso visual da IA (identidade no contato: a fisica usa aiPaddleCurr_ sem o offset)
            PaddleState aiVis = aiPaddleCurr_;
            aiVis.rot = (aiPaddleCurr_.rot * ai_.WristVisualOffset()).Normalized();
            outScene.aiPaddleStage = PaddleToStage(tableTransform_, aiVis);
        }

        outScene.trailCount = trailCount_;
        outScene.trailSpinClass = ClassifyBallSpin(ball_.spinRadPerSec, ball_.vel);
        for (uint32_t i = 0; i < trailCount_; ++i) {
            // Ordem cronologica: indice 0 mais antigo, trailCount-1 mais recente
            const uint32_t ringIdx = (trailHead_ + kMaxTrailPoints - trailCount_ + i) % kMaxTrailPoints;
            outScene.trailPointsStage[i] = tableTransform_.TableToStage(trailTable_[ringIdx]);
        }

        outScene.slowMoActive = match_.slowMoActive;
        outScene.heroTimeActive = match_.heroTimeActive;

        // Preview de Trajetoria 3D ("Linha de Mira") durante o Time Slow
        if (match_.slowMoActive && ball_.active && !ball_.heldForServe) {
            Vec3 n = playerPaddleCurr_.rot.RotateVec({0.0f, 0.0f, -1.0f});
            if (n.z > 0.0f) {
                n = -n;
            }
            n = Normalized(n, {0.0f, 0.0f, -1.0f});

            const Vec3 vSwing = (Length(playerPaddleCurr_.linearVel) > 0.8f)
                ? playerPaddleCurr_.linearVel
                : (n * 4.5f + Vec3{0.0f, 1.2f, 0.0f});

            const Vec3 vRel = ball_.vel - vSwing;
            const float vn = std::min(Dot(vRel, n), -1.8f);
            Vec3 vOut = vSwing + (vRel - (1.0f + playerPaddleCurr_.restitution) * vn * n);
            if (match_.heroTimeActive) {
                vOut *= 1.32f;
            }
            const float outSpd = Length(vOut);
            if (outSpd > 52.0f) {
                vOut *= (52.0f / outSpd);
            }

            constexpr float kPreviewStepDt = 0.028f;
            constexpr int kPreviewSubsteps = 4;
            constexpr float kSubDt = kPreviewStepDt / static_cast<float>(kPreviewSubsteps);
            const float dragScale = Clamp(settings.airDragScale, 0.8f, 1.2f);
            const float dragK = (0.5f * kAirDensity * kBallDragCoeff * kBallArea * dragScale) / kBallMass;
            const float spinMult = Clamp(settings.spinMultiplier, 0.7f, 1.3f);
            const Vec3 simSpin = match_.heroTimeActive ? (ball_.spinRadPerSec * 1.25f) : ball_.spinRadPerSec;

            Vec3 simPos = ball_.pos;
            Vec3 simVel = vOut;
            outScene.trajectoryPreviewStage[0] = tableTransform_.TableToStage(simPos);
            uint32_t previewCount = 1;

            for (uint32_t pt = 1; pt < kMaxPreviewPoints; ++pt) {
                for (int sub = 0; sub < kPreviewSubsteps; ++sub) {
                    Vec3 acc{0.0f, -kGravity, 0.0f};
                    const float spd = Length(simVel);
                    if (spd > 1e-5f) {
                        acc -= (dragK * spd) * simVel;
                    }
                    acc += (kMagnusBaseFactor * spinMult) * Cross(simSpin, simVel);
                    simVel += acc * kSubDt;
                    simPos += simVel * kSubDt;

                    if (simVel.y < 0.0f &&
                        simPos.y - kBallRadius <= tableH &&
                        simPos.y >= tableH - kTableThickness - kBallRadius &&
                        std::fabs(simPos.x) <= kTableHalfWidth + 0.008f &&
                        std::fabs(simPos.z) <= kTableHalfLength + 0.008f) {
                        simPos.y = tableH + kBallRadius;
                        simVel.y = -simVel.y * 0.89f;
                        simVel.x *= 0.92f;
                        simVel.z *= 0.92f;
                    } else if (simVel.y < 0.0f && simPos.y < kBallRadius) {
                        simPos.y = kBallRadius;
                        simVel.y = -simVel.y * 0.65f;
                        simVel.x *= 0.85f;
                        simVel.z *= 0.85f;
                    }
                }
                outScene.trajectoryPreviewStage[previewCount++] = tableTransform_.TableToStage(simPos);
            }
            outScene.trajectoryPreviewCount = previewCount;
        } else {
            outScene.trajectoryPreviewCount = 0;
        }
    }

    outScene.sparks = sparks_;
    for (uint32_t i = 0; i < kMaxBreakableTargets; ++i) {
        outScene.targets[i] = targetsTable_[i];
        if (targetsTable_[i].active) {
            outScene.targets[i].posStage = tableTransform_.TableToStage(targetsTable_[i].posStage);
        }
    }
    for (uint32_t i = 0; i < kMaxShatterShards; ++i) {
        outScene.shards[i] = shardsTable_[i];
        if (shardsTable_[i].active) {
            outScene.shards[i].posStage = tableTransform_.TableToStage(shardsTable_[i].posStage);
            outScene.shards[i].velStage = tableTransform_.TableToStageDir(shardsTable_[i].velStage);
            outScene.shards[i].rot = tableTransform_.TableToStageRot(shardsTable_[i].rot);
            outScene.shards[i].angVel = tableTransform_.TableToStageDir(shardsTable_[i].angVel);
        }
    }
    outScene.hideOpponent = (match_.mode == GameMode::TargetSmash);
    outScene.glassBallCount = 0;
    if (match_.mode == GameMode::TargetSmash) {
        for (const auto& gb : glassBalls_) {
            if (!gb.active || outScene.glassBallCount >= SceneRenderState::kMaxGlassBalls) {
                continue;
            }
            SceneRenderState::GlassBallVis& v = outScene.glassBalls[outScene.glassBallCount++];
            v.ball = gb.ball;
            v.ball.pos = tableTransform_.TableToStage(gb.ball.pos);
            v.ball.vel = tableTransform_.TableToStageDir(gb.ball.vel);
            v.ball.spinRadPerSec = tableTransform_.TableToStageDir(gb.ball.spinRadPerSec);
            v.hit = gb.hit;
            v.trailCount = gb.trailCount;
            for (uint32_t k = 0; k < gb.trailCount; ++k) {
                v.trail[k] = tableTransform_.TableToStage(gb.trail[k]);
            }
        }
    }
    if (match_.mode == GameMode::TargetSmash && glassDropLocked_ && settings.glassInfinite) {
        const Vec3 a = tableTransform_.TableToStage(glassDropAnchor_);
        outScene.glassDropAnchor = {a.x, a.y, a.z, 1.0f};
    } else {
        outScene.glassDropAnchor = {};
    }

    // REWIND: grava instantaneos de gameplay a 30Hz (nunca com menu aberto, durante replay ou no fim da partida)
    if (match_.phase == RallyPhase::MatchOver) {
        ClearRewindBuffer();
    } else if (!uiBlocksGameplay && !replayPlaying_ && !rewindPlaying_ && !rewindFrozen_ && rewind_) {
        constexpr float kRewindPeriod = 1.0f / static_cast<float>(kRewindHz);
        rewind_->sampleAccum += dt;
        if (rewind_->sampleAccum >= kRewindPeriod || rewind_->count == 0) {
            rewind_->sampleAccum = std::min(std::max(0.0f, rewind_->sampleAccum - kRewindPeriod), kRewindPeriod);
            RecordRewindSnapshot();
        }
    }
    match_.rewindFxTimer = rewindFxTimer_;
    match_.rewindEventCount = rewindEventCount_;
    outScene.rewindFxTimer = rewindFxTimer_;
    outScene.rewindPlaying = rewindPlaying_;
    // REWIND: desenha o CAMINHO que a bola fez (da posicao atual ate o ponto de retomada); a bola
    // percorre esse rastro de tras para frente e ele vai sendo "consumido" ate o alvo
    outScene.rewindGhostCount = 0;
    if (rewindPlaying_ && rewind_ && rewind_->count > 0u) {
        // Bolinhas fantasma a cada N instantaneos (fixas no historico: a bola vai "engolindo" uma por uma
        // enquanto volta). Escala/opacidade afinam em cone ate o ponto onde o tempo vai congelar.
        const uint32_t cur = std::min<uint32_t>(static_cast<uint32_t>(std::max(0.0f, rewindCursor_)), rewind_->count - 1u);
        const uint32_t tgt = std::min(rewindTargetIdx_, cur);
        const uint32_t fullSpan = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(rewindCursorStart_)) - tgt);
        uint32_t step = 2u; // ~0.067 s entre bolinhas
        while (fullSpan / step >= SceneRenderState::kMaxRewindGhosts) ++step;
        uint32_t n = 0;
        // indices alinhados ao alvo (tgt, tgt+step, ...) para nao "escorregarem" enquanto o cursor anda
        const uint32_t firstK = (cur > tgt) ? (cur - tgt - 1u) / step : 0u;
        for (int64_t k = static_cast<int64_t>(firstK); k >= 0 && n < SceneRenderState::kMaxRewindGhosts; --k) {
            const uint32_t idx = tgt + static_cast<uint32_t>(k) * step;
            if (idx >= cur && idx != tgt) continue;
            const RewindSnapshot& sn = rewind_->snaps[RewindRingIndex(idx)];
            if (!sn.ball.active || sn.ball.heldForServe) continue;
            if (ball_.active && Length(sn.ball.pos - ball_.pos) < kBallRadius * 2.2f) continue; // sob a bola
            // t = 0 perto da bola atual -> 1 no alvo (fim do cone)
            const float t = static_cast<float>(cur - idx) / static_cast<float>(fullSpan);
            const float scale = Clamp(0.95f - 0.60f * t, 0.30f, 0.95f);
            const Vec3 p = tableTransform_.TableToStage(sn.ball.pos);
            outScene.rewindGhosts[n++] = {p.x, p.y, p.z, scale};
        }
        outScene.rewindGhostCount = n;

        // FUNIL da trajetoria: caminho continuo da bola atual ate o alvo (o renderer afina o tubo)
        uint32_t m = 0;
        if (ball_.active) {
            outScene.trajectoryPreviewStage[m++] = tableTransform_.TableToStage(ball_.pos);
        }
        const uint32_t span = cur - tgt;
        const uint32_t slots = kMaxPreviewPoints - m;
        for (uint32_t k = 0; k < slots && span > 0u; ++k) {
            const uint32_t idx = cur - static_cast<uint32_t>((static_cast<uint64_t>(span) * (k + 1u)) / slots);
            const RewindSnapshot& sn = rewind_->snaps[RewindRingIndex(idx)];
            if (!sn.ball.active || sn.ball.heldForServe) continue;
            outScene.trajectoryPreviewStage[m++] = tableTransform_.TableToStage(sn.ball.pos);
        }
        outScene.trajectoryPreviewCount = (m >= 2u) ? m : 0u;
    }
    outScene.rewindEventCount = rewindEventCount_;

    // Buracos na rede: brasa esfria em ~1.5 s; o buraco fecha nos ultimos 1.2 s de vida
    if (!uiBlocksGameplay) {
        for (uint32_t h = 0; h < netHoleCount_;) {
            netHoles_[h].age += dt;
            if (netHoles_[h].age >= kNetHoleLifeSec) {
                netHoles_[h] = netHoles_[--netHoleCount_];
            } else {
                ++h;
            }
        }
    }
    outScene.netHoleCount = netHoleCount_;
    for (uint32_t h = 0; h < netHoleCount_; ++h) {
        const NetHole& nh = netHoles_[h];
        const float closing = Clamp((kNetHoleLifeSec - nh.age) / 1.2f, 0.0f, 1.0f);
        const float grow = Clamp(nh.age / 0.08f, 0.35f, 1.0f); // abre num estalo
        outScene.netHoles[h] = {nh.x, nh.y, kNetHoleRadius * closing * grow, std::exp(-nh.age / 1.5f)};
    }

    match_.currentTargetWave = targetWave_;
    match_.replayAvailable = (replayCount_ >= 12);
    match_.replayPlaying = replayPlaying_;
    match_.myLastShotKmh = myLastShotKmh_;
    match_.myLastShotRpm = myLastShotRpm_;
    match_.myLastSpinClass = myLastSpin_;
    match_.myLastShotWasServe = myLastShotWasServe_;
    match_.myShotSerial = myShotSerial_;
    match_.sessionTopShotKmh = sessionTopShotKmh_;
    match_.sessionTopRpm = sessionTopRpm_;
    match_.sessionTopServeKmh = sessionTopServeKmh_;
    match_.sessionShots = sessionShots_;
    outMatch = match_;
}

} // namespace hpp
