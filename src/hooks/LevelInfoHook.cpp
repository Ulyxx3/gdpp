#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"
#include "net/SupabaseClient.hpp"
#include "ui/DifficultyGraphNode.hpp"
#include "ui/LeaderboardPopup.hpp"
#include "ui/LevelAnalysisPopup.hpp"
#include "ui/MainThreadDispatch.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/loader/Loader.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <thread>

using namespace geode::prelude;

namespace {
    struct ScanTaskResult {
        bool ok = false;
        std::string error;
        std::string levelName;
        gdpp::core::LevelDifficultyProfile profile;
    };
} // namespace

class $modify(GDPPLevelInfoLayer, LevelInfoLayer) {
    struct Fields {
        cocos2d::CCLabelBMFont* m_ratingBadge = nullptr;
        gdpp::ui::DifficultyGraphNode* m_miniGraph = nullptr;
        cocos2d::CCMenu* m_gdppMenu = nullptr;
        WeakRef<gdpp::ui::LevelAnalysisPopup> m_openPopup;
        std::shared_ptr<std::atomic<bool>> m_cancelFlag;
        uint64_t m_pendingScanId = 0;
        bool m_scanning = false;
        bool m_fetchedRemote = false;

        ~Fields() {
            if (m_cancelFlag) {
                m_cancelFlag->store(true, std::memory_order_relaxed);
            }
            if (m_pendingScanId != 0) {
                gdpp::ui::MainThreadRegistry<ScanTaskResult>::get().cancelTask(m_pendingScanId);
                m_pendingScanId = 0;
            }
        }
    };

