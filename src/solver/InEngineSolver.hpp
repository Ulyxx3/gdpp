#pragma once

#include "core/AnticipationPlanner.hpp"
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
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gdpp::solver {

    enum class SolverStage : uint8_t {
        Idle,
        Init,
        FastForwardSeed,
        RewindingFastForward, // Deterministic 0%->targetTick fast-forward for exact 2.2 triggers
        Solving,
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

    /// @brief Visual trajectory arc produced by the `ShowTrajectory`-style ghost predictor.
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

    /// @brief Anticipatory `ShowTrajectory`-powered Route Solver & Exact Window Analyzer running
    /// live inside `PlayLayer`. Combines:
    ///   1. Exact GD 2.2 trigger rewind (`m_checkpointArray` + `PlayLayer::resetLevel()` +
    ///      automatic 0% fast-forward fallback for exotic Spawn/Move trigger loops)
    ///   2. Non-cascading strategy-queue backtracking (1 restore/frame, 7 distinct strategies/CP)
    ///   3. Long-range safe corridor planning (450–900u ahead) + multi-step rollouts with
    ///      escape-margin probes so the bot never paints itself into corners.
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
        [[nodiscard]] bool showHitboxes() const noexcept { return m_showHitboxes; }
        [[nodiscard]] SolverSpeedMode speedMode() const noexcept { return m_speedMode; }
        [[nodiscard]] SolverStage stage() const noexcept { return m_stage; }
        [[nodiscard]] std::vector<PredictedArc> const& lastPredictedArcs() const noexcept {
            return m_lastPredictedArcs;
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
        };

        struct StoredBacktrackData {
            SavedCheckpoint cp;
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
            bool closedLoopCorridorSteer = false; // For Ship/Wave/Swing piecewise steering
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
            bool hasPinchSoon = false;
        };

        struct RolloutOutcome {
            PredictedArc arc;
            gdpp::core::AnticipatoryRolloutMetrics metrics;
        };

        void ensureGhostPlayers(PlayLayer* pl);
        void stepOneTick(PlayLayer* pl, std::function<void(float dt)> const& callOriginalUpdate);
        SavedCheckpoint captureCheckpoint(PlayLayer* pl, bool holdP1, bool holdP2);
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
            uint32_t horizonTicks,
            float curCps
        );
        [[nodiscard]] std::vector<CandidatePlan> buildAnticipatoryCandidates(
            SensorInfo const& sensor,
            bool currentlyHolding,
            bool coastDied,
            uint32_t coastDeathStep
        ) const;
        void commitDecisionPlan(uint32_t currentTick, CandidatePlan const& plan, bool currentlyHolding);
        bool tryBacktrack(PlayLayer* pl, uint32_t currentTick);
        void applyRecoveryStrategyToInputs(
            gdpp::core::RecoveryStrategy strategy,
            uint32_t baseTick,
            bool cpHoldingP1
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

        // Non-cascading strategy-queue backtracking
        gdpp::core::BacktrackController m_btController;
        std::unordered_map<uint32_t, StoredBacktrackData> m_btCheckpoints;
        uint64_t m_renderFrameIndex = 0;
        uint32_t m_lastRestoreTick = 0;
        uint32_t m_rewindTargetTick = 0;
        uint32_t m_strategyBiasUntilTick = 0;
        float m_activeTargetYBias = 0.f;
        bool m_activeSkipOrbsBias = false;
        std::string m_activeBranchText;

        // Stage 1 solving state
        std::vector<gdpp::core::TickInput> m_liveInputs;
        uint32_t m_nextDecisionTick = 0;
        float m_bestX = 0.f;
        float m_levelLengthX = 1.f;
        std::vector<gdpp::core::TickInput> m_bestInputs;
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
        std::chrono::steady_clock::time_point m_startTime;
        std::chrono::steady_clock::time_point m_lastOverlayUpdate;
    };

} // namespace gdpp::solver
