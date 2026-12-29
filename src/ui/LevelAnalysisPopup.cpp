#include "LevelAnalysisPopup.hpp"
#include "ClickEditorPopup.hpp"
#include "MainThreadDispatch.hpp"

#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"
#include "net/SupabaseClient.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/binding/GJAccountManager.hpp>
#include <Geode/loader/Loader.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#if __has_include(<gdr_convert.hpp>) && __has_include(<gdr/gdr.hpp>)
    #include <gdr_convert.hpp>
    #include <gdr/gdr.hpp>
    #define GDPP_HAS_LIBGDR 1
#elif __has_include(<gdr/gdr.hpp>)
    #include <gdr/gdr.hpp>
    #define GDPP_HAS_LIBGDR 1
#else
    #define GDPP_HAS_LIBGDR 0
#endif

#include <algorithm>
#include <cstring>
#include <thread>

using namespace geode::prelude;

namespace gdpp::ui {

    namespace {
        struct ReplayTaskResult {
            bool ok = false;
            std::string title;
            std::string error;
            std::string levelName;
            gdpp::core::LevelDifficultyProfile profile;
        };

#if GDPP_HAS_LIBGDR
        struct GDPPReplay : gdr::Replay<GDPPReplay, gdr::Input<>> {
            GDPPReplay() : Replay("GD-PP", 1) {}
        };
#endif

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

        std::string decompressLevelString(std::string const& rawLevelString) {
            if (rawLevelString.rfind("kS", 0) == 0 ||
                rawLevelString.rfind("kA", 0) == 0 ||
                rawLevelString.find(';') != std::string::npos) {
                return rawLevelString;
            }
            return cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
        }
    } // namespace