    void applyProfileToUI(gdpp::core::LevelDifficultyProfile const& profile) {
        const bool isRated = m_level && m_level->m_stars.value() > 0;
        if (m_fields->m_ratingBadge) {
            if (isRated) {
                m_fields->m_ratingBadge->setString(
                    fmt::format("{:.1f}* | {:.0f} PP", profile.starRating, profile.maxPP).c_str()
                );
                m_fields->m_ratingBadge->setColor(gdpp::ui::DifficultyGraphNode::starRatingColor(profile.starRating));
            } else {
                m_fields->m_ratingBadge->setString(
                    fmt::format("{:.1f}* | Unrated", profile.starRating).c_str()
                );
                m_fields->m_ratingBadge->setColor({190, 198, 212});
            }
        }
        if (m_fields->m_miniGraph) {
            m_fields->m_miniGraph->setProfile(profile);
        }
        if (auto popup = m_fields->m_openPopup.lock()) {
            popup->updateProfile(profile);
        }
    }

    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) {
            return false;
        }

        if (!level) {
            return true;
        }

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        const bool isRated = level->m_stars.value() > 0;

        // Place GD-PP cleanly on the FAR-LEFT margin, right below the Back button and well
        // clear of the difficulty face, "INSANE DEMON / 10*" label, and bottom-left buttons.
        const float panelScale = (winSize.width < 520.f) ? 0.74f : 0.80f;
        const float panelX = 40.f;
        const float panelY = std::clamp(winSize.height - 116.f, 194.f, winSize.height - 102.f);

        auto* menu = CCMenu::create();
        menu->setID("gdpp-menu"_spr);
        menu->setPosition({panelX, panelY});
        menu->setScale(panelScale);

        // Compact translucent card backdrop
        auto* card = CCDrawNode::create();
        card->m_bUseArea = false;
        std::array<CCPoint, 4> rect = {
            CCPoint{-40.f, -58.f},
            CCPoint{-40.f, 64.f},
            CCPoint{40.f, 64.f},
            CCPoint{40.f, -58.f}
        };
        card->drawPolygon(rect.data(), rect.size(), {0.05f, 0.07f, 0.12f, 0.72f}, 0.6f, {0.38f, 0.46f, 0.65f, 0.58f});
        menu->addChild(card, -1);

        // Clickable Star Rating + Max PP badge (opens LevelAnalysisPopup)
        auto* badge = CCLabelBMFont::create(
            isRated ? "-- * | Unscanned" : "Unrated",
            "goldFont.fnt"
        );
        badge->setID("gdpp-star-badge"_spr);
        badge->setScale(0.32f);
        auto* badgeBtn = CCMenuItemSpriteExtra::create(
            badge,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPOpenAnalysis)
        );
        badgeBtn->setPosition({0.f, 54.f});
        menu->addChild(badgeBtn);
        m_fields->m_ratingBadge = badge;

        // Clickable sleek Difficulty Curve preview (also opens LevelAnalysisPopup)
        auto* miniGraph = gdpp::ui::DifficultyGraphNode::create({70.f, 22.f}, gdpp::ui::GraphStyle::Compact);
        miniGraph->setID("gdpp-mini-graph"_spr);
        auto* graphBtn = CCMenuItemSpriteExtra::create(
            miniGraph,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPOpenAnalysis)
        );
        graphBtn->setPosition({0.f, 33.f});
        menu->addChild(graphBtn);
        m_fields->m_miniGraph = miniGraph;

        // "Scan" button
        auto* scanSpr = ButtonSprite::create("Scan", 62, true, "bigFont.fnt", "GJ_button_05.png", 20.f, 0.40f);
        auto* scanBtn = CCMenuItemSpriteExtra::create(
            scanSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPScan)
        );
        scanBtn->setID("gdpp-scan-btn"_spr);
        scanBtn->setPosition({0.f, 7.f});
        menu->addChild(scanBtn);

        // "Play PP" button
        auto* playSpr = ButtonSprite::create(
            isRated ? "Play PP" : "Practice",
            62, true, "bigFont.fnt",
            isRated ? "GJ_button_01.png" : "GJ_button_04.png",
            20.f, 0.36f
        );
        auto* playBtn = CCMenuItemSpriteExtra::create(
            playSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPPlay)
        );
        playBtn->setID("gdpp-play-btn"_spr);
        playBtn->setPosition({0.f, -18.f});
        menu->addChild(playBtn);

        // "Ranks" button
        auto* ranksSpr = ButtonSprite::create("Ranks", 62, true, "bigFont.fnt", "GJ_button_04.png", 20.f, 0.38f);
        auto* ranksBtn = CCMenuItemSpriteExtra::create(
            ranksSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPRanks)
        );
        ranksBtn->setID("gdpp-ranks-btn"_spr);
        ranksBtn->setPosition({0.f, -43.f});
        menu->addChild(ranksBtn);

        this->addChild(menu, 20);
        m_fields->m_gdppMenu = menu;

        // Immediately hydrate from in-memory session cache if already scanned with current schema.
        if (auto cached = gdpp::core::SessionManager::get().getCachedProfile(
                level->m_levelID.value(), level->m_levelVersion);
            cached.has_value() && cached->schemaVersion >= gdpp::core::PROFILE_SCHEMA_VERSION) {
            this->applyProfileToUI(*cached);
        } else {
            this->fetchRemoteProfileIfNeeded();
        }

        return true;
    }

    void levelDownloadFinished(GJGameLevel* level) {
        LevelInfoLayer::levelDownloadFinished(level);
        this->fetchRemoteProfileIfNeeded();
    }

    void fetchRemoteProfileIfNeeded() {
        if (!m_level || m_fields->m_fetchedRemote) {
            return;
        }
        const int32_t levelId = m_level->m_levelID.value();
        const int32_t levelVersion = m_level->m_levelVersion;
        if (levelId <= 0) {
            return;
        }
        if (auto cached = gdpp::core::SessionManager::get().getCachedProfile(levelId, levelVersion);
            cached.has_value() && cached->schemaVersion >= gdpp::core::PROFILE_SCHEMA_VERSION) {
            return;
        }
        if (!gdpp::net::SupabaseClient::isConfigured()) {
            return;
        }

        m_fields->m_fetchedRemote = true;
        const int32_t starsCount = m_level->m_stars.value();
        WeakRef<GDPPLevelInfoLayer> selfRef = this;
        gdpp::net::SupabaseClient::fetchLevelProfile(
            levelId,
            levelVersion,
            [selfRef, starsCount](Result<std::optional<gdpp::core::LevelDifficultyProfile>> res) {
                if (!res) return;
                auto opt = std::move(res).unwrap();
                if (!opt.has_value()) return;
                // Ignore stale schema v1 over-inflated profiles so levels rescan with v2 balance.
                if (opt->schemaVersion < gdpp::core::PROFILE_SCHEMA_VERSION) return;
                if (opt->starsCount <= 0 && starsCount > 0) {
                    opt->starsCount = starsCount;
                }
                gdpp::core::SessionManager::get().cacheProfile(*opt);
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->applyProfileToUI(*opt);
                }
            }
        );
    }

    void onBack(CCObject* sender) {
        if (m_fields->m_cancelFlag) {
            m_fields->m_cancelFlag->store(true, std::memory_order_relaxed);
        }
        if (m_fields->m_pendingScanId != 0) {
            gdpp::ui::MainThreadRegistry<ScanTaskResult>::get().cancelTask(m_fields->m_pendingScanId);
            m_fields->m_pendingScanId = 0;
        }
        LevelInfoLayer::onBack(sender);
    }

    void onGDPPWatchBot(std::vector<gdpp::core::TickInput> inputs) {
        if (!m_level) {
            return;
        }
        if (inputs.empty()) {
            FLAlertLayer::create(
                "Watch Bot",
                "No scanned click inputs are available yet. Click <cy>Scan</c>, <cr>Record Bot</c>, or <cj>Load Replay</c> first.",
                "OK"
            )->show();
            return;
        }
        gdpp::core::SessionManager::get().armForAutoplay(
            m_level->m_levelID.value(),
            m_level->m_levelVersion,
            m_level->m_levelName,
            std::move(inputs)
        );
        this->onPlay(nullptr);
    }

    void onGDPPRecordBot() {
        if (!m_level) {
            return;
        }
        gdpp::core::SessionManager::get().armForRecordBot(
            m_level->m_levelID.value(),
            m_level->m_levelVersion,
            m_level->m_levelName,
            m_level->m_stars.value()
        );
        this->onPlay(nullptr);
    }

    void onGDPPOpenAnalysis(CCObject* /*sender*/) {
        if (!m_level) {
            return;
        }
        auto cached = gdpp::core::SessionManager::get().getCachedProfile(
            m_level->m_levelID.value(), m_level->m_levelVersion
        );
        WeakRef<GDPPLevelInfoLayer> selfRef = this;

        auto* popup = gdpp::ui::LevelAnalysisPopup::create(
            m_level,
            std::move(cached),
            [selfRef]() {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPScan(nullptr);
                }
            },
            [selfRef](gdpp::core::LevelDifficultyProfile const& updated) {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->applyProfileToUI(updated);
                }
            },
            [selfRef]() {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPPlay(nullptr);
                }
            },
            [selfRef](std::vector<gdpp::core::TickInput> inputs) {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPWatchBot(std::move(inputs));
                }
            },
            [selfRef]() {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPRecordBot();
                }
            }
        );
        m_fields->m_openPopup = popup;
        popup->show();
    }

    void onGDPPScan(CCObject* /*sender*/) {
        if (!m_level || m_fields->m_scanning) {
            return;
        }

        std::string rawLevelString = m_level->m_levelString;
        if (rawLevelString.empty()) {
            FLAlertLayer::create(
                "GD-PP Scanner",
                "Level data is not downloaded yet. Please download the level first.",
                "OK"
            )->show();
            return;
        }

        // Support both gzip/base64-compressed and raw uncompressed GD level strings.
        std::string decompressed;
        if (rawLevelString.rfind("kS", 0) == 0 ||
            rawLevelString.rfind("kA", 0) == 0 ||
            rawLevelString.find(';') != std::string::npos) {
            decompressed = rawLevelString;
        } else {
            decompressed = cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
        }
        if (decompressed.empty()) {
            FLAlertLayer::create(
                "GD-PP Scanner",
                "<cr>Failed to decompress level data.</c>",
                "OK"
            )->show();
            return;
        }

        gdpp::core::SolverConfig solverCfg;
        solverCfg.human.maxSustainedCps = static_cast<float>(Mod::get()->getSettingValue<double>("max-sustained-cps"));
        solverCfg.human.maxBurstCps = static_cast<float>(Mod::get()->getSettingValue<double>("max-burst-cps"));

        auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
        m_fields->m_cancelFlag = cancelFlag;
        m_fields->m_scanning = true;

        if (m_fields->m_ratingBadge) {
            m_fields->m_ratingBadge->setString("Scanning...");
            m_fields->m_ratingBadge->setColor({220, 220, 235});
        }

        const int32_t levelId = m_level->m_levelID.value();
        const int32_t levelVersion = m_level->m_levelVersion;
        const int32_t starsCount = m_level->m_stars.value();
        std::string levelName = m_level->m_levelName;
        WeakRef<GDPPLevelInfoLayer> selfRef = this;

        // Register main-thread-only callback so the worker thread NEVER touches WeakRef/CCNode!
        const uint64_t reqId = gdpp::ui::MainThreadRegistry<ScanTaskResult>::get().registerTask(
            [selfRef](ScanTaskResult res) mutable {
                if (!res.ok) {
                    if (auto self = selfRef.lock(); self && self->getParent()) {
                        self->m_fields->m_scanning = false;
                        self->m_fields->m_pendingScanId = 0;
                        if (self->m_fields->m_ratingBadge) {
                            self->m_fields->m_ratingBadge->setString("-- * | Err");
                        }
                        FLAlertLayer::create("GD-PP Scan Failed", res.error, "OK")->show();
                    }
                    return;
                }

                gdpp::core::SessionManager::get().cacheProfile(res.profile);
                if (gdpp::net::SupabaseClient::isConfigured() && res.profile.levelId > 0) {
                    gdpp::net::SupabaseClient::uploadLevelProfile(res.profile, res.levelName);
                }
                auto self = selfRef.lock();
                if (!self || !self->getParent()) {
                    return;
                }
                self->m_fields->m_scanning = false;
                self->m_fields->m_pendingScanId = 0;
                self->applyProfileToUI(res.profile);

                if (!self->m_fields->m_openPopup.lock()) {
                    self->onGDPPOpenAnalysis(nullptr);
                }
            }
        );
        m_fields->m_pendingScanId = reqId;

        std::thread([reqId, cancelFlag, decompressed = std::move(decompressed),
                     solverCfg, levelId, levelVersion, starsCount,
                     levelName = std::move(levelName)]() mutable {
            gdpp::core::LevelData levelData;
            auto parseRes = levelData.parseDecompressed(decompressed);

            if (!parseRes.ok) {
                ScanTaskResult out;
                out.ok = false;
                out.error = parseRes.error;
                gdpp::ui::MainThreadRegistry<ScanTaskResult>::get().dispatch(reqId, cancelFlag, std::move(out));
                return;
            }

            gdpp::core::BeamSearchSolver solver(solverCfg);
            auto pathRes = solver.computePath(levelData, nullptr, cancelFlag.get());
            if (pathRes.cancelled || cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }

            gdpp::core::WindowAnalyzer analyzer;
            auto winRes = analyzer.analyze(levelData, pathRes.inputs, nullptr, cancelFlag.get());
            if (winRes.cancelled || cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }

            std::string confidence = pathRes.confidence;
            if (!pathRes.solved || winRes.actions.size() < 4) {
                const bool hadExact = !winRes.actions.empty();
                const float splitX = hadExact
                    ? (pathRes.progressReached * levelData.levelEndX)
                    : 0.f;
                auto fallbackRes = analyzer.analyzeGeometricFallback(levelData, splitX);
                if (!fallbackRes.actions.empty()) {
                    winRes = hadExact
                        ? gdpp::core::WindowAnalyzer::mergeHybridAnalysis(
                            std::move(winRes), std::move(fallbackRes), splitX
                          )
                        : std::move(fallbackRes);
                    confidence = hadExact ? "hybrid" : "estimated";
                }
            }

            gdpp::core::StrainEngine strain;
            gdpp::core::StrainProfileMeta meta{
                .levelId = levelId,
                .levelVersion = levelVersion,
                .starsCount = starsCount,
                .levelLengthX = levelData.levelEndX,
                .usedMacroFallback = pathRes.usedMacroFallback,
                .inhumanFlag = pathRes.inhumanFlag,
                .solverConfidence = confidence,
                .sourceInputs = std::move(pathRes.inputs)
            };
            ScanTaskResult out;
            out.ok = true;
            out.levelName = std::move(levelName);
            out.profile = strain.computeProfile(std::move(winRes.actions), meta);
            gdpp::ui::MainThreadRegistry<ScanTaskResult>::get().dispatch(reqId, cancelFlag, std::move(out));
        }).detach();
    }

    void onGDPPPlay(CCObject* sender) {
        if (!m_level) {
            return;
        }

        const int32_t levelId = m_level->m_levelID.value();
        const int32_t levelVersion = m_level->m_levelVersion;
        if (!gdpp::core::SessionManager::get().getCachedProfile(levelId, levelVersion).has_value()) {
            FLAlertLayer::create(
                "GD-PP Not Scanned",
                "This level has no difficulty profile yet.\n\n"
                "Click <cy>Scan</c> (or open the graph to <cj>Load Replay</c>) before launching <cg>Play PP</c>.",
                "OK"
            )->show();
            return;
        }

        gdpp::core::SessionManager::get().armForLevel(
            levelId,
            levelVersion,
            m_level->m_levelName,
            m_level->m_stars.value()
        );
        this->onPlay(sender);
    }

    void onGDPPRanks(CCObject* /*sender*/) {
        if (!m_level) {
            gdpp::ui::LeaderboardPopup::createGlobal()->show();
            return;
        }
        gdpp::ui::LeaderboardPopup::createForLevel(
            m_level->m_levelID.value(),
            m_level->m_levelName
        )->show();
    }
};
