#include "InEngineSolver.hpp"

#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/RouteHumanizer.hpp"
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

    namespace {
        constexpr float FIXED_DT = 1.f / static_cast<float>(gdpp::core::PHYSICS_TPS);
        constexpr float SLICE_WIDTH_X = 90.f;
        constexpr size_t MAX_NODES_PER_SLICE = 6;
        constexpr int32_t MAX_ACTIVE_SLICE_WINDOW = 16;
        constexpr uint32_t DEFAULT_BRANCH_HORIZON = 48u;
        constexpr uint32_t PRUNE_HORIZON_TICKS = 720u;
        constexpr uint32_t WINDOW_HORIZON_TICKS = 360u;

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

        bool buttonStateAt(std::vector<gdpp::core::TickInput> const& inputs, uint32_t tick, bool p2) noexcept {
            bool held = false;
            for (auto const& inp : inputs) {
                if (inp.tick > tick) break;
                if (inp.isPlayer2 == p2) {
                    held = inp.isPress;
                }
            }
            return held;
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

        float objectRadiusOf(GameObject const* obj) noexcept {
            if (!obj) return 0.f;
            return std::max(obj->m_scaleX, obj->m_scaleY) * obj->m_objectRadius;
        }
    } // namespace

    void InEngineSolver::begin(
        PlayLayer* pl,
        gdpp::core::InEngineScanRequest request,
        ClickSimulateFn simulateClick,
        ScanOverlayLayer* overlay,
        FinishCallback onFinish
    ) {
        this->shutdown();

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
        m_totalTicksStepped = 0;
        m_ticksSinceHud = 0;
        m_lastTicksPerSec = 0;
        m_branchDied = false;
        m_branchCompleted = false;
        m_savePartialRequested = false;
        m_cancelRequested = false;
        m_finishedFired = false;
        m_stage = SolverStage::Init;

        log::info(
            "InEngineSolver started: level={} (analyzeOnly={}, startFromTick={}, seeds={})",
            m_request.levelId,
            m_request.analyzeOnly,
            m_request.startFromTick,
            m_request.seedInputs.size()
        );
    }

    void InEngineSolver::shutdown() {
        s_isStepping = false;
        m_stage = SolverStage::Idle;
        m_overlay = nullptr;
        this->releaseAllCheckpoints();
        m_playbackInputs.clear();
        m_bestInputs.clear();
        m_pruneInputs.clear();
        m_prunePairs.clear();
        m_trialInputs.clear();
        m_measuredActions.clear();
        m_centerCandidate.clear();
        m_pendingCandidates.clear();
        m_capturedObjects.clear();
        m_hasActiveBranch = false;
    }

    void InEngineSolver::releaseAllCheckpoints() {
        m_slices.clear();
        m_milestones.clear();
        m_fineCps.clear();
        m_activeBaseNode = SearchNode{};
    }

    void InEngineSolver::requestSavePartial() {
        if (!this->isRunning()) return;
        m_savePartialRequested = true;
    }

    void InEngineSolver::requestCancel() {
        if (!this->isRunning()) return;
        m_cancelRequested = true;
    }

    void InEngineSolver::notifyBranchDied(PlayerObject* /*player*/, GameObject* /*obj*/) {
        m_branchDied = true;
    }

    void InEngineSolver::notifyBranchCompleted() {
        m_branchCompleted = true;
    }

    void InEngineSolver::onProcessQueuedButtons(GJBaseGameLayer* bgl) {
        if (!bgl || !this->isRunning() || !m_simulateClick) {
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
        ++m_totalTicksStepped;
        ++m_ticksSinceHud;
    }

    InEngineSolver::SavedCheckpoint InEngineSolver::captureCheckpoint(
        PlayLayer* pl,
        bool holdP1,
        bool holdP2
    ) {
        SavedCheckpoint sc;
        if (!pl) return sc;
        s_isStepping = true;
        auto* cp = pl->createCheckpoint();
        s_isStepping = false;
        if (cp) {
            // Immediately hide & detach the physical green diamond so search stays invisible/clean.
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
            sc.tick = currentTickOf(pl);
            sc.x = pl->m_player1 ? pl->m_player1->getPositionX() : 0.f;
            sc.y = pl->m_player1 ? pl->m_player1->getPositionY() : 15.f;
            sc.holdingP1 = holdP1;
            sc.holdingP2 = holdP2;
        }
        return sc;
    }

    void InEngineSolver::syncHoldState(PlayLayer* pl, bool holdP1, bool holdP2) {
        if (!pl || !pl->m_player1) return;
        // Release first so restored branches never get stuck holding from a prior branch.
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

    void InEngineSolver::restoreCheckpoint(PlayLayer* pl, SavedCheckpoint const& cp) {
        if (!pl || !cp.gdCp) return;
        s_isStepping = true;
        pl->loadFromCheckpoint(cp.gdCp);
        cp.fixData.apply(
            pl->m_player1,
            pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr,
            pl
        );
        this->syncHoldState(pl, cp.holdingP1, cp.holdingP2);
        s_isStepping = false;
        m_branchDied = false;
        m_branchCompleted = false;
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

    void InEngineSolver::pruneFrontierMemory() {
        if (m_slices.empty()) return;
        const int32_t rightmost = m_slices.rbegin()->first;
        const int32_t minKeep = rightmost - MAX_ACTIVE_SLICE_WINDOW;
        for (auto it = m_slices.begin(); it != m_slices.end();) {
            if (it->first < minKeep) {
                it = m_slices.erase(it);
            } else {
                ++it;
            }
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
        info.playerX = p1->getPositionX();
        info.playerY = p1->getPositionY();
        info.isUpsideDown = p1->m_isUpsideDown;
        info.isOnGround = p1->m_isOnGround;
        info.isDual = pl->m_gameState.m_isDualMode;
        info.speedMult = std::max(0.5f, static_cast<float>(p1->m_playerSpeed));

        float nearestOrbDist = std::numeric_limits<float>::max();
        float ceilingHazardY = info.playerY + 120.f;
        float floorHazardY = std::max(15.f, info.playerY - 120.f);
        float minClear = 120.f;
        bool sawCeiling = false;
        bool sawFloor = false;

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
                        if (dx >= -12.f && dx < nearestOrbDist) {
                            nearestOrbDist = dx;
                            info.hasUpcomingOrb = true;
                            info.nextOrbX = ox;
                            info.nextOrbY = oy;
                            info.nextOrbIsDash = (cls.orbType == gdpp::core::OrbType::GreenDash ||
                                                  cls.orbType == gdpp::core::OrbType::PinkDash);
                        }
                    } else if (obj->m_objectType == GameObjectType::Hazard ||
                               obj->m_objectType == GameObjectType::AnimatedHazard ||
                               cls.category == gdpp::core::ObjectCategory::Hazard) {
                        info.hasUpcomingHazard = true;
                        const float dx = std::max(0.f, ox - info.playerX);
                        const float dy = oy - info.playerY;
                        const float dist = std::sqrt(dx * dx + dy * dy);
                        minClear = std::min(minClear, dist);
                        if (ox >= info.playerX + 5.f && ox <= info.playerX + 180.f) {
                            if (oy > info.playerY) {
                                ceilingHazardY = std::min(ceilingHazardY, oy);
                                sawCeiling = true;
                            } else {
                                floorHazardY = std::max(floorHazardY, oy);
                                sawFloor = true;
                            }
                        }
                    }
                }
            }
        }

        if (sawCeiling && sawFloor && ceilingHazardY > floorHazardY + 12.f) {
            info.corridorCenterY = 0.5f * (ceilingHazardY + floorHazardY);
        } else if (sawCeiling) {
            info.corridorCenterY = ceilingHazardY - 55.f;
        } else if (sawFloor) {
            info.corridorCenterY = floorHazardY + 55.f;
        } else {
            info.corridorCenterY = info.playerY;
        }
        info.minHazardClearance = minClear;
        return info;
    }

    std::vector<InEngineSolver::CandidateAction> InEngineSolver::generateCandidates(
        SensorInfo const& sensor,
        uint32_t currentTick,
        bool currentlyHolding,
        bool fineMode
    ) const {
        std::vector<CandidateAction> out;
        auto pushAction = [&](std::vector<gdpp::core::TickInput> delta, uint32_t dur, uint32_t micro = 0) {
            out.push_back(CandidateAction{std::move(delta), dur, micro});
        };

        // 1. Always try Coast (no new input) first to strongly favor minimal human clicks!
        pushAction({}, DEFAULT_BRANCH_HORIZON, 0);

        if (currentlyHolding) {
            // Try releasing at natural intervals
            if (fineMode) {
                for (uint32_t off : {1u, 3u, 6u, 12u, 22u}) {
                    pushAction({{.tick = currentTick + off, .isPress = false}}, DEFAULT_BRANCH_HORIZON, off < 8u ? 1u : 0u);
                }
            } else {
                for (uint32_t off : {8u, 18u, 32u}) {
                    pushAction({{.tick = currentTick + off, .isPress = false}}, DEFAULT_BRANCH_HORIZON, 0u);
                }
            }
        }

        // 2. Targeted orb timings when approaching an orb
        if (sensor.hasUpcomingOrb) {
            const float dx = std::max(0.f, sensor.nextOrbX - sensor.playerX);
            const float speedUnitsPerSec = 311.58f * std::clamp(sensor.speedMult, 0.5f, 2.0f);
            const uint32_t etaTicks = static_cast<uint32_t>(std::round((dx / speedUnitsPerSec) * 240.0));
            std::array<int32_t, 3> orbOffsets = fineMode
                ? std::array<int32_t, 3>{-6, 0, 6}
                : std::array<int32_t, 3>{-8, 0, 8};
            for (int32_t delta : orbOffsets) {
                const uint32_t pressTick = static_cast<uint32_t>(
                    std::max<int32_t>(static_cast<int32_t>(currentTick), static_cast<int32_t>(currentTick + etaTicks) + delta)
                );
                const uint32_t holdDur = sensor.nextOrbIsDash ? 34u : 12u;
                std::vector<gdpp::core::TickInput> seq;
                if (currentlyHolding) {
                    seq.push_back({.tick = currentTick, .isPress = false});
                }
                seq.push_back({.tick = pressTick, .isPress = true});
                seq.push_back({.tick = pressTick + holdDur, .isPress = false});
                pushAction(std::move(seq), std::max(DEFAULT_BRANCH_HORIZON, etaTicks + holdDur + 16u), 0u);
            }
        }

        // 3. Gamemode-specific human-intended primitives
        if (sensor.mode == gdpp::core::PlayerMode::Robot) {
            for (uint32_t holdDur : {10u, 22u, 38u, 55u}) {
                std::vector<gdpp::core::TickInput> seq;
                if (!currentlyHolding) {
                    seq.push_back({.tick = currentTick + 2u, .isPress = true});
                }
                seq.push_back({.tick = currentTick + 2u + holdDur, .isPress = false});
                pushAction(std::move(seq), std::max(DEFAULT_BRANCH_HORIZON, holdDur + 16u), 0u);
            }
        } else if (sensor.isShipLike) {
            const bool wantUp = (sensor.playerY < sensor.corridorCenterY - 4.f) != sensor.isUpsideDown;
            const std::vector<uint32_t> holdDurs = fineMode
                ? std::vector<uint32_t>{6u, 14u, 24u, 38u}
                : std::vector<uint32_t>{12u, 26u, 42u};
            if (wantUp && !currentlyHolding) {
                for (uint32_t d : holdDurs) {
                    pushAction(
                        {{.tick = currentTick, .isPress = true}, {.tick = currentTick + d, .isPress = false}},
                        DEFAULT_BRANCH_HORIZON, d < 8u ? 1u : 0u
                    );
                }
                pushAction({{.tick = currentTick, .isPress = true}}, DEFAULT_BRANCH_HORIZON, 0u);
            } else if (!wantUp && currentlyHolding) {
                for (uint32_t d : holdDurs) {
                    pushAction(
                        {{.tick = currentTick, .isPress = false}, {.tick = currentTick + d, .isPress = true}},
                        DEFAULT_BRANCH_HORIZON, d < 8u ? 1u : 0u
                    );
                }
                pushAction({{.tick = currentTick, .isPress = false}}, DEFAULT_BRANCH_HORIZON, 0u);
            } else {
                // Alternate exploratory arc
                pushAction(
                    {{.tick = currentTick, .isPress = !currentlyHolding},
                     {.tick = currentTick + 18u, .isPress = currentlyHolding}},
                    DEFAULT_BRANCH_HORIZON, 0u
                );
            }
        } else {
            // Cube / Ball / UFO / Spider discrete timings
            std::vector<uint32_t> offsets = fineMode
                ? std::vector<uint32_t>{0u, 2u, 4u, 8u, 12u, 18u, 26u}
                : std::vector<uint32_t>{0u, 8u, 16u, 26u};
            for (uint32_t off : offsets) {
                std::vector<gdpp::core::TickInput> seq;
                if (currentlyHolding) {
                    seq.push_back({.tick = currentTick + off, .isPress = false});
                    seq.push_back({.tick = currentTick + off + 4u, .isPress = true});
                    seq.push_back({.tick = currentTick + off + 16u, .isPress = false});
                    pushAction(std::move(seq), DEFAULT_BRANCH_HORIZON, 1u);
                } else {
                    seq.push_back({.tick = currentTick + off, .isPress = true});
                    seq.push_back({.tick = currentTick + off + 12u, .isPress = false});
                    pushAction(std::move(seq), DEFAULT_BRANCH_HORIZON, 0u);
                }
            }
        }

        return out;
    }

    void InEngineSolver::runInitStep(
        PlayLayer* pl,
        std::function<void(float)> const& /*origUpdate*/
    ) {
        if (!pl) return;
        pl->m_isTestMode = true;
        if (!pl->m_isPracticeMode) {
            s_isStepping = true;
            pl->togglePracticeMode(true);
            s_isStepping = false;
        }
        s_isStepping = true;
        pl->resetLevelFromStart();
        s_isStepping = false;

        m_branchDied = false;
        m_branchCompleted = false;
        m_liveHoldingP1 = false;
        m_liveHoldingP2 = false;
        m_levelLengthX = safeLevelLength(pl);
        m_snapshot.levelEndX = m_levelLengthX;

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

        // Capture root checkpoint at tick 0
        SearchNode root;
        root.cp = this->captureCheckpoint(pl, false, false);
        root.score = 0.f;
        m_slices[0].push_back(std::move(root));
        m_stage = SolverStage::Searching;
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
            // Seed root at current surviving position (trimmed to tick)
            std::vector<gdpp::core::TickInput> prefix;
            for (auto const& inp : m_request.seedInputs) {
                if (inp.tick <= tick) prefix.push_back(inp);
            }
            SearchNode root;
            root.cp = this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2);
            root.inputs = std::move(prefix);
            root.totalClicks = static_cast<uint32_t>(
                std::count_if(root.inputs.begin(), root.inputs.end(), [](auto const& i) { return i.isPress; })
            );
            const int32_t sliceKey = static_cast<int32_t>(root.cp.x / SLICE_WIDTH_X);
            m_bestX = std::max(m_bestX, root.cp.x);
            m_bestInputs = root.inputs;
            m_slices[sliceKey].push_back(std::move(root));
            m_stage = SolverStage::Searching;
            return;
        }
        this->stepOneTick(pl, origUpdate);
    }

    void InEngineSolver::runSearchStep(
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

        if (!m_hasActiveBranch) {
            // Pick an unexpanded node from the rightmost slice (best-first greedy with backtracking)
            bool found = false;
            int32_t checkedSlices = 0;
            for (auto it = m_slices.rbegin(); it != m_slices.rend() && checkedSlices < 9; ++it, ++checkedSlices) {
                auto& nodes = it->second;
                std::sort(nodes.begin(), nodes.end(), [](SearchNode const& a, SearchNode const& b) {
                    return a.score > b.score;
                });
                for (auto& n : nodes) {
                    if (!n.expanded || (m_deadEndStreak >= 6 && !n.fineExpanded)) {
                        const bool useFine = n.expanded;
                        n.expanded = true;
                        if (useFine) n.fineExpanded = true;

                        m_activeBaseNode = n;
                        this->restoreCheckpoint(pl, m_activeBaseNode.cp);
                        auto sensor = this->senseUpcoming(pl);
                        m_pendingCandidates = this->generateCandidates(
                            sensor, m_activeBaseNode.cp.tick, m_activeBaseNode.cp.holdingP1, useFine
                        );
                        m_pendingCandIdx = 0;
                        m_hasActiveBranch = true;
                        m_branchEndTick = m_activeBaseNode.cp.tick;
                        found = true;
                        break;
                    }
                }
                if (found) break;
            }

            if (!found) {
                // Exhausted active beam window -> finalize best partial route!
                log::warn("InEngineSolver exhausted beam at {:.1f}% ({} branches)",
                    (m_bestX / std::max(1.f, m_levelLengthX)) * 100.f, m_branchCount);
                m_pruneInputs = gdpp::core::sanitizeTickInputs(m_bestInputs);
                m_stage = SolverStage::FinalVerifyCapture;
                m_finalStarted = false;
                return;
            }
        }

        const uint32_t tick = currentTickOf(pl);
        if (tick == m_branchEndTick || m_branchDied || m_branchCompleted) {
            // If a branch just finished running, record it!
            if (m_pendingCandIdx > 0 && !m_branchDied) {
                const float px = pl->m_player1 ? pl->m_player1->getPositionX() : 0.f;
                const float py = pl->m_player1 ? pl->m_player1->getPositionY() : 15.f;
                auto const& cand = m_pendingCandidates[m_pendingCandIdx - 1];

                std::vector<gdpp::core::TickInput> merged = m_activeBaseNode.inputs;
                merged.insert(merged.end(), cand.deltaInputs.begin(), cand.deltaInputs.end());
                merged = gdpp::core::sanitizeTickInputs(std::move(merged));

                if (px > m_bestX) {
                    m_bestX = px;
                    m_bestInputs = merged;
                    m_deadEndStreak = 0;
                }

                if (m_branchCompleted || px >= m_levelLengthX - 10.f) {
                    log::info("InEngineSolver FOUND 100% ROUTE! ({} branches, {} inputs)",
                        m_branchCount, merged.size());
                    m_bestInputs = std::move(merged);
                    m_pruneInputs = m_bestInputs;
                    this->releaseAllCheckpoints();
                    m_stage = SolverStage::Pruning;
                    m_pruneCapturedMilestones = false;
                    m_trialRunning = false;
                    return;
                }

                const int32_t sliceIdx = static_cast<int32_t>(px / SLICE_WIDTH_X);
                auto& bucket = m_slices[sliceIdx];
                // Keep diverse (quantized Y, holding) states per slice
                const int qy = static_cast<int>(std::round(py / 20.f));
                bool duplicate = false;
                for (auto const& existing : bucket) {
                    if (static_cast<int>(std::round(existing.cp.y / 20.f)) == qy &&
                        existing.cp.holdingP1 == m_liveHoldingP1) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate || bucket.size() < MAX_NODES_PER_SLICE) {
                    uint32_t clicks = static_cast<uint32_t>(
                        std::count_if(merged.begin(), merged.end(), [](auto const& i) { return i.isPress; })
                    );
                    uint32_t micro = m_activeBaseNode.microTaps + cand.microTapAdd;
                    float score = gdpp::core::computeHumanRouteScore(
                        px, m_branchMinClearance, clicks, micro, computeLocalCps(merged, tick)
                    );
                    if (bucket.size() < MAX_NODES_PER_SLICE || score > bucket.back().score) {
                        SearchNode child;
                        child.cp = this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2);
                        child.inputs = std::move(merged);
                        child.score = score;
                        child.minClearance = m_branchMinClearance;
                        child.totalClicks = clicks;
                        child.microTaps = micro;
                        bucket.push_back(std::move(child));
                        std::sort(bucket.begin(), bucket.end(), [](SearchNode const& a, SearchNode const& b) {
                            return a.score > b.score;
                        });
                        if (bucket.size() > MAX_NODES_PER_SLICE) {
                            bucket.pop_back();
                        }
                    }
                    this->pruneFrontierMemory();
                }
            } else if (m_branchDied) {
                ++m_deadEndStreak;
            }

            // Launch next pending candidate from active base node
            if (m_pendingCandIdx < m_pendingCandidates.size()) {
                this->restoreCheckpoint(pl, m_activeBaseNode.cp);
                auto const& cand = m_pendingCandidates[m_pendingCandIdx++];
                std::vector<gdpp::core::TickInput> combined = m_activeBaseNode.inputs;
                combined.insert(combined.end(), cand.deltaInputs.begin(), cand.deltaInputs.end());
                this->setActivePlayback(gdpp::core::sanitizeTickInputs(std::move(combined)), m_activeBaseNode.cp.tick);
                m_branchEndTick = m_activeBaseNode.cp.tick + std::max<uint32_t>(12u, cand.durationTicks);
                m_branchMinClearance = 120.f;
                ++m_branchCount;
                return;
            } else {
                m_hasActiveBranch = false;
                return;
            }
        }

        // Advance active branch by 1 real GD physics tick
        this->stepOneTick(pl, origUpdate);
        if ((tick % 8u) == 0u) {
            auto s = this->senseUpcoming(pl);
            m_branchMinClearance = std::min(m_branchMinClearance, s.minHazardClearance);
        }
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
            // Single replay capturing milestone checkpoints every m_milestoneStride ticks
            if (m_milestones.empty()) {
                s_isStepping = true;
                pl->resetLevelFromStart();
                s_isStepping = false;
                m_branchDied = false;
                m_branchCompleted = false;
                this->setActivePlayback(m_pruneInputs, 0u);
                m_milestones.push_back(this->captureCheckpoint(pl, false, false));
            }
            const uint32_t tick = currentTickOf(pl);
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
            if (newTick >= m_milestones.back().tick + m_milestoneStride) {
                m_milestones.push_back(this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2));
            }
            (void)tick;
            return;
        }

        if (!m_trialRunning) {
            if (m_pruneIdx == 0) {
                // Pruning complete -> move to Stage 3 (Centering & Exact Window Measurement)
                m_milestones.clear();
                m_stage = SolverStage::CenteringWindows;
                m_centerCapturedCps = false;
                m_centerTrialRunning = false;
                m_centerIdx = 0;
                m_measuredActions.clear();
                return;
            }
            auto [pTick, rTick] = m_prunePairs[--m_pruneIdx];

            // Build candidate without (pTick, rTick)
            m_trialInputs.clear();
            bool droppedP = false, droppedR = false;
            for (auto const& inp : m_pruneInputs) {
                if (!droppedP && inp.isPress && inp.tick == pTick) { droppedP = true; continue; }
                if (!droppedR && !inp.isPress && inp.tick == rTick && rTick > pTick) { droppedR = true; continue; }
                m_trialInputs.push_back(inp);
            }

            // Pick latest milestone strictly <= pTick - 16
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
            // Removing broke survival -> keep original click!
            m_trialRunning = false;
            return;
        }
        if (m_branchCompleted || tick >= m_trialEndTick) {
            // Removing still survived cleanly -> commit prune!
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
                s_isStepping = true;
                pl->resetLevelFromStart();
                s_isStepping = false;
                m_branchDied = false;
                m_branchCompleted = false;
                this->setActivePlayback(m_pruneInputs, 0u);
                m_fineCps.push_back(this->captureCheckpoint(pl, false, false));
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
            if (currentTickOf(pl) >= m_fineCps.back().tick + 120u) {
                m_fineCps.push_back(this->captureCheckpoint(pl, m_liveHoldingP1, m_liveHoldingP2));
            }
            return;
        }

        if (m_centerIdx >= m_pruneInputs.size()) {
            m_fineCps.clear();
            m_stage = SolverStage::FinalVerifyCapture;
            m_finalStarted = false;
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
            // Lookup nearest fine checkpoint X/mode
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
                    uint32_t bound = std::min<uint32_t>(m_centerMaxPerturb, origTick);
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
                    uint32_t bound = m_centerMaxPerturb;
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
        const bool finished = m_branchDied || m_branchCompleted || tick >= m_centerTrialEndTick;
        if (!finished) {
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

        // Harvest active runtime hitboxes from m_sections (matches ShowHitboxes.cpp)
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
                    if (!obj || obj == pl->m_player1 || obj == pl->m_player2 || obj == pl->m_anticheatSpike) {
                        continue;
                    }
                    if (obj->m_objectType == GameObjectType::Decoration || !obj->m_isActivated || obj->m_isGroupDisabled) {
                        continue;
                    }
                    const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
                    if (m_capturedObjects.contains(key)) continue;
                    if (m_snapshot.hitboxes.size() >= 18000u) return;

                    auto cls = gdpp::core::classifyObject(obj->m_objectID);
                    if (obj->m_objectType == GameObjectType::Modifier &&
                        cls.category != gdpp::core::ObjectCategory::Portal &&
                        cls.category != gdpp::core::ObjectCategory::Pad &&
                        cls.category != gdpp::core::ObjectCategory::Orb) {
                        continue;
                    }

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
                        CCPoint topRight{rect.getMaxX(), rect.getMaxY()};
                        switch (obj->m_slopeDirection) {
                            case 0: case 7: p1 = topRight; break;
                            case 1: case 5: p0 = topRight; break;
                            case 3: case 6: p2 = topRight; break;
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

        // Update exact X positions & gamemode on measured actions during the clean pass
        for (auto& aw : m_measuredActions) {
            if (aw.tick == newTick && pl->m_player1) {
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

        log::info(
            "InEngineSolver finished: {:.2f}* | {:.1f} PP | conf={} | inputs={}",
            profile.starRating, profile.maxPP, profile.solverConfidence, profile.scannedInputs.size()
        );

        auto onFinish = std::move(m_onFinish);
        const bool openEditor = m_request.openEditorOnFinish;
        this->shutdown();
        m_stage = SolverStage::Done;
        m_finishedFired = true;
        (void)pl;
        if (onFinish) {
            onFinish(true, openEditor);
        }
    }

    void InEngineSolver::refreshOverlay(PlayLayer* pl) {
        if (!m_overlay) return;
        auto now = std::chrono::steady_clock::now();
        double dtSinceHud = std::chrono::duration<double>(now - m_lastOverlayUpdate).count();
        if (dtSinceHud < 0.08 && m_stage != SolverStage::Done) {
            return;
        }
        if (dtSinceHud > 0.01) {
            m_lastTicksPerSec = static_cast<uint32_t>(static_cast<double>(m_ticksSinceHud) / dtSinceHud);
            m_ticksSinceHud = 0;
            m_lastOverlayUpdate = now;
        }

        ScanOverlayState st;
        st.title = m_request.analyzeOnly
            ? "GD-PP Exact Window Analysis"
            : "GD-PP In-Engine Scanner (Safe Mode)";
        st.elapsedSec = std::chrono::duration<double>(now - m_startTime).count();
        st.branchCount = m_branchCount;
        st.ticksPerSec = m_lastTicksPerSec;

        const float bestPct = std::clamp((m_bestX / std::max(1.f, m_levelLengthX)) * 100.f, 0.f, 100.f);
        switch (m_stage) {
            case SolverStage::Init:
            case SolverStage::FastForwardSeed:
                st.stageText = "Preparing real GD 2.2 checkpoints...";
                st.progressPct = bestPct;
                st.allowSavePartial = false;
                break;
            case SolverStage::Searching:
                st.stageText = "Stage 1/4: Searching Human Route";
                st.progressPct = bestPct;
                st.detailText = fmt::format("Real triggers & hitboxes • {} active slices", m_slices.size());
                st.allowSavePartial = !m_bestInputs.empty();
                break;
            case SolverStage::Pruning:
                st.stageText = "Stage 2/4: Pruning Extra Clicks";
                st.progressPct = m_prunePairs.empty()
                    ? 50.f
                    : (1.f - static_cast<float>(m_pruneIdx) / static_cast<float>(m_prunePairs.size())) * 100.f;
                st.detailText = fmt::format("Dropping unnecessary chatter ({} left)", m_pruneIdx);
                st.allowSavePartial = true;
                break;
            case SolverStage::CenteringWindows:
                st.stageText = "Stage 3/4: Centering & Measuring Windows";
                st.progressPct = m_pruneInputs.empty()
                    ? 100.f
                    : (static_cast<float>(m_centerIdx) / static_cast<float>(m_pruneInputs.size())) * 100.f;
                st.detailText = fmt::format("Exact tick perturbations ({}/{})", m_centerIdx, m_pruneInputs.size());
                st.allowSavePartial = true;
                break;
            case SolverStage::FinalVerifyCapture:
                st.stageText = "Stage 4/4: Final Autoplay Verification";
                st.progressPct = pl && pl->m_player1
                    ? std::clamp((pl->m_player1->getPositionX() / std::max(1.f, m_levelLengthX)) * 100.f, 0.f, 100.f)
                    : 100.f;
                st.detailText = "Capturing exact hitboxes & trajectory snapshot";
                st.allowSavePartial = false;
                break;
            default:
                break;
        }
        m_overlay->updateState(st);
    }

    void InEngineSolver::stepFrameBudget(
        PlayLayer* pl,
        std::function<void(float dt)> const& callOriginalUpdate,
        double budgetMs
    ) {
        if (!pl || !this->isRunning()) return;

        if (m_cancelRequested) {
            auto onFinish = std::move(m_onFinish);
            this->shutdown();
            m_stage = SolverStage::Done;
            m_finishedFired = true;
            if (onFinish) {
                onFinish(false, false);
            }
            return;
        }

        const auto budgetStart = std::chrono::steady_clock::now();
        while (this->isRunning() && !m_cancelRequested && !m_finishedFired) {
            switch (m_stage) {
                case SolverStage::Init:
                    this->runInitStep(pl, callOriginalUpdate);
                    break;
                case SolverStage::FastForwardSeed:
                    this->runFastForwardSeedStep(pl, callOriginalUpdate);
                    break;
                case SolverStage::Searching:
                    this->runSearchStep(pl, callOriginalUpdate);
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

            const double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - budgetStart
            ).count();
            if (elapsedMs >= budgetMs) {
                break;
            }
        }

        if (this->isRunning()) {
            this->refreshOverlay(pl);
        }
    }

} // namespace gdpp::solver
