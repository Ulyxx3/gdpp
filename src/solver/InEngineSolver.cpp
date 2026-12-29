#include "InEngineSolver.hpp"

#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/StrainEngine.hpp"
#include "net/SupabaseClient.hpp"

#include <Geode/loader/Log.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

using namespace geode::prelude;

namespace gdpp::solver {

    bool InEngineSolver::s_isStepping = false;
    bool InEngineSolver::s_isPredicting = false;
    float InEngineSolver::s_lastPlayerUpdateDt = 0.25f;

    namespace {
        constexpr float FIXED_DT = 1.f / static_cast<float>(gdpp::core::PHYSICS_TPS);
        constexpr uint32_t ANTICIPATION_HORIZON_TICKS = 288u; // ~1.2s multi-step lookahead
        constexpr uint32_t DECISION_COAST_INTERVAL = 6u;
        constexpr uint32_t PRUNE_MILESTONE_STRIDE = 480u;
        constexpr uint32_t PRUNE_HORIZON_TICKS = 720u;
        constexpr uint32_t WINDOW_HORIZON_TICKS = 360u;
        constexpr uint16_t WINDOW_MAX_PERTURB_TICKS = 32u;
        constexpr size_t MAX_RECENT_CLICK_MARKERS = 64u;

        gdpp::core::PlayerMode detectMode(PlayerObject* p) noexcept {
            if (!p) return gdpp::core::PlayerMode::Cube;
            if (p->m_isShip) return gdpp::core::PlayerMode::Ship;
            if (p->m_isDart) return gdpp::core::PlayerMode::Wave;
            if (p->m_isBall) return gdpp::core::PlayerMode::Ball;
            if (p->m_isBird) return gdpp::core::PlayerMode::UFO;
            if (p->m_isRobot) return gdpp::core::PlayerMode::Robot;
            if (p->m_isSpider) return gdpp::core::PlayerMode::Spider;
            if (p->m_isSwing) return gdpp::core::PlayerMode::Swing;
            return gdpp::core::PlayerMode::Cube;
        }

        uint32_t currentTickOf(GJBaseGameLayer* bgl) noexcept {
            return gdpp::core::halfTicksToTicks(bgl->m_gameState.m_currentProgress);
        }

        float computeLocalCps(std::vector<gdpp::core::TickInput> const& inputs, uint32_t tick) noexcept {
            const uint32_t start = (tick > 240u) ? (tick - 240u) : 0u;
            uint32_t presses = 0;
            for (auto const& inp : inputs) {
                if (inp.tick > tick) break;
                if (inp.isPress && !inp.isPlayer2 && inp.tick >= start) {
                    ++presses;
                }
            }
            return static_cast<float>(presses);
        }

        float safeLevelLength(PlayLayer* pl) noexcept {
            if (!pl) return 1000.f;
            if (pl->m_levelLength > 10.f) return pl->m_levelLength;
            return 1000.f;
        }

        float speedUnitsFromMult(float speedMult) noexcept {
            if (speedMult <= 0.6f) return 251.16f;
            if (speedMult <= 1.4f) return 311.58f;
            if (speedMult <= 2.4f) return 387.425f;
            if (speedMult <= 3.4f) return 468.00f;
            return 576.00f;
        }

        float objectRadiusOf(GameObject const* obj) noexcept {
            if (!obj) return 0.f;
            return std::max(obj->m_scaleX, obj->m_scaleY) * obj->m_objectRadius;
        }

        void resetCollisionLog(PlayerObject* p) {
            if (!p) return;
            if (p->m_collisionLogTop) p->m_collisionLogTop->removeAllObjects();
            if (p->m_collisionLogBottom) p->m_collisionLogBottom->removeAllObjects();
            if (p->m_collisionLogLeft) p->m_collisionLogLeft->removeAllObjects();
            if (p->m_collisionLogRight) p->m_collisionLogRight->removeAllObjects();
        }

        float distanceToObject(CCPoint pt, GameObject* obj) noexcept {
            if (!obj) return 120.f;
            auto r = obj->getObjectRect();
            float cx = std::clamp(pt.x, r.getMinX(), r.getMaxX());
            float cy = std::clamp(pt.y, r.getMinY(), r.getMaxY());
            float dx = pt.x - cx;
            float dy = pt.y - cy;
            return std::sqrt(dx * dx + dy * dy);
        }

        float minRedClearanceAt(PlayLayer* pl, CCPoint pos) noexcept {
            if (!pl) return 60.f;
            float minDist = 60.f;
            const int32_t secCount = pl->m_sections.empty() ? 0 : static_cast<int32_t>(pl->m_sections.size());
            for (int32_t i = std::max(0, pl->m_leftSectionIndex);
                 i <= pl->m_rightSectionIndex && i < secCount; ++i) {
                auto* leftSec = pl->m_sections[i];
                if (!leftSec) continue;
                const int32_t leftSize = static_cast<int32_t>(leftSec->size());
                for (int32_t j = std::max(0, pl->m_bottomSectionIndex);
                     j <= pl->m_topSectionIndex && j < leftSize; ++j) {
                    auto* sec = leftSec->at(j);
                    if (!sec) continue;
                    const int32_t sz = pl->m_sectionSizes[i]->at(j);
                    for (int32_t k = 0; k < sz; ++k) {
                        auto* obj = sec->at(k);
                        if (!obj || !obj->m_isActivated || obj->m_isGroupDisabled || obj == pl->m_anticheatSpike) {
                            continue;
                        }
                        if (obj->m_objectType != GameObjectType::Hazard &&
                            obj->m_objectType != GameObjectType::AnimatedHazard) {
                            continue;
                        }
                        if (std::fabs(obj->getPositionX() - pos.x) > 85.f) continue;
                        if (std::fabs(obj->getPositionY() - pos.y) > 85.f) continue;
                        float d = distanceToObject(pos, obj);
                        if (d < minDist) minDist = d;
                    }
                }
            }
            return minDist;
        }
    } // namespace

    void InEngineSolver::begin(
        PlayLayer* pl,
        gdpp::core::InEngineScanRequest request,
        ClickSimulateFn simulateClick,
        ScanOverlayLayer* overlay,
        FinishCallback onFinish
    ) {
        this->shutdown(pl);

        m_request = std::move(request);
        m_request.seedInputs = gdpp::core::sanitizeTickInputs(std::move(m_request.seedInputs));
        m_simulateClick = std::move(simulateClick);
        m_overlay = overlay;
        m_onFinish = std::move(onFinish);

        m_levelLengthX = safeLevelLength(pl);
        m_snapshot = gdpp::core::LevelVisualSnapshot{};
        m_snapshot.levelId = m_request.levelId;
        m_snapshot.levelVersion = m_request.levelVersion;
        m_snapshot.levelEndX = m_levelLengthX;

        m_startTime = std::chrono::steady_clock::now();
        m_lastOverlayUpdate = m_startTime;
        m_branchDied = false;
        m_branchCompleted = false;
        m_predDied = false;
        m_savePartialRequested = false;
        m_cancelRequested = false;
        m_finishedFired = false;
        m_speedMode = SolverSpeedMode::Fast4x;
        m_showHitboxes = true;
        m_renderFrameIndex = 0;
        m_lastRestoreTick = 0;
        m_rewindTargetTick = 0;
        m_strategyBiasUntilTick = 0;
        m_activeTargetYBias = 0.f;
        m_activeSkipOrbsBias = false;
        m_activeBranchText.clear();
        m_bestX = 0.f;
        m_nextDecisionTick = 0;
        m_currentDecisionText = "INIT";
        m_lastLookaheadText = "LA: --";
        m_stage = SolverStage::Init;

        log::info(
            "InEngineSolver (Anticipatory + Trigger-Exact Rewind) started: level={} (analyzeOnly={}, startFromTick={})",
            m_request.levelId,
            m_request.analyzeOnly,
            m_request.startFromTick
        );
    }

    void InEngineSolver::shutdown(PlayLayer* pl) {
        s_isStepping = false;
        s_isPredicting = false;
        m_stage = SolverStage::Idle;
        m_overlay = nullptr;
        m_simPlayer1 = nullptr;
        m_simPlayer2 = nullptr;
        this->releaseAllCheckpoints(pl);
        m_playbackInputs.clear();
        m_liveInputs.clear();
        m_bestInputs.clear();
        m_pruneInputs.clear();
        m_prunePairs.clear();
        m_trialInputs.clear();
        m_measuredActions.clear();
        m_centerCandidate.clear();
        m_capturedObjects.clear();
        m_lastPredictedArcs.clear();
        m_recentClickMarkers.clear();
        m_corridorGuidePoints.clear();
        m_corridorPinches.clear();
        m_corridorPlanner.clear();
    }

    void InEngineSolver::releaseAllCheckpoints(PlayLayer* pl) {
        if (pl && pl->m_checkpointArray) {
            pl->m_checkpointArray->removeAllObjects();
        }
        m_btController.clear();
        m_btCheckpoints.clear();
        m_milestones.clear();
        m_fineCps.clear();
    }

    void InEngineSolver::requestSavePartial() {
        if (!this->isRunning()) return;
        m_savePartialRequested = true;
    }

    void InEngineSolver::requestCancel() {
        if (!this->isRunning()) return;
        m_cancelRequested = true;
    }

    void InEngineSolver::cycleSpeedMode() {
        uint8_t next = (static_cast<uint8_t>(m_speedMode) + 1u) % 3u;
        m_speedMode = static_cast<SolverSpeedMode>(next);
    }

    void InEngineSolver::toggleHitboxes() {
        m_showHitboxes = !m_showHitboxes;
    }

    void InEngineSolver::notifyBranchDied(PlayerObject* /*player*/, GameObject* /*obj*/) {
        m_branchDied = true;
    }

    void InEngineSolver::notifyBranchCompleted() {
        m_branchCompleted = true;
    }

    void InEngineSolver::notifyPredictionDied() {
        m_predDied = true;
    }

