#include "VrUi.h"
#include "Settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace hpp {
namespace {

constexpr float kPanelWidth = 1.04f;
constexpr float kPanelHeight = 0.64f;
constexpr float kPanelHalfW = kPanelWidth * 0.5f;
constexpr float kPanelHalfH = kPanelHeight * 0.5f;
constexpr float kPanelDistMeters = 1.35f;

// Colors (Anime Yuasa / High-Contrast VR Palette)
constexpr Vec4 kColInkFrame{0.039f, 0.047f, 0.071f, 0.96f};
constexpr Vec4 kColPanelBg{0.059f, 0.090f, 0.165f, 0.92f};
constexpr Vec4 kColPanelBgManga{0.040f, 0.043f, 0.055f, 0.94f};
constexpr Vec4 kColBtnIdle{0.118f, 0.161f, 0.231f, 0.95f};
constexpr Vec4 kColBtnHover{0.176f, 0.275f, 0.420f, 0.98f};
constexpr Vec4 kColBtnActive{0.020f, 0.085f, 0.300f, 0.98f};
constexpr Vec4 kColBtnCta{0.063f, 0.725f, 0.506f, 0.98f};
constexpr Vec4 kColBtnCtaHover{0.145f, 0.850f, 0.620f, 1.00f};
constexpr Vec4 kColBtnWarn{0.750f, 0.180f, 0.240f, 0.95f};
constexpr Vec4 kColBtnWarnHover{0.920f, 0.260f, 0.320f, 1.00f};
constexpr Vec4 kColDisplayBg{0.075f, 0.110f, 0.185f, 0.94f};

constexpr Vec4 kColTextWhite{0.973f, 0.980f, 0.988f, 1.0f};
constexpr Vec4 kColTextMuted{0.640f, 0.720f, 0.830f, 1.0f};
constexpr Vec4 kColTextCyan{0.220f, 0.850f, 0.980f, 1.0f};
constexpr Vec4 kColTextGreen{0.133f, 0.773f, 0.369f, 1.0f};
constexpr Vec4 kColTextAmber{0.961f, 0.620f, 0.043f, 1.0f};
constexpr Vec4 kColTextRed{0.937f, 0.267f, 0.267f, 1.0f};
// Texto escuro sobre botões CTA verdes: branco sobre #10B981 fica ~2.4:1 (abaixo de WCAG AA 4.5:1);
// tinta escura sobre o mesmo verde fica ~7.5:1.
constexpr Vec4 kColCtaText{0.039f, 0.047f, 0.071f, 1.0f};

// Painel "perdido": se o jogador girou/andou para longe do menu aberto (ex.: recenter do Quest
// mudou o stage space), re-ancorar automaticamente para evitar soft-lock com gameplay bloqueado.
constexpr float kPanelLostDistMeters = 3.0f;
constexpr float kPanelBehindReanchorSec = 1.5f;

struct UiRect2D {
    int32_t id = -1;
    float cx = 0.0f;
    float cy = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

bool HitTestRect(const UiRect2D& r, float lx, float ly) {
    return std::fabs(lx - r.cx) <= (r.w * 0.5f) &&
           std::fabs(ly - r.cy) <= (r.h * 0.5f);
}

void EmitQuad(UiRenderList& list,
              const Vec3& centerStage,
              const Quat& rotStage,
              const Vec2& sizeMeters,
              const Vec4& color,
              const Vec2& uvMin = {0.0f, 0.0f},
              const Vec2& uvMax = {1.0f, 1.0f},
              bool textured = false) {
    if (list.quadCount >= kMaxUiQuads) {
        return;
    }
    UiQuad& q = list.quads[list.quadCount++];
    q.centerStage = centerStage;
    q.rotStage = rotStage;
    q.sizeMeters = sizeMeters;
    q.color = color;
    q.uvMin = uvMin;
    q.uvMax = uvMax;
    q.textured = textured;
}

void EmitLine(UiRenderList& list,
              const Vec3& startStage,
              const Vec3& endStage,
              const Vec4& color,
              float radiusMeters) {
    if (list.lineCount >= kMaxUiLines) {
        return;
    }
    UiLine& l = list.lines[list.lineCount++];
    l.startStage = startStage;
    l.endStage = endStage;
    l.color = color;
    l.radiusMeters = radiusMeters;
}

enum class TextAlign : uint8_t { Left = 0, Center = 1, Right = 2 };

void EmitTextOnPlane(UiRenderList& list,
                     const BitmapFont& font,
                     const Vec3& planeOrigin,
                     const Quat& planeRot,
                     const Vec3& rightAxis,
                     const Vec3& upAxis,
                     const Vec3& normalAxis,
                     float localX,
                     float localY,
                     float zOffset,
                     const char* text,
                     float charHeightMeters,
                     const Vec4& color,
                     TextAlign align = TextAlign::Center,
                     int32_t maxChars = 64) {
    if (text == nullptr || text[0] == '\0' || charHeightMeters <= 0.0f) {
        return;
    }

    char buf[65];
    int32_t len = 0;
    const int32_t cap = std::min<int32_t>(maxChars, 64);
    while (len < cap && text[len] != '\0') {
        buf[len] = text[len];
        ++len;
    }
    buf[len] = '\0';
    if (len == 0) {
        return;
    }

    const float charW = charHeightMeters * BitmapFont::kCharWidthRatio;
    const float advance = charHeightMeters * BitmapFont::kCharAdvanceRatio;
    const float totalW = font.MeasureTextWidth(buf, charHeightMeters);

    float startX = localX;
    if (align == TextAlign::Center) {
        startX = localX - totalW * 0.5f;
    } else if (align == TextAlign::Right) {
        startX = localX - totalW;
    }

    const Vec3 basePos = planeOrigin + upAxis * localY + normalAxis * zOffset;
    for (int32_t i = 0; i < len; ++i) {
        if (list.quadCount >= kMaxUiQuads) {
            break;
        }
        const char ch = buf[i];
        if (ch == ' ') {
            continue;
        }
        Vec2 uvMin{};
        Vec2 uvMax{};
        font.GetGlyphUv(ch, uvMin, uvMax);

        const float cx = startX + charW * 0.5f + static_cast<float>(i) * advance;
        const Vec3 charPos = basePos + rightAxis * cx;
        EmitQuad(list, charPos, planeRot, {charW, charHeightMeters}, color, uvMin, uvMax, true);
    }
}

Vec4 OpponentAuraColor(OpponentId id) {
    switch (id) {
        case OpponentId::Smile:  return {0.000f, 0.941f, 1.000f, 1.0f}; // Cyan
        case OpponentId::Peco:   return {1.000f, 0.165f, 0.235f, 1.0f}; // Crimson
        case OpponentId::Dragon: return {0.961f, 0.620f, 0.043f, 1.0f}; // Gold
        case OpponentId::Kong:   return {0.063f, 0.725f, 0.506f, 1.0f}; // Jade
    }
    return {0.000f, 0.941f, 1.000f, 1.0f};
}

const char* OpponentShortName(OpponentId id) {
    switch (id) {
        case OpponentId::Smile:  return "SMILE";
        case OpponentId::Peco:   return "PECO";
        case OpponentId::Dragon: return "DRAGON";
        case OpponentId::Kong:   return "KONG";
    }
    return "SMILE";
}

const char* GameModeShortName(GameMode mode) {
    switch (mode) {
        case GameMode::Match:           return "MATCH";
        case GameMode::TrainingMachine: return "MACHINE";
        case GameMode::EndlessRally:    return "RALLY";
        case GameMode::SmashPractice:   return "ATTACK DBG";
        case GameMode::ServeBot:        return "SERVE BOT";
        case GameMode::TargetSmash:     return "BREAK GLASS";
        case GameMode::SuperhotTime:    return "SUPERHOT";
        case GameMode::HeroMode:        return "HERO MODE";
    }
    return "MATCH";
}

const char* BotReturnStyleShortName(BotReturnStyle style) {
    switch (style) {
        case BotReturnStyle::HighBall: return "HIGH";
        case BotReturnStyle::LowBall:  return "LOW";
        case BotReturnStyle::Mixed:    return "MIX";
    }
    return "HIGH";
}

const char* FeedShortName(BallFeedType feed) {
    switch (feed) {
        case BallFeedType::TopspinLoop:   return "TOPSPIN";
        case BallFeedType::BackspinChop:  return "BACKSPIN";
        case BallFeedType::FastDrive:     return "FAST";
        case BallFeedType::SidespinServe: return "SIDE";
        case BallFeedType::RandomMix:     return "MIX";
    }
    return "TOPSPIN";
}

const char* FoveationShortName(FoveationMode mode) {
    switch (mode) {
        case FoveationMode::Off:     return "OFF";
        case FoveationMode::Low:     return "LOW";
        case FoveationMode::Medium:  return "MED";
        case FoveationMode::High:    return "HIGH";
        case FoveationMode::HighTop: return "HIGHTOP";
        case FoveationMode::Dynamic: return "DYN";
    }
    return "HIGHTOP";
}

const char* FoveationTinyName(FoveationMode mode) {
    switch (mode) {
        case FoveationMode::Off:     return "OFF";
        case FoveationMode::Low:     return "LO";
        case FoveationMode::Medium:  return "MD";
        case FoveationMode::High:    return "HI";
        case FoveationMode::HighTop: return "HT";
        case FoveationMode::Dynamic: return "DY";
    }
    return "HT";
}

const char* PerfLevelShortName(PerfLevel lvl) {
    switch (lvl) {
        case PerfLevel::PowerSavings:  return "SAVE";
        case PerfLevel::SustainedLow:  return "LOW";
        case PerfLevel::SustainedHigh: return "HIGH";
        case PerfLevel::Boost:         return "BOOST";
    }
    return "HIGH";
}

const char* VisualPresetShortName(VisualPreset preset) {
    switch (preset) {
        case VisualPreset::YuasaInk:        return "YUASA";
        case VisualPreset::MangaBW:         return "MANGA";
        case VisualPreset::TournamentClean: return "CLEAN";
        case VisualPreset::SuperhotCrystal: return "SUPERHOT";
    }
    return "YUASA";
}

const char* RubberShortName(RubberType rubber) {
    switch (rubber) {
        case RubberType::Allround:     return "ALL";
        case RubberType::SpinMaster:   return "SPIN";
        case RubberType::SpeedMonster: return "SPEED";
    }
    return "ALL";
}

float NextRefreshRate(float currentHz, const XrCapabilities& caps) {
    if (caps.supportedRefreshRateCount > 0) {
        const uint32_t count = std::min<uint32_t>(caps.supportedRefreshRateCount, 8);
        uint32_t bestIdx = 0;
        float bestDiff = std::fabs(caps.supportedRefreshRates[0] - currentHz);
        for (uint32_t i = 1; i < count; ++i) {
            const float diff = std::fabs(caps.supportedRefreshRates[i] - currentHz);
            if (diff < bestDiff) {
                bestDiff = diff;
                bestIdx = i;
            }
        }
        return caps.supportedRefreshRates[(bestIdx + 1) % count];
    }

    constexpr std::array<float, 4> kDefaultRates = {72.0f, 80.0f, 90.0f, 120.0f};
    size_t bestIdx = 0;
    float bestDiff = std::fabs(kDefaultRates[0] - currentHz);
    for (size_t i = 1; i < kDefaultRates.size(); ++i) {
        const float diff = std::fabs(kDefaultRates[i] - currentHz);
        if (diff < bestDiff) {
            bestDiff = diff;
            bestIdx = i;
        }
    }
    return kDefaultRates[(bestIdx + 1) % kDefaultRates.size()];
}

float NextResolutionScale(float currentScale) {
    constexpr std::array<float, 4> kScales = {0.8f, 1.0f, 1.2f, 1.4f};
    size_t bestIdx = 0;
    float bestDiff = std::fabs(kScales[0] - currentScale);
    for (size_t i = 1; i < kScales.size(); ++i) {
        const float diff = std::fabs(kScales[i] - currentScale);
        if (diff < bestDiff) {
            bestDiff = diff;
            bestIdx = i;
        }
    }
    return kScales[(bestIdx + 1) % kScales.size()];
}

uint8_t NextMsaaSamples(uint8_t currentSamples, int32_t maxGlSamples) {
    const int32_t maxSupported = (maxGlSamples >= 1) ? std::min<int32_t>(maxGlSamples, 4) : 4;
    if (currentSamples <= 1) {
        return (maxSupported >= 2) ? 2 : 1;
    }
    if (currentSamples <= 2) {
        return (maxSupported >= 4) ? 4 : 1;
    }
    return 1;
}

// Widget IDs
enum WidgetId : int32_t {
    kTabPlay = 10,
    kTabPerf = 11,
    kTabStyle = 12,
    kTabPaddle = 13,

