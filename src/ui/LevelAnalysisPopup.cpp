#include "LevelAnalysisPopup.hpp"

#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"
#include "net/SupabaseClient.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/loader/Loader.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#include <thread>

using namespace geode::prelude;

namespace gdpp::ui {

    LevelAnalysisPopup* LevelAnalysisPopup::create(
        GJGameLevel* level,
        std::optional<gdpp::core::LevelDifficultyProfile> profile,
        ActionCallback onRescan,
        ProfileCallback onProfileUpdated,
        ActionCallback onPlayPP
    ) {
        auto* ret = new LevelAnalysisPopup();
        if (ret && ret->init(
                level,
                std::move(profile),
                std::move(onRescan),
                std::move(onProfileUpdated),
                std::move(onPlayPP))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool LevelAnalysisPopup::init(
        GJGameLevel* level,
        std::optional<gdpp::core::LevelDifficultyProfile> profile,
        ActionCallback onRescan,
        ProfileCallback onProfileUpdated,
        ActionCallback onPlayPP
    ) {
        if (!Popup::init(396.f, 258.f)) {
            return false;
        }

        m_level = level;
        m_profile = std::move(profile);
        m_onRescan = std::move(onRescan);
        m_onProfileUpdated = std::move(onProfileUpdated);
        m_onPlayPP = std::move(onPlayPP);
        m_cancelFlag = std::make_shared<std::atomic<bool>>(false);

        std::string title = level ? fmt::format("GD-PP Analysis: {}", level->m_levelName) : "GD-PP Level Analysis";
        this->setTitle(title);

        auto size = m_mainLayer->getContentSize();

        // Top summary row: Star Rating + Max PP
        m_starLabel = CCLabelBMFont::create("-- *", "bigFont.fnt");
        m_starLabel->setScale(0.55f);
        m_starLabel->setAnchorPoint({0.f, 0.5f});
        m_starLabel->setPosition({22.f, size.height - 44.f});
        m_mainLayer->addChild(m_starLabel);

        m_ppLabel = CCLabelBMFont::create("Max PP: --", "goldFont.fnt");
        m_ppLabel->setScale(0.55f);
        m_ppLabel->setAnchorPoint({1.f, 0.5f});
        m_ppLabel->setPosition({size.width - 22.f, size.height - 44.f});
        m_mainLayer->addChild(m_ppLabel);

        // Full Difficulty Curve Graph
        m_graph = DifficultyGraphNode::create({352.f, 108.f}, GraphStyle::Full);
        m_graph->setPosition({size.width * 0.5f, size.height * 0.5f + 10.f});
        m_graph->setProfile(m_profile);
        m_mainLayer->addChild(m_graph);

        // Compact stat rows below graph
        m_statsLine1 = CCLabelBMFont::create("", "chatFont.fnt");
        m_statsLine1->setScale(0.60f);
        m_statsLine1->setPosition({size.width * 0.5f, 70.f});
        m_mainLayer->addChild(m_statsLine1);

        m_statsLine2 = CCLabelBMFont::create("", "chatFont.fnt");
        m_statsLine2->setScale(0.58f);
        m_statsLine2->setPosition({size.width * 0.5f, 55.f});
        m_mainLayer->addChild(m_statsLine2);

        m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statusLabel->setScale(0.52f);
        m_statusLabel->setColor({180, 225, 255});
        m_statusLabel->setPosition({size.width * 0.5f, 41.f});
        m_mainLayer->addChild(m_statusLabel);

        // Bottom action menu
        auto* btnMenu = CCMenu::create();
        btnMenu->setPosition({size.width * 0.5f, 22.f});

        auto* rescanSpr = ButtonSprite::create("Rescan", 84, true, "bigFont.fnt", "GJ_button_05.png", 26.f, 0.45f);
        auto* rescanBtn = CCMenuItemSpriteExtra::create(rescanSpr, this, menu_selector(LevelAnalysisPopup::onRescanPressed));
        rescanBtn->setPosition({-112.f, 0.f});
        btnMenu->addChild(rescanBtn);

        auto* replaySpr = ButtonSprite::create("Load Replay", 104, true, "bigFont.fnt", "GJ_button_04.png", 26.f, 0.42f);
        auto* replayBtn = CCMenuItemSpriteExtra::create(replaySpr, this, menu_selector(LevelAnalysisPopup::onLoadReplayPressed));
        replayBtn->setPosition({0.f, 0.f});
        btnMenu->addChild(replayBtn);

        auto* playSpr = ButtonSprite::create("Play PP", 84, true, "bigFont.fnt", "GJ_button_01.png", 26.f, 0.45f);
        auto* playBtn = CCMenuItemSpriteExtra::create(playSpr, this, menu_selector(LevelAnalysisPopup::onPlayPPPressed));
        playBtn->setPosition({112.f, 0.f});
        btnMenu->addChild(playBtn);

        m_mainLayer->addChild(btnMenu);

        this->refreshStatsLabels();
        return true;
    }

    void LevelAnalysisPopup::updateProfile(std::optional<gdpp::core::LevelDifficultyProfile> profile) {
        m_profile = std::move(profile);
        if (m_graph) {
            m_graph->setProfile(m_profile);
        }
        this->refreshStatsLabels();
    }

    void LevelAnalysisPopup::refreshStatsLabels() {
        if (!m_starLabel || !m_ppLabel || !m_statsLine1 || !m_statsLine2 || !m_statusLabel) {
            return;
        }

        if (!m_profile.has_value()) {
            m_starLabel->setString("-- *");
            m_starLabel->setColor(DifficultyGraphNode::starRatingColor(0.f));
            m_ppLabel->setString("Max PP: --");
            m_statsLine1->setString("No analysis data yet. Click Rescan or Load Replay.");
            m_statsLine2->setString("Supports .gdr / .gdr2 / NaNDL .json / .fwc fallback.");
            m_statusLabel->setString("");
            return;
        }

        auto const& p = *m_profile;
        m_starLabel->setString(fmt::format("{:.2f} *", p.starRating).c_str());
        m_starLabel->setColor(DifficultyGraphNode::starRatingColor(p.starRating));
        m_ppLabel->setString(fmt::format("Max PP: {:.1f}", p.maxPP).c_str());

        float minMs = static_cast<float>(p.minWindowTicks) * static_cast<float>(1000.0 / gdpp::core::PHYSICS_TPS);
        m_statsLine1->setString(fmt::format(
            "Chokes: {}  |  Spam: {}  |  Peak CPS: {:.1f}  |  Min Win: {}t ({:.1f}ms)",
            p.chokePoints.size(),
            p.spamBucketCount,
            p.peakCps,
            p.minWindowTicks,
            minMs
        ).c_str());

        m_statsLine2->setString(fmt::format(
            "Actions: {}  |  Source: {}  |  Human: {}  |  Conf: {}",
            p.actionCount,
            p.usedMacroFallback ? "Macro" : "Auto",
            p.inhumanFlag ? "Inhuman!" : "Viable",
            p.solverConfidence
        ).c_str());
        m_statsLine2->setColor(p.inhumanFlag ? ccColor3B{255, 130, 130} : ccColor3B{215, 225, 235});
        m_statusLabel->setString("");
    }

    void LevelAnalysisPopup::onExit() {
        if (m_cancelFlag) {
            m_cancelFlag->store(true, std::memory_order_relaxed);
        }
        Popup::onExit();
    }

    void LevelAnalysisPopup::onRescanPressed(CCObject* /*sender*/) {
        if (m_statusLabel) {
            m_statusLabel->setString("Scanning level...");
        }
        if (m_onRescan) {
            m_onRescan();
        }
    }

    void LevelAnalysisPopup::onLoadReplayPressed(CCObject* /*sender*/) {
        if (!m_level) {
            return;
        }
        std::string rawLevelString = m_level->m_levelString;
        if (rawLevelString.empty()) {
            FLAlertLayer::create("Load Replay", "Download the level first before analyzing a replay.", "OK")->show();
            return;
        }

        std::string decompressed = cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
        if (decompressed.empty()) {
            FLAlertLayer::create("Load Replay", "<cr>Failed to decompress level data.</c>", "OK")->show();
            return;
        }

        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "GD Replays (*.gdr, *.gdr2, *.json, *.fwc)";
        filter.files.insert("*.gdr");
        filter.files.insert("*.gdr2");
        filter.files.insert("*.json");
        filter.files.insert("*.fwc");

        WeakRef<LevelAnalysisPopup> selfRef = this;
        auto cancelFlag = m_cancelFlag;
        const int32_t levelId = m_level->m_levelID.value();
        const int32_t levelVersion = m_level->m_levelVersion;
        std::string levelName = m_level->m_levelName;

        geode::async::spawn(
            geode::utils::file::pick(
                geode::utils::file::PickMode::OpenFile,
                {Mod::get()->getSaveDir(), {std::move(filter)}}
            ),
            [selfRef, cancelFlag, decompressed = std::move(decompressed), levelId, levelVersion,
             levelName = std::move(levelName)](
                geode::utils::file::PickResult res
            ) mutable {
                if (!res) {
                    return;
                }
                auto pathOpt = std::move(res).unwrapOr(std::nullopt);
                if (!pathOpt.has_value()) {
                    return;
                }
                auto path = std::move(pathOpt).value();
                auto jsonRes = geode::utils::file::readString(path);
                if (!jsonRes) {
                    FLAlertLayer::create(
                        "Load Replay Failed",
                        fmt::format("{}", jsonRes.unwrapErr()),
                        "OK"
                    )->show();
                    return;
                }

                if (auto self = selfRef.lock()) {
                    if (self->m_statusLabel) {
                        self->m_statusLabel->setString("Analyzing replay...");
                    }
                }

                std::string jsonText = std::move(jsonRes).unwrap();
                std::thread([selfRef, cancelFlag, decompressed = std::move(decompressed),
                             jsonText = std::move(jsonText), levelId, levelVersion,
                             levelName = std::move(levelName)]() mutable {
                    gdpp::core::LevelData levelData;
                    auto parseRes = levelData.parseDecompressed(decompressed);
                    if (!parseRes.ok) {
                        Loader::get()->queueInMainThread([selfRef, err = parseRes.error]() {
                            if (auto self = selfRef.lock()) {
                                if (self->m_statusLabel) self->m_statusLabel->setString("");
                                FLAlertLayer::create("Replay Analysis Failed", err, "OK")->show();
                            }
                        });
                        return;
                    }

                    std::string err;
                    auto provider = gdpp::core::ReplayPathProvider::fromGdrJson(jsonText, &err);
                    if (!provider.valid()) {
                        provider = gdpp::core::ReplayPathProvider::fromNandlOrFwcJson(jsonText, &err);
                    }
                    if (!provider.valid()) {
                        Loader::get()->queueInMainThread([selfRef, err]() {
                            if (auto self = selfRef.lock()) {
                                if (self->m_statusLabel) self->m_statusLabel->setString("");
                                FLAlertLayer::create("Replay Parse Failed", err, "OK")->show();
                            }
                        });
                        return;
                    }

                    auto pathRes = provider.computePath(levelData, nullptr, cancelFlag.get());
                    if (pathRes.cancelled) {
                        return;
                    }

                    gdpp::core::WindowAnalyzer analyzer;
                    auto winRes = analyzer.analyze(levelData, pathRes.inputs, nullptr, cancelFlag.get());
                    if (winRes.cancelled) {
                        return;
                    }

                    gdpp::core::StrainEngine strain;
                    gdpp::core::StrainProfileMeta meta{
                        .levelId = levelId,
                        .levelVersion = levelVersion,
                        .levelLengthX = levelData.levelEndX,
                        .usedMacroFallback = true,
                        .inhumanFlag = false,
                        .solverConfidence = pathRes.confidence
                    };
                    auto profile = strain.computeProfile(std::move(winRes.actions), meta);

                    Loader::get()->queueInMainThread([selfRef, levelName = std::move(levelName),
                                                      profile = std::move(profile)]() mutable {
                        gdpp::core::SessionManager::get().cacheProfile(profile);
                        if (gdpp::net::SupabaseClient::isConfigured() && profile.levelId > 0) {
                            gdpp::net::SupabaseClient::uploadLevelProfile(profile, levelName);
                        }
                        if (auto self = selfRef.lock()) {
                            self->updateProfile(profile);
                            if (self->m_onProfileUpdated) {
                                self->m_onProfileUpdated(profile);
                            }
                        }
                    });
                }).detach();
            }
        );
    }

    void LevelAnalysisPopup::onPlayPPPressed(CCObject* sender) {
        auto cb = m_onPlayPP;
        this->onClose(sender);
        if (cb) {
            cb();
        }
    }

} // namespace gdpp::ui
