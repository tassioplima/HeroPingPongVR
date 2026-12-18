#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace hpp {

// ============================================================================
// Constantes Fisicas & Limites do Motor
// ============================================================================
inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kGravity = 9.81f;
inline constexpr float kPhysicsDt = 1.0f / 480.0f;
inline constexpr int32_t kMaxPhysicsSubsteps = 12;

// Dimensoes oficiais ITTF (metros, kg)
inline constexpr float kTableHalfWidth = 0.7625f;
inline constexpr float kTableHalfLength = 1.370f;
inline constexpr float kTableThickness = 0.025f;
inline constexpr float kDefaultTableHeight = 0.760f;
inline constexpr float kNetHeight = 0.1525f;
inline constexpr float kNetHalfWidth = 0.9150f;
inline constexpr float kNetThickness = 0.008f;

inline constexpr float kBallRadius = 0.020f;
inline constexpr float kBallMass = 0.0027f;
inline constexpr float kBallInertia = (2.0f / 3.0f) * kBallMass * kBallRadius * kBallRadius;
inline constexpr float kAirDensity = 1.225f;
inline constexpr float kBallArea = kPi * kBallRadius * kBallRadius;
inline constexpr float kBallDragCoeff = 0.47f;
inline constexpr float kMagnusBaseFactor = 0.0029f;

inline constexpr float kPaddleRadiusX = 0.075f;
inline constexpr float kPaddleRadiusY = 0.079f;
inline constexpr float kPaddleHalfThickness = 0.007f;

inline constexpr uint32_t kMaxTrailPoints = 24;
inline constexpr uint32_t kMaxPreviewPoints = 20;
inline constexpr uint32_t kMaxImpactSparks = 8;
inline constexpr uint32_t kMaxBreakableTargets = 16; // <= 16 (mascara de 16 bits no snapshot do rewind)
inline constexpr uint32_t kMaxShatterShards = 48;
inline constexpr uint32_t kMaxFrameEvents = 16;
inline constexpr uint32_t kMaxAudioTriggers = 32;
inline constexpr uint32_t kMaxUiQuads = 512;
inline constexpr uint32_t kMaxUiLines = 32;

// ============================================================================
// Matematica 3D Inline (Column-Major OpenGL ES / OpenXR Right-Handed Y-Up)
// ============================================================================
struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}

    constexpr Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator-() const { return {-x, -y, -z}; }
    constexpr Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
};

inline constexpr Vec3 operator*(float s, const Vec3& v) { return v * s; }

inline constexpr float Dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline constexpr Vec3 Cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline constexpr float LengthSq(const Vec3& v) { return Dot(v, v); }
inline float Length(const Vec3& v) { return std::sqrt(LengthSq(v)); }

inline Vec3 Normalized(const Vec3& v, const Vec3& fallback = {0.0f, 1.0f, 0.0f}) {
    const float lenSq = LengthSq(v);
    if (lenSq < 1e-10f) return fallback;
    const float inv = 1.0f / std::sqrt(lenSq);
    return v * inv;
}

inline constexpr Vec3 Lerp(const Vec3& a, const Vec3& b, float t) {
    return a + (b - a) * t;
}

inline float Clamp(float v, float lo, float hi) {
    return std::max(lo, std::min(hi, v));
}

