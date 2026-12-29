#pragma once

#include <Geode/Geode.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace gdpp::solver {

    struct ScanOverlayState {
        std::string stageText;
        std::string decisionText = "INIT";
        std::string lookaheadText = "LA: --";
        std::string branchText;
        float progressPct = 0.f; // 0..100
        double elapsedSec = 0.0;
        double nodesPerSec = 0.0;
        double ticksPerSec = 0.0;
        size_t checkpointCount = 0;
        uint32_t clickCount = 0;
        uint32_t backtrackCount = 0;
        int speedMode = 1; // 0 = 1x (Watch), 1 = 4x, 2 = MAX
        bool showHitboxes = true;
        bool isPaused = false;
        bool allowSavePartial = true;
    };

    /// @brief Compact edge-docked overlay mounted on `PlayLayer::m_uiLayer` during
    /// live In-Engine scanning. Leaves the entire center viewport open so the player
    /// can watch real hitboxes, explored arcs, and the persistent green best route in real time.
    class ScanOverlayLayer : public cocos2d::CCNode {
    public:
        using ActionCallback = std::function<void()>;

        static ScanOverlayLayer* create(
            cocos2d::CCSize winSize,
            ActionCallback onTogglePause,
            ActionCallback onCycleSpeed,
            ActionCallback onToggleHitboxes,
            ActionCallback onSavePartial,
            ActionCallback onCancel
        );

        bool init(
            cocos2d::CCSize winSize,
            ActionCallback onTogglePause,
            ActionCallback onCycleSpeed,
            ActionCallback onToggleHitboxes,
            ActionCallback onSavePartial,
            ActionCallback onCancel
        );

        void updateState(ScanOverlayState const& state);

    private:
        void onPausePressed(cocos2d::CCObject* sender);
        void onSpeedPressed(cocos2d::CCObject* sender);
        void onHitboxesPressed(cocos2d::CCObject* sender);
        void onSavePartialPressed(cocos2d::CCObject* sender);
        void onCancelPressed(cocos2d::CCObject* sender);

        void updateButtonLabels(int speedMode, bool showHitboxes, bool isPaused);

        cocos2d::CCLabelBMFont* m_stageLabel = nullptr;
        cocos2d::CCLabelBMFont* m_pctLabel = nullptr;
        cocos2d::CCLabelBMFont* m_decisionLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statsLabel = nullptr;
        cocos2d::CCDrawNode* m_barFill = nullptr;

        CCMenuItemSpriteExtra* m_pauseBtn = nullptr;
        CCMenuItemSpriteExtra* m_speedBtn = nullptr;
        CCMenuItemSpriteExtra* m_hbBtn = nullptr;
        CCMenuItemSpriteExtra* m_savePartialBtn = nullptr;
        cocos2d::CCLabelBMFont* m_pauseBtnText = nullptr;
        cocos2d::CCLabelBMFont* m_speedBtnText = nullptr;
        cocos2d::CCLabelBMFont* m_hbBtnText = nullptr;

        ActionCallback m_onTogglePause;
        ActionCallback m_onCycleSpeed;
        ActionCallback m_onToggleHitboxes;
        ActionCallback m_onSavePartial;
        ActionCallback m_onCancel;

        float m_lastBarPct = -1.f;
        int m_lastSpeedMode = -1;
        bool m_lastShowHitboxes = true;
        bool m_lastIsPaused = false;
        bool m_buttonsInitialized = false;
        std::string m_lastStage;
        std::string m_lastDecision;
    };

} // namespace gdpp::solver
