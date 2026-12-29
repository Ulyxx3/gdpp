#pragma once

#include "core/Types.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <functional>
#include <optional>
#include <string>

namespace gdpp::ui {

    /// @brief Safe-Noclip PP run summary popup displayed instead of normal level rewards.
    class RunResultsPopup : public geode::Popup {
    public:
        using ActionCallback = std::function<void()>;

        static RunResultsPopup* create(
            gdpp::core::LivePPRunState state,
            std::optional<gdpp::core::LevelDifficultyProfile> profile,
            std::string levelName,
            ActionCallback onRetry,
            ActionCallback onExitLevel,
            ActionCallback onWatchRecorded = nullptr,
            ActionCallback onEditRoute = nullptr
        );

    protected:
        bool init(
            gdpp::core::LivePPRunState state,
            std::optional<gdpp::core::LevelDifficultyProfile> profile,
            std::string levelName,
            ActionCallback onRetry,
            ActionCallback onExitLevel,
            ActionCallback onWatchRecorded,
            ActionCallback onEditRoute
        );

        void onExit() override;
        void onRetryPressed(cocos2d::CCObject* sender);
        void onSubmitPressed(cocos2d::CCObject* sender);
        void onEditRoutePressed(cocos2d::CCObject* sender);
        void onExitLevelPressed(cocos2d::CCObject* sender);

    private:
        gdpp::core::LivePPRunState m_state;
        std::string m_levelName;
        cocos2d::CCLabelBMFont* m_submitStatusLabel = nullptr;
        ActionCallback m_onRetry;
        ActionCallback m_onExitLevel;
        ActionCallback m_onWatchRecorded;
        ActionCallback m_onEditRoute;
        bool m_actionTaken = false;
        bool m_submitting = false;
    };

} // namespace gdpp::ui
