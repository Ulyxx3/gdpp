#pragma once

#include <Geode/Geode.hpp>
#include <functional>
#include <string>

namespace gdpp::solver {

    struct ScanOverlayState {
        std::string title;
        std::string stageText;
        std::string detailText;
        float progressPct = 0.f; // 0..100
        double elapsedSec = 0.0;
        uint32_t branchCount = 0;
        uint32_t ticksPerSec = 0;
        bool allowSavePartial = true;
    };

    /// @brief Lightweight non-blocking overlay displayed on `PlayLayer::m_uiLayer` during
    /// time-sliced `InEngineScan` and `InEngineAnalyze` sessions.
    class ScanOverlayLayer : public cocos2d::CCNode {
    public:
        using ActionCallback = std::function<void()>;

        static ScanOverlayLayer* create(ActionCallback onSavePartial, ActionCallback onCancel);
        bool init(ActionCallback onSavePartial, ActionCallback onCancel);

        void updateState(ScanOverlayState const& state);

    private:
        void onSavePartialPressed(cocos2d::CCObject* sender);
        void onCancelPressed(cocos2d::CCObject* sender);

        cocos2d::CCLabelBMFont* m_titleLabel = nullptr;
        cocos2d::CCLabelBMFont* m_stageLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statsLabel = nullptr;
        cocos2d::CCLabelBMFont* m_detailLabel = nullptr;
        cocos2d::CCDrawNode* m_barFill = nullptr;
        CCMenuItemSpriteExtra* m_savePartialBtn = nullptr;

        ActionCallback m_onSavePartial;
        ActionCallback m_onCancel;
        float m_lastBarPct = -1.f;
        std::string m_lastStage;
        std::string m_lastTitle;
    };

} // namespace gdpp::solver
