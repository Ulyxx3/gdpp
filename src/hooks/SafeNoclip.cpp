#include "bridge/EclipseBridge.hpp"
#include "core/LevelData.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"
#include "hooks/BotPracticeFix.hpp"
#include "net/SupabaseClient.hpp"
#include "solver/InEngineSolver.hpp"
#include "solver/ScanOverlayLayer.hpp"
#include "ui/MainThreadDispatch.hpp"
#include "ui/PPHudLayer.hpp"
#include "ui/RunResultsPopup.hpp"

#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/EffectGameObject.hpp>
#include <Geode/binding/EndLevelLayer.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/GameStatsManager.hpp>
#include <Geode/loader/Loader.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <unordered_map>

using namespace geode::prelude;

namespace {

    constexpr int32_t GDPP_EARLY_HOOK_PRIORITY = -0x400000;
    constexpr float TINT_FADE_DURATION = 0.35f;
    constexpr float FIXED_STEP_DT = 1.f / static_cast<float>(gdpp::core::PHYSICS_TPS);

    // Active main-thread solver pointer (strictly main-thread only, cleared on onQuit / destructor).
    gdpp::solver::InEngineSolver* g_activeSolver = nullptr;
    bool g_muteScanAudio = false;
    bool g_savedAudioValid = false;
    float g_savedMusicVolume = 1.f;
    bool g_inInnerStep = false;
    int32_t g_startPosOffset = 0;

    void muteAudioForScan() {
        if (g_muteScanAudio) {
            return;
        }
        g_muteScanAudio = true;
        if (auto* fmod = FMODAudioEngine::sharedEngine()) {
            if (!g_savedAudioValid) {
                g_savedMusicVolume = fmod->getBackgroundMusicVolume();
                g_savedAudioValid = true;
            }
            fmod->setBackgroundMusicVolume(0.f);
            fmod->stopAllMusic(true);
            fmod->stopAllEffects();
        }
    }

    void restoreAudioAfterScan() {
        g_muteScanAudio = false;
        if (g_savedAudioValid) {
            if (auto* fmod = FMODAudioEngine::sharedEngine()) {
                fmod->setBackgroundMusicVolume(g_savedMusicVolume);
            }
            g_savedAudioValid = false;
        }
    }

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

    void drawHitboxRect(
        cocos2d::CCDrawNode* node,
        cocos2d::CCRect const& rect,
        cocos2d::ccColor4F const& fill,
        float borderWidth,
        cocos2d::ccColor4F const& border
    ) {
        std::array<cocos2d::CCPoint, 4> verts = {
            cocos2d::CCPoint{rect.getMinX(), rect.getMinY()},
            cocos2d::CCPoint{rect.getMinX(), rect.getMaxY()},
            cocos2d::CCPoint{rect.getMaxX(), rect.getMaxY()},
            cocos2d::CCPoint{rect.getMaxX(), rect.getMinY()}
        };
        node->drawPolygon(verts.data(), verts.size(), fill, borderWidth, border);
    }

    void simulateButtonClick(GJBaseGameLayer* bgl, PlayerButton button, bool down, bool player2) {
        if (!bgl || !bgl->m_player1 || !bgl->m_player2 || !bgl->m_levelSettings) {
            return;
        }
        auto performButton = down ? &PlayerObject::pushButton : &PlayerObject::releaseButton;
        bool swapControls = GameManager::sharedState()
            ? GameManager::sharedState()->getGameVariable("0010")
            : false;
        if (swapControls) {
            player2 = !player2;
        }

        if (bgl->m_levelSettings->m_twoPlayerMode) {
            PlayerObject* target = player2 ? bgl->m_player2 : bgl->m_player1;
            (target->*performButton)(button);
        } else {
            (bgl->m_player1->*performButton)(button);
            if (bgl->m_gameState.m_isDualMode) {
                (bgl->m_player2->*performButton)(button);
            }
        }

        if (bgl->m_effectManager) {
            bgl->m_effectManager->playerButton(down, !player2);
        }

        if (down) {
            bgl->m_clicks++;
            if (button == PlayerButton::Jump) {
                bgl->m_jumping = true;
            }
        }
    }

} // namespace

