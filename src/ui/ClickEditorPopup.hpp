#pragma once

#include "core/LevelData.hpp"
#include "core/Types.hpp"
#include "ui/TrajectoryCanvasNode.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace gdpp::ui {

    /// @brief Interactive Visual Trajectory & Layout Click Editor replacing the old text-only table.
    /// Renders blue/cyan/red level hitboxes, yellow trajectory curve (red + X on crash), clickable
    /// press/release markers, pan/zoom/scrubbing, live trajectory preview, Auto-Fix From Here,
    /// Watch Autoplay (0% or Here), and exact in-engine Recalculate & Save.
    class ClickEditorPopup : public geode::Popup {
    public:
        using ProfileCallback = std::function<void(gdpp::core::LevelDifficultyProfile const&)>;
        using WatchBotCallback = std::function<void(std::vector<gdpp::core::TickInput>, uint32_t startFromTick)>;
        using AutoFixCallback = std::function<void(std::vector<gdpp::core::TickInput> prefix, uint32_t startFromTick)>;
        using RecalcCallback = std::function<void(std::vector<gdpp::core::TickInput> inputs)>;

        static ClickEditorPopup* create(
            GJGameLevel* level,
            gdpp::core::LevelDifficultyProfile profile,
            ProfileCallback onReanalyzed,
            WatchBotCallback onWatchBot = nullptr,
            AutoFixCallback onAutoFix = nullptr,
            RecalcCallback onRecalcInEngine = nullptr
        );

    protected:
        bool init(
            GJGameLevel* level,
            gdpp::core::LevelDifficultyProfile profile,
            ProfileCallback onReanalyzed,
            WatchBotCallback onWatchBot,
            AutoFixCallback onAutoFix,
            RecalcCallback onRecalcInEngine
        );
        void onExit() override;

        void updateHeaderStats();
        void updateInspectorLabel();
        void refreshPreviewFrom(uint32_t editTick);
        void sortInputsKeepingSelection(std::optional<gdpp::core::TickInput> focusTarget);
        void jumpToChoke(int dir);

        void onNudgeMinus10(cocos2d::CCObject* sender);
        void onNudgeMinus1(cocos2d::CCObject* sender);
        void onNudgePlus1(cocos2d::CCObject* sender);
        void onNudgePlus10(cocos2d::CCObject* sender);
        void onToggleType(cocos2d::CCObject* sender);
        void onAddClick(cocos2d::CCObject* sender);
        void onDeleteSelected(cocos2d::CCObject* sender);
        void onZoomOut(cocos2d::CCObject* sender);
        void onZoomIn(cocos2d::CCObject* sender);
        void onPrevChoke(cocos2d::CCObject* sender);
        void onNextChoke(cocos2d::CCObject* sender);

        void onAutoFixHere(cocos2d::CCObject* sender);
        void onWatchFromStart(cocos2d::CCObject* sender);
        void onWatchFromHere(cocos2d::CCObject* sender);
        void onRecalcAndSave(cocos2d::CCObject* sender);

    private:
        void nudgeSelected(int32_t deltaTicks);

        geode::Ref<GJGameLevel> m_level;
        gdpp::core::LevelDifficultyProfile m_profile;
        gdpp::core::LevelData m_levelData;
        bool m_hasLevelData = false;
        std::optional<gdpp::core::LevelVisualSnapshot> m_snapshot;

        std::vector<gdpp::core::TickInput> m_inputs;
        std::vector<gdpp::core::ActionWindow> m_actions;
        std::optional<size_t> m_selectedIdx;
        size_t m_chokeNavIdx = 0;

        ProfileCallback m_onReanalyzed;
        WatchBotCallback m_onWatchBot;
        AutoFixCallback m_onAutoFix;
        RecalcCallback m_onRecalcInEngine;

        TrajectoryCanvasNode* m_canvas = nullptr;
        cocos2d::CCLabelBMFont* m_summaryLabel = nullptr;
        cocos2d::CCLabelBMFont* m_inspectorLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statusLabel = nullptr;
    };

} // namespace gdpp::ui