    // PLAY tab
    kPlayMode = 100,
    kPlayOpponent = 101,
    kPlayFeed = 102,
    kPlayIntervalDec = 103,
    kPlayIntervalInc = 104,
    kPlaySets = 105,
    kPlayReset = 106,
    kPlayRecenter = 107,
    kPlayResume = 108,
    kPlayReplay = 109,
    kPlayBallSpdDec = 110,
    kPlayBallSpdInc = 111,
    kPlaySlowMode = 112,
    kPlayInfiniteHero = 113,
    kPlayDropSpeed = 114,
    kPlayGlassInfinite = 115,

    // PERF tab
    kPerfHz = 200,
    kPerfRes = 201,
    kPerfMsaa = 202,
    kPerfFfr = 203,
    kPerfCpu = 204,
    kPerfGpu = 205,
    kPerfColor = 206,
    kPerfResume = 207,
    kPerfShotHud = 208,

    // STYLE / AUDIO tab
    kStylePreset = 300,
    kStyleOutlines = 301,
    kStyleSpeedLines = 302,
    kStyleBallTrail = 303,
    kAudioMasterDec = 304,
    kAudioMasterInc = 305,
    kAudioSfxDec = 306,
    kAudioSfxInc = 307,
    kAudioMute = 308,
    kAudioHaptics = 309,
    kStyleResume = 310,
    kAudioMusicDec = 311,
    kAudioMusicInc = 312,

    // PADDLE / PHYS tab
    kPaddleHand = 400,
    kPaddleGrip = 401,
    kPaddleRubber = 402,
    kPaddlePitchDec = 403,
    kPaddlePitchInc = 404,
    kPhysTableHDec = 405,
    kPhysTableHInc = 406,
    kPhysSpinDec = 407,
    kPhysSpinInc = 408,
    kPhysOneCtrl = 409,
    kPaddleResume = 410,
    kPhysYawDec = 413,
    kPhysYawInc = 414,
    kPhysRollDec = 415,
    kPhysRollInc = 416,
    kPhysAutoAlign = 417,
    kPhysDualPaddle = 418
};

struct PanelBasis {
    Vec3 origin;
    Quat rot;
    Vec3 right;
    Vec3 up;
    Vec3 normal;
};

PanelBasis MakeBasis(const Vec3& origin, const Quat& rot) {
    PanelBasis b{};
    b.origin = origin;
    b.rot = rot;
    b.right = rot.RotateVec({1.0f, 0.0f, 0.0f});
    b.up = rot.RotateVec({0.0f, 1.0f, 0.0f});
    b.normal = rot.RotateVec({0.0f, 0.0f, 1.0f});
    return b;
}

void AddButton(UiRenderList& list,
               const BitmapFont& font,
               const PanelBasis& b,
               std::array<UiRect2D, 24>& hitRects,
               int32_t& hitCount,
               int32_t id,
               float cx,
               float cy,
               float w,
               float h,
               const char* label,
               float textHeight,
               int32_t hoveredId,
               const Vec4& idleCol,
               const Vec4& hoverCol,
               const Vec4& textCol = kColTextWhite) {
    if (hitCount < static_cast<int32_t>(hitRects.size())) {
        hitRects[hitCount++] = {id, cx, cy, w, h};
    }
    const bool hovered = (hoveredId == id);
    const float zCard = hovered ? 0.006f : 0.003f;
    const float zText = hovered ? 0.008f : 0.005f;
    const Vec4 bg = hovered ? hoverCol : idleCol;

    const Vec3 cardCenter = b.origin + b.right * cx + b.up * cy + b.normal * zCard;
    EmitQuad(list, cardCenter, b.rot, {w, h}, bg);
    EmitTextOnPlane(list, font, b.origin, b.rot, b.right, b.up, b.normal,
                    cx, cy, zText, label, textHeight, textCol, TextAlign::Center);
}

void AddStepper(UiRenderList& list,
                const BitmapFont& font,
                const PanelBasis& b,
                std::array<UiRect2D, 24>& hitRects,
                int32_t& hitCount,
                int32_t decId,
                int32_t incId,
                float cx,
                float cy,
                float totalW,
                float h,
                const char* centerLabel,
                float textHeight,
                int32_t hoveredId) {
    constexpr float kStepBtnW = 0.068f;
    constexpr float kGap = 0.008f;
    const float midW = totalW - 2.0f * (kStepBtnW + kGap);
    const float leftCx = cx - (midW * 0.5f + kGap + kStepBtnW * 0.5f);
    const float rightCx = cx + (midW * 0.5f + kGap + kStepBtnW * 0.5f);

    AddButton(list, font, b, hitRects, hitCount, decId,
              leftCx, cy, kStepBtnW, h, "-", textHeight, hoveredId,
              kColBtnIdle, kColBtnHover);

    const Vec3 midCenter = b.origin + b.right * cx + b.up * cy + b.normal * 0.003f;
    EmitQuad(list, midCenter, b.rot, {midW, h}, kColDisplayBg);
    EmitTextOnPlane(list, font, b.origin, b.rot, b.right, b.up, b.normal,
                    cx, cy, 0.005f, centerLabel, textHeight, kColTextWhite, TextAlign::Center);

    AddButton(list, font, b, hitRects, hitCount, incId,
              rightCx, cy, kStepBtnW, h, "+", textHeight, hoveredId,
              kColBtnIdle, kColBtnHover);
}

} // namespace

void VrUi::Initialize() {
    menuOpen_ = true;
    activeTab_ = 0;
    hoveredWidgetId_ = -1;
    prevHoveredWidgetId_ = -1;
    panelAnchored_ = false;
    activeLaserHand_ = Hand::Right;
    capturedInputThisFrame_ = false;
    panelBehindTimerSec_ = 0.0f;
}

void VrUi::MaybeReanchorLostPanel(const FrameInput& input) {
    if (!panelAnchored_) {
        return;
    }
    if (input.recenterRequested) {
        panelAnchored_ = false;
        panelBehindTimerSec_ = 0.0f;
        return;
    }
    const Vec3 toPanel = panelCenterStage_ - input.hmdPos;
    const float dist = std::sqrt(Dot(toPanel, toPanel));
    if (!std::isfinite(dist)) {
        return;
    }
    if (dist > kPanelLostDistMeters) {
        panelAnchored_ = false;
        panelBehindTimerSec_ = 0.0f;
        return;
    }
    const Vec3 hmdFwd = input.hmdRot.RotateVec({0.0f, 0.0f, -1.0f});
    const bool behind = (dist > 1e-3f) && (Dot(toPanel, hmdFwd) < 0.0f);
    if (behind) {
        const float dt = std::isfinite(input.deltaTimeSec) ? Clamp(input.deltaTimeSec, 0.0f, 0.1f) : 0.0f;
        panelBehindTimerSec_ += dt;
        if (panelBehindTimerSec_ >= kPanelBehindReanchorSec) {
            panelAnchored_ = false;
            panelBehindTimerSec_ = 0.0f;
        }
    } else {
        panelBehindTimerSec_ = 0.0f;
    }
}

void VrUi::AnchorPanelToHmd(const FrameInput& input) {
    const Vec3 hmdFwd = input.hmdRot.RotateVec({0.0f, 0.0f, -1.0f});
    const Vec3 fwdHoriz = Normalized({hmdFwd.x, 0.0f, hmdFwd.z}, {0.0f, 0.0f, -1.0f});

    panelCenterStage_ = input.hmdPos + fwdHoriz * kPanelDistMeters;
    panelCenterStage_.y = Clamp(input.hmdPos.y - 0.12f, 0.90f, 1.85f);

    const float yaw = std::atan2(-fwdHoriz.x, -fwdHoriz.z);
    // Negative pitch around +X tilts the +Z normal upward toward the player's eyes.
    panelRotStage_ = (Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, yaw) *
                      Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, -0.19f)).Normalized();
    panelAnchored_ = true;
}

Hand VrUi::SelectPointerHand(const FrameInput& input, const GameSettings& settings) const {
    const int domIdx = (settings.dominantHand == Hand::Left) ? 0 : 1;
    const int otherIdx = 1 - domIdx;

    if (input.hands[otherIdx].tracked &&
        (input.hands[otherIdx].triggerJustPressed || input.hands[otherIdx].trigger >= 0.30f)) {
        return (otherIdx == 0) ? Hand::Left : Hand::Right;
    }
    if (input.hands[domIdx].tracked) {
        return (domIdx == 0) ? Hand::Left : Hand::Right;
    }
    if (input.hands[otherIdx].tracked) {
        return (otherIdx == 0) ? Hand::Left : Hand::Right;
    }
    return settings.dominantHand;
}

