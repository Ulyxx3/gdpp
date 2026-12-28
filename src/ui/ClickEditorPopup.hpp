#pragma once

#include "core/Types.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

namespace gdpp::ui {

    /// @brief Paginated click/input editor for inspecting, nudging, toggling, adding,
    /// deleting, and re-analyzing scanned level inputs.
    class ClickEditorPopup : public geode::Popup {
    public:
        using ProfileCallback = std::function<void(gdpp::core::LevelDifficultyProfile const&)>;

        static ClickEditorPopup* create(
            GJGameLevel* level,
            gdpp::core::LevelDifficultyProfile profile,
            ProfileCallback onReanalyzed
        );

    protected:
        bool init(
            GJGameLevel* level,
            gdpp::core::LevelDifficultyProfile profile,
            ProfileCallback onReanalyzed
        );
        void onExit() override;

        void rebuildRows();
        void updateHeaderStats();
        void sortInputs();

        void onPrevPage(cocos2d::CCObject* sender);
        void onNextPage(cocos2d::CCObject* sender);
        void onNudgeMinus(cocos2d::CCObject* sender);
        void onNudgePlus(cocos2d::CCObject* sender);
        void onToggleType(cocos2d::CCObject* sender);
        void onDeleteRow(cocos2d::CCObject* sender);
        void onAddClick(cocos2d::CCObject* sender);
        void onReanalyzePressed(cocos2d::CCObject* sender);

    private:
        GJGameLevel* m_level = nullptr;
        gdpp::core::LevelDifficultyProfile m_profile;
        std::vector<gdpp::core::TickInput> m_inputs;
        std::vector<gdpp::core::ActionWindow> m_actions;
        ProfileCallback m_onReanalyzed;

        size_t m_page = 0;
        bool m_analyzing = false;
        std::shared_ptr<std::atomic<bool>> m_cancelFlag;

        cocos2d::CCLabelBMFont* m_summaryLabel = nullptr;
        cocos2d::CCLabelBMFont* m_pageLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statusLabel = nullptr;
        geode::ScrollLayer* m_scroll = nullptr;
        geode::Scrollbar* m_scrollbar = nullptr;
    };

} // namespace gdpp::ui
