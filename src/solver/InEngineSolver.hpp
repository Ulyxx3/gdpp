#pragma once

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

    /// @brief `ShowTrajectory`-powered Predictive Lookahead Route Solver & Exact Window Analyzer
    /// running live inside `PlayLayer`. Uses cloned ghost `PlayerObject`s (matching `eclipse_ulyx`'s
    /// `ShowTrajectory.cpp`) to project Hold / Release / Click / Orb trajectories ahead of the player,
    /// commits the best surviving human action in real time, and falls back to `CheckpointObject`
    /// backtracking whenever all immediate options hit a trap.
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
        void shutdown();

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

        struct BacktrackPoint {
            SavedCheckpoint cp;
            size_t inputPrefixLen = 0;
            uint8_t nextAltIdx = 0;
        };

        struct TransitionOffset {
            uint32_t offsetTicks = 0;
            bool isPress = false;
        };

        struct CandidatePlan {
            gdpp::core::LookaheadActionKind kind = gdpp::core::LookaheadActionKind::Coast;
            std::vector<TransitionOffset> transitions;
            bool changesHoldState = false;
            uint16_t holdDurationTicks = 0;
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
            bool hasUpcomingOrb = false;
            float nextOrbX = 0.f;
            float nextOrbY = 0.f;
            bool nextOrbIsDash = false;
            bool hasUpcomingPortal = false;
        };

        void ensureGhostPlayers(PlayLayer* pl);
        void stepOneTick(PlayLayer* pl, std::function<void(float dt)> const& callOriginalUpdate);
        SavedCheckpoint captureCheckpoint(PlayLayer* pl, bool holdP1, bool holdP2);
        void restoreCheckpoint(PlayLayer* pl, SavedCheckpoint const& cp);
        void syncHoldState(PlayLayer* pl, bool holdP1, bool holdP2);
        void setActivePlayback(std::vector<gdpp::core::TickInput> const& inputs, uint32_t startTick);
        void releaseAllCheckpoints();
        void refreshOverlay(PlayLayer* pl);

        [[nodiscard]] SensorInfo senseUpcoming(PlayLayer* pl) const;
        [[nodiscard]] PredictedArc rolloutCandidate(
            PlayLayer* pl,
            CandidatePlan const& plan,
            uint32_t horizonTicks,
            float& outMinRedClearance,
            float& outMaxX
        );
        [[nodiscard]] std::vector<CandidatePlan> buildLookaheadCandidates(
            SensorInfo const& sensor,
            bool currentlyHolding,
            bool coastDied,
            uint32_t coastDeathStep
        ) const;
        void commitDecisionPlan(uint32_t currentTick, CandidatePlan const& plan);
        bool tryBacktrack(PlayLayer* pl);

        void runInitStep(PlayLayer* pl);
        void runFastForwardSeedStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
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

        // Stage 1: Live Predictive Lookahead + Backtracking state
        std::vector<gdpp::core::TickInput> m_liveInputs;
        std::vector<BacktrackPoint> m_backtrackStack;
        uint32_t m_lastCheckpointTick = 0;
        uint32_t m_nextDecisionTick = 0;
        uint32_t m_lastDecisionTick = 0;
        uint32_t m_backtrackCount = 0;
        uint32_t m_totalRetries = 0;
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