struct Vec4 {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    static constexpr Quat Identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }

    Quat Normalized() const {
        const float n = std::sqrt(x * x + y * y + z * z + w * w);
        if (n < 1e-8f) return Identity();
        const float inv = 1.0f / n;
        return {x * inv, y * inv, z * inv, w * inv};
    }

    constexpr Quat Conjugate() const { return {-x, -y, -z, w}; }

    constexpr Quat operator*(const Quat& r) const {
        return {
            w * r.x + x * r.w + y * r.z - z * r.y,
            w * r.y - x * r.z + y * r.w + z * r.x,
            w * r.z + x * r.y - y * r.x + z * r.w,
            w * r.w - x * r.x - y * r.y - z * r.z
        };
    }

    Vec3 RotateVec(const Vec3& v) const {
        const Vec3 qv{x, y, z};
        const Vec3 t = 2.0f * Cross(qv, v);
        return v + w * t + Cross(qv, t);
    }

    static Quat FromAxisAngle(const Vec3& axis, float rad) {
        const Vec3 n = hpp::Normalized(axis, {0.0f, 1.0f, 0.0f});
        const float half = 0.5f * rad;
        const float s = std::sin(half);
        return {n.x * s, n.y * s, n.z * s, std::cos(half)};
    }

    static Quat FromEulerYXZ(float yawRad, float pitchRad, float rollRad) {
        const Quat qy = FromAxisAngle({0.0f, 1.0f, 0.0f}, yawRad);
        const Quat qx = FromAxisAngle({1.0f, 0.0f, 0.0f}, pitchRad);
        const Quat qz = FromAxisAngle({0.0f, 0.0f, 1.0f}, rollRad);
        return (qy * qx * qz).Normalized();
    }

    static Quat Slerp(const Quat& a, const Quat& b, float t) {
        Quat qa = a.Normalized();
        Quat qb = b.Normalized();
        float dot = qa.x * qb.x + qa.y * qb.y + qa.z * qb.z + qa.w * qb.w;
        if (dot < 0.0f) {
            qb = {-qb.x, -qb.y, -qb.z, -qb.w};
            dot = -dot;
        }
        if (dot > 0.9995f) {
            return Quat{
                qa.x + (qb.x - qa.x) * t,
                qa.y + (qb.y - qa.y) * t,
                qa.z + (qb.z - qa.z) * t,
                qa.w + (qb.w - qa.w) * t
            }.Normalized();
        }
        const float theta0 = std::acos(Clamp(dot, -1.0f, 1.0f));
        const float theta = theta0 * t;
        const float sinTheta = std::sin(theta);
        const float sinTheta0 = std::sin(theta0);
        const float s0 = std::cos(theta) - dot * sinTheta / sinTheta0;
        const float s1 = sinTheta / sinTheta0;
        return {
            s0 * qa.x + s1 * qb.x,
            s0 * qa.y + s1 * qb.y,
            s0 * qa.z + s1 * qb.z,
            s0 * qa.w + s1 * qb.w
        };
    }
};

struct Mat4 {
    float m[16]{};

    static constexpr Mat4 Identity() {
        Mat4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }

    Mat4 operator*(const Mat4& b) const {
        Mat4 r{};
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                r.m[col * 4 + row] =
                    m[0 * 4 + row] * b.m[col * 4 + 0] +
                    m[1 * 4 + row] * b.m[col * 4 + 1] +
                    m[2 * 4 + row] * b.m[col * 4 + 2] +
                    m[3 * 4 + row] * b.m[col * 4 + 3];
            }
        }
        return r;
    }

    static Mat4 TRS(const Vec3& pos, const Quat& rot, const Vec3& scale = {1.0f, 1.0f, 1.0f}) {
        const Quat q = rot.Normalized();
        const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

        Mat4 r{};
        r.m[0]  = (1.0f - 2.0f * (yy + zz)) * scale.x;
        r.m[1]  = (2.0f * (xy + wz)) * scale.x;
        r.m[2]  = (2.0f * (xz - wy)) * scale.x;
        r.m[3]  = 0.0f;

        r.m[4]  = (2.0f * (xy - wz)) * scale.y;
        r.m[5]  = (1.0f - 2.0f * (xx + zz)) * scale.y;
        r.m[6]  = (2.0f * (yz + wx)) * scale.y;
        r.m[7]  = 0.0f;

        r.m[8]  = (2.0f * (xz + wy)) * scale.z;
        r.m[9]  = (2.0f * (yz - wx)) * scale.z;
        r.m[10] = (1.0f - 2.0f * (xx + yy)) * scale.z;
        r.m[11] = 0.0f;

        r.m[12] = pos.x;
        r.m[13] = pos.y;
        r.m[14] = pos.z;
        r.m[15] = 1.0f;
        return r;
    }

    static Mat4 ViewFromPose(const Vec3& pos, const Quat& rot) {
        const Quat invQ = rot.Normalized().Conjugate();
        const Vec3 invP = invQ.RotateVec(-pos);
        return TRS(invP, invQ);
    }

    static Mat4 PerspectiveFromXrFov(float angleLeft, float angleRight,
                                     float angleUp, float angleDown,
                                     float zNear, float zFar) {
        const float tanLeft = std::tan(angleLeft);
        const float tanRight = std::tan(angleRight);
        const float tanDown = std::tan(angleDown);
        const float tanUp = std::tan(angleUp);

        const float tanW = tanRight - tanLeft;
        const float tanH = tanUp - tanDown;
        if (!std::isfinite(tanW) || !std::isfinite(tanH) || tanW <= 1e-5f || tanH <= 1e-5f || zFar <= zNear) {
            return Identity();
        }

        Mat4 r{};
        r.m[0] = 2.0f / tanW;
        r.m[5] = 2.0f / tanH;
        r.m[8] = (tanRight + tanLeft) / tanW;
        r.m[9] = (tanUp + tanDown) / tanH;
        r.m[10] = -(zFar + zNear) / (zFar - zNear);
        r.m[11] = -1.0f;
        r.m[14] = -(2.0f * zFar * zNear) / (zFar - zNear);
        return r;
    }
};