// Suppress audio effects while scanning or silently fast-forwarding Autoplay "Watch Here".
class $modify(GDPPScanAudioHook, FMODAudioEngine) {
    int playEffect(std::string path, float speed, float p2, float volume) {
        if (g_muteScanAudio) {
            return 0;
        }
        return FMODAudioEngine::playEffect(std::move(path), speed, p2, volume);
    }
};

// Suppress purely cosmetic effects during inner solver ticks OR ghost prediction rollouts.
class $modify(GDPPScanHardStreakHook, HardStreak) {
    void addPoint(cocos2d::CCPoint p0) {
        if (gdpp::solver::InEngineSolver::isStepping() || gdpp::solver::InEngineSolver::isPredicting()) return;
        HardStreak::addPoint(p0);
    }
};

class $modify(GDPPScanGameObjectHook, GameObject) {
    void playShineEffect() {
        if (gdpp::solver::InEngineSolver::isStepping() || gdpp::solver::InEngineSolver::isPredicting()) return;
        GameObject::playShineEffect();
    }
};

// Prevent ghost trajectory predictions from mutating real triggers (matches eclipse_ulyx ShowTrajectory.cpp).
class $modify(GDPPScanEffectObjectHook, EffectGameObject) {
    void triggerObject(GJBaseGameLayer* p0, int p1, std::vector<int> const* p2) override {
        if (gdpp::solver::InEngineSolver::isPredicting()) return;
        EffectGameObject::triggerObject(p0, p1, p2);
    }
};

