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

    private:
        int32_t m_accountId = 0;
        std::string m_fallbackName;
        cocos2d::CCLabelBMFont* m_summaryLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statusLabel = nullptr;
        geode::ScrollLayer* m_scroll = nullptr;
        geode::Scrollbar* m_scrollbar = nullptr;
    };

} // namespace gdpp::ui
