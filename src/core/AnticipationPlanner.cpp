#include "AnticipationPlanner.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gdpp::core {

    namespace {
        struct Interval {
            float lo = 0.f;
            float hi = 0.f;
            [[nodiscard]] float height() const noexcept { return hi - lo; }
            [[nodiscard]] float center() const noexcept { return 0.5f * (lo + hi); }
        };

        std::vector<Interval> subtractBlocked(
            float floorY,
            float ceilingY,
            std::vector<Interval> blocked
        ) {
            if (ceilingY <= floorY) {
                return {};
            }
            if (blocked.empty()) {
                return {{floorY, ceilingY}};
            }
            std::sort(blocked.begin(), blocked.end(), [](Interval const& a, Interval const& b) {
                return a.lo < b.lo;
            });

            std::vector<Interval> open;
            float cursor = floorY;
            for (auto const& blk : blocked) {
                const float lo = std::max(floorY, blk.lo);
                const float hi = std::min(ceilingY, blk.hi);
                if (hi <= lo) continue;
                if (lo > cursor + 6.f) {
                    open.push_back({cursor, lo});
                }
                cursor = std::max(cursor, hi);
            }
            if (ceilingY > cursor + 6.f) {
                open.push_back({cursor, ceilingY});
            }
            return open;
        }
    } // namespace

    void CorridorPlanner::compute(
        float playerX,
        float playerY,
        float speedUnitsPerSec,
        std::vector<CorridorObstacle> const& obstacles,
        float floorY,
        float ceilingY
    ) {
        m_slices.clear();
        m_fallbackY = std::clamp(playerY, floorY, ceilingY);

        const float lookaheadDist = std::clamp(std::max(450.f, speedUnitsPerSec * 1.8f), 450.f, 900.f);
        const size_t numSlices = static_cast<size_t>(std::ceil(lookaheadDist / SLICE_STEP_X));
        m_slices.reserve(numSlices);

        float prevTargetY = m_fallbackY;

        for (size_t si = 1; si <= numSlices; ++si) {
            const float xCenter = playerX + static_cast<float>(si) * SLICE_STEP_X;
            const float xMin = xCenter - SLICE_STEP_X * 0.55f;
            const float xMax = xCenter + SLICE_STEP_X * 0.55f;

            std::vector<Interval> blocked;
            bool hasPortal = false;
            float portalCenterY = prevTargetY;
            bool hasOrb = false;
            float orbCenterY = prevTargetY;

            for (auto const& obs : obstacles) {
                if (obs.maxX < xMin || obs.minX > xMax) continue;
                if (obs.isPortal) {
                    hasPortal = true;
                    portalCenterY = obs.centerY;
                } else if (obs.isOrb) {
                    hasOrb = true;
                    orbCenterY = obs.centerY;
                } else if (obs.isHazard || (obs.isSolid && !obs.isPassable)) {
                    // Add small safety pad around lethal geometry so targetY stays centered away from edges
                    const float pad = obs.isHazard ? 10.f : 4.f;
                    blocked.push_back({obs.minY - pad, obs.maxY + pad});
                }
            }

            auto open = subtractBlocked(floorY, ceilingY, std::move(blocked));
            CorridorSlice slice;
            slice.x = xCenter;
            slice.hasPortal = hasPortal;
            slice.hasOrb = hasOrb;

            if (open.empty()) {
                slice.safeYMin = std::clamp(prevTargetY - 12.f, floorY, ceilingY);
                slice.safeYMax = std::clamp(prevTargetY + 12.f, floorY, ceilingY);
                slice.targetY = hasPortal ? std::clamp(portalCenterY, floorY, ceilingY) : prevTargetY;
                slice.gapHeight = 24.f;
                slice.isPinchPoint = true;
            } else {
                // Choose best open interval: prioritize portal containment, orb proximity, wide height,
                // and continuity with previous slice's targetY.
                Interval best = open.front();
                float bestScore = -1e30f;
                for (auto const& iv : open) {
                    if (iv.height() < 18.f) continue;
                    float sc = std::min(iv.height(), 160.f) * 1.4f;
                    sc -= std::fabs(iv.center() - prevTargetY) * 0.65f;
                    if (hasPortal && portalCenterY >= iv.lo && portalCenterY <= iv.hi) {
                        sc += 260.f;
                    }
                    if (hasOrb && orbCenterY >= iv.lo && orbCenterY <= iv.hi) {
                        sc += 110.f;
                    }
                    if (sc > bestScore) {
                        bestScore = sc;
                        best = iv;
                    }
                }
                slice.safeYMin = best.lo;
                slice.safeYMax = best.hi;
                slice.gapHeight = best.height();
                slice.isPinchPoint = (slice.gapHeight <= 95.f);

                float desiredY = (slice.gapHeight > 180.f)
                    ? std::clamp(prevTargetY, best.lo + 20.f, best.hi - 20.f)
                    : best.center();
                if (hasPortal && portalCenterY >= best.lo && portalCenterY <= best.hi) {
                    desiredY = portalCenterY;
                } else if (hasOrb && orbCenterY >= best.lo && orbCenterY <= best.hi && !slice.isPinchPoint) {
                    desiredY = orbCenterY;
                }
                slice.targetY = std::clamp(desiredY, best.lo, best.hi);
            }

            prevTargetY = slice.targetY;
            m_slices.push_back(slice);
        }

        // Backward anticipation smoothing pass: ramp earlier open slices smoothly toward
        // upcoming pinch points & portals so the bot lines itself up 1-2 seconds ahead!
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t i = m_slices.size(); i >= 2; --i) {
                auto& cur = m_slices[i - 2];
                auto const& next = m_slices[i - 1];
                const float pull = next.hasPortal ? 0.72f : (next.isPinchPoint ? 0.68f : 0.48f);
                const float blended = cur.targetY * (1.f - pull) + next.targetY * pull;
                cur.targetY = std::clamp(blended, cur.safeYMin, cur.safeYMax);
            }
        }
    }

    float CorridorPlanner::sampleTargetY(float x) const noexcept {
        if (m_slices.empty()) return m_fallbackY;
        if (x <= m_slices.front().x) return m_slices.front().targetY;
        if (x >= m_slices.back().x) return m_slices.back().targetY;

        auto it = std::lower_bound(
            m_slices.begin(), m_slices.end(), x,
            [](CorridorSlice const& s, float val) { return s.x < val; }
        );
        if (it == m_slices.begin()) return it->targetY;
        if (it == m_slices.end()) return m_slices.back().targetY;
        auto prev = std::prev(it);
        const float span = std::max(1e-3f, it->x - prev->x);
        const float t = std::clamp((x - prev->x) / span, 0.f, 1.f);
        return prev->targetY + (it->targetY - prev->targetY) * t;
    }

    float CorridorPlanner::sampleGapHeight(float x) const noexcept {
        if (m_slices.empty()) return 200.f;
        if (x <= m_slices.front().x) return m_slices.front().gapHeight;
        if (x >= m_slices.back().x) return m_slices.back().gapHeight;

        auto it = std::lower_bound(
            m_slices.begin(), m_slices.end(), x,
            [](CorridorSlice const& s, float val) { return s.x < val; }
        );
        if (it == m_slices.begin()) return it->gapHeight;
        if (it == m_slices.end()) return m_slices.back().gapHeight;
        return std::min(std::prev(it)->gapHeight, it->gapHeight);
    }

    std::vector<uint32_t> sampleInteriorTimings(uint32_t earliestTick, uint32_t latestTick) {
        std::vector<uint32_t> out;
        if (latestTick <= earliestTick) {
            out.push_back(earliestTick);
            return out;
        }
        const uint32_t span = latestTick - earliestTick;
        constexpr double kFractions[5] = {0.0, 0.25, 0.50, 0.75, 1.0};
        out.reserve(5);
        for (double f : kFractions) {
            const uint32_t t = earliestTick + static_cast<uint32_t>(std::round(static_cast<double>(span) * f));
            if (out.empty() || out.back() != t) {
                out.push_back(t);
            }
        }
        return out;
    }

    float scoreAnticipatoryRollout(AnticipatoryRolloutMetrics const& m) noexcept {
        float score = 0.f;
        if (m.survivedFullHorizon) {
            score += 12000.f;
        } else {
            score += static_cast<float>(m.survivedTicks) * 18.f;
            score += std::max(0.f, m.maxX - m.startX) * 0.6f;
        }

        // Future escape margin ("Don't Box Yourself In")
        if (m.survivedFullHorizon && !m.escapeProbeSurvived) {
            score -= 4500.f;
        } else {
            score += std::clamp(m.escapeProbeClearance, 0.f, 40.f) * 4.5f;
        }

        // Future corridor alignment (stronger penalty inside tight pinch gaps)
        const float yErr = std::fabs(m.endY - m.targetYAtEnd);
        score -= yErr * (m.gapHeightAtEnd <= 100.f ? 11.f : 6.5f);

        // Velocity alignment: penalize flying sharply away from the upcoming corridor target
        const float desiredDelta = m.nextTargetY - m.endY;
        const bool headingAway = (desiredDelta * m.endVy < -1.f) && (std::fabs(desiredDelta) > 10.f);
        score -= std::fabs(m.endVy) * (headingAway ? 24.f : 4.f);

        // Red hazard clearance
        score += std::clamp(m.minRedClearance, 0.f, 45.f) * 3.5f;

        // Hold hygiene & true human low-effort model:
        //   - Penalize DISTINCT PRESS events ONLY (never penalize releasing to neutral!)
        //   - Eliminate permanent-hold reward hacking in discrete/Robot modes.
        const bool tapMode = m.isDiscreteMode || m.isRobotMode;
        const uint32_t presses = (m.pressCount > 0u) ? m.pressCount : (m.isReleaseToNeutral ? 0u : m.clickCount);

        if (m.isReleaseToNeutral && presses == 0u) {
            if (tapMode && m.survivedFullHorizon) {
                score += 95.f;
            }
        } else if (m.isCoast && m.survivedFullHorizon && m.escapeProbeSurvived && (!tapMode || !m.endsHolding)) {
            score += 110.f;
        } else {
            score -= static_cast<float>(presses) * 35.f;
            if (m.minHoldTicks > 0u && m.minHoldTicks < 8u) {
                score -= 120.f;
            }
            const float excessCps = std::max(0.f, m.localCps - 7.5f);
            score -= excessCps * 18.f;
        }

        if (tapMode) {
            score -= std::min(320.f, static_cast<float>(m.idleHoldTicks) * 4.5f);
            score -= static_cast<float>(m.autoJumpCount) * 180.f;
            if (m.endsHolding) {
                score -= 140.f;
            }
        }

        return score;
    }

    AnticipatoryDecision selectBestAnticipatoryOption(
        std::vector<AnticipatoryRolloutMetrics> const& options,
        uint32_t dangerThresholdTicks
    ) noexcept {
        AnticipatoryDecision decision;
        if (options.empty()) {
            decision.allOptionsDieSoon = true;
            return decision;
        }

        std::vector<float> scores(options.size(), -1e30f);
        bool anySafe = false;

        // Collect timed options sorted by offset to measure contiguous surviving clusters.
        struct TimedEntry {
            size_t idx = 0;
            uint32_t offset = 0;
            bool ok = false;
        };
        std::vector<TimedEntry> timed;

        for (size_t i = 0; i < options.size(); ++i) {
            auto const& opt = options[i];
            if (opt.survivedFullHorizon || opt.survivedTicks >= dangerThresholdTicks) {
                anySafe = true;
            }
            scores[i] = scoreAnticipatoryRollout(opt);
            if (opt.isTimedAction) {
                timed.push_back(TimedEntry{
                    .idx = i,
                    .offset = opt.timingOffsetTicks,
                    .ok = (opt.survivedFullHorizon && opt.escapeProbeSurvived)
                });
            }
        }

        // Interior margin ("sweet spot") bonus across contiguous surviving timed clusters
        if (timed.size() >= 3) {
            std::sort(timed.begin(), timed.end(), [](TimedEntry const& a, TimedEntry const& b) {
                return a.offset < b.offset;
            });
            size_t k = 0;
            while (k < timed.size()) {
                if (!timed[k].ok) {
                    ++k;
                    continue;
                }
                size_t end = k;
                while (end + 1 < timed.size() && timed[end + 1].ok) {
                    ++end;
                }
                const uint32_t clusterLo = timed[k].offset;
                const uint32_t clusterHi = timed[end].offset;
                for (size_t j = k; j <= end; ++j) {
                    const uint32_t off = timed[j].offset;
                    const uint32_t earlyMargin = off - clusterLo;
                    const uint32_t lateMargin = clusterHi - off;
                    const uint32_t balancedMargin = std::min(earlyMargin, lateMargin);
                    const bool strictlyInterior = (earlyMargin > 0u && lateMargin > 0u);
                    scores[timed[j].idx] += std::min(static_cast<float>(balancedMargin), 24.f) * 5.5f
                        + (strictlyInterior ? 95.f : 0.f);
                }
                k = end + 1;
            }
        }

        decision.bestIndex = 0;
        decision.bestScore = scores[0];
        for (size_t i = 1; i < scores.size(); ++i) {
            if (scores[i] > decision.bestScore) {
                decision.bestScore = scores[i];
                decision.bestIndex = i;
            }
        }

        decision.allOptionsDieSoon = !anySafe;
        return decision;
    }

    char const* recoveryStrategyName(RecoveryStrategy s) noexcept {
        switch (s) {
            case RecoveryStrategy::MidCenterTiming:  return "Mid 50%";
            case RecoveryStrategy::MidEarlyTiming:   return "Mid 25%";
            case RecoveryStrategy::MidLateTiming:    return "Mid 75%";
            case RecoveryStrategy::AimUpperCorridor: return "Aim Upper";
            case RecoveryStrategy::AimLowerCorridor: return "Aim Lower";
            case RecoveryStrategy::ToggleOrbChoice:  return "Alt Orb";
            case RecoveryStrategy::SustainedHold:    return "Hold Arc";
            default:                                 return "Retry";
        }
    }

    bool BacktrackController::shouldSaveCheckpoint(uint32_t currentTick, bool atMajorTransition) const noexcept {
        if (currentTick < 2u) return false;
        if (!m_hasSavedAny) return true;
        if (currentTick <= m_lastSavedTick) return false;
        const uint32_t dt = currentTick - m_lastSavedTick;
        if (atMajorTransition && dt >= m_config.transitionMinTicks) {
            return true;
        }
        return dt >= m_config.minSpacingTicks;
    }

    uint32_t BacktrackController::pushCheckpoint(uint32_t tick, float progressPct) {
        const uint32_t id = m_nextId++;
        m_stack.push_back(BacktrackCheckpointMeta{
            .id = id,
            .tick = tick,
            .progressPct = progressPct,
            .nextStrategyIdx = 0,
            .quickDeathCount = 0,
            .forceFastForwardFromStart = false
        });
        m_lastSavedTick = tick;
        m_hasSavedAny = true;
        if (m_stack.size() > m_config.maxCheckpoints) {
            m_lastPoppedId = m_stack.front().id;
            m_stack.erase(m_stack.begin());
        }
        return id;
    }

    BacktrackDirective BacktrackController::requestBacktrack(
        uint64_t renderFrameIndex,
        uint32_t ticksSurvivedSinceLastRestore
    ) {
        BacktrackDirective dir;
        if (m_lastBacktrackFrame == renderFrameIndex) {
            dir.kind = BacktrackResultKind::RateLimitedThisFrame;
            return dir;
        }
        if (m_totalBacktracks >= m_config.maxTotalRetries) {
            dir.kind = BacktrackResultKind::Exhausted;
            return dir;
        }

        // Track quick deaths on current top checkpoint -> escalate to exact 0% fast-forward if
        // Move/Spawn trigger drift causes immediate deaths right after native restore.
        if (!m_stack.empty() && ticksSurvivedSinceLastRestore < m_config.quickDeathThresholdTicks) {
            auto& top = m_stack.back();
            if (top.quickDeathCount < 250u) {
                ++top.quickDeathCount;
            }
            if (top.quickDeathCount >= 2u) {
                top.forceFastForwardFromStart = true;
            }
        }

        // Pop only when ALL 7 distinct strategies on the current top checkpoint are exhausted!
        while (!m_stack.empty() && m_stack.back().nextStrategyIdx >= static_cast<uint8_t>(RecoveryStrategy::Count)) {
            m_lastPoppedId = m_stack.back().id;
            m_stack.pop_back();
        }

        if (m_stack.empty()) {
            dir.kind = BacktrackResultKind::Exhausted;
            return dir;
        }

        auto& cp = m_stack.back();
        const uint8_t stratIdx = cp.nextStrategyIdx++;
        m_lastBacktrackFrame = renderFrameIndex;
        ++m_totalBacktracks;

        dir.kind = BacktrackResultKind::TryStrategyOnCheckpoint;
        dir.checkpointId = cp.id;
        dir.checkpointTick = cp.tick;
        dir.checkpointProgressPct = cp.progressPct;
        dir.strategy = static_cast<RecoveryStrategy>(stratIdx);
        dir.branchNumber = static_cast<uint8_t>(stratIdx + 1u);
        dir.totalBranches = static_cast<uint8_t>(RecoveryStrategy::Count);
        dir.useFastForwardFromStart = cp.forceFastForwardFromStart;
        return dir;
    }

    void BacktrackController::clear() noexcept {
        m_stack.clear();
        m_lastSavedTick = 0u;
        m_hasSavedAny = false;
        m_lastBacktrackFrame = UINT64_MAX;
        m_totalBacktracks = 0u;
        m_lastPoppedId.reset();
    }

} // namespace gdpp::core
