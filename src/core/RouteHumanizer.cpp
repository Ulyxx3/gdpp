#include "RouteHumanizer.hpp"
#include "PathProvider.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <utility>

namespace gdpp::core {

    namespace {
        struct InputPair {
            size_t pressIdx = 0;
            std::optional<size_t> releaseIdx;
            uint32_t pressTick = 0;
            uint32_t releaseTick = 0;
            bool isPlayer2 = false;
        };

        [[nodiscard]] float computeWindowCpsAt(
            std::vector<TickInput> const& inputs,
            size_t idx
        ) noexcept {
            if (idx >= inputs.size()) {
                return 0.f;
            }
            const uint32_t t = inputs[idx].tick;
            const uint32_t windowStart = (t > 240u) ? (t - 240u) : 0u;
            uint32_t presses = 0;
            for (auto const& inp : inputs) {
                if (inp.isPress && inp.tick >= windowStart && inp.tick <= t) {
                    ++presses;
                }
            }
            return static_cast<float>(presses);
        }

        [[nodiscard]] bool isCancelled(std::atomic<bool> const* flag) noexcept {
            return flag != nullptr && flag->load(std::memory_order_relaxed);
        }

        /// @brief Finds the largest offset in `[0, maxDelta]` in direction `dir` (-1 or +1)
        /// for which `testAt(origTick + dir * offset)` returns true.
        [[nodiscard]] uint16_t findMaxValidOffset(
            uint32_t origTick,
            int dir,
            uint16_t maxDelta,
            std::function<bool(uint32_t)> const& testAt
        ) {
            if (maxDelta == 0) {
                return 0;
            }
            uint16_t clampedMax = maxDelta;
            if (dir < 0 && origTick < clampedMax) {
                clampedMax = static_cast<uint16_t>(origTick);
            }
            if (clampedMax == 0) {
                return 0;
            }

            // Coarse exponential/linear probe first to catch boundary quickly, then binary refine.
            uint16_t lastPass = 0;
            uint16_t firstFail = clampedMax + 1u;
            constexpr uint16_t kCoarseStep = 4u;
            for (uint16_t off = kCoarseStep; off <= clampedMax; off = static_cast<uint16_t>(off + kCoarseStep)) {
                const uint32_t candidateTick = (dir < 0) ? (origTick - off) : (origTick + off);
                if (testAt(candidateTick)) {
                    lastPass = off;
                } else {
                    firstFail = off;
                    break;
                }
            }

            if (firstFail == clampedMax + 1u && lastPass < clampedMax) {
                const uint32_t edgeTick = (dir < 0) ? (origTick - clampedMax) : (origTick + clampedMax);
                if (testAt(edgeTick)) {
                    return clampedMax;
                }
                firstFail = clampedMax;
            }

            uint16_t lo = lastPass;
            uint16_t hi = firstFail;
            while (hi > lo + 1u) {
                const uint16_t mid = static_cast<uint16_t>(lo + (hi - lo) / 2u);
                const uint32_t candidateTick = (dir < 0) ? (origTick - mid) : (origTick + mid);
                if (testAt(candidateTick)) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
            return lo;
        }
    } // namespace

    float computeHumanRouteScore(
        float progressX,
        float minClearance,
        uint32_t totalClicks,
        uint32_t microTapCount,
        float localCps,
        HumanScoreParams const& params
    ) noexcept {
        const float clampedClear = std::clamp(minClearance, 0.f, params.maxClearanceRewarded);
        const float excessCps = std::max(0.f, localCps - params.comfortableCps);
        return progressX * params.progressWeight
            + clampedClear * params.clearanceBonusPerUnit
            - static_cast<float>(totalClicks) * params.clickPenalty
            - static_cast<float>(microTapCount) * params.microTapPenalty
            - excessCps * params.highCpsPenaltyPerCps;
    }