// ============================================================================
// Enums de Configuracao, OpenXR, Visual Anime, Jogo e Audio
// ============================================================================
enum class Hand : uint8_t { Left = 0, Right = 1 };

enum class FoveationMode : uint8_t {
    Off = 0,
    Low = 1,
    Medium = 2,
    High = 3,
    HighTop = 4,
    Dynamic = 5
};

enum class PerfLevel : uint8_t {
    PowerSavings = 0,
    SustainedLow = 1,
    SustainedHigh = 2,
    Boost = 3
};

enum class ColorSpaceMode : uint8_t {
    QuestNative = 0,
    Rec709 = 1
};

enum class VisualPreset : uint8_t {
    YuasaInk = 0,
    MangaBW = 1,
    TournamentClean = 2,
    SuperhotCrystal = 3
};

enum class GameMode : uint8_t {
    Match = 0,
    TrainingMachine = 1,
    EndlessRally = 2,
    SmashPractice = 3,
    ServeBot = 4,
    TargetSmash = 5,
    SuperhotTime = 6,
    HeroMode = 7       // partida com FISICA ANIME exagerada (spin absurdo, curvas e quiques impossiveis)
};

enum class TargetKind : uint8_t {
    Bottle = 0,
    Vase = 1,
    GlassPane = 2,
    Bullseye = 3,
    Can = 4,        // Lata de refrigerante (empilhavel em piramide)
    Balloon = 5,    // Balao de festa flutuando alto (estoura)
    WineGlass = 6,  // Taca de cristal
    LightBulb = 7,  // Lampada pendurada balancando no fio
    Watermelon = 8  // Melancia (explode em pedacos vermelhos)
};

enum class TargetMotion : uint8_t {
    Static = 0,
    SlideX = 1,    // desliza de um lado para o outro
    FloatY = 2,    // flutua (balao): sobe/desce + deriva lateral
    Pendulum = 3   // balanca pendurado num fio (lampada)
};

enum class BotReturnStyle : uint8_t {
    HighBall = 0,
    LowBall = 1,
    Mixed = 2
};

enum class OpponentId : uint8_t {
    Smile = 0,
    Peco = 1,
    Dragon = 2,
    Kong = 3
};

enum class BallFeedType : uint8_t {
    TopspinLoop = 0,
    BackspinChop = 1,
    FastDrive = 2,
    SidespinServe = 3,
    RandomMix = 4
};

enum class RubberType : uint8_t {
    Allround = 0,
    SpinMaster = 1,
    SpeedMonster = 2
};

enum class GripStyle : uint8_t {
    Shakehand = 0,
    Penhold = 1
};

enum class SpinClass : uint8_t {
    Flat = 0,
    Topspin = 1,
    Backspin = 2,
    Sidespin = 3
};

enum class RallyPhase : uint8_t {
    WaitingForServe = 0,
    ServeToss = 1,
    ServeBounceOwn = 2,
    ServeCrossNet = 3,
    InRally = 4,
    PointOver = 5,
    MatchOver = 6
};

enum class MatchSide : uint8_t {
    Player = 0,
    Ai = 1
};

enum class AudioCueType : uint8_t {
    PaddleHit = 0,
    TableBounce = 1,
    NetClip = 2,
    FloorBounce = 3,
    SmashImpact = 4,
    Heartbeat = 5,
    PointWin = 6,
    PointLose = 7,
    ServeLet = 8,
    UiHover = 9,
    UiClick = 10,
    MatchVictory = 11,
    GlassShatter = 12,
    HeroSparkFire = 13,
    SpinWhir = 14,
    Rewind = 15,       // Poder REWIND -3s: "fita rebobinando" (sweep descendente com flutter)
    BalloonPop = 16,   // estouro de balao (BREAK GLASS)
    MetalClank = 17,   // lata amassando/voando
    MelonSplat = 18    // melancia explodindo
};

