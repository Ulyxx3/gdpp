#pragma once

#include "Types.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gdpp::core {

    struct RoutePoint {
        uint32_t tick = 0;
        float x = 0.f;
        float y = 0.f;
    };

    struct PathNode {
        uint32_t id = 0;
        uint32_t parentId = 0;
        uint32_t tick = 0;
        float x = 0.f;
        float y = 0.f;
        float vy = 0.f;
        PlayerMode mode = PlayerMode::Cube;
        bool holdingP1 = false;
        bool holdingP2 = false;
        std::vector<TickInput> deltaInputs;
        float score = 0.f;
    };

    /// @brief Rollback-safe quantized state bucket key (includes `tick / 16` so alternative
    /// timings arriving at the same position at a different tick are not falsely pruned).
    struct VisitedStateKey {
        int32_t qx = 0;
        int32_t qy = 0;
        int32_t qvy = 0;
        uint8_t mode = 0;
        uint8_t holdingMask = 0;
        uint32_t qTick = 0;

        [[nodiscard]] bool operator==(VisitedStateKey const& other) const noexcept {
            return qx == other.qx &&
                   qy == other.qy &&
                   qvy == other.qvy &&
                   mode == other.mode &&
                   holdingMask == other.holdingMask &&
                   qTick == other.qTick;
        }
    };

    struct VisitedStateKeyHash {
        [[nodiscard]] size_t operator()(VisitedStateKey const& k) const noexcept;
    };

    /// @brief Persistent parent-linked search tree adapted from `camila314/pathfinder`
    /// for GD 2.2091 (240 TPS). Preserves the furthest surviving `bestRoute` monotonically
    /// across rollbacks and visited-state clearing.
    /// Pure C++23 with zero Geode/Cocos dependencies.
    class PathfinderTree {
    public:
        static constexpr size_t DEFAULT_MAX_NODES = 16384u;

        PathfinderTree() = default;

        void clear() noexcept;

        uint32_t addNode(
            uint32_t parentId,
            uint32_t tick,
            float x,
            float y,
            float vy,
            PlayerMode mode,
            bool holdingP1,
            bool holdingP2,
            std::vector<TickInput> deltaInputs,
            float score
        );

        [[nodiscard]] std::vector<TickInput> reconstructInputs(uint32_t nodeId) const;

        /// @brief Strictly monotonic update: `bestRoute` never shrinks or disappears on rollback.
        bool recordBestRoute(
            uint32_t maxTick,
            float maxX,
            std::vector<TickInput> fullInputs,
            std::vector<RoutePoint> polyline,
            bool reachedGoal = false
        );

        /// @brief Returns true if this quantized `(x, y, vy, mode, holding, tick/16)` state
        /// has not been seen yet or achieves a strictly higher score than prior visits.
        bool markVisitedIfNew(
            uint32_t tick,
            float x,
            float y,
            float vy,
            PlayerMode mode,
            bool holdingP1,
            bool holdingP2,
            float score
        );

        /// @brief Clears visited buckets strictly downstream of `rollbackTick` (with `tick >= rollbackTick`)
        /// so rollback can re-explore alternative timings WITHOUT touching `bestRoute`.
        size_t clearVisitedAfterTick(uint32_t rollbackTick);

        /// @brief `camila314/pathfinder` commit-1/3 rule:
        /// commits roughly 1/3 of `[startTick, bestSurvivedTick]` (matching
        /// `bestFrame - (bestFrame - frame) / 1.5`), clamped to `[minCommitTicks, maxCommitChunk]`.
        [[nodiscard]] static uint32_t computeCommitTick(
            uint32_t startTick,
            uint32_t bestSurvivedTick,
            uint32_t minCommitTicks = 12u,
            uint32_t maxCommitChunk = 180u
        ) noexcept;

        [[nodiscard]] float bestX() const noexcept { return m_bestX; }
        [[nodiscard]] uint32_t bestTick() const noexcept { return m_bestTick; }
        [[nodiscard]] bool bestReachedGoal() const noexcept { return m_bestReachedGoal; }
        [[nodiscard]] std::vector<TickInput> const& bestInputs() const noexcept { return m_bestInputs; }
        [[nodiscard]] std::vector<RoutePoint> const& bestRoutePoints() const noexcept { return m_bestRoutePoints; }
        [[nodiscard]] size_t nodeCount() const noexcept { return m_nodes.size(); }
        [[nodiscard]] size_t visitedCount() const noexcept { return m_visited.size(); }
        [[nodiscard]] PathNode const* findNode(uint32_t nodeId) const noexcept;

    private:
        struct VisitedEntry {
            uint32_t tick = 0;
            float bestScore = -1e30f;
        };

        [[nodiscard]] static VisitedStateKey makeKey(
            uint32_t tick,
            float x,
            float y,
            float vy,
            PlayerMode mode,
            bool holdingP1,
            bool holdingP2
        ) noexcept;

        std::vector<PathNode> m_nodes;
        std::unordered_map<uint32_t, size_t> m_idToIndex;
        std::unordered_map<VisitedStateKey, VisitedEntry, VisitedStateKeyHash> m_visited;
        uint32_t m_nextId = 1u;

        // Strictly monotonic best-route cache (untouched by rollback or clearVisitedAfterTick)
        float m_bestX = 0.f;
        uint32_t m_bestTick = 0u;
        bool m_bestReachedGoal = false;
        std::vector<TickInput> m_bestInputs;
        std::vector<RoutePoint> m_bestRoutePoints;
    };

    /// @brief Adaptive expanding rollback scheduler adapted from `camila314/pathfinder`.
    /// Enforces at most 1 Tier-2 restore per render frame, escalates to 0% fast-forward
    /// on consecutive quick deaths, and pauses for inspection (never quits) on stall.
    class ProgressiveRollback {
    public:
        struct Config {
            uint32_t initialFailTicks = 48u;
            uint32_t initialNumAwayTicks = 720u;
            uint32_t maxNumAwayTicks = 7200u;
            uint32_t quickDeathThresholdTicks = 18u;
            uint32_t maxRollbacksBeforePause = 240u;
        };

        enum class Kind : uint8_t {
            RateLimitedThisFrame,
            RollbackToTick,
            PauseForInspection
        };

        struct RollbackPlan {
            Kind kind = Kind::RateLimitedThisFrame;
            uint32_t targetTick = 0u;
            bool forceStartFastForward = false;
            uint32_t attemptNumber = 0u;
            uint32_t failWindow = 0u;
        };

        ProgressiveRollback() : m_config{} {}
        explicit ProgressiveRollback(Config cfg) : m_config(cfg) { this->clear(); }

        void clear() noexcept;
        void onProgress(uint32_t tick) noexcept;
        void resumeFromPause() noexcept;

        [[nodiscard]] RollbackPlan computeRollback(
            uint64_t renderFrame,
            uint32_t currentTick,
            uint32_t ticksSinceLastRestore
        ) noexcept;

        [[nodiscard]] uint32_t trueBestTick() const noexcept { return m_trueBestTick; }
        [[nodiscard]] uint32_t totalRollbacks() const noexcept { return m_totalRollbacks; }
        [[nodiscard]] uint32_t failWindowTicks() const noexcept { return m_failTicks; }
        [[nodiscard]] uint32_t numAwayTicks() const noexcept { return m_numAwayTicks; }
        [[nodiscard]] bool isStalled() const noexcept { return m_stalled; }

    private:
        Config m_config;
        uint32_t m_trueBestTick = 0u;
        uint32_t m_failTicks = 48u;
        uint32_t m_numAwayTicks = 720u;
        uint32_t m_totalRollbacks = 0u;
        uint32_t m_rollbacksSinceProgress = 0u;
        uint32_t m_consecutiveQuickDeaths = 0u;
        uint64_t m_lastRollbackRenderFrame = UINT64_MAX;
        bool m_stalled = false;
    };

} // namespace gdpp::core
