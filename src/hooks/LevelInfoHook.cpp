#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/WindowAnalyzer.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/loader/Loader.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>

#include <atomic>
#include <memory>
#include <string>
#include <thread>

using namespace geode::prelude;

class $modify(GDPPLevelInfoLayer, LevelInfoLayer) {
    struct Fields {
        cocos2d::CCLabelBMFont* m_ratingBadge = nullptr;
        cocos2d::CCMenu* m_gdppMenu = nullptr;
        std::shared_ptr<std::atomic<bool>> m_cancelFlag;
        bool m_scanning = false;
    };

    ~GDPPLevelInfoLayer() {
        if (m_fields->m_cancelFlag) {
            m_fields->m_cancelFlag->store(true, std::memory_order_relaxed);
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

        auto* menu = CCMenu::create();
        menu->setID("gdpp-menu"_spr);
        menu->setPosition({winSize.width - 68.f, winSize.height - 92.f});
        menu->setContentSize({120.f, 120.f});

        // Placeholder Star Rating badge (auto-populated from Supabase in Phase 5)
        auto* badge = CCLabelBMFont::create("-- * | Unscanned", "goldFont.fnt");
        badge->setID("gdpp-star-badge"_spr);
        badge->setScale(0.42f);
        badge->setPosition({0.f, 44.f});
        menu->addChild(badge);
        m_fields->m_ratingBadge = badge;

        // "Scan" button — runs async LevelData -> BeamSearchSolver -> WindowAnalyzer pipeline
        auto* scanSpr = ButtonSprite::create("Scan", 68, true, "bigFont.fnt", "GJ_button_05.png", 24.f, 0.5f);
        auto* scanBtn = CCMenuItemSpriteExtra::create(
            scanSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPScan)
        );
        scanBtn->setID("gdpp-scan-btn"_spr);
        scanBtn->setPosition({0.f, 20.f});
        menu->addChild(scanBtn);

        // "Play PP" button (arms hardened Safe-Noclip PP Mode and launches the level)
        auto* playSpr = ButtonSprite::create("Play PP", 68, true, "bigFont.fnt", "GJ_button_01.png", 24.f, 0.5f);
        auto* playBtn = CCMenuItemSpriteExtra::create(
            playSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPPlay)
        );
        playBtn->setID("gdpp-play-btn"_spr);
        playBtn->setPosition({0.f, -8.f});
        menu->addChild(playBtn);

        // "Ranks" button (opens Global Leaderboard & Profile popup in Phase 5)
        auto* ranksSpr = ButtonSprite::create("Ranks", 68, true, "bigFont.fnt", "GJ_button_04.png", 24.f, 0.5f);
        auto* ranksBtn = CCMenuItemSpriteExtra::create(
            ranksSpr,
            this,
            menu_selector(GDPPLevelInfoLayer::onGDPPRanks)
        );
        ranksBtn->setID("gdpp-ranks-btn"_spr);
        ranksBtn->setPosition({0.f, -36.f});
        menu->addChild(ranksBtn);

        this->addChild(menu, 20);
        m_fields->m_gdppMenu = menu;

        return true;
    }

    void onBack(CCObject* sender) {
        if (m_fields->m_cancelFlag) {
            m_fields->m_cancelFlag->store(true, std::memory_order_relaxed);
        }
        LevelInfoLayer::onBack(sender);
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

        // Decompress on main thread via Cocos ZipUtils so Windows builds work even without system zlib.
        std::string decompressed = cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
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
        }

        const int32_t levelId = m_level->m_levelID.value();
        WeakRef<GDPPLevelInfoLayer> selfRef = this;

        std::thread([selfRef, cancelFlag, decompressed = std::move(decompressed), solverCfg, levelId]() mutable {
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

            Loader::get()->queueInMainThread([selfRef, levelId, objCount = levelData.objects.size(),
                                              complexCount = levelData.complexTriggerCount,
                                              pathRes = std::move(pathRes), winRes = std::move(winRes)]() {
                auto self = selfRef.lock();
                if (!self) {
                    return;
                }
                self->m_fields->m_scanning = false;

                if (self->m_fields->m_ratingBadge) {
                    std::string label = pathRes.solved
                        ? fmt::format("{}t min | {:.0f} CPS", winRes.tightestWindowTicks, winRes.peakCps)
                        : fmt::format("Part {:.0f}%", pathRes.progressReached * 100.f);
                    self->m_fields->m_ratingBadge->setString(label.c_str());
                }

                std::string body = fmt::format(
                    "Level <cy>{}</c>\n"
                    "Status: {}\n"
                    "Objects Parsed: {} (2.2 complex triggers: {})\n"
                    "Actions Analyzed: {}\n"
                    "Tightest Window: <cj>{} ticks ({:.1f} ms)</c>\n"
                    "Peak Local CPS: {:.1f}\n"
                    "Human Constraint: {}\n"
                    "Confidence: {}",
                    levelId,
                    pathRes.solved ? "<cg>SOLVED</c>" : fmt::format("<co>PARTIAL ({:.0f}%)</c>", pathRes.progressReached * 100.f),
                    objCount,
                    complexCount,
                    winRes.actions.size(),
                    winRes.tightestWindowTicks,
                    static_cast<float>(winRes.tightestWindowTicks) * (1000.f / 240.f),
                    winRes.peakCps,
                    pathRes.inhumanFlag ? "<cr>INHUMAN REQUIRED</c>" : "<cg>HUMAN-VIABLE</c>",
                    pathRes.confidence
                );
                FLAlertLayer::create("GD-PP Phase 2 Scan Report", body, "OK")->show();
            });
        }).detach();
    }

    void onGDPPPlay(CCObject* sender) {
        if (!m_level) {
            return;
        }

        gdpp::core::SessionManager::get().armForLevel(
            m_level->m_levelID.value(),
            m_level->m_levelVersion,
            m_level->m_levelName
        );
        this->onPlay(sender);
    }

    void onGDPPRanks(CCObject* /*sender*/) {
        FLAlertLayer::create(
            "GD-PP Rankings",
            "Global Top Players Leaderboard, Argon v2 verified profiles, "
            "and Top PP Plays will be connected in <cg>Phase 5</c>.",
            "OK"
        )->show();
    }
};