void VrUi::UpdateAndBuild(
    const FrameInput& input,
    const XrCapabilities& caps,
    const TableTransform& tableTransform,
    const MatchState& match,
    const TelemetrySnapshot& telemetry,
    GameSettings& inOutSettings,
    UiRenderList& outRenderList,
    UiActions& outActions) {
    outRenderList.quadCount = 0;
    outRenderList.lineCount = 0;
    outActions = UiActions{};
    const bool menuOpenAtFrameStart = menuOpen_;

    const bool togglePressed =
        input.hands[0].secondaryBtnJustPressed || input.hands[0].menuJustPressed ||
        input.hands[1].secondaryBtnJustPressed || input.hands[1].menuJustPressed;

    if (togglePressed) {
        if (menuOpen_) {
            menuOpen_ = false;
            hoveredWidgetId_ = -1;
            prevHoveredWidgetId_ = -1;
        } else {
            menuOpen_ = true;
            panelAnchored_ = false;
            hoveredWidgetId_ = -1;
            prevHoveredWidgetId_ = -1;
        }
    }

    // 1. Permanent Gymnasium Scoreboard above far end of table
    BuildScoreboard(tableTransform, match, inOutSettings, outRenderList);

    // 2. Compact Telemetry HUD discreetly beside the scoreboard
    BuildTelemetryHud(tableTransform, telemetry, inOutSettings, outRenderList);

    // 3. Interactive 3D Settings & Performance Panel
    if (menuOpen_) {
        MaybeReanchorLostPanel(input);
        if (!panelAnchored_) {
            AnchorPanelToHmd(input);
        }
        BuildMenuPanel(input, caps, inOutSettings, outRenderList, outActions);
        if (menuOpen_) {
            BuildSessionRecords(match, inOutSettings, outRenderList);
        }
    } else {
        hoveredWidgetId_ = -1;
        panelBehindTimerSec_ = 0.0f;
    }

    // 4. HUD de velocidade/RPM da minha ultima raquetada, fixo no canto superior direito da visao
    if (!menuOpen_ && inOutSettings.showShotHud) {
        BuildShotHud(input, match, outRenderList);
    } else {
        shotHudInit_ = false;
    }

    capturedInputThisFrame_ = menuOpenAtFrameStart || menuOpen_;
    prevHoveredWidgetId_ = hoveredWidgetId_;
}

namespace {
const char* SpinShortName(SpinClass sc) {
    switch (sc) {
    case SpinClass::Topspin: return "TOPSPIN";
    case SpinClass::Backspin: return "BACKSPIN";
    case SpinClass::Sidespin: return "SIDESPIN";
    default: return "FLAT";
    }
}
} // namespace

void VrUi::BuildShotHud(const FrameInput& input, const MatchState& match, UiRenderList& outRenderList) {
    const float dt = (std::isfinite(input.deltaTimeSec) && input.deltaTimeSec > 0.0f)
                         ? std::min(input.deltaTimeSec, 0.1f) : (1.0f / 90.0f);
    // Alvo: ~0.7 m a frente, deslocado para a direita/cima (~14 graus / ~9 graus), virado para o olho
    const Quat headRot = input.hmdRot.Normalized();
    const Vec3 targetPos = input.hmdPos + headRot.RotateVec({0.175f, 0.115f, -0.70f});
    const Quat targetRot = (headRot * Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, -0.24f) *
                            Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, 0.16f)).Normalized();
    if (!shotHudInit_ || !std::isfinite(shotHudPos_.x) || Length(shotHudPos_ - targetPos) > 1.0f) {
        shotHudPos_ = targetPos;
        shotHudRot_ = targetRot;
        shotHudInit_ = true;
    } else {
        // "Lazy follow" suave: acompanha a cabeca sem tremer (mais confortavel que travar 100%)
        const float a = 1.0f - std::exp(-16.0f * dt);
        shotHudPos_ = Lerp(shotHudPos_, targetPos, a);
        shotHudRot_ = Quat::Slerp(shotHudRot_, targetRot, a).Normalized();
    }

    if (match.myShotSerial != shotHudSerial_) {
        shotHudSerial_ = match.myShotSerial;
        shotHudFlash_ = 1.0f;
    }
    shotHudFlash_ = std::max(0.0f, shotHudFlash_ - dt / 1.2f);

    const PanelBasis b = MakeBasis(shotHudPos_, shotHudRot_);
    constexpr float kW = 0.200f;
    constexpr float kH = 0.098f;
    const float fl = shotHudFlash_;
    const Vec4 frameCol{kColTextCyan.x, kColTextCyan.y, kColTextCyan.z, 0.30f + 0.60f * fl};
    EmitQuad(outRenderList, b.origin, b.rot, {kW + 0.006f, kH + 0.006f}, frameCol);
    EmitQuad(outRenderList, b.origin + b.normal * 0.0008f, b.rot, {kW, kH}, {0.030f, 0.040f, 0.065f, 0.72f});

    const bool hasShot = match.myShotSerial > 0u;
    const int kmh = hasShot ? std::clamp(static_cast<int>(std::lround(match.myLastShotKmh)), 0, 999) : 0;
    const int rpm = hasShot ? std::clamp(static_cast<int>(std::lround(match.myLastShotRpm)), 0, 99999) : 0;
    const bool isTop = hasShot && match.sessionTopShotKmh > 1.0f && match.myLastShotKmh >= match.sessionTopShotKmh - 0.05f;

    char buf[32];
    if (hasShot) {
        std::snprintf(buf, sizeof(buf), "%d KM/H", kmh);
    } else {
        std::snprintf(buf, sizeof(buf), "-- KM/H");
    }
    const Vec4 kmhCol = isTop ? kColTextAmber : kColTextWhite;
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, 0.024f, 0.0016f, buf, 0.030f + 0.004f * fl, kmhCol, TextAlign::Center, 10);

    if (hasShot) {
        std::snprintf(buf, sizeof(buf), "%d RPM %s", rpm, SpinShortName(match.myLastSpinClass));
    } else {
        std::snprintf(buf, sizeof(buf), "-- RPM");
    }
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, -0.010f, 0.0016f, buf, 0.0145f, kColTextCyan, TextAlign::Center, 18);

    const int top = std::clamp(static_cast<int>(std::lround(match.sessionTopShotKmh)), 0, 999);
    if (hasShot && match.myLastShotWasServe) {
        std::snprintf(buf, sizeof(buf), "SERVE  TOP %d", top);
    } else {
        std::snprintf(buf, sizeof(buf), "TOP %d KM/H", top);
    }
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, -0.034f, 0.0016f, buf, 0.0125f, kColTextMuted, TextAlign::Center, 18);
}

void VrUi::BuildSessionRecords(const MatchState& match, const GameSettings& settings, UiRenderList& outRenderList) const {
    // Faixa logo ACIMA do painel de pause: recordes das jogadas desta sessao
    const PanelBasis pb = MakeBasis(panelCenterStage_, panelRotStage_);
    const Vec3 origin = pb.origin + pb.up * (kPanelHalfH + 0.085f);
    const PanelBasis b = MakeBasis(origin, panelRotStage_);
    constexpr float kW = kPanelWidth;
    constexpr float kH = 0.130f;
    EmitQuad(outRenderList, b.origin, b.rot, {kW + 0.022f, kH + 0.022f}, kColInkFrame);
    EmitQuad(outRenderList, b.origin + b.normal * 0.001f, b.rot, {kW, kH}, {0.035f, 0.047f, 0.071f, 0.94f});

    char buf[48];
    std::snprintf(buf, sizeof(buf), "SESSION RECORDS  (%u SHOTS)", static_cast<unsigned>(match.sessionShots));
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, 0.036f, 0.003f, buf, 0.024f, kColTextCyan, TextAlign::Center, 30);

    const int top = std::clamp(static_cast<int>(std::lround(match.sessionTopShotKmh)), 0, 999);
    const int srv = std::clamp(static_cast<int>(std::lround(match.sessionTopServeKmh)), 0, 999);
    const int rpm = std::clamp(static_cast<int>(std::lround(match.sessionTopRpm)), 0, 99999);
    const int best = std::clamp(static_cast<int>(std::lround(std::max(settings.bestTopSpeedKmh, match.sessionTopShotKmh))), 0, 999);

    std::snprintf(buf, sizeof(buf), "TOP SPEED %d KM/H", top);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    -0.25f, -0.006f, 0.003f, buf, 0.024f, kColTextAmber, TextAlign::Center, 20);
    std::snprintf(buf, sizeof(buf), "MAX SPIN %d RPM", rpm);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.25f, -0.006f, 0.003f, buf, 0.024f, kColTextWhite, TextAlign::Center, 20);
    std::snprintf(buf, sizeof(buf), "BEST SERVE %d", srv);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    -0.25f, -0.044f, 0.003f, buf, 0.020f, kColTextMuted, TextAlign::Center, 20);
    std::snprintf(buf, sizeof(buf), "ALL-TIME %d KM/H", best);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.25f, -0.044f, 0.003f, buf, 0.020f, kColTextMuted, TextAlign::Center, 20);
}