    void InEngineSolver::ensureGhostPlayers(PlayLayer* pl) {
        if (!pl || !pl->m_objectLayer) return;
        if (!m_simPlayer1) {
            auto* p = PlayerObject::create(1, 1, pl, pl, true);
            if (p) {
                p->setVisible(false);
                p->setPosition({0.f, 105.f});
                p->setID("gdpp-traj-sim-p1"_spr);
                pl->m_objectLayer->addChild(p);
                m_simPlayer1 = p;
            }
        }
        if (!m_simPlayer2) {
            auto* p = PlayerObject::create(1, 1, pl, pl, true);
            if (p) {
                p->setVisible(false);
                p->setPosition({0.f, 105.f});
                p->setID("gdpp-traj-sim-p2"_spr);
                pl->m_objectLayer->addChild(p);
                m_simPlayer2 = p;
            }
        }
    }

    void InEngineSolver::onProcessQueuedButtons(GJBaseGameLayer* bgl) {
        if (!bgl || !this->isRunning() || !m_simulateClick || s_isPredicting) {
            return;
        }
        const uint32_t frame = currentTickOf(bgl);
        while (m_playbackCursor < m_playbackInputs.size() &&
               m_playbackInputs[m_playbackCursor].tick <= frame) {
            auto const& inp = m_playbackInputs[m_playbackCursor++];
            m_simulateClick(bgl, PlayerButton::Jump, inp.isPress, inp.isPlayer2);
            if (inp.isPlayer2) {
                m_liveHoldingP2 = inp.isPress;
            } else {
                m_liveHoldingP1 = inp.isPress;
                if (inp.isPress && bgl->m_player1) {
                    m_recentClickMarkers.push_back(bgl->m_player1->getPosition());
                    if (m_recentClickMarkers.size() > MAX_RECENT_CLICK_MARKERS) {
                        m_recentClickMarkers.pop_front();
                    }
                }
            }
        }
    }

    void InEngineSolver::stepOneTick(
        PlayLayer* pl,
        std::function<void(float dt)> const& callOriginalUpdate
    ) {
        if (!pl || !callOriginalUpdate) return;
        s_isStepping = true;
        callOriginalUpdate(FIXED_DT);
        s_isStepping = false;
    }

    InEngineSolver::SavedCheckpoint InEngineSolver::captureCheckpoint(
        PlayLayer* pl,
        bool holdP1,
        bool holdP2
    ) {
        SavedCheckpoint sc;
        if (!pl) return sc;
        const uint32_t curTick = currentTickOf(pl);
        if (curTick < 2u) return sc;

        s_isStepping = true;
        auto* cp = pl->createCheckpoint();
        s_isStepping = false;
        if (cp) {
            if (cp->m_physicalCheckpointObject) {
                cp->m_physicalCheckpointObject->setVisible(false);
                cp->m_physicalCheckpointObject->removeFromParent();
            }
            sc.gdCp = cp;
            sc.fixData = gdpp::hooks::BotCheckpointData(
                pl->m_player1,
                pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr,
                pl,
                holdP1,
                holdP2
            );
            sc.tick = curTick;
            sc.x = pl->m_player1 ? pl->m_player1->getPositionX() : 0.f;
            sc.y = pl->m_player1 ? pl->m_player1->getPositionY() : 15.f;
            sc.holdingP1 = holdP1;
            sc.holdingP2 = holdP2;
        }
        return sc;
    }

    void InEngineSolver::syncHoldState(PlayLayer* pl, bool holdP1, bool holdP2) {
        if (!pl || !pl->m_player1) return;
        pl->m_player1->releaseButton(PlayerButton::Jump);
        if (pl->m_player2) {
            pl->m_player2->releaseButton(PlayerButton::Jump);
        }
        if (holdP1 && m_simulateClick) {
            m_simulateClick(pl, PlayerButton::Jump, true, false);
        }
        if (holdP2 && m_simulateClick && (pl->m_gameState.m_isDualMode ||
            (pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode))) {
            m_simulateClick(pl, PlayerButton::Jump, true, true);
        }
        m_liveHoldingP1 = holdP1;
        m_liveHoldingP2 = holdP2;
    }

    // CRITICAL FIX #1: NEVER call bare loadFromCheckpoint() without resetting Move/Toggle/Spawn triggers!
    // Place ONLY target CheckpointObject into m_checkpointArray and run GD's real resetLevel() pipeline,
    // followed by BotPracticeFix physics restoration + explicit hold-state sync.
    void InEngineSolver::restoreCheckpoint(PlayLayer* pl, SavedCheckpoint const& cp) {
        if (!pl) return;
        s_isStepping = true;
        if (cp.tick == 0u || !cp.gdCp) {
            if (pl->m_checkpointArray) {
                pl->m_checkpointArray->removeAllObjects();
            }
            pl->resetLevelFromStart();
            this->syncHoldState(pl, false, false);
        } else {
            if (cp.gdCp->m_physicalCheckpointObject) {
                cp.gdCp->m_physicalCheckpointObject->setVisible(false);
                cp.gdCp->m_physicalCheckpointObject->removeFromParent();
            }
            if (pl->m_checkpointArray) {
                pl->m_checkpointArray->removeAllObjects();
                pl->m_checkpointArray->addObject(cp.gdCp);
            }
            // resetLevel() rewinds ALL GameObject transforms, Move/Rotate/Toggle/Spawn triggers,
            // and GJEffectManager cleanly, then invokes loadFromCheckpoint(cp.gdCp)!
            pl->resetLevel();
            cp.fixData.apply(
                pl->m_player1,
                pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr,
                pl
            );
            this->syncHoldState(pl, cp.holdingP1, cp.holdingP2);
        }
        s_isStepping = false;
        m_branchDied = false;
        m_branchCompleted = false;
        m_lastRestoreTick = cp.tick;
    }

    void InEngineSolver::setActivePlayback(
        std::vector<gdpp::core::TickInput> const& inputs,
        uint32_t startTick
    ) {
        m_playbackInputs = inputs;
        m_playbackCursor = 0;
        while (m_playbackCursor < m_playbackInputs.size() &&
               m_playbackInputs[m_playbackCursor].tick < startTick) {
            ++m_playbackCursor;
        }
    }

    InEngineSolver::SensorInfo InEngineSolver::senseUpcoming(PlayLayer* pl) const {
        SensorInfo info;
        if (!pl || !pl->m_player1) return info;

        auto* p1 = pl->m_player1;
        info.mode = detectMode(p1);
        info.isShipLike = (info.mode == gdpp::core::PlayerMode::Ship ||
                           info.mode == gdpp::core::PlayerMode::Wave ||
                           info.mode == gdpp::core::PlayerMode::Swing);
        info.isUpsideDown = p1->m_isUpsideDown;
        info.isOnGround = p1->m_isOnGround;
        info.playerX = p1->getPositionX();
        info.playerY = p1->getPositionY();
        info.speedMult = std::max(0.5f, static_cast<float>(p1->m_playerSpeed));
        info.speedUnitsPerSec = speedUnitsFromMult(info.speedMult);

        float nearestOrbDist = std::numeric_limits<float>::max();
        const int32_t secCount = pl->m_sections.empty() ? 0 : static_cast<int32_t>(pl->m_sections.size());
        for (int32_t i = std::max(0, pl->m_leftSectionIndex);
             i <= pl->m_rightSectionIndex && i < secCount; ++i) {
            auto* leftSec = pl->m_sections[i];
            if (!leftSec) continue;
            const int32_t leftSize = static_cast<int32_t>(leftSec->size());
            for (int32_t j = std::max(0, pl->m_bottomSectionIndex);
                 j <= pl->m_topSectionIndex && j < leftSize; ++j) {
                auto* sec = leftSec->at(j);
                if (!sec) continue;
                const int32_t sz = pl->m_sectionSizes[i]->at(j);
                for (int32_t k = 0; k < sz; ++k) {
                    auto* obj = sec->at(k);
                    if (!obj || !obj->m_isActivated || obj->m_isGroupDisabled || obj == pl->m_anticheatSpike) {
                        continue;
                    }
                    const float ox = obj->getPositionX();
                    const float oy = obj->getPositionY();
                    if (ox < info.playerX - 10.f || ox > info.playerX + 260.f) {
                        continue;
                    }
                    auto cls = gdpp::core::classifyObject(obj->m_objectID);
                    if (cls.category == gdpp::core::ObjectCategory::Orb) {
                        const float dx = ox - info.playerX;
                        if (dx >= -10.f && dx < nearestOrbDist) {
                            nearestOrbDist = dx;
                            info.hasUpcomingOrb = true;
                            info.nextOrbX = ox;
                            info.nextOrbY = oy;
                            info.nextOrbIsDash = (cls.orbType == gdpp::core::OrbType::GreenDash ||
                                                  cls.orbType == gdpp::core::OrbType::PinkDash);
                        }
                    } else if (cls.category == gdpp::core::ObjectCategory::Portal && ox >= info.playerX) {
                        info.hasUpcomingPortal = true;
                    }
                }
            }
        }
        return info;
    }

