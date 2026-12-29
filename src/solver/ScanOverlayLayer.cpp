#include "ScanOverlayLayer.hpp"

#include <Geode/binding/ButtonSprite.hpp>

#include <algorithm>
#include <array>
#include <cmath>

using namespace geode::prelude;

namespace gdpp::solver {

    namespace {
        constexpr float TOP_W = 392.f;
        constexpr float TOP_H = 34.f;
        constexpr float BAR_H = 3.5f;
        constexpr float BOT_W = 430.f;
        constexpr float BOT_H = 26.f;

        ccColor3B decisionColor(std::string const& d) noexcept {
            if (d == "COAST") return {145, 228, 255};
            if (d == "RELEASE") return {145, 248, 242};
            if (d == "CLICK" || d == "TAP") return {120, 250, 155};
            if (d == "HOLD") return {255, 232, 95};
            if (d == "ORB") return {255, 195, 75};
            if (d == "ROLLBACK" || d == "BACKTRACK") return {255, 118, 92};
            if (d == "PAUSED") return {255, 200, 90};
            if (d == "PRUNE" || d == "WINDOW" || d == "VERIFY") return {190, 175, 255};
            return {220, 228, 240};
        }

        char const* speedLabel(int speedMode) noexcept {
            switch (speedMode) {
                case 0: return "Speed: 1x";
                case 2: return "Speed: MAX";
                case 1:
                default: return "Speed: 4x";
            }
        }

        void drawSolidBox(
            CCDrawNode* node,
            float w,
            float h,
            ccColor4F const& fill,
            float borderW,
            ccColor4F const& border
        ) {
            std::array<CCPoint, 4> v = {
                CCPoint{0.f, 0.f},
                CCPoint{0.f, h},
                CCPoint{w, h},
                CCPoint{w, 0.f}
            };
            node->drawPolygon(v.data(), v.size(), fill, borderW, border);
        }
    } // namespace