void VrUi::BuildScoreboard(
    const TableTransform& tableTransform,
    const MatchState& match,
    const GameSettings& settings,
    UiRenderList& outRenderList) const {
    const Vec3 boardPosTable{0.0f, 2.02f, -(kTableHalfLength + 0.58f)};
    const Quat boardRotTable = Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, 0.18f);

    const Vec3 boardPos = tableTransform.TableToStage(boardPosTable);
    const Quat boardRot = tableTransform.TableToStageRot(boardRotTable);
    const PanelBasis b = MakeBasis(boardPos, boardRot);

    constexpr float kBoardW = 1.44f;
    constexpr float kBoardH = 0.48f;
    const Vec4 auraCol = OpponentAuraColor(match.opponent);
    const Vec4 bgCol = (settings.visualPreset == VisualPreset::MangaBW) ? kColPanelBgManga : kColPanelBg;

    // Frame + background + opponent aura strip + divider
    EmitQuad(outRenderList, b.origin, b.rot, {kBoardW + 0.025f, kBoardH + 0.025f}, kColInkFrame);
    EmitQuad(outRenderList, b.origin + b.normal * 0.0015f, b.rot, {kBoardW, kBoardH}, bgCol);
    EmitQuad(outRenderList, b.origin - b.right * (kBoardW * 0.5f - 0.012f) + b.normal * 0.0025f,
             b.rot, {0.024f, kBoardH}, auraCol);
    EmitQuad(outRenderList, b.origin + b.up * 0.125f + b.normal * 0.0025f,
             b.rot, {kBoardW - 0.06f, 0.004f}, auraCol);

    char headerLeft[32];
    std::snprintf(headerLeft, sizeof(headerLeft), "PLAYER VS %s", OpponentShortName(match.opponent));
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    -0.66f, 0.178f, 0.0038f, headerLeft, 0.044f, kColTextWhite, TextAlign::Left);

    char setsBuf[24];
    std::snprintf(setsBuf, sizeof(setsBuf), "SETS %u-%u",
                  static_cast<unsigned>(match.playerSets),
                  static_cast<unsigned>(match.aiSets));
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.67f, 0.178f, 0.0038f, setsBuf, 0.040f, auraCol, TextAlign::Right);

    // Big Points
    char pScoreBuf[8];
    char aScoreBuf[8];
    std::snprintf(pScoreBuf, sizeof(pScoreBuf), "%02u", static_cast<unsigned>(match.playerScore));
    std::snprintf(aScoreBuf, sizeof(aScoreBuf), "%02u", static_cast<unsigned>(match.aiScore));

    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    -0.48f, 0.015f, 0.0038f, pScoreBuf, 0.135f, kColTextWhite, TextAlign::Center);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.48f, 0.015f, 0.0038f, aScoreBuf, 0.135f, auraCol, TextAlign::Center);

    if (match.mode == GameMode::Match || match.mode == GameMode::HeroMode) {
        const float serveX = (match.server == MatchSide::Player) ? -0.634f : 0.634f;
        const Vec3 badgeCenter = b.origin + b.right * serveX + b.up * 0.015f + b.normal * 0.0038f;
        EmitQuad(outRenderList, badgeCenter, b.rot, {0.092f, 0.050f}, kColTextAmber);
        EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                        serveX, 0.015f, 0.0048f, "SRV", 0.028f, kColInkFrame, TextAlign::Center, 4);
    }

    // Center Status Banner (clamped cleanly so quads never blow budget)
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, 0.040f, 0.0038f, match.statusBanner, 0.033f, kColTextCyan, TextAlign::Center, 28);

    char modeTag[24];
    std::snprintf(modeTag, sizeof(modeTag), "MODE: %s", GameModeShortName(match.mode));
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, -0.030f, 0.0038f, modeTag, 0.030f, kColTextMuted, TextAlign::Center);

    if (match.replayPlaying) {
        EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                        0.0f, -0.088f, 0.0038f, "REPLAYING 0.3X", 0.025f, kColTextAmber, TextAlign::Center, 18);
    } else if (match.replayAvailable &&
               (match.phase == RallyPhase::PointOver || match.phase == RallyPhase::WaitingForServe)) {
        EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                        0.0f, -0.088f, 0.0038f, "A/X: REPLAY 0.3X", 0.025f, kColTextCyan, TextAlign::Center, 20);
    }

    // Bottom Speed HUD (Ball, Last Serve, Top Speed) & Rally / Best
    EmitQuad(outRenderList, b.origin + b.up * -0.165f + b.normal * 0.0025f,
             b.rot, {kBoardW - 0.08f, 0.072f}, kColDisplayBg);

    const int ballKmh = std::clamp(static_cast<int>(std::lround(std::max(0.0f, match.currentBallKmh))), 0, 999);
    const int serveKmh = std::clamp(static_cast<int>(std::lround(std::max(0.0f, match.lastServeKmh))), 0, 999);
    const int topKmh = std::clamp(static_cast<int>(std::lround(std::max(0.0f, match.topSpeedKmh))), 0, 999);
    const Vec4 ballCol = (ballKmh > 0) ? kColTextCyan : kColTextMuted;

    char speedBuf[32];
    std::snprintf(speedBuf, sizeof(speedBuf), "BALL: %3d", ballKmh);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    -0.64f, -0.165f, 0.0038f, speedBuf, 0.032f, ballCol, TextAlign::Left, 12);

    std::snprintf(speedBuf, sizeof(speedBuf), "SRV: %3d", serveKmh);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    -0.22f, -0.165f, 0.0038f, speedBuf, 0.032f, kColTextWhite, TextAlign::Center, 12);

    std::snprintf(speedBuf, sizeof(speedBuf), "TOP: %3d", topKmh);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.14f, -0.165f, 0.0038f, speedBuf, 0.032f, kColTextAmber, TextAlign::Center, 12);

    std::snprintf(speedBuf, sizeof(speedBuf), "R:%u B:%u",
                  static_cast<unsigned>(match.currentRally),
                  static_cast<unsigned>(match.bestRally));
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.64f, -0.165f, 0.0038f, speedBuf, 0.032f, kColTextMuted, TextAlign::Right, 14);

    // Barra Compacta de Poderes & Aviso (logo acima do placar, y = +0.258f)
    {
        constexpr float kPowerBarY = 0.258f;
        constexpr float kPowerBarH = 0.074f;
        constexpr float kTrackW = 0.670f;
        constexpr float kTrackH = 0.050f;
        constexpr float kSlowCx = -0.355f;
        constexpr float kHeroCx = 0.355f;

        constexpr Vec4 kColPowerBarBg{0.035f, 0.047f, 0.071f, 0.88f};
        constexpr Vec4 kColPowerTrackBg{0.060f, 0.085f, 0.145f, 0.94f};
        constexpr Vec4 kColSlowCyan{0.133f, 0.827f, 0.933f, 1.0f};   // #22D3EE
        constexpr Vec4 kColHeroCrimson{1.000f, 0.165f, 0.251f, 1.0f}; // #FF2A40
        constexpr Vec4 kColHeroGoldBright{1.000f, 0.840f, 0.220f, 1.0f};

        const Vec3 pwrPos = b.origin + b.up * kPowerBarY + b.normal * 0.0040f;
        EmitQuad(outRenderList, pwrPos, b.rot, {kBoardW, kPowerBarH}, kColPowerBarBg);

        // 1. TIME SLOW (esquerda)
        const float slowCharge = std::isfinite(match.slowMoCharge)
                                     ? Clamp(match.slowMoCharge, 0.0f, 1.0f)
                                     : 0.0f;
        const int slowPct = std::clamp(static_cast<int>(std::lround(slowCharge * 100.0f)), 0, 100);

        const Vec3 slowTrackPos = b.origin + b.right * kSlowCx + b.up * kPowerBarY + b.normal * 0.0052f;
        EmitQuad(outRenderList, slowTrackPos, b.rot, {kTrackW, kTrackH}, kColPowerTrackBg);

        const float slowFillW = kTrackW * slowCharge;
        if (slowFillW > 0.002f) {
            const float slowFillCx = (kSlowCx - kTrackW * 0.5f) + slowFillW * 0.5f;
            const Vec4 slowFillCol{kColSlowCyan.x, kColSlowCyan.y, kColSlowCyan.z,
                                   match.slowMoActive ? 0.58f : 0.34f};
            const Vec3 slowFillPos = b.origin + b.right * slowFillCx + b.up * kPowerBarY + b.normal * 0.0062f;
            EmitQuad(outRenderList, slowFillPos, b.rot, {slowFillW, kTrackH - 0.006f}, slowFillCol);
        }

        char slowBuf[24];
        std::snprintf(slowBuf, sizeof(slowBuf), "L-TRIG SLOW %d%%", slowPct);
        const Vec4 slowTextCol = match.slowMoActive
                                     ? Vec4{0.620f, 0.990f, 1.000f, 1.0f}
                                     : kColSlowCyan;
        EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                        kSlowCx, kPowerBarY, 0.0075f, slowBuf, 0.028f, slowTextCol, TextAlign::Center, 18);

        // 2. HERO TIME (direita)
        const float heroChargeSafe = std::isfinite(match.heroCharge)
                                         ? Clamp(match.heroCharge, 0.0f, 1.0f)
                                         : 0.0f;
        const float heroLeftSec = std::isfinite(match.heroTimeLeftSec)
                                      ? std::max(0.0f, match.heroTimeLeftSec)
                                      : 0.0f;
        const float rawHeroFrac = match.heroTimeActive ? (heroLeftSec / 5.5f) : heroChargeSafe;
        const float heroFrac = std::isfinite(rawHeroFrac) ? Clamp(rawHeroFrac, 0.0f, 1.0f) : 0.0f;

        const Vec3 heroTrackPos = b.origin + b.right * kHeroCx + b.up * kPowerBarY + b.normal * 0.0052f;
        EmitQuad(outRenderList, heroTrackPos, b.rot, {kTrackW, kTrackH}, kColPowerTrackBg);

        const float heroFillW = kTrackW * heroFrac;
        if (heroFillW > 0.002f) {
            const float heroFillCx = (kHeroCx - kTrackW * 0.5f) + heroFillW * 0.5f;
            Vec4 heroFillCol{kColTextAmber.x, kColTextAmber.y, kColTextAmber.z, 0.38f};
            if (match.heroTimeActive) {
                heroFillCol = {kColHeroCrimson.x, kColHeroCrimson.y, kColHeroCrimson.z, 0.62f};
            } else if (heroChargeSafe >= 0.99f) {
                heroFillCol = {kColTextAmber.x, kColTextAmber.y, kColTextAmber.z, 0.56f};
            }
            const Vec3 heroFillPos = b.origin + b.right * heroFillCx + b.up * kPowerBarY + b.normal * 0.0062f;
            EmitQuad(outRenderList, heroFillPos, b.rot, {heroFillW, kTrackH - 0.006f}, heroFillCol);
        }

        char heroBuf[28];
        Vec4 heroTextCol = kColTextAmber;
        if (match.heroTimeActive) {
            std::snprintf(heroBuf, sizeof(heroBuf), "HERO TIME! %.1fS", static_cast<double>(heroLeftSec));
            heroTextCol = kColHeroGoldBright;
        } else if (heroChargeSafe >= 0.99f) {
            std::snprintf(heroBuf, sizeof(heroBuf), "R-TRIG: HERO READY!");
            heroTextCol = kColHeroGoldBright;
        } else {
            const int heroPct = std::clamp(static_cast<int>(std::lround(heroChargeSafe * 100.0f)), 0, 100);
            std::snprintf(heroBuf, sizeof(heroBuf), "R-TRIG HERO %d%%", heroPct);
        }
        EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                        kHeroCx, kPowerBarY, 0.0075f, heroBuf, 0.028f, heroTextCol, TextAlign::Center, 20);
    }

    // SET POINT / MATCH POINT: faixa pulsante logo acima da barra de poderes
    if (match.pointAlert != 0) {
        const bool mine = (match.pointAlert <= 2);
        const bool matchPt = (match.pointAlert == 2 || match.pointAlert == 4);
        const Vec4 alertCol = mine ? Vec4{1.0f, 0.80f, 0.15f, 1.0f} : Vec4{1.0f, 0.20f, 0.25f, 1.0f};
        const Vec3 alPos = b.origin + b.up * 0.345f + b.normal * 0.0040f;
        EmitQuad(outRenderList, alPos, b.rot, {0.86f, 0.082f}, alertCol);
        EmitQuad(outRenderList, alPos + b.normal * 0.0012f, b.rot, {0.84f, 0.066f}, kColInkFrame);
        char alBuf[32];
        std::snprintf(alBuf, sizeof(alBuf), "%s POINT - %s", matchPt ? "MATCH" : "SET", mine ? "YOU!" : "AI");
        EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                        0.0f, 0.345f, 0.0065f, alBuf, 0.040f, alertCol, TextAlign::Center, 24);
    }

    // CARTAO GRANDE de fim de set / fim de partida, flutuando sobre a rede de frente para o jogador
    if (match.matchCard != 0) {
        const float total = (match.matchCard <= 2) ? 3.6f : 4.5f;
        const float elapsed = Clamp(total - match.matchCardTimerSec, 0.0f, total);
        const float pop = (match.phase == RallyPhase::MatchOver && match.matchCardTimerSec <= 0.0f)
                              ? 1.0f
                              : Clamp(0.35f + elapsed / 0.22f, 0.35f, 1.0f);
        Vec4 cardCol{0.20f, 0.95f, 0.55f, 1.0f};               // SET GANHO: verde
        if (match.matchCard == 2) cardCol = {1.0f, 0.30f, 0.32f, 1.0f}; // SET PERDIDO: vermelho
        if (match.matchCard == 3) cardCol = {1.0f, 0.82f, 0.18f, 1.0f}; // VITORIA: dourado
        if (match.matchCard == 4) cardCol = {0.95f, 0.15f, 0.22f, 1.0f}; // DERROTA
        const Vec3 cardPosTable{0.0f, 1.48f, -0.25f};
        const PanelBasis cb = MakeBasis(tableTransform.TableToStage(cardPosTable), tableTransform.TableToStageRot(Quat::Identity()));
        const float cw = 1.16f * pop;
        const float chh = 0.44f * pop;
        EmitQuad(outRenderList, cb.origin, cb.rot, {cw + 0.03f, chh + 0.03f}, cardCol);
        EmitQuad(outRenderList, cb.origin + cb.normal * 0.0015f, cb.rot, {cw, chh}, kColInkFrame);
        EmitQuad(outRenderList, cb.origin + cb.up * (0.06f * pop) + cb.normal * 0.0025f, cb.rot,
                 {cw - 0.06f, 0.004f}, cardCol);
        if (pop >= 0.99f) {
            EmitTextOnPlane(outRenderList, font_, cb.origin, cb.rot, cb.right, cb.up, cb.normal,
                            0.0f, 0.125f, 0.0045f, match.matchCardTitle, 0.105f, cardCol, TextAlign::Center, 14);
            EmitTextOnPlane(outRenderList, font_, cb.origin, cb.rot, cb.right, cb.up, cb.normal,
                            0.0f, 0.005f, 0.0045f, match.matchCardLine1, 0.044f, kColTextWhite, TextAlign::Center, 30);
            EmitTextOnPlane(outRenderList, font_, cb.origin, cb.rot, cb.right, cb.up, cb.normal,
                            0.0f, -0.120f, 0.0045f, match.matchCardLine2, 0.034f, kColTextCyan, TextAlign::Center, 42);
        }
    }

    // Banner celebrativo de Novo Recorde de Velocidade (ex: "RECORDE 100 KMH! = GUEPARDO EM CACA!")
    if (match.recordCalloutTimerSec > 0.0f && match.recordCallout[0] != '\0') {
        const Vec3 recPos = b.origin + b.up * -0.268f + b.normal * 0.0040f;
        EmitQuad(outRenderList, recPos, b.rot, {kBoardW, 0.094f}, kColTextAmber);
        EmitQuad(outRenderList, recPos + b.normal * 0.0012f, b.rot, {kBoardW - 0.016f, 0.078f}, kColInkFrame);
        EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                        0.0f, -0.268f, 0.0065f, match.recordCallout, 0.032f, kColTextAmber, TextAlign::Center, 42);
    }
}