// ============================================================================
// Capacidades Detectadas do Runtime OpenXR / Adreno 650
// ============================================================================
struct XrCapabilities {
    bool extRefreshRate = false;
    bool extFoveation = false;
    bool extFoveationConfig = false;
    bool extSwapchainUpdateState = false;
    bool extSwapchainUpdateStateGles = false;
    bool extPerfSettings = false;
    bool extColorSpace = false;
    bool extThermalQuery = false;
    bool extHandTracking = false;

    bool glMultiview2 = false;
    bool glMultiviewMsaaRtt = false;
    bool glExtMsaaRtt = false;
    int32_t maxGlSamples = 1;
    uint32_t recommendedWidth = 1440;
    uint32_t recommendedHeight = 1584;

    std::array<float, 8> supportedRefreshRates{};
    uint32_t supportedRefreshRateCount = 0;
    float currentRefreshRate = 72.0f;
};

// ============================================================================
// Settings Persistentes (Validados & Clampados)
// ============================================================================
struct GameSettings {
    // Performance Quest 2
    float refreshRateHz = 90.0f;       // 72, 80, 90, 120
    float resolutionScale = 1.0f;      // 0.8, 1.0, 1.2, 1.4
    uint8_t msaaSamples = 4;           // 1, 2, 4
    FoveationMode foveation = FoveationMode::HighTop;
    PerfLevel cpuLevel = PerfLevel::SustainedHigh;
    PerfLevel gpuLevel = PerfLevel::SustainedHigh;
    ColorSpaceMode colorSpace = ColorSpaceMode::QuestNative;

    // Visual Anime (Ping Pong the Animation)
    VisualPreset visualPreset = VisualPreset::YuasaInk;
    bool animeOutlines = true;
    bool animeSpeedLines = true;
    bool animeBallTrail = true;

    // Fisica & Mesa
    float tableHeight = kDefaultTableHeight; // [0.65, 0.90]
    float spinMultiplier = 1.0f;             // [0.7, 1.3]
    float airDragScale = 1.0f;               // [0.8, 1.2]
    float ballSpeedScale = 1.0f;             // [0.50, 1.20] velocidade global da bola
    uint8_t slowMoMode = 1;                  // 0=4s, 1=12s (LONG), 2=INFINITE
    bool autoHighlightReplay = true;         // Auto-replay 3D slow-mo em rallies epicos/smashes
    bool showShotHud = true;
    bool glassInfinite = false;              // BREAK GLASS: bolas caindo sozinhas sem parar (menu PLAY)
    uint8_t glassDropSpeed = 0;              // BREAK GLASS queda da bola: 0=SLOW 1=FLOAT 2=NORMAL
    bool infiniteHero = false;               // ULT infinita: Hero Time sempre 100%, gatilho direito liga/desliga                 // Painel km/h + RPM preso na visao (OFF = gravacao limpa p/ overlay no PC)
    bool oneControllerMode = false;

    // Raquete & Ergonomia
    Hand dominantHand = Hand::Right;
    GripStyle gripStyle = GripStyle::Shakehand;
    RubberType rubberType = RubberType::Allround;
    bool dualPaddleMode = false;             // Opcional: segunda raquete (ativar em PADDLE/PHY)
    bool handTrackingEnabled = true;         // Mao sem controles via XR_EXT_hand_tracking
    float gripPitchOffsetDeg = 0.0f;         // [-45.0, +45.0]
    float gripYawOffsetDeg = 0.0f;           // [-45.0, +45.0]
    float gripRollOffsetDeg = 0.0f;          // [-45.0, +45.0]

    // Audio & Haptica
    float masterVolume = 0.85f;              // [0.0, 1.0]
    float sfxVolume = 0.90f;                 // [0.0, 1.0]
    float musicVolume = 0.55f;               // [0.0, 1.0]
    bool musicEnabled = true;
    bool muteAudio = false;
    bool hapticsEnabled = true;

