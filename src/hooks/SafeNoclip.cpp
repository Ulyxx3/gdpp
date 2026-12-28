#include "bridge/EclipseBridge.hpp"
#include "core/SessionManager.hpp"
#include "ui/PPHudLayer.hpp"
#include "ui/RunResultsPopup.hpp"

#include <Geode/binding/EndLevelLayer.hpp>
#include <Geode/binding/GameStatsManager.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <algorithm>

using namespace geode::prelude;

namespace {

    constexpr int32_t GDPP_EARLY_HOOK_PRIORITY = -0x400000;
    constexpr float TINT_FADE_DURATION = 0.35f;

    gdpp::core::RunIntegrityStatus evaluateIntegrity(PlayLayer* pl) {
        gdpp::core::RunIntegrityStatus status;
        // Rated-only rule is ALWAYS enforced even when enforce-anticheat is disabled.
        if (!pl || !pl->m_level || pl->m_level->m_stars.value() <= 0) {
            status.addViolation("UnratedLevel");
        }
        if (!Mod::get()->getSettingValue<bool>("enforce-anticheat")) {
            return status;
        }
        auto eclipseStatus = gdpp::bridge::EclipseBridge::checkRunIntegrity();
        for (auto const& v : eclipseStatus.violations) {
            status.addViolation(v);
        }
        if (pl && pl->m_isPracticeMode) {
            status.addViolation("Practice mode active");
        }
        if (pl && pl->m_startPosObject != nullptr) {
            status.addViolation("Started from StartPos");
        }
        return status;
    }

    double computeActualProgress(GJBaseGameLayer* game) {
        if (!game || !game->m_level) {
            return 0.0;
        }
        double percent = 0.0;
        if (game->m_level->m_timestamp > 0) {
            percent = game->m_gameState.m_levelTime * gdpp::core::PHYSICS_TPS
                / static_cast<double>(game->m_level->m_timestamp) * 100.0;
        } else if (game->m_levelLength > 0.f && game->m_player1) {
            percent = static_cast<double>(game->m_player1->getPositionX()) * 100.0
                / static_cast<double>(game->m_levelLength);
        }
        return std::clamp(percent, 0.0, 100.0);
    }

} // namespace

class $modify(GDPPSafeNoclipPlayLayer, PlayLayer) {
    struct Fields {
        std::uint32_t m_frozenJumps = 0;
        std::uint32_t m_frozenAttempts = 0;
        bool m_originalTestMode = false;
        cocos2d::CCLayerColor* m_noclipTint = nullptr;
        gdpp::ui::PPHudLayer* m_hud = nullptr;
        float m_tintTimer = 0.f;
        bool m_tintActive = false;
    };

    static void onModify(auto& self) {
        // Run before Eclipse's SAFE_HOOK_PRIORITY (0x500000) so GD-PP records collisions first.
        (void) self.setHookPriority("PlayLayer::destroyPlayer", GDPP_EARLY_HOOK_PRIORITY);
    }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        auto* gsm = GameStatsManager::sharedState();
        if (gsm) {
            m_fields->m_frozenJumps = gsm->getStat("1");
            m_fields->m_frozenAttempts = gsm->getStat("2");
        }

        if (!PlayLayer::init(level, dontCreateObjects)) {
            return false;
        }

        if (!level) {
            return true;
        }

        auto& session = gdpp::core::SessionManager::get();
        int32_t levelId = level->m_levelID.value();
        if (!session.isArmedForLevel(levelId)) {
            return true;
        }

        m_fields->m_originalTestMode = this->m_isTestMode;
        this->m_isTestMode = true;

        gdpp::bridge::EclipseBridge::beginPPRunSync();

        session.beginSession(levelId, level->m_levelVersion, std::nullopt, level->m_stars.value());
        session.resetAttempt(evaluateIntegrity(this));

        if (Mod::get()->getSettingValue<bool>("noclip-tint") && m_uiLayer) {
            auto* tint = cocos2d::CCLayerColor::create(cocos2d::ccColor4B{255, 40, 40, 0});
            tint->setZOrder(950);
            tint->setID("gdpp-noclip-tint"_spr);
            m_uiLayer->addChild(tint);
            m_fields->m_noclipTint = tint;
        }

        if (Mod::get()->getSettingValue<bool>("show-hud") && m_uiLayer) {
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            float hudScale = std::clamp(
                static_cast<float>(Mod::get()->getSettingValue<double>("hud-scale")),
                0.5f,
                1.5f
            );
            auto* hud = gdpp::ui::PPHudLayer::create(session.activeProfile());
            hud->setID("gdpp-pp-hud"_spr);
            hud->setScale(hudScale);
            hud->setPosition({10.f, winSize.height - 28.f});
            m_uiLayer->addChild(hud, 960);
            m_fields->m_hud = hud;
        }

