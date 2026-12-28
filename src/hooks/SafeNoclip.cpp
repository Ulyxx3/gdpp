#include "bridge/EclipseBridge.hpp"
#include "core/LevelData.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"
#include "hooks/BotPracticeFix.hpp"
#include "net/SupabaseClient.hpp"
#include "ui/MainThreadDispatch.hpp"
#include "ui/PPHudLayer.hpp"
#include "ui/RunResultsPopup.hpp"

#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/EndLevelLayer.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/GameStatsManager.hpp>
#include <Geode/loader/Loader.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <thread>
#include <unordered_map>

using namespace geode::prelude;

namespace {

    constexpr int32_t GDPP_EARLY_HOOK_PRIORITY = -0x400000;
    constexpr float TINT_FADE_DURATION = 0.35f;

    struct RecordedAnalyzeResult {
        bool ok = false;
        std::string levelName;
        gdpp::core::LevelDifficultyProfile profile;
    };

    std::string decompressLevelString(std::string const& rawLevelString) {
        if (rawLevelString.rfind("kS", 0) == 0 ||
            rawLevelString.rfind("kA", 0) == 0 ||
            rawLevelString.find(';') != std::string::npos) {
            return rawLevelString;
        }
        return cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
    }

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

    int32_t g_startPosOffset = 0;

} // namespace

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

    void restoreHeldButtons(uint32_t frame) {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isAutoplay()) {
            return;
        }
        if (session.isAutoplayButtonDownAt(frame, false)) {
            this->simulateAutoplayClick(PlayerButton::Jump, true, false);
        }
        if ((m_gameState.m_isDualMode || (m_levelSettings && m_levelSettings->m_twoPlayerMode)) &&
            session.isAutoplayButtonDownAt(frame, true)) {
            this->simulateAutoplayClick(PlayerButton::Jump, true, true);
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
        const uint32_t frame = static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset))
            + gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress);
        auto due = session.pollAutoplayInputs(frame * 2u);
        for (auto const& inp : due) {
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

        if (!session.isAutoplay() && !session.isRecordingBot() &&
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
        auto& session = gdpp::core::SessionManager::get();
        if (session.isAutoplay()) {
            return;
        }

        GJBaseGameLayer::handleButton(down, button, player1);

        if (session.isRecordingBot() && button == 1) {
            const uint32_t frame = static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset))
                + gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress);
            session.recordBotInput(frame, down, !player1);
        }
    }

    // Match eclipse_ulyx Bot: poll autoplay strictly inside processQueuedButtons (never twice!).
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
        this->tickGDPP();
    }
#endif
};

class $modify(GDPPSafeNoclipPlayLayer, PlayLayer) {
    struct Fields {
        std::uint32_t m_frozenJumps = 0;
        std::uint32_t m_frozenAttempts = 0;
        bool m_originalTestMode = false;
        bool m_savedCbfToggle = false;
        bool m_touchedCbfMod = false;
        bool m_originalCbs = false;
        bool m_touchedCbs = false;
        cocos2d::CCLayerColor* m_noclipTint = nullptr;
        gdpp::ui::PPHudLayer* m_hud = nullptr;
        float m_tintTimer = 0.f;
        bool m_tintActive = false;
        std::unordered_map<CheckpointObject*, gdpp::hooks::BotCheckpointData> m_botCheckpoints;
        std::shared_ptr<std::atomic<bool>> m_analyzeCancel;
        uint64_t m_pendingAnalyzeId = 0;

        ~Fields() {
            if (m_analyzeCancel) {
                m_analyzeCancel->store(true, std::memory_order_relaxed);
            }
            if (m_pendingAnalyzeId != 0) {
                gdpp::ui::MainThreadRegistry<RecordedAnalyzeResult>::get().cancelTask(m_pendingAnalyzeId);
                m_pendingAnalyzeId = 0;
            }
        }
    };

    static void onModify(auto& self) {
        // Run before Eclipse's SAFE_HOOK_PRIORITY (0x500000) so GD-PP records collisions first.
        (void) self.setHookPriority("PlayLayer::destroyPlayer", GDPP_EARLY_HOOK_PRIORITY);
    }