    // Jogo & Treino
    GameMode gameMode = GameMode::Match;
    OpponentId opponent = OpponentId::Smile;
    BallFeedType machineFeed = BallFeedType::TopspinLoop;
    BotReturnStyle botReturnStyle = BotReturnStyle::HighBall;
    float machineIntervalSec = 1.5f;         // [0.7, 3.0]
    uint8_t setsToWin = 2;                   // Melhor de 3 (2) ou 5 (3)
    float bestTopSpeedKmh = 0.0f;            // Recorde historico de velocidade (km/h)
    uint16_t bestRallyEver = 0;              // Recorde historico de rally
    uint32_t bestTargetWave = 0;             // Recorde historico de onda no Targets
};

// ============================================================================
// Entrada OpenXR -> Engine
// ============================================================================
struct HandInput {
    bool tracked = false;
    bool isHandTracked = false; // true quando rastreado sem controle (mao nua XR_EXT_hand_tracking)
    Vec3 gripPos{};
    Quat gripRot = Quat::Identity();
    Vec3 linearVel{};
    Vec3 angularVel{};
    bool velocityValid = false;

    Vec3 aimPos{};
    Quat aimRot = Quat::Identity();

    float trigger = 0.0f;
    float squeeze = 0.0f;
    float thumbstickY = 0.0f;
    bool triggerJustPressed = false;
    bool triggerJustReleased = false;
    bool primaryBtnJustPressed = false;   // A / X
    bool primaryBtnDown = false;          // A / X segurado
    bool secondaryBtnJustPressed = false; // B / Y
    bool menuJustPressed = false;
};

struct FrameInput {
    double predictedDisplayTimeSec = 0.0;
    float deltaTimeSec = 1.0f / 90.0f;
    bool sessionFocused = true;
    bool recenterRequested = false;
    Vec3 hmdPos{0.0f, 1.60f, 0.30f};
    Quat hmdRot = Quat::Identity();
    HandInput hands[2]{}; // [0]=Left, [1]=Right
};

// ============================================================================
// Transformacao Sala (Stage) <-> Mesa (Table Space)
// ============================================================================
struct TableTransform {
    Vec3 floorOriginStage{0.0f, 0.0f, -1.72f};
    float yawRad = 0.0f;

    Vec3 StageToTable(const Vec3& pStage) const {
        const Vec3 rel = pStage - floorOriginStage;
        const float c = std::cos(-yawRad);
        const float s = std::sin(-yawRad);
        return {rel.x * c + rel.z * s, rel.y, -rel.x * s + rel.z * c};
    }

    Vec3 StageToTableDir(const Vec3& dStage) const {
        const float c = std::cos(-yawRad);
        const float s = std::sin(-yawRad);
        return {dStage.x * c + dStage.z * s, dStage.y, -dStage.x * s + dStage.z * c};
    }

    Quat StageToTableRot(const Quat& qStage) const {
        return Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, -yawRad) * qStage;
    }

    Vec3 TableToStage(const Vec3& pTable) const {
        const float c = std::cos(yawRad);
        const float s = std::sin(yawRad);
        return {
            floorOriginStage.x + (pTable.x * c + pTable.z * s),
            floorOriginStage.y + pTable.y,
            floorOriginStage.z + (-pTable.x * s + pTable.z * c)
        };
    }

    Vec3 TableToStageDir(const Vec3& dTable) const {
        const float c = std::cos(yawRad);
        const float s = std::sin(yawRad);
        return {dTable.x * c + dTable.z * s, dTable.y, -dTable.x * s + dTable.z * c};
    }

    Quat TableToStageRot(const Quat& qTable) const {
        return Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, yawRad) * qTable;
    }
};

// ============================================================================
// Estado Fisico (Table Space) & Snapshot de Renderizacao (Stage Space)
// ============================================================================
struct PaddleState {
    Vec3 pos{};
    Quat rot = Quat::Identity();
    Vec3 linearVel{};
    Vec3 angularVel{};
    float restitution = 0.83f;
    float rubberFriction = 0.95f;
};

struct BallState {
    Vec3 pos{0.0f, 1.0f, 0.5f};
    Vec3 vel{};
    Vec3 spinRadPerSec{};
    Quat visualRot = Quat::Identity();
    bool active = false;
    bool heldForServe = false;
    bool onFire = false;
    float fireIntensity = 0.0f;
    // Hero Time + bola em chamas (minha raquetada): atravessa a rede abrindo um buraco queimado
    bool pierceNet = false;
    bool animePhysics = false; // HERO MODE: Magnus/spin/quique exagerados (so nas bolas do jogador)
    // BREAK GLASS: bola alimentada cai flutuando (gravidade reduzida so nela, sem slow-mo no resto);
    // volta a 1.0 na primeira raquetada
    float gravityScale = 1.0f;
};