    void InEngineSolver::buildCorridorAhead(PlayLayer* pl, SensorInfo const& sensor) {
        m_corridorGuidePoints.clear();
        m_corridorPinches.clear();
        if (!pl || !pl->m_player1) return;

        const float lookaheadDist = std::clamp(std::max(450.f, sensor.speedUnitsPerSec * 1.8f), 450.f, 900.f);
        std::vector<gdpp::core::CorridorObstacle> obstacles;

        float minFloorY = 15.f;
        float maxCeilY = std::max(360.f, sensor.playerY + 210.f);

        const int32_t secCount = pl->m_sections.empty() ? 0 : static_cast<int32_t>(pl->m_sections.size());
        for (int32_t i = std::max(0, pl->m_leftSectionIndex);
             i <= pl->m_rightSectionIndex && i < secCount; ++i) {
            auto* leftSec = pl->m_sections[i];
            if (!leftSec) continue;
            const int32_t leftSize = static_cast<int32_t>(leftSec->size());
            for (int32_t j = std::max(0, pl->m_bottomSectionIndex);
                 j <= pl->m_topSectionIndex && j < leftSize; ++j) {
                auto* sec = leftSec->at(j);
                if (!sec) continue;
                const int32_t sz = pl->m_sectionSizes[i]->at(j);
                for (int32_t k = 0; k < sz; ++k) {
                    auto* obj = sec->at(k);
                    if (!obj || !obj->m_isActivated || obj->m_isGroupDisabled || obj == pl->m_anticheatSpike) {
                        continue;
                    }
                    const float ox = obj->getPositionX();
                    if (ox < sensor.playerX - 20.f || ox > sensor.playerX + lookaheadDist + 40.f) {
                        continue;
                    }
                    auto r = obj->getObjectRect();
                    auto cls = gdpp::core::classifyObject(obj->m_objectID);

                    gdpp::core::CorridorObstacle ob;
                    ob.minX = r.getMinX();
                    ob.minY = r.getMinY();
                    ob.maxX = r.getMaxX();
                    ob.maxY = r.getMaxY();
                    ob.centerY = obj->getPositionY();

                    if (obj->m_objectType == GameObjectType::Hazard ||
                        obj->m_objectType == GameObjectType::AnimatedHazard) {
                        ob.isHazard = true;
                        if (float rad = objectRadiusOf(obj); rad > 0.f) {
                            ob.minX = ox - rad;
                            ob.maxX = ox + rad;
                            ob.minY = ob.centerY - rad;
                            ob.maxY = ob.centerY + rad;
                        }
                    } else if (obj->m_objectType == GameObjectType::Solid) {
                        ob.isSolid = true;
                        ob.isPassable = obj->m_isPassable;
                    } else if (cls.category == gdpp::core::ObjectCategory::Portal) {
                        ob.isPortal = true;
                    } else if (cls.category == gdpp::core::ObjectCategory::Orb) {
                        ob.isOrb = true;
                    } else if (cls.category == gdpp::core::ObjectCategory::Pad) {
                        ob.isPad = true;
                    } else {
                        continue;
                    }
                    obstacles.push_back(ob);
                }
            }
        }

        m_corridorPlanner.compute(
            sensor.playerX,
            sensor.playerY,
            sensor.speedUnitsPerSec,
            obstacles,
            minFloorY,
            maxCeilY
        );

        auto const& slices = m_corridorPlanner.slices();
        m_corridorGuidePoints.reserve(slices.size() + 1u);
        m_corridorGuidePoints.push_back({sensor.playerX, sensor.playerY});
        for (auto const& s : slices) {
            m_corridorGuidePoints.push_back({s.x, s.targetY});
            if (s.isPinchPoint || s.hasPortal) {
                m_corridorPinches.push_back(CorridorPinchMarker{
                    .x = s.x,
                    .safeYMin = s.safeYMin,
                    .safeYMax = s.safeYMax,
                    .hasPortal = s.hasPortal
                });
            }
        }
    }

    InEngineSolver::RolloutOutcome InEngineSolver::rolloutCandidate(
        PlayLayer* pl,
        CandidatePlan const& plan,
        uint32_t horizonTicks,
        float curCps
    ) {
        auto const baseMode = (pl && pl->m_player1) ? detectMode(pl->m_player1) : gdpp::core::PlayerMode::Cube;
        const bool isRobotMode = (baseMode == gdpp::core::PlayerMode::Robot);
        const bool isDiscreteMode = (baseMode == gdpp::core::PlayerMode::Cube ||
                                     baseMode == gdpp::core::PlayerMode::Ball ||
                                     baseMode == gdpp::core::PlayerMode::UFO ||
                                     baseMode == gdpp::core::PlayerMode::Spider);

        RolloutOutcome out;
        out.arc.label = plan.label;
        out.metrics.horizonTicks = horizonTicks;
        out.metrics.isCoast = plan.isCoast;
        out.metrics.isReleaseToNeutral = plan.isReleaseToNeutral;
        out.metrics.isTimedAction = plan.isTimedAction;
        out.metrics.timingOffsetTicks = plan.timingOffsetTicks;
        out.metrics.isDiscreteMode = isDiscreteMode;
        out.metrics.isRobotMode = isRobotMode;
        out.metrics.pressCount = plan.pressCount;
        out.metrics.clickCount = plan.pressCount;
        out.metrics.minHoldTicks = plan.minHoldTicks;
        out.metrics.localCps = curCps + static_cast<float>(plan.pressCount);

        if (!pl || !pl->m_player1 || !m_simPlayer1) {
            return out;
        }

        auto* base = pl->m_player1;
        auto* sim = m_simPlayer1;
        const float timeWarp = std::max(0.05f, static_cast<float>(pl->m_gameState.m_timeWarp));
        const float stepDt = s_lastPlayerUpdateDt / timeWarp;
        out.metrics.startX = base->getPositionX();
        out.metrics.maxX = out.metrics.startX;
        float minRedClear = 60.f;

        s_isPredicting = true;
        sim->setVisible(false);
        sim->copyAttributes(base);
        gdpp::hooks::BotPlayerCheckpoint snap(base);
        snap.apply(sim);
        sim->m_gravityMod = base->m_gravityMod;
        sim->m_isOnGround = base->m_isOnGround;
        sim->m_isDead = false;
        sim->releaseButton(PlayerButton::Jump);
        if (m_liveHoldingP1) {
            sim->pushButton(PlayerButton::Jump);
        }

        m_predDied = false;
        bool simHolding = m_liveHoldingP1;
        bool prevOnGround = base->m_isOnGround;
        uint32_t idleHoldTicks = 0;
        uint32_t autoJumpCount = 0;
        uint32_t activeRobotHoldTicks = 0;
        size_t trIdx = 0;
        std::unordered_set<GameObject*> usedObjects;
        out.arc.points.reserve(horizonTicks / 3u + 2u);
        out.arc.points.push_back(sim->getPosition());

        const int32_t secCount = pl->m_sections.empty() ? 0 : static_cast<int32_t>(pl->m_sections.size());
        const uint32_t steerStartStep = plan.closedLoopCorridorSteer ? 16u : horizonTicks;

        for (uint32_t step = 0; step < horizonTicks; ++step) {
            while (trIdx < plan.transitions.size() && plan.transitions[trIdx].offsetTicks <= step) {
                const bool down = plan.transitions[trIdx].isPress;
                ++trIdx;
                if (down != simHolding) {
                    simHolding = down;
                    down ? sim->pushButton(PlayerButton::Jump) : sim->releaseButton(PlayerButton::Jump);
                }
            }

            // Closed-loop corridor-tracking steering for Ship/Wave/Swing in multi-step lookahead
            if (plan.closedLoopCorridorSteer && step >= steerStartStep && (step % 4u) == 0u) {
                const CCPoint sp = sim->getPosition();
                const float desiredY = m_corridorPlanner.sampleTargetY(sp.x + 90.f) + plan.targetYBias;
                const bool wantUp = (sp.y < desiredY - 3.f) != sim->m_isUpsideDown;
                if (wantUp != simHolding) {
                    simHolding = wantUp;
                    wantUp ? sim->pushButton(PlayerButton::Jump) : sim->releaseButton(PlayerButton::Jump);
                }
            }

            resetCollisionLog(sim);
            pl->checkCollisions(sim, stepDt, false);

            if (m_predDied) {
                out.arc.died = true;
                out.arc.deathPos = sim->getPosition();
                out.arc.survivedTicks = step;
                out.arc.points.push_back(out.arc.deathPos);
                break;
            }

            // Lightweight local orb/pad preview (never mutates real level objects!)
            if (step < horizonTicks - 1u) {
                auto simRect = sim->getObjectRect();
                for (int32_t i = std::max(0, pl->m_leftSectionIndex);
                     i <= pl->m_rightSectionIndex && i < secCount; ++i) {
                    auto* leftSec = pl->m_sections[i];
                    if (!leftSec) continue;
                    const int32_t leftSize = static_cast<int32_t>(leftSec->size());
                    for (int32_t j = std::max(0, pl->m_bottomSectionIndex);
                         j <= pl->m_topSectionIndex && j < leftSize; ++j) {
                        auto* sec = leftSec->at(j);
                        if (!sec) continue;
                        const int32_t sz = pl->m_sectionSizes[i]->at(j);
                        for (int32_t k = 0; k < sz; ++k) {
                            auto* obj = sec->at(k);
                            if (!obj || !obj->m_isActivated || obj->m_isGroupDisabled ||
                                usedObjects.contains(obj)) {
                                continue;
                            }
                            if (std::fabs(obj->getPositionX() - sim->getPositionX()) > 42.f) continue;
                            if (!simRect.intersectsRect(obj->getObjectRect())) continue;

                            auto cls = gdpp::core::classifyObject(obj->m_objectID);
                            if (cls.category == gdpp::core::ObjectCategory::Pad) {
                                usedObjects.insert(obj);
                                float g = sim->m_isUpsideDown ? -1.f : 1.f;
                                if (cls.padType == gdpp::core::PadType::Yellow) sim->m_yVelocity = 15.8 * g;
                                else if (cls.padType == gdpp::core::PadType::Pink) sim->m_yVelocity = 11.2 * g;
                                else if (cls.padType == gdpp::core::PadType::Red) sim->m_yVelocity = 19.2 * g;
                                else if (cls.padType == gdpp::core::PadType::Blue) {
                                    sim->m_isUpsideDown = !sim->m_isUpsideDown;
                                    sim->m_yVelocity = sim->m_isUpsideDown ? 4.5 : -4.5;
                                }
                            } else if (cls.category == gdpp::core::ObjectCategory::Orb && simHolding && !plan.skipOrbs) {
                                usedObjects.insert(obj);
                                float g = sim->m_isUpsideDown ? -1.f : 1.f;
                                if (cls.orbType == gdpp::core::OrbType::Yellow) sim->m_yVelocity = 11.18 * g;
                                else if (cls.orbType == gdpp::core::OrbType::Pink) sim->m_yVelocity = 8.2 * g;
                                else if (cls.orbType == gdpp::core::OrbType::Red) sim->m_yVelocity = 14.8 * g;
                                else if (cls.orbType == gdpp::core::OrbType::Black) sim->m_yVelocity = -16.0 * g;
                                else if (cls.orbType == gdpp::core::OrbType::Blue) {
                                    sim->m_isUpsideDown = !sim->m_isUpsideDown;
                                    sim->m_yVelocity = sim->m_isUpsideDown ? 5.2 : -5.2;
                                } else if (cls.orbType == gdpp::core::OrbType::Green) {
                                    sim->m_isUpsideDown = !sim->m_isUpsideDown;
                                    sim->m_yVelocity = sim->m_isUpsideDown ? -11.18 : 11.18;
                                }
                            }
                        }
                    }
                }
            }

            sim->update(stepDt);

            // Track hold hygiene in discrete/Robot modes to eliminate permanent-hold reward hacking.
            if (isDiscreteMode || isRobotMode) {
                const bool nowOnGround = sim->m_isOnGround;
                if (simHolding) {
                    if (!prevOnGround && nowOnGround) {
                        ++autoJumpCount;
                    }
                    if (isDiscreteMode && !nowOnGround) {
                        ++idleHoldTicks;
                    } else if (isRobotMode) {
                        ++activeRobotHoldTicks;
                        if (activeRobotHoldTicks > 52u || sim->m_yVelocity <= 0.0) {
                            ++idleHoldTicks;
                        }
                    }
                } else {
                    activeRobotHoldTicks = 0u;
                }
                prevOnGround = nowOnGround;
            }

            const CCPoint pos = sim->getPosition();
            out.metrics.maxX = std::max(out.metrics.maxX, pos.x);
            out.arc.survivedTicks = step + 1u;

            if ((step % 6u) == 0u) {
                minRedClear = std::min(minRedClear, minRedClearanceAt(pl, pos));
            }
            if ((step % 3u) == 0u || step + 1u == horizonTicks) {
                out.arc.points.push_back(pos);
            }
        }

        const CCPoint endPos = sim->getPosition();
        out.metrics.survivedTicks = out.arc.survivedTicks;
        out.metrics.survivedFullHorizon = !out.arc.died;
        out.metrics.endX = endPos.x;
        out.metrics.endY = endPos.y;
        out.metrics.endVy = static_cast<float>(sim->m_yVelocity);
        out.metrics.targetYAtEnd = m_corridorPlanner.sampleTargetY(endPos.x) + plan.targetYBias;
        out.metrics.nextTargetY = m_corridorPlanner.sampleTargetY(endPos.x + 120.f) + plan.targetYBias;
        out.metrics.gapHeightAtEnd = m_corridorPlanner.sampleGapHeight(endPos.x);
        out.metrics.minRedClearance = minRedClear;
        out.metrics.endsHolding = simHolding;
        out.metrics.idleHoldTicks = idleHoldTicks;
        out.metrics.autoJumpCount = autoJumpCount;

        // 2-ply Escape Margin Micro-Probe ("Don't Box Yourself In"):
        // Continue 48 ticks from rollout endpoint to verify player still has breathing room!
        if (!out.arc.died) {
            bool escaped = true;
            float escClear = 40.f;
            m_predDied = false;
            for (uint32_t e = 0; e < 48u; ++e) {
                resetCollisionLog(sim);
                pl->checkCollisions(sim, stepDt, false);
                if (m_predDied) {
                    escaped = false;
                    escClear = 0.f;
                    break;
                }
                sim->update(stepDt);
                if ((e % 12u) == 0u) {
                    escClear = std::min(escClear, minRedClearanceAt(pl, sim->getPosition()));
                }
            }
            out.metrics.escapeProbeSurvived = escaped;
            out.metrics.escapeProbeClearance = escClear;
        } else {
            out.metrics.escapeProbeSurvived = false;
            out.metrics.escapeProbeClearance = 0.f;
        }

        s_isPredicting = false;
        return out;
    }

