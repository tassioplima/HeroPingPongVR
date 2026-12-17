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

inline bool IsMatchRulesMode(GameMode mode) {
    return mode == GameMode::Match || mode == GameMode::SuperhotTime;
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
    aiServeTimer_ = 0.85f;
    serveTriggerArmed_ = true;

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
        SetBanner(match_, "BREAK TARGETS! WAVE 1");
    } else if (match_.mode == GameMode::SuperhotTime) {
        SetBanner(match_, "SUPERHOT TIME - MOVE TO PLAY!");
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
        ball_.active = false;
        ball_.heldForServe = false;
        ExtinguishBallFire(ball_);
        gFireEmberAccum = 0.0f;
        ClearTrail();
        match_.currentRally = 0;
        match_.phase = RallyPhase::WaitingForServe;
        if (match_.mode == GameMode::SmashPractice) {
            machineFeedTimer_ = 0.85f;
            SetBanner(match_, (winner == MatchSide::Player)
                ? "NICE SMASH! NEXT BALL..."
                : "NEXT BALL INCOMING...");
        } else if (match_.mode == GameMode::ServeBot) {
            match_.server = MatchSide::Player;
            match_.phase = RallyPhase::PointOver;
            match_.phaseTimerSec = 0.45f;
            SetBanner(match_, (winner == MatchSide::Player)
                ? "GREAT SERVE! NEXT..."
                : "SERVE AGAIN! (BOT READY)");
        } else if (match_.mode == GameMode::TargetSmash) {
            match_.server = MatchSide::Player;
            match_.phase = RallyPhase::PointOver;
            match_.phaseTimerSec = 0.35f;
            if (reason) {
                SetBanner(match_, reason);
            }
        } else {
            machineFeedTimer_ = Clamp(s.machineIntervalSec, 0.7f, 3.0f);
            SetBanner(match_, (match_.mode == GameMode::TrainingMachine) ? "NEXT BALL INCOMING" : "RALLY ENDED - SERVE");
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
        if (winner == MatchSide::Player) {
            match_.playerSets++;
        } else {
            match_.aiSets++;
        }

        const uint8_t setsTarget = Clamp(static_cast<float>(s.setsToWin), 1.0f, 3.0f) > 2.0f ? 3 : s.setsToWin;
        if (match_.playerSets >= setsTarget || match_.aiSets >= setsTarget) {
            match_.phase = RallyPhase::MatchOver;
            match_.phaseTimerSec = 0.0f;
            const bool playerWonMatch = (match_.playerSets >= setsTarget);
            SetBanner(match_, playerWonMatch ? "VICTORY! HERO KENZAN!" : "DEFEAT - TRY AGAIN");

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
    } else {
        AdvanceServer(s);
        match_.phase = RallyPhase::PointOver;
        match_.phaseTimerSec = 1.35f;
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

void GameLogic::SpawnTargetWave(float tableHeight) {
    const float tableH = Clamp(tableHeight, 0.65f, 0.90f);
    for (auto& t : targetsTable_) {
        t.active = false;
    }
    targetBaseX_.fill(0.0f);

    uint32_t idx = 0;
    auto addTarget = [&](const Vec3& posTable, const Vec3& halfExtents, const Vec4& color, TargetKind kind, float phase) {
        if (idx >= kMaxBreakableTargets) {
            return;
        }
        BreakableTarget& t = targetsTable_[idx];
        t.posStage = posTable;
        t.halfExtents = halfExtents;
        t.color = color;
        t.kind = kind;
        t.active = true;
        t.bobPhase = phase;
        targetBaseX_[idx] = posTable.x;
        idx++;
    };

    // 3 Garrafas de vidro (verde-esmeralda, ambar, azul-cristal) sobre o tampo da mesa
    const Vec4 bottleColors[3] = {
        {0.14f, 0.88f, 0.44f, 0.88f},
        {0.96f, 0.62f, 0.12f, 0.88f},
        {0.18f, 0.74f, 1.00f, 0.88f}
    };
    const float bottleBaseX[3] = {-0.40f, 0.0f, 0.40f};
    for (int i = 0; i < 3; ++i) {
        const float bx = bottleBaseX[i] + (NextRand01() - 0.5f) * 0.10f;
        const float bz = -0.75f - NextRand01() * 0.47f;
        addTarget(
            {bx, tableH + 0.13f, bz},
            {0.048f, 0.13f, 0.048f},
            bottleColors[(i + static_cast<int>(targetWave_ - 1)) % 3],
            TargetKind::Bottle,
            NextRand01() * 2.0f * kPi);
    }

    // 2 Vasos (turquesa / coral / dourado) nas bordas/cantos da mesa
    const Vec4 vasePalette[3] = {
        {0.10f, 0.88f, 0.82f, 0.90f},
        {0.98f, 0.42f, 0.35f, 0.90f},
        {0.98f, 0.82f, 0.20f, 0.90f}
    };
    const float vaseBaseX[2] = {-0.59f, 0.59f};
    for (int i = 0; i < 2; ++i) {
        const float vx = vaseBaseX[i] + (NextRand01() - 0.5f) * 0.08f;
        const float vz = -1.08f - NextRand01() * 0.20f;
        addTarget(
            {vx, tableH + 0.14f, vz},
            {0.065f, 0.14f, 0.065f},
            vasePalette[(i + static_cast<int>(targetWave_ - 1)) % 3],
            TargetKind::Vase,
            NextRand01() * 2.0f * kPi);
    }

    // 2 Paineis de vidro flutuantes (ciano-cristal translucido)
    const float paneBaseX[2] = {-0.36f, 0.36f};
    for (int i = 0; i < 2; ++i) {
        const float px = paneBaseX[i] + (NextRand01() - 0.5f) * 0.12f;
        const float py = tableH + 0.45f + NextRand01() * 0.20f;
        const float pz = -1.25f - NextRand01() * 0.30f;
        addTarget(
            {px, py, pz},
            {0.15f, 0.13f, 0.022f},
            {0.48f, 0.92f, 1.00f, 0.58f},
            TargetKind::GlassPane,
            static_cast<float>(i) * kPi * 0.65f);
    }

    // 2 Miras Bullseye (vermelho/branco vibrante) em altura media/alta (movel nas ondas >= 2)
    const Vec4 bullseyeColors[2] = {
        {0.98f, 0.18f, 0.22f, 0.98f},
        {0.98f, 0.92f, 0.90f, 0.98f}
    };
    const float bullBaseX[2] = {-0.30f, 0.30f};
    for (int i = 0; i < 2; ++i) {
        const float mx = bullBaseX[i] + (NextRand01() - 0.5f) * 0.10f;
        const float my = tableH + 0.35f + NextRand01() * 0.37f;
        const float mz = -1.35f - NextRand01() * 0.30f;
        addTarget(
            {mx, my, mz},
            {0.125f, 0.125f, 0.025f},
            bullseyeColors[i],
            TargetKind::Bullseye,
            static_cast<float>(i) * kPi * 0.85f);
    }

    waveTargetCount_ = idx;
}

void GameLogic::SpawnShatterExplosion(const Vec3& posTable, const Vec3& ballVel, const Vec4& color, TargetKind kind) {
    constexpr uint32_t kShardsPerBreak = 12;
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
        const float burstSpeed = 1.4f + NextRand01() * 2.6f;

        sh.posStage = posTable + jitter;
        sh.velStage = ballVel * 0.32f + radial * burstSpeed + Vec3{0.0f, 1.0f + NextRand01() * 1.1f, 0.0f};
        sh.rot = Quat::FromEulerYXZ(NextRand01() * 2.0f * kPi, NextRand01() * kPi, NextRand01() * kPi);
        sh.angVel = {
            (NextRand01() - 0.5f) * 26.0f,
            (NextRand01() - 0.5f) * 26.0f,
            (NextRand01() - 0.5f) * 26.0f
        };
        const float tint = 0.85f + 0.30f * NextRand01();
        sh.color = {
            Clamp(color.x * tint, 0.0f, 1.0f),
            Clamp(color.y * tint, 0.0f, 1.0f),
            Clamp(color.z * tint, 0.0f, 1.0f),
            Clamp(std::max(color.w, 0.82f), 0.70f, 0.98f)
        };
        sh.scale = (kind == TargetKind::GlassPane)
            ? (0.032f + NextRand01() * 0.026f)
            : (0.024f + NextRand01() * 0.022f);
        sh.ageSec = 0.0f;
        sh.maxAgeSec = 1.15f + NextRand01() * 0.55f;
        sh.active = true;
    }
}

void GameLogic::ProcessPhysicsEvents(
    const PhysicsStepResult& res,
    const Vec3& hmdPosTable,
    const GameSettings& s,
    GameStepOutput& out)
{
    for (uint32_t i = 0; i < res.eventCount; ++i) {
        const PhysicsEvent& ev = res.events[i];
        const float pan = ComputeSpatialPan(ev.worldPosTable, hmdPosTable);
        const float dist = ComputeSpatialDistance(ev.worldPosTable, hmdPosTable);
        const Vec3 posStage = tableTransform_.TableToStage(ev.worldPosTable);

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
                    } else if (match_.mode == GameMode::Match && match_.bouncesOnCurrentSide == 0) {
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

                if (match_.mode == GameMode::Match &&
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
                    if (match_.phase == RallyPhase::ServeToss) {
                        AwardPoint(MatchSide::Player, nullptr, s, out);
                    }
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
                            aiServeTimer_ = 0.85f;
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
                    break;
                }

                if (match_.phase == RallyPhase::ServeBounceOwn) {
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
            for (uint32_t i = 0; i < kMaxBreakableTargets; ++i) {
                BreakableTarget& tgt = targetsTable_[i];
                if (!tgt.active) {
                    continue;
                }
                const float rate = 1.4f + 0.25f * static_cast<float>(targetWave_ - 1);
                tgt.bobPhase += dt * rate;
                if (tgt.kind == TargetKind::Bullseye && targetWave_ >= 2) {
                    const float amp = Clamp(0.18f + 0.04f * static_cast<float>(targetWave_ - 2), 0.18f, 0.40f);
                    tgt.posStage.x = Clamp(targetBaseX_[i] + std::sin(tgt.bobPhase) * amp, -0.78f, 0.78f);
                }
            }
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
    playerPaddlePrev_ = playerPaddleCurr_;
    if (domHand.tracked) {
        playerPaddleCurr_ = ComputePlayerPaddleFromHand(domHand, settings.dominantHand, settings);
    } else {
        playerPaddleCurr_.linearVel = {};
        playerPaddleCurr_.angularVel = {};
    }

    playerOffhandPaddlePrev_ = playerOffhandPaddleCurr_;
    if (!settings.oneControllerMode && offHand.tracked) {
        playerOffhandPaddleCurr_ = ComputePlayerPaddleFromHand(offHand, offhandHand, settings);
    } else {
        playerOffhandPaddleCurr_.linearVel = {};
        playerOffhandPaddleCurr_.angularVel = {};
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

    bool offhandPaddleActive = false;

    if (!replayPlaying_) {
        // Time Slow (gatilho esquerdo) + SUPERHOT Time + Hero Time (gatilho direito) + Ball Speed Scale
        const float ballSpd = Clamp(settings.ballSpeedScale, 0.50f, 1.20f);
        float simDt = dt * ballSpd;
        const bool inActiveBallPlay =
            !uiBlocksGameplay && ball_.active && !ball_.heldForServe && match_.phase != RallyPhase::WaitingForServe;
        if (inActiveBallPlay) {
            const bool infiniteSlow = (settings.slowMoMode >= 2);
            const float slowDrainRate = infiniteSlow ? 0.0f : ((settings.slowMoMode == 1) ? 0.08f : 0.28f);
            if (offHand.tracked && offHand.trigger >= 0.45f && (infiniteSlow || match_.slowMoCharge > 0.04f)) {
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

            if (match_.mode == GameMode::SuperhotTime) {
                const float domSpeed = domHand.tracked ? Length(domHand.linearVel) : 0.0f;
                const float offSpeed = offHand.tracked ? Length(offHand.linearVel) : 0.0f;
                const float moveSpeed = std::max({domSpeed, offSpeed, hmdSpeed});
                const float targetScale = Clamp(0.14f + moveSpeed * 0.45f, 0.14f, 1.0f);
                const float smoothAlpha = 1.0f - std::exp(-dt * 14.0f);
                superhotScaleSmooth_ = Clamp(
                    superhotScaleSmooth_ + (targetScale - superhotScaleSmooth_) * smoothAlpha,
                    0.14f,
                    1.0f);
                simDt = std::min(simDt, dt * superhotScaleSmooth_ * ballSpd);
            } else {
                superhotScaleSmooth_ = 0.14f;
            }
        } else {
            match_.slowMoActive = false;
            superhotScaleSmooth_ = 0.14f;
            if (!uiBlocksGameplay) {
                match_.slowMoCharge = std::min(1.0f, match_.slowMoCharge + dt * 0.16f);
            }
        }

        if (match_.heroTimeActive) {
            if (!uiBlocksGameplay) {
                match_.heroTimeLeftSec -= dt;
                if (match_.heroTimeLeftSec <= 0.0f) {
                    match_.heroTimeLeftSec = 0.0f;
                    match_.heroTimeActive = false;
                }
            }
        } else if (match_.heroCharge >= 0.99f && !uiBlocksGameplay && domHand.triggerJustPressed) {
            match_.heroTimeActive = true;
            match_.heroTimeLeftSec = 5.5f;
            match_.heroCharge = 0.0f;
            speedLinesIntensity_ = std::max(speedLinesIntensity_, 0.85f);
            SetBanner(match_, "HERO TIME ATIVADO! +35% POWER!");

            AudioTrigger heroTrig{};
            heroTrig.cue = AudioCueType::SmashImpact;
            heroTrig.intensity = 0.95f;
            heroTrig.pan = 0.0f;
            heroTrig.distanceM = 0.8f;
            heroTrig.sweetSpot = 1.0f;
            PushAudio(outAudioHaptics, heroTrig);

            HapticPulse heroHp{};
            heroHp.hand = settings.dominantHand;
            heroHp.amplitude = 0.85f;
            heroHp.durationSec = 0.045f;
            heroHp.frequencyHz = 200.0f;
            PushHaptic(outAudioHaptics, heroHp);
        }

        aiPaddlePrev_ = aiPaddleCurr_;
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

            if (match_.phase == RallyPhase::PointOver) {
                match_.phaseTimerSec -= dt;
                if (match_.phaseTimerSec <= 0.0f) {
                    match_.phase = RallyPhase::WaitingForServe;
                    aiServeTimer_ = 0.85f;
                    machineFeedTimer_ = Clamp(settings.machineIntervalSec, 0.7f, 3.0f);
                    if (match_.mode == GameMode::TargetSmash) {
                        char bannerBuf[64];
                        std::snprintf(bannerBuf, sizeof(bannerBuf), "WAVE %u - SHOOT!", targetWave_);
                        SetBanner(match_, bannerBuf);
                    } else if (match_.mode == GameMode::SuperhotTime) {
                        SetBanner(match_, (match_.server == MatchSide::Player)
                            ? "SUPERHOT TIME - MOVE TO PLAY!"
                            : "SUPERHOT TIME - AI SERVING...");
                    } else {
                        SetBanner(match_, (match_.server == MatchSide::Player) ? "YOUR SERVE" : "AI SERVING...");
                    }
                }
            } else if (match_.phase == RallyPhase::WaitingForServe) {
                if (match_.mode == GameMode::TrainingMachine) {
                    machineFeedTimer_ -= dt;
                    if (machineFeedTimer_ <= 0.0f) {
                        LaunchTrainingBall(settings);
                        machineFeedTimer_ = Clamp(settings.machineIntervalSec, 0.7f, 3.0f);
                    }
                } else if (match_.mode == GameMode::SmashPractice) {
                    machineFeedTimer_ -= dt;
                    if (machineFeedTimer_ <= 0.0f) {
                        LaunchSmashSetupBall(settings);
                        machineFeedTimer_ = 0.85f;
                    }
                } else if (match_.server == MatchSide::Player ||
                           match_.mode == GameMode::EndlessRally ||
                           match_.mode == GameMode::ServeBot ||
                           match_.mode == GameMode::TargetSmash) {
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
            const PhysicsStepResult stepRes = physics_.StepFrame(
                ball_,
                playerPaddlePrev_, playerPaddleCurr_,
                aiPaddlePrev_, aiPaddleCurr_,
                simDt,
                settings,
                offhandPaddleActive ? &playerOffhandPaddlePrev_ : nullptr,
                offhandPaddleActive ? &playerOffhandPaddleCurr_ : nullptr);

            ProcessPhysicsEvents(stepRes, hmdPosTable, settings, outAudioHaptics);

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
                        tgt.active = false;
                        targetsDestroyed_++;
                        match_.playerScore += 100;
                        match_.currentRally++;
                        match_.bestRally = std::max(match_.bestRally, match_.currentRally);

                        SpawnShatterExplosion(tgt.posStage, ball_.vel, tgt.color, tgt.kind);
                        SpawnSpark(
                            tableTransform_.TableToStage(tgt.posStage),
                            tableTransform_.TableToStageDir({0.0f, 0.4f, 1.0f}),
                            tgt.color,
                            1.6f);

                        const float ballSpeed = Length(ball_.vel);
                        AudioTrigger shatterTrig{};
                        shatterTrig.cue = AudioCueType::GlassShatter;
                        shatterTrig.intensity = Clamp(0.55f + ballSpeed / 22.0f, 0.55f, 1.0f);
                        shatterTrig.pan = ComputeSpatialPan(tgt.posStage, hmdPosTable);
                        shatterTrig.distanceM = ComputeSpatialDistance(tgt.posStage, hmdPosTable);
                        shatterTrig.sweetSpot = 1.0f;
                        PushAudio(outAudioHaptics, shatterTrig);

                        HapticPulse hp{};
                        hp.hand = settings.dominantHand;
                        hp.amplitude = 0.72f;
                        hp.durationSec = 0.035f;
                        hp.frequencyHz = 210.0f;
                        PushHaptic(outAudioHaptics, hp);

                        ball_.vel *= 0.80f;

                        uint32_t remaining = 0;
                        for (uint32_t j = 0; j < kMaxBreakableTargets; ++j) {
                            if (targetsTable_[j].active) {
                                remaining++;
                            }
                        }

                        const uint32_t waveTotal = (waveTargetCount_ > 0) ? waveTargetCount_ : 1u;
                        const uint32_t waveBroken = (waveTotal > remaining) ? (waveTotal - remaining) : waveTotal;
                        char bannerBuf[64];
                        std::snprintf(bannerBuf, sizeof(bannerBuf), "SHATTER! %u/%u (WAVE %u)",
                                      waveBroken, waveTotal, targetWave_);
                        SetBanner(match_, bannerBuf);

                        if (remaining == 0) {
                            targetWave_++;
                            AudioTrigger waveTrig{};
                            waveTrig.cue = AudioCueType::MatchVictory;
                            waveTrig.intensity = 0.95f;
                            waveTrig.pan = 0.0f;
                            waveTrig.distanceM = 1.0f;
                            PushAudio(outAudioHaptics, waveTrig);

                            SetBanner(match_, "WAVE CLEAR! NEXT WAVE!");
                            SpawnTargetWave(tableH);
                            break;
                        }
                    }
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
    outScene.visualPreset = settings.visualPreset;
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

        outScene.aiPaddleStage = PaddleToStage(tableTransform_, aiPaddleCurr_);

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

    match_.currentTargetWave = targetWave_;
    match_.replayAvailable = (replayCount_ >= 12);
    match_.replayPlaying = replayPlaying_;
    outMatch = match_;
}

} // namespace hpp