    std::vector<TickInput> pruneRedundantInputs(
        std::vector<TickInput> inputs,
        SurvivalCheckFn const& survivesFrom,
        std::atomic<bool> const* cancelFlag
    ) {
        inputs = sanitizeTickInputs(std::move(inputs));
        if (inputs.empty() || !survivesFrom) {
            return inputs;
        }

        // First pass: remove micro-chatter gaps where a release is followed < 6 ticks later by a press
        // (merging them into one continuous hold) when survival still holds.
        for (size_t i = 0; i + 1 < inputs.size() && !isCancelled(cancelFlag);) {
            auto const& rel = inputs[i];
            auto const& nxt = inputs[i + 1];
            if (!rel.isPress && nxt.isPress && rel.isPlayer2 == nxt.isPlayer2 &&
                nxt.tick >= rel.tick && (nxt.tick - rel.tick) < 6u) {
                std::vector<TickInput> candidate = inputs;
                candidate.erase(candidate.begin() + static_cast<ptrdiff_t>(i),
                                candidate.begin() + static_cast<ptrdiff_t>(i + 2));
                const uint32_t fromTick = (rel.tick > 16u) ? (rel.tick - 16u) : 0u;
                if (survivesFrom(candidate, fromTick)) {
                    inputs = std::move(candidate);
                    continue;
                }
            }
            ++i;
        }

        // Second pass: iterate right-to-left over press+release pairs and drop any pair whose
        // removal still passes `survivesFrom`.
        std::vector<InputPair> pairs;
        for (size_t i = 0; i < inputs.size(); ++i) {
            if (!inputs[i].isPress) continue;
            InputPair p;
            p.pressIdx = i;
            p.pressTick = inputs[i].tick;
            p.isPlayer2 = inputs[i].isPlayer2;
            p.releaseTick = p.pressTick;
            for (size_t j = i + 1; j < inputs.size(); ++j) {
                if (!inputs[j].isPress && inputs[j].isPlayer2 == p.isPlayer2) {
                    p.releaseIdx = j;
                    p.releaseTick = inputs[j].tick;
                    break;
                }
            }
            pairs.push_back(p);
        }

        for (size_t pi = pairs.size(); pi > 0 && !isCancelled(cancelFlag); --pi) {
            auto const& pair = pairs[pi - 1];
            // Re-locate by (tick, isPlayer2) since earlier removals may have shifted indices.
            std::optional<size_t> pIdx;
            for (size_t i = 0; i < inputs.size(); ++i) {
                if (inputs[i].isPress && inputs[i].isPlayer2 == pair.isPlayer2 &&
                    inputs[i].tick == pair.pressTick) {
                    pIdx = i;
                    break;
                }
            }
            if (!pIdx.has_value()) continue;

            std::optional<size_t> rIdx;
            if (pair.releaseIdx.has_value()) {
                for (size_t j = *pIdx + 1; j < inputs.size(); ++j) {
                    if (!inputs[j].isPress && inputs[j].isPlayer2 == pair.isPlayer2 &&
                        inputs[j].tick == pair.releaseTick) {
                        rIdx = j;
                        break;
                    }
                }
            }

            std::vector<TickInput> candidate = inputs;
            if (rIdx.has_value()) {
                candidate.erase(candidate.begin() + static_cast<ptrdiff_t>(*rIdx));
            }
            candidate.erase(candidate.begin() + static_cast<ptrdiff_t>(*pIdx));

            const uint32_t fromTick = (pair.pressTick > 16u) ? (pair.pressTick - 16u) : 0u;
            if (survivesFrom(candidate, fromTick)) {
                inputs = std::move(candidate);
            }
        }

        return sanitizeTickInputs(std::move(inputs));
    }