        log::info("GD-PP Safe-Noclip active for level {} (v{})", levelId, level->m_levelVersion);
        return true;
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) override {
        if (object == m_anticheatSpike) {
            return PlayLayer::destroyPlayer(player, object);
        }

        auto& session = gdpp::core::SessionManager::get();
        if (!session.isActive()) {
            return PlayLayer::destroyPlayer(player, object);
        }

        // Enforce strict Safe Mode on every collision in both PP Mode and Autoplay.
        this->m_isTestMode = true;
        if (auto* gsm = GameStatsManager::sharedState()) {
            gsm->setStat("1", m_fields->m_frozenJumps);
            gsm->setStat("2", m_fields->m_frozenAttempts);
        }

        // During Autoplay ("Watch Bot"), let GD handle the real death so the player can
        // visually verify whether the scanned/edited replay genuinely clears the level.
        if (session.isAutoplay()) {
            return PlayLayer::destroyPlayer(player, object);
        }

        if (player == m_player1 || player == m_player2) {
            int32_t objId = object ? static_cast<int32_t>(object->m_objectID) : -1;
            uintptr_t obstacleKey = reinterpret_cast<uintptr_t>(object);
            float px = player ? player->getPositionX() : 0.f;
            session.onNoclipCollision(px, m_gameState.m_currentProgress, objId, obstacleKey);

            if (m_fields->m_noclipTint) {
                m_fields->m_tintTimer = 0.f;
                m_fields->m_tintActive = true;
            }
            return;
        }

        PlayLayer::destroyPlayer(player, object);
    }

    void postUpdate(float dt) override {
        auto& session = gdpp::core::SessionManager::get();
        if (session.isActive()) {
            this->m_isTestMode = true;

            if (m_fields->m_tintActive && m_fields->m_noclipTint) {
                m_fields->m_tintTimer += dt;
                float progress = m_fields->m_tintTimer / TINT_FADE_DURATION;
                if (progress >= 1.f) {
                    m_fields->m_noclipTint->setOpacity(0);
                    m_fields->m_tintActive = false;
                } else {
                    float maxPct = std::clamp(
                        static_cast<float>(Mod::get()->getSettingValue<double>("noclip-tint-opacity")),
                        0.f,
                        100.f
                    );
                    float maxAlpha = 255.f * (maxPct / 100.f);
                    m_fields->m_noclipTint->setOpacity(static_cast<GLubyte>(maxAlpha * (1.f - progress)));
                }
            }

            if (m_fields->m_hud) {
                m_fields->m_hud->updateFromSession(dt);
            }
        }

        PlayLayer::postUpdate(dt);
    }

    void resetLevel() override {
        auto& session = gdpp::core::SessionManager::get();
        if (session.isActive() && m_level && m_level->m_attempts > 0) {
            m_level->m_attempts = m_level->m_attempts - 1;
        }

        PlayLayer::resetLevel();

        if (!session.isActive()) {
            return;
        }

        this->m_isTestMode = true;
        if (auto* gsm = GameStatsManager::sharedState()) {
            gsm->setStat("1", m_fields->m_frozenJumps);
            gsm->setStat("2", m_fields->m_frozenAttempts);
        }

        m_fields->m_tintTimer = 0.f;
        m_fields->m_tintActive = false;
        if (m_fields->m_noclipTint) {
            m_fields->m_noclipTint->setOpacity(0);
        }

        session.resetAttempt(evaluateIntegrity(this));
        if (m_fields->m_hud) {
            m_fields->m_hud->resetDisplay();
        }
    }

    void levelComplete() {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isActive()) {
            return PlayLayer::levelComplete();
        }

        // Strict Safe Mode: keep m_isTestMode true so GD awards zero stars/orbs/submissions.
        this->m_isTestMode = true;
        auto snapshot = session.completeRun();
        auto profileSnapshot = session.activeProfile();
        std::string levelName = session.levelName();

        if (auto* gsm = GameStatsManager::sharedState()) {
            gsm->setStat("1", m_fields->m_frozenJumps);
            gsm->setStat("2", m_fields->m_frozenAttempts);
        }

        PlayLayer::levelComplete();
        this->m_isTestMode = true;

        // Replace RobTop's EndLevelLayer with the GD-PP Run Results popup.
        if (auto* endLayer = this->getChildByType<EndLevelLayer>(0)) {
            endLayer->removeFromParent();
        }

        WeakRef<GDPPSafeNoclipPlayLayer> selfRef = this;
        auto* popup = gdpp::ui::RunResultsPopup::create(
            std::move(snapshot),
            std::move(profileSnapshot),
            std::move(levelName),
            [selfRef]() {
                if (auto self = selfRef.lock()) {
                    self->resetLevelFromStart();
                }
            },
            [selfRef]() {
                if (auto self = selfRef.lock()) {
                    self->onQuit();
                }
            }
        );
        popup->show();
    }

    void onQuit() {
        auto& session = gdpp::core::SessionManager::get();
        if (session.isActive()) {
            this->m_isTestMode = m_fields->m_originalTestMode;
            gdpp::bridge::EclipseBridge::endPPRunSync();
            session.endSession();
        }
        PlayLayer::onQuit();
    }
};

