#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"
#include "net/SupabaseClient.hpp"
#include "ui/DifficultyGraphNode.hpp"
#include "ui/LeaderboardPopup.hpp"
#include "ui/LevelAnalysisPopup.hpp"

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

class $modify(GDPPLevelInfoLayer, LevelInfoLayer) {
    struct Fields {
        cocos2d::CCLabelBMFont* m_ratingBadge = nullptr;
        gdpp::ui::DifficultyGraphNode* m_miniGraph = nullptr;
        cocos2d::CCMenu* m_gdppMenu = nullptr;
        WeakRef<gdpp::ui::LevelAnalysisPopup> m_openPopup;
        std::shared_ptr<std::atomic<bool>> m_cancelFlag;
        bool m_scanning = false;
        bool m_fetchedRemote = false;
    };

    ~GDPPLevelInfoLayer() {
        if (m_fields->m_cancelFlag) {
            m_fields->m_cancelFlag->store(true, std::memory_order_relaxed);
        }
    }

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

        // Place GD-PP cleanly on the LEFT margin, clear of Back button, left-side-menu,
        // difficulty face, progress bars, and right-side RobTop action buttons.
        auto* leftMenu = this->getChildByID("left-side-menu");
        const bool hasLeftMenu = leftMenu && leftMenu->getChildrenCount() > 0;
        const float panelScale = (hasLeftMenu || winSize.width < 520.f) ? 0.82f : 0.92f;
        const float panelX = hasLeftMenu ? 84.f : 56.f;
        const float panelY = std::clamp(winSize.height * 0.5f - 2.f, 118.f, winSize.height - 102.f);

        auto* menu = CCMenu::create();
        menu->setID("gdpp-menu"_spr);
        menu->setPosition({panelX, panelY});
        menu->setScale(panelScale);

        // Translucent card backdrop inside the panel
        auto* card = CCDrawNode::create();
        card->m_bUseArea = false;
        std::array<CCPoint, 4> rect = {
            CCPoint{-46.f, -58.f},
            CCPoint{-46.f, 66.f},
            CCPoint{46.f, 66.f},
            CCPoint{46.f, -58.f}
        };
        card->drawPolygon(rect.data(), rect.size(), {0.05f, 0.07f, 0.12f, 0.68f}, 0.6f, {0.38f, 0.46f, 0.65f, 0.55f});
        menu->addChild(card, -1);

