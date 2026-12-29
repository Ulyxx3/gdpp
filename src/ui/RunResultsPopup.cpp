#include "RunResultsPopup.hpp"
#include "core/RankingMath.hpp"
#include "net/ArgonAuth.hpp"
#include "net/SupabaseClient.hpp"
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
        ActionCallback onExitLevel,
        ActionCallback onWatchRecorded,
        ActionCallback onEditRoute
    ) {
        auto* ret = new RunResultsPopup();
        if (ret && ret->init(
                std::move(state),
                std::move(profile),
                std::move(levelName),
                std::move(onRetry),
                std::move(onExitLevel),
                std::move(onWatchRecorded),
                std::move(onEditRoute))) {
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
        ActionCallback onExitLevel,
        ActionCallback onWatchRecorded,
        ActionCallback onEditRoute
    ) {
        if (!Popup::init(384.f, 256.f)) {
            return false;
        }

        m_state = std::move(state);
        m_levelName = std::move(levelName);
        m_onRetry = std::move(onRetry);
        m_onExitLevel = std::move(onExitLevel);
        m_onWatchRecorded = std::move(onWatchRecorded);
        m_onEditRoute = std::move(onEditRoute);

        this->setTitle(fmt::format("GD-PP Safe Mode: {}", m_levelName.empty() ? "Results" : m_levelName));

        auto size = m_mainLayer->getContentSize();
        float stars = profile.has_value() ? profile->starRating : 0.f;

        // Hero PP score + percentage of max PP (or RecordBot / Autoplay / Unrated notice)
        const bool isAutoplay = (m_state.mode == gdpp::core::SessionMode::Autoplay);
        const bool isRecordBot = (m_state.mode == gdpp::core::SessionMode::RecordBot);
        const bool isRated = !isAutoplay && !isRecordBot && m_state.isRated;
        float pctOfMax = (m_state.maxPossiblePP > 0.f)
            ? (m_state.currentPP / m_state.maxPossiblePP) * 100.f
            : 0.f;

        std::string heroText = isRecordBot
            ? "BOT RECORDED! (0 PP)"
            : (isAutoplay
                ? "AUTOPLAY COMPLETE (0 PP)"
                : (isRated
                    ? fmt::format("{:.1f} / {:.1f} PP ({:.1f}%)", m_state.currentPP, m_state.maxPossiblePP, pctOfMax)
                    : "0.0 PP — Unrated (No Ranked PP)"));
        auto* heroPP = CCLabelBMFont::create(heroText.c_str(), "goldFont.fnt");
        heroPP->setScale(isRated ? 0.60f : 0.44f);
        heroPP->setPosition({size.width * 0.5f, size.height - 46.f});
        m_mainLayer->addChild(heroPP);

        // Star Rating + Integrity badge
        std::string starText;
        if (isRecordBot) {
            starText = fmt::format("{} inputs saved — Ready for .gdr2 & Watch Bot", m_state.recordedInputCount);
        } else if (isAutoplay) {
            starText = fmt::format("{:.2f} * — Bot Playback Verification", stars);
        } else if (isRated) {
            starText = stars > 0.f ? fmt::format("{:.2f} * Difficulty", stars) : "Difficulty Unscanned";
        } else {
            starText = fmt::format("{:.2f} * (Practice Sim: {:.1f} PP)", stars, m_state.currentPP);
        }
        auto* starBadge = CCLabelBMFont::create(starText.c_str(), "bigFont.fnt");
        starBadge->setScale(isRated ? 0.42f : 0.34f);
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
        if (isRecordBot) {
            integrityColor = {255, 195, 115};
            integrityText = "Integrity: UNRANKED (Bot Recorder — Safe Mode)";
        } else if (isAutoplay) {
            integrityColor = {145, 225, 255};
            integrityText = "Integrity: UNRANKED (Autoplay Mode)";
        } else if (!m_state.isRated) {
            integrityColor = {255, 195, 115};
            integrityText = "Integrity: UNRANKED (UnratedLevel — Rated levels only)";
        } else if (m_state.integrity.isRanked) {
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
        safeNote->setPosition({size.width * 0.5f, 52.f});
        m_mainLayer->addChild(safeNote);

        m_submitStatusLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_submitStatusLabel->setScale(0.48f);
        m_submitStatusLabel->setColor({165, 225, 255});
        m_submitStatusLabel->setPosition({size.width * 0.5f, 41.f});
        m_mainLayer->addChild(m_submitStatusLabel);

        // Action buttons (RowLayout for clean spacing with optional Edit Route button)
        auto* btnMenu = CCMenu::create();
        btnMenu->setContentSize({size.width - 28.f, 26.f});
        btnMenu->setPosition({size.width * 0.5f, 24.f});
        btnMenu->setLayout(
            RowLayout::create()
                ->setGap(8.f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );

        auto* retrySpr = ButtonSprite::create("Retry", 74, true, "bigFont.fnt", "GJ_button_01.png", 24.f, 0.40f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(retrySpr, this, menu_selector(RunResultsPopup::onRetryPressed)));

        const bool canSubmit = !isAutoplay && !isRecordBot && m_state.isRated && m_state.integrity.isRanked;
        const char* midLabel = isRecordBot ? "Watch Bot" : "Submit Score";
        const char* midTex = isRecordBot ? "GJ_button_01.png" : (canSubmit ? "GJ_button_05.png" : "GJ_button_06.png");
        auto* submitSpr = ButtonSprite::create(midLabel, 96, true, "bigFont.fnt", midTex, 24.f, 0.36f);
        auto* submitBtn = CCMenuItemSpriteExtra::create(submitSpr, this, menu_selector(RunResultsPopup::onSubmitPressed));
        if (!isRecordBot && !canSubmit) {
            submitBtn->setOpacity(150);
        }
        btnMenu->addChild(submitBtn);

        if ((isAutoplay || isRecordBot) && m_onEditRoute) {
            auto* editSpr = ButtonSprite::create("Edit Route", 84, true, "bigFont.fnt", "GJ_button_05.png", 24.f, 0.36f);
            btnMenu->addChild(CCMenuItemSpriteExtra::create(editSpr, this, menu_selector(RunResultsPopup::onEditRoutePressed)));
        }

        auto* exitSpr = ButtonSprite::create("Exit", 70, true, "bigFont.fnt", "GJ_button_04.png", 24.f, 0.40f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(exitSpr, this, menu_selector(RunResultsPopup::onExitLevelPressed)));

        btnMenu->updateLayout();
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

    void RunResultsPopup::onSubmitPressed(CCObject* sender) {
        if (m_state.mode == gdpp::core::SessionMode::RecordBot) {
            if (m_actionTaken) return;
            m_actionTaken = true;
            auto cb = m_onWatchRecorded;
            this->onClose(sender);
            if (cb) cb();
            return;
        }
        if (m_submitting) {
            return;
        }
        if (m_state.mode == gdpp::core::SessionMode::Autoplay) {
            FLAlertLayer::create(
                "Autoplay Mode",
                "Autoplay runs are strictly for visual verification and cannot submit PP scores.",
                "OK"
            )->show();
            return;
        }
        if (!m_state.isRated) {
            FLAlertLayer::create(
                "Unrated Level",
                "Ranked PP is only awarded on <cy>Rated levels</c> (stars > 0).\n\n"
                "You can still scan and practice unrated levels in Safe-Noclip for testing.",
                "OK"
            )->show();
            return;
        }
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
        if (!gdpp::net::SupabaseClient::isConfigured()) {
            FLAlertLayer::create(
                "Offline Mode",
                "Set <cy>Supabase URL</c> and <cy>Supabase Anon Key</c> in GD-PP mod settings to submit ranked scores.",
                "OK"
            )->show();
            return;
        }

        m_submitting = true;
        if (m_submitStatusLabel) {
            m_submitStatusLabel->setColor({165, 225, 255});
            m_submitStatusLabel->setString("Authenticating via Argon...");
        }

        gdpp::core::ScoreSubmissionPayload payload{
            .levelId = m_state.levelId,
            .levelVersion = m_state.levelVersion,
            .levelName = m_levelName,
            .earnedPP = m_state.rankedPP(),
            .maxPP = m_state.maxPossiblePP,
            .cleanChokes = m_state.cleanChokes,
            .totalChokes = m_state.totalChokes,
            .noclipMisses = m_state.effectiveMisses,
            .progressPct = m_state.progressPct,
            .isRankedEligible = m_state.integrity.isRanked,
            .isRated = m_state.isRated,
            .starsCount = m_state.starsCount
        };

        WeakRef<RunResultsPopup> selfRef = this;
        gdpp::net::ArgonAuth::requestToken([selfRef, payload = std::move(payload)](Result<std::string> tokenRes) mutable {
            auto self = selfRef.lock();
            if (!self) return;

            if (!tokenRes) {
                self->m_submitting = false;
                if (self->m_submitStatusLabel) {
                    self->m_submitStatusLabel->setColor({255, 130, 130});
                    self->m_submitStatusLabel->setString("Argon auth failed");
                }
                FLAlertLayer::create("Argon Auth Required", tokenRes.unwrapErr(), "OK")->show();
                return;
            }

            if (self->m_submitStatusLabel) {
                self->m_submitStatusLabel->setString("Submitting score...");
            }

            gdpp::net::SupabaseClient::submitScore(
                tokenRes.unwrap(),
                payload,
                [selfRef](Result<gdpp::net::ScoreSubmissionResult> subRes) {
                    auto self2 = selfRef.lock();
                    if (!self2) return;
                    self2->m_submitting = false;

                    if (!subRes) {
                        if (self2->m_submitStatusLabel) {
                            self2->m_submitStatusLabel->setColor({255, 130, 130});
                            self2->m_submitStatusLabel->setString("Submission failed");
                        }
                        FLAlertLayer::create("Submit Failed", subRes.unwrapErr(), "OK")->show();
                        return;
                    }

                    auto r = subRes.unwrap();
                    if (r.isNewPB) {
                        std::string msg = fmt::format(
                            "New PB! +{:.1f} Total PP | Rank {}",
                            r.ppGain, r.globalRank
                        );
                        if (self2->m_submitStatusLabel) {
                            self2->m_submitStatusLabel->setColor({110, 245, 145});
                            self2->m_submitStatusLabel->setString(msg.c_str());
                        }
                        FLAlertLayer::create(
                            "Score Submitted!",
                            fmt::format(
                                "<cg>New Personal Best!</c>\n"
                                "Run PP: <cy>{:.1f}</c> (prev {:.1f})\n"
                                "Total PP: <cg>{:.1f}</c> (+{:.1f})\n"
                                "Global Rank: <cj>Rank {}</c>",
                                r.earnedPP, r.previousBestPP, r.totalPP, r.ppGain, r.globalRank
                            ),
                            "OK"
                        )->show();
                    } else {
                        if (self2->m_submitStatusLabel) {
                            self2->m_submitStatusLabel->setColor({220, 225, 235});
                            self2->m_submitStatusLabel->setString(
                                fmt::format("Submitted (PB: {:.1f} PP)", r.previousBestPP).c_str()
                            );
                        }
                    }
                }
            );
        });
    }

    void RunResultsPopup::onEditRoutePressed(CCObject* sender) {
        if (m_actionTaken) return;
        m_actionTaken = true;
        auto cb = m_onEditRoute;
        this->onClose(sender);
        if (cb) {
            cb();
        }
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