enum class PhysicsEventType : uint8_t {
    None = 0,
    PaddleHitPlayer = 1,
    PaddleHitAi = 2,
    TableBouncePlayer = 3,
    TableBounceAi = 4,
    NetHit = 5,
    FloorHit = 6,
    NetPierce = 7   // bola de fogo (Hero Time) furou a rede e seguiu direto
};

struct PhysicsEvent {
    PhysicsEventType type = PhysicsEventType::None;
    Vec3 worldPosTable{};
    float impactSpeed = 0.0f;
    float tangentialSpeed = 0.0f;
    float spinRpm = 0.0f;
    float sweetSpot = 1.0f;
    float animeKick = 0.0f; // HERO MODE: velocidade (m/s) do "spin kick" exagerado no quique da mesa
};

struct ImpactSpark {
    Vec3 posStage{};
    Vec3 normalStage{0.0f, 1.0f, 0.0f};
    float ageSec = 0.0f;
    float maxAgeSec = 0.25f;
    Vec4 color{1.0f, 0.8f, 0.2f, 1.0f};
    float scale = 1.0f;
    bool active = false;
};

struct BreakableTarget {
    Vec3 posStage{};
    Vec3 halfExtents{0.05f, 0.12f, 0.05f};
    Vec4 color{0.15f, 0.85f, 0.70f, 0.85f};
    TargetKind kind = TargetKind::Bottle;
    bool active = false;
    float bobPhase = 0.0f;
    // Movimento/estrutura (BREAK GLASS com niveis)
    Vec3 basePos{};                    // posicao de repouso (coordenadas da mesa)
    TargetMotion motion = TargetMotion::Static;
    float motionAmp = 0.0f;            // metros (SlideX/FloatY) ou radianos (Pendulum)
    float motionRate = 1.0f;           // rad/s da fase
    float tiltRad = 0.0f;              // inclinacao visual em torno do eixo Z da mesa
    float cordLen = 0.0f;              // > 0: desenha fio (lampada: para cima, balao: para baixo)
    int8_t supportA = -1;              // alvos que sustentam este (piramide de latas)
    int8_t supportB = -1;
    bool falling = false;              // perdeu o apoio: cai e quebra ao bater na mesa
    float fallVel = 0.0f;
};

struct ShatterShard {
    Vec3 posStage{};
    Vec3 velStage{};
    Quat rot = Quat::Identity();
    Vec3 angVel{};
    Vec4 color{0.85f, 0.96f, 1.0f, 0.90f};
    float scale = 0.04f;
    float ageSec = 0.0f;
    float maxAgeSec = 1.4f;
    bool active = false;
};

struct MatchState {
    GameMode mode = GameMode::Match;
    OpponentId opponent = OpponentId::Smile;
    RallyPhase phase = RallyPhase::WaitingForServe;
    MatchSide server = MatchSide::Player;
    MatchSide lastHitter = MatchSide::Player;
    MatchSide lastBounceSide = MatchSide::Player;
    bool netTouchedOnServe = false;
    uint8_t bouncesOnCurrentSide = 0;