    LevelAnalysisPopup* LevelAnalysisPopup::create(
        GJGameLevel* level,
        std::optional<gdpp::core::LevelDifficultyProfile> profile,
        ActionCallback onRescan,
        ProfileCallback onProfileUpdated,
        ActionCallback onPlayPP,
        WatchBotCallback onWatchBot,
        ActionCallback onRecordBot,
        AutoFixCallback onAutoFix,
        RecalcCallback onRecalcInEngine
    ) {
        auto* ret = new LevelAnalysisPopup();
        if (ret && ret->init(
                level,
                std::move(profile),
                std::move(onRescan),
                std::move(onProfileUpdated),
                std::move(onPlayPP),
                std::move(onWatchBot),
                std::move(onRecordBot),
                std::move(onAutoFix),
                std::move(onRecalcInEngine))) {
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
        ActionCallback onPlayPP,
        WatchBotCallback onWatchBot,
        ActionCallback onRecordBot,
        AutoFixCallback onAutoFix,
        RecalcCallback onRecalcInEngine
    ) {
        if (!Popup::init(418.f, 288.f)) {
            return false;
        }

        m_level = level;
        m_profile = std::move(profile);
        m_onRescan = std::move(onRescan);
        m_onProfileUpdated = std::move(onProfileUpdated);
        m_onPlayPP = std::move(onPlayPP);
        m_onWatchBot = std::move(onWatchBot);
        m_onRecordBot = std::move(onRecordBot);
        m_onAutoFix = std::move(onAutoFix);
        m_onRecalcInEngine = std::move(onRecalcInEngine);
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
        m_ppLabel->setScale(0.52f);
        m_ppLabel->setAnchorPoint({1.f, 0.5f});
        m_ppLabel->setPosition({size.width - 22.f, size.height - 44.f});
        m_mainLayer->addChild(m_ppLabel);

        // Full Difficulty Curve Graph
        m_graph = DifficultyGraphNode::create({374.f, 114.f}, GraphStyle::Full);
        m_graph->setPosition({size.width * 0.5f, size.height - 116.f});
        m_graph->setProfile(m_profile);
        m_mainLayer->addChild(m_graph);

        // Compact stat rows below graph
        m_statsLine1 = CCLabelBMFont::create("", "chatFont.fnt");
        m_statsLine1->setScale(0.56f);
        m_statsLine1->setPosition({size.width * 0.5f, 100.f});
        m_mainLayer->addChild(m_statsLine1);

        m_statsLine2 = CCLabelBMFont::create("", "chatFont.fnt");
        m_statsLine2->setScale(0.54f);
        m_statsLine2->setPosition({size.width * 0.5f, 84.f});
        m_mainLayer->addChild(m_statsLine2);

        m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statusLabel->setScale(0.50f);
        m_statusLabel->setColor({180, 225, 255});
        m_statusLabel->setPosition({size.width * 0.5f, 69.f});
        m_mainLayer->addChild(m_statusLabel);

        // Row 1: Scanner / Replay tools (RowLayout prevents overlap across all platforms)
        auto* row1 = CCMenu::create();
        row1->setContentSize({size.width - 36.f, 24.f});
        row1->setPosition({size.width * 0.5f, 45.f});
        row1->setLayout(
            RowLayout::create()
                ->setGap(8.f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );

        auto* rescanSpr = ButtonSprite::create("Rescan", 74, true, "bigFont.fnt", "GJ_button_05.png", 22.f, 0.40f);
        row1->addChild(CCMenuItemSpriteExtra::create(rescanSpr, this, menu_selector(LevelAnalysisPopup::onRescanPressed)));

        auto* replaySpr = ButtonSprite::create("Load Replay", 88, true, "bigFont.fnt", "GJ_button_04.png", 22.f, 0.36f);
        row1->addChild(CCMenuItemSpriteExtra::create(replaySpr, this, menu_selector(LevelAnalysisPopup::onLoadReplayPressed)));

        auto* exportSpr = ButtonSprite::create("Export .gdr2", 90, true, "bigFont.fnt", "GJ_button_05.png", 22.f, 0.36f);
        row1->addChild(CCMenuItemSpriteExtra::create(exportSpr, this, menu_selector(LevelAnalysisPopup::onExportReplayPressed)));

        auto* editSpr = ButtonSprite::create("Edit Route", 86, true, "bigFont.fnt", "GJ_button_04.png", 22.f, 0.36f);
        row1->addChild(CCMenuItemSpriteExtra::create(editSpr, this, menu_selector(LevelAnalysisPopup::onEditClicksPressed)));

        row1->updateLayout();
        m_mainLayer->addChild(row1);

        // Row 2: Playback actions
        auto* row2 = CCMenu::create();
        row2->setContentSize({size.width - 36.f, 24.f});
        row2->setPosition({size.width * 0.5f, 19.f});
        row2->setLayout(
            RowLayout::create()
                ->setGap(12.f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );

        auto* recSpr = ButtonSprite::create("Record Bot", 92, true, "bigFont.fnt", "GJ_button_06.png", 22.f, 0.36f);
        row2->addChild(CCMenuItemSpriteExtra::create(recSpr, this, menu_selector(LevelAnalysisPopup::onRecordBotPressed)));

        auto* botSpr = ButtonSprite::create("Watch Autoplay", 112, true, "bigFont.fnt", "GJ_button_05.png", 22.f, 0.32f);
        row2->addChild(CCMenuItemSpriteExtra::create(botSpr, this, menu_selector(LevelAnalysisPopup::onWatchBotPressed)));

        const bool isRated = level && level->m_stars.value() > 0;
        auto* playSpr = ButtonSprite::create(
            isRated ? "Play PP" : "Practice", 92, true, "bigFont.fnt",
            isRated ? "GJ_button_01.png" : "GJ_button_04.png", 22.f, 0.38f
        );
        row2->addChild(CCMenuItemSpriteExtra::create(playSpr, this, menu_selector(LevelAnalysisPopup::onPlayPPPressed)));

        row2->updateLayout();
        m_mainLayer->addChild(row2);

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
            m_statsLine2->setString("Supports .gdr2 / .gdr / NaNDL .json / .fwc fallback.");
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
            "Chokes: {}  |  Min Win: {}t ({:.1f}ms)  |  Peak CPS: {:.1f} (info)",
            p.chokePoints.size(),
            p.minWindowTicks,
            minMs,
            p.peakCps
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
        if (m_pendingTaskId != 0) {
            MainThreadRegistry<ReplayTaskResult>::get().cancelTask(m_pendingTaskId);
            m_pendingTaskId = 0;
        }
        Popup::onExit();
    }

    void LevelAnalysisPopup::onRescanPressed(CCObject* sender) {
        auto cb = m_onRescan;
        this->onClose(sender);
        if (cb) {
            cb();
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

        std::string decompressed = decompressLevelString(rawLevelString);
        if (decompressed.empty()) {
            FLAlertLayer::create("Load Replay", "<cr>Failed to decompress level data.</c>", "OK")->show();
            return;
        }

        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "GD Replays (*.gdr2, *.gdr, *.json, *.fwc)";
        filter.files.insert("*.gdr2");
        filter.files.insert("*.gdr");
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
                if (!res) return;
                auto pathOpt = std::move(res).unwrapOr(std::nullopt);
                if (!pathOpt.has_value()) return;
                auto path = std::move(pathOpt).value();
                auto binRes = geode::utils::file::readBinary(path);
                if (!binRes) {
                    FLAlertLayer::create("Load Replay Failed", fmt::format("{}", binRes.unwrapErr()), "OK")->show();
                    return;
                }

                auto self = selfRef.lock();
                if (!self || !self->getParent()) return;
                if (self->m_statusLabel) {
                    self->m_statusLabel->setColor({180, 225, 255});
                    self->m_statusLabel->setString("Analyzing replay...");
                }

                // Cancel any prior pending task on main thread
                if (self->m_pendingTaskId != 0) {
                    MainThreadRegistry<ReplayTaskResult>::get().cancelTask(self->m_pendingTaskId);
                }

                const uint64_t reqId = MainThreadRegistry<ReplayTaskResult>::get().registerTask(
                    [selfRef](ReplayTaskResult out) mutable {
                        auto self2 = selfRef.lock();
                        if (!self2 || !self2->getParent()) return;
                        self2->m_pendingTaskId = 0;
                        if (!out.ok) {
                            if (self2->m_statusLabel) self2->m_statusLabel->setString("");
                            FLAlertLayer::create(out.title.c_str(), out.error, "OK")->show();
                            return;
                        }
                        gdpp::core::SessionManager::get().cacheProfile(out.profile);
                        if (gdpp::net::SupabaseClient::isConfigured() && out.profile.levelId > 0) {
                            gdpp::net::SupabaseClient::uploadLevelProfile(out.profile, out.levelName);
                        }
                        self2->updateProfile(out.profile);
                        if (self2->m_onProfileUpdated) {
                            self2->m_onProfileUpdated(out.profile);
                        }
                    }
                );
                self->m_pendingTaskId = reqId;

                std::vector<uint8_t> rawBytes = std::move(binRes).unwrap();
                std::thread([reqId, cancelFlag, decompressed = std::move(decompressed),
                             rawBytes = std::move(rawBytes), levelId, levelVersion, starsCount,
                             levelName = std::move(levelName)]() mutable {
                    gdpp::core::LevelData levelData;
                    auto parseRes = levelData.parseDecompressed(decompressed);
                    if (!parseRes.ok) {
                        ReplayTaskResult err;
                        err.title = "Replay Analysis Failed";
                        err.error = parseRes.error;
                        MainThreadRegistry<ReplayTaskResult>::get().dispatch(reqId, cancelFlag, std::move(err));
                        return;
                    }

                    std::vector<gdpp::core::TickInput> loadedInputs;
                    bool parsed = false;
                    std::string errMsg = "Unrecognized replay format";

#if GDPP_HAS_LIBGDR
                    if (rawBytes.size() >= 3) {
                        std::span<uint8_t> span(rawBytes.data(), rawBytes.size());
                        if (std::memcmp(rawBytes.data(), "GDR", 3) == 0) {
                            auto gdrRes = GDPPReplay::importData(span);
                            if (gdrRes.isOk()) {
                                auto rep = std::move(gdrRes).unwrap();
                                double scale = (rep.framerate > 1.0f) ? (gdpp::core::PHYSICS_TPS / rep.framerate) : 1.0;
                                loadedInputs.reserve(rep.inputs.size());
                                for (auto const& inp : rep.inputs) {
                                    if (inp.button != 1) continue;
                                    loadedInputs.push_back(gdpp::core::TickInput{
                                        .tick = static_cast<uint32_t>(std::max(0.0, std::round(inp.frame * scale))),
                                        .isPress = inp.down,
                                        .isPlayer2 = inp.player2
                                    });
                                }
                                parsed = true;
                            } else {
                                errMsg = gdrRes.unwrapErr();
                            }
                        }
                    }
#endif
                    if (!parsed) {
                        std::string text(reinterpret_cast<char const*>(rawBytes.data()), rawBytes.size());
                        auto provider = gdpp::core::ReplayPathProvider::fromGdrJson(text, &errMsg);
                        if (!provider.valid()) {
                            provider = gdpp::core::ReplayPathProvider::fromNandlOrFwcJson(text, &errMsg);
                        }
                        if (provider.valid()) {
                            loadedInputs = provider.inputs();
                            parsed = true;
                        }
                    }

                    if (!parsed) {
                        ReplayTaskResult err;
                        err.title = "Replay Parse Failed";
                        err.error = errMsg;
                        MainThreadRegistry<ReplayTaskResult>::get().dispatch(reqId, cancelFlag, std::move(err));
                        return;
                    }

                    loadedInputs = gdpp::core::sanitizeTickInputs(std::move(loadedInputs));
                    gdpp::core::ReplayPathProvider provider(loadedInputs);
                    auto pathRes = provider.computePath(levelData, nullptr, cancelFlag.get());
                    if (pathRes.cancelled || cancelFlag->load(std::memory_order_relaxed)) {
                        return;
                    }

                    gdpp::core::WindowAnalyzer analyzer;
                    auto winRes = analyzer.analyze(levelData, pathRes.inputs, nullptr, cancelFlag.get());
                    if (winRes.cancelled || cancelFlag->load(std::memory_order_relaxed)) {
                        return;
                    }

                    std::string confidence = pathRes.confidence;
                    if (!winRes.baselineSurvived && !pathRes.inputs.empty()) {
                        float splitX = pathRes.progressReached * levelData.levelEndX;
                        auto fb = analyzer.analyzeEditedInputsFallback(levelData, pathRes.inputs, splitX);
                        if (!fb.actions.empty()) {
                            winRes = gdpp::core::WindowAnalyzer::mergeHybridAnalysis(
                                std::move(winRes), std::move(fb), splitX
                            );
                            confidence = "hybrid";
                        }
                    }

                    gdpp::core::StrainEngine strain;
                    gdpp::core::StrainProfileMeta meta{
                        .levelId = levelId,
                        .levelVersion = levelVersion,
                        .starsCount = starsCount,
                        .levelLengthX = levelData.levelEndX,
                        .usedMacroFallback = true,
                        .inhumanFlag = false,
                        .solverConfidence = confidence,
                        .sourceInputs = std::move(loadedInputs)
                    };
                    ReplayTaskResult out;
                    out.ok = true;
                    out.levelName = std::move(levelName);
                    out.profile = strain.computeProfile(std::move(winRes.actions), meta);
                    MainThreadRegistry<ReplayTaskResult>::get().dispatch(reqId, cancelFlag, std::move(out));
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
        auto sanitized = gdpp::core::sanitizeTickInputs(m_profile->scannedInputs);

        geode::utils::file::FilePickOptions::Filter filter;
#if GDPP_HAS_LIBGDR
        GDPPReplay replay;
        replay.author = "GD-PP";
        if (auto* am = GJAccountManager::sharedState()) {
            if (!am->m_username.empty()) replay.author = am->m_username;
        }
        replay.levelInfo = gdr::Level(levelName, levelId);
        replay.framerate = static_cast<float>(gdpp::core::PHYSICS_TPS);
        replay.platformer = m_level ? m_level->isPlatformer() : false;
        replay.inputs.reserve(sanitized.size());
        for (auto const& inp : sanitized) {
            replay.inputs.emplace_back(inp.tick, 1, inp.isPlayer2, inp.isPress);
        }
        replay.duration = !replay.inputs.empty()
            ? static_cast<float>(replay.inputs.back().frame) / replay.framerate
            : 0.f;

        auto expRes = replay.exportData();
        if (expRes.isErr()) {
            FLAlertLayer::create("Export .gdr2 Failed", expRes.unwrapErr(), "OK")->show();
            return;
        }
        std::vector<uint8_t> bytes = std::move(expRes).unwrap();

        filter.description = "GD Replay v2 (*.gdr2)";
        filter.files.insert("*.gdr2");
        auto defaultPath = Mod::get()->getSaveDir()
            / fmt::format("gdpp_{}.gdr2", sanitizeFilename(levelName));

        WeakRef<LevelAnalysisPopup> selfRef = this;
        geode::async::spawn(
            geode::utils::file::pick(
                geode::utils::file::PickMode::SaveFile,
                {std::move(defaultPath), {std::move(filter)}}
            ),
            [selfRef, bytes = std::move(bytes)](geode::utils::file::PickResult res) mutable {
                if (!res) return;
                auto pathOpt = std::move(res).unwrapOr(std::nullopt);
                if (!pathOpt.has_value()) return;
                auto path = std::move(pathOpt).value();
                auto writeRes = geode::utils::file::writeBinarySafe(path, bytes);
                if (!writeRes) {
                    FLAlertLayer::create("Export Failed", fmt::format("{}", writeRes.unwrapErr()), "OK")->show();
                    return;
                }
                if (auto self = selfRef.lock(); self && self->getParent() && self->m_statusLabel) {
                    auto fname = path.filename();
                    std::string fnameStr = fname ? std::string(*fname) : std::string("replay.gdr2");
                    self->m_statusLabel->setColor({115, 245, 150});
                    self->m_statusLabel->setString(fmt::format("Exported .gdr2: {}", fnameStr).c_str());
                }
            }
        );
#else
        std::string gdrJson = gdpp::core::ReplayPathProvider::toGdrJson(
            sanitized, levelName, levelId, gdpp::core::PHYSICS_TPS
        );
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
                if (!res) return;
                auto pathOpt = std::move(res).unwrapOr(std::nullopt);
                if (!pathOpt.has_value()) return;
                auto path = std::move(pathOpt).value();
                auto writeRes = geode::utils::file::writeStringSafe(path, gdrJson);
                if (!writeRes) {
                    FLAlertLayer::create("Export Failed", fmt::format("{}", writeRes.unwrapErr()), "OK")->show();
                    return;
                }
                if (auto self = selfRef.lock(); self && self->getParent() && self->m_statusLabel) {
                    auto fname = path.filename();
                    std::string fnameStr = fname ? std::string(*fname) : std::string("replay.gdr");
                    self->m_statusLabel->setColor({115, 245, 150});
                    self->m_statusLabel->setString(fmt::format("Exported to {}", fnameStr).c_str());
                }
            }
        );
#endif
    }

    void LevelAnalysisPopup::openVisualEditor() {
        if (!m_profile.has_value()) {
            FLAlertLayer::create(
                "Edit Route",
                "Scan the level or load a replay first before opening the Visual Route Editor.",
                "OK"
            )->show();
            return;
        }
        WeakRef<LevelAnalysisPopup> selfRef = this;
        auto* editor = ClickEditorPopup::create(
            m_level,
            *m_profile,
            [selfRef](gdpp::core::LevelDifficultyProfile const& updated) {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->updateProfile(updated);
                    if (self->m_onProfileUpdated) {
                        self->m_onProfileUpdated(updated);
                    }
                }
            },
            [selfRef](std::vector<gdpp::core::TickInput> inputs, uint32_t startFromTick) {
                if (auto self = selfRef.lock(); self && self->getParent() && self->m_onWatchBot) {
                    auto cb = self->m_onWatchBot;
                    self->onClose(nullptr);
                    cb(std::move(inputs), startFromTick);
                }
            },
            [selfRef](std::vector<gdpp::core::TickInput> prefix, uint32_t startFromTick) {
                if (auto self = selfRef.lock(); self && self->getParent() && self->m_onAutoFix) {
                    auto cb = self->m_onAutoFix;
                    self->onClose(nullptr);
                    cb(std::move(prefix), startFromTick);
                }
            },
            [selfRef](std::vector<gdpp::core::TickInput> inputs) {
                if (auto self = selfRef.lock(); self && self->getParent() && self->m_onRecalcInEngine) {
                    auto cb = self->m_onRecalcInEngine;
                    self->onClose(nullptr);
                    cb(std::move(inputs));
                }
            }
        );
        if (editor) {
            editor->show();
        }
    }

    void LevelAnalysisPopup::onEditClicksPressed(CCObject* /*sender*/) {
        this->openVisualEditor();
    }

    void LevelAnalysisPopup::onRecordBotPressed(CCObject* sender) {
        auto cb = m_onRecordBot;
        this->onClose(sender);
        if (cb) {
            cb();
        }
    }

    void LevelAnalysisPopup::onWatchBotPressed(CCObject* sender) {
        if (!m_profile.has_value() || m_profile->scannedInputs.empty()) {
            FLAlertLayer::create(
                "Watch Autoplay",
                "No route is cached yet.\n\nClick <cy>Rescan</c> to run the In-Engine Solver, or use <cr>Record Bot</c> / <cj>Load Replay</c>.",
                "OK"
            )->show();
            return;
        }
        if (m_profile->solverConfidence == "estimated" || m_profile->solverConfidence == "partial") {
            auto recCb = m_onRescan;
            auto watchCb = m_onWatchBot;
            auto inputs = m_profile->scannedInputs;
            WeakRef<LevelAnalysisPopup> selfRef = this;
            geode::createQuickPopup(
                "Unverified Route",
                "This route is not 100%-verified in real GD 2.2 physics yet.\n\nRun <cy>In-Engine Rescan</c> for an exact verified route, or watch anyway?",
                "Rescan Now",
                "Watch Anyway",
                [selfRef, recCb, watchCb, inputs = std::move(inputs)](auto, bool btn2) mutable {
                    if (auto self = selfRef.lock(); self && self->getParent()) {
                        self->onClose(nullptr);
                    }
                    if (!btn2) {
                        if (recCb) recCb();
                    } else {
                        if (watchCb) watchCb(std::move(inputs), 0u);
                    }
                }
            );
            return;
        }
        auto cb = m_onWatchBot;
        auto inputs = m_profile->scannedInputs;
        this->onClose(sender);
        if (cb) {
            cb(std::move(inputs), 0u);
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
