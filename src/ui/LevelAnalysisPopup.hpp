#pragma once

#include "core/Types.hpp"
#include "ui/DifficultyGraphNode.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace gdpp::ui {

    /// @brief Geode v6 popup displaying full Difficulty Curve, stats, Rescan (In-Engine),
    /// Load Replay (optional), Export .gdr2, Edit Route (Visual Trajectory Editor),
    /// Record Bot, Watch Autoplay, and Play PP.
    class LevelAnalysisPopup : public geode::Popup {
    public:
        using ProfileCallback = std::function<void(gdpp::core::LevelDifficultyProfile const&)>;
        using ActionCallback = std::function<void()>;
        using WatchBotCallback = std::function<void(std::vector<gdpp::core::TickInput>, uint32_t startFromTick)>;
        using AutoFixCallback = std::function<void(std::vector<gdpp::core::TickInput> prefix, uint32_t startFromTick)>;
        using RecalcCallback = std::function<void(std::vector<gdpp::core::TickInput> inputs)>;

        static LevelAnalysisPopup* create(
            GJGameLevel* level,
            std::optional<gdpp::core::LevelDifficultyProfile> profile,
            ActionCallback onRescan,
            ProfileCallback onProfileUpdated,
            ActionCallback onPlayPP,
            WatchBotCallback onWatchBot = nullptr,
            ActionCallback onRecordBot = nullptr,
            AutoFixCallback onAutoFix = nullptr,
            RecalcCallback onRecalcInEngine = nullptr
        );

        void updateProfile(std::optional<gdpp::core::LevelDifficultyProfile> profile);
        void openVisualEditor();

    protected:
        bool init(
            GJGameLevel* level,
            std::optional<gdpp::core::LevelDifficultyProfile> profile,
            ActionCallback onRescan,
            ProfileCallback onProfileUpdated,
            ActionCallback onPlayPP,
            WatchBotCallback onWatchBot,
            ActionCallback onRecordBot,
            AutoFixCallback onAutoFix,
            RecalcCallback onRecalcInEngine
        );

        void onExit() override;
        void onRescanPressed(cocos2d::CCObject* sender);
        void onLoadReplayPressed(cocos2d::CCObject* sender);
        void onExportReplayPressed(cocos2d::CCObject* sender);
        void onEditClicksPressed(cocos2d::CCObject* sender);
        void onRecordBotPressed(cocos2d::CCObject* sender);
        void onWatchBotPressed(cocos2d::CCObject* sender);
        void onPlayPPPressed(cocos2d::CCObject* sender);

        void refreshStatsLabels();

    private:
        geode::Ref<GJGameLevel> m_level;
        std::optional<gdpp::core::LevelDifficultyProfile> m_profile;
        DifficultyGraphNode* m_graph = nullptr;
        cocos2d::CCLabelBMFont* m_starLabel = nullptr;
        cocos2d::CCLabelBMFont* m_ppLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statsLine1 = nullptr;
        cocos2d::CCLabelBMFont* m_statsLine2 = nullptr;
        cocos2d::CCLabelBMFont* m_statusLabel = nullptr;

        ActionCallback m_onRescan;
        ProfileCallback m_onProfileUpdated;
        ActionCallback m_onPlayPP;
        WatchBotCallback m_onWatchBot;
        ActionCallback m_onRecordBot;
        AutoFixCallback m_onAutoFix;
        RecalcCallback m_onRecalcInEngine;
        std::shared_ptr<std::atomic<bool>> m_cancelFlag;
        uint64_t m_pendingTaskId = 0;
    };

} // namespace gdpp::ui
