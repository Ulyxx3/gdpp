#pragma once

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
#include <functional>
#include <map>
#include <unordered_set>
#include <vector>

namespace gdpp::solver {

    enum class SolverStage : uint8_t {
        Idle,
        Init,
        FastForwardSeed,
        Searching,
        Pruning,
        CenteringWindows,
        FinalVerifyCapture,
        Done
    };

    /// @brief Time-sliced In-Engine Route Solver & Exact Window Analyzer running directly
    /// inside `PlayLayer` with `CheckpointObject` + `BotCheckpointData` snapshots.
    /// Guarantees 100% GD 2.2 physics/trigger parity and exact tick parity with Autoplay.
    class InEngineSolver {
    public:
        using FinishCallback = std::function<void(bool completedScan, bool openEditor)>;
        using ClickSimulateFn = std::function<void(GJBaseGameLayer*, PlayerButton, bool down, bool isPlayer2)>;

        InEngineSolver() = default;
        ~InEngineSolver() { this->shutdown(); }

        InEngineSolver(InEngineSolver const&) = delete;
        InEngineSolver& operator=(InEngineSolver const&) = delete;

        /// @brief Configures a new scan/analyze run using `request`.
        void begin(
            PlayLayer* pl,
            gdpp::core::InEngineScanRequest request,
            ClickSimulateFn simulateClick,
            ScanOverlayLayer* overlay,
            FinishCallback onFinish
        );

        /// @brief Releases all `Ref<CheckpointObject>` handles immediately before teardown.
        void shutdown();

        /// @brief Requests saving the best partial route immediately (runs quick snapshot & exits).
        void requestSavePartial();

        /// @brief Requests immediate cancellation & teardown.
        void requestCancel();

        /// @brief Runs time-sliced `GJBaseGameLayer::update(1/240)` micro-steps up to `budgetMs`.
        void stepFrameBudget(
            PlayLayer* pl,
            std::function<void(float dt)> const& callOriginalUpdate,
            double budgetMs = 12.5
        );

        /// @brief Called strictly inside `GJBaseGameLayer::processQueuedButtons` for 1-to-1
        /// tick parity with Autoplay playback (`frame = m_gameState.m_currentProgress / 2`).
        void onProcessQueuedButtons(GJBaseGameLayer* bgl);

        /// @brief Intercepted from `PlayLayer::destroyPlayer` (no death effects/audio/attempts).
        void notifyBranchDied(PlayerObject* player, GameObject* obj);

        /// @brief Intercepted from `PlayLayer::levelComplete` (no rewards/animations/submissions).
        void notifyBranchCompleted();

        /// @brief True while inside an inner `GJBaseGameLayer::update(1/240)` solver tick
        /// (used to suppress cosmetic streaks/shines/particles without skipping `updateVisibility`).
        [[nodiscard]] static bool isStepping() noexcept { return s_isStepping; }
        [[nodiscard]] bool isRunning() const noexcept {
            return m_stage != SolverStage::Idle && m_stage != SolverStage::Done;
        }
        [[nodiscard]] SolverStage stage() const noexcept { return m_stage; }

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

        struct SearchNode {
            SavedCheckpoint cp;
            std::vector<gdpp::core::TickInput> inputs; // Full history from 0 to cp.tick
            float score = 0.f;
            float minClearance = 0.f;
            uint32_t totalClicks = 0;
            uint32_t microTaps = 0;
            bool fineExpanded = false;
            bool expanded = false;
        };

        struct CandidateAction {
            std::vector<gdpp::core::TickInput> deltaInputs;
            uint32_t durationTicks = 0;
            uint32_t microTapAdd = 0;
        };

        struct SensorInfo {
            gdpp::core::PlayerMode mode = gdpp::core::PlayerMode::Cube;
            bool isShipLike = false;
            bool hasUpcomingOrb = false;
            float nextOrbX = 0.f;
            float nextOrbY = 0.f;
            bool nextOrbIsDash = false;
            bool hasUpcomingHazard = false;
            float corridorCenterY = 120.f;
            float minHazardClearance = 60.f;
            float playerX = 0.f;
            float playerY = 15.f;
            bool isUpsideDown = false;
            bool isOnGround = true;
            bool isDual = false;
            float speedMult = 1.f;
        };

