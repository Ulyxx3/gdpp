#include "PathfinderTree.hpp"

#include "PathProvider.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace gdpp::core {

    namespace {
        inline void hashCombine(size_t& seed, size_t value) noexcept {
            seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6u) + (seed >> 2u);
        }
    } // namespace

    size_t VisitedStateKeyHash::operator()(VisitedStateKey const& k) const noexcept {
        size_t seed = 0;
        hashCombine(seed, std::hash<int32_t>{}(k.qx));
        hashCombine(seed, std::hash<int32_t>{}(k.qy));
        hashCombine(seed, std::hash<int32_t>{}(k.qvy));
        hashCombine(seed, std::hash<uint8_t>{}(k.mode));
        hashCombine(seed, std::hash<uint8_t>{}(k.holdingMask));
        hashCombine(seed, std::hash<uint32_t>{}(k.qTick));
        return seed;
    }

    VisitedStateKey PathfinderTree::makeKey(
        uint32_t tick,
        float x,
        float y,
        float vy,
        PlayerMode mode,
        bool holdingP1,
        bool holdingP2
    ) noexcept {
        return VisitedStateKey{
            .qx = static_cast<int32_t>(std::floor(x / 18.f)),
            .qy = static_cast<int32_t>(std::floor(y / 16.f)),
            .qvy = static_cast<int32_t>(std::floor(vy / 2.f)),
            .mode = static_cast<uint8_t>(mode),
            .holdingMask = static_cast<uint8_t>((holdingP1 ? 1u : 0u) | (holdingP2 ? 2u : 0u)),
            .qTick = tick / 16u
        };
    }

    void PathfinderTree::clear() noexcept {
        m_nodes.clear();
        m_idToIndex.clear();
        m_visited.clear();
        m_nextId = 1u;
        m_bestX = 0.f;
        m_bestTick = 0u;
        m_bestReachedGoal = false;
        m_bestInputs.clear();
        m_bestRoutePoints.clear();
    }

    uint32_t PathfinderTree::addNode(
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
    ) {
        if (m_nodes.size() >= DEFAULT_MAX_NODES) {
            // Trim oldest half of the pool while keeping bestRoute untouched.
            const size_t dropCount = m_nodes.size() / 2u;
            m_nodes.erase(m_nodes.begin(), m_nodes.begin() + static_cast<ptrdiff_t>(dropCount));
            m_idToIndex.clear();
            m_idToIndex.reserve(m_nodes.size());
            for (size_t i = 0; i < m_nodes.size(); ++i) {
                m_idToIndex[m_nodes[i].id] = i;
            }
        }

        const uint32_t id = m_nextId++;
        PathNode node;
        node.id = id;
        node.parentId = parentId;
        node.tick = tick;
        node.x = x;
        node.y = y;
        node.vy = vy;
        node.mode = mode;
        node.holdingP1 = holdingP1;
        node.holdingP2 = holdingP2;
        node.deltaInputs = std::move(deltaInputs);
        node.score = score;

        m_idToIndex[id] = m_nodes.size();
        m_nodes.push_back(std::move(node));
        return id;
    }

    PathNode const* PathfinderTree::findNode(uint32_t nodeId) const noexcept {
        if (nodeId == 0u) return nullptr;
        auto it = m_idToIndex.find(nodeId);
        if (it == m_idToIndex.end() || it->second >= m_nodes.size()) {
            return nullptr;
        }
        return &m_nodes[it->second];
    }

    std::vector<TickInput> PathfinderTree::reconstructInputs(uint32_t nodeId) const {
        std::vector<std::vector<TickInput> const*> chain;
        uint32_t cur = nodeId;
        size_t guard = 0;
        while (cur != 0u && guard < DEFAULT_MAX_NODES) {
            PathNode const* node = this->findNode(cur);
            if (!node) break;
            if (!node->deltaInputs.empty()) {
                chain.push_back(&node->deltaInputs);
            }
            cur = node->parentId;
            ++guard;
        }

        std::vector<TickInput> out;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            out.insert(out.end(), (*it)->begin(), (*it)->end());
        }
        return sanitizeTickInputs(std::move(out));
    }

    bool PathfinderTree::recordBestRoute(
        uint32_t maxTick,
        float maxX,
        std::vector<TickInput> fullInputs,
        std::vector<RoutePoint> polyline,
        bool reachedGoal
    ) {
        const bool betterGoal = reachedGoal && !m_bestReachedGoal;
        const bool betterProgress = !m_bestReachedGoal && (
            maxX > m_bestX + 1.0f ||
            (std::fabs(maxX - m_bestX) <= 1.0f && maxTick > m_bestTick)
        );
        if (!betterGoal && !betterProgress) {
            return false;
        }

        m_bestReachedGoal = reachedGoal || m_bestReachedGoal;
        m_bestX = std::max(m_bestX, maxX);
        m_bestTick = std::max(m_bestTick, maxTick);
        m_bestInputs = sanitizeTickInputs(std::move(fullInputs));
        m_bestRoutePoints = std::move(polyline);
        return true;
    }

    bool PathfinderTree::markVisitedIfNew(
        uint32_t tick,
        float x,
        float y,
        float vy,
        PlayerMode mode,
        bool holdingP1,
        bool holdingP2,
        float score
    ) {
        const auto key = makeKey(tick, x, y, vy, mode, holdingP1, holdingP2);
        auto it = m_visited.find(key);
        if (it == m_visited.end()) {
            m_visited.emplace(key, VisitedEntry{.tick = tick, .bestScore = score});
            return true;
        }
        if (score > it->second.bestScore + 1e-3f) {
            it->second.bestScore = score;
            it->second.tick = tick;
            return true;
        }
        return false;
    }

    size_t PathfinderTree::clearVisitedAfterTick(uint32_t rollbackTick) {
        size_t removed = 0;
        for (auto it = m_visited.begin(); it != m_visited.end();) {
            if (it->second.tick >= rollbackTick) {
                it = m_visited.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        return removed;
    }

    uint32_t PathfinderTree::computeCommitTick(
        uint32_t startTick,
        uint32_t bestSurvivedTick,
        uint32_t minCommitTicks,
        uint32_t maxCommitChunk
    ) noexcept {
        if (bestSurvivedTick <= startTick) {
            return startTick;
        }
        const uint32_t span = bestSurvivedTick - startTick;
        // camila314/pathfinder commit-1/3 rule:
        //   commit = bestFrame - (bestFrame - frame) / 1.5 == startTick + span / 3
        uint32_t commitDelta = span / 3u;
        if (commitDelta < minCommitTicks) {
            commitDelta = std::min(minCommitTicks, span);
        }
        if (commitDelta > maxCommitChunk) {
            commitDelta = maxCommitChunk;
        }
        return startTick + commitDelta;
    }

    void ProgressiveRollback::clear() noexcept {
        m_trueBestTick = 0u;
        m_failTicks = m_config.initialFailTicks;
        m_numAwayTicks = m_config.initialNumAwayTicks;
        m_totalRollbacks = 0u;
        m_rollbacksSinceProgress = 0u;
        m_consecutiveQuickDeaths = 0u;
        m_lastRollbackRenderFrame = UINT64_MAX;
        m_stalled = false;
    }

    void ProgressiveRollback::onProgress(uint32_t tick) noexcept {
        if (tick > m_trueBestTick + 12u) {
            m_trueBestTick = tick;
            m_failTicks = m_config.initialFailTicks;
            m_numAwayTicks = m_config.initialNumAwayTicks;
            m_rollbacksSinceProgress = 0u;
            m_consecutiveQuickDeaths = 0u;
            m_stalled = false;
        }
    }

    void ProgressiveRollback::resumeFromPause() noexcept {
        m_rollbacksSinceProgress = 0u;
        m_consecutiveQuickDeaths = 0u;
        m_failTicks = m_config.initialFailTicks;
        m_numAwayTicks = m_config.initialNumAwayTicks;
        m_stalled = false;
        m_lastRollbackRenderFrame = UINT64_MAX;
    }

    ProgressiveRollback::RollbackPlan ProgressiveRollback::computeRollback(
        uint64_t renderFrame,
        uint32_t currentTick,
        uint32_t ticksSinceLastRestore
    ) noexcept {
        if (renderFrame == m_lastRollbackRenderFrame) {
            return RollbackPlan{.kind = Kind::RateLimitedThisFrame};
        }
        m_lastRollbackRenderFrame = renderFrame;

        if (m_rollbacksSinceProgress >= m_config.maxRollbacksBeforePause) {
            m_stalled = true;
            return RollbackPlan{
                .kind = Kind::PauseForInspection,
                .targetTick = 0u,
                .forceStartFastForward = false,
                .attemptNumber = m_totalRollbacks,
                .failWindow = m_failTicks
            };
        }

        if (ticksSinceLastRestore < m_config.quickDeathThresholdTicks) {
            ++m_consecutiveQuickDeaths;
        } else {
            m_consecutiveQuickDeaths = 0u;
        }

        const uint32_t usedFail = m_failTicks;
        const uint32_t cand1 = (currentTick > usedFail) ? (currentTick - usedFail) : 0u;
        const uint32_t cand2 = (m_trueBestTick > m_numAwayTicks) ? (m_trueBestTick - m_numAwayTicks) : 0u;
        const uint32_t targetTick = std::max(cand1, cand2);

        ++m_totalRollbacks;
        ++m_rollbacksSinceProgress;

        // Expand fail window progressively, mirroring camila314/pathfinder.
        m_failTicks = (m_failTicks < 240u) ? (m_failTicks + 48u) : (m_failTicks + 144u);
        if (m_failTicks >= m_numAwayTicks) {
            m_numAwayTicks = std::min(m_numAwayTicks + 1000u, m_config.maxNumAwayTicks);
            m_failTicks = m_config.initialFailTicks;
        }

        return RollbackPlan{
            .kind = Kind::RollbackToTick,
            .targetTick = targetTick,
            .forceStartFastForward = (m_consecutiveQuickDeaths >= 2u),
            .attemptNumber = m_totalRollbacks,
            .failWindow = usedFail
        };
    }

} // namespace gdpp::core