void VrUi::BuildTelemetryHud(
    const TableTransform& tableTransform,
    const TelemetrySnapshot& telemetry,
    const GameSettings& settings,
    UiRenderList& outRenderList) const {
    const Vec3 hudPosTable{1.05f, 2.02f, -(kTableHalfLength + 0.50f)};
    const Quat hudRotTable = (Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, -0.32f) *
                              Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, 0.18f)).Normalized();

    const Vec3 hudPos = tableTransform.TableToStage(hudPosTable);
    const Quat hudRot = tableTransform.TableToStageRot(hudRotTable);
    const PanelBasis b = MakeBasis(hudPos, hudRot);

    constexpr float kHudW = 0.52f;
    constexpr float kHudH = 0.24f;

    Vec4 fpsCol = kColTextGreen;
    if (telemetry.fps > 1.0f) {
        if (telemetry.fps < settings.refreshRateHz - 8.0f) {
            fpsCol = kColTextRed;
        } else if (telemetry.fps < settings.refreshRateHz - 2.0f) {
            fpsCol = kColTextAmber;
        }
    } else {
        fpsCol = kColTextCyan;
    }

    EmitQuad(outRenderList, b.origin, b.rot, {kHudW + 0.015f, kHudH + 0.015f},
             telemetry.thermalWarning ? kColTextRed : kColInkFrame);
    EmitQuad(outRenderList, b.origin + b.normal * 0.0015f, b.rot, {kHudW, kHudH},
             {0.035f, 0.047f, 0.071f, 0.84f});

    char line1[32];
    std::snprintf(line1, sizeof(line1), "%.0f FPS  %.1f MS",
                  static_cast<double>(telemetry.fps),
                  static_cast<double>(telemetry.frameTimeMs));
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, 0.068f, 0.0035f, line1, 0.030f, fpsCol, TextAlign::Center, 20);

    char line2[32];
    std::snprintf(line2, sizeof(line2), "%.0fHZ FFR:%s %uX",
                  static_cast<double>(settings.refreshRateHz),
                  FoveationTinyName(settings.foveation),
                  static_cast<unsigned>(settings.msaaSamples));
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, 0.000f, 0.0035f, line2, 0.026f, kColTextWhite, TextAlign::Center, 20);

    const char* line3 = telemetry.thermalWarning ? "THERMAL WARN!" : "THERM OK";
    const Vec4 thermCol = telemetry.thermalWarning ? kColTextRed : kColTextGreen;
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, -0.068f, 0.0035f, line3, 0.026f, thermCol, TextAlign::Center, 16);
}

