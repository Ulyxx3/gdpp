#pragma once

#include "net/SupabaseClient.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <cstdint>
#include <string>

namespace gdpp::ui {

    /// @brief Player PP Profile popup showing Global Rank, weighted Total PP, and Top Plays.
    class PlayerProfilePopup : public geode::Popup {
    public:
        static PlayerProfilePopup* create(int32_t accountId, std::string fallbackName = {});

    protected:
        bool init(int32_t accountId, std::string fallbackName);
        void onExit() override;

        void loadProfile();
        void populate(gdpp::net::PlayerProfileResult const& data);
        void onDeletePlay(cocos2d::CCObject* sender);

    private:
        int32_t m_accountId = 0;
        int32_t m_selfAccountId = 0;
        bool m_isModerator = false;
        std::string m_fallbackName;
        std::optional<gdpp::net::PlayerProfileResult> m_lastData;
        cocos2d::CCLabelBMFont* m_summaryLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statusLabel = nullptr;
        geode::ScrollLayer* m_scroll = nullptr;
        geode::Scrollbar* m_scrollbar = nullptr;
    };

} // namespace gdpp::ui