        // Clickable Star Rating + Max PP badge (opens LevelAnalysisPopup)
        auto* badge = CCLabelBMFont::create(
            isRated ? "-- * | Unscanned" : "Unrated (No PP)",
            "goldFont.fnt"
        );
        badge->setID("gdpp-star-badge"_spr);
        badge->setScale(0.36f);
        auto* badgeBtn = CCMenuItemSpriteExtra::create(
            badge,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPOpenAnalysis)
        );
        badgeBtn->setPosition({0.f, 54.f});
        menu->addChild(badgeBtn);
        m_fields->m_ratingBadge = badge;

        // Clickable compact Difficulty Curve preview (also opens LevelAnalysisPopup)
        auto* miniGraph = gdpp::ui::DifficultyGraphNode::create({82.f, 24.f}, gdpp::ui::GraphStyle::Compact);
        miniGraph->setID("gdpp-mini-graph"_spr);
        auto* graphBtn = CCMenuItemSpriteExtra::create(
            miniGraph,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPOpenAnalysis)
        );
        graphBtn->setPosition({0.f, 32.f});
        menu->addChild(graphBtn);
        m_fields->m_miniGraph = miniGraph;

        // "Scan" button — runs async LevelData -> BeamSearchSolver -> WindowAnalyzer -> StrainEngine
        auto* scanSpr = ButtonSprite::create("Scan", 68, true, "bigFont.fnt", "GJ_button_05.png", 21.f, 0.42f);
        auto* scanBtn = CCMenuItemSpriteExtra::create(
            scanSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPScan)
        );
        scanBtn->setID("gdpp-scan-btn"_spr);
        scanBtn->setPosition({0.f, 5.f});
        menu->addChild(scanBtn);

        // "Play PP" button (arms hardened Safe-Noclip PP Mode and launches the level)
        auto* playSpr = ButtonSprite::create(
            isRated ? "Play PP" : "Practice",
            68, true, "bigFont.fnt",
            isRated ? "GJ_button_01.png" : "GJ_button_04.png",
            21.f, 0.40f
        );
        auto* playBtn = CCMenuItemSpriteExtra::create(
            playSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPPlay)
        );
        playBtn->setID("gdpp-play-btn"_spr);
        playBtn->setPosition({0.f, -20.f});
        menu->addChild(playBtn);

        // "Ranks" button (opens Global Leaderboard & Profile popup)
        auto* ranksSpr = ButtonSprite::create("Ranks", 68, true, "bigFont.fnt", "GJ_button_04.png", 21.f, 0.42f);
        auto* ranksBtn = CCMenuItemSpriteExtra::create(
            ranksSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPRanks)
        );
        ranksBtn->setID("gdpp-ranks-btn"_spr);
        ranksBtn->setPosition({0.f, -45.f});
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
                if (auto self = selfRef.lock()) {
                    self->applyProfileToUI(*opt);
                }
            }
        );
    }

    void onBack(CCObject* sender) {
        if (m_fields->m_cancelFlag) {
            m_fields->m_cancelFlag->store(true, std::memory_order_relaxed);
        }
        LevelInfoLayer::onBack(sender);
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
                if (auto self = selfRef.lock()) {
                    self->onGDPPScan(nullptr);
                }
            },
            [selfRef](gdpp::core::LevelDifficultyProfile const& updated) {
                if (auto self = selfRef.lock()) {
                    self->applyProfileToUI(updated);
                }
            },
            [selfRef]() {
                if (auto self = selfRef.lock()) {
                    self->onGDPPPlay(nullptr);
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

        std::thread([selfRef, cancelFlag, decompressed = std::move(decompressed),
                     solverCfg, levelId, levelVersion, starsCount,
                     levelName = std::move(levelName)]() mutable {
            gdpp::core::LevelData levelData;
            auto parseRes = levelData.parseDecompressed(decompressed);

            if (!parseRes.ok) {
                Loader::get()->queueInMainThread([selfRef, err = parseRes.error]() {
                    if (auto self = selfRef.lock()) {
                        self->m_fields->m_scanning = false;
                        if (self->m_fields->m_ratingBadge) {
                            self->m_fields->m_ratingBadge->setString("-- * | Err");
                        }
                        FLAlertLayer::create("GD-PP Scan Failed", err, "OK")->show();
                    }
                });
                return;
            }

            gdpp::core::BeamSearchSolver solver(solverCfg);
            auto pathRes = solver.computePath(levelData, nullptr, cancelFlag.get());
            if (pathRes.cancelled) {
                return;
            }

            gdpp::core::WindowAnalyzer analyzer;
            auto winRes = analyzer.analyze(levelData, pathRes.inputs, nullptr, cancelFlag.get());
            if (winRes.cancelled) {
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
            auto profile = strain.computeProfile(std::move(winRes.actions), meta);

            Loader::get()->queueInMainThread([selfRef, levelName = std::move(levelName), profile = std::move(profile)]() mutable {
                gdpp::core::SessionManager::get().cacheProfile(profile);
                if (gdpp::net::SupabaseClient::isConfigured() && profile.levelId > 0) {
                    gdpp::net::SupabaseClient::uploadLevelProfile(profile, levelName);
                }
                auto self = selfRef.lock();
                if (!self) {
                    return;
                }
                self->m_fields->m_scanning = false;
                self->applyProfileToUI(profile);

                // Open the full interactive analysis popup if not already open.
                if (!self->m_fields->m_openPopup.lock()) {
                    self->onGDPPOpenAnalysis(nullptr);
                }
            });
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
