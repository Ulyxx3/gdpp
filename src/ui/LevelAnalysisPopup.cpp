#include "LevelAnalysisPopup.hpp"
#include "ClickEditorPopup.hpp"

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

    namespace {
        std::string sanitizeFilename(std::string const& s) {
            std::string out;
            out.reserve(s.size());
            for (char ch : s) {
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
                    out += ch;
                } else if (ch == ' ') {
                    out += '_';
                }
            }
            return out.empty() ? "level" : out;
        }
    } // namespace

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
        if (!Popup::init(412.f, 264.f)) {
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

        // Bottom action menu (5 compact buttons)
        auto* btnMenu = CCMenu::create();
        btnMenu->setPosition({size.width * 0.5f, 22.f});

        auto* rescanSpr = ButtonSprite::create("Rescan", 66, true, "bigFont.fnt", "GJ_button_05.png", 24.f, 0.36f);
        auto* rescanBtn = CCMenuItemSpriteExtra::create(rescanSpr, this, menu_selector(LevelAnalysisPopup::onRescanPressed));
        rescanBtn->setPosition({-152.f, 0.f});
        btnMenu->addChild(rescanBtn);

        auto* replaySpr = ButtonSprite::create("Load Replay", 78, true, "bigFont.fnt", "GJ_button_04.png", 24.f, 0.31f);
        auto* replayBtn = CCMenuItemSpriteExtra::create(replaySpr, this, menu_selector(LevelAnalysisPopup::onLoadReplayPressed));
        replayBtn->setPosition({-78.f, 0.f});
        btnMenu->addChild(replayBtn);

        auto* exportSpr = ButtonSprite::create("Export .gdr", 74, true, "bigFont.fnt", "GJ_button_05.png", 24.f, 0.32f);
        auto* exportBtn = CCMenuItemSpriteExtra::create(exportSpr, this, menu_selector(LevelAnalysisPopup::onExportReplayPressed));
        exportBtn->setPosition({0.f, 0.f});
        btnMenu->addChild(exportBtn);

        auto* editSpr = ButtonSprite::create("Edit Clicks", 74, true, "bigFont.fnt", "GJ_button_04.png", 24.f, 0.32f);
        auto* editBtn = CCMenuItemSpriteExtra::create(editSpr, this, menu_selector(LevelAnalysisPopup::onEditClicksPressed));
        editBtn->setPosition({78.f, 0.f});
        btnMenu->addChild(editBtn);

        const bool isRated = level && level->m_stars.value() > 0;
        auto* playSpr = ButtonSprite::create(
            isRated ? "Play PP" : "Practice", 66, true, "bigFont.fnt",
            isRated ? "GJ_button_01.png" : "GJ_button_04.png", 24.f, 0.35f
        );
        auto* playBtn = CCMenuItemSpriteExtra::create(playSpr, this, menu_selector(LevelAnalysisPopup::onPlayPPPressed));
        playBtn->setPosition({152.f, 0.f});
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
        const bool isRated = m_level && m_level->m_stars.value() > 0;
        m_starLabel->setString(fmt::format("{:.2f} *", p.starRating).c_str());
        m_starLabel->setColor(DifficultyGraphNode::starRatingColor(p.starRating));
        if (isRated) {
            m_ppLabel->setString(fmt::format("Max PP: {:.1f}", p.maxPP).c_str());
            m_ppLabel->setColor({255, 255, 255});
        } else {
            m_ppLabel->setString("Unrated (No Ranked PP)");
            m_ppLabel->setColor({200, 206, 218});
        }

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

        std::string decompressed;
        if (rawLevelString.rfind("kS", 0) == 0 ||
            rawLevelString.rfind("kA", 0) == 0 ||
            rawLevelString.find(';') != std::string::npos) {
            decompressed = rawLevelString;
        } else {
            decompressed = cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
        }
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
        const int32_t starsCount = m_level->m_stars.value();
        std::string levelName = m_level->m_levelName;

        geode::async::spawn(
            geode::utils::file::pick(
                geode::utils::file::PickMode::OpenFile,
                {Mod::get()->getSaveDir(), {std::move(filter)}}
            ),
            [selfRef, cancelFlag, decompressed = std::move(decompressed), levelId, levelVersion,
             starsCount, levelName = std::move(levelName)](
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
                             jsonText = std::move(jsonText), levelId, levelVersion, starsCount,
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
                        .starsCount = starsCount,
                        .levelLengthX = levelData.levelEndX,
                        .usedMacroFallback = true,
                        .inhumanFlag = false,
                        .solverConfidence = pathRes.confidence,
                        .sourceInputs = std::move(pathRes.inputs)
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

    void LevelAnalysisPopup::onExportReplayPressed(CCObject* /*sender*/) {
        if (!m_profile.has_value() || m_profile->scannedInputs.empty()) {
            FLAlertLayer::create(
                "Export Replay",
                "No scanned click inputs are cached yet.\n\nClick <cy>Rescan</c> or <cj>Load Replay</c> first.",
                "OK"
            )->show();
            return;
        }

        const int32_t levelId = m_level ? m_level->m_levelID.value() : m_profile->levelId;
        const std::string levelName = m_level ? m_level->m_levelName : fmt::format("level_{}", levelId);
        std::string gdrJson = gdpp::core::ReplayPathProvider::toGdrJson(
            m_profile->scannedInputs,
            levelName,
            levelId,
            gdpp::core::PHYSICS_TPS
        );

        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "GD Replay JSON (*.gdr, *.json)";
        filter.files.insert("*.gdr");
        filter.files.insert("*.json");

        auto defaultPath = Mod::get()->getSaveDir()
            / fmt::format("gdpp_{}.gdr", sanitizeFilename(levelName));

        WeakRef<LevelAnalysisPopup> selfRef = this;
        geode::async::spawn(
            geode::utils::file::pick(
                geode::utils::file::PickMode::SaveFile,
                {std::move(defaultPath), {std::move(filter)}}
            ),
            [selfRef, gdrJson = std::move(gdrJson)](geode::utils::file::PickResult res) mutable {
                if (!res) {
                    return;
                }
                auto pathOpt = std::move(res).unwrapOr(std::nullopt);
                if (!pathOpt.has_value()) {
                    return;
                }
                auto path = std::move(pathOpt).value();
                auto writeRes = geode::utils::file::writeStringSafe(path, gdrJson);
                if (!writeRes) {
                    FLAlertLayer::create(
                        "Export Failed",
                        fmt::format("{}", writeRes.unwrapErr()),
                        "OK"
                    )->show();
                    return;
                }
                if (auto self = selfRef.lock()) {
                    if (self->m_statusLabel) {
                        self->m_statusLabel->setColor({115, 245, 150});
                        auto fname = path.filename();
                        std::string fnameStr = fname ? std::string(*fname) : std::string("replay.gdr");
                        self->m_statusLabel->setString(fmt::format("Exported to {}", fnameStr).c_str());
                    }
                }
            }
        );
    }

    void LevelAnalysisPopup::onEditClicksPressed(CCObject* /*sender*/) {
        if (!m_profile.has_value()) {
            FLAlertLayer::create(
                "Edit Clicks",
                "Scan the level or load a replay first before editing clicks.",
                "OK"
            )->show();
            return;
        }
        WeakRef<LevelAnalysisPopup> selfRef = this;
        auto* editor = ClickEditorPopup::create(
            m_level,
            *m_profile,
            [selfRef](gdpp::core::LevelDifficultyProfile const& updated) {
                if (auto self = selfRef.lock()) {
                    self->updateProfile(updated);
                    if (self->m_onProfileUpdated) {
                        self->m_onProfileUpdated(updated);
                    }
                }
            }
        );
        if (editor) {
            editor->show();
        }
    }

    void LevelAnalysisPopup::onPlayPPPressed(CCObject* sender) {
        auto cb = m_onPlayPP;
        this->onClose(sender);
        if (cb) {
            cb();
        }
    }

} // namespace gdpp::ui
