#pragma once

#include "core/Types.hpp"
#include "ui/DifficultyGraphNode.hpp"

#include <Geode/Geode.hpp>
#include <optional>
#include <string>

namespace gdpp::ui {

    /// @brief Lightweight live Safe-Noclip PP HUD attached to `PlayLayer::m_uiLayer`
    /// (immune to GD 2.2 camera zoom, rotation, and post-processing shaders).
    class PPHudLayer : public cocos2d::CCNode {
    public:
        static PPHudLayer* create(std::optional<gdpp::core::LevelDifficultyProfile> profile);

        bool init(std::optional<gdpp::core::LevelDifficultyProfile> profile);

        /// @brief Updates changed readouts, delta pop animations, and throttled progress cursor.
        void updateFromSession(float dt);

        /// @brief Resets transient animation timers and progress cursor on attempt reset.
        void resetDisplay();

    private:
        void showDeltaPop(float deltaPP, bool isChokeClear);
        void onToggleAutoplayHitboxes(cocos2d::CCObject* sender);
        void updateHitboxToggleLabel();

        cocos2d::CCLabelBMFont* m_ppLabel = nullptr;
        cocos2d::CCLabelBMFont* m_metaLabel = nullptr;
        cocos2d::CCLabelBMFont* m_statusPill = nullptr;
        cocos2d::CCLabelBMFont* m_deltaLabel = nullptr;
        cocos2d::CCLabelBMFont* m_hbToggleLabel = nullptr;
        CCMenuItemSpriteExtra* m_hbToggleBtn = nullptr;
        DifficultyGraphNode* m_miniGraph = nullptr;

        float m_deltaTimer = 0.f;
        bool m_deltaActive = false;
        float m_clickFlashTimer = 0.f;
        bool m_lastAutoplayHolding = false;

        // Cached values to skip redundant BMFont string rebuilds at 240+ FPS.
        std::string m_lastPPText;
        std::string m_lastMetaText;
        gdpp::core::ChokeHudStatus m_lastStatus = static_cast<gdpp::core::ChokeHudStatus>(255);
        float m_lastCursorPct = -10.f;
    };

} // namespace gdpp::ui