    ScanOverlayLayer* ScanOverlayLayer::create(
        CCSize winSize,
        ActionCallback onTogglePause,
        ActionCallback onCycleSpeed,
        ActionCallback onToggleHitboxes,
        ActionCallback onSavePartial,
        ActionCallback onCancel
    ) {
        auto* ret = new ScanOverlayLayer();
        if (ret && ret->init(
                winSize,
                std::move(onTogglePause),
                std::move(onCycleSpeed),
                std::move(onToggleHitboxes),
                std::move(onSavePartial),
                std::move(onCancel))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool ScanOverlayLayer::init(
        CCSize winSize,
        ActionCallback onTogglePause,
        ActionCallback onCycleSpeed,
        ActionCallback onToggleHitboxes,
        ActionCallback onSavePartial,
        ActionCallback onCancel
    ) {
        if (!CCNode::init()) {
            return false;
        }

        m_onTogglePause = std::move(onTogglePause);
        m_onCycleSpeed = std::move(onCycleSpeed);
        m_onToggleHitboxes = std::move(onToggleHitboxes);
        m_onSavePartial = std::move(onSavePartial);
        m_onCancel = std::move(onCancel);

        this->setContentSize(winSize);
        this->setAnchorPoint({0.f, 0.f});
        this->setPosition({0.f, 0.f});

        // --- TOP COMPACT TELEMETRY STRIP ---
        auto* topCard = CCNode::create();
        topCard->setContentSize({TOP_W, TOP_H});
        topCard->setAnchorPoint({0.5f, 1.f});
        topCard->setPosition({winSize.width * 0.5f, winSize.height - 6.f});
        this->addChild(topCard, 1);

        auto* topBg = CCDrawNode::create();
        topBg->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        topBg->m_bUseArea = false;
        drawSolidBox(topBg, TOP_W, TOP_H, {0.04f, 0.06f, 0.11f, 0.78f}, 0.7f, {0.38f, 0.58f, 0.88f, 0.75f});
        topCard->addChild(topBg, 0);

        m_barFill = CCDrawNode::create();
        m_barFill->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        m_barFill->m_bUseArea = false;
        topCard->addChild(m_barFill, 1);

        m_stageLabel = CCLabelBMFont::create("Stage 1/4: Pathfinder", "bigFont.fnt");
        m_stageLabel->setScale(0.24f);
        m_stageLabel->setAnchorPoint({0.f, 0.5f});
        m_stageLabel->setColor({185, 228, 255});
        m_stageLabel->setPosition({10.f, TOP_H - 10.f});
        topCard->addChild(m_stageLabel, 2);

        m_pctLabel = CCLabelBMFont::create("0.0%", "goldFont.fnt");
        m_pctLabel->setScale(0.32f);
        m_pctLabel->setAnchorPoint({0.5f, 0.5f});
        m_pctLabel->setPosition({TOP_W * 0.58f, TOP_H - 10.f});
        topCard->addChild(m_pctLabel, 2);

        m_decisionLabel = CCLabelBMFont::create("INIT", "bigFont.fnt");
        m_decisionLabel->setScale(0.25f);
        m_decisionLabel->setAnchorPoint({1.f, 0.5f});
        m_decisionLabel->setColor({220, 228, 240});
        m_decisionLabel->setPosition({TOP_W - 10.f, TOP_H - 10.f});
        topCard->addChild(m_decisionLabel, 2);

        m_statsLabel = CCLabelBMFont::create("0 n/s | 0 t/s | CPs: 0 | BT: 0 | 0.0s", "chatFont.fnt");
        m_statsLabel->setScale(0.41f);
        m_statsLabel->setColor({226, 232, 242});
        m_statsLabel->setPosition({TOP_W * 0.5f, 11.5f});
        topCard->addChild(m_statsLabel, 2);

        // --- BOTTOM COMPACT CONTROL STRIP (center viewport completely clear!) ---
        auto* botCard = CCNode::create();
        botCard->setContentSize({BOT_W, BOT_H});
        botCard->setAnchorPoint({0.5f, 0.f});
        botCard->setPosition({winSize.width * 0.5f, 6.f});
        this->addChild(botCard, 1);

        auto* botBg = CCDrawNode::create();
        botBg->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        botBg->m_bUseArea = false;
        drawSolidBox(botBg, BOT_W, BOT_H, {0.04f, 0.06f, 0.11f, 0.78f}, 0.7f, {0.38f, 0.58f, 0.88f, 0.75f});
        botCard->addChild(botBg, 0);

        auto* btnMenu = CCMenu::create();
        btnMenu->setContentSize({BOT_W - 14.f, BOT_H - 4.f});
        btnMenu->setPosition({BOT_W * 0.5f, BOT_H * 0.5f});
        btnMenu->setLayout(
            RowLayout::create()
                ->setGap(6.f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );

        auto* pauseSpr = ButtonSprite::create("Pause", 62, true, "bigFont.fnt", "GJ_button_02.png", 18.f, 0.30f);
        m_pauseBtnText = pauseSpr->getChildByType<CCLabelBMFont>(0);
        m_pauseBtn = CCMenuItemSpriteExtra::create(pauseSpr, this, menu_selector(ScanOverlayLayer::onPausePressed));
        btnMenu->addChild(m_pauseBtn);

        auto* speedSpr = ButtonSprite::create("Speed: 4x", 78, true, "bigFont.fnt", "GJ_button_04.png", 18.f, 0.30f);
        m_speedBtnText = speedSpr->getChildByType<CCLabelBMFont>(0);
        m_speedBtn = CCMenuItemSpriteExtra::create(speedSpr, this, menu_selector(ScanOverlayLayer::onSpeedPressed));
        btnMenu->addChild(m_speedBtn);

        auto* hbSpr = ButtonSprite::create("HB: ON", 60, true, "bigFont.fnt", "GJ_button_01.png", 18.f, 0.30f);
        m_hbBtnText = hbSpr->getChildByType<CCLabelBMFont>(0);
        m_hbBtn = CCMenuItemSpriteExtra::create(hbSpr, this, menu_selector(ScanOverlayLayer::onHitboxesPressed));
        btnMenu->addChild(m_hbBtn);

        auto* saveSpr = ButtonSprite::create("Save Partial", 88, true, "bigFont.fnt", "GJ_button_05.png", 18.f, 0.30f);
        m_savePartialBtn = CCMenuItemSpriteExtra::create(saveSpr, this, menu_selector(ScanOverlayLayer::onSavePartialPressed));
        btnMenu->addChild(m_savePartialBtn);

        auto* cancelSpr = ButtonSprite::create("Cancel", 60, true, "bigFont.fnt", "GJ_button_06.png", 18.f, 0.30f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(cancelSpr, this, menu_selector(ScanOverlayLayer::onCancelPressed)));

        btnMenu->updateLayout();
        botCard->addChild(btnMenu, 2);

        return true;
    }

    void ScanOverlayLayer::updateButtonLabels(int speedMode, bool showHitboxes, bool isPaused) {
        if (!m_buttonsInitialized || isPaused != m_lastIsPaused) {
            m_lastIsPaused = isPaused;
            if (m_pauseBtnText) {
                m_pauseBtnText->setString(isPaused ? "Resume" : "Pause");
                m_pauseBtnText->setColor(isPaused ? ccColor3B{255, 224, 120} : ccColor3B{255, 255, 255});
            }
        }
        if (!m_buttonsInitialized || speedMode != m_lastSpeedMode) {
            m_lastSpeedMode = speedMode;
            if (m_speedBtnText) {
                m_speedBtnText->setString(speedLabel(speedMode));
            }
        }
        if (!m_buttonsInitialized || showHitboxes != m_lastShowHitboxes) {
            m_lastShowHitboxes = showHitboxes;
            if (m_hbBtnText) {
                m_hbBtnText->setString(showHitboxes ? "HB: ON" : "HB: OFF");
                m_hbBtnText->setColor(showHitboxes ? ccColor3B{165, 255, 190} : ccColor3B{205, 205, 215});
            }
        }
        m_buttonsInitialized = true;
    }

    void ScanOverlayLayer::updateState(ScanOverlayState const& state) {
        if (m_stageLabel && state.stageText != m_lastStage) {
            m_lastStage = state.stageText;
            m_stageLabel->setString(state.stageText.c_str());
        }
        if (m_pctLabel) {
            m_pctLabel->setString(fmt::format("{:.1f}%", std::clamp(state.progressPct, 0.f, 100.f)).c_str());
        }
        if (m_decisionLabel && state.decisionText != m_lastDecision) {
            m_lastDecision = state.decisionText;
            m_decisionLabel->setString(state.decisionText.c_str());
            m_decisionLabel->setColor(decisionColor(state.decisionText));
        }
        if (m_statsLabel) {
            if (!state.branchText.empty()) {
                m_statsLabel->setString(fmt::format(
                    "{:.0f} n/s | {:.0f} t/s | CPs: {} | {}",
                    state.nodesPerSec,
                    state.ticksPerSec,
                    state.checkpointCount,
                    state.branchText
                ).c_str());
            } else {
                m_statsLabel->setString(fmt::format(
                    "{:.0f} n/s | {:.0f} t/s | CPs: {} | BT: {} | {:.1f}s",
                    state.nodesPerSec,
                    state.ticksPerSec,
                    state.checkpointCount,
                    state.backtrackCount,
                    state.elapsedSec
                ).c_str());
            }
        }
        if (m_savePartialBtn) {
            m_savePartialBtn->setEnabled(state.allowSavePartial);
            m_savePartialBtn->setOpacity(state.allowSavePartial ? 255 : 130);
        }
        this->updateButtonLabels(state.speedMode, state.showHitboxes, state.isPaused);

        const float clampedPct = std::clamp(state.progressPct, 0.f, 100.f);
        if (m_barFill && std::fabs(clampedPct - m_lastBarPct) >= 0.25f) {
            m_lastBarPct = clampedPct;
            m_barFill->clear();
            const float fillW = (TOP_W - 2.f) * (clampedPct / 100.f);
            if (fillW > 0.5f) {
                std::array<CCPoint, 4> fv = {
                    CCPoint{1.f, 1.f},
                    CCPoint{1.f, BAR_H},
                    CCPoint{1.f + fillW, BAR_H},
                    CCPoint{1.f + fillW, 1.f}
                };
                ccColor4F col = state.isPaused
                    ? ccColor4F{1.0f, 0.78f, 0.30f, 0.95f}
                    : (clampedPct >= 99.f
                        ? ccColor4F{0.32f, 0.94f, 0.52f, 0.95f}
                        : ccColor4F{0.25f, 0.84f, 1.0f, 0.95f});
                m_barFill->drawPolygon(fv.data(), fv.size(), col, 0.f, {0, 0, 0, 0});
            }
        }
    }

    void ScanOverlayLayer::onPausePressed(CCObject* /*sender*/) {
        if (m_onTogglePause) m_onTogglePause();
    }

    void ScanOverlayLayer::onSpeedPressed(CCObject* /*sender*/) {
        if (m_onCycleSpeed) m_onCycleSpeed();
    }

    void ScanOverlayLayer::onHitboxesPressed(CCObject* /*sender*/) {
        if (m_onToggleHitboxes) m_onToggleHitboxes();
    }

    void ScanOverlayLayer::onSavePartialPressed(CCObject* /*sender*/) {
        if (m_onSavePartial) m_onSavePartial();
    }

    void ScanOverlayLayer::onCancelPressed(CCObject* /*sender*/) {
        if (m_onCancel) m_onCancel();
    }

} // namespace gdpp::solver