    std::vector<InEngineSolver::CandidatePlan> InEngineSolver::buildAnticipatoryCandidates(
        SensorInfo const& sensor,
        bool currentlyHolding,
        bool coastDied,
        uint32_t coastDeathStep
    ) const {
        std::vector<CandidatePlan> plans;
        const float yBias = m_activeTargetYBias;
        const bool skipOrbs = m_activeSkipOrbsBias;

        // Helper for emitting clean press+release TAPs (default human behavior in discrete modes)
        auto makeCleanTap = [&](uint32_t offset, uint16_t holdDur, char const* label, bool isTimed) {
            std::vector<TransitionOffset> trs;
            if (currentlyHolding) {
                trs.push_back({.offsetTicks = (offset > 2u) ? (offset - 2u) : 0u, .isPress = false});
            }
            trs.push_back({.offsetTicks = offset, .isPress = true});
            trs.push_back({.offsetTicks = offset + holdDur, .isPress = false});
            return CandidatePlan{
                .transitions = std::move(trs),
                .isCoast = false,
                .isReleaseToNeutral = false,
                .isTimedAction = isTimed,
                .timingOffsetTicks = offset,
                .targetYBias = yBias,
                .pressCount = 1,
                .minHoldTicks = holdDur,
                .label = label
            };
        };

        // 1. Always evaluate Coast first (matches current hold state).
        plans.push_back(CandidatePlan{
            .transitions = {},
            .isCoast = true,
            .targetYBias = yBias,
            .pressCount = 0,
            .minHoldTicks = 0,
            .label = "COAST"
        });

        // 2. Multi-step Ship / Wave / Swing corridor steering arcs (continuous flight modes).
        if (sensor.isShipLike) {
            if (currentlyHolding) {
                plans.push_back(CandidatePlan{
                    .transitions = {{.offsetTicks = 0u, .isPress = false}},
                    .isReleaseToNeutral = true,
                    .closedLoopCorridorSteer = true,
                    .targetYBias = yBias,
                    .pressCount = 0,
                    .minHoldTicks = 0,
                    .label = "RELEASE"
                });
            } else {
                plans.push_back(CandidatePlan{
                    .transitions = {{.offsetTicks = 0u, .isPress = true}},
                    .closedLoopCorridorSteer = true,
                    .targetYBias = yBias,
                    .pressCount = 1,
                    .minHoldTicks = 16,
                    .label = "HOLD"
                });
            }
            for (uint16_t d : {uint16_t(16), uint16_t(32)}) {
                plans.push_back(CandidatePlan{
                    .transitions = {
                        {.offsetTicks = 0u, .isPress = !currentlyHolding},
                        {.offsetTicks = d, .isPress = currentlyHolding}
                    },
                    .closedLoopCorridorSteer = true,
                    .targetYBias = yBias,
                    .pressCount = currentlyHolding ? 0u : 1u,
                    .minHoldTicks = d,
                    .label = currentlyHolding ? "RELEASE" : "HOLD"
                });
            }
            return plans;
        }

        // 3. Discrete modes (Cube / Ball / UFO / Spider / Robot):
        //    If currently holding, ALWAYS offer a zero-cost RELEASE back to neutral!
        if (currentlyHolding) {
            plans.push_back(CandidatePlan{
                .transitions = {{.offsetTicks = 0u, .isPress = false}},
                .isReleaseToNeutral = true,
                .targetYBias = yBias,
                .pressCount = 0,
                .minHoldTicks = 0,
                .label = "RELEASE"
            });
        }

        // Default Robot arcs (bounded holds that release cleanly at apex)
        if (sensor.mode == gdpp::core::PlayerMode::Robot) {
            plans.push_back(makeCleanTap(0u, 12u, "TAP", false));
            plans.push_back(makeCleanTap(0u, 24u, "HOLD", false));
            plans.push_back(makeCleanTap(0u, 38u, "HOLD", false));
        } else {
            // Default Cube/Ball/UFO/Spider action is a clean discrete TAP (never permanent hold!)
            plans.push_back(makeCleanTap(0u, 11u, "TAP", false));
        }

        // 4. Multi-point interior timing sampling (0%, 25%, 50%, 75%, 100%) for imminent obstacle!
        if (coastDied && coastDeathStep > 8u) {
            const uint32_t latest = (coastDeathStep > 6u) ? (coastDeathStep - 6u) : 0u;
            const uint32_t earliest = (latest > 44u) ? (latest - 44u) : 0u;
            auto offsets = gdpp::core::sampleInteriorTimings(earliest, latest);
            for (uint32_t off : offsets) {
                plans.push_back(makeCleanTap(off, 11u, "TAP", true));
            }
        } else if (!sensor.hasUpcomingOrb) {
            // Even when coasting survives short-term, sample 3 interior proactive jump timings
            // so the bot can align early onto higher safe platforms/corridors if advantageous.
            for (uint32_t off : {12u, 26u, 42u}) {
                plans.push_back(makeCleanTap(off, 11u, "TAP", true));
            }
        }

        // 5. Targeted Orb timings across full 0%/25%/50%/75%/100% overlap window
        if (sensor.hasUpcomingOrb && !skipOrbs) {
            const float dx = std::max(0.f, sensor.nextOrbX - sensor.playerX);
            const int32_t eta = static_cast<int32_t>(std::round((dx / sensor.speedUnitsPerSec) * 240.0));
            const uint16_t holdDur = sensor.nextOrbIsDash ? 34u : 10u;
            const uint32_t earliest = static_cast<uint32_t>(std::max(0, eta - 12));
            const uint32_t latest = static_cast<uint32_t>(
                std::min<int32_t>(static_cast<int32_t>(ANTICIPATION_HORIZON_TICKS) - 20, std::max(0, eta + 12))
            );
            auto orbOffsets = gdpp::core::sampleInteriorTimings(earliest, latest);
            for (uint32_t off : orbOffsets) {
                plans.push_back(makeCleanTap(off, holdDur, "ORB", true));
            }
            // Allow one deliberate orb buffer HOLD only when the orb is very close (< 40 units)
            if (dx < 40.f && !currentlyHolding) {
                plans.push_back(CandidatePlan{
                    .transitions = {{.offsetTicks = 0u, .isPress = true}},
                    .targetYBias = yBias,
                    .pressCount = 1,
                    .minHoldTicks = 12,
                    .label = "HOLD"
                });
            }
        }

        return plans;
    }

