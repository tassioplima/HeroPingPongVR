#pragma once

#include "BitmapFont.h"
#include "CoreTypes.h"

namespace hpp {

class VrUi {
public:
    VrUi() = default;

    void Initialize();
    bool IsMenuOpen() const { return menuOpen_; }
    void SetMenuOpen(bool open) {
        if (open && !menuOpen_) {
            panelAnchored_ = false;
            hoveredWidgetId_ = -1;
            prevHoveredWidgetId_ = -1;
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