        void stepOneTick(
            PlayLayer* pl,
            std::function<void(float dt)> const& callOriginalUpdate
        );
        SavedCheckpoint captureCheckpoint(PlayLayer* pl, bool holdP1, bool holdP2);
        void restoreCheckpoint(PlayLayer* pl, SavedCheckpoint const& cp);
        void syncHoldState(PlayLayer* pl, bool holdP1, bool holdP2);
        void setActivePlayback(std::vector<gdpp::core::TickInput> const& inputs, uint32_t startTick);
        void releaseAllCheckpoints();
        void pruneFrontierMemory();
        void refreshOverlay(PlayLayer* pl);

        [[nodiscard]] SensorInfo senseUpcoming(PlayLayer* pl) const;
        [[nodiscard]] std::vector<CandidateAction> generateCandidates(
            SensorInfo const& sensor,
            uint32_t currentTick,
            bool currentlyHolding,
            bool fineMode
        ) const;

        void runInitStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runFastForwardSeedStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runSearchStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runPruneStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runCenterWindowStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);
        void runFinalVerifyStep(PlayLayer* pl, std::function<void(float)> const& origUpdate);

        void captureVisualSnapshotFrame(PlayLayer* pl, uint32_t tick, bool alive);
        void finalizeAndFinish(PlayLayer* pl, bool verified, std::string confidence);

        static bool s_isStepping;

        gdpp::core::InEngineScanRequest m_request;
        ClickSimulateFn m_simulateClick;
        ScanOverlayLayer* m_overlay = nullptr;
        FinishCallback m_onFinish;

        SolverStage m_stage = SolverStage::Idle;
        bool m_branchDied = false;
        bool m_branchCompleted = false;
        bool m_savePartialRequested = false;
        bool m_cancelRequested = false;
        bool m_finishedFired = false;

        // Active playback cursor (shared with exact Autoplay parity hook)
        std::vector<gdpp::core::TickInput> m_playbackInputs;
        size_t m_playbackCursor = 0;
        bool m_liveHoldingP1 = false;
        bool m_liveHoldingP2 = false;

        // Stage 1: Checkpointed Best-First Beam Search along X slices
        std::map<int32_t, std::vector<SearchNode>> m_slices;
        std::vector<CandidateAction> m_pendingCandidates;
        size_t m_pendingCandIdx = 0;
        SearchNode m_activeBaseNode;
        bool m_hasActiveBranch = false;
        uint32_t m_branchEndTick = 0;
        float m_branchMinClearance = 120.f;
        uint32_t m_branchCount = 0;
        uint32_t m_backtrackRemaining = 0;
        uint32_t m_deadEndStreak = 0;
        float m_bestX = 0.f;
        float m_levelLengthX = 1.f;
        std::vector<gdpp::core::TickInput> m_bestInputs;

        // Stage 2: Click Pruning (real PlayLayer verification)
        std::vector<SavedCheckpoint> m_milestones;
        std::vector<gdpp::core::TickInput> m_pruneInputs;
        size_t m_pruneIdx = 0; // Iterates press pairs right-to-left
        std::vector<std::pair<uint32_t, uint32_t>> m_prunePairs;
        std::vector<gdpp::core::TickInput> m_trialInputs;
        uint32_t m_trialEndTick = 0;
        bool m_trialRunning = false;
        bool m_pruneCapturedMilestones = false;
        uint32_t m_milestoneStride = 480;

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
        uint32_t m_centerMaxPerturb = 32; // Up to +/-32 ticks (exact ~266ms window)

        // Stage 4: Final 0% -> 100% Exact Playback Verification & Snapshot
        bool m_finalStarted = false;
        gdpp::core::LevelVisualSnapshot m_snapshot;
        std::unordered_set<uintptr_t> m_capturedObjects;

        // Telemetry
        std::chrono::steady_clock::time_point m_startTime;
        std::chrono::steady_clock::time_point m_lastOverlayUpdate;
        uint64_t m_totalTicksStepped = 0;
        uint64_t m_ticksSinceHud = 0;
        uint32_t m_lastTicksPerSec = 0;
    };

} // namespace gdpp::solver
