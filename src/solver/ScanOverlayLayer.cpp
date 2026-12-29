#include "ScanOverlayLayer.hpp"

#include <Geode/binding/ButtonSprite.hpp>

#include <algorithm>
#include <array>
#include <cmath>

using namespace geode::prelude;

namespace gdpp::solver {

    namespace {
        constexpr float CARD_W = 286.f;
        constexpr float CARD_H = 112.f;
        constexpr float BAR_X = 16.f;
        constexpr float BAR_Y = 44.f;
        constexpr float BAR_W = CARD_W - 32.f;
        constexpr float BAR_H = 10.f;
    } // namespace

    ScanOverlayLayer* ScanOverlayLayer::create(ActionCallback onSavePartial, ActionCallback onCancel) {
        auto* ret = new ScanOverlayLayer();
        if (ret && ret->init(std::move(onSavePartial), std::move(onCancel))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool ScanOverlayLayer::init(ActionCallback onSavePartial, ActionCallback onCancel) {
        if (!CCNode::init()) {
            return false;
        }

        m_onSavePartial = std::move(onSavePartial);
        m_onCancel = std::move(onCancel);

        this->setContentSize({CARD_W, CARD_H});
        this->setAnchorPoint({0.5f, 0.5f});

        // Translucent backdrop card
        auto* bg = CCDrawNode::create();
        bg->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        bg->m_bUseArea = false;
        std::array<CCPoint, 4> cardVerts = {
            CCPoint{0.f, 0.f},
            CCPoint{0.f, CARD_H},
            CCPoint{CARD_W, CARD_H},
            CCPoint{CARD_W, 0.f}
        };
        bg->drawPolygon(
            cardVerts.data(), cardVerts.size(),
            {0.05f, 0.07f, 0.12f, 0.88f},
            0.9f,
            {0.42f, 0.62f, 0.92f, 0.85f}
        );

        // Progress bar track
        std::array<CCPoint, 4> trackVerts = {
            CCPoint{BAR_X, BAR_Y},
            CCPoint{BAR_X, BAR_Y + BAR_H},
            CCPoint{BAR_X + BAR_W, BAR_Y + BAR_H},
            CCPoint{BAR_X + BAR_W, BAR_Y}
        };
        bg->drawPolygon(
            trackVerts.data(), trackVerts.size(),
            {0.10f, 0.12f, 0.18f, 0.95f},
            0.5f,
            {0.35f, 0.42f, 0.58f, 0.75f}
        );
        this->addChild(bg, 0);

        m_barFill = CCDrawNode::create();
        m_barFill->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        m_barFill->m_bUseArea = false;
        this->addChild(m_barFill, 1);

        m_titleLabel = CCLabelBMFont::create("GD-PP In-Engine Scanner (Safe Mode)", "goldFont.fnt");
        m_titleLabel->setScale(0.38f);
        m_titleLabel->setPosition({CARD_W * 0.5f, CARD_H - 14.f});
        this->addChild(m_titleLabel, 2);

        m_stageLabel = CCLabelBMFont::create("Stage 1/4: Searching Human Route", "bigFont.fnt");
        m_stageLabel->setScale(0.28f);
        m_stageLabel->setColor({155, 225, 255});
        m_stageLabel->setPosition({CARD_W * 0.5f, CARD_H - 32.f});
        this->addChild(m_stageLabel, 2);

        m_statsLabel = CCLabelBMFont::create("Best: 0.0% | Branch: #0 | 0 t/s | 0.0s", "chatFont.fnt");
        m_statsLabel->setScale(0.46f);
        m_statsLabel->setColor({235, 240, 248});
        m_statsLabel->setPosition({CARD_W * 0.5f, CARD_H - 48.f});
        this->addChild(m_statsLabel, 2);

        m_detailLabel = CCLabelBMFont::create("Real GD 2.2 physics • Audio muted during scan", "chatFont.fnt");
        m_detailLabel->setScale(0.40f);
        m_detailLabel->setColor({175, 190, 212});
        m_detailLabel->setPosition({CARD_W * 0.5f, 34.f});
        this->addChild(m_detailLabel, 2);

        auto* btnMenu = CCMenu::create();
        btnMenu->setContentSize({CARD_W - 24.f, 22.f});
        btnMenu->setPosition({CARD_W * 0.5f, 16.f});
        btnMenu->setLayout(
            RowLayout::create()
                ->setGap(12.f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );

        auto* saveSpr = ButtonSprite::create("Save Partial", 92, true, "bigFont.fnt", "GJ_button_05.png", 18.f, 0.34f);
        m_savePartialBtn = CCMenuItemSpriteExtra::create(saveSpr, this, menu_selector(ScanOverlayLayer::onSavePartialPressed));
        btnMenu->addChild(m_savePartialBtn);

        auto* cancelSpr = ButtonSprite::create("Cancel", 74, true, "bigFont.fnt", "GJ_button_06.png", 18.f, 0.36f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(cancelSpr, this, menu_selector(ScanOverlayLayer::onCancelPressed)));

        btnMenu->updateLayout();
        this->addChild(btnMenu, 3);

        return true;
    }

    void ScanOverlayLayer::updateState(ScanOverlayState const& state) {
        if (m_titleLabel && state.title != m_lastTitle) {
            m_lastTitle = state.title;
            m_titleLabel->setString(state.title.c_str());
        }
        if (m_stageLabel && state.stageText != m_lastStage) {
            m_lastStage = state.stageText;
            m_stageLabel->setString(state.stageText.c_str());
        }
        if (m_statsLabel) {
            m_statsLabel->setString(fmt::format(
                "Best: {:.1f}%  |  Branch: #{}  |  {} t/s  |  {:.1f}s",
                state.progressPct,
                state.branchCount,
                state.ticksPerSec,
                state.elapsedSec
            ).c_str());
        }
        if (m_detailLabel && !state.detailText.empty()) {
            m_detailLabel->setString(state.detailText.c_str());
        }
        if (m_savePartialBtn) {
            m_savePartialBtn->setEnabled(state.allowSavePartial);
            m_savePartialBtn->setOpacity(state.allowSavePartial ? 255 : 130);
        }

        const float clampedPct = std::clamp(state.progressPct, 0.f, 100.f);
        if (m_barFill && std::fabs(clampedPct - m_lastBarPct) >= 0.25f) {
            m_lastBarPct = clampedPct;
            m_barFill->clear();
            const float fillW = BAR_W * (clampedPct / 100.f);
            if (fillW > 0.5f) {
                std::array<CCPoint, 4> fillVerts = {
                    CCPoint{BAR_X + 1.f, BAR_Y + 1.f},
                    CCPoint{BAR_X + 1.f, BAR_Y + BAR_H - 1.f},
                    CCPoint{BAR_X + fillW - 1.f, BAR_Y + BAR_H - 1.f},
                    CCPoint{BAR_X + fillW - 1.f, BAR_Y + 1.f}
                };
                ccColor4F col = clampedPct >= 99.f
                    ? ccColor4F{0.32f, 0.92f, 0.52f, 0.95f}
                    : ccColor4F{0.98f, 0.80f, 0.16f, 0.95f};
                m_barFill->drawPolygon(fillVerts.data(), fillVerts.size(), col, 0.f, {0, 0, 0, 0});
            }
        }
    }

    void ScanOverlayLayer::onSavePartialPressed(CCObject* /*sender*/) {
        if (m_onSavePartial) {
            m_onSavePartial();
        }
    }

    void ScanOverlayLayer::onCancelPressed(CCObject* /*sender*/) {
        if (m_onCancel) {
            m_onCancel();
        }
    }

} // namespace gdpp::solver