    void enforceBotTimingDeterminism() {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isAutoplay() && !session.isRecordingBot()) {
            return;
        }
        if (!m_fields->m_touchedCbs) {
            m_fields->m_originalCbs = this->m_clickBetweenSteps;
            m_fields->m_touchedCbs = true;
        }
        this->m_clickBetweenSteps = false;

        if (!m_fields->m_touchedCbfMod) {
            if (auto* cbfMod = Loader::get()->getLoadedMod("syzzi.click_between_frames")) {
                m_fields->m_savedCbfToggle = cbfMod->getSettingValue<bool>("soft-toggle");
                cbfMod->setSettingValue<bool>("soft-toggle", true);
                m_fields->m_touchedCbfMod = true;
            }
        }
    }

    void restoreBotTimingSettings() {
        if (m_fields->m_touchedCbs) {
            this->m_clickBetweenSteps = m_fields->m_originalCbs;
            m_fields->m_touchedCbs = false;
        }
        if (m_fields->m_touchedCbfMod) {
            if (auto* cbfMod = Loader::get()->getLoadedMod("syzzi.click_between_frames")) {
                cbfMod->setSettingValue<bool>("soft-toggle", m_fields->m_savedCbfToggle);
            }
            m_fields->m_touchedCbfMod = false;
        }
    }

    int32_t calculateStartPosOffset() {
        if (!m_startPosObject || (m_level && m_level->isPlatformer())) {
            return 0;
        }
        float time = this->timeForPos(m_startPosObject->getPosition(), 0, 0, false, 0);
        if (time <= 0.f || !std::isfinite(time)) {
            return 0;
        }
        int32_t offset = static_cast<int32_t>(std::round(static_cast<double>(time) * gdpp::core::PHYSICS_TPS));
        auto& session = gdpp::core::SessionManager::get();
        if (session.isAutoplay() && session.autoplayMaxFrame() > 0 &&
            static_cast<uint32_t>(offset) > session.autoplayMaxFrame()) {
            return 0;
        }
        return std::max<int32_t>(0, offset);
    }

    void analyzeRecordedReplayAsync(std::vector<gdpp::core::TickInput> recorded) {
        if (!m_level || recorded.empty()) {
            return;
        }
        std::string decompressed = decompressLevelString(m_level->m_levelString);
        if (decompressed.empty()) {
            return;
        }
        if (!m_fields->m_analyzeCancel) {
            m_fields->m_analyzeCancel = std::make_shared<std::atomic<bool>>(false);
        }
        if (m_fields->m_pendingAnalyzeId != 0) {
            gdpp::ui::MainThreadRegistry<RecordedAnalyzeResult>::get().cancelTask(m_fields->m_pendingAnalyzeId);
        }

        const int32_t levelId = m_level->m_levelID.value();
        const int32_t levelVersion = m_level->m_levelVersion;
        const int32_t starsCount = m_level->m_stars.value();
        std::string levelName = m_level->m_levelName;
        auto cancelFlag = m_fields->m_analyzeCancel;

        const uint64_t reqId = gdpp::ui::MainThreadRegistry<RecordedAnalyzeResult>::get().registerTask(
            [](RecordedAnalyzeResult res) mutable {
                if (!res.ok) return;
                gdpp::core::SessionManager::get().cacheProfile(res.profile);
                if (gdpp::net::SupabaseClient::isConfigured() && res.profile.levelId > 0) {
                    gdpp::net::SupabaseClient::uploadLevelProfile(res.profile, res.levelName);
                }
            }
        );
        m_fields->m_pendingAnalyzeId = reqId;

        std::thread([reqId, cancelFlag, decompressed = std::move(decompressed),
                     recorded = std::move(recorded), levelId, levelVersion,
                     starsCount, levelName = std::move(levelName)]() mutable {
            gdpp::core::LevelData levelData;
            if (!levelData.parseDecompressed(decompressed).ok) {
                return;
            }
            gdpp::core::WindowAnalyzer analyzer;
            auto winRes = analyzer.analyze(levelData, recorded, nullptr, cancelFlag.get());
            if (winRes.cancelled || cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }
            if (!winRes.baselineSurvived) {
                float splitX = 0.f;
                size_t exactCount = 0;
                for (auto const& a : winRes.actions) {
                    if (a.xPos > 0.f) {
                        splitX = std::max(splitX, a.xPos);
                        ++exactCount;
                    }
                }
                auto fb = analyzer.analyzeEditedInputsFallback(levelData, recorded, exactCount > 0 ? splitX : 0.f);
                if (!fb.actions.empty()) {
                    winRes = (exactCount > 0)
                        ? gdpp::core::WindowAnalyzer::mergeHybridAnalysis(std::move(winRes), std::move(fb), splitX)
                        : std::move(fb);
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
                .solverConfidence = "macro",
                .sourceInputs = std::move(recorded)
            };
            RecordedAnalyzeResult out;
            out.ok = true;
            out.levelName = std::move(levelName);
            out.profile = strain.computeProfile(std::move(winRes.actions), meta);
            gdpp::ui::MainThreadRegistry<RecordedAnalyzeResult>::get().dispatch(reqId, cancelFlag, std::move(out));
        }).detach();
    }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        g_startPosOffset = 0;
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

        if (session.isAutoplay() || session.isRecordingBot()) {
            this->enforceBotTimingDeterminism();
            if (session.isRecordingBot() && !this->m_isPracticeMode) {
                this->togglePracticeMode(true);
            }
        }

        if (!session.isAutoplay() && !session.isRecordingBot() &&
            Mod::get()->getSettingValue<bool>("noclip-tint") && m_uiLayer) {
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

        log::info("GD-PP session active (mode={}) for level {} (v{})",
            static_cast<int>(session.state().mode), levelId, level->m_levelVersion);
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

        // Enforce strict Safe Mode on every collision in PP Mode, Autoplay, and RecordBot.
        this->m_isTestMode = true;
        if (auto* gsm = GameStatsManager::sharedState()) {
            gsm->setStat("1", m_fields->m_frozenJumps);
            gsm->setStat("2", m_fields->m_frozenAttempts);
        }

        // In Autoplay and RecordBot, let GD handle the real death so checkpoints & bot verification work accurately.
        if (session.isAutoplay() || session.isRecordingBot()) {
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

        const bool zeroCheckpoints = m_checkpointArray && m_checkpointArray->count() == 0;
        if (session.isActive() && zeroCheckpoints) {
            m_fields->m_botCheckpoints.clear();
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

        if (session.isAutoplay() || session.isRecordingBot()) {
            this->enforceBotTimingDeterminism();
            if (zeroCheckpoints) {
                g_startPosOffset = this->calculateStartPosOffset();
                if (session.isRecordingBot()) {
                    session.rollbackRecordedInputsAfter(static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset)));
                } else {
                    session.seekAutoplay(static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset)));
                    static_cast<GDPPSafeNoclipBGL*>(static_cast<GJBaseGameLayer*>(this))
                        ->restoreHeldButtons(static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset)));
                }
            }
        } else {
            session.resetAttempt(evaluateIntegrity(this));
        }

        if (m_fields->m_hud) {
            m_fields->m_hud->resetDisplay();
        }
    }

    void resetLevelFromStart() {
        auto& session = gdpp::core::SessionManager::get();
        if (session.isActive()) {
            m_fields->m_botCheckpoints.clear();
        }

        PlayLayer::resetLevelFromStart();

        if (!session.isActive()) {
            return;
        }

        this->m_isTestMode = true;
        if (session.isAutoplay() || session.isRecordingBot()) {
            this->enforceBotTimingDeterminism();
            g_startPosOffset = this->calculateStartPosOffset();
            if (session.isRecordingBot()) {
                session.clearRecordedInputs();
            } else {
                session.seekAutoplay(static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset)));
                static_cast<GDPPSafeNoclipBGL*>(static_cast<GJBaseGameLayer*>(this))
                    ->restoreHeldButtons(static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset)));
            }
        } else {
            session.resetAttempt(evaluateIntegrity(this));
        }
        if (m_fields->m_hud) {
            m_fields->m_hud->resetDisplay();
        }
    }

    CheckpointObject* createCheckpoint() {
        auto* cp = PlayLayer::createCheckpoint();
        auto& session = gdpp::core::SessionManager::get();
        if (cp && (session.isRecordingBot() || session.isAutoplay()) && m_gameState.m_currentProgress > 0) {
            m_fields->m_botCheckpoints[cp] = gdpp::hooks::BotCheckpointData(
                m_player1,
                m_gameState.m_isDualMode ? m_player2 : nullptr,
                this
            );
        }
        return cp;
    }

    void loadFromCheckpoint(CheckpointObject* checkpoint) {
        auto& session = gdpp::core::SessionManager::get();
        if (!checkpoint || (!session.isRecordingBot() && !session.isAutoplay())) {
            PlayLayer::loadFromCheckpoint(checkpoint);
            return;
        }

        const uint32_t cpFrame = static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset))
            + gdpp::core::halfTicksToTicks(checkpoint->m_gameState.m_currentProgress);

        if (session.isRecordingBot()) {
            session.rollbackRecordedInputsAfter(cpFrame);
        }

        PlayLayer::loadFromCheckpoint(checkpoint);

        auto it = m_fields->m_botCheckpoints.find(checkpoint);
        if (it != m_fields->m_botCheckpoints.end()) {
            it->second.apply(m_player1, m_gameState.m_isDualMode ? m_player2 : nullptr, this);
        }

        if (session.isAutoplay()) {
            session.seekAutoplay(cpFrame + 1u);
            static_cast<GDPPSafeNoclipBGL*>(static_cast<GJBaseGameLayer*>(this))->restoreHeldButtons(cpFrame);
        }
    }

    void removeCheckpoint(bool first) {
        CheckpointObject* cp = nullptr;
        if (m_checkpointArray && m_checkpointArray->count() > 0) {
            cp = static_cast<CheckpointObject*>(
                first ? m_checkpointArray->objectAtIndex(0) : m_checkpointArray->lastObject()
            );
        }
        if (cp) {
            m_fields->m_botCheckpoints.erase(cp);
        }
        PlayLayer::removeCheckpoint(first);
    }

    void pauseGame(bool unfocused) {
        PlayLayer::pauseGame(unfocused);
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isRecordingBot()) {
            return;
        }
        bool swapControls = GameManager::sharedState()
            ? GameManager::sharedState()->getGameVariable("0010")
            : false;
        const uint32_t frame = static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset))
            + gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress) + 1u;
        session.recordBotInput(frame, false, swapControls);
    }

    void levelComplete() {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isActive()) {
            return PlayLayer::levelComplete();
        }

        // Strict Safe Mode: keep m_isTestMode true so GD awards zero stars/orbs/submissions.
        this->m_isTestMode = true;
        const bool wasRecordBot = session.isRecordingBot();
        std::vector<gdpp::core::TickInput> recorded;
        if (wasRecordBot) {
            recorded = session.recordedInputs();
            this->analyzeRecordedReplayAsync(recorded);
        }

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
        const int32_t levelId = m_level ? m_level->m_levelID.value() : snapshot.levelId;
        const int32_t levelVersion = m_level ? m_level->m_levelVersion : snapshot.levelVersion;

        auto* popup = gdpp::ui::RunResultsPopup::create(
            std::move(snapshot),
            std::move(profileSnapshot),
            levelName,
            [selfRef]() {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->resetLevelFromStart();
                }
            },
            [selfRef]() {
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onQuit();
                }
            },
            wasRecordBot ? gdpp::ui::RunResultsPopup::ActionCallback([selfRef, levelId, levelVersion, levelName, recorded]() mutable {
                auto self = selfRef.lock();
                if (!self || !self->getParent()) return;
                if (self->m_isPracticeMode) {
                    self->togglePracticeMode(false);
                }
                auto& sess = gdpp::core::SessionManager::get();
                sess.armForAutoplay(levelId, levelVersion, levelName, std::move(recorded));
                sess.beginSession(levelId, levelVersion);
                self->enforceBotTimingDeterminism();
                self->resetLevelFromStart();
            }) : nullptr
        );
        popup->show();
    }

    void onQuit() {
        auto& session = gdpp::core::SessionManager::get();
        if (session.isActive()) {
            this->restoreBotTimingSettings();
            m_fields->m_botCheckpoints.clear();
            this->m_isTestMode = m_fields->m_originalTestMode;
            gdpp::bridge::EclipseBridge::endPPRunSync();
            session.endSession();
        }
        g_startPosOffset = 0;
        PlayLayer::onQuit();
    }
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
