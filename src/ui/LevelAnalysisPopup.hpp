#pragma once

#include "core/Types.hpp"
#include "ui/DifficultyGraphNode.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

namespace gdpp::ui {

    /// @brief Geode v6 popup displaying full Difficulty Curve, stats, Rescan, Load Replay fallback, and Play PP.
    class LevelAnalysisPopup : public geode::Popup {
    public:
        using ProfileCallback = std::function<void(gdpp::core::LevelDifficultyProfile const&)>;
        using ActionCallback = std::function<void()>;

        static LevelAnalysisPopup* create(
            GJGameLevel* level,
            std::optional<gdpp::core::LevelDifficultyProfile> profile,
            ActionCallback onRescan,
            ProfileCallback onProfileUpdated,
            ActionCallback onPlayPP
        );

        void updateProfile(std::optional<gdpp::core::LevelDifficultyProfile> profile);

    protected:
        bool init(
            GJGameLevel* level,
            std::optional<gdpp::core::LevelDifficultyProfile> profile,
            ActionCallback onRescan,
            ProfileCallback onProfileUpdated,
            ActionCallback onPlayPP
        );

        void onExit() override;
        void onRescanPressed(cocos2d::CCObject* sender);
        void onLoadReplayPressed(cocos2d::CCObject* sender);
        void onExportReplayPressed(cocos2d::CCObject* sender);
        void onEditClicksPressed(cocos2d::CCObject* sender);
        void onPlayPPPressed(cocos2d::CCObject* sender);

        void refreshStatsLabels();

    private:
        GJGameLevel* m_level = nullptr;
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
        std::shared_ptr<std::atomic<bool>> m_cancelFlag;
    };

} // namespace gdpp::ui