    void InEngineSolver::commitDecisionPlan(
        uint32_t currentTick,
        CandidatePlan const& plan,
        bool currentlyHolding
    ) {
        m_currentDecisionText = plan.label;

        if (plan.isCoast) {
            m_nextDecisionTick = currentTick + DECISION_COAST_INTERVAL;
            return;
        }

        std::erase_if(m_liveInputs, [currentTick](gdpp::core::TickInput const& inp) {
            return inp.tick >= currentTick;
        });

        // Commit only the immediate opening transition(s) so multi-step plans re-evaluate cleanly!
        if (plan.closedLoopCorridorSteer && !plan.transitions.empty()) {
            const bool firstPress = plan.transitions.front().isPress;
            if (firstPress != currentlyHolding) {
                m_liveInputs.push_back({.tick = currentTick, .isPress = firstPress, .isPlayer2 = false});
            }
            m_liveInputs = gdpp::core::sanitizeTickInputs(std::move(m_liveInputs));
            this->setActivePlayback(m_liveInputs, currentTick);
            m_nextDecisionTick = currentTick + 8u;
            return;
        }

        uint32_t lastOff = 0;
        for (auto const& tr : plan.transitions) {
            m_liveInputs.push_back(gdpp::core::TickInput{
                .tick = currentTick + tr.offsetTicks,
                .isPress = tr.isPress,
                .isPlayer2 = false
            });
            lastOff = std::max(lastOff, tr.offsetTicks);
        }
        m_liveInputs = gdpp::core::sanitizeTickInputs(std::move(m_liveInputs));
        this->setActivePlayback(m_liveInputs, currentTick);
        m_nextDecisionTick = currentTick + std::max<uint32_t>(DECISION_COAST_INTERVAL, std::min<uint32_t>(lastOff + 2u, 16u));
    }

    void InEngineSolver::applyRecoveryStrategyToInputs(
        gdpp::core::RecoveryStrategy strategy,
        uint32_t baseTick,
        bool /*cpHoldingP1*/
    ) {
        m_activeTargetYBias = 0.f;
        m_activeSkipOrbsBias = false;
        m_strategyBiasUntilTick = baseTick + 180u;

        switch (strategy) {
            case gdpp::core::RecoveryStrategy::MidCenterTiming:
                m_liveInputs.push_back({.tick = baseTick + 12u, .isPress = true});
                m_liveInputs.push_back({.tick = baseTick + 23u, .isPress = false});
                break;
            case gdpp::core::RecoveryStrategy::MidEarlyTiming:
                m_liveInputs.push_back({.tick = baseTick + 5u, .isPress = true});
                m_liveInputs.push_back({.tick = baseTick + 16u, .isPress = false});
                break;
            case gdpp::core::RecoveryStrategy::MidLateTiming:
                m_liveInputs.push_back({.tick = baseTick + 20u, .isPress = true});
                m_liveInputs.push_back({.tick = baseTick + 31u, .isPress = false});
                break;
            case gdpp::core::RecoveryStrategy::AimUpperCorridor:
                m_activeTargetYBias = 36.f;
                m_liveInputs.push_back({.tick = baseTick + 1u, .isPress = true});
                m_liveInputs.push_back({.tick = baseTick + 15u, .isPress = false});
                break;
            case gdpp::core::RecoveryStrategy::AimLowerCorridor:
                m_activeTargetYBias = -36.f;
                m_liveInputs.push_back({.tick = baseTick + 1u, .isPress = false});
                break;
            case gdpp::core::RecoveryStrategy::ToggleOrbChoice:
                m_activeSkipOrbsBias = true;
                m_liveInputs.push_back({.tick = baseTick + 1u, .isPress = false});
                break;
            case gdpp::core::RecoveryStrategy::SustainedHold:
            default:
                m_liveInputs.push_back({.tick = baseTick + 1u, .isPress = true});
                m_liveInputs.push_back({.tick = baseTick + 35u, .isPress = false});
                break;
        }
        m_liveInputs = gdpp::core::sanitizeTickInputs(std::move(m_liveInputs));
    }

    bool InEngineSolver::tryBacktrack(PlayLayer* pl, uint32_t currentTick) {
        if (!pl) return false;
        const uint32_t survived = (currentTick > m_lastRestoreTick) ? (currentTick - m_lastRestoreTick) : 0u;
        auto dir = m_btController.requestBacktrack(m_renderFrameIndex, survived);

        if (auto poppedId = m_btController.takeLastPoppedCheckpointId(); poppedId.has_value()) {
            m_btCheckpoints.erase(*poppedId);
        }

        if (dir.kind == gdpp::core::BacktrackResultKind::RateLimitedThisFrame) {
            return true; // Yield frame cleanly (anti-cascade: max 1 restore/frame!)
        }
        if (dir.kind == gdpp::core::BacktrackResultKind::Exhausted) {
            return false;
        }

        auto it = m_btCheckpoints.find(dir.checkpointId);
        if (it == m_btCheckpoints.end()) {
            return false;
        }
        auto& stored = it->second;

        m_liveInputs = stored.prefixInputs;
        this->applyRecoveryStrategyToInputs(dir.strategy, dir.checkpointTick, stored.cp.holdingP1);

        m_activeBranchText = fmt::format(
            "Br {}/{} @ {:.0f}% ({})",
            dir.branchNumber,
            dir.totalBranches,
            dir.checkpointProgressPct,
            gdpp::core::recoveryStrategyName(dir.strategy)
        );
        m_currentDecisionText = "BACKTRACK";

        // Automatic 0% silent fast-forward escalation when Move/Spawn trigger drift causes quick deaths!
        if (dir.useFastForwardFromStart) {
            if (pl->m_checkpointArray) {
                pl->m_checkpointArray->removeAllObjects();
            }
            s_isStepping = true;
            pl->resetLevelFromStart();
            s_isStepping = false;
            m_branchDied = false;
            m_branchCompleted = false;
            m_rewindTargetTick = dir.checkpointTick;
            m_lastRestoreTick = dir.checkpointTick;
            this->setActivePlayback(m_liveInputs, 0u);
            m_stage = SolverStage::RewindingFastForward;
            return true;
        }

        this->restoreCheckpoint(pl, stored.cp);
        this->setActivePlayback(m_liveInputs, dir.checkpointTick);
        m_nextDecisionTick = dir.checkpointTick + 16u;
        return true;
    }

    void InEngineSolver::runInitStep(PlayLayer* pl) {
        if (!pl) return;
        pl->m_isTestMode = true;
        if (!pl->m_isPracticeMode) {
            s_isStepping = true;
            pl->togglePracticeMode(true);
            s_isStepping = false;
        }
        this->ensureGhostPlayers(pl);

        m_branchDied = false;
        m_branchCompleted = false;
        m_levelLengthX = safeLevelLength(pl);
        m_snapshot.levelEndX = m_levelLengthX;
        m_liveInputs.clear();
        m_btController.clear();
        m_btCheckpoints.clear();
        m_recentClickMarkers.clear();

        if (m_request.analyzeOnly) {
            m_bestInputs = m_request.seedInputs;
            m_pruneInputs = m_request.seedInputs;
            m_stage = SolverStage::CenteringWindows;
            m_centerCapturedCps = false;
            m_centerTrialRunning = false;
            m_centerIdx = 0;
            m_measuredActions.clear();
            this->setActivePlayback(m_pruneInputs, 0u);
            return;
        }

        if (m_request.startFromTick > 0u && !m_request.seedInputs.empty()) {
            this->setActivePlayback(m_request.seedInputs, 0u);
            m_stage = SolverStage::FastForwardSeed;
            return;
        }

        m_nextDecisionTick = currentTickOf(pl);
        m_lastRestoreTick = m_nextDecisionTick;
        m_stage = SolverStage::Solving;
    }