class $modify(GDPPSafeNoclipBGL, GJBaseGameLayer) {
    void simulateAutoplayClick(PlayerButton button, bool down, bool player2) {
        if (!m_player1 || !m_player2 || !m_levelSettings) {
            return;
        }
        auto performButton = down ? &PlayerObject::pushButton : &PlayerObject::releaseButton;
        bool swapControls = GameManager::sharedState()
            ? GameManager::sharedState()->getGameVariable("0010")
            : false;
        if (swapControls) {
            player2 = !player2;
        }

        if (m_levelSettings->m_twoPlayerMode) {
            PlayerObject* target = player2 ? m_player2 : m_player1;
            (target->*performButton)(button);
        } else {
            (m_player1->*performButton)(button);
            if (m_gameState.m_isDualMode) {
                (m_player2->*performButton)(button);
            }
        }

        if (m_effectManager) {
            m_effectManager->playerButton(down, !player2);
        }

        if (down) {
            m_clicks++;
            if (button == PlayerButton::Jump) {
                m_jumping = true;
            }
        }
    }

    void processAutoplay() {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isAutoplay()) {
            return;
        }
        auto* pl = typeinfo_cast<PlayLayer*>(this);
        if (!pl || pl->m_hasCompletedLevel || pl->m_levelEndAnimationStarted) {
            return;
        }
        auto due = session.pollAutoplayInputs(m_gameState.m_currentProgress);
        for (auto const& inp : due) {
            #ifdef GEODE_IS_MOBILE
            m_allowedButtons.clear();
            #endif
            this->simulateAutoplayClick(PlayerButton::Jump, inp.isPress, inp.isPlayer2);
        }
    }

    void tickGDPP() {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isActive()) {
            return;
        }

        auto* pl = typeinfo_cast<PlayLayer*>(this);
        if (!pl || pl->m_hasCompletedLevel || pl->m_levelEndAnimationStarted) {
            return;
        }

        if (!session.isAutoplay() &&
            Mod::get()->getSettingValue<bool>("enforce-anticheat") &&
            pl->m_isPracticeMode && session.state().integrity.isRanked) {
            session.markUnranked("Practice mode active");
        }

        float px = m_player1 ? m_player1->getPositionX() : 0.f;
        if (m_gameState.m_isDualMode && m_player2) {
            px = std::max(px, m_player2->getPositionX());
        }
        float progressPct = static_cast<float>(computeActualProgress(this));
        session.onPhysicsTick(px, progressPct, m_gameState.m_currentProgress);
    }

    void handleButton(bool down, int button, bool player1) {
        if (gdpp::core::SessionManager::get().isAutoplay()) {
            return;
        }
        GJBaseGameLayer::handleButton(down, button, player1);
    }

    void processQueuedButtons(float dt, bool clearInputQueue) {
        GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
        this->processAutoplay();
#ifdef GEODE_IS_MACOS
        this->tickGDPP();
#endif
    }

#ifndef GEODE_IS_MACOS
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        this->processAutoplay();
        this->tickGDPP();
    }
#endif
};

class $modify(GDPPSafeNoclipLevel, GJGameLevel) {
    void savePercentage(int percent, bool isPracticeMode, int clicks, int attempts, bool isChkValid) {
        if (gdpp::core::SessionManager::get().isSafeModeEnforced()) {
            return;
        }
        GJGameLevel::savePercentage(percent, isPracticeMode, clicks, attempts, isChkValid);
    }
};

class $modify(GDPPSafeNoclipPlayer, PlayerObject) {
    void incrementJumps() {
        if (gdpp::core::SessionManager::get().isSafeModeEnforced()) {
            return;
        }
        PlayerObject::incrementJumps();
    }
};