    uint16_t playerScore = 0;
    uint16_t aiScore = 0;
    uint8_t playerSets = 0;
    uint8_t aiSets = 0;
    // Cartao grande de fim de set / fim de partida (0 nada, 1 SET GANHO, 2 SET PERDIDO, 3 VITORIA, 4 DERROTA)
    uint8_t matchCard = 0;
    float matchCardTimerSec = 0.0f;
    char matchCardTitle[32] = "";
    char matchCardLine1[48] = "";
    char matchCardLine2[48] = "";
    // Aviso de ponto decisivo: 0 nada, 1 SET POINT seu, 2 MATCH POINT seu, 3 SET POINT IA, 4 MATCH POINT IA
    uint8_t pointAlert = 0;
    uint16_t currentRally = 0;
    uint16_t bestRally = 0;
    uint32_t trainingHits = 0;
    uint32_t trainingAttempts = 0;
    float phaseTimerSec = 0.0f;
    float currentBallKmh = 0.0f;
    float lastServeKmh = 0.0f;
    float topSpeedKmh = 0.0f;
    float recordCalloutTimerSec = 0.0f;
    char recordCallout[64] = "";
    float lastShotKmh = 0.0f;
    float lastShotRpm = 0.0f;
    SpinClass lastSpinClass = SpinClass::Flat;
    // HUD do jogador (so as MINHAS raquetadas) + recordes da sessao (ate fechar o jogo; exibidos no pause)
    float myLastShotKmh = 0.0f;
    float myLastShotRpm = 0.0f;
    SpinClass myLastSpinClass = SpinClass::Flat;
    bool myLastShotWasServe = false;
    uint32_t myShotSerial = 0;          // incrementa a cada raquetada minha (flash do HUD)
    float sessionTopShotKmh = 0.0f;
    float sessionTopRpm = 0.0f;
    float sessionTopServeKmh = 0.0f;
    uint32_t sessionShots = 0;
    float slowMoCharge = 1.0f;        // [0..1] carga do Time Slow (gatilho esquerdo)
    bool slowMoActive = false;
    float heroCharge = 0.0f;          // [0..1] carga do Hero Time (gatilho direito)
    bool heroTimeActive = false;
    float heroTimeLeftSec = 0.0f;
    bool replayPlaying = false;
    bool replayAvailable = false;
    uint32_t currentTargetWave = 1;
    char statusBanner[64] = "READY TO SERVE";
    // REWIND (duplo toque no gatilho do Time Slow): 1.0 no instante do rewind, decai a 0 em ~0.6 s
    float rewindFxTimer = 0.0f;
    // Contador monotono de rewinds disparados (one-shot para audio/VFX: compare com o valor anterior)
    uint32_t rewindEventCount = 0;
};

struct TelemetrySnapshot {
    float fps = 0.0f;
    float frameTimeMs = 0.0f;
    float physicsTimeMs = 0.0f;
    float renderTimeMs = 0.0f;
    float thermalHeadroom = 1.0f;
    bool thermalWarning = false;
    float lastShotKmh = 0.0f;
    float lastShotRpm = 0.0f;
    SpinClass lastSpinClass = SpinClass::Flat;
    uint16_t currentRally = 0;
    uint16_t bestRally = 0;
};

struct SceneRenderState {
    TableTransform tableTransform{};
    float tableHeight = kDefaultTableHeight;
    OpponentId opponent = OpponentId::Smile;
    VisualPreset visualPreset = VisualPreset::YuasaInk;
    float aiAuraIntensity = 0.3f;
    float speedLinesIntensity = 0.0f;

    BallState ballStage{};
    PaddleState playerPaddleStage{};
    PaddleState playerOffhandPaddleStage{};
    bool playerOffhandPaddleActive = false;
    PaddleState replayGhostPaddleStage{};
    bool replayGhostPaddleVisible = false;
    bool replayGhostHeroFire = false;
    PaddleState aiPaddleStage{};
    Vec3 offhandPosStage{};
    Quat offhandRotStage = Quat::Identity();
    bool offhandVisible = false;

    std::array<Vec3, kMaxTrailPoints> trailPointsStage{};
    uint32_t trailCount = 0;
    SpinClass trailSpinClass = SpinClass::Flat;

    std::array<Vec3, kMaxPreviewPoints> trajectoryPreviewStage{};
    uint32_t trajectoryPreviewCount = 0;
    // Buracos queimados na rede (espaco da mesa): x = lateral, y = altura acima do tampo,
    // z = raio (m), w = calor da brasa [0..1]
    Vec4 netHoles[4]{};
    uint32_t netHoleCount = 0;
    // REWIND: bolinhas fantasma no caminho que a bola vai percorrer de volta (xyz = posicao no stage,
    // w = escala [0..1]; a primeira e a mais proxima da bola, as seguintes afinam em cone ate o alvo)
    static constexpr uint32_t kMaxRewindGhosts = 18;
    Vec4 rewindGhosts[kMaxRewindGhosts]{};
    uint32_t rewindGhostCount = 0;
    bool slowMoActive = false;
    bool heroTimeActive = false;

