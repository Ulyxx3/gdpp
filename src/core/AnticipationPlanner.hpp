#pragma once

#include "Types.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace gdpp::core {

    /// @brief Runtime obstacle snapshot passed from `PlayLayer::m_sections` into `CorridorPlanner`.
    struct CorridorObstacle {
        float minX = 0.f;
        float minY = 0.f;
        float maxX = 0.f;
        float maxY = 0.f;
        bool isHazard = false;
        bool isSolid = false;
        bool isPassable = false;
        bool isPortal = false;
        bool isOrb = false;
        bool isPad = false;
        float centerY = 0.f;
    };

    struct CorridorSlice {
        float x = 0.f;
        float safeYMin = 15.f;
        float safeYMax = 300.f;
        float targetY = 105.f;
        float gapHeight = 285.f;
        bool hasPortal = false;
        bool hasOrb = false;
        bool isPinchPoint = false;
    };

    /// @brief Long-range safe corridor scanner (450–900 units ahead) computing a smoothed
    /// `targetY(x)` centerline leading straight into upcoming pinch points and portals.
    /// Pure C++23 with zero Geode/Cocos dependencies.
    class CorridorPlanner {
    public:
        static constexpr float SLICE_STEP_X = 30.f;

        void compute(
            float playerX,
            float playerY,
            float speedUnitsPerSec,
            std::vector<CorridorObstacle> const& obstacles,
            float floorY = 15.f,
            float ceilingY = 360.f
        );

        [[nodiscard]] float sampleTargetY(float x) const noexcept;
        [[nodiscard]] float sampleGapHeight(float x) const noexcept;
        [[nodiscard]] std::vector<CorridorSlice> const& slices() const noexcept { return m_slices; }
        void clear() noexcept { m_slices.clear(); }

    private:
        std::vector<CorridorSlice> m_slices;
        float m_fallbackY = 105.f;
    };

    /// @brief Samples deduplicated sorted timing offsets across `[earliestTick, latestTick]`
    /// covering 0% (early), 25% (mid-early), 50% (center), 75% (mid-late), and 100% (late).
    [[nodiscard]] std::vector<uint32_t> sampleInteriorTimings(uint32_t earliestTick, uint32_t latestTick);

    /// @brief Evaluation metrics for a multi-step anticipatory rollout.
    struct AnticipatoryRolloutMetrics {
        uint32_t survivedTicks = 0;
        uint32_t horizonTicks = 300;
        bool survivedFullHorizon = false;
        float startX = 0.f;
        float maxX = 0.f;
        float endX = 0.f;
        float endY = 0.f;
        float endVy = 0.f;
        float targetYAtEnd = 105.f;
        float nextTargetY = 105.f;
        float gapHeightAtEnd = 200.f;
        float minRedClearance = 60.f;
        bool escapeProbeSurvived = true;
        float escapeProbeClearance = 40.f;
        bool isCoast = false;
        uint32_t clickCount = 0;       // Legacy alias (kept for compatibility; pressCount preferred)
        uint32_t pressCount = 0;       // Distinct PRESS events ONLY (never penalizes releasing!)
        bool isReleaseToNeutral = false;
        bool endsHolding = false;
        bool isDiscreteMode = false;   // Cube, Ball, UFO, Spider
        bool isRobotMode = false;
        uint32_t idleHoldTicks = 0;    // Airborne/lingering hold ticks not serving an orb buffer or Robot ascent
        uint32_t autoJumpCount = 0;    // Holding continuously across a landing to auto-jump
        bool isTimedAction = false;    // True for sampled timing offsets in a multi-point timing family
        uint32_t timingOffsetTicks = 0;
        uint16_t minHoldTicks = 12;
        float localCps = 0.f;
    };

    struct AnticipatoryDecision {
        size_t bestIndex = 0;
        float bestScore = -1e30f;
        bool allOptionsDieSoon = false;
    };

    /// @brief Scores a rollout rewarding survival, escape margin ("don't box yourself in"),
    /// future corridor/velocity alignment, hazard clearance, and human cleanliness.
    [[nodiscard]] float scoreAnticipatoryRollout(AnticipatoryRolloutMetrics const& m) noexcept;

    /// @brief Selects the highest-scoring anticipatory rollout and flags `allOptionsDieSoon`
    /// only when every candidate fails before `dangerThresholdTicks`.
    [[nodiscard]] AnticipatoryDecision selectBestAnticipatoryOption(
        std::vector<AnticipatoryRolloutMetrics> const& options,
        uint32_t dangerThresholdTicks = 32
    ) noexcept;

    /// @brief Distinct recovery strategies exhausted on a checkpoint before popping further back.
    /// Explicitly tests intermediate timings (50% / 25% / 75%) before extreme corridors/holds.
    enum class RecoveryStrategy : uint8_t {
        MidCenterTiming  = 0,
        MidEarlyTiming   = 1,
        MidLateTiming    = 2,
        AimUpperCorridor = 3,
        AimLowerCorridor = 4,
        ToggleOrbChoice  = 5,
        SustainedHold    = 6,
        Count            = 7
    };

    [[nodiscard]] char const* recoveryStrategyName(RecoveryStrategy s) noexcept;

    struct BacktrackCheckpointMeta {
        uint32_t id = 0;
        uint32_t tick = 0;
        float progressPct = 0.f;
        uint8_t nextStrategyIdx = 0;
        uint8_t quickDeathCount = 0;
        bool forceFastForwardFromStart = false;
    };

    enum class BacktrackResultKind : uint8_t {
        None,
        RateLimitedThisFrame,
        TryStrategyOnCheckpoint,
        Exhausted
    };

    struct BacktrackDirective {
        BacktrackResultKind kind = BacktrackResultKind::None;
        uint32_t checkpointId = 0;
        uint32_t checkpointTick = 0;
        float checkpointProgressPct = 0.f;
        RecoveryStrategy strategy = RecoveryStrategy::MidCenterTiming;
        uint8_t branchNumber = 1;
        uint8_t totalBranches = static_cast<uint8_t>(RecoveryStrategy::Count);
        bool useFastForwardFromStart = false;
    };

    /// @brief Non-cascading backtrack controller enforcing:
    ///   - Meaningful checkpoint spacing (`~0.8s` / 192 ticks or major transitions)
    ///   - At most 1 backtrack restore per rendered frame (zero cascade thrashing)
    ///   - Exhausting all 7 distinct strategies at checkpoint `C_k` before popping to `C_{k-1}`
    ///   - Automatic 0% fast-forward escalation when rapid deaths indicate Move/Spawn trigger drift
    class BacktrackController {
    public:
        struct Config {
            uint32_t minSpacingTicks = 192u;    // ~0.8s at 240 TPS
            uint32_t transitionMinTicks = 72u;  // ~0.3s at major portal/pinch
            size_t maxCheckpoints = 20u;
            uint32_t maxTotalRetries = 600u;
            uint32_t quickDeathThresholdTicks = 15u;
        };

        BacktrackController() : m_config{} {}
        explicit BacktrackController(Config cfg) : m_config(cfg) {}

        [[nodiscard]] bool shouldSaveCheckpoint(uint32_t currentTick, bool atMajorTransition) const noexcept;
        uint32_t pushCheckpoint(uint32_t tick, float progressPct);

        [[nodiscard]] BacktrackDirective requestBacktrack(
            uint64_t renderFrameIndex,
            uint32_t ticksSurvivedSinceLastRestore
        );

        [[nodiscard]] std::optional<uint32_t> takeLastPoppedCheckpointId() noexcept {
            auto out = m_lastPoppedId;
            m_lastPoppedId.reset();
            return out;
        }

        [[nodiscard]] size_t stackSize() const noexcept { return m_stack.size(); }
        [[nodiscard]] uint32_t totalBacktracks() const noexcept { return m_totalBacktracks; }
        [[nodiscard]] bool empty() const noexcept { return m_stack.empty(); }
        [[nodiscard]] BacktrackCheckpointMeta const* top() const noexcept {
            return m_stack.empty() ? nullptr : &m_stack.back();
        }
        void clear() noexcept;

    private:
        Config m_config;
        std::vector<BacktrackCheckpointMeta> m_stack;
        uint32_t m_nextId = 1u;
        uint32_t m_lastSavedTick = 0u;
        bool m_hasSavedAny = false;
        uint64_t m_lastBacktrackFrame = UINT64_MAX;
        uint32_t m_totalBacktracks = 0u;
        std::optional<uint32_t> m_lastPoppedId;
    };

} // namespace gdpp::core
