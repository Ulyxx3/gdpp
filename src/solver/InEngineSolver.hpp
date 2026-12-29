#pragma once

#include "core/AnticipationPlanner.hpp"
#include "core/PathfinderTree.hpp"
#include "core/RouteHumanizer.hpp"
#include "core/SessionManager.hpp"
#include "core/Types.hpp"
#include "hooks/BotPracticeFix.hpp"
#include "solver/ScanOverlayLayer.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/GJBaseGameLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/PlayLayer.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace gdpp::solver {

    enum class SolverStage : uint8_t {
        Idle,
        Init,
        FastForwardSeed,
        RewindingFastForward, // Deterministic checkpoint/0%->targetTick fast-forward for exact 2.2 triggers
        Solving,
        Paused,               // Non-destructive pause for inspection (NEVER kicks out of PlayLayer!)
        Pruning,
        CenteringWindows,
        FinalVerifyCapture,
        Done
    };

    enum class SolverSpeedMode : uint8_t {
        Watch1x = 0, // ~4 ticks per frame (real-time 240 TPS at 60 FPS)
        Fast4x  = 1, // ~16 ticks per frame (default — smooth live viewing!)
        Max     = 2  // Full 13ms wall-clock budget per rendered frame
    };

    /// @brief Visual trajectory arc produced by the Tier-1 ghost predictor.
    struct PredictedArc {
        std::vector<cocos2d::CCPoint> points;
        bool died = false;
        bool chosen = false;
        cocos2d::CCPoint deathPos{};
        uint32_t survivedTicks = 0;
        std::string label;
    };

    /// @brief Upcoming corridor pinch/portal marker drawn on the live scan overlay.
    struct CorridorPinchMarker {
        float x = 0.f;
        float safeYMin = 15.f;
        float safeYMax = 300.f;
        bool hasPortal = false;
    };

    /// @brief Two-Tier `camila314/pathfinder`-inspired Route Solver & Exact Window Analyzer
    /// running live inside `PlayLayer`. Combines:
    ///   1. Persistent `PathfinderTree` with monotonic `bestRoute` (never disappears!)
    ///   2. Tier-1 deep ghost rollouts (`480–840` ticks = `2.0–3.5s`) with zero side-effects
    ///      on real `GameObject`s / `PlayLayer` (Safeguard #1) + `commit-1/3` rule
    ///   3. Automatic Move/Toggle trigger divergence detector shrinking commit chunk (Safeguard #2)
    ///   4. Rollback-safe visited-state bucketing with `clearVisitedAfterTick` (Safeguard #3)
    ///   5. Tier-2 coarse trigger-safe `CheckpointObject` milestones + `PlayLayer::resetLevel()`
    ///      restore + automatic 0% fast-forward fallback for exotic Spawn/Move loops
    ///   6. Non-destructive `SolverStage::Paused` — NEVER kicks the user out of `PlayLayer`
    ///      except on explicit Cancel, explicit Save Partial, or verified 100% completion.
    class InEngineSolver {
    public:
        using FinishCallback = std::function<void(bool completedScan, bool openEditor)>;
        using ClickSimulateFn = std::function<void(GJBaseGameLayer*, PlayerButton, bool down, bool isPlayer2)>;

        InEngineSolver() = default;
        ~InEngineSolver() { this->shutdown(); }

        InEngineSolver(InEngineSolver const&) = delete;
        InEngineSolver& operator=(InEngineSolver const&) = delete;

        void begin(
            PlayLayer* pl,
            gdpp::core::InEngineScanRequest request,
            ClickSimulateFn simulateClick,
            ScanOverlayLayer* overlay,
            FinishCallback onFinish
        );

        /// @brief Releases all `Ref<CheckpointObject>` handles and nulls ghost players before teardown.
        void shutdown(PlayLayer* pl = nullptr);

        void requestSavePartial();
        void requestCancel();
        void togglePause();
        void cycleSpeedMode();
        void toggleHitboxes();

        void stepFrameBudget(
            PlayLayer* pl,
            std::function<void(float dt)> const& callOriginalUpdate
        );

        /// @brief Applied strictly inside `GJBaseGameLayer::processQueuedButtons` for exact
        /// 1-to-1 tick parity with Autoplay (`frame = m_gameState.m_currentProgress / 2`).
        void onProcessQueuedButtons(GJBaseGameLayer* bgl);

        void notifyBranchDied(PlayerObject* player, GameObject* obj);
        void notifyBranchCompleted();
        void notifyPredictionDied();

        [[nodiscard]] bool isPredictionPlayer(PlayerObject const* player) const noexcept {
            return player != nullptr && (player == m_simPlayer1 || player == m_simPlayer2);
        }

        static void setLastPlayerUpdateDt(float dt) noexcept {
            if (dt > 0.f && dt < 1.f) {
                s_lastPlayerUpdateDt = dt;
            }
        }

        [[nodiscard]] static bool isStepping() noexcept { return s_isStepping; }
        [[nodiscard]] static bool isPredicting() noexcept { return s_isPredicting; }
        [[nodiscard]] bool isRunning() const noexcept {
            return m_stage != SolverStage::Idle && m_stage != SolverStage::Done;
        }
        [[nodiscard]] bool isPaused() const noexcept { return m_stage == SolverStage::Paused; }
        [[nodiscard]] bool showHitboxes() const noexcept { return m_showHitboxes; }
        [[nodiscard]] SolverSpeedMode speedMode() const noexcept { return m_speedMode; }
        [[nodiscard]] SolverStage stage() const noexcept { return m_stage; }
        [[nodiscard]] double nodesPerSec() const noexcept;
        [[nodiscard]] double ticksPerSec() const noexcept;
        [[nodiscard]] size_t checkpointCount() const noexcept { return m_tier2Checkpoints.size(); }
        [[nodiscard]] uint32_t totalBacktracks() const noexcept { return m_rollback.totalRollbacks(); }

        [[nodiscard]] std::vector<PredictedArc> const& lastPredictedArcs() const noexcept {
            return m_lastPredictedArcs;
        }
        [[nodiscard]] std::vector<cocos2d::CCPoint> const& bestRoutePoints() const noexcept {
            return m_bestRouteRenderPoints;
        }
        [[nodiscard]] std::deque<cocos2d::CCPoint> const& recentClickMarkers() const noexcept {
            return m_recentClickMarkers;
        }
        [[nodiscard]] std::vector<cocos2d::CCPoint> const& corridorGuidePoints() const noexcept {
            return m_corridorGuidePoints;
        }
        [[nodiscard]] std::vector<CorridorPinchMarker> const& corridorPinches() const noexcept {
            return m_corridorPinches;
        }

    private:
        struct SavedCheckpoint {
            geode::Ref<CheckpointObject> gdCp;
            gdpp::hooks::BotCheckpointData fixData;
            uint32_t tick = 0;
            float x = 0.f;
            float y = 0.f;
            bool holdingP1 = false;
            bool holdingP2 = false;
            std::vector<gdpp::core::TickInput> prefixInputs;
        };

        struct TransitionOffset {
            uint32_t offsetTicks = 0;
            bool isPress = false;
        };

        struct CandidatePlan {
            std::vector<TransitionOffset> transitions;
            bool isCoast = false;
            bool isReleaseToNeutral = false;
            bool isTimedAction = false;
            uint32_t timingOffsetTicks = 0;
            bool closedLoopCorridorSteer = false; // Ship/Wave/Swing piecewise steering
            bool skipOrbs = false;
            float targetYBias = 0.f;
            uint32_t pressCount = 0;
            uint16_t minHoldTicks = 0;
            std::string label;
        };

        struct SensorInfo {
            gdpp::core::PlayerMode mode = gdpp::core::PlayerMode::Cube;
            bool isShipLike = false;
            bool isUpsideDown = false;
            bool isOnGround = true;
            float playerX = 0.f;
            float playerY = 15.f;
            float speedMult = 1.f;
            float speedUnitsPerSec = 311.58f;
            bool hasUpcomingOrb = false;
            float nextOrbX = 0.f;
            float nextOrbY = 0.f;
            bool nextOrbIsDash = false;
            bool hasUpcomingPortal = false;
            bool inTriggerZone = false;
        };

        struct RolloutOutcome {
            PredictedArc arc;
            gdpp::core::AnticipatoryRolloutMetrics metrics;
            std::vector<gdpp::core::RoutePoint> routePoints;
            std::vector<gdpp::core::TickInput> fullTransitions;
            uint32_t endTick = 0;
            gdpp::core::PlayerMode endMode = gdpp::core::PlayerMode::Cube;
            bool endHoldingP1 = false;
            bool endHoldingP2 = false;
            bool reachedLevelEnd = false;
        };

        void ensureGhostPlayers(PlayLayer* pl);
        void stepOneTick(PlayLayer* pl, std::function<void(float dt)> const& callOriginalUpdate);
        SavedCheckpoint captureCheckpoint(PlayLayer* pl, bool holdP1, bool holdP2);
        void saveTier2CheckpointIfDue(PlayLayer* pl, uint32_t tick, bool inTriggerZone);
        void restoreCheckpoint(PlayLayer* pl, SavedCheckpoint const& cp);
        void syncHoldState(PlayLayer* pl, bool holdP1, bool holdP2);
        void setActivePlayback(std::vector<gdpp::core::TickInput> const& inputs, uint32_t startTick);
        void releaseAllCheckpoints(PlayLayer* pl = nullptr);
        void refreshOverlay(PlayLayer* pl);

        void buildCorridorAhead(PlayLayer* pl, SensorInfo const& sensor);
        [[nodiscard]] SensorInfo senseUpcoming(PlayLayer* pl) const;
        [[nodiscard]] RolloutOutcome rolloutCandidate(
            PlayLayer* pl,
            CandidatePlan const& plan,
            uint32_t startTick,
            uint32_t horizonTicks,
            float curCps
        );
        [[nodiscard]] std::vector<CandidatePlan> buildAnticipatoryCandidates(
            SensorInfo const& sensor,
            bool currentlyHolding,
            bool coastDied,
            uint32_t coastDeathStep,
            uint32_t horizonTicks
        ) const;
        void commitDecisionPlan(
            uint32_t currentTick,
            CandidatePlan const& plan,
            RolloutOutcome const& outcome,
            bool currentlyHolding,
            bool inTriggerZone
        );
        void updateBestRouteFromLive(PlayLayer* pl, uint32_t tick, float px);
        bool tryRollback(PlayLayer* pl, uint32_t currentTick);
        void enterPaused(std::string const& reason);
        void applyRecoveryStrategyToInputs(
            gdpp::core::RecoveryStrategy strategy,
            uint32_t baseTick
        );

        void runInitStep(PlayLayer* pl);
        void runFastForwardSeedStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runRewindingFastForwardStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runSolvingStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runPruneStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runCenterWindowStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runFinalVerifyStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);

        void captureVisualSnapshotFrame(PlayLayer* pl, uint32_t tick, bool alive);
        void finalizeAndFinish(PlayLayer* pl, bool verified, std::string confidence);

        static bool s_isStepping;
        static bool s_isPredicting;
        static float s_lastPlayerUpdateDt;

        gdpp::core::InEngineScanRequest m_request;
        ClickSimulateFn m_simulateClick;
        ScanOverlayLayer* m_overlay = nullptr;
        FinishCallback m_onFinish;

        SolverStage m_stage = SolverStage::Idle;
        SolverStage m_pausedFromStage = SolverStage::Solving;
        SolverSpeedMode m_speedMode = SolverSpeedMode::Fast4x;
        bool m_showHitboxes = true;
        bool m_branchDied = false;
        bool m_branchCompleted = false;
        bool m_predDied = false;
        bool m_savePartialRequested = false;
        bool m_cancelRequested = false;
        bool m_finishedFired = false;

        // Ghost players (owned by PlayLayer::m_objectLayer; safely nulled on shutdown)
        PlayerObject* m_simPlayer1 = nullptr;
        PlayerObject* m_simPlayer2 = nullptr;

        // Live playback inputs (applied strictly inside processQueuedButtons)
        std::vector<gdpp::core::TickInput> m_playbackInputs;
        size_t m_playbackCursor = 0;
        bool m_liveHoldingP1 = false;
        bool m_liveHoldingP2 = false;

        // Long-range corridor planning & live visual anticipation
        gdpp::core::CorridorPlanner m_corridorPlanner;
        std::vector<cocos2d::CCPoint> m_corridorGuidePoints;
        std::vector<CorridorPinchMarker> m_corridorPinches;

        // Persistent PathfinderTree + Adaptive ProgressiveRollback + Tier-2 Milestones
        gdpp::core::PathfinderTree m_pathTree;
        gdpp::core::ProgressiveRollback m_rollback;
        std::vector<SavedCheckpoint> m_tier2Checkpoints;
        uint32_t m_activeNodeId = 0;
        uint64_t m_renderFrameIndex = 0;
        uint32_t m_lastRestoreTick = 0;
        uint32_t m_rewindTargetTick = 0;
        uint32_t m_lastTier2SaveTick = 0;
        bool m_hasSavedTier2 = false;
        uint32_t m_strategyBiasUntilTick = 0;
        float m_activeTargetYBias = 0.f;
        bool m_activeSkipOrbsBias = false;
        std::string m_activeBranchText;

        // Move/Toggle divergence detector (Safeguard #2)
        uint32_t m_predictedSafeUntilTick = 0;
        uint32_t m_triggerDivergenceUntilTick = 0;

        // Stage 1 solving state & monotonic best-route render cache
        std::vector<gdpp::core::TickInput> m_liveInputs;
        std::vector<gdpp::core::RoutePoint> m_liveRoutePoints;
        std::vector<cocos2d::CCPoint> m_bestRouteRenderPoints;
        uint32_t m_nextDecisionTick = 0;
        float m_levelLengthX = 1.f;
        std::string m_currentDecisionText = "INIT";
        std::string m_lastLookaheadText = "LA: --";
        std::vector<PredictedArc> m_lastPredictedArcs;
        std::deque<cocos2d::CCPoint> m_recentClickMarkers;

        // Stage 2: Click Pruning
        std::vector<SavedCheckpoint> m_milestones;
        std::vector<gdpp::core::TickInput> m_pruneInputs;
        std::vector<std::pair<uint32_t, uint32_t>> m_prunePairs;
        size_t m_pruneIdx = 0;
        std::vector<gdpp::core::TickInput> m_trialInputs;
        uint32_t m_trialEndTick = 0;
        bool m_trialRunning = false;
        bool m_pruneCapturedMilestones = false;

        // Stage 3: Exact Window Measurement & Centering
        std::vector<SavedCheckpoint> m_fineCps;
        std::vector<gdpp::core::ActionWindow> m_measuredActions;
        bool m_centerCapturedCps = false;
        size_t m_centerIdx = 0;
        enum class CenterPhase : uint8_t { ProbeEarly, ProbeLate, VerifyShift };
        CenterPhase m_centerPhase = CenterPhase::ProbeEarly;
        uint16_t m_probeLo = 0;
        uint16_t m_probeHi = 0;
        uint16_t m_probeMid = 0;
        uint16_t m_earlyMargin = 0;
        uint16_t m_lateMargin = 0;
        uint32_t m_targetShiftTick = 0;
        bool m_centerTrialRunning = false;
        uint32_t m_centerTrialEndTick = 0;
        std::vector<gdpp::core::TickInput> m_centerCandidate;

        // Stage 4: Final 0% -> 100% Exact Playback Verification & Snapshot
        bool m_finalStarted = false;
        gdpp::core::LevelVisualSnapshot m_snapshot;
        std::unordered_set<uintptr_t> m_capturedObjects;

        // Telemetry
        uint64_t m_totalNodesEvaluated = 0;
        uint64_t m_totalTicksStepped = 0;
        std::chrono::steady_clock::time_point m_startTime;
        std::chrono::steady_clock::time_point m_lastOverlayUpdate;
    };

} // namespace gdpp::solver
