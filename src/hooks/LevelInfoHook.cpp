#include "core/SessionManager.hpp"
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
#include <string>
#include <vector>

using namespace geode::prelude;

class $modify(GDPPLevelInfoLayer, LevelInfoLayer) {
    struct Fields {
        cocos2d::CCLabelBMFont* m_ratingBadge = nullptr;
        gdpp::ui::DifficultyGraphNode* m_miniGraph = nullptr;
        cocos2d::CCMenu* m_gdppMenu = nullptr;
        WeakRef<gdpp::ui::LevelAnalysisPopup> m_openPopup;
        bool m_fetchedRemote = false;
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

        // Place GD-PP cleanly on the FAR-LEFT margin, clear of difficulty face & RobTop buttons.
        const float panelScale = (winSize.width < 520.f) ? 0.74f : 0.80f;
        const float panelX = 40.f;
        const float panelY = std::clamp(winSize.height - 116.f, 194.f, winSize.height - 102.f);

        auto* menu = CCMenu::create();
        menu->setID("gdpp-menu"_spr);
        menu->setPosition({panelX, panelY});
        menu->setScale(panelScale);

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

        auto* scanSpr = ButtonSprite::create("Scan", 62, true, "bigFont.fnt", "GJ_button_05.png", 20.f, 0.40f);
        auto* scanBtn = CCMenuItemSpriteExtra::create(
            scanSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPScan)
        );
        scanBtn->setID("gdpp-scan-btn"_spr);
        scanBtn->setPosition({0.f, 7.f});
        menu->addChild(scanBtn);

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

        if (auto cached = gdpp::core::SessionManager::get().getCachedProfile(
                level->m_levelID.value(), level->m_levelVersion);
            cached.has_value() && cached->schemaVersion >= gdpp::core::PROFILE_SCHEMA_VERSION) {
            this->applyProfileToUI(*cached);
        } else {
            this->fetchRemoteProfileIfNeeded();
        }

        // If returning from an In-Engine Scan / Auto-Fix / Recalc, reopen Analysis or Visual Editor!
        if (auto post = gdpp::core::SessionManager::get().consumePendingPostScanAction(level->m_levelID.value());
            post.has_value()) {
            const bool openEditor = post->openEditor;
            WeakRef<GDPPLevelInfoLayer> selfRef = this;
            Loader::get()->queueInMainThread([selfRef, openEditor]() {
                auto self = selfRef.lock();
                if (!self || !self->getParent()) return;
                self->onGDPPOpenAnalysis(nullptr);
                if (openEditor) {
                    if (auto popup = self->m_fields->m_openPopup.lock()) {
                        popup->openVisualEditor();
                    }
                }
            });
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

    void onGDPPWatchBot(std::vector<gdpp::core::TickInput> inputs, uint32_t startFromTick = 0u) {
        if (!m_level) {
            return;
        }
        if (inputs.empty()) {
            FLAlertLayer::create(
                "Watch Autoplay",
                "No route is cached yet. Click <cy>Scan</c>, <cr>Record Bot</c>, or <cj>Load Replay</c> first.",
                "OK"
            )->show();
            return;
        }
        gdpp::core::SessionManager::get().armForAutoplay(
            m_level->m_levelID.value(),
            m_level->m_levelVersion,
            m_level->m_levelName,
            std::move(inputs),
            startFromTick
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

    void onGDPPAutoFix(std::vector<gdpp::core::TickInput> prefix, uint32_t startFromTick) {
        if (!m_level) return;
        gdpp::core::InEngineScanRequest req;
        req.levelId = m_level->m_levelID.value();
        req.levelVersion = m_level->m_levelVersion;
        req.levelName = m_level->m_levelName;
        req.starsCount = m_level->m_stars.value();
        req.analyzeOnly = false;
        req.startFromTick = startFromTick;
        req.seedInputs = std::move(prefix);
        req.openEditorOnFinish = true;
        gdpp::core::SessionManager::get().armForInEngineScan(std::move(req));
        this->onPlay(nullptr);
    }

    void onGDPPRecalcInEngine(std::vector<gdpp::core::TickInput> inputs) {
        if (!m_level) return;
        gdpp::core::InEngineScanRequest req;
        req.levelId = m_level->m_levelID.value();
        req.levelVersion = m_level->m_levelVersion;
        req.levelName = m_level->m_levelName;
        req.starsCount = m_level->m_stars.value();
        req.analyzeOnly = true;
        req.startFromTick = 0u;
        req.seedInputs = std::move(inputs);
        req.openEditorOnFinish = true;
        gdpp::core::SessionManager::get().armForInEngineScan(std::move(req));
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
            [selfRef](std::vector<gdpp::core::TickInput> inputs, uint32_t startFromTick) {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPWatchBot(std::move(inputs), startFromTick);
                }
            },
            [selfRef]() {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPRecordBot();
                }
            },
            [selfRef](std::vector<gdpp::core::TickInput> prefix, uint32_t startFromTick) {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPAutoFix(std::move(prefix), startFromTick);
                }
            },
            [selfRef](std::vector<gdpp::core::TickInput> inputs) {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onGDPPRecalcInEngine(std::move(inputs));
                }
            }
        );
        m_fields->m_openPopup = popup;
        popup->show();
    }

    void onGDPPScan(CCObject* /*sender*/) {
        if (!m_level) {
            return;
        }
        if (m_level->m_levelString.empty()) {
            FLAlertLayer::create(
                "GD-PP Scanner",
                "Level data is not downloaded yet. Please download the level first.",
                "OK"
            )->show();
            return;
        }

        // Launch the time-sliced In-Engine Safe-Mode Route Solver directly inside PlayLayer!
        gdpp::core::InEngineScanRequest req;
        req.levelId = m_level->m_levelID.value();
        req.levelVersion = m_level->m_levelVersion;
        req.levelName = m_level->m_levelName;
        req.starsCount = m_level->m_stars.value();
        req.analyzeOnly = false;
        req.startFromTick = 0u;
        req.openEditorOnFinish = false;

        gdpp::core::SessionManager::get().armForInEngineScan(std::move(req));
        this->onPlay(nullptr);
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
