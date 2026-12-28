#pragma once

#include "net/SupabaseClient.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace gdpp::ui {

    /// @brief Global PP Top Players & per-level PP Leaderboard popup backed by Supabase.
    class LeaderboardPopup : public geode::Popup {
    public:
        enum class Tab : uint8_t {
            Global,
            Level
        };

        static LeaderboardPopup* createGlobal();
        static LeaderboardPopup* createForLevel(int32_t levelId, std::string levelName);

    protected:
        bool init(Tab initialTab, int32_t levelId, std::string levelName);
        void onExit() override;

        void switchTab(Tab tab);
        void onGlobalTab(cocos2d::CCObject* sender);
        void onLevelTab(cocos2d::CCObject* sender);
        void onRefreshPressed(cocos2d::CCObject* sender);
        void onOpenPlayer(cocos2d::CCObject* sender);
        void onOpenSelf(cocos2d::CCObject* sender);
        void onDeleteRow(cocos2d::CCObject* sender);

        void populateGlobal(gdpp::net::GlobalLeaderboardResult const& data);
        void populateLevel(std::vector<gdpp::core::PlayerPPScore> const& rows);
        void updateTabButtons();
        void rebuildColumnHeaders();

    private:
        Tab m_tab = Tab::Global;
        int32_t m_levelId = 0;
        std::string m_levelName;
        int32_t m_selfAccountId = 0;
        bool m_isModerator = false;
        std::optional<gdpp::net::GlobalLeaderboardResult> m_lastGlobal;
        std::vector<gdpp::core::PlayerPPScore> m_lastLevel;

        CCMenuItemSpriteExtra* m_globalTabBtn = nullptr;
        CCMenuItemSpriteExtra* m_levelTabBtn = nullptr;
        cocos2d::CCNode* m_headerRow = nullptr;
        cocos2d::CCLabelBMFont* m_statusLabel = nullptr;
        cocos2d::CCLabelBMFont* m_selfBarLabel = nullptr;
        geode::ScrollLayer* m_scroll = nullptr;
        geode::Scrollbar* m_scrollbar = nullptr;
    };

} // namespace gdpp::ui
