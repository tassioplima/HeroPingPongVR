#pragma once

#include "BitmapFont.h"
#include "CoreTypes.h"

namespace hpp {

class VrUi {
public:
    VrUi() = default;

    void Initialize();
    bool IsMenuOpen() const { return menuOpen_; }
    // true se o menu esteve aberto em algum momento deste frame (inclusive quando foi fechado
    // por RESUME/REPLAY/B neste frame). O gatilho que clicou RESUME tambem chega como
    // triggerJustPressed no GameLogic; o main loop deve usar
    // `IsMenuOpen() || CapturedInputThisFrame()` para bloquear gameplay e evitar click-through
    // (saque/Hero Time disparados pelo mesmo clique).
    bool CapturedInputThisFrame() const { return capturedInputThisFrame_; }
    void SetMenuOpen(bool open) {
        if (open && !menuOpen_) {
            panelAnchored_ = false;
            hoveredWidgetId_ = -1;
            prevHoveredWidgetId_ = -1;
            panelBehindTimerSec_ = 0.0f;
        }
        menuOpen_ = open;
    }

    void UpdateAndBuild(
        const FrameInput& input,
        const XrCapabilities& caps,
        const TableTransform& tableTransform,
        const MatchState& match,
        const TelemetrySnapshot& telemetry,
        GameSettings& inOutSettings,
        UiRenderList& outRenderList,
        UiActions& outActions);

    const FontAtlasDesc& GetFontAtlas() const { return font_.GetAtlasDesc(); }

private:
    BitmapFont font_{};
    bool menuOpen_ = true;
    uint8_t activeTab_ = 0;
    int32_t hoveredWidgetId_ = -1;
    int32_t prevHoveredWidgetId_ = -1;

    bool panelAnchored_ = false;
    Vec3 panelCenterStage_{0.0f, 1.45f, -1.05f};
    Quat panelRotStage_ = Quat::Identity();
    Hand activeLaserHand_ = Hand::Right;
    bool capturedInputThisFrame_ = false;
    float panelBehindTimerSec_ = 0.0f;

    // HUD de raquetada preso a visao (canto superior direito), com leve atraso para conforto
    bool shotHudInit_ = false;
    Vec3 shotHudPos_{};
    Quat shotHudRot_ = Quat::Identity();
    uint32_t shotHudSerial_ = 0;
    float shotHudFlash_ = 0.0f;
    void BuildShotHud(const FrameInput& input, const MatchState& match, UiRenderList& outRenderList);
    void BuildSessionRecords(const MatchState& match, const GameSettings& settings, UiRenderList& outRenderList) const;

    void MaybeReanchorLostPanel(const FrameInput& input);

    void AnchorPanelToHmd(const FrameInput& input);
    Hand SelectPointerHand(const FrameInput& input, const GameSettings& settings) const;

    void BuildScoreboard(
        const TableTransform& tableTransform,
        const MatchState& match,
        const GameSettings& settings,
        UiRenderList& outRenderList) const;

    void BuildTelemetryHud(
        const TableTransform& tableTransform,
        const TelemetrySnapshot& telemetry,
        const GameSettings& settings,
        UiRenderList& outRenderList) const;

    void BuildMenuPanel(
        const FrameInput& input,
        const XrCapabilities& caps,
        GameSettings& inOutSettings,
        UiRenderList& outRenderList,
        UiActions& outActions);
};

} // namespace hpp