    void InEngineSolver::runFastForwardSeedStep(
        PlayLayer* pl,
        std::function<void(float)> const& origUpdate
    ) {
        const uint32_t tick = currentTickOf(pl);
        if (m_branchCompleted) {
            m_bestInputs = m_request.seedInputs;
            m_pruneInputs = m_bestInputs;
            m_stage = SolverStage::Pruning;
            return;
        }
        if (m_branchDied || tick >= m_request.startFromTick) {
            m_liveInputs.clear();
            for (auto const& inp : m_request.seedInputs) {
                if (inp.tick <= tick) m_liveInputs.push_back(inp);
            }
            m_bestInputs = m_liveInputs;
            m_bestX = pl->m_player1 ? pl->m_player1->getPositionX() : 0.f;
            if (!m_branchDied && tick >= 2u) {
                auto cp = this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2);
                if (cp.gdCp) {
                    const float pct = std::clamp((cp.x / std::max(1.f, m_levelLengthX)) * 100.f, 0.f, 100.f);
                    uint32_t id = m_btController.pushCheckpoint(cp.tick, pct);
                    m_btCheckpoints[id] = StoredBacktrackData{std::move(cp), m_liveInputs};
                }
            }
            m_lastRestoreTick = tick;
            m_nextDecisionTick = tick;
            m_branchDied = false;
            m_stage = SolverStage::Solving;
            return;
        }
        this->stepOneTick(pl, origUpdate);
    }

    void InEngineSolver::runRewindingFastForwardStep(
        PlayLayer* pl,
        std::function<void(float)> const& origUpdate
    ) {
        if (m_savePartialRequested) {
            m_savePartialRequested = false;
            m_pruneInputs = gdpp::core::sanitizeTickInputs(m_bestInputs);
            m_stage = SolverStage::FinalVerifyCapture;
            m_finalStarted = false;
            return;
        }
        const uint32_t tick = currentTickOf(pl);
        if (m_branchDied || tick >= m_rewindTargetTick) {
            m_branchDied = false;
            m_nextDecisionTick = tick + 12u;
            m_lastRestoreTick = tick;
            m_stage = SolverStage::Solving;
            return;
        }
        this->stepOneTick(pl, origUpdate);
    }

    void InEngineSolver::runSolvingStep(
        PlayLayer* pl,
        std::function<void(float)> const& origUpdate
    ) {
        if (m_savePartialRequested) {
            m_savePartialRequested = false;
            m_pruneInputs = gdpp::core::sanitizeTickInputs(m_bestInputs.empty() ? m_liveInputs : m_bestInputs);
            m_stage = SolverStage::FinalVerifyCapture;
            m_finalStarted = false;
            return;
        }

        const uint32_t tick = currentTickOf(pl);
        const float px = pl->m_player1 ? pl->m_player1->getPositionX() : 0.f;

        if (tick > m_strategyBiasUntilTick) {
            m_activeTargetYBias = 0.f;
            m_activeSkipOrbsBias = false;
        }

        if (px > m_bestX) {
            m_bestX = px;
            m_bestInputs = m_liveInputs;
        }

        if (m_branchCompleted || px >= m_levelLengthX - 10.f) {
            m_bestInputs = gdpp::core::sanitizeTickInputs(m_liveInputs);
            m_pruneInputs = m_bestInputs;
            this->releaseAllCheckpoints(pl);
            m_stage = SolverStage::Pruning;
            m_pruneCapturedMilestones = false;
            m_trialRunning = false;
            m_currentDecisionText = "PRUNE";
            m_activeBranchText.clear();
            return;
        }

        if (m_branchDied) {
            if (!this->tryBacktrack(pl, tick)) {
                m_pruneInputs = gdpp::core::sanitizeTickInputs(m_bestInputs);
                m_stage = SolverStage::FinalVerifyCapture;
                m_finalStarted = false;
            }
            return;
        }

        auto sensor = this->senseUpcoming(pl);
        const bool atMajorTransition = sensor.hasUpcomingPortal || sensor.hasUpcomingOrb;

        // Meaningful checkpoint spacing (~0.8s / 192 ticks, or right before portal/orb)
        if (m_btController.shouldSaveCheckpoint(tick, atMajorTransition)) {
            auto cp = this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2);
            if (cp.gdCp) {
                const float pct = std::clamp((cp.x / std::max(1.f, m_levelLengthX)) * 100.f, 0.f, 100.f);
                uint32_t id = m_btController.pushCheckpoint(cp.tick, pct);
                m_btCheckpoints[id] = StoredBacktrackData{std::move(cp), m_liveInputs};
                if (auto popped = m_btController.takeLastPoppedCheckpointId(); popped.has_value()) {
                    m_btCheckpoints.erase(*popped);
                }
            }
        }

        // Long-range anticipatory corridor scan + multi-step rollouts
        const bool needEval = (tick >= m_nextDecisionTick) || sensor.hasUpcomingOrb || sensor.hasUpcomingPortal;
        if (needEval && m_simPlayer1) {
            this->buildCorridorAhead(pl, sensor);

            const float curCps = computeLocalCps(m_liveInputs, tick);
            CandidatePlan coastPlan{
                .transitions = {},
                .isCoast = true,
                .targetYBias = m_activeTargetYBias,
                .pressCount = 0,
                .minHoldTicks = 0,
                .label = "COAST"
            };
            auto coastOut = this->rolloutCandidate(pl, coastPlan, ANTICIPATION_HORIZON_TICKS, curCps);

            auto plans = this->buildAnticipatoryCandidates(
                sensor, m_liveHoldingP1, coastOut.arc.died, coastOut.arc.survivedTicks
            );
            std::vector<PredictedArc> arcs;
            std::vector<gdpp::core::AnticipatoryRolloutMetrics> metrics;
            arcs.reserve(plans.size());
            metrics.reserve(plans.size());

            for (size_t i = 0; i < plans.size(); ++i) {
                if (i == 0) {
                    arcs.push_back(std::move(coastOut.arc));
                    metrics.push_back(coastOut.metrics);
                } else {
                    auto out = this->rolloutCandidate(pl, plans[i], ANTICIPATION_HORIZON_TICKS, curCps);
                    arcs.push_back(std::move(out.arc));
                    metrics.push_back(out.metrics);
                }
            }

            auto decision = gdpp::core::selectBestAnticipatoryOption(metrics, 30u);
            if (decision.bestIndex < arcs.size()) {
                arcs[decision.bestIndex].chosen = true;
            }
            m_lastPredictedArcs = std::move(arcs);

            auto const& chosenM = metrics[decision.bestIndex];
            m_lastLookaheadText = chosenM.survivedFullHorizon
                ? (chosenM.escapeProbeSurvived
                    ? fmt::format("LA: OK {}t", chosenM.survivedTicks)
                    : fmt::format("LA: TIGHT {}t", chosenM.survivedTicks))
                : fmt::format("LA: DANGER {}t", chosenM.survivedTicks);

            if (decision.allOptionsDieSoon && !m_btController.empty()) {
                if (this->tryBacktrack(pl, tick)) {
                    return;
                }
            }

            this->commitDecisionPlan(tick, plans[decision.bestIndex], m_liveHoldingP1);
        }

        this->stepOneTick(pl, origUpdate);
    }

    void InEngineSolver::runPruneStep(
        PlayLayer* pl,
        std::function<void(float)> const& origUpdate
    ) {
        if (m_savePartialRequested) {
            m_savePartialRequested = false;
            m_stage = SolverStage::FinalVerifyCapture;
            m_finalStarted = false;
            return;
        }

        if (!m_pruneCapturedMilestones) {
            if (m_milestones.empty()) {
                if (pl->m_checkpointArray) pl->m_checkpointArray->removeAllObjects();
                s_isStepping = true;
                pl->resetLevelFromStart();
                s_isStepping = false;
                m_branchDied = false;
                m_branchCompleted = false;
                this->setActivePlayback(m_pruneInputs, 0u);
                SavedCheckpoint zero;
                zero.tick = 0;
                m_milestones.push_back(std::move(zero));
            }
            if (m_branchDied || m_branchCompleted) {
                m_pruneCapturedMilestones = true;
                m_prunePairs.clear();
                for (size_t i = 0; i < m_pruneInputs.size(); ++i) {
                    if (!m_pruneInputs[i].isPress) continue;
                    uint32_t pTick = m_pruneInputs[i].tick;
                    uint32_t rTick = pTick;
                    for (size_t j = i + 1; j < m_pruneInputs.size(); ++j) {
                        if (!m_pruneInputs[j].isPress && m_pruneInputs[j].isPlayer2 == m_pruneInputs[i].isPlayer2) {
                            rTick = m_pruneInputs[j].tick;
                            break;
                        }
                    }
                    m_prunePairs.emplace_back(pTick, rTick);
                }
                m_pruneIdx = m_prunePairs.size();
                m_trialRunning = false;
                return;
            }
            this->stepOneTick(pl, origUpdate);
            const uint32_t newTick = currentTickOf(pl);
            if (newTick >= m_milestones.back().tick + PRUNE_MILESTONE_STRIDE && newTick >= 2u) {
                auto cp = this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2);
                if (cp.gdCp) m_milestones.push_back(std::move(cp));
            }
            return;
        }

        if (!m_trialRunning) {
            if (m_pruneIdx == 0) {
                m_milestones.clear();
                if (pl->m_checkpointArray) pl->m_checkpointArray->removeAllObjects();
                m_stage = SolverStage::CenteringWindows;
                m_centerCapturedCps = false;
                m_centerTrialRunning = false;
                m_centerIdx = 0;
                m_measuredActions.clear();
                m_currentDecisionText = "WINDOW";
                return;
            }
            auto [pTick, rTick] = m_prunePairs[--m_pruneIdx];

            m_trialInputs.clear();
            bool droppedP = false, droppedR = false;
            for (auto const& inp : m_pruneInputs) {
                if (!droppedP && inp.isPress && inp.tick == pTick) { droppedP = true; continue; }
                if (!droppedR && !inp.isPress && inp.tick == rTick && rTick > pTick) { droppedR = true; continue; }
                m_trialInputs.push_back(inp);
            }

            uint32_t targetStart = (pTick > 16u) ? (pTick - 16u) : 0u;
            SavedCheckpoint const* bestCp = &m_milestones.front();
            for (auto const& m : m_milestones) {
                if (m.tick <= targetStart) bestCp = &m;
                else break;
            }
            this->restoreCheckpoint(pl, *bestCp);
            this->setActivePlayback(m_trialInputs, bestCp->tick);
            m_trialEndTick = pTick + PRUNE_HORIZON_TICKS;
            m_trialRunning = true;
            return;
        }

        const uint32_t tick = currentTickOf(pl);
        if (m_branchDied) {
            m_trialRunning = false;
            return;
        }
        if (m_branchCompleted || tick >= m_trialEndTick) {
            m_pruneInputs = std::move(m_trialInputs);
            m_trialRunning = false;
            return;
        }
        this->stepOneTick(pl, origUpdate);
    }

    void InEngineSolver::runCenterWindowStep(
        PlayLayer* pl,
        std::function<void(float)> const& origUpdate
    ) {
        if (m_savePartialRequested) {
            m_savePartialRequested = false;
            m_stage = SolverStage::FinalVerifyCapture;
            m_finalStarted = false;
            return;
        }

        if (!m_centerCapturedCps) {
            if (m_fineCps.empty()) {
                if (pl->m_checkpointArray) pl->m_checkpointArray->removeAllObjects();
                s_isStepping = true;
                pl->resetLevelFromStart();
                s_isStepping = false;
                m_branchDied = false;
                m_branchCompleted = false;
                this->setActivePlayback(m_pruneInputs, 0u);
                SavedCheckpoint zero;
                zero.tick = 0;
                m_fineCps.push_back(std::move(zero));
            }
            if (m_branchDied || m_branchCompleted) {
                m_centerCapturedCps = true;
                m_centerIdx = 0;
                m_centerTrialRunning = false;
                m_measuredActions.clear();
                m_measuredActions.reserve(m_pruneInputs.size());
                return;
            }
            this->stepOneTick(pl, origUpdate);
            const uint32_t newTick = currentTickOf(pl);
            if (newTick >= m_fineCps.back().tick + 120u && newTick >= 2u) {
                auto cp = this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2);
                if (cp.gdCp) m_fineCps.push_back(std::move(cp));
            }
            return;
        }

        if (m_centerIdx >= m_pruneInputs.size()) {
            m_fineCps.clear();
            if (pl->m_checkpointArray) pl->m_checkpointArray->removeAllObjects();
            m_stage = SolverStage::FinalVerifyCapture;
            m_finalStarted = false;
            m_currentDecisionText = "VERIFY";
            return;
        }

        auto launchProbe = [&](uint32_t candidateTick) {
            m_centerCandidate = m_pruneInputs;
            m_centerCandidate[m_centerIdx].tick = candidateTick;
            m_centerCandidate = gdpp::core::sanitizeTickInputs(std::move(m_centerCandidate));

            const uint32_t origTick = m_pruneInputs[m_centerIdx].tick;
            const uint32_t checkStart = std::min(origTick, candidateTick);
            const uint32_t targetStart = (checkStart > 16u) ? (checkStart - 16u) : 0u;

            SavedCheckpoint const* bestCp = &m_fineCps.front();
            for (auto const& c : m_fineCps) {
                if (c.tick <= targetStart) bestCp = &c;
                else break;
            }
            this->restoreCheckpoint(pl, *bestCp);
            this->setActivePlayback(m_centerCandidate, bestCp->tick);
            m_centerTrialEndTick = std::max(origTick, candidateTick) + WINDOW_HORIZON_TICKS;
            m_centerTrialRunning = true;
        };

        auto commitAction = [&](uint16_t windowTicks) {
            auto const& inp = m_pruneInputs[m_centerIdx];
            gdpp::core::ActionWindow aw;
            aw.tick = inp.tick;
            aw.isPress = inp.isPress;
            aw.windowTicks = std::max<uint16_t>(1u, windowTicks);
            aw.windowMs = static_cast<float>(static_cast<double>(aw.windowTicks) * (1000.0 / gdpp::core::PHYSICS_TPS));
            aw.localCps = computeLocalCps(m_pruneInputs, inp.tick);
            SavedCheckpoint const* nearCp = &m_fineCps.front();
            for (auto const& c : m_fineCps) {
                if (c.tick <= inp.tick) nearCp = &c;
                else break;
            }
            aw.xPos = nearCp->x;
            m_measuredActions.push_back(aw);
            ++m_centerIdx;
            m_centerPhase = CenterPhase::ProbeEarly;
            m_probeLo = 0;
            m_probeHi = 0;
            m_earlyMargin = 0;
            m_lateMargin = 0;
        };

        if (!m_centerTrialRunning) {
            const uint32_t origTick = m_pruneInputs[m_centerIdx].tick;
            if (m_centerPhase == CenterPhase::ProbeEarly) {
                if (m_probeHi == 0) {
                    uint32_t bound = std::min<uint32_t>(WINDOW_MAX_PERTURB_TICKS, origTick);
                    if (m_centerIdx > 0 && origTick > m_pruneInputs[m_centerIdx - 1].tick + 1u) {
                        bound = std::min<uint32_t>(bound, origTick - m_pruneInputs[m_centerIdx - 1].tick - 1u);
                    } else if (m_centerIdx > 0) {
                        bound = 0;
                    }
                    m_probeLo = 0;
                    m_probeHi = static_cast<uint16_t>(bound);
                }
                if (m_probeHi <= m_probeLo) {
                    m_earlyMargin = m_probeLo;
                    m_centerPhase = CenterPhase::ProbeLate;
                    m_probeLo = 0;
                    m_probeHi = 0;
                    return;
                }
                m_probeMid = static_cast<uint16_t>((m_probeLo + m_probeHi + 1u) / 2u);
                launchProbe(origTick - m_probeMid);
                return;
            }
            if (m_centerPhase == CenterPhase::ProbeLate) {
                if (m_probeHi == 0) {
                    uint32_t bound = WINDOW_MAX_PERTURB_TICKS;
                    if (m_centerIdx + 1 < m_pruneInputs.size() &&
                        m_pruneInputs[m_centerIdx + 1].tick > origTick + 1u) {
                        bound = std::min<uint32_t>(bound, m_pruneInputs[m_centerIdx + 1].tick - origTick - 1u);
                    } else if (m_centerIdx + 1 < m_pruneInputs.size()) {
                        bound = 0;
                    }
                    m_probeLo = 0;
                    m_probeHi = static_cast<uint16_t>(bound);
                }
                if (m_probeHi <= m_probeLo) {
                    m_lateMargin = m_probeLo;
                    const int32_t delta = (static_cast<int32_t>(m_lateMargin) - static_cast<int32_t>(m_earlyMargin)) / 2;
                    if (std::abs(delta) >= 2 && !m_request.analyzeOnly) {
                        m_targetShiftTick = static_cast<uint32_t>(
                            std::max<int64_t>(0, static_cast<int64_t>(origTick) + delta)
                        );
                        m_centerPhase = CenterPhase::VerifyShift;
                        launchProbe(m_targetShiftTick);
                        return;
                    }
                    commitAction(static_cast<uint16_t>(m_earlyMargin + m_lateMargin + 1u));
                    return;
                }
                m_probeMid = static_cast<uint16_t>((m_probeLo + m_probeHi + 1u) / 2u);
                launchProbe(origTick + m_probeMid);
                return;
            }
            return;
        }

        const uint32_t tick = currentTickOf(pl);
        if (!m_branchDied && !m_branchCompleted && tick < m_centerTrialEndTick) {
            this->stepOneTick(pl, origUpdate);
            return;
        }

        const bool survived = !m_branchDied;
        m_centerTrialRunning = false;

        if (m_centerPhase == CenterPhase::VerifyShift) {
            if (survived) {
                m_pruneInputs[m_centerIdx].tick = m_targetShiftTick;
            }
            commitAction(static_cast<uint16_t>(m_earlyMargin + m_lateMargin + 1u));
            return;
        }
        if (survived) {
            m_probeLo = m_probeMid;
        } else {
            m_probeHi = static_cast<uint16_t>(m_probeMid - 1u);
        }
    }

    void InEngineSolver::captureVisualSnapshotFrame(PlayLayer* pl, uint32_t tick, bool alive) {
        if (!pl || !pl->m_player1) return;

        gdpp::core::TrajectorySample s;
        s.tick = tick;
        s.x = pl->m_player1->getPositionX();
        s.y = pl->m_player1->getPositionY();
        s.vy = static_cast<float>(pl->m_player1->m_yVelocity);
        s.rotation = pl->m_player1->getRotation();
        s.mode = detectMode(pl->m_player1);
        s.speedMult = std::max(0.5f, static_cast<float>(pl->m_player1->m_playerSpeed));
        s.isUpsideDown = pl->m_player1->m_isUpsideDown;
        s.isMini = (pl->m_player1->m_vehicleSize < 0.8f);
        s.isHolding = m_liveHoldingP1;
        s.isDual = pl->m_gameState.m_isDualMode;
        if (s.isDual && pl->m_player2) {
            s.p2x = pl->m_player2->getPositionX();
            s.p2y = pl->m_player2->getPositionY();
        }
        s.alive = alive;
        m_snapshot.trajectory.push_back(s);

        if ((tick % 6u) != 0u && alive) return;
        const int32_t secCount = pl->m_sections.empty() ? 0 : static_cast<int32_t>(pl->m_sections.size());
        for (int32_t i = std::max(0, pl->m_leftSectionIndex);
             i <= pl->m_rightSectionIndex && i < secCount; ++i) {
            auto* leftSec = pl->m_sections[i];
            if (!leftSec) continue;
            const int32_t leftSize = static_cast<int32_t>(leftSec->size());
            for (int32_t j = std::max(0, pl->m_bottomSectionIndex);
                 j <= pl->m_topSectionIndex && j < leftSize; ++j) {
                auto* sec = leftSec->at(j);
                if (!sec) continue;
                const int32_t sz = pl->m_sectionSizes[i]->at(j);
                for (int32_t k = 0; k < sz; ++k) {
                    auto* obj = sec->at(k);
                    if (!obj || obj == pl->m_player1 || obj == pl->m_player2 || obj == pl->m_anticheatSpike) continue;
                    if (obj->m_objectType == GameObjectType::Decoration || !obj->m_isActivated || obj->m_isGroupDisabled) {
                        continue;
                    }
                    const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
                    if (m_capturedObjects.contains(key)) continue;
                    if (m_snapshot.hitboxes.size() >= 18000u) return;

                    auto cls = gdpp::core::classifyObject(obj->m_objectID);
                    auto rect = obj->getObjectRect();
                    gdpp::core::VisualHitbox hb;
                    hb.objectId = static_cast<int32_t>(obj->m_objectID);
                    hb.minX = rect.getMinX();
                    hb.minY = rect.getMinY();
                    hb.maxX = rect.getMaxX();
                    hb.maxY = rect.getMaxY();
                    hb.cx = obj->getPositionX();
                    hb.cy = obj->getPositionY();

                    if (obj->m_objectType == GameObjectType::Hazard ||
                        obj->m_objectType == GameObjectType::AnimatedHazard) {
                        if (float r = objectRadiusOf(obj); r > 0.f) {
                            hb.kind = gdpp::core::VisualHitboxKind::HazardCircle;
                            hb.radius = r;
                        } else if (auto* ob = obj->m_orientedBox) {
                            hb.kind = gdpp::core::VisualHitboxKind::HazardOBB;
                            hb.polyCount = 4;
                            for (size_t vi = 0; vi < 4; ++vi) {
                                hb.poly[vi * 2] = ob->m_corners[vi].x;
                                hb.poly[vi * 2 + 1] = ob->m_corners[vi].y;
                            }
                        } else {
                            hb.kind = gdpp::core::VisualHitboxKind::HazardRect;
                        }
                    } else if (obj->m_objectType == GameObjectType::Solid) {
                        hb.kind = obj->m_isPassable
                            ? gdpp::core::VisualHitboxKind::Passable
                            : gdpp::core::VisualHitboxKind::Solid;
                    } else if (obj->m_objectType == GameObjectType::Slope) {
                        hb.kind = gdpp::core::VisualHitboxKind::Slope;
                        hb.subType = static_cast<uint8_t>(obj->m_slopeDirection);
                        hb.polyCount = 3;
                        CCPoint p0{rect.getMinX(), rect.getMinY()};
                        CCPoint p1{rect.getMinX(), rect.getMaxY()};
                        CCPoint p2{rect.getMaxX(), rect.getMinY()};
                        CCPoint tr{rect.getMaxX(), rect.getMaxY()};
                        switch (obj->m_slopeDirection) {
                            case 0: case 7: p1 = tr; break;
                            case 1: case 5: p0 = tr; break;
                            case 3: case 6: p2 = tr; break;
                            default: break;
                        }
                        hb.poly = {p0.x, p0.y, p1.x, p1.y, p2.x, p2.y, 0.f, 0.f};
                    } else if (cls.category == gdpp::core::ObjectCategory::Orb) {
                        hb.kind = gdpp::core::VisualHitboxKind::Orb;
                        hb.subType = static_cast<uint8_t>(cls.orbType);
                        hb.radius = std::max(14.f, objectRadiusOf(obj));
                    } else if (cls.category == gdpp::core::ObjectCategory::Pad) {
                        hb.kind = gdpp::core::VisualHitboxKind::Pad;
                        hb.subType = static_cast<uint8_t>(cls.padType);
                    } else if (cls.category == gdpp::core::ObjectCategory::Portal) {
                        hb.kind = gdpp::core::VisualHitboxKind::Portal;
                        hb.subType = static_cast<uint8_t>(cls.portalType);
                    } else {
                        continue;
                    }

                    m_capturedObjects.insert(key);
                    m_snapshot.hitboxes.push_back(hb);
                }
            }
        }
    }

    void InEngineSolver::runFinalVerifyStep(
        PlayLayer* pl,
        std::function<void(float)> const& origUpdate
    ) {
        if (!m_finalStarted) {
            m_finalStarted = true;
            m_pruneInputs = gdpp::core::sanitizeTickInputs(std::move(m_pruneInputs));
            m_snapshot.trajectory.clear();
            m_snapshot.hitboxes.clear();
            m_capturedObjects.clear();
            m_lastPredictedArcs.clear();
            m_corridorGuidePoints.clear();
            m_corridorPinches.clear();

            if (pl->m_checkpointArray) pl->m_checkpointArray->removeAllObjects();
            s_isStepping = true;
            pl->resetLevelFromStart();
            s_isStepping = false;

            m_branchDied = false;
            m_branchCompleted = false;
            m_liveHoldingP1 = false;
            m_liveHoldingP2 = false;
            this->setActivePlayback(m_pruneInputs, 0u);
            this->captureVisualSnapshotFrame(pl, 0u, true);
            return;
        }

        const uint32_t tick = currentTickOf(pl);
        if (m_branchDied || m_branchCompleted || tick > 60000u) {
            this->captureVisualSnapshotFrame(pl, tick, !m_branchDied);
            const bool verified = m_branchCompleted && !m_branchDied;
            this->finalizeAndFinish(pl, verified, verified ? "verified" : "partial");
            return;
        }

        this->stepOneTick(pl, origUpdate);
        const uint32_t newTick = currentTickOf(pl);
        if ((newTick % 2u) == 0u) {
            this->captureVisualSnapshotFrame(pl, newTick, true);
        }

        for (auto& aw : m_measuredActions) {
            if (aw.tick <= newTick && aw.xPos <= 0.f && pl->m_player1) {
                aw.xPos = pl->m_player1->getPositionX();
                aw.mode = detectMode(pl->m_player1);
                aw.speedMult = std::max(0.5f, static_cast<float>(pl->m_player1->m_playerSpeed));
            }
        }
    }

    void InEngineSolver::finalizeAndFinish(
        PlayLayer* pl,
        bool verified,
        std::string confidence
    ) {
        gdpp::core::StrainEngine strain;
        gdpp::core::StrainProfileMeta meta{
            .levelId = m_request.levelId,
            .levelVersion = m_request.levelVersion,
            .starsCount = m_request.starsCount,
            .levelLengthX = m_levelLengthX,
            .usedMacroFallback = m_request.analyzeOnly,
            .inhumanFlag = false,
            .solverConfidence = std::move(confidence),
            .sourceInputs = m_pruneInputs
        };

        auto profile = strain.computeProfile(std::move(m_measuredActions), meta);
        gdpp::core::SessionManager::get().cacheProfile(profile);
        gdpp::core::SessionManager::get().cacheVisualSnapshot(std::move(m_snapshot));
        gdpp::core::SessionManager::get().setPendingPostScanAction(
            m_request.levelId, m_request.openEditorOnFinish
        );

        if (verified && gdpp::net::SupabaseClient::isConfigured() &&
            profile.levelId > 0 && profile.isRated()) {
            gdpp::net::SupabaseClient::uploadLevelProfile(profile, m_request.levelName);
        }

        auto onFinish = std::move(m_onFinish);
        const bool openEditor = m_request.openEditorOnFinish;
        this->shutdown(pl);
        m_stage = SolverStage::Done;
        m_finishedFired = true;
        if (onFinish) {
            onFinish(true, openEditor);
        }
    }

    void InEngineSolver::refreshOverlay(PlayLayer* pl) {
        if (!m_overlay) return;
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration<double>(now - m_lastOverlayUpdate).count() < 0.06 &&
            m_stage != SolverStage::Done) {
            return;
        }
        m_lastOverlayUpdate = now;

        ScanOverlayState st;
        st.elapsedSec = std::chrono::duration<double>(now - m_startTime).count();
        st.speedMode = static_cast<int>(m_speedMode);
        st.showHitboxes = m_showHitboxes;
        st.backtrackCount = m_btController.totalBacktracks();
        st.clickCount = static_cast<uint32_t>(
            std::count_if(m_liveInputs.begin(), m_liveInputs.end(), [](auto const& i) { return i.isPress; })
        );
        st.lookaheadText = m_lastLookaheadText;
        st.branchText = m_activeBranchText;

        const float livePct = (pl && pl->m_player1)
            ? std::clamp((pl->m_player1->getPositionX() / std::max(1.f, m_levelLengthX)) * 100.f, 0.f, 100.f)
            : 0.f;
        const float bestPct = std::clamp((m_bestX / std::max(1.f, m_levelLengthX)) * 100.f, 0.f, 100.f);

        switch (m_stage) {
            case SolverStage::Init:
            case SolverStage::FastForwardSeed:
                st.stageText = "Stage 1/4: Starting";
                st.decisionText = "INIT";
                st.progressPct = livePct;
                st.allowSavePartial = false;
                break;
            case SolverStage::RewindingFastForward:
                st.stageText = "Rewinding Exact Triggers";
                st.decisionText = "BACKTRACK";
                st.progressPct = bestPct;
                st.allowSavePartial = true;
                break;
            case SolverStage::Solving:
                st.stageText = "Stage 1/4: Solving";
                st.decisionText = m_currentDecisionText;
                st.progressPct = std::max(livePct, bestPct);
                st.allowSavePartial = !m_bestInputs.empty() || !m_liveInputs.empty();
                break;
            case SolverStage::Pruning:
                st.stageText = "Stage 2/4: Pruning";
                st.decisionText = "PRUNE";
                st.progressPct = m_prunePairs.empty()
                    ? 100.f
                    : (1.f - static_cast<float>(m_pruneIdx) / static_cast<float>(m_prunePairs.size())) * 100.f;
                st.allowSavePartial = true;
                break;
            case SolverStage::CenteringWindows:
                st.stageText = "Stage 3/4: Windows";
                st.decisionText = "WINDOW";
                st.progressPct = m_pruneInputs.empty()
                    ? 100.f
                    : (static_cast<float>(m_centerIdx) / static_cast<float>(m_pruneInputs.size())) * 100.f;
                st.allowSavePartial = true;
                break;
            case SolverStage::FinalVerifyCapture:
                st.stageText = "Stage 4/4: Verifying";
                st.decisionText = "VERIFY";
                st.progressPct = livePct;
                st.allowSavePartial = false;
                break;
            default:
                break;
        }
        m_overlay->updateState(st);
    }

    void InEngineSolver::stepFrameBudget(
        PlayLayer* pl,
        std::function<void(float dt)> const& callOriginalUpdate
    ) {
        if (!pl || !this->isRunning()) return;
        ++m_renderFrameIndex;

        if (m_cancelRequested) {
            auto onFinish = std::move(m_onFinish);
            this->shutdown(pl);
            m_stage = SolverStage::Done;
            m_finishedFired = true;
            if (onFinish) {
                onFinish(false, false);
            }
            return;
        }

        uint32_t maxTicksPerFrame = 16u;
        double budgetMs = 10.5;
        switch (m_speedMode) {
            case SolverSpeedMode::Watch1x:
                maxTicksPerFrame = 4u;
                budgetMs = 6.0;
                break;
            case SolverSpeedMode::Fast4x:
                maxTicksPerFrame = 16u;
                budgetMs = 10.5;
                break;
            case SolverSpeedMode::Max:
                maxTicksPerFrame = 250u;
                budgetMs = 13.0;
                break;
        }

        const auto budgetStart = std::chrono::steady_clock::now();
        uint32_t iterations = 0;

        while (this->isRunning() && !m_cancelRequested && !m_finishedFired) {
            switch (m_stage) {
                case SolverStage::Init:
                    this->runInitStep(pl);
                    break;
                case SolverStage::FastForwardSeed:
                    this->runFastForwardSeedStep(pl, callOriginalUpdate);
                    break;
                case SolverStage::RewindingFastForward:
                    this->runRewindingFastForwardStep(pl, callOriginalUpdate);
                    break;
                case SolverStage::Solving:
                    this->runSolvingStep(pl, callOriginalUpdate);
                    break;
                case SolverStage::Pruning:
                    this->runPruneStep(pl, callOriginalUpdate);
                    break;
                case SolverStage::CenteringWindows:
                    this->runCenterWindowStep(pl, callOriginalUpdate);
                    break;
                case SolverStage::FinalVerifyCapture:
                    this->runFinalVerifyStep(pl, callOriginalUpdate);
                    break;
                default:
                    return;
            }

            ++iterations;
            const double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - budgetStart
            ).count();
            if (iterations >= maxTicksPerFrame || elapsedMs >= budgetMs) {
                break;
            }
        }

        if (this->isRunning() && !m_finishedFired) {
            this->refreshOverlay(pl);
        }
    }

} // namespace gdpp::solver