    CenteredWindowResult centerInputWindows(
        std::vector<TickInput> inputs,
        std::vector<ActionWindow> baseActions,
        SurvivalCheckFn const& survivesFrom,
        uint16_t maxPerturbTicks,
        std::atomic<bool> const* cancelFlag
    ) {
        CenteredWindowResult result;
        inputs = sanitizeTickInputs(std::move(inputs));
        result.inputs = inputs;

        if (inputs.empty() || !survivesFrom) {
            result.actions = std::move(baseActions);
            return result;
        }

        auto makeActionFor = [&](size_t idx, uint16_t windowTicks) -> ActionWindow {
            ActionWindow aw;
            if (idx < baseActions.size()) {
                aw = baseActions[idx];
            } else {
                for (auto const& b : baseActions) {
                    if (b.tick == inputs[idx].tick && b.isPress == inputs[idx].isPress) {
                        aw = b;
                        break;
                    }
                }
            }
            aw.tick = inputs[idx].tick;
            aw.isPress = inputs[idx].isPress;
            aw.windowTicks = std::max<uint16_t>(1u, windowTicks);
            aw.windowMs = static_cast<float>(static_cast<double>(aw.windowTicks) * (1000.0 / PHYSICS_TPS));
            aw.localCps = computeWindowCpsAt(inputs, idx);
            return aw;
        };

        result.actions.reserve(inputs.size());

        for (size_t i = 0; i < inputs.size() && !isCancelled(cancelFlag); ++i) {
            const uint32_t origTick = inputs[i].tick;
            const bool isPress = inputs[i].isPress;
            const bool isP2 = inputs[i].isPlayer2;

            // Keep tick strictly ordered relative to neighboring same-player transitions.
            uint32_t minAllowed = 0u;
            uint32_t maxAllowed = origTick + maxPerturbTicks;
            for (size_t j = i; j > 0; --j) {
                if (inputs[j - 1].isPlayer2 == isP2) {
                    minAllowed = inputs[j - 1].tick + 1u;
                    break;
                }
            }
            for (size_t j = i + 1; j < inputs.size(); ++j) {
                if (inputs[j].isPlayer2 == isP2) {
                    if (inputs[j].tick > 0u) {
                        maxAllowed = std::min(maxAllowed, inputs[j].tick - 1u);
                    } else {
                        maxAllowed = origTick;
                    }
                    break;
                }
            }

            if (minAllowed > origTick) minAllowed = origTick;
            if (maxAllowed < origTick) maxAllowed = origTick;

            const uint16_t earlyBound = static_cast<uint16_t>(
                std::min<uint32_t>(maxPerturbTicks, origTick - minAllowed)
            );
            const uint16_t lateBound = static_cast<uint16_t>(
                std::min<uint32_t>(maxPerturbTicks, maxAllowed - origTick)
            );

            auto testTick = [&](uint32_t candidateTick) -> bool {
                std::vector<TickInput> candidate = inputs;
                candidate[i].tick = candidateTick;
                const uint32_t fromTick = std::min(origTick, candidateTick);
                const uint32_t checkStart = (fromTick > 16u) ? (fromTick - 16u) : 0u;
                return survivesFrom(candidate, checkStart);
            };

            const uint16_t earlyMargin = findMaxValidOffset(origTick, -1, earlyBound, testTick);
            const uint16_t lateMargin = findMaxValidOffset(origTick, +1, lateBound, testTick);
            const int32_t deltaCenter = (static_cast<int32_t>(lateMargin) - static_cast<int32_t>(earlyMargin)) / 2;

            if (std::abs(deltaCenter) >= 2) {
                const int64_t targetSigned = static_cast<int64_t>(origTick) + static_cast<int64_t>(deltaCenter);
                const uint32_t targetTick = static_cast<uint32_t>(
                    std::clamp<int64_t>(targetSigned, static_cast<int64_t>(minAllowed), static_cast<int64_t>(maxAllowed))
                );
                if (targetTick != origTick && testTick(targetTick)) {
                    inputs[i].tick = targetTick;
                }
            }

            const uint16_t windowTicks = static_cast<uint16_t>(
                std::clamp<uint32_t>(static_cast<uint32_t>(earlyMargin) + static_cast<uint32_t>(lateMargin) + 1u, 1u, 65000u)
            );
            result.actions.push_back(makeActionFor(i, windowTicks));
            (void)isPress;
        }

        // If cancelled mid-way, ensure actions still match inputs cleanly
        while (result.actions.size() < inputs.size()) {
            result.actions.push_back(makeActionFor(result.actions.size(), 1u));
        }

        result.inputs = std::move(inputs);
        return result;
    }

    float scoreLookaheadCandidate(LookaheadCandidateMetrics const& m) noexcept {
        float score = 0.f;
        if (m.survivedFullHorizon) {
            score += 10000.f;
        } else {
            score += static_cast<float>(m.survivedTicks) * 14.0f;
            score += std::max(0.f, m.maxX - m.startX) * 0.8f;
        }

        score += std::clamp(m.minRedClearance, 0.f, 45.f) * 3.0f;

        if (!m.changesHoldState) {
            score += m.survivedFullHorizon ? 140.f : 8.f;
        } else {
            score -= m.survivedFullHorizon ? 55.f : 20.f;
            if (m.holdDurationTicks > 0u && m.holdDurationTicks < 8u) {
                score -= 120.f;
            }
            const float excessCps = std::max(0.f, m.localCps - 7.5f);
            score -= excessCps * 20.f;
        }
        return score;
    }

    LookaheadDecision selectBestLookaheadOption(
        std::vector<LookaheadCandidateMetrics> const& options,
        uint32_t dangerThresholdTicks
    ) noexcept {
        LookaheadDecision decision;
        if (options.empty()) {
            decision.allOptionsDieSoon = true;
            return decision;
        }

        bool anySurvivesPastDanger = false;
        decision.bestIndex = 0;
        decision.bestScore = -1e30f;

        for (size_t i = 0; i < options.size(); ++i) {
            auto const& opt = options[i];
            if (opt.survivedFullHorizon || opt.survivedTicks >= dangerThresholdTicks) {
                anySurvivesPastDanger = true;
            }
            const float s = scoreLookaheadCandidate(opt);
            if (s > decision.bestScore) {
                decision.bestScore = s;
                decision.bestIndex = i;
            }
        }

        decision.allOptionsDieSoon = !anySurvivesPastDanger;
        return decision;
    }

} // namespace gdpp::core