class $modify(GDPPSafeNoclipBGL, GJBaseGameLayer) {
    void restoreHeldButtons(uint32_t frame) {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isAutoplay()) {
            return;
        }
        if (session.isAutoplayButtonDownAt(frame, false)) {
            simulateButtonClick(this, PlayerButton::Jump, true, false);
        }
        if ((m_gameState.m_isDualMode || (m_levelSettings && m_levelSettings->m_twoPlayerMode)) &&
            session.isAutoplayButtonDownAt(frame, true)) {
            simulateButtonClick(this, PlayerButton::Jump, true, true);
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
            simulateButtonClick(this, PlayerButton::Jump, inp.isPress, inp.isPlayer2);
        }
    }

    void tickGDPP() {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isActive() || session.isInEngineScanning()) {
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

    void update(float dt) override {
        auto& session = gdpp::core::SessionManager::get();
        if (!g_inInnerStep && session.isInEngineScanning() && g_activeSolver && g_activeSolver->isRunning()) {
            auto* pl = typeinfo_cast<PlayLayer*>(this);
            if (pl) {
                // CRITICAL FIX: Wait until GD actually starts the level and advances past tick 0
                // before hijacking update(), so checkpoints & movement are always valid!
                const uint32_t curTick = gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress);
                if (!pl->m_started || pl->m_isPaused || curTick < 1u) {
                    GJBaseGameLayer::update(dt);
                    return;
                }
                g_inInnerStep = true;
                g_activeSolver->stepFrameBudget(
                    pl,
                    [this](float stepDt) { GJBaseGameLayer::update(stepDt); }
                );
                g_inInnerStep = false;
                return;
            }
        }

        // Silent fast-forward for Autoplay "Watch Here" (startFromTick > 0)
        if (!g_inInnerStep && session.isAutoplay()) {
            const uint32_t targetStart = session.autoplayStartTick();
            const uint32_t curFrame = gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress);
            if (targetStart > 0u && curFrame < targetStart) {
                muteAudioForScan();
                g_inInnerStep = true;
                const auto t0 = std::chrono::steady_clock::now();
                while (gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress) < targetStart) {
                    GJBaseGameLayer::update(FIXED_STEP_DT);
                    double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0
                    ).count();
                    if (ms >= 12.0) break;
                }
                g_inInnerStep = false;
                if (gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress) >= targetStart) {
                    restoreAudioAfterScan();
                }
                return;
            }
            if (g_muteScanAudio) {
                restoreAudioAfterScan();
            }
        }

        GJBaseGameLayer::update(dt);
    }

    void handleButton(bool down, int button, bool player1) {
        auto& session = gdpp::core::SessionManager::get();
        if (session.isAutoplay() || session.isInEngineScanning()) {
            return;
        }

        GJBaseGameLayer::handleButton(down, button, player1);

        if (session.isRecordingBot() && button == 1) {
            const uint32_t frame = static_cast<uint32_t>(std::max<int32_t>(0, g_startPosOffset))
                + gdpp::core::halfTicksToTicks(m_gameState.m_currentProgress);
            session.recordBotInput(frame, down, !player1);
        }
    }

    bool canBeActivatedByPlayer(PlayerObject* p0, EffectGameObject* p1) {
        if (gdpp::solver::InEngineSolver::isPredicting()) return false;
        return GJBaseGameLayer::canBeActivatedByPlayer(p0, p1);
    }

    void flipGravity(PlayerObject* p0, bool p1, bool p2) {
        if (gdpp::solver::InEngineSolver::isPredicting()) return;
        GJBaseGameLayer::flipGravity(p0, p1, p2);
    }

    void playerTouchedRing(PlayerObject* player, RingObject* ring) {
        if (gdpp::solver::InEngineSolver::isPredicting()) return;
        GJBaseGameLayer::playerTouchedRing(player, ring);
    }

    // Restrict ghost trajectory collision checks strictly to Solid/Hazard/Slope (never trigger real objects).
    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* vec, int objectsCount, float dt) {
        if (gdpp::solver::InEngineSolver::isPredicting() && vec) {
            std::vector<GameObject*> filtered;
#ifndef GEODE_IS_ANDROID
            filtered.reserve(static_cast<size_t>(std::max(0, objectsCount)));
#endif
            for (int i = 0; i < objectsCount; ++i) {
                GameObject* obj = vec->at(i);
                if (!obj) continue;
                if (obj->m_objectType == GameObjectType::Solid ||
                    obj->m_objectType == GameObjectType::Hazard ||
                    obj->m_objectType == GameObjectType::AnimatedHazard ||
                    obj->m_objectType == GameObjectType::Slope) {
                    filtered.push_back(obj);
                }
            }
            GJBaseGameLayer::collisionCheckObjects(player, &filtered, static_cast<int>(filtered.size()), dt);
            return;
        }
        GJBaseGameLayer::collisionCheckObjects(player, vec, objectsCount, dt);
    }

    // Exact 1-to-1 tick parity: InEngineScan, InEngineAnalyze, and Autoplay ALL apply inputs here.
    void processQueuedButtons(float dt, bool clearInputQueue) {
        GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
        if (g_activeSolver && g_activeSolver->isRunning()) {
            g_activeSolver->onProcessQueuedButtons(this);
            return;
        }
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
        cocos2d::CCDrawNode* m_autoplayDrawNode = nullptr;
        cocos2d::CCDrawNode* m_trajectoryDrawNode = nullptr;
        gdpp::ui::PPHudLayer* m_hud = nullptr;
        gdpp::solver::ScanOverlayLayer* m_scanOverlay = nullptr;
        std::unique_ptr<gdpp::solver::InEngineSolver> m_solver;
        float m_tintTimer = 0.f;
        bool m_tintActive = false;
        std::unordered_map<CheckpointObject*, gdpp::hooks::BotCheckpointData> m_botCheckpoints;
        std::shared_ptr<std::atomic<bool>> m_analyzeCancel;
        uint64_t m_pendingAnalyzeId = 0;
        bool m_exitingFromSolver = false;

        ~Fields() {
            if (m_solver) {
                if (g_activeSolver == m_solver.get()) {
                    g_activeSolver = nullptr;
                }
                m_solver->shutdown();
                m_solver.reset();
            }
            restoreAudioAfterScan();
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
        // Run before Eclipse's SAFE_HOOK_PRIORITY (0x500000) so GD-PP records/intercepts collisions first.
        (void) self.setHookPriority("PlayLayer::destroyPlayer", GDPP_EARLY_HOOK_PRIORITY);
    }

    void enforceBotTimingDeterminism() {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isAutoplay() && !session.isRecordingBot() && !session.isInEngineScanning()) {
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

    void drawHitboxesOverlay(bool isScanMode) {
        auto* drawNode = m_fields->m_autoplayDrawNode;
        if (!drawNode) return;
        drawNode->clear();

        auto* trajNode = m_fields->m_trajectoryDrawNode;
        if (trajNode) trajNode->clear();

        auto& session = gdpp::core::SessionManager::get();
        if (isScanMode) {
            if (!m_fields->m_solver || !m_fields->m_solver->showHitboxes()) {
                return;
            }
        } else {
            if (!session.isAutoplay() || !Mod::get()->getSettingValue<bool>("autoplay-show-hitboxes")) {
                return;
            }
        }

        const ccColor4F solidCol{0.0f, 0.35f, 1.0f, 0.85f};
        const ccColor4F solidFill{0.0f, 0.35f, 1.0f, 0.20f};
        const ccColor4F passCol{0.0f, 0.90f, 0.95f, 0.85f};
        const ccColor4F passFill{0.0f, 0.90f, 0.95f, 0.16f};
        const ccColor4F dangerCol{1.0f, 0.18f, 0.18f, 0.95f};
        const ccColor4F dangerFill{1.0f, 0.18f, 0.18f, 0.25f};
        const ccColor4F otherCol{0.18f, 0.96f, 0.42f, 0.88f};
        const ccColor4F otherFill{0.98f, 0.85f, 0.18f, 0.16f};
        const ccColor4F playerCol{1.0f, 0.92f, 0.15f, 0.95f};
        const ccColor4F playerFill{1.0f, 0.92f, 0.15f, 0.18f};
        const ccColor4F playerInnerCol{0.2f, 1.0f, 0.35f, 0.95f};

        const int32_t secCount = m_sections.empty() ? 0 : static_cast<int32_t>(m_sections.size());
        for (int32_t i = std::max(0, m_leftSectionIndex); i <= m_rightSectionIndex && i < secCount; ++i) {
            auto* leftSec = m_sections[i];
            if (!leftSec) continue;
            const int32_t leftSize = static_cast<int32_t>(leftSec->size());
            for (int32_t j = std::max(0, m_bottomSectionIndex); j <= m_topSectionIndex && j < leftSize; ++j) {
                auto* sec = leftSec->at(j);
                if (!sec) continue;
                const int32_t sz = m_sectionSizes[i]->at(j);
                for (int32_t k = 0; k < sz; ++k) {
                    auto* obj = sec->at(k);
                    if (!obj || obj == m_player1 || obj == m_player2 || obj == m_anticheatSpike) continue;
                    if (obj->m_objectType == GameObjectType::Decoration || !obj->m_isActivated || obj->m_isGroupDisabled) {
                        continue;
                    }
                    if (obj->m_objectType == GameObjectType::Solid) {
                        drawHitboxRect(
                            drawNode, obj->getObjectRect(),
                            obj->m_isPassable ? passFill : solidFill,
                            0.35f,
                            obj->m_isPassable ? passCol : solidCol
                        );
                    } else if (obj->m_objectType == GameObjectType::Hazard ||
                               obj->m_objectType == GameObjectType::AnimatedHazard) {
                        float r = std::max(obj->m_scaleX, obj->m_scaleY) * obj->m_objectRadius;
                        if (r > 0.f) {
                            drawNode->drawCircle(obj->getPosition(), r, dangerFill, 0.35f, dangerCol, 16);
                        } else if (auto* ob = obj->m_orientedBox) {
                            drawNode->drawPolygon(ob->m_corners.data(), 4, dangerFill, 0.35f, dangerCol);
                        } else {
                            drawHitboxRect(drawNode, obj->getObjectRect(), dangerFill, 0.35f, dangerCol);
                        }
                    } else if (obj->m_objectType == GameObjectType::Slope) {
                        auto rect = obj->getObjectRect();
                        std::array<CCPoint, 3> verts = {
                            CCPoint{rect.getMinX(), rect.getMinY()},
                            CCPoint{rect.getMinX(), rect.getMaxY()},
                            CCPoint{rect.getMaxX(), rect.getMinY()}
                        };
                        CCPoint tr{rect.getMaxX(), rect.getMaxY()};
                        switch (obj->m_slopeDirection) {
                            case 0: case 7: verts[1] = tr; break;
                            case 1: case 5: verts[0] = tr; break;
                            case 3: case 6: verts[2] = tr; break;
                            default: break;
                        }
                        drawNode->drawPolygon(
                            verts.data(), verts.size(),
                            obj->m_isPassable ? passFill : solidFill,
                            0.35f,
                            obj->m_isPassable ? passCol : solidCol
                        );
                    } else if (isScanMode) {
                        auto cls = gdpp::core::classifyObject(obj->m_objectID);
                        if (cls.category == gdpp::core::ObjectCategory::Orb ||
                            cls.category == gdpp::core::ObjectCategory::Pad ||
                            cls.category == gdpp::core::ObjectCategory::Portal) {
                            float r = std::max(obj->m_scaleX, obj->m_scaleY) * obj->m_objectRadius;
                            if (r > 0.f && cls.category == gdpp::core::ObjectCategory::Orb) {
                                drawNode->drawCircle(obj->getPosition(), r, otherFill, 0.35f, otherCol, 12);
                            } else {
                                drawHitboxRect(drawNode, obj->getObjectRect(), otherFill, 0.35f, otherCol);
                            }
                        }
                    }
                }
            }
        }

        const bool holding = !isScanMode && session.state().autoplayHolding;
        auto drawPlayer = [&](PlayerObject* p) {
            if (!p) return;
            drawHitboxRect(drawNode, p->getObjectRect(), playerFill, 0.5f, playerCol);
            drawHitboxRect(drawNode, p->getObjectRect(0.3f, 0.3f), {0.2f, 1.f, 0.35f, 0.35f}, 0.5f, playerInnerCol);
            if (holding) {
                drawNode->drawCircle(
                    p->getPosition(), 21.f,
                    {1.0f, 0.92f, 0.2f, 0.14f},
                    1.1f,
                    {1.0f, 0.95f, 0.25f, 0.95f},
                    20
                );
            }
        };
        drawPlayer(m_player1);
        if (m_gameState.m_isDualMode) {
            drawPlayer(m_player2);
        }

        // Live predicted future trajectories + anticipated safe corridor (ShowTrajectory-style) during Scan!
        if (isScanMode && trajNode && m_fields->m_solver) {
            // Dashed translucent cyan corridor guide line (targetY(x) 1-2s ahead)
            auto const& guide = m_fields->m_solver->corridorGuidePoints();
            for (size_t i = 1; i < guide.size(); ++i) {
                if ((i % 2) == 1) {
                    trajNode->drawSegment(guide[i - 1], guide[i], 0.85f, {0.18f, 0.92f, 1.0f, 0.72f});
                }
            }
            // Pinch / portal vertical opening brackets
            for (auto const& pm : m_fields->m_solver->corridorPinches()) {
                ccColor4F col = pm.hasPortal
                    ? ccColor4F{1.0f, 0.82f, 0.18f, 0.88f}
                    : ccColor4F{0.18f, 0.92f, 1.0f, 0.62f};
                trajNode->drawSegment({pm.x, pm.safeYMin}, {pm.x, pm.safeYMax}, 0.65f, col);
                trajNode->drawSegment({pm.x - 5.f, pm.safeYMin}, {pm.x + 5.f, pm.safeYMin}, 0.65f, col);
                trajNode->drawSegment({pm.x - 5.f, pm.safeYMax}, {pm.x + 5.f, pm.safeYMax}, 0.65f, col);
            }

            auto const& arcs = m_fields->m_solver->lastPredictedArcs();
            // Draw rejected/alternative arcs first so chosen surviving arc stands out on top.
            for (int pass = 0; pass < 2; ++pass) {
                for (auto const& arc : arcs) {
                    const bool drawChosen = (pass == 1);
                    if (arc.chosen != drawChosen) continue;
                    if (arc.points.size() < 2) continue;
                    ccColor4F col = arc.chosen
                        ? (arc.died ? ccColor4F{1.0f, 0.45f, 0.15f, 0.96f} : ccColor4F{0.15f, 1.0f, 0.55f, 0.98f})
                        : (arc.died ? ccColor4F{1.0f, 0.18f, 0.20f, 0.62f} : ccColor4F{1.0f, 0.90f, 0.25f, 0.42f});
                    float w = arc.chosen ? 1.35f : (arc.died ? 0.72f : 0.65f);
                    for (size_t i = 1; i < arc.points.size(); ++i) {
                        trajNode->drawSegment(arc.points[i - 1], arc.points[i], w, col);
                    }
                    if (arc.died) {
                        constexpr float X = 5.5f;
                        CCPoint dp = arc.deathPos;
                        trajNode->drawSegment({dp.x - X, dp.y - X}, {dp.x + X, dp.y + X}, 1.0f, {1.f, 0.18f, 0.2f, 0.92f});
                        trajNode->drawSegment({dp.x - X, dp.y + X}, {dp.x + X, dp.y - X}, 1.0f, {1.f, 0.18f, 0.2f, 0.92f});
                    }
                }
            }

            // Bold bright green persistent best-route polyline (strictly monotonic — NEVER disappears on rollback!)
            auto const& bestPts = m_fields->m_solver->bestRoutePoints();
            if (bestPts.size() >= 2) {
                for (size_t i = 1; i < bestPts.size(); ++i) {
                    trajNode->drawSegment(
                        bestPts[i - 1],
                        bestPts[i],
                        1.65f,
                        {0.12f, 1.0f, 0.42f, 0.98f}
                    );
                }
            }

            for (auto const& pt : m_fields->m_solver->recentClickMarkers()) {
                trajNode->drawDot(pt, 3.2f, {1.0f, 0.90f, 0.18f, 0.92f});
            }
        }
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
                if (gdpp::net::SupabaseClient::isConfigured() && res.profile.levelId > 0 && res.profile.isRated()) {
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

        if (session.isInEngineScanning()) {
            this->enforceBotTimingDeterminism();
            muteAudioForScan();

            // Mount live hitbox + predicted trajectory draw nodes inside m_objectLayer space
            if (m_debugDrawNode && m_debugDrawNode->getParent()) {
                auto* hbNode = CCDrawNode::create();
                hbNode->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
                hbNode->m_bUseArea = false;
                hbNode->setID("gdpp-scan-hitboxes"_spr);
                m_debugDrawNode->getParent()->addChild(hbNode, 1402);
                m_fields->m_autoplayDrawNode = hbNode;

                auto* trNode = CCDrawNode::create();
                trNode->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
                trNode->m_bUseArea = false;
                trNode->setID("gdpp-scan-trajectories"_spr);
                m_debugDrawNode->getParent()->addChild(trNode, 1403);
                m_fields->m_trajectoryDrawNode = trNode;
            }

            auto winSize = CCDirector::sharedDirector()->getWinSize();
            WeakRef<GDPPSafeNoclipPlayLayer> selfRef = this;
            auto* overlay = gdpp::solver::ScanOverlayLayer::create(
                winSize,
                [selfRef]() {
                    if (auto self = selfRef.lock(); self && self->m_fields->m_solver) {
                        self->m_fields->m_solver->togglePause();
                    }
                },
                [selfRef]() {
                    if (auto self = selfRef.lock(); self && self->m_fields->m_solver) {
                        self->m_fields->m_solver->cycleSpeedMode();
                    }
                },
                [selfRef]() {
                    if (auto self = selfRef.lock(); self && self->m_fields->m_solver) {
                        self->m_fields->m_solver->toggleHitboxes();
                    }
                },
                [selfRef]() {
                    if (auto self = selfRef.lock(); self && self->m_fields->m_solver) {
                        self->m_fields->m_solver->requestSavePartial();
                    }
                },
                [selfRef]() {
                    if (auto self = selfRef.lock(); self && self->m_fields->m_solver) {
                        self->m_fields->m_solver->requestCancel();
                    }
                }
            );
            if (m_uiLayer) {
                m_uiLayer->addChild(overlay, 980);
            }
            m_fields->m_scanOverlay = overlay;

            auto solver = std::make_unique<gdpp::solver::InEngineSolver>();
            g_activeSolver = solver.get();
            solver->begin(
                this,
                session.inEngineRequest(),
                [](GJBaseGameLayer* bgl, PlayerButton btn, bool down, bool isP2) {
                    simulateButtonClick(bgl, btn, down, isP2);
                },
                overlay,
                [selfRef](bool /*completed*/, bool /*openEditor*/) {
                    Loader::get()->queueInMainThread([selfRef]() {
                        if (auto self = selfRef.lock(); self && self->getParent() && !self->m_fields->m_exitingFromSolver) {
                            self->m_fields->m_exitingFromSolver = true;
                            self->onQuit();
                        }
                    });
                }
            );
            m_fields->m_solver = std::move(solver);
            log::info("GD-PP In-Engine Scan active for level {} (v{})", levelId, level->m_levelVersion);
            return true;
        }

        if (session.isAutoplay() || session.isRecordingBot()) {
            this->enforceBotTimingDeterminism();
            if (session.isRecordingBot() && !this->m_isPracticeMode) {
                this->togglePracticeMode(true);
            }
        }

        if (session.isAutoplay() && m_debugDrawNode && m_debugDrawNode->getParent()) {
            auto* drawNode = CCDrawNode::create();
            drawNode->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
            drawNode->m_bUseArea = false;
            drawNode->setID("gdpp-autoplay-hitboxes"_spr);
            m_debugDrawNode->getParent()->addChild(drawNode, 1402);
            m_fields->m_autoplayDrawNode = drawNode;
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

    void playEndAnimationToPos(cocos2d::CCPoint p0) {
        if (gdpp::solver::InEngineSolver::isPredicting()) return;
        PlayLayer::playEndAnimationToPos(p0);
    }

    void updateVisibility(float dt) override {
        PlayLayer::updateVisibility(dt);
        if (gdpp::solver::InEngineSolver::isPredicting()) return;
        auto& session = gdpp::core::SessionManager::get();
        if (m_fields->m_autoplayDrawNode) {
            if (session.isInEngineScanning()) {
                this->drawHitboxesOverlay(true);
            } else if (session.isAutoplay()) {
                this->drawHitboxesOverlay(false);
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) override {
        if (m_fields->m_solver && m_fields->m_solver->isPredictionPlayer(player)) {
            if (object != m_anticheatSpike) {
                m_fields->m_solver->notifyPredictionDied();
            }
            return;
        }
        if (object == m_anticheatSpike) {
            return PlayLayer::destroyPlayer(player, object);
        }

        auto& session = gdpp::core::SessionManager::get();
        if (!session.isActive()) {
            return PlayLayer::destroyPlayer(player, object);
        }

        // Enforce strict Safe Mode on every collision.
        this->m_isTestMode = true;
        if (auto* gsm = GameStatsManager::sharedState()) {
            gsm->setStat("1", m_fields->m_frozenJumps);
            gsm->setStat("2", m_fields->m_frozenAttempts);
        }

        // Clean instant interception during InEngineScan / InEngineAnalyze (zero particles/SFX/timers).
        if (session.isInEngineScanning()) {
            if (m_fields->m_solver) {
                m_fields->m_solver->notifyBranchDied(player, object);
            }
            return;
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

        if (!session.isActive() || session.isInEngineScanning()) {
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

        if (!session.isActive() || session.isInEngineScanning()) {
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
        if (!checkpoint || session.isInEngineScanning() || (!session.isRecordingBot() && !session.isAutoplay())) {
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
        if (gdpp::core::SessionManager::get().isInEngineScanning()) {
            return;
        }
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

        // Clean instant interception during InEngineScan / InEngineAnalyze (zero end-wall/rewards).
        if (session.isInEngineScanning()) {
            this->m_isTestMode = true;
            if (m_fields->m_solver) {
                m_fields->m_solver->notifyBranchCompleted();
            }
            return;
        }

        // Strict Safe Mode: keep m_isTestMode true so GD awards zero stars/orbs/submissions.
        this->m_isTestMode = true;
        const bool wasRecordBot = session.isRecordingBot();
        const bool wasAutoplay = session.isAutoplay();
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

        gdpp::ui::RunResultsPopup::ActionCallback onEditCb = nullptr;
        if (wasAutoplay || wasRecordBot) {
            onEditCb = [selfRef, levelId]() {
                gdpp::core::SessionManager::get().setPendingPostScanAction(levelId, true);
                if (auto self = selfRef.lock(); self && self->getParent()) {
                    self->onQuit();
                }
            };
        }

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
            }) : nullptr,
            std::move(onEditCb)
        );
        popup->show();
    }

    void onQuit() {
        auto& session = gdpp::core::SessionManager::get();
        // Guaranteed cleanup of checkpoints & audio volumes on EVERY exit path.
        if (m_fields->m_solver) {
            if (g_activeSolver == m_fields->m_solver.get()) {
                g_activeSolver = nullptr;
            }
            if (m_checkpointArray) {
                m_checkpointArray->removeAllObjects();
            }
            m_fields->m_solver->shutdown(this);
            m_fields->m_solver.reset();
        }
        restoreAudioAfterScan();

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
    void tryPlaceCheckpoint() {
        if (gdpp::solver::InEngineSolver::isStepping() || gdpp::solver::InEngineSolver::isPredicting()) {
            return;
        }
        PlayerObject::tryPlaceCheckpoint();
    }

    void playSpiderDashEffect(cocos2d::CCPoint from, cocos2d::CCPoint to) {
        if (gdpp::solver::InEngineSolver::isStepping() || gdpp::solver::InEngineSolver::isPredicting()) {
            return;
        }
        PlayerObject::playSpiderDashEffect(from, to);
    }

    void ringJump(RingObject* p0, bool p1) {
        if (gdpp::solver::InEngineSolver::isPredicting()) {
            return;
        }
        PlayerObject::ringJump(p0, p1);
    }

    void update(float dt) override {
        PlayerObject::update(dt);
        if (!gdpp::solver::InEngineSolver::isPredicting() && dt > 0.f && dt < 1.f) {
            gdpp::solver::InEngineSolver::setLastPlayerUpdateDt(dt);
        }
    }

    void incrementJumps() {
        if (gdpp::core::SessionManager::get().isSafeModeEnforced() ||
            gdpp::solver::InEngineSolver::isPredicting()) {
            return;
        }
        PlayerObject::incrementJumps();
    }
};
