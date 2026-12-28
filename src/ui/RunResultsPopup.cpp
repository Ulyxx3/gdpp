#include "RunResultsPopup.hpp"
#include "ui/DifficultyGraphNode.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>

using namespace geode::prelude;

namespace gdpp::ui {

    RunResultsPopup* RunResultsPopup::create(
        gdpp::core::LivePPRunState state,
        std::optional<gdpp::core::LevelDifficultyProfile> profile,
        std::string levelName,
        ActionCallback onRetry,
        ActionCallback onExitLevel
    ) {
        auto* ret = new RunResultsPopup();
        if (ret && ret->init(
                std::move(state),
                std::move(profile),
                std::move(levelName),
                std::move(onRetry),
                std::move(onExitLevel))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool RunResultsPopup::init(
        gdpp::core::LivePPRunState state,
        std::optional<gdpp::core::LevelDifficultyProfile> profile,
        std::string levelName,
        ActionCallback onRetry,
        ActionCallback onExitLevel
    ) {
        if (!Popup::init(384.f, 256.f)) {
            return false;
        }

        m_state = std::move(state);
        m_onRetry = std::move(onRetry);
        m_onExitLevel = std::move(onExitLevel);

        this->setTitle(fmt::format("GD-PP Safe Mode: {}", levelName.empty() ? "Results" : levelName));

        auto size = m_mainLayer->getContentSize();
        float stars = profile.has_value() ? profile->starRating : 0.f;

        // Hero PP score + percentage of max PP
        float pctOfMax = (m_state.maxPossiblePP > 0.f)
            ? (m_state.currentPP / m_state.maxPossiblePP) * 100.f
            : 0.f;

        auto* heroPP = CCLabelBMFont::create(
            fmt::format("{:.1f} / {:.1f} PP ({:.1f}%)", m_state.currentPP, m_state.maxPossiblePP, pctOfMax).c_str(),
            "goldFont.fnt"
        );
        heroPP->setScale(0.62f);
        heroPP->setPosition({size.width * 0.5f, size.height - 46.f});
        m_mainLayer->addChild(heroPP);

        // Star Rating + Integrity badge
        auto* starBadge = CCLabelBMFont::create(
            stars > 0.f ? fmt::format("{:.2f} * Difficulty", stars).c_str() : "Unrated Scan",
            "bigFont.fnt"
        );
        starBadge->setScale(0.42f);
        starBadge->setColor(DifficultyGraphNode::starRatingColor(stars));
        starBadge->setPosition({size.width * 0.5f, size.height - 68.f});
        m_mainLayer->addChild(starBadge);

        // Mini Difficulty Curve preview
        auto* graph = DifficultyGraphNode::create({336.f, 60.f}, GraphStyle::Compact);
        graph->setPosition({size.width * 0.5f, size.height - 114.f});
        graph->setProfile(std::move(profile));
        graph->setProgressPct(100.f);
        m_mainLayer->addChild(graph);

        // Breakdown stats
        auto* statsLine = CCLabelBMFont::create(
            fmt::format(
                "Clean Chokes: {}/{}   |   Eff. Misses: {:.2f} (raw {})   |   Sections: {}/{}",
                m_state.cleanChokes,
                m_state.totalChokes,
                m_state.effectiveMisses,
                m_state.totalNoclipMisses,
                m_state.cleanSections,
                static_cast<uint32_t>(m_state.sections.size())
            ).c_str(),
            "chatFont.fnt"
        );
        statsLine->setScale(0.56f);
        statsLine->setPosition({size.width * 0.5f, 84.f});
        m_mainLayer->addChild(statsLine);

        // Run integrity line
        std::string integrityText;
        ccColor3B integrityColor = {100, 245, 145};
        if (m_state.integrity.isRanked) {
            integrityText = "Integrity: RANKED ELIGIBLE (Safe Mode Enforced)";
        } else {
            integrityColor = {255, 115, 115};
            std::string firstFlag = m_state.integrity.violations.empty()
                ? "Cheat / Practice detected"
                : m_state.integrity.violations.front();
            integrityText = fmt::format("Integrity: UNRANKED ({})", firstFlag);
        }

        auto* integrityLabel = CCLabelBMFont::create(integrityText.c_str(), "chatFont.fnt");
        integrityLabel->setScale(0.54f);
        integrityLabel->setColor(integrityColor);
        integrityLabel->setPosition({size.width * 0.5f, 66.f});
        m_mainLayer->addChild(integrityLabel);

        auto* safeNote = CCLabelBMFont::create("Safe Mode active: 0 stars, orbs, or server progress awarded.", "chatFont.fnt");
        safeNote->setScale(0.46f);
        safeNote->setColor({185, 198, 215});
        safeNote->setPosition({size.width * 0.5f, 51.f});
        m_mainLayer->addChild(safeNote);

        // Action buttons
        auto* btnMenu = CCMenu::create();
        btnMenu->setPosition({size.width * 0.5f, 26.f});

        auto* retrySpr = ButtonSprite::create("Retry", 80, true, "bigFont.fnt", "GJ_button_01.png", 26.f, 0.45f);
        auto* retryBtn = CCMenuItemSpriteExtra::create(retrySpr, this, menu_selector(RunResultsPopup::onRetryPressed));
        retryBtn->setPosition({-110.f, 0.f});
        btnMenu->addChild(retryBtn);

        const char* submitTex = m_state.integrity.isRanked ? "GJ_button_05.png" : "GJ_button_06.png";
        auto* submitSpr = ButtonSprite::create("Submit Score", 104, true, "bigFont.fnt", submitTex, 26.f, 0.40f);
        auto* submitBtn = CCMenuItemSpriteExtra::create(submitSpr, this, menu_selector(RunResultsPopup::onSubmitPressed));
        submitBtn->setPosition({0.f, 0.f});
        if (!m_state.integrity.isRanked) {
            submitBtn->setOpacity(175);
        }
        btnMenu->addChild(submitBtn);

        auto* exitSpr = ButtonSprite::create("Exit", 80, true, "bigFont.fnt", "GJ_button_04.png", 26.f, 0.45f);
        auto* exitBtn = CCMenuItemSpriteExtra::create(exitSpr, this, menu_selector(RunResultsPopup::onExitLevelPressed));
        exitBtn->setPosition({110.f, 0.f});
        btnMenu->addChild(exitBtn);

        m_mainLayer->addChild(btnMenu);
        return true;
    }

    void RunResultsPopup::onExit() {
        Popup::onExit();
    }

    void RunResultsPopup::onRetryPressed(CCObject* sender) {
        if (m_actionTaken) return;
        m_actionTaken = true;
        auto cb = m_onRetry;
        this->onClose(sender);
        if (cb) {
            cb();
        }
    }

    void RunResultsPopup::onSubmitPressed(CCObject* /*sender*/) {
        if (!m_state.integrity.isRanked) {
            std::string reason = m_state.integrity.violations.empty()
                ? "Run flagged as unranked."
                : m_state.integrity.violations.front();
            FLAlertLayer::create(
                "Score Unranked",
                fmt::format("This run cannot be submitted to the global leaderboard:\n<cr>{}</c>", reason),
                "OK"
            )->show();
            return;
        }

        FLAlertLayer::create(
            "Submit Score",
            fmt::format(
                "Score <cg>{:.1f} PP</c> is eligible for ranked submission!\n\n"
                "Argon v2 verification & Supabase Edge Function upload will be connected in <cj>Phase 5</c>.",
                m_state.currentPP
            ),
            "OK"
        )->show();
    }

    void RunResultsPopup::onExitLevelPressed(CCObject* sender) {
        if (m_actionTaken) return;
        m_actionTaken = true;
        auto cb = m_onExitLevel;
        this->onClose(sender);
        if (cb) {
            cb();
        }
    }

} // namespace gdpp::ui