void VrUi::BuildMenuPanel(
    const FrameInput& input,
    const XrCapabilities& caps,
    GameSettings& inOutSettings,
    UiRenderList& outRenderList,
    UiActions& outActions) {
    activeLaserHand_ = SelectPointerHand(input, inOutSettings);
    outActions.feedbackHand = activeLaserHand_;

    const HandInput& ptr = input.hands[(activeLaserHand_ == Hand::Left) ? 0 : 1];
    const PanelBasis b = MakeBasis(panelCenterStage_, panelRotStage_);

    // 1. Ray-plane intersection for hover & click
    bool rayHitPanel = false;
    float hitLx = 0.0f;
    float hitLy = 0.0f;
    Vec3 rayStart = ptr.aimPos;
    Vec3 rayEnd = ptr.aimPos;

    if (ptr.tracked) {
        const Vec3 rayDir = Normalized(ptr.aimRot.RotateVec({0.0f, 0.0f, -1.0f}), {0.0f, 0.0f, -1.0f});
        const float denom = Dot(rayDir, b.normal);
        if (denom < -1e-4f) {
            const float t = Dot(b.origin - rayStart, b.normal) / denom;
            if (t > 0.02f && t < 4.0f) {
                const Vec3 hitPos = rayStart + rayDir * t;
                const Vec3 rel = hitPos - b.origin;
                const float lx = Dot(rel, b.right);
                const float ly = Dot(rel, b.up);
                if (std::fabs(lx) <= kPanelHalfW && std::fabs(ly) <= kPanelHalfH) {
                    rayHitPanel = true;
                    hitLx = lx;
                    hitLy = ly;
                    rayEnd = hitPos;
                }
            }
        }
        if (!rayHitPanel) {
            rayEnd = rayStart + rayDir * 1.6f;
        }
    }

    // 2. Define interactive hit rects for current frame BEFORE drawing so hover state is zero-latency,
    //    or draw using prev frame / compute rects in two quick passes.
    //    Actually, let's build the widget layout list first? Even simpler:
    //    We compute the exact rects for the active tab, hit-test them RIGHT NOW against (hitLx, hitLy),
    //    process trigger click IMMEDIATELY, and THEN emit the updated quads!
    std::array<UiRect2D, 24> rects{};
    int32_t rectCount = 0;

    // Tab bar hit rects
    constexpr float kTabY = 0.218f;
    constexpr float kTabW = 0.228f;
    constexpr float kTabH = 0.050f;
    constexpr float kTabXs[4] = {-0.360f, -0.120f, 0.120f, 0.360f};
    rects[rectCount++] = {kTabPlay,   kTabXs[0], kTabY, kTabW, kTabH};
    rects[rectCount++] = {kTabPerf,   kTabXs[1], kTabY, kTabW, kTabH};
    rects[rectCount++] = {kTabStyle,  kTabXs[2], kTabY, kTabW, kTabH};
    rects[rectCount++] = {kTabPaddle, kTabXs[3], kTabY, kTabW, kTabH};

    // Content grid geometry (2 cols)
    constexpr float kColL = -0.245f;
    constexpr float kColR = 0.245f;
    constexpr float kColW = 0.460f;
    constexpr float kStepBtnW = 0.068f;
    constexpr float kStepGap = 0.008f;
    constexpr float kStepMidW = kColW - 2.0f * (kStepBtnW + kStepGap);
    constexpr float kStepOff = kStepMidW * 0.5f + kStepGap + kStepBtnW * 0.5f;

    auto addCellRect = [&](int32_t id, float cx, float cy, float h) {
        if (rectCount < static_cast<int32_t>(rects.size())) {
            rects[rectCount++] = {id, cx, cy, kColW, h};
        }
    };
    auto addStepperRects = [&](int32_t decId, int32_t incId, float cx, float cy, float h) {
        if (rectCount + 1 < static_cast<int32_t>(rects.size())) {
            rects[rectCount++] = {decId, cx - kStepOff, cy, kStepBtnW, h};
            rects[rectCount++] = {incId, cx + kStepOff, cy, kStepBtnW, h};
        }
    };

    constexpr float kRow4[4] = {0.128f, 0.048f, -0.032f, -0.112f};
    constexpr float kRowH4 = 0.058f;
    constexpr float kRow5[5] = {0.132f, 0.072f, 0.012f, -0.048f, -0.108f};
    constexpr float kRowH5 = 0.050f;
    constexpr float kRow6[6] = {0.140f, 0.080f, 0.020f, -0.040f, -0.100f, -0.160f};
    constexpr float kRowH6 = 0.048f;
    constexpr float kFullW = (kColR - kColL) + kColW;

    const bool usesMachineInterval =
        (inOutSettings.gameMode == GameMode::TrainingMachine ||
         inOutSettings.gameMode == GameMode::SmashPractice);

    if (activeTab_ == 0) {
        addCellRect(kPlayMode, kColL, kRow4[0], kRowH4);
        addCellRect(kPlayOpponent, kColR, kRow4[0], kRowH4);
        addCellRect(kPlayFeed, kColL, kRow4[1], kRowH4);
        if (usesMachineInterval) {
            addStepperRects(kPlayIntervalDec, kPlayIntervalInc, kColR, kRow4[1], kRowH4);
        } else if (inOutSettings.gameMode == GameMode::TargetSmash) {
            addCellRect(kPlayGlassInfinite, kColR, kRow4[1], kRowH4); // BREAK GLASS nao tem replay
        } else {
            addCellRect(kPlayReplay, kColR, kRow4[1], kRowH4);
        }
        addCellRect(kPlaySets, kColL, kRow4[2], kRowH4);
        addCellRect(kPlayReset, kColR, kRow4[2], kRowH4);
        addCellRect(kPlayRecenter, kColL, kRow4[3], kRowH4);
        addCellRect(kPlayResume, kColR, kRow4[3], kRowH4);
        addStepperRects(kPlayBallSpdDec, kPlayBallSpdInc, kColL, -0.178f, 0.048f);
        addCellRect(kPlaySlowMode, kColR, -0.178f, 0.048f);
        addCellRect(kPlayInfiniteHero, kColL, -0.234f, 0.048f);
        addCellRect(kPlayDropSpeed, kColR, -0.234f, 0.048f);
    } else if (activeTab_ == 1) {
        addCellRect(kPerfHz, kColL, kRow4[0], kRowH4);
        addCellRect(kPerfRes, kColR, kRow4[0], kRowH4);
        addCellRect(kPerfMsaa, kColL, kRow4[1], kRowH4);
        addCellRect(kPerfFfr, kColR, kRow4[1], kRowH4);
        addCellRect(kPerfCpu, kColL, kRow4[2], kRowH4);
        addCellRect(kPerfGpu, kColR, kRow4[2], kRowH4);
        addCellRect(kPerfColor, kColL, kRow4[3], kRowH4);
        addCellRect(kPerfResume, kColR, kRow4[3], kRowH4);
        addCellRect(kPerfShotHud, kColL, -0.178f, 0.048f);
    } else if (activeTab_ == 2) {
        addCellRect(kStylePreset, kColL, kRow5[0], kRowH5);
        addCellRect(kStyleOutlines, kColR, kRow5[0], kRowH5);
        addCellRect(kStyleSpeedLines, kColL, kRow5[1], kRowH5);
        addCellRect(kStyleBallTrail, kColR, kRow5[1], kRowH5);
        addStepperRects(kAudioMasterDec, kAudioMasterInc, kColL, kRow5[2], kRowH5);
        addStepperRects(kAudioSfxDec, kAudioSfxInc, kColR, kRow5[2], kRowH5);
        addCellRect(kAudioMute, kColL, kRow5[3], kRowH5);
        addCellRect(kAudioHaptics, kColR, kRow5[3], kRowH5);
        addStepperRects(kAudioMusicDec, kAudioMusicInc, kColL, kRow5[4], kRowH5);
        addCellRect(kStyleResume, kColR, kRow5[4], kRowH5);
    } else {
        addCellRect(kPaddleHand, kColL, kRow6[0], kRowH6);
        addCellRect(kPaddleGrip, kColR, kRow6[0], kRowH6);
        addCellRect(kPaddleRubber, kColL, kRow6[1], kRowH6);
        addCellRect(kPhysDualPaddle, kColR, kRow6[1], kRowH6);
        addStepperRects(kPaddlePitchDec, kPaddlePitchInc, kColL, kRow6[2], kRowH6);
        addStepperRects(kPhysYawDec, kPhysYawInc, kColR, kRow6[2], kRowH6);
        addStepperRects(kPhysRollDec, kPhysRollInc, kColL, kRow6[3], kRowH6);
        addCellRect(kPhysAutoAlign, kColR, kRow6[3], kRowH6);
        addStepperRects(kPhysTableHDec, kPhysTableHInc, kColL, kRow6[4], kRowH6);
        addStepperRects(kPhysSpinDec, kPhysSpinInc, kColR, kRow6[4], kRowH6);
        if (rectCount < static_cast<int32_t>(rects.size())) {
            rects[rectCount++] = {kPaddleResume, 0.0f, kRow6[5], kFullW, kRowH6};
        }
    }

    hoveredWidgetId_ = -1;
    if (rayHitPanel) {
        for (int32_t i = 0; i < rectCount; ++i) {
            if (HitTestRect(rects[i], hitLx, hitLy)) {
                hoveredWidgetId_ = rects[i].id;
                break;
            }
        }
    }

    if (hoveredWidgetId_ != -1 && hoveredWidgetId_ != prevHoveredWidgetId_) {
        outActions.emitHoverFeedback = true;
    }

    // 3. Handle Trigger Click
    if (ptr.tracked && ptr.triggerJustPressed && hoveredWidgetId_ != -1) {
        outActions.emitClickFeedback = true;
        bool settingsChanged = false;

        switch (hoveredWidgetId_) {
            case kTabPlay:   activeTab_ = 0; break;
            case kTabPerf:   activeTab_ = 1; break;
            case kTabStyle:  activeTab_ = 2; break;
            case kTabPaddle: activeTab_ = 3; break;

            // PLAY
            case kPlayMode:
                inOutSettings.gameMode = static_cast<GameMode>((static_cast<uint8_t>(inOutSettings.gameMode) + 1) % 8);
                outActions.modeOrOpponentChanged = true;
                settingsChanged = true;
                break;
            case kPlayOpponent:
                inOutSettings.opponent = static_cast<OpponentId>((static_cast<uint8_t>(inOutSettings.opponent) + 1) % 4);
                outActions.modeOrOpponentChanged = true;
                settingsChanged = true;
                break;
            case kPlayFeed:
                if (inOutSettings.gameMode == GameMode::ServeBot) {
                    inOutSettings.botReturnStyle = static_cast<BotReturnStyle>(
                        (static_cast<uint8_t>(inOutSettings.botReturnStyle) + 1) % 3);
                } else {
                    inOutSettings.machineFeed = static_cast<BallFeedType>(
                        (static_cast<uint8_t>(inOutSettings.machineFeed) + 1) % 5);
                }
                settingsChanged = true;
                break;
            case kPlayIntervalDec:
                inOutSettings.machineIntervalSec -= 0.1f;
                settingsChanged = true;
                break;
            case kPlayIntervalInc:
                inOutSettings.machineIntervalSec += 0.1f;
                settingsChanged = true;
                break;
            case kPlayReplay:
                outActions.replayRequested = true;
                menuOpen_ = false;
                break;
            case kPlayBallSpdDec:
                inOutSettings.ballSpeedScale -= 0.10f;
                settingsChanged = true;
                break;
            case kPlayBallSpdInc:
                inOutSettings.ballSpeedScale += 0.10f;
                settingsChanged = true;
                break;
            case kPlaySlowMode:
                inOutSettings.slowMoMode = static_cast<uint8_t>((inOutSettings.slowMoMode + 1) % 3);
                settingsChanged = true;
                break;
            case kPlaySets:
                inOutSettings.setsToWin = static_cast<uint8_t>((inOutSettings.setsToWin % 3) + 1);
                outActions.modeOrOpponentChanged = true;
                settingsChanged = true;
                break;
            case kPlayReset:
                outActions.resetMatchRequested = true;
                break;
            case kPlayRecenter:
                outActions.recenterTableRequested = true;
                break;
            case kPlayResume:
            case kPerfResume:
            case kStyleResume:
            case kPaddleResume:
                menuOpen_ = false;
                break;

            // QUEST PERF
            case kPerfHz:
                inOutSettings.refreshRateHz = NextRefreshRate(inOutSettings.refreshRateHz, caps);
                outActions.refreshRateChanged = true;
                settingsChanged = true;
                break;
            case kPerfRes:
                inOutSettings.resolutionScale = NextResolutionScale(inOutSettings.resolutionScale);
                outActions.swapchainRecreateRequested = true;
                settingsChanged = true;
                break;
            case kPerfMsaa:
                inOutSettings.msaaSamples = NextMsaaSamples(inOutSettings.msaaSamples, caps.maxGlSamples);
                settingsChanged = true;
                break;
            case kPerfFfr:
                inOutSettings.foveation = static_cast<FoveationMode>((static_cast<uint8_t>(inOutSettings.foveation) + 1) % 6);
                outActions.foveationChanged = true;
                settingsChanged = true;
                break;
            case kPerfCpu:
                inOutSettings.cpuLevel = static_cast<PerfLevel>((static_cast<uint8_t>(inOutSettings.cpuLevel) + 1) % 4);
                outActions.perfLevelChanged = true;
                settingsChanged = true;
                break;
            case kPerfGpu:
                inOutSettings.gpuLevel = static_cast<PerfLevel>((static_cast<uint8_t>(inOutSettings.gpuLevel) + 1) % 4);
                outActions.perfLevelChanged = true;
                settingsChanged = true;
                break;
            case kPerfColor:
                inOutSettings.colorSpace = (inOutSettings.colorSpace == ColorSpaceMode::QuestNative)
                                               ? ColorSpaceMode::Rec709
                                               : ColorSpaceMode::QuestNative;
                outActions.colorSpaceChanged = true;
                settingsChanged = true;
                break;

            // VISUAL / AUDIO
            case kStylePreset:
                inOutSettings.visualPreset = static_cast<VisualPreset>((static_cast<uint8_t>(inOutSettings.visualPreset) + 1) % 4);
                settingsChanged = true;
                break;
            case kStyleOutlines:
                inOutSettings.animeOutlines = !inOutSettings.animeOutlines;
                settingsChanged = true;
                break;
            case kPlayInfiniteHero:
                inOutSettings.infiniteHero = !inOutSettings.infiniteHero;
                settingsChanged = true;
                break;
            case kPlayGlassInfinite:
                inOutSettings.glassInfinite = !inOutSettings.glassInfinite;
                settingsChanged = true;
                break;
            case kPlayDropSpeed:
                inOutSettings.glassDropSpeed = static_cast<uint8_t>((inOutSettings.glassDropSpeed + 1u) % 3u);
                settingsChanged = true;
                break;
            case kPerfShotHud:
                inOutSettings.showShotHud = !inOutSettings.showShotHud;
                settingsChanged = true;
                break;
            case kStyleSpeedLines:
                inOutSettings.animeSpeedLines = !inOutSettings.animeSpeedLines;
                settingsChanged = true;
                break;
            case kStyleBallTrail:
                inOutSettings.animeBallTrail = !inOutSettings.animeBallTrail;
                settingsChanged = true;
                break;
            case kAudioMasterDec:
                inOutSettings.masterVolume -= 0.05f;
                settingsChanged = true;
                break;
            case kAudioMasterInc:
                inOutSettings.masterVolume += 0.05f;
                settingsChanged = true;
                break;
            case kAudioSfxDec:
                inOutSettings.sfxVolume -= 0.05f;
                settingsChanged = true;
                break;
            case kAudioSfxInc:
                inOutSettings.sfxVolume += 0.05f;
                settingsChanged = true;
                break;
            case kAudioMute:
                inOutSettings.muteAudio = !inOutSettings.muteAudio;
                settingsChanged = true;
                break;
            case kAudioHaptics:
                inOutSettings.hapticsEnabled = !inOutSettings.hapticsEnabled;
                settingsChanged = true;
                break;
            case kAudioMusicDec:
                if (inOutSettings.musicEnabled) {
                    inOutSettings.musicVolume -= 0.10f;
                    if (inOutSettings.musicVolume < 0.05f) {
                        inOutSettings.musicVolume = 0.0f;
                        inOutSettings.musicEnabled = false;
                    }
                } else {
                    inOutSettings.musicVolume = 0.0f;
                }
                settingsChanged = true;
                break;
            case kAudioMusicInc:
                if (!inOutSettings.musicEnabled) {
                    inOutSettings.musicEnabled = true;
                    inOutSettings.musicVolume = std::max(0.0f, inOutSettings.musicVolume) + 0.10f;
                } else {
                    inOutSettings.musicVolume += 0.10f;
                }
                settingsChanged = true;
                break;

            // PADDLE / PHYS
            case kPaddleHand:
                inOutSettings.dominantHand = (inOutSettings.dominantHand == Hand::Right) ? Hand::Left : Hand::Right;
                settingsChanged = true;
                break;
            case kPaddleGrip:
                inOutSettings.gripStyle = (inOutSettings.gripStyle == GripStyle::Shakehand) ? GripStyle::Penhold : GripStyle::Shakehand;
                settingsChanged = true;
                break;
            case kPaddleRubber:
                inOutSettings.rubberType = static_cast<RubberType>((static_cast<uint8_t>(inOutSettings.rubberType) + 1) % 3);
                settingsChanged = true;
                break;
            case kPaddlePitchDec:
                inOutSettings.gripPitchOffsetDeg -= 5.0f;
                settingsChanged = true;
                break;
            case kPaddlePitchInc:
                inOutSettings.gripPitchOffsetDeg += 5.0f;
                settingsChanged = true;
                break;
            case kPhysYawDec:
                inOutSettings.gripYawOffsetDeg -= 5.0f;
                settingsChanged = true;
                break;
            case kPhysYawInc:
                inOutSettings.gripYawOffsetDeg += 5.0f;
                settingsChanged = true;
                break;
            case kPhysRollDec:
                inOutSettings.gripRollOffsetDeg -= 5.0f;
                settingsChanged = true;
                break;
            case kPhysRollInc:
                inOutSettings.gripRollOffsetDeg += 5.0f;
                settingsChanged = true;
                break;
            case kPhysAutoAlign:
                inOutSettings.gripPitchOffsetDeg = 0.0f;
                inOutSettings.gripYawOffsetDeg = 0.0f;
                inOutSettings.gripRollOffsetDeg = 0.0f;
                settingsChanged = true;
                break;
            case kPhysTableHDec:
                inOutSettings.tableHeight -= 0.02f;
                settingsChanged = true;
                break;
            case kPhysTableHInc:
                inOutSettings.tableHeight += 0.02f;
                settingsChanged = true;
                break;
            case kPhysSpinDec:
                inOutSettings.spinMultiplier -= 0.05f;
                settingsChanged = true;
                break;
            case kPhysSpinInc:
                inOutSettings.spinMultiplier += 0.05f;
                settingsChanged = true;
                break;
            case kPhysOneCtrl:
                inOutSettings.oneControllerMode = !inOutSettings.oneControllerMode;
                settingsChanged = true;
                break;
            case kPhysDualPaddle:
                // Ciclo de 3 estados da mão livre (restaura o toggle de ONE CONTROLLER, perdido
                // quando a celula foi substituida pelo 2-PADDLE): BALL -> PADDLE -> ONE CTRL -> BALL.
                if (inOutSettings.oneControllerMode) {
                    inOutSettings.oneControllerMode = false;
                    inOutSettings.dualPaddleMode = false;
                } else if (inOutSettings.dualPaddleMode) {
                    inOutSettings.oneControllerMode = true;
                    inOutSettings.dualPaddleMode = false;
                } else {
                    inOutSettings.dualPaddleMode = true;
                }
                settingsChanged = true;
                break;

            default:
                break;
        }

        if (settingsChanged) {
            inOutSettings = SettingsStore::Sanitize(inOutSettings);
            outActions.settingsDirtyToSave = true;
        }
    }

    if (!menuOpen_) {
        hoveredWidgetId_ = -1;
        return;
    }

    // 4. Emit Panel Quads
    const Vec4 panelBg = (inOutSettings.visualPreset == VisualPreset::MangaBW) ? kColPanelBgManga : kColPanelBg;
    EmitQuad(outRenderList, b.origin, b.rot, {kPanelWidth + 0.022f, kPanelHeight + 0.022f}, kColInkFrame);
    EmitQuad(outRenderList, b.origin + b.normal * 0.001f, b.rot, {kPanelWidth, kPanelHeight}, panelBg);
    EmitQuad(outRenderList, b.origin + b.up * 0.258f + b.normal * 0.002f, b.rot, {kPanelWidth - 0.04f, 0.003f}, kColTextCyan);

    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    -0.48f, 0.285f, 0.004f, "HERO PING PONG VR", 0.026f, kColTextWhite, TextAlign::Left);
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.48f, 0.285f, 0.004f, "B/Y/MENU", 0.020f, kColTextMuted, TextAlign::Right);

    // Tabs
    std::array<UiRect2D, 24> dummyRects{};
    int32_t dummyCount = 0;

    const char* tabLabels[4] = {"PLAY", "QUEST PERF", "VIS/AUDIO", "PADDLE/PHY"};
    const int32_t tabIds[4] = {kTabPlay, kTabPerf, kTabStyle, kTabPaddle};
    for (int i = 0; i < 4; ++i) {
        const bool isActive = (activeTab_ == static_cast<uint8_t>(i));
        if (isActive) {
            const bool isHovered = (hoveredWidgetId_ == tabIds[i]);
            const float zBorder = isHovered ? 0.0054f : 0.0024f;
            const float zAccent = isHovered ? 0.0070f : 0.0040f;
            const Vec3 borderCenter = b.origin + b.right * kTabXs[i] + b.up * kTabY + b.normal * zBorder;
            EmitQuad(outRenderList, borderCenter, b.rot, {kTabW + 0.008f, kTabH + 0.008f}, kColTextCyan);
            const Vec3 accentCenter =
                b.origin + b.right * kTabXs[i] + b.up * (kTabY - kTabH * 0.5f + 0.0035f) + b.normal * zAccent;
            EmitQuad(outRenderList, accentCenter, b.rot, {kTabW - 0.012f, 0.0045f}, kColTextCyan);
        }
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, tabIds[i],
                  kTabXs[i], kTabY, kTabW, kTabH, tabLabels[i], 0.021f, hoveredWidgetId_,
                  isActive ? kColBtnActive : kColBtnIdle,
                  isActive ? kColBtnActive : kColBtnHover,
                  kColTextWhite);
    }

    char lbl[32];
    if (activeTab_ == 0) {
        std::snprintf(lbl, sizeof(lbl), "MODE: %s", GameModeShortName(inOutSettings.gameMode));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayMode,
                  kColL, kRow4[0], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "OPP: %s", OpponentShortName(inOutSettings.opponent));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayOpponent,
                  kColR, kRow4[0], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover,
                  OpponentAuraColor(inOutSettings.opponent));

        if (inOutSettings.gameMode == GameMode::ServeBot) {
            std::snprintf(lbl, sizeof(lbl), "BOT: %s", BotReturnStyleShortName(inOutSettings.botReturnStyle));
        } else {
            std::snprintf(lbl, sizeof(lbl), "FEED: %s", FeedShortName(inOutSettings.machineFeed));
        }
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayFeed,
                  kColL, kRow4[1], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        if (usesMachineInterval) {
            std::snprintf(lbl, sizeof(lbl), "INT: %.1FS", static_cast<double>(inOutSettings.machineIntervalSec));
            AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kPlayIntervalDec, kPlayIntervalInc,
                       kColR, kRow4[1], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_);
        } else if (inOutSettings.gameMode == GameMode::TargetSmash) {
            AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayGlassInfinite,
                      kColR, kRow4[1], kColW, kRowH4,
                      inOutSettings.glassInfinite ? "BALLS: INFINITE" : "BALLS: X ONLY", 0.022f, hoveredWidgetId_,
                      inOutSettings.glassInfinite ? kColBtnWarn : kColBtnIdle,
                      inOutSettings.glassInfinite ? kColBtnWarnHover : kColBtnHover, kColTextAmber);
        } else {
            AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayReplay,
                      kColR, kRow4[1], kColW, kRowH4, "REPLAY 0.3X", 0.022f, hoveredWidgetId_,
                      kColBtnIdle, kColBtnHover, kColTextCyan);
        }

        std::snprintf(lbl, sizeof(lbl), "SETS: %u (BO%u)",
                      static_cast<unsigned>(inOutSettings.setsToWin),
                      static_cast<unsigned>(inOutSettings.setsToWin * 2 - 1));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlaySets,
                  kColL, kRow4[2], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayReset,
                  kColR, kRow4[2], kColW, kRowH4, "RESET MATCH", 0.022f, hoveredWidgetId_, kColBtnWarn, kColBtnWarnHover);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayRecenter,
                  kColL, kRow4[3], kColW, kRowH4, "RECENTER TABLE", 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayResume,
                  kColR, kRow4[3], kColW, kRowH4, "RESUME PLAY", 0.022f, hoveredWidgetId_, kColBtnCta, kColBtnCtaHover, kColCtaText);

        std::snprintf(lbl, sizeof(lbl), "SPD: %d%%",
                      static_cast<int>(std::lround(inOutSettings.ballSpeedScale * 100.0f)));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kPlayBallSpdDec, kPlayBallSpdInc,
                   kColL, -0.178f, kColW, 0.048f, lbl, 0.020f, hoveredWidgetId_);

        const char* slowLbl = (inOutSettings.slowMoMode >= 2)
            ? "SLOW: INFINITE"
            : ((inOutSettings.slowMoMode == 1) ? "SLOW: LONG 12S" : "SLOW: 4S");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlaySlowMode,
                  kColR, -0.178f, kColW, 0.048f, slowLbl, 0.020f, hoveredWidgetId_,
                  kColBtnIdle, kColBtnHover, kColTextCyan);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayInfiniteHero,
                  kColL, -0.234f, kColW, 0.048f,
                  inOutSettings.infiniteHero ? "ULT: INFINITE" : "ULT: NORMAL", 0.020f, hoveredWidgetId_,
                  inOutSettings.infiniteHero ? kColBtnWarn : kColBtnIdle,
                  inOutSettings.infiniteHero ? kColBtnWarnHover : kColBtnHover, kColTextAmber);

        {
            static const char* kDropLbl[3] = {"DROP: SLOW", "DROP: FLOAT", "DROP: NORMAL"};
            AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPlayDropSpeed,
                      kColR, -0.234f, kColW, 0.048f, kDropLbl[std::min<uint32_t>(inOutSettings.glassDropSpeed, 2u)],
                      0.020f, hoveredWidgetId_, kColBtnIdle, kColBtnHover, kColTextCyan);
        }
    } else if (activeTab_ == 1) {
        std::snprintf(lbl, sizeof(lbl), "HZ: %.0f", static_cast<double>(inOutSettings.refreshRateHz));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfHz,
                  kColL, kRow4[0], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "RES: %.1fX", static_cast<double>(inOutSettings.resolutionScale));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfRes,
                  kColR, kRow4[0], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "MSAA: %uX", static_cast<unsigned>(inOutSettings.msaaSamples));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfMsaa,
                  kColL, kRow4[1], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "FFR: %s", FoveationShortName(inOutSettings.foveation));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfFfr,
                  kColR, kRow4[1], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "CPU: %s", PerfLevelShortName(inOutSettings.cpuLevel));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfCpu,
                  kColL, kRow4[2], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "GPU: %s", PerfLevelShortName(inOutSettings.gpuLevel));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfGpu,
                  kColR, kRow4[2], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "COLOR: %s",
                      (inOutSettings.colorSpace == ColorSpaceMode::QuestNative) ? "QUEST" : "REC709");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfColor,
                  kColL, kRow4[3], kColW, kRowH4, lbl, 0.022f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfResume,
                  kColR, kRow4[3], kColW, kRowH4, "RESUME PLAY", 0.022f, hoveredWidgetId_, kColBtnCta, kColBtnCtaHover, kColCtaText);

        // HUD km/h/RPM preso na visao: OFF deixa a gravacao limpa (overlay aplicado depois no PC)
        std::snprintf(lbl, sizeof(lbl), "HUD KM/H: %s", inOutSettings.showShotHud ? "ON" : "OFF");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPerfShotHud,
                  kColL, -0.178f, kColW, 0.048f, lbl, 0.020f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);
    } else if (activeTab_ == 2) {
        std::snprintf(lbl, sizeof(lbl), "STYLE: %s", VisualPresetShortName(inOutSettings.visualPreset));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kStylePreset,
                  kColL, kRow5[0], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "OUTLINES: %s", inOutSettings.animeOutlines ? "ON" : "OFF");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kStyleOutlines,
                  kColR, kRow5[0], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "SPEEDLINE: %s", inOutSettings.animeSpeedLines ? "ON" : "OFF");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kStyleSpeedLines,
                  kColL, kRow5[1], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "TRAIL: %s", inOutSettings.animeBallTrail ? "ON" : "OFF");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kStyleBallTrail,
                  kColR, kRow5[1], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "MSTR: %d%%", static_cast<int>(std::lround(inOutSettings.masterVolume * 100.0f)));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kAudioMasterDec, kAudioMasterInc,
                   kColL, kRow5[2], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_);

        std::snprintf(lbl, sizeof(lbl), "SFX: %d%%", static_cast<int>(std::lround(inOutSettings.sfxVolume * 100.0f)));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kAudioSfxDec, kAudioSfxInc,
                   kColR, kRow5[2], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_);

        std::snprintf(lbl, sizeof(lbl), "MUTE: %s", inOutSettings.muteAudio ? "ON" : "OFF");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kAudioMute,
                  kColL, kRow5[3], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_,
                  inOutSettings.muteAudio ? kColBtnWarn : kColBtnIdle,
                  inOutSettings.muteAudio ? kColBtnWarnHover : kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "HAPTICS: %s", inOutSettings.hapticsEnabled ? "ON" : "OFF");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kAudioHaptics,
                  kColR, kRow5[3], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        if (!inOutSettings.musicEnabled || inOutSettings.musicVolume <= 0.001f) {
            std::snprintf(lbl, sizeof(lbl), "BGM: OFF");
        } else {
            std::snprintf(lbl, sizeof(lbl), "BGM: %d%%",
                          static_cast<int>(std::lround(inOutSettings.musicVolume * 100.0f)));
        }
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kAudioMusicDec, kAudioMusicInc,
                   kColL, kRow5[4], kColW, kRowH5, lbl, 0.021f, hoveredWidgetId_);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kStyleResume,
                  kColR, kRow5[4], kColW, kRowH5, "RESUME PLAY", 0.021f, hoveredWidgetId_, kColBtnCta, kColBtnCtaHover, kColCtaText);
    } else {
        std::snprintf(lbl, sizeof(lbl), "HAND: %s", (inOutSettings.dominantHand == Hand::Right) ? "RIGHT" : "LEFT");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPaddleHand,
                  kColL, kRow6[0], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "GRIP: %s", (inOutSettings.gripStyle == GripStyle::Shakehand) ? "SHAKE" : "PEN");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPaddleGrip,
                  kColR, kRow6[0], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        std::snprintf(lbl, sizeof(lbl), "RUBBER: %s", RubberShortName(inOutSettings.rubberType));
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPaddleRubber,
                  kColL, kRow6[1], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_, kColBtnIdle, kColBtnHover);

        const char* offhandLbl = inOutSettings.oneControllerMode
            ? "ONE CONTROLLER"
            : (inOutSettings.dualPaddleMode ? "OFFHAND: PADDLE" : "OFFHAND: BALL");
        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPhysDualPaddle,
                  kColR, kRow6[1], kColW, kRowH6, offhandLbl, 0.020f, hoveredWidgetId_,
                  kColBtnIdle, kColBtnHover,
                  (inOutSettings.dualPaddleMode || inOutSettings.oneControllerMode) ? kColTextCyan
                                                                                    : kColTextWhite);

        std::snprintf(lbl, sizeof(lbl), "PITCH: %+d", static_cast<int>(std::lround(inOutSettings.gripPitchOffsetDeg)));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kPaddlePitchDec, kPaddlePitchInc,
                   kColL, kRow6[2], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_);

        std::snprintf(lbl, sizeof(lbl), "YAW: %+d", static_cast<int>(std::lround(inOutSettings.gripYawOffsetDeg)));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kPhysYawDec, kPhysYawInc,
                   kColR, kRow6[2], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_);

        std::snprintf(lbl, sizeof(lbl), "ROLL: %+d", static_cast<int>(std::lround(inOutSettings.gripRollOffsetDeg)));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kPhysRollDec, kPhysRollInc,
                   kColL, kRow6[3], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPhysAutoAlign,
                  kColR, kRow6[3], kColW, kRowH6, "AUTO ALIGN", 0.020f, hoveredWidgetId_,
                  kColBtnIdle, kColBtnHover, kColTextCyan);

        std::snprintf(lbl, sizeof(lbl), "TBL H: %.2fM", static_cast<double>(inOutSettings.tableHeight));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kPhysTableHDec, kPhysTableHInc,
                   kColL, kRow6[4], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_);

        std::snprintf(lbl, sizeof(lbl), "SPIN: %.2fX", static_cast<double>(inOutSettings.spinMultiplier));
        AddStepper(outRenderList, font_, b, dummyRects, dummyCount, kPhysSpinDec, kPhysSpinInc,
                   kColR, kRow6[4], kColW, kRowH6, lbl, 0.020f, hoveredWidgetId_);

        AddButton(outRenderList, font_, b, dummyRects, dummyCount, kPaddleResume,
                  0.0f, kRow6[5], kFullW, kRowH6, "RESUME PLAY", 0.021f, hoveredWidgetId_, kColBtnCta, kColBtnCtaHover, kColCtaText);
    }

    // Footer status line
    EmitTextOnPlane(outRenderList, font_, b.origin, b.rot, b.right, b.up, b.normal,
                    0.0f, -0.291f, 0.004f, "PAUSED - AIM & TRIGGER", 0.018f, kColTextMuted, TextAlign::Center);

    // 5. Laser pointer line & panel hit reticle
    if (ptr.tracked) {
        const Vec4 laserCol = rayHitPanel
                                  ? Vec4{0.20f, 0.92f, 1.00f, 0.95f}
                                  : Vec4{0.55f, 0.72f, 0.85f, 0.45f};
        EmitLine(outRenderList, rayStart, rayEnd, laserCol, rayHitPanel ? 0.0022f : 0.0015f);

        if (rayHitPanel) {
            const float reticleSize = (hoveredWidgetId_ != -1) ? 0.016f : 0.011f;
            const Vec4 reticleCol = (hoveredWidgetId_ != -1) ? kColTextAmber : kColTextCyan;
            EmitQuad(outRenderList, rayEnd + b.normal * 0.010f, b.rot,
                     {reticleSize, reticleSize}, reticleCol);
        }
    }
}

} // namespace hpp