    std::array<ImpactSpark, kMaxImpactSparks> sparks{};
    std::array<BreakableTarget, kMaxBreakableTargets> targets{};
    std::array<ShatterShard, kMaxShatterShards> shards{};
    bool hideOpponent = false;
    // BREAK GLASS: varias bolas no ar ao mesmo tempo (lancadas com X ou caindo no infinito),
    // cada uma com fisica propria. Coordenadas em stage.
    static constexpr uint32_t kMaxGlassBalls = 16;
    static constexpr uint32_t kGlassTrail = 7;
    struct GlassBallVis {
        BallState ball{};             // pos/vel/spin/visualRot/onFire (stage)
        bool hit = false;             // ja rebatida (tempo normal) ou ainda esperando a raquetada (slow-mo)
        Vec3 trail[kGlassTrail]{};    // posicoes recentes (mais nova primeiro) para o rastro
        uint32_t trailCount = 0;
    };
    GlassBallVis glassBalls[kMaxGlassBalls]{};
    uint32_t glassBallCount = 0;
    Vec4 glassDropAnchor{};      // BREAK GLASS: ponto de queda das bolas (xyz stage, w=1 quando travado pelo jogador)

    bool animeOutlines = true;
    bool animeSpeedLines = true;
    bool animeBallTrail = true;
    bool matchPointDrama = false;
    MatchSide activeServer = MatchSide::Player;
    // REWIND: forca do efeito visual (1.0 -> 0 em ~0.6 s) e contador monotono de eventos de rewind
    float rewindFxTimer = 0.0f;
    uint32_t rewindEventCount = 0;
    bool rewindPlaying = false; // animacao de rebobinar: trajectoryPreview mostra o caminho que a bola refaz
};

// ============================================================================
// Contratos de Eventos de Audio & Haptica
// ============================================================================
struct AudioTrigger {
    AudioCueType cue = AudioCueType::PaddleHit;
    float intensity = 0.5f;
    float spinNorm = 0.0f;
    float pan = 0.0f;
    float distanceM = 1.0f;
    float sweetSpot = 1.0f;
};

struct HapticPulse {
    Hand hand = Hand::Right;
    float amplitude = 0.5f;
    float durationSec = 0.02f;
    float frequencyHz = 160.0f;
};

// ============================================================================
// Contrato Render-Queue de UI 3D Diegetica (Engenheiro 5 -> Engenheiro 2)
// ============================================================================
struct FontAtlasDesc {
    const uint8_t* rgbaPixels = nullptr;
    int32_t width = 0;
    int32_t height = 0;
    uint32_t version = 0;
};

struct UiQuad {
    Vec3 centerStage{};
    Quat rotStage = Quat::Identity();
    Vec2 sizeMeters{};
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec2 uvMin{0.0f, 0.0f};
    Vec2 uvMax{1.0f, 1.0f};
    bool textured = false;
};

struct UiLine {
    Vec3 startStage{};
    Vec3 endStage{};
    Vec4 color{0.2f, 0.9f, 1.0f, 0.9f};
    float radiusMeters = 0.002f;
};

struct UiRenderList {
    std::array<UiQuad, kMaxUiQuads> quads{};
    uint32_t quadCount = 0;
    std::array<UiLine, kMaxUiLines> lines{};
    uint32_t lineCount = 0;
};

struct UiActions {
    bool swapchainRecreateRequested = false;
    bool refreshRateChanged = false;
    bool foveationChanged = false;
    bool perfLevelChanged = false;
    bool colorSpaceChanged = false;
    bool settingsDirtyToSave = false;
    bool resetMatchRequested = false;
    bool recenterTableRequested = false;
    bool modeOrOpponentChanged = false;
    bool replayRequested = false;

    bool emitHoverFeedback = false;
    bool emitClickFeedback = false;
    Hand feedbackHand = Hand::Right;
};

// ============================================================================
// Contrato Swapchain / RenderTarget (Engenheiro 1 -> Engenheiro 2)
// ============================================================================
struct FrameRenderTarget {
    uint32_t swapchainGeneration = 0;
    bool isMultiview = false;
    uint8_t msaaSamples = 1;
    uint32_t width = 1440;
    uint32_t height = 1584;
    uint32_t glColorTexArray = 0;
    uint32_t glColorTexEye[2]{};
    Mat4 view[2]{};
    Mat4 proj[2]{};
    Mat4 viewProj[2]{};
    Vec3 eyePosStage[2]{};
};

} // namespace hpp
